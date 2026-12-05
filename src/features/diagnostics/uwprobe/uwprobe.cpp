/* ---------------------------------------------------------------------------
   Enslaved Enhanced - ultrawide probe
   ---------------------------------------------------------------------------
   Development tool. It changes nothing: every call is passed straight through
   and what it finds goes to the loader's log.

   Why it exists
     At a 21:9 render size the world is reported as stretched, but the game's
     own projection builders that the loader already probes are not the ones
     the gameplay camera uses. This plugin reads the projection matrix that
     actually reaches Direct3D, so the answer comes from the renderer rather
     than from a guess about which source function builds it.

   What it prints
     - Every distinct projection-shaped matrix uploaded through
       IDirect3DDevice9::SetVertexShaderConstantF / SetPixelShaderConstantF,
       with m00, m11, m22 and m23 and the ratio m00/m11.
       A correct projection has m00/m11 == render width / render height.
       A 16:9 projection presented in a wider backbuffer shows up as
       m00/m11 == 1.7778 with a viewport that is wider than that.
     - The Direct3D viewport rectangle whenever it changes, so the two numbers
       can be compared directly.

   It recognises both storage orders UE3 uses: a row-major projection has
   m03 = m13 = m33 = 0 and |m23| = 1; a column-major one has
   m30 = m31 = m33 = 0 and |m32| = 1.

   Installed as `uwprobe.asi` and removed after the experiment. Off unless the
   file is present.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <d3d9.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "core/hook.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;

/* Counted from the Windows SDK's shared\d3d9.h. */
const int kVtableCreateDevice             = 16;
const int kVtableSetViewport              = 47;
const int kVtableSetVertexShaderConstantF = 94;
const int kVtableSetPixelShaderConstantF  = 109;

typedef IDirect3D9* (WINAPI *Direct3DCreate9Fn)(UINT sdkVersion);
typedef HRESULT (STDMETHODCALLTYPE *CreateDeviceFn)(IDirect3D9*, UINT, D3DDEVTYPE,
                                                    HWND, DWORD,
                                                    D3DPRESENT_PARAMETERS*,
                                                    IDirect3DDevice9**);
typedef HRESULT (STDMETHODCALLTYPE *SetViewportFn)(IDirect3DDevice9*,
                                                   const D3DVIEWPORT9*);
typedef HRESULT (STDMETHODCALLTYPE *SetConstantFn)(IDirect3DDevice9*, UINT,
                                                   const float*, UINT);

Direct3DCreate9Fn g_realDirect3DCreate9 = NULL;
CreateDeviceFn    g_realCreateDevice = NULL;
SetViewportFn     g_realSetViewport = NULL;
SetConstantFn     g_realSetVertexConstant = NULL;
SetConstantFn     g_realSetPixelConstant = NULL;

void Log(int level, const char* format, ...) {
    if (!g_api || !g_api->Log) {
        return;
    }
    char message[512];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(message, sizeof(message), _TRUNCATE, format, args);
    va_end(args);
    g_api->Log(level, message);
}

/* ---- matrix recognition --------------------------------------------------- */

struct SeenMatrix {
    float m00;
    float m11;
    float m23;
};

SeenMatrix g_seen[64];
int g_seenCount = 0;
int g_viewportReported = 0;

bool AlreadySeen(float m00, float m11, float m23) {
    for (int i = 0; i < g_seenCount; ++i) {
        if (fabsf(g_seen[i].m00 - m00) < 1e-4f &&
            fabsf(g_seen[i].m11 - m11) < 1e-4f &&
            fabsf(g_seen[i].m23 - m23) < 1e-4f) {
            return true;
        }
    }
    return false;
}

void ReportMatrix(const char* kind, UINT start, UINT index, float m00, float m11,
                  float m22, float m23, const char* order) {
    if (AlreadySeen(m00, m11, m23)) {
        return;
    }
    if (g_seenCount >= (int)(sizeof(g_seen) / sizeof(g_seen[0]))) {
        return;
    }
    g_seen[g_seenCount].m00 = m00;
    g_seen[g_seenCount].m11 = m11;
    g_seen[g_seenCount].m23 = m23;
    ++g_seenCount;

    const float ratio = (fabsf(m11) > 1e-9f) ? (m00 / m11) : 0.0f;
    Log(EE_LEVEL_INFO,
        "uwprobe: %s start=%u float4=%u (%s) m00=%.6f m11=%.6f m22=%.6f "
        "m23=%.6f m00/m11=%.4f",
        kind, start, index, order, m00, m11, m22, m23, ratio);
}

unsigned g_callCount = 0;

void ScanConstants(const char* kind, UINT start, const float* data, UINT count) {
    if (!g_api) {
        return;
    }
    ++g_callCount;

    /* Prove the detour is reached at all, and show the shape of the first few
       uploads so the projection can be recognised by eye if the automatic
       match is wrong. */
    if (g_callCount <= 3) {
        Log(EE_LEVEL_INFO, "uwprobe: %s call #%u start=%u count=%u", kind,
            g_callCount, start, count);
        if (data) {
            const UINT show = (count < 8) ? count : 8;
            for (UINT i = 0; i < show; ++i) {
                const float* v = data + (size_t)i * 4;
                Log(EE_LEVEL_INFO, "uwprobe:   [%u] %.4f %.4f %.4f %.4f", i,
                    v[0], v[1], v[2], v[3]);
            }
        }
    }
    if ((g_callCount % 2000) == 0) {
        Log(EE_LEVEL_INFO, "uwprobe: %s heartbeat calls=%u start=%u count=%u",
            kind, g_callCount, start, count);
    }

    if (!data || count < 4) {
        return;
    }

    for (UINT i = 0; i + 4 <= count; ++i) {
        const float* m = data + (size_t)i * 4;

        const bool rowMajor = fabsf(m[3]) < 1e-4f && fabsf(m[7]) < 1e-4f &&
                              fabsf(m[15]) < 1e-4f &&
                              fabsf(fabsf(m[11]) - 1.0f) < 1e-3f;
        const bool columnMajor = fabsf(m[12]) < 1e-4f && fabsf(m[13]) < 1e-4f &&
                                 fabsf(m[15]) < 1e-4f &&
                                 fabsf(fabsf(m[14]) - 1.0f) < 1e-3f;

        if (!rowMajor && !columnMajor) {
            continue;
        }
        const float m00 = m[0];
        const float m11 = m[5];
        if (fabsf(m00) < 1e-6f || fabsf(m11) < 1e-6f) {
            continue;
        }
        const float m22 = m[10];
        ReportMatrix(kind, start, i, m00, m11, m22,
                     rowMajor ? m[11] : m[14],
                     rowMajor ? "row-major" : "column-major");
    }
}

/* ---- detours -------------------------------------------------------------- */

HRESULT STDMETHODCALLTYPE SetViewportDetour(IDirect3DDevice9* device,
                                            const D3DVIEWPORT9* viewport) {
    if (viewport && g_viewportReported < 40) {
        static DWORD lastX = 0xFFFFFFFFu, lastY = 0xFFFFFFFFu;
        static DWORD lastW = 0xFFFFFFFFu, lastH = 0xFFFFFFFFu;
        if (viewport->X != lastX || viewport->Y != lastY ||
            viewport->Width != lastW || viewport->Height != lastH) {
            lastX = viewport->X;
            lastY = viewport->Y;
            lastW = viewport->Width;
            lastH = viewport->Height;
            ++g_viewportReported;
            Log(EE_LEVEL_INFO, "uwprobe: D3D viewport %u,%u %ux%u (aspect %.4f)",
                (unsigned)viewport->X, (unsigned)viewport->Y,
                (unsigned)viewport->Width, (unsigned)viewport->Height,
                viewport->Height ? (double)viewport->Width / viewport->Height : 0.0);
        }
    }
    return g_realSetViewport ? g_realSetViewport(device, viewport)
                             : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE SetVertexConstantDetour(IDirect3DDevice9* device,
                                                  UINT startRegister,
                                                  const float* data,
                                                  UINT vector4fCount) {
    ScanConstants("vs", startRegister, data, vector4fCount);
    return g_realSetVertexConstant
               ? g_realSetVertexConstant(device, startRegister, data, vector4fCount)
               : D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE SetPixelConstantDetour(IDirect3DDevice9* device,
                                                 UINT startRegister,
                                                 const float* data,
                                                 UINT vector4fCount) {
    ScanConstants("ps", startRegister, data, vector4fCount);
    return g_realSetPixelConstant
               ? g_realSetPixelConstant(device, startRegister, data, vector4fCount)
               : D3DERR_INVALIDCALL;
}

void HookDevice(IDirect3DDevice9* device) {
    if (!device) {
        return;
    }
    void** vtable = *(void***)device;
    if (!vtable) {
        return;
    }

    if (vtable[kVtableSetViewport] != (void*)&SetViewportDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableSetViewport,
                                           (void*)&SetViewportDetour);
        if (previous) {
            g_realSetViewport = (SetViewportFn)previous;
            Log(EE_LEVEL_INFO, "uwprobe: SetViewport hooked (real %p)", previous);
        }
    }
    if (vtable[kVtableSetVertexShaderConstantF] != (void*)&SetVertexConstantDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableSetVertexShaderConstantF,
                                           (void*)&SetVertexConstantDetour);
        if (previous) {
            g_realSetVertexConstant = (SetConstantFn)previous;
            Log(EE_LEVEL_INFO, "uwprobe: SetVertexShaderConstantF hooked (real %p)",
                previous);
        }
    }
    if (vtable[kVtableSetPixelShaderConstantF] != (void*)&SetPixelConstantDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableSetPixelShaderConstantF,
                                           (void*)&SetPixelConstantDetour);
        if (previous) {
            g_realSetPixelConstant = (SetConstantFn)previous;
            Log(EE_LEVEL_INFO, "uwprobe: SetPixelShaderConstantF hooked (real %p)",
                previous);
        }
    }
}

bool g_insideCreateDevice = false;

HRESULT STDMETHODCALLTYPE CreateDeviceDetour(IDirect3D9* self, UINT adapter,
                                             D3DDEVTYPE type, HWND window,
                                             DWORD behaviorFlags,
                                             D3DPRESENT_PARAMETERS* parameters,
                                             IDirect3DDevice9** device) {
    if (g_insideCreateDevice || !g_realCreateDevice) {
        return D3DERR_INVALIDCALL;
    }
    g_insideCreateDevice = true;
    const HRESULT result = g_realCreateDevice(self, adapter, type, window,
                                              behaviorFlags, parameters, device);
    g_insideCreateDevice = false;
    if (SUCCEEDED(result) && device && *device) {
        HookDevice(*device);
    }
    return result;
}

IDirect3D9* WINAPI Direct3DCreate9Detour(UINT sdkVersion) {
    IDirect3D9* direct3d = g_realDirect3DCreate9
                               ? g_realDirect3DCreate9(sdkVersion)
                               : NULL;
    if (!direct3d) {
        return NULL;
    }
    void** vtable = *(void***)direct3d;
    if (vtable && vtable[kVtableCreateDevice] != (void*)&CreateDeviceDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableCreateDevice,
                                           (void*)&CreateDeviceDetour);
        if (previous) {
            g_realCreateDevice = (CreateDeviceFn)previous;
        }
    }
    return direct3d;
}

} // namespace

/* Exported so the loader can find it by name. cdecl keeps the export name
   undecorated, which is what the loader looks up. */
extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    /* The main module is where Direct3DCreate9 is imported. Hooking the import
       table means the game's own call site is redirected without touching a
       single instruction of its code. */
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    void* previous = hook::PatchIat(mainModule, "d3d9.dll", "Direct3DCreate9",
                                    (void*)&Direct3DCreate9Detour);
    if (!previous) {
        Log(EE_LEVEL_ERROR,
            "uwprobe: Direct3DCreate9 is not in the import table of %08X - "
            "nothing hooked", (unsigned)mainModule);
        return 0;
    }
    g_realDirect3DCreate9 = (Direct3DCreate9Fn)previous;
    Log(EE_LEVEL_INFO, "uwprobe: Direct3DCreate9 hooked (real %p)", previous);
    return 1;
}
