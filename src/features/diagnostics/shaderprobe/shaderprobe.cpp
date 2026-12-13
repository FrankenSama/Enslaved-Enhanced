/* ---------------------------------------------------------------------------
   Enslaved Enhanced - shader compile probe
   ---------------------------------------------------------------------------
   Read-only diagnostic. Hooks the D3D9 shader compiler in the game process and
   logs every shader source it is asked to compile:

     - entry point and profile (Main / ps_3_0 ...)
     - source length and an FNV-1a hash, so the text can be matched to the
       .usf files in Engine\Shaders offline
     - the first line(s) of the source
     - the defines, which identify the variant

   It never modifies the source or the result; it is the foundation for the
   engine-shader injection path (contact shadows / AO / AA inside the game's
   own pipeline).

   This is a development tool and should be shipped disabled.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <string>

#include "core/hook.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;

void Log(int level, const char* format, ...) {
    char buffer[1400];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, format, args);
    va_end(args);
    if (g_api && g_api->Log) {
        g_api->Log(level, buffer);
    }
}

struct MacroA {
    const char* name;
    const char* definition;
};

struct MacroW {
    const char* name;
    const char* definition;
};

uint32_t HashSource(const void* data, size_t length) {
    if (!data) {
        return 0;
    }
    const unsigned char* p = (const unsigned char*)data;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < length; ++i) {
        hash ^= p[i];
        hash *= 16777619u;
    }
    return hash;
}

void FirstLines(const char* source, size_t length, char* out, size_t outSize) {
    if (!out || outSize < 2) {
        return;
    }
    out[0] = 0;
    if (!source) {
        return;
    }
    size_t limit = length ? length : 512;
    if (limit > 220) {
        limit = 220;
    }
    size_t used = 0;
    for (size_t i = 0; i < limit && used + 1 < outSize; ++i) {
        unsigned char c = (unsigned char)source[i];
        if (c == '\r' || c == '\n' || c == '\t') {
            out[used++] = ' ';
        } else if (c >= 32 && c < 127) {
            out[used++] = (char)c;
        } else {
            out[used++] = '.';
        }
    }
    out[used] = 0;
}

void LogDefines(const MacroA* defines) {
    if (!defines) {
        return;
    }
    char text[512];
    text[0] = 0;
    int used = 0;
    for (int i = 0; i < 16; ++i) {
        const char* name = defines[i].name;
        const char* value = defines[i].definition;
        if (!name || !name[0]) {
            break;
        }
        int added = _snprintf_s(text + used, sizeof(text) - used, _TRUNCATE,
                                "%s%s=%s", i ? " " : "", name,
                                value ? value : "");
        if (added <= 0) {
            break;
        }
        used += added;
    }
    if (used > 0) {
        Log(EE_LEVEL_INFO, "shader:   defines: %s", text);
    }
}

void FormatDefines(const MacroA* defines, char* out, size_t outSize) {
    if (!out || outSize < 2) {
        return;
    }
    out[0] = 0;
    if (!defines) {
        return;
    }
    size_t used = 0;
    for (int i = 0; i < 32; ++i) {
        const char* name = defines[i].name;
        const char* value = defines[i].definition;
        if (!name || !name[0]) {
            break;
        }
        int added = _snprintf_s(out + used, outSize - used, _TRUNCATE,
                                "%s%s=%s", i ? " " : "", name,
                                value ? value : "");
        if (added <= 0) {
            break;
        }
        used += (size_t)added;
    }
}

uint32_t HashBytes(const void* data, size_t length) {
    if (!data) {
        return 0;
    }
    const unsigned char* p = (const unsigned char*)data;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < length; ++i) {
        hash ^= p[i];
        hash *= 16777619u;
    }
    return hash;
}

/* The shader families whose compiled permutations we need for the replacement
   map. Everything else is left alone so the log stays readable. */
bool IsTargetSource(const char* source) {
    if (!source) {
        return false;
    }
    static const char* names[] = {
        "DirectionalLightPixelShader",
        "DirectionalLightVertexShader",
        "PointLightPixelShader",
        "SpotLightPixelShader",
        "AmbientOcclusionShader",
        "NTUberPostProcessBlendPixelShader",
        "UberPostProcessBlendPixelShader",
    };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (strstr(source, names[i])) {
            return true;
        }
    }
    return false;
}

typedef void* (WINAPI *GetBufferPointerFn)(void*);
typedef DWORD (WINAPI *GetBufferSizeFn)(void*);

/* The engine compiles SM3 shaders here, then creates the D3D object from the
   result. Capture the exact compiler output plus the defines, so each cooked
   bytecode hash can be reproduced and later replaced. */
void CaptureCompiledShader(const char* functionName, const char* profile,
                           const MacroA* defines, void* buffer,
                           const char* source, UINT sourceLen, DWORD flags) {
    if (!buffer) {
        return;
    }
    void** vt = *(void***)buffer;
    if (!vt) {
        return;
    }
    GetBufferPointerFn getPointer = (GetBufferPointerFn)vt[3];
    GetBufferSizeFn getSize = (GetBufferSizeFn)vt[4];
    if (!getPointer || !getSize) {
        return;
    }
    const unsigned char* data = (const unsigned char*)getPointer(buffer);
    DWORD size = getSize(buffer);
    if (!data || size == 0 || size > 8u * 1024u * 1024u) {
        return;
    }

    uint32_t outHash = HashBytes(data, size);
    uint32_t shdrHash = 0;
    uint32_t shdrSize = 0;
    const unsigned char* shdrData = NULL;

    /* DXBC: fourcc, 16-byte hash, unknown, total size, chunk count, offsets. */
    if (size >= 32 && *(const unsigned*)(data) == 0x43425844) {
        unsigned total = *(const unsigned*)(data + 24);
        unsigned chunks = *(const unsigned*)(data + 28);
        if (total <= size && chunks < 64) {
            for (unsigned i = 0; i < chunks; ++i) {
                unsigned offset = *(const unsigned*)(data + 32 + i * 4);
                if (offset + 8 > size) {
                    break;
                }
                unsigned fourcc = *(const unsigned*)(data + offset);
                unsigned chunkSize = *(const unsigned*)(data + offset + 4);
                if (fourcc == 0x52444853u /* SHDR */ &&
                    offset + 8 + chunkSize <= size) {
                    shdrData = data + offset + 8;
                    shdrSize = chunkSize;
                    shdrHash = HashBytes(shdrData, shdrSize);
                    break;
                }
            }
        }
    }

    char defineText[700];
    FormatDefines(defines, defineText, sizeof(defineText));
    Log(EE_LEVEL_INFO,
        "shader: compiled entry=%s profile=%s flags=%08X src=%08X out=%08X "
        "outsize=%u shdr=%08X shdrsize=%u defines=%s",
        functionName ? functionName : "?", profile ? profile : "?",
        (unsigned)flags, HashSource(source, sourceLen), outHash, (unsigned)size,
        shdrHash, shdrSize, defineText);

    /* Save the token stream the D3D9 device will actually receive when the
       container is stripped, plus the full container for reference. */
    char modulePath[MAX_PATH] = {0};
    if (!GetModuleFileNameA(NULL, modulePath, MAX_PATH)) {
        return;
    }
    char* slash = strrchr(modulePath, '\\');
    if (!slash) {
        return;
    }
    *slash = '\0';
    char dir[MAX_PATH];
    _snprintf_s(dir, sizeof(dir), _TRUNCATE,
                "%s\\EnslavedEnhanced\\shaderprobe_dump", modulePath);
    CreateDirectoryA(dir, NULL);

    if (shdrData && shdrSize) {
        char file[MAX_PATH];
        _snprintf_s(file, sizeof(file), _TRUNCATE, "%s\\shdr_%08X.bin", dir,
                    shdrHash);
        HANDLE h = CreateFileA(file, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(h, shdrData, shdrSize, &written, NULL);
            CloseHandle(h);
        }
    }

    /* Save the full compiler output. This is the replacement blob: the engine
       hands exactly these bytes to CreatePixelShader/CreateVertexShader. */
    char outFile[MAX_PATH];
    _snprintf_s(outFile, sizeof(outFile), _TRUNCATE, "%s\\out_%08X.bin", dir,
                outHash);
    HANDLE outHandle = CreateFileA(outFile, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (outHandle != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(outHandle, data, size, &written, NULL);
        CloseHandle(outHandle);
    }

    /* Sidecar: the join key between this blob and the original shader. */
    char metaFile[MAX_PATH];
    _snprintf_s(metaFile, sizeof(metaFile), _TRUNCATE, "%s\\out_%08X.txt", dir,
                outHash);
    HANDLE meta = CreateFileA(metaFile, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (meta != INVALID_HANDLE_VALUE) {
        char metaText[1200];
        int metaLen = _snprintf_s(metaText, sizeof(metaText), _TRUNCATE,
                                  "entry=%s\nprofile=%s\nflags=%08X\nsrc=%08X\n"
                                  "defines=%s\n",
                                  functionName ? functionName : "?",
                                  profile ? profile : "?", (unsigned)flags,
                                  HashSource(source, sourceLen), defineText);
        if (metaLen > 0) {
            DWORD written = 0;
            WriteFile(meta, metaText, (DWORD)metaLen, &written, NULL);
        }
        CloseHandle(meta);
    }
}

/* One line per distinct source/entry/profile. The game compiles many variants;
   the hash + entry + profile is enough to identify the family. The compiler may
   run on worker threads, so the seen-list is guarded. */
uint32_t g_seen[512];
unsigned g_seenCount = 0;
CRITICAL_SECTION g_seenLock;
bool g_seenLockReady = false;
volatile LONG g_compileCount = 0;

bool SeenBefore(uint32_t key) {
    EnterCriticalSection(&g_seenLock);
    bool seen = false;
    for (unsigned i = 0; i < g_seenCount; ++i) {
        if (g_seen[i] == key) {
            seen = true;
            break;
        }
    }
    if (!seen && g_seenCount < (unsigned)(sizeof(g_seen) / sizeof(g_seen[0]))) {
        g_seen[g_seenCount++] = key;
    }
    LeaveCriticalSection(&g_seenLock);
    return seen;
}

typedef HRESULT (WINAPI *D3DXCompileShaderFn)(
    LPCSTR srcData, UINT srcDataLen, const MacroA* defines, void* include,
    LPCSTR functionName, LPCSTR profile, DWORD flags, void** shader,
    void** errorMessages, void** constantTable);

D3DXCompileShaderFn g_realD3DXCompileShader = NULL;

/* Temporary proof-of-reach injection (F-184). Off for the mapping run so the
   compiler output can be matched byte-for-byte against the cooked cache. */
const bool kInjectTint = false;

/* Injection test: tint the directional-light contribution so we can prove the
   modified source reaches the game's pipeline. This is temporary and will be
   replaced by the real contact-shadow / AO / post-process code. */
bool InjectDirectionalTint(const char* src, UINT len, std::string* out) {
    if (!src || !out) {
        return false;
    }
    std::string source = len ? std::string(src, len) : std::string(src);
    if (source.find("DirectionalLightPixelShader") == std::string::npos) {
        return false;
    }
    const char* marker =
        "OutColor = RETURN_COLOR(AccumulateSceneColor(OutColor));";
    const size_t pos = source.find(marker);
    if (pos == std::string::npos) {
        return false;
    }
    const char* replacement =
        "OutColor.rgb *= float3(1.0f, 0.35f, 0.35f); /* EE injection test */\n\t"
        "OutColor = RETURN_COLOR(AccumulateSceneColor(OutColor));";
    source.replace(pos, strlen(marker), replacement);
    *out = source;
    return true;
}

HRESULT WINAPI D3DXCompileShaderDetour(
    LPCSTR srcData, UINT srcDataLen, const MacroA* defines, void* include,
    LPCSTR functionName, LPCSTR profile, DWORD flags, void** shader,
    void** errorMessages, void** constantTable) {
    std::string modified;
    const char* effectiveSrc = srcData;
    UINT effectiveLen = srcDataLen;
    if (kInjectTint && srcData &&
        InjectDirectionalTint(srcData, srcDataLen, &modified)) {
        effectiveSrc = modified.c_str();
        effectiveLen = (UINT)modified.size();
        static bool loggedInjection = false;
        if (!loggedInjection) {
            loggedInjection = true;
            Log(EE_LEVEL_INFO,
                "shaderprobe: injected directional-light tint (len %u -> %u)",
                (unsigned)srcDataLen, effectiveLen);
        }
    }

    const uint32_t hash = HashSource(srcData, srcDataLen);
    const uint32_t key = hash ^ ((uint32_t)(uintptr_t)functionName >> 4) ^
                         ((uint32_t)(uintptr_t)profile >> 8);
    const unsigned compileNumber =
        (unsigned)InterlockedIncrement(&g_compileCount);
    if (compileNumber % 25 == 0) {
        char first[80];
        FirstLines(srcData, srcDataLen, first, sizeof(first));
        Log(EE_LEVEL_INFO,
            "shader: compile #%u entry=%s profile=%s \"%s\"", compileNumber,
            functionName ? functionName : "?", profile ? profile : "?", first);
    }
    if (!SeenBefore(key)) {
        char first[240];
        FirstLines(srcData, srcDataLen, first, sizeof(first));
        Log(EE_LEVEL_INFO,
            "shader: D3DXCompileShader entry=%s profile=%s len=%u hash=%08X text=\"%s\"",
            functionName ? functionName : "?", profile ? profile : "?",
            (unsigned)srcDataLen, hash, first);
        LogDefines(defines);
    }
    const HRESULT result = g_realD3DXCompileShader
                               ? g_realD3DXCompileShader(
                                     effectiveSrc, effectiveLen, defines, include,
                                     functionName, profile, flags, shader,
                                     errorMessages, constantTable)
                               : E_FAIL;
    if (FAILED(result)) {
        Log(EE_LEVEL_WARN, "shader: D3DXCompileShader entry=%s profile=%s failed 0x%08X",
            functionName ? functionName : "?", profile ? profile : "?",
            (unsigned)result);
    } else if (shader && *shader && IsTargetSource(srcData)) {
        CaptureCompiledShader(functionName, profile, defines, *shader, srcData,
                              srcDataLen, flags);
    }
    return result;
}

typedef HRESULT (WINAPI *D3DCompileFn)(
    LPCVOID srcData, SIZE_T srcDataSize, LPCSTR sourceName,
    const MacroW* defines, void* include, LPCSTR entrypoint, LPCSTR target,
    UINT flags1, UINT flags2, void** code, void** errorMessages);

D3DCompileFn g_realD3DCompile = NULL;

HRESULT WINAPI D3DCompileDetour(
    LPCVOID srcData, SIZE_T srcDataSize, LPCSTR sourceName,
    const MacroW* defines, void* include, LPCSTR entrypoint, LPCSTR target,
    UINT flags1, UINT flags2, void** code, void** errorMessages) {
    const uint32_t hash = HashSource(srcData, srcDataSize);
    const uint32_t key = hash ^ ((uint32_t)(uintptr_t)entrypoint >> 4) ^
                         ((uint32_t)(uintptr_t)target >> 8) ^ 0x9E3779B9u;
    if (!SeenBefore(key)) {
        char first[240];
        FirstLines((const char*)srcData, srcDataSize, first, sizeof(first));
        Log(EE_LEVEL_INFO,
            "shader: D3DCompile file=%s entry=%s target=%s len=%u hash=%08X text=\"%s\"",
            sourceName ? sourceName : "?", entrypoint ? entrypoint : "?",
            target ? target : "?", (unsigned)srcDataSize, hash, first);
        LogDefines((const MacroA*)defines);
    }
    const HRESULT result = g_realD3DCompile
                               ? g_realD3DCompile(
                                     srcData, srcDataSize, sourceName, defines,
                                     include, entrypoint, target, flags1, flags2,
                                     code, errorMessages)
                               : E_FAIL;
    if (FAILED(result)) {
        Log(EE_LEVEL_WARN, "shader: D3DCompile entry=%s target=%s failed 0x%08X",
            entrypoint ? entrypoint : "?", target ? target : "?",
            (unsigned)result);
    }
    return result;
}

}  // namespace

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(
    const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;
    InitializeCriticalSection(&g_seenLock);
    g_seenLockReady = true;

    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        return 0;
    }

    void* real = hook::PatchIat(mainModule, "d3dx9_41.dll",
                                "D3DXCompileShader",
                                (void*)&D3DXCompileShaderDetour);
    if (!real) {
        real = hook::PatchDelayIat(mainModule, "d3dx9_41.dll",
                                   "D3DXCompileShader",
                                   (void*)&D3DXCompileShaderDetour);
    }
    if (real) {
        g_realD3DXCompileShader = (D3DXCompileShaderFn)real;
        Log(EE_LEVEL_INFO, "shaderprobe: D3DXCompileShader hooked (real %p)",
            real);
    } else {
        Log(EE_LEVEL_WARN, "shaderprobe: D3DXCompileShader import not found");
    }

    /* D3DCompile is reached through D3DXCompileShader in this build. Do not
       probe for it here: PatchDelayIat would load unrelated d3dcompiler
       versions into the process for no benefit. */

    return 1;
}
