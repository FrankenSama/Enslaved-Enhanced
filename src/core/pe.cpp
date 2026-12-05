#include "core/pe.h"

#include <string.h>
#include <tlhelp32.h>

namespace pe {
namespace {

bool IsScannable(DWORD flags) {
    if (!(flags & IMAGE_SCN_MEM_READ)) {
        return false;
    }
    // Zero-filled data is not backed by the file and reads as zeros; scanning
    // it wastes time and can produce meaningless hits.
    if (flags & IMAGE_SCN_CNT_UNINITIALIZED_DATA) {
        return false;
    }
    return true;
}

int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* The actual matching loop. Kept free of C++ objects so that the compiler
   allows __try here: a bad read inside a game image must not take the game
   down, it must end the scan. */
size_t ScanRaw(const uint8_t* start, size_t size,
               const uint8_t* bytes, const char* mask, size_t length,
               size_t maxHits, uintptr_t* hits) {
    size_t found = 0;
    if (!start || !bytes || !mask || length == 0 || size < length) {
        return 0;
    }

    const size_t last = size - length;

    __try {
        if (mask[0] == 'x') {
            // Jump between occurrences of the first byte instead of testing
            // every offset: this is what keeps a 35 MB image fast.
            size_t at = 0;
            while (at <= last && found < maxHits) {
                const uint8_t* cursor = (const uint8_t*)memchr(start + at, bytes[0],
                                                              last - at + 1);
                if (!cursor) {
                    break;
                }
                const size_t offset = (size_t)(cursor - start);
                size_t i = 1;
                for (; i < length; ++i) {
                    if (mask[i] == 'x' && start[offset + i] != bytes[i]) {
                        break;
                    }
                }
                if (i == length) {
                    hits[found++] = (uintptr_t)(start + offset);
                }
                at = offset + 1;
            }
        } else {
            // Leading wildcard: no anchor to jump to, so test every offset.
            for (size_t offset = 0; offset <= last && found < maxHits; ++offset) {
                size_t i = 0;
                for (; i < length; ++i) {
                    if (mask[i] == 'x' && start[offset + i] != bytes[i]) {
                        break;
                    }
                }
                if (i == length) {
                    hits[found++] = (uintptr_t)(start + offset);
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // Unreadable page: keep what was found before it and stop here.
    }

    return found;
}

} // namespace

bool GetModules(std::vector<Module>& out) {
    out.clear();

    /* CreateToolhelp32Snapshot fails transiently with ERROR_BAD_LENGTH when the
       module list changes while the snapshot is being taken. Startup, when
       DLLs are still arriving, is exactly when that happens - one of our own
       test runs hit it - so retry a few times before giving up. */
    HANDLE snapshot = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (attempt > 0) {
            Sleep(20);
        }
        snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32,
                                            GetCurrentProcessId());
        if (snapshot != INVALID_HANDLE_VALUE) {
            break;
        }
    }
    if (snapshot == INVALID_HANDLE_VALUE) {
        return false;
    }

    MODULEENTRY32 entry;
    entry.dwSize = sizeof(entry);
    if (Module32First(snapshot, &entry)) {
        do {
            Module module;
            module.base = (uintptr_t)entry.modBaseAddr;
            module.size = entry.modBaseSize;
            strncpy_s(module.name, entry.szModule, _TRUNCATE);
            strncpy_s(module.path, entry.szExePath, _TRUNCATE);
            out.push_back(module);
        } while (Module32Next(snapshot, &entry));
    }

    CloseHandle(snapshot);
    return !out.empty();
}

const Module* Find(const std::vector<Module>& modules, const char* fileName) {
    if (!fileName) {
        return nullptr;
    }
    for (size_t i = 0; i < modules.size(); ++i) {
        if (_stricmp(modules[i].name, fileName) == 0) {
            return &modules[i];
        }
    }
    return nullptr;
}

const Module* FindContaining(const std::vector<Module>& modules, uintptr_t address) {
    for (size_t i = 0; i < modules.size(); ++i) {
        const Module& module = modules[i];
        if (address >= module.base && address < module.base + module.size) {
            return &module;
        }
    }
    return nullptr;
}

const IMAGE_NT_HEADERS32* NtHeaders(uintptr_t base) {
    if (!base) {
        return nullptr;
    }

    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return nullptr;
    }
    // The e_lfanew field is the only thing that can be trusted before the NT
    // header is validated, so keep it inside the first page.
    if (dos->e_lfanew <= 0 || dos->e_lfanew > 0x1000) {
        return nullptr;
    }

    const IMAGE_NT_HEADERS32* nt =
        (const IMAGE_NT_HEADERS32*)(base + (uintptr_t)dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return nullptr;
    }
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        return nullptr;
    }
    return nt;
}

bool GetSections(uintptr_t base, std::vector<Section>& out) {
    out.clear();

    const IMAGE_NT_HEADERS32* nt = NtHeaders(base);
    if (!nt) {
        return false;
    }

    const IMAGE_SECTION_HEADER* header = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++header) {
        Section section;
        memcpy(section.name, header->Name, 8);
        section.name[8] = '\0';
        section.start = base + header->VirtualAddress;
        section.size = header->Misc.VirtualSize ? header->Misc.VirtualSize
                                                : header->SizeOfRawData;
        section.flags = header->Characteristics;
        section.scannable = IsScannable(section.flags) && section.size > 0;
        out.push_back(section);
    }
    return !out.empty();
}

bool ParsePattern(const char* text, Pattern& out) {
    out.bytes.clear();
    out.mask.clear();

    if (!text) {
        return false;
    }

    const char* cursor = text;
    while (*cursor) {
        while (*cursor == ' ' || *cursor == '\t' || *cursor == ',') {
            ++cursor;
        }
        if (!*cursor) {
            break;
        }

        if (*cursor == '?') {
            ++cursor;
            if (*cursor == '?') {
                ++cursor;
            }
            out.bytes.push_back(0);
            out.mask.push_back('?');
            continue;
        }

        const int high = HexDigit(*cursor);
        if (high < 0) {
            return false;
        }
        ++cursor;
        const int low = HexDigit(*cursor);
        if (low < 0) {
            return false;
        }
        ++cursor;

        out.bytes.push_back((uint8_t)((high << 4) | low));
        out.mask.push_back('x');
    }

    return !out.bytes.empty();
}

ScanResult ScanRange(uintptr_t start, size_t size, const Pattern& pattern, size_t maxHits) {
    ScanResult result;
    if (!start || size == 0 || pattern.bytes.empty() || maxHits == 0) {
        return result;
    }

    std::vector<uintptr_t> hits(maxHits, 0);
    const size_t found = ScanRaw((const uint8_t*)start, size,
                                 pattern.bytes.data(), pattern.mask.c_str(),
                                 pattern.bytes.size(), maxHits, hits.data());

    result.ok = true;
    result.hits = found;
    result.address = found ? hits[0] : 0;
    return result;
}

size_t ScanModuleHits(uintptr_t base, const Pattern& pattern,
                      uintptr_t* out, size_t maxHits) {
    if (!base || !out || maxHits == 0 || pattern.bytes.empty()) {
        return 0;
    }

    std::vector<Section> sections;
    if (!GetSections(base, sections)) {
        return 0;
    }

    size_t collected = 0;
    for (size_t i = 0; i < sections.size() && collected < maxHits; ++i) {
        const Section& section = sections[i];
        if (!section.scannable) {
            continue;
        }

        collected += ScanRaw((const uint8_t*)section.start, section.size,
                             pattern.bytes.data(), pattern.mask.c_str(),
                             pattern.bytes.size(), maxHits - collected,
                             out + collected);
    }
    return collected;
}

ScanResult ScanModule(uintptr_t base, const Pattern& pattern, size_t maxHits) {
    ScanResult result;

    std::vector<Section> sections;
    if (!GetSections(base, sections)) {
        return result;
    }

    std::vector<uintptr_t> hits(maxHits ? maxHits : 1, 0);
    const size_t found = ScanModuleHits(base, pattern, hits.data(), maxHits);

    result.ok = true;
    result.hits = found;
    result.address = found ? hits[0] : 0;
    return result;
}

ScanResult ScanAscii(uintptr_t base, const char* text, size_t maxHits) {
    Pattern pattern;
    if (!text) {
        return ScanResult();
    }

    const size_t length = strlen(text) + 1;   // include the terminator
    for (size_t i = 0; i < length; ++i) {
        pattern.bytes.push_back((uint8_t)text[i]);
        pattern.mask.push_back('x');
    }
    return ScanModule(base, pattern, maxHits);
}

ScanResult ScanWide(uintptr_t base, const wchar_t* text, size_t maxHits) {
    Pattern pattern;
    if (!text) {
        return ScanResult();
    }

    // The terminator is two bytes for a wide string.
    const size_t length = (wcslen(text) + 1) * sizeof(wchar_t);
    const uint8_t* raw = (const uint8_t*)text;
    for (size_t i = 0; i < length; ++i) {
        pattern.bytes.push_back(raw[i]);
        pattern.mask.push_back('x');
    }
    return ScanModule(base, pattern, maxHits);
}

} // namespace pe
