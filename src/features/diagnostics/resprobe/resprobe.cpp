/* ---------------------------------------------------------------------------
   Enslaved Enhanced - resolution probe
   ---------------------------------------------------------------------------
   A development tool. It changes nothing: every call is passed straight through
   and what it finds goes to the loader's log. It ships disabled, as
   `resprobe.asi.off`, in the same way as `d3d9diag.asi`.

   Why it exists
     F-032 showed that the damage from the game's own RESOLUTION row comes from
     the game resizing its own renderer: refusing the Direct3D size change does
     not prevent it. To make that row safe, the patch has to be able to either
     put the game's resolution back after the fact, or stop the selection from
     reaching the game at all. Both need the same missing fact - where the
     number lives at runtime - and that is not answerable from outside the
     process: F-015 found the menu's list only in compiled packages, with no
     explanation of how package data becomes the fifteen rows on screen.

     This plugin answers it from inside, at the one moment the number is
     guaranteed to be fresh: the game has just written it and is handing it to
     `IDirect3DDevice9::Reset`.

   What it prints
     - Every Reset that changes the size, with the requested parameters exactly
       as this plugin received them. It is loaded after `display.asi`, so what it
       sees is the game's own request and not the pinned one.
     - The call sites: every word on the stack that lands in the game's own
       executable code, with the raw bytes of the argument setup and the call
       instruction just before it. The bytes are printed so the path can be read
       from the log alone - the instruction that loads the resolution is usually
       one or two lines above the call, and no disassembler is required to
       recognise `mov [something], 800`.
     - The values: a scan of the process's memory for the requested width and
       height as an adjacent pair (`FViewport::SizeX/SizeY` shaped), and for the
       text `WxH`. Each hit is tagged with the module and section it sits in, so
       a hit inside the game's own image data is a global while a hit in private
       memory is a heap object. **The address that answers to two different
       requested sizes is the one the renderer reads** - that is what makes the
       answer unambiguous rather than a guess.
     - The owner object, found by the device pointer it holds at +8. The same
       object carries the requested width at +0x168 and height at +0x16C, so a
       dword equal to the device pointer followed by exactly the requested pair
       is the renderer's own copy of the size. That is the object a feature
       would have to write to, and a scan that finds no such object is the
       answer "this build does not use that layout", not a failed hunt.

   Cost
     The scan reads every committed readable page, which takes a fraction of a
     second. It runs only for a size-changing Reset, and only once per size, so a
     repeated request costs nothing.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <d3d9.h>
#include <intrin.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "core/hook.h"
#include "core/pe.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;

/* Counted from the Windows SDK's shared\d3d9.h. See d3d9diag.cpp for the full
   slot list: CreateDevice is 16 on IDirect3D9 and Reset is 16 on
   IDirect3DDevice9. */
const int kVtableCreateDevice = 16;
const int kVtableReset        = 16;

typedef IDirect3D9* (WINAPI *Direct3DCreate9Fn)(UINT sdkVersion);
typedef HRESULT (STDMETHODCALLTYPE *CreateDeviceFn)(IDirect3D9*, UINT, D3DDEVTYPE,
                                                    HWND, DWORD,
                                                    D3DPRESENT_PARAMETERS*,
                                                    IDirect3DDevice9**);
typedef HRESULT (STDMETHODCALLTYPE *ResetFn)(IDirect3DDevice9*,
                                             D3DPRESENT_PARAMETERS*);

Direct3DCreate9Fn g_realDirect3DCreate9 = NULL;
CreateDeviceFn    g_realCreateDevice = NULL;
ResetFn           g_realReset = NULL;

struct Settings {
    bool     enabled;
    bool     memoryScan;
    bool     textScan;
    bool     stackScan;
    bool     ownerScan;
    unsigned maxHits;
};

Settings g_settings = { true, true, false, true, true, 40 };
std::string g_iniPath;

/* The game's own image: used to recognise its code addresses on the stack and to
   name the section a memory hit landed in. */
uintptr_t g_mainBase = 0;
size_t    g_mainSize = 0;
uintptr_t g_codeStart = 0;
size_t    g_codeSize = 0;

std::vector<pe::Module>  g_modules;
std::vector<pe::Section> g_mainSections;

/* The current thread's stack. The requested numbers are certain to appear there
   - they are passed to the very call we are inside - so that one region is
   skipped and the log is not drowned by a hit that means nothing. */
uintptr_t g_stackBase = 0;
uintptr_t g_stackLimit = 0;

/* The last size scanned, so a repeated request is not scanned twice. */
uint32_t g_lastWidth = 0;
uint32_t g_lastHeight = 0;

/* Hits, in fixed arrays so that the scan function can hold a __try block: a
   function containing __try may not also contain objects that need unwinding. */
const unsigned kMaxHits = 128;
uintptr_t g_pairHits[kMaxHits];
uintptr_t g_textHits[kMaxHits];
unsigned  g_pairCount = 0;
unsigned  g_textCount = 0;

/* The last size the owner scan looked for, so a repeated request costs nothing
   either. Kept apart from the pair scan's pair: the owner scan is independent
   of whether the pair scan is enabled. */
uint32_t g_ownerLastWidth = 0;
uint32_t g_ownerLastHeight = 0;

/* Owner scan results, also in fixed arrays and for the same reason: the scan
   itself holds a __try and may not contain objects that need unwinding. Only
   the first eight device pointers are kept, which is more than a diagnostic
   needs and keeps the log readable. */
const unsigned kMaxOwnerSeen = 8;
uintptr_t g_ownerSlots[kMaxOwnerSeen];
uintptr_t g_ownerBases[kMaxOwnerSeen];
uint32_t  g_ownerWidths[kMaxOwnerSeen];
uint32_t  g_ownerHeights[kMaxOwnerSeen];
bool      g_ownerMatched[kMaxOwnerSeen];
unsigned  g_ownerSeenCount = 0;
unsigned  g_ownerOccurrences = 0;

const unsigned kMaxOwnerMatches = 8;
uintptr_t g_ownerMatchBases[kMaxOwnerMatches];
uint32_t  g_ownerMatchWidths[kMaxOwnerMatches];
uint32_t  g_ownerMatchHeights[kMaxOwnerMatches];
uintptr_t g_ownerMatchVtables[kMaxOwnerMatches];
unsigned  g_ownerMatchCount = 0;

/* ---- logging -------------------------------------------------------------- */
void Log(int level, const char* format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, format, args);
    va_end(args);
    if (g_api && g_api->Log) {
        g_api->Log(level, buffer);
    }
}

/* Writes `count` bytes as hex. Stops early when a page cannot be read. No C++
   objects here: this is called from inside SEH-protected code. */
void HexBytes(uintptr_t address, int count, char* out, size_t outSize) {
    static const char* kDigits = "0123456789ABCDEF";
    size_t written = 0;
    for (int i = 0; i < count; ++i) {
        if (written + 4 >= outSize) {
            break;
        }
        unsigned char value = 0;
        __try {
            value = *(const unsigned char*)(address + (uintptr_t)i);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            break;
        }
        out[written++] = kDigits[value >> 4];
        out[written++] = kDigits[value & 0xF];
        out[written++] = ' ';
    }
    if (written > 0) {
        --written;
    }
    out[written] = '\0';
}

const char* ProtectName(DWORD protect) {
    switch (protect & 0xFF) {
    case PAGE_READONLY:          return "r";
    case PAGE_READWRITE:         return "rw";
    case PAGE_WRITECOPY:         return "rwc";
    case PAGE_EXECUTE:           return "x";
    case PAGE_EXECUTE_READ:      return "xr";
    case PAGE_EXECUTE_READWRITE: return "xrw";
    case PAGE_EXECUTE_WRITECOPY: return "xrwc";
    default:                     return "?";
    }
}

/* "Enslaved.exe .data+000543210" when the address is in a module, "private" or
   "mapped" otherwise. Short enough for one log line. */
void DescribeAddress(uintptr_t address, char* out, size_t outSize) {
    for (size_t i = 0; i < g_modules.size(); ++i) {
        const pe::Module& module = g_modules[i];
        if (address < module.base || address >= module.base + module.size) {
            continue;
        }
        if (module.base == g_mainBase) {
            for (size_t s = 0; s < g_mainSections.size(); ++s) {
                const pe::Section& section = g_mainSections[s];
                if (address >= section.start && address < section.start + section.size) {
                    _snprintf_s(out, outSize, _TRUNCATE, "%s %s+%08X", module.name,
                                section.name, (unsigned)(address - section.start));
                    return;
                }
            }
        }
        _snprintf_s(out, outSize, _TRUNCATE, "%s+%08X", module.name,
                    (unsigned)(address - module.base));
        return;
    }

    MEMORY_BASIC_INFORMATION info;
    ZeroMemory(&info, sizeof(info));
    if (VirtualQuery((LPCVOID)address, &info, sizeof(info)) == sizeof(info)) {
        const char* kind = (info.Type == MEM_IMAGE)  ? "image"
                         : (info.Type == MEM_MAPPED) ? "mapped"
                                                     : "private";
        _snprintf_s(out, outSize, _TRUNCATE, "%s %s", kind, ProtectName(info.Protect));
        return;
    }
    _snprintf_s(out, outSize, _TRUNCATE, "nowhere");
}

/* ---- the stack ------------------------------------------------------------ */

/* The 32 bytes before the return address: the argument setup and the call
   instruction itself. Plus the first 16 bytes after, in case the call was not a
   direct `call rel32`. */
void LogCodeWindow(uintptr_t returnAddress) {
    const uintptr_t start = (returnAddress >= 32) ? returnAddress - 32 : returnAddress;
    /* Three characters per byte ("XX ") plus the terminator; one more so the
       last byte is never dropped, which is the byte that finishes the call. */
    char before[3 * 32 + 4];
    char after[3 * 16 + 4];
    HexBytes(start, 32, before, sizeof(before));
    HexBytes(returnAddress, 16, after, sizeof(after));
    Log(EE_LEVEL_INFO, "resprobe:     bytes RVA %08X-32: %s",
        (unsigned)(start - g_mainBase), before);
    Log(EE_LEVEL_INFO, "resprobe:     bytes RVA %08X +0: %s",
        (unsigned)(returnAddress - g_mainBase), after);
}

/* `_AddressOfReturnAddress` gives the stack slot holding our caller's return
   address; scanning upwards from it walks out through the older frames.
   Addresses belonging to the other plugins are skipped, because only words
   inside the game's own code are reported - so the frames of display.asi and
   d3d9diag.asi, which also sit in this call, simply do not appear. */
/* `slot` is the return-address slot of the detour, handed down from
   `ResetDetour` itself. It has to be read there and passed in: reading
   `_AddressOfReturnAddress()` in here would return *this* function's caller -
   one frame too deep - and the walk would then report the probe's own frames
   before reaching the game's. That mistake cost an hour and is the reason this
   comment exists. */
void LogCallSites(const char* tag, uintptr_t* slot) {
    /* The first words of the stack, raw. This is what tells the difference
       between "the game called the vtable slot itself" (word 0 is the game's
       own return address) and "a helper or another plugin sat in front" (word 0
       is somewhere else and the game appears further up). */
    char words[8 * 9 + 1];
    words[0] = '\0';
    __try {
        for (int i = 0; i < 8; ++i) {
            char item[16];
            _snprintf_s(item, sizeof(item), _TRUNCATE, "%08X ", (unsigned)slot[i]);
            strcat_s(words, sizeof(words), item);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        strcat_s(words, sizeof(words), "...unreadable");
    }

    uintptr_t immediate = 0;
    __try {
        immediate = slot[0];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        immediate = 0;
    }
    Log(EE_LEVEL_INFO, "resprobe:   immediate caller %08X (stack %08X): %s",
        (unsigned)immediate, (unsigned)(uintptr_t)slot, words);

    const int kMaxSites = 12;
    uintptr_t reported[kMaxSites];
    int reportedCount = 0;
    int found = 0;
    for (int i = 0; i < 1024 && found < kMaxSites; ++i) {
        uintptr_t value = 0;
        __try {
            value = slot[i];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            break;
        }
        if (value < g_codeStart || value >= g_codeStart + g_codeSize) {
            continue;
        }

        /* The same frame can appear several times up the stack (a call made in a
           loop, or a recursive helper). One copy of each address is enough. */
        bool duplicate = false;
        for (int seen = 0; seen < reportedCount; ++seen) {
            if (reported[seen] == value) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            continue;
        }
        if (reportedCount < kMaxSites) {
            reported[reportedCount++] = value;
        }

        Log(EE_LEVEL_INFO, "resprobe:   call site (%s) [stack+%d] RVA %08X",
            tag, i * 4, (unsigned)(value - g_mainBase));
        LogCodeWindow(value);
        ++found;
    }
    if (!found) {
        Log(EE_LEVEL_INFO, "resprobe:   no call site inside the game's own code was "
                           "found on the stack (%s)", tag);
    }
}

/* ---- the values ----------------------------------------------------------- */

bool OverlapsStack(uintptr_t start, size_t size) {
    if (g_stackBase == 0 || g_stackLimit == 0) {
        return false;
    }
    return start < g_stackBase && start + size > g_stackLimit;
}

/* The stack of the thread that is *right now* calling Reset, read from its
   thread information block. This cannot be done once at startup: the loader
   initialises plugins on its own thread, and the game's Reset arrives on a
   different one, which is how the first version of this probe ended up
   excluding the loader's stack and reporting the caller's own copies of the
   numbers as if they were hits. */
void ReadCurrentStackBounds() {
    __try {
        g_stackBase = (uintptr_t)__readfsdword(0x04);
        g_stackLimit = (uintptr_t)__readfsdword(0x08);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_stackBase = 0;
        g_stackLimit = 0;
    }
}

/* Reads one region looking for the pair and for the text. `pairs` is false for
   read-only regions, where a mutable pair cannot live but a string can.
   Contains __try, so it holds no C++ objects of its own. */
void ScanRegion(uintptr_t start, size_t size, uint32_t width, uint32_t height,
                const char* text, bool pairs, bool texts) {
    if (size < 8) {
        return;
    }
    const size_t textLength = strlen(text);

    __try {
        if (pairs) {
            const unsigned* cursor = (const unsigned*)start;
            const unsigned* last = (const unsigned*)(start + size - 8);
            for (; cursor <= last; ++cursor) {
                if (cursor[0] == width && cursor[1] == height) {
                    if (g_pairCount < kMaxHits) {
                        g_pairHits[g_pairCount++] = (uintptr_t)cursor;
                    }
                }
            }
        }

        if (texts && textLength > 0 && textLength + 1 <= size) {
            const char* bytes = (const char*)start;
            for (size_t offset = 0; offset + textLength < size; ++offset) {
                if (bytes[offset] != text[0]) {
                    continue;
                }
                if (memcmp(bytes + offset, text, textLength) == 0 &&
                    bytes[offset + textLength] == '\0') {
                    if (g_textCount < kMaxHits) {
                        g_textHits[g_textCount++] = start + offset;
                    }
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        /* A page went away while it was being read. Whatever was found before
           that is kept; the alternative would be to take the game down for a
           measurement. */
    }
}

void LogHits(const char* label, uint32_t width, uint32_t height,
             const uintptr_t* hits, unsigned count) {
    const unsigned shown = (count < g_settings.maxHits) ? count : g_settings.maxHits;
    for (unsigned i = 0; i < shown; ++i) {
        char where[128];
        DescribeAddress(hits[i], where, sizeof(where));
        Log(EE_LEVEL_INFO, "resprobe:   %s %ux%u #%u at %08X  %s",
            label, width, height, i, (unsigned)hits[i], where);
    }
    if (count > shown) {
        Log(EE_LEVEL_INFO, "resprobe:   %s %ux%u: %u more not shown",
            label, width, height, count - shown);
    }
}

void ScanMemoryForSize(uint32_t width, uint32_t height) {
    char text[32];
    _snprintf_s(text, sizeof(text), _TRUNCATE, "%ux%u", width, height);

    SYSTEM_INFO system;
    GetSystemInfo(&system);
    const uintptr_t first = (uintptr_t)system.lpMinimumApplicationAddress;
    const uintptr_t last = (uintptr_t)system.lpMaximumApplicationAddress;

    LARGE_INTEGER frequency;
    LARGE_INTEGER started;
    LARGE_INTEGER finished;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&started);

    g_pairCount = 0;
    g_textCount = 0;

    MEMORY_BASIC_INFORMATION info;
    uintptr_t address = first;
    unsigned long long scanned = 0;
    while (address < last) {
        ZeroMemory(&info, sizeof(info));
        if (VirtualQuery((LPCVOID)address, &info, sizeof(info)) != sizeof(info)) {
            break;
        }
        const uintptr_t regionStart = (uintptr_t)info.BaseAddress;
        const uintptr_t regionEnd = regionStart + info.RegionSize;

        const DWORD readableProtections = PAGE_READONLY | PAGE_READWRITE |
                                          PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                          PAGE_EXECUTE_READWRITE |
                                          PAGE_EXECUTE_WRITECOPY;
        const DWORD writableProtections = PAGE_READWRITE | PAGE_WRITECOPY |
                                          PAGE_EXECUTE_READWRITE |
                                          PAGE_EXECUTE_WRITECOPY;

        const bool readable = (info.State == MEM_COMMIT) &&
                              (info.Protect & readableProtections) != 0 &&
                              (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0;
        const bool writable = readable && (info.Protect & writableProtections) != 0;

        if (readable && !OverlapsStack(regionStart, info.RegionSize)) {
            ScanRegion(regionStart, info.RegionSize, width, height, text, writable,
                       g_settings.textScan);
            scanned += info.RegionSize;
        }
        address = regionEnd;
    }

    QueryPerformanceCounter(&finished);
    const double milliseconds =
        (double)(finished.QuadPart - started.QuadPart) * 1000.0 /
        (double)frequency.QuadPart;

    Log(EE_LEVEL_INFO, "resprobe:   scan for %s read %u MB in %.0f ms: %u pair hit(s), "
        "%u text hit(s)", text, (unsigned)(scanned / (1024 * 1024)), milliseconds,
        g_pairCount, g_textCount);

    LogHits("pair", width, height, g_pairHits, g_pairCount);
    LogHits("text", width, height, g_textHits, g_textCount);
}

/* ---- the owner ------------------------------------------------------------ */

/* The region walk reaches the probe's own image data too, where the arrays
   above live. A device pointer stored in one of them would make the probe
   report itself as the renderer's object, so any region holding them is left
   alone. Two arrays are enough to recognise the image section they share. */
bool HoldsProbeGlobals(uintptr_t start, size_t size) {
    const uintptr_t end = start + size;
    const uintptr_t seenFirst = (uintptr_t)&g_ownerSlots[0];
    const uintptr_t seenLast = seenFirst + sizeof(g_ownerSlots) - 1;
    const uintptr_t matchFirst = (uintptr_t)&g_ownerMatchBases[0];
    const uintptr_t matchLast = matchFirst + sizeof(g_ownerMatchBases) - 1;
    return (seenFirst < end && seenLast >= start) ||
           (matchFirst < end && matchLast >= start);
}

/* The two size fields of a candidate owner, at the offsets F-039 measured.
   A separate function so that one unreadable candidate does not abandon the
   rest of its region. */
bool ReadOwnerSize(uintptr_t base, uint32_t* width, uint32_t* height) {
    __try {
        *width = *(const uint32_t*)(base + 0x168);
        *height = *(const uint32_t*)(base + 0x16C);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool ReadOwnerVtable(uintptr_t base, uintptr_t* vtable) {
    __try {
        *vtable = *(const uintptr_t*)base;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

/* One region, looking only for the device pointer value. Every hit yields a
   candidate object at slot - 8, and the candidate is described by what its two
   size fields say - a non-matching candidate is printed as well, because "the
   pointer was there but the numbers were not" and "the pointer was nowhere"
   are different answers and only one of them is bad news. Read-only. */
void ScanRegionForOwner(uintptr_t start, size_t size, uintptr_t device,
                        uint32_t width, uint32_t height) {
    if (size < 4) {
        return;
    }
    const unsigned value = (unsigned)device;

    __try {
        const unsigned* cursor = (const unsigned*)start;
        const unsigned* last = (const unsigned*)(start + size - 4);
        for (; cursor <= last; ++cursor) {
            if (cursor[0] != value) {
                continue;
            }
            const uintptr_t slot = (uintptr_t)cursor;
            if (slot < 8) {
                continue;
            }
            const uintptr_t base = slot - 8;
            ++g_ownerOccurrences;

            uint32_t objectWidth = 0;
            uint32_t objectHeight = 0;
            if (!ReadOwnerSize(base, &objectWidth, &objectHeight)) {
                objectWidth = 0;
                objectHeight = 0;
            }
            const bool matched = (objectWidth == width && objectHeight == height);

            if (g_ownerSeenCount < kMaxOwnerSeen) {
                g_ownerSlots[g_ownerSeenCount] = slot;
                g_ownerBases[g_ownerSeenCount] = base;
                g_ownerWidths[g_ownerSeenCount] = objectWidth;
                g_ownerHeights[g_ownerSeenCount] = objectHeight;
                g_ownerMatched[g_ownerSeenCount] = matched;
                ++g_ownerSeenCount;
            }

            if (matched && g_ownerMatchCount < kMaxOwnerMatches) {
                bool known = false;
                for (unsigned i = 0; i < g_ownerMatchCount; ++i) {
                    if (g_ownerMatchBases[i] == base) {
                        known = true;
                        break;
                    }
                }
                if (!known) {
                    uintptr_t vtable = 0;
                    if (!ReadOwnerVtable(base, &vtable)) {
                        vtable = 0;
                    }
                    g_ownerMatchBases[g_ownerMatchCount] = base;
                    g_ownerMatchWidths[g_ownerMatchCount] = objectWidth;
                    g_ownerMatchHeights[g_ownerMatchCount] = objectHeight;
                    g_ownerMatchVtables[g_ownerMatchCount] = vtable;
                    ++g_ownerMatchCount;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        /* A page went away while it was being read. The candidates found before
           that are kept; the alternative would be to take the game down for a
           measurement. */
    }
}

/* Prints the candidates and the matches, then says plainly whether the layout
   held. No __try here on purpose: this is the half that formats text. */
void LogOwnerScan(uintptr_t device, uint32_t width, uint32_t height) {
    for (unsigned i = 0; i < g_ownerSeenCount; ++i) {
        char where[128];
        DescribeAddress(g_ownerBases[i], where, sizeof(where));
        Log(EE_LEVEL_INFO, "resprobe:   device %08X seen at %08X (object %08X): "
            "+168=%u +16C=%u  %s%s", (unsigned)device, (unsigned)g_ownerSlots[i],
            (unsigned)g_ownerBases[i], g_ownerWidths[i], g_ownerHeights[i], where,
            g_ownerMatched[i] ? " MATCH" : "");
    }

    Log(EE_LEVEL_INFO, "resprobe:   owner scan for %ux%u: %u device-pointer "
        "occurrence(s), %u object(s) matched", width, height, g_ownerOccurrences,
        g_ownerMatchCount);

    for (unsigned i = 0; i < g_ownerMatchCount; ++i) {
        char where[128];
        DescribeAddress(g_ownerMatchVtables[i], where, sizeof(where));
        Log(EE_LEVEL_INFO, "resprobe:   owner #%u at %08X  vtable %08X  +168=%u "
            "+16C=%u  %s", i, (unsigned)g_ownerMatchBases[i],
            (unsigned)g_ownerMatchVtables[i], g_ownerMatchWidths[i],
            g_ownerMatchHeights[i], where);
    }

    if (g_ownerMatchCount == 0) {
        Log(EE_LEVEL_WARN, "resprobe:   owner scan: no object with this size was "
            "found - the F-039 layout is wrong for this build, do not write to it");
    }
}

/* Walks the process for the device pointer, which is what marks the object the
   game keeps the requested size in. The same walk as the pair scan, with the
   same region rules, but it only compares dwords, so it takes milliseconds. */
void ScanForOwner(uintptr_t device, uint32_t width, uint32_t height) {
    g_ownerSeenCount = 0;
    g_ownerOccurrences = 0;
    g_ownerMatchCount = 0;

    SYSTEM_INFO system;
    GetSystemInfo(&system);
    const uintptr_t first = (uintptr_t)system.lpMinimumApplicationAddress;
    const uintptr_t last = (uintptr_t)system.lpMaximumApplicationAddress;

    MEMORY_BASIC_INFORMATION info;
    uintptr_t address = first;
    while (address < last) {
        ZeroMemory(&info, sizeof(info));
        if (VirtualQuery((LPCVOID)address, &info, sizeof(info)) != sizeof(info)) {
            break;
        }
        const uintptr_t regionStart = (uintptr_t)info.BaseAddress;
        const uintptr_t regionEnd = regionStart + info.RegionSize;

        const DWORD readableProtections = PAGE_READONLY | PAGE_READWRITE |
                                          PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                          PAGE_EXECUTE_READWRITE |
                                          PAGE_EXECUTE_WRITECOPY;
        const DWORD writableProtections = PAGE_READWRITE | PAGE_WRITECOPY |
                                          PAGE_EXECUTE_READWRITE |
                                          PAGE_EXECUTE_WRITECOPY;

        const bool readable = (info.State == MEM_COMMIT) &&
                              (info.Protect & readableProtections) != 0 &&
                              (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0;
        const bool writable = readable && (info.Protect & writableProtections) != 0;

        if (writable && !OverlapsStack(regionStart, info.RegionSize) &&
            !HoldsProbeGlobals(regionStart, info.RegionSize)) {
            ScanRegionForOwner(regionStart, info.RegionSize, device, width, height);
        }
        address = regionEnd;
    }

    LogOwnerScan(device, width, height);
}

/* ---- the probe ------------------------------------------------------------ */

bool CurrentPresentParameters(IDirect3DDevice9* device,
                              D3DPRESENT_PARAMETERS* out) {
    ZeroMemory(out, sizeof(*out));
    IDirect3DSwapChain9* chain = NULL;
    if (FAILED(device->GetSwapChain(0, &chain)) || !chain) {
        return false;
    }
    const bool ok = SUCCEEDED(chain->GetPresentParameters(out));
    chain->Release();
    return ok;
}

void ProbeReset(const char* where, IDirect3DDevice9* device,
                const D3DPRESENT_PARAMETERS* parameters, uintptr_t* callerFrame) {
    const uint32_t width = parameters->BackBufferWidth;
    const uint32_t height = parameters->BackBufferHeight;

    Log(EE_LEVEL_INFO, "resprobe: %s: %ux%u, %u backbuffer(s), %s, interval 0x%08X, "
        "refresh %uHz, format %u, flags 0x%08X",
        where, width, height, parameters->BackBufferCount,
        parameters->Windowed ? "windowed" : "fullscreen",
        (unsigned)parameters->PresentationInterval, parameters->FullScreen_RefreshRateInHz,
        (unsigned)parameters->BackBufferFormat, (unsigned)parameters->Flags);

    D3DPRESENT_PARAMETERS current;
    if (!CurrentPresentParameters(device, &current)) {
        Log(EE_LEVEL_WARN, "resprobe: %s: the swap chain could not be read, so this "
                           "request cannot be compared with what is applied", where);
        return;
    }

    const bool sizeChange = (width != current.BackBufferWidth ||
                             height != current.BackBufferHeight);
    Log(EE_LEVEL_INFO, "resprobe: %s: applied now %ux%u, requested %ux%u - %s",
        where, current.BackBufferWidth, current.BackBufferHeight, width, height,
        sizeChange ? "a size change, probing" : "no size change, nothing to probe");

    if (!sizeChange) {
        return;
    }

    ReadCurrentStackBounds();
    Log(EE_LEVEL_INFO, "resprobe:   the calling thread's stack is %08X-%08X, skipped "
        "by the scan (its copies of the numbers mean nothing)", (unsigned)g_stackLimit,
        (unsigned)g_stackBase);

    if (g_settings.stackScan) {
        LogCallSites(where, callerFrame);
    }
    if (g_settings.ownerScan) {
        if (width == g_ownerLastWidth && height == g_ownerLastHeight) {
            Log(EE_LEVEL_INFO, "resprobe:   owner scan for %ux%u was already done "
                               "this session; not scanning again", width, height);
        } else {
            g_ownerLastWidth = width;
            g_ownerLastHeight = height;
            ScanForOwner((uintptr_t)device, width, height);
        }
    }
    if (g_settings.memoryScan) {
        if (width == g_lastWidth && height == g_lastHeight) {
            Log(EE_LEVEL_INFO, "resprobe:   %ux%u was already scanned this session; "
                               "not scanning again", width, height);
        } else {
            g_lastWidth = width;
            g_lastHeight = height;
            Log(EE_LEVEL_INFO, "resprobe:   scanning memory for %ux%u - this takes a "
                               "fraction of a second", width, height);
            ScanMemoryForSize(width, height);
        }
    }
}

/* ---- detours -------------------------------------------------------------- */

HRESULT STDMETHODCALLTYPE ResetDetour(IDirect3DDevice9* device,
                                      D3DPRESENT_PARAMETERS* parameters) {
    /* Read here, in the function the vtable slot points at: this slot holds the
       address the game will return to, which is the code that decided to change
       the resolution. */
    uintptr_t* callerFrame = (uintptr_t*)_AddressOfReturnAddress();
    if (parameters) {
        ProbeReset("Reset", device, parameters, callerFrame);
    }
    if (!g_realReset) {
        Log(EE_LEVEL_ERROR, "resprobe: Reset called but the real function was never "
                            "recorded; the call cannot be passed through");
        return D3DERR_INVALIDCALL;
    }
    return g_realReset(device, parameters);
}

void HookDevice(IDirect3DDevice9* device) {
    if (!device) {
        return;
    }
    void** vtable = *(void***)device;
    if (vtable[kVtableReset] == (void*)&ResetDetour) {
        Log(EE_LEVEL_INFO, "resprobe: Reset already points at us (real %p), left alone",
            (void*)g_realReset);
        return;
    }
    g_realReset = (ResetFn)hook::PatchVtable(vtable, kVtableReset, (void*)&ResetDetour);
    Log(EE_LEVEL_INFO, "resprobe: IDirect3DDevice9::Reset hooked (real %p)",
        (void*)g_realReset);
}

/* A hook must never be able to call itself - see F-023. */
bool g_insideCreateDevice = false;

HRESULT STDMETHODCALLTYPE CreateDeviceDetour(IDirect3D9* self, UINT adapter,
                                             D3DDEVTYPE type, HWND window,
                                             DWORD behaviorFlags,
                                             D3DPRESENT_PARAMETERS* parameters,
                                             IDirect3DDevice9** device) {
    if (g_insideCreateDevice || !g_realCreateDevice) {
        Log(EE_LEVEL_ERROR, "resprobe: CreateDevice re-entered or has no recorded "
                            "original; returning D3DERR_INVALIDCALL.");
        return D3DERR_INVALIDCALL;
    }
    g_insideCreateDevice = true;
    const HRESULT result = g_realCreateDevice(self, adapter, type, window,
                                              behaviorFlags, parameters, device);
    if (SUCCEEDED(result) && device && *device) {
        HookDevice(*device);
    }
    g_insideCreateDevice = false;
    return result;
}

void HookCreateDevice(void** vtable) {
    if (!vtable || vtable[kVtableCreateDevice] == (void*)&CreateDeviceDetour) {
        return;
    }
    g_realCreateDevice = (CreateDeviceFn)hook::PatchVtable(vtable, kVtableCreateDevice,
                                                           (void*)&CreateDeviceDetour);
    Log(EE_LEVEL_INFO, "resprobe: IDirect3D9::CreateDevice hooked (real %p)",
        (void*)g_realCreateDevice);
}

IDirect3D9* WINAPI Direct3DCreate9Detour(UINT sdkVersion) {
    IDirect3D9* direct3d = g_realDirect3DCreate9(sdkVersion);
    if (direct3d) {
        HookCreateDevice(*(void***)direct3d);
    }
    return direct3d;
}

/* ---- settings ------------------------------------------------------------- */

const char* kDefaultIni =
    "; Resolution probe - a development tool, not part of a normal install.\r\n"
    "; It changes nothing and writes nothing except the loader log. Everything\r\n"
    "; below is a measurement: see the header of resprobe.cpp for what it is for.\r\n"
    "[Probe]\r\n"
    "; 0 stops the probe completely.\r\n"
    "Enabled=1\r\n"
    "; The call sites on the stack, with the bytes of the argument setup.\r\n"
    "StackScan=1\r\n"
    "; Walking every readable page for the requested size. This is the slow part\r\n"
    "; (a fraction of a second) and the part that finds the value.\r\n"
    "MemoryScan=1\r\n"
    "; Also search for the text \"WxH\". Finds where the menu's list is, and it\r\n"
    "; roughly doubles the time the scan takes, so it is off unless it is wanted.\r\n"
    "TextScan=0\r\n"
    "; Find the object the game keeps the requested size in, by the device pointer\r\n"
    "; it holds at +8. Read-only and quick: one dword comparison over the same\r\n"
    "; pages, and it is what says whether the object layout is right for this build.\r\n"
    "OwnerScan=1\r\n"
    "; How many hits per kind are printed. The rest are counted, not listed.\r\n"
    "MaxHits=40\r\n";

void WriteDefaultIniIfMissing(const std::string& path) {
    if (path.empty()) {
        return;
    }
    if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        Log(EE_LEVEL_WARN, "resprobe: could not write %s", path.c_str());
        return;
    }
    DWORD written = 0;
    WriteFile(file, kDefaultIni, (DWORD)strlen(kDefaultIni), &written, NULL);
    CloseHandle(file);
    Log(EE_LEVEL_INFO, "resprobe: wrote the default settings to %s", path.c_str());
}

void LoadSettings(const std::string& path) {
    const char* ini = path.empty() ? NULL : path.c_str();
    g_settings.enabled = GetPrivateProfileIntA("Probe", "Enabled", 1, ini) != 0;
    g_settings.stackScan = GetPrivateProfileIntA("Probe", "StackScan", 1, ini) != 0;
    g_settings.memoryScan = GetPrivateProfileIntA("Probe", "MemoryScan", 1, ini) != 0;
    g_settings.textScan = GetPrivateProfileIntA("Probe", "TextScan", 0, ini) != 0;
    g_settings.ownerScan = GetPrivateProfileIntA("Probe", "OwnerScan", 1, ini) != 0;
    g_settings.maxHits = (unsigned)GetPrivateProfileIntA("Probe", "MaxHits", 40, ini);
    if (g_settings.maxHits == 0 || g_settings.maxHits > kMaxHits) {
        g_settings.maxHits = kMaxHits;
    }
}

std::string ModuleDirectory() {
    HMODULE self = NULL;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)&ModuleDirectory, &self) || !self) {
        return std::string();
    }
    char path[MAX_PATH];
    const DWORD length = GetModuleFileNameA(self, path, (DWORD)sizeof(path));
    if (length == 0 || length >= sizeof(path)) {
        return std::string();
    }
    const std::string full(path, length);
    const size_t slash = full.find_last_of("\\/");
    return (slash == std::string::npos) ? std::string() : full.substr(0, slash);
}

/* The game's own image and its code range. The code range is the span of every
   executable section, which for this build is one .text of about 23.5 MB. */
void LocateGameImage() {
    g_mainBase = (uintptr_t)GetModuleHandleA(NULL);

    pe::GetModules(g_modules);

    for (size_t i = 0; i < g_modules.size(); ++i) {
        if (g_modules[i].base == g_mainBase) {
            g_mainSize = g_modules[i].size;
            break;
        }
    }

    if (!pe::GetSections(g_mainBase, g_mainSections)) {
        Log(EE_LEVEL_WARN, "resprobe: the sections of %08X could not be read; call "
                           "sites will not be recognised", (unsigned)g_mainBase);
        return;
    }

    for (size_t i = 0; i < g_mainSections.size(); ++i) {
        const pe::Section& section = g_mainSections[i];
        if ((section.flags & IMAGE_SCN_MEM_EXECUTE) == 0) {
            continue;
        }
        if (g_codeStart == 0 || section.start < g_codeStart) {
            g_codeStart = section.start;
        }
        const uintptr_t end = section.start + section.size;
        if (end > g_codeStart + g_codeSize) {
            g_codeSize = end - g_codeStart;
        }
    }

    Log(EE_LEVEL_INFO, "resprobe: game image %08X, size %u MB, code %08X-%08X",
        (unsigned)g_mainBase, (unsigned)(g_mainSize / (1024 * 1024)),
        (unsigned)g_codeStart, (unsigned)(g_codeStart + g_codeSize));

    /* The stack the probe is running on. Read from the thread information block,
       which is where the loader put it: 0x04 is the base and 0x08 the limit of
       the committed stack of the current thread. This is the loader's thread and
       not the game's, so it is only reported here; the thread that actually
       calls Reset has its bounds read again when that happens. */
    ReadCurrentStackBounds();
    Log(EE_LEVEL_INFO, "resprobe: plugin thread stack %08X-%08X",
        (unsigned)g_stackLimit, (unsigned)g_stackBase);
}

} // namespace

/* Exported so the loader can find it by name. cdecl keeps the export name
   undecorated, which is what the loader looks up. */
extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    const std::string directory = ModuleDirectory();
    g_iniPath = directory.empty() ? std::string() : directory + "\\resprobe.ini";
    WriteDefaultIniIfMissing(g_iniPath);
    LoadSettings(g_iniPath);

    if (!g_settings.enabled) {
        Log(EE_LEVEL_INFO, "resprobe: disabled in resprobe.ini; nothing will be probed");
        return 1;
    }

    Log(EE_LEVEL_INFO, "resprobe: enabled, stackScan=%d memoryScan=%d textScan=%d "
        "ownerScan=%d maxHits=%u", g_settings.stackScan ? 1 : 0,
        g_settings.memoryScan ? 1 : 0, g_settings.textScan ? 1 : 0,
        g_settings.ownerScan ? 1 : 0, g_settings.maxHits);

    LocateGameImage();

    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    void* previous = hook::PatchIat(mainModule, "d3d9.dll", "Direct3DCreate9",
                                    (void*)&Direct3DCreate9Detour);
    if (!previous) {
        Log(EE_LEVEL_ERROR, "resprobe: Direct3DCreate9 is not in the import table of "
                            "%08X - nothing hooked", (unsigned)mainModule);
        return 0;
    }
    g_realDirect3DCreate9 = (Direct3DCreate9Fn)previous;
    Log(EE_LEVEL_INFO, "resprobe: Direct3DCreate9 in %08X hooked (real %p)",
        (unsigned)mainModule, previous);
    return 1;
}
