/* ---------------------------------------------------------------------------
   Enslaved Enhanced - loader API
   ---------------------------------------------------------------------------
   The loader (dinput8.dll) hands this table to every plugin it loads. The
   table is append-only: fields are never removed or reordered, and a plugin
   must check `size` before touching a field it knows about from a newer
   loader. A plugin built against an older header keeps working.

   Everything here is __cdecl so that neither side depends on the compiler's
   default calling convention.
   --------------------------------------------------------------------------- */
#ifndef EELOADER_API_H
#define EELOADER_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EE_LOADER_API_VERSION 1u

/* Log levels, matching the loader's own log. Named EE_LEVEL_* and not
   EE_LOG_* so they cannot collide with the logger's own macros. */
#define EE_LEVEL_INFO  0
#define EE_LEVEL_WARN  1
#define EE_LEVEL_ERROR 2

typedef struct EELoaderApi {
    /* sizeof(EELoaderApi) as built by the running loader. */
    uint32_t size;

    /* EE_LOADER_API_VERSION as built by the running loader. */
    uint32_t version;

    /* Writes one line to the loader log. Never null. */
    void (__cdecl *Log)(int level, const char *message);

    /* Base address of a loaded module by file name (case-insensitive),
       or 0 when the module is not loaded. Never null. */
    uintptr_t (__cdecl *GetModuleBase)(const char *fileName);

    /* Pattern-scans a module and writes up to `maxHits` addresses into
       `hits`. Pattern syntax is hex bytes with `?` wildcards, for example
       "48 8B 05 ?? ?? ?? ??". Returns the number of hits found.
       Never null. */
    uint32_t (__cdecl *ScanModule)(uintptr_t moduleBase, const char *pattern,
                                   uintptr_t *hits, uint32_t maxHits);
} EELoaderApi;

/* Exported by a plugin so the loader can hand it the API.
   Returns non-zero when the plugin accepted the table; zero makes the loader
   log the refusal and continue with the next plugin. */
typedef int (__cdecl *EEPluginInitializeFn)(const EELoaderApi *api);

/* Name of the export the loader looks for in every plugin. */
#define EE_PLUGIN_ENTRY_POINT "EEPluginInitialize"

#ifdef __cplusplus
}
#endif

#endif /* EELOADER_API_H */
