/* ---------------------------------------------------------------------------
   Enslaved Enhanced - module and pattern utilities
   ---------------------------------------------------------------------------
   Everything the patch needs in order to find code without hardcoded
   addresses: enumerate loaded modules, walk their PE sections, and scan for
   byte patterns with wildcards.

   Pattern syntax: hex bytes separated by spaces, `??` or `?` for a wildcard.
       "48 8B 05 ?? ?? ?? ??          mov eax, [rip+...]"   (x64 example)
       "8B 0D ?? ?? ?? ??             mov ecx, [abs32]"     (x86)
   --------------------------------------------------------------------------- */
#ifndef EE_PE_H
#define EE_PE_H

#include <windows.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace pe {

struct Module {
    uintptr_t base;
    size_t    size;
    char      name[MAX_PATH];   // file name only, for display
    char      path[MAX_PATH];   // full path
};

/* Every module currently loaded in this process, in the order the loader
   enumerated them (the executable first). */
bool GetModules(std::vector<Module>& out);

/* Case-insensitive lookup by file name. Returns nullptr when absent. */
const Module* Find(const std::vector<Module>& modules, const char* fileName);

/* The module that contains `address`. Returns nullptr when the address is
   not inside any known module. */
const Module* FindContaining(const std::vector<Module>& modules, uintptr_t address);

/* Validates the DOS and NT headers of a 32-bit image. Returns nullptr if the
   address does not look like a PE32 image. */
const IMAGE_NT_HEADERS32* NtHeaders(uintptr_t base);

struct Section {
    char      name[9];
    uintptr_t start;      // runtime address
    size_t    size;       // virtual size
    DWORD     flags;
    bool      scannable;  // readable, mapped, and not zero-filled
};

bool GetSections(uintptr_t base, std::vector<Section>& out);

struct Pattern {
    std::vector<uint8_t> bytes;
    std::string          mask;   // 'x' = must match, '?' = wildcard
};

/* Parses the human-readable form. Returns false on malformed input. */
bool ParsePattern(const char* text, Pattern& out);

struct ScanResult {
    bool      ok      = false;   // the scan ran
    uintptr_t address = 0;       // first hit, or 0
    size_t    hits    = 0;       // hits found, capped at maxHits
};

/* Scans every scannable section of a module. */
ScanResult ScanModule(uintptr_t base, const Pattern& pattern, size_t maxHits = 8);

/* Same scan, but writes the addresses into `out`. Returns the number of hits
   found, capped at `maxHits`. */
size_t ScanModuleHits(uintptr_t base, const Pattern& pattern,
                      uintptr_t* out, size_t maxHits);

/* Scans one contiguous range. */
ScanResult ScanRange(uintptr_t start, size_t size, const Pattern& pattern, size_t maxHits = 8);

/* Literal searches. The terminator is included, so these find whole strings
   rather than prefixes. */
ScanResult ScanAscii(uintptr_t base, const char* text, size_t maxHits = 8);
ScanResult ScanWide(uintptr_t base, const wchar_t* text, size_t maxHits = 8);

} // namespace pe

#endif /* EE_PE_H */
