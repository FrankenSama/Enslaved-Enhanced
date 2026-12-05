/* ---------------------------------------------------------------------------
   Enslaved Enhanced - display
   ---------------------------------------------------------------------------
   Applies the resolution, the refresh rate and the swap interval the player
   asked for, once, before the game has a world to break.

   Why it is built this way
     - The game's own Display Options menu resizes the game *while a world is
       loaded*, which stops the terrain being drawn (F-026) and leaves the frame
       rate pinned to 144 fps (F-027...F-029). It is a game bug with no
       workaround inside the menu, and F-032 showed the damage comes from the
       game's own render targets, not from the Direct3D reset.
     - The menu's choice never survives a restart either, because the game does
       not read the resolution back out of its ini at startup (F-024).

   So the resolution is applied at CreateDevice instead: that call happens once,
   at startup, when there is no world to damage, and it is the same path the
   game itself uses when it starts at the desktop resolution.

   What the pin is actually for (F-032 - measured, and not what it was built for)
     Refusing a size change does not protect the world. The game resizes its own
     render targets on the menu's path whether or not Direct3D follows, so the
     picture becomes a shrunken view in the corner of an unchanged backbuffer
     while the terrain is lost anyway. What the pin does do is keep the
     resolution the player chose: the game asks for the desktop mode again on
     every level load, which would otherwise undo the setting one screen after
     startup. That is why it stays, and it must not be described as a fix for
     the menu in the ini or anywhere else.

   What the pin alone could not do (F-044)
     Pinning the swap chain is not the same as pinning the picture. The game
     draws through its own viewport objects, and its reset helper resizes those
     before it asks Direct3D, so the swap chain came back at the player's size
     while the viewport stayed at the size the menu picked: a small picture in
     the corner of a full-size backbuffer. The viewports are now moved back to
     the pinned size as well - at Reset when a request was overridden, and over
     the first frames after startup, which has no Reset at all.

   Where the settings live
     display.ini, next to this plugin (EnslavedEnhanced\plugins\display.ini).
     It is written with the defaults the first time the plugin runs.

   What it hooks
     - Direct3DCreate9 in the main module's import table, exactly like the
       diagnostic plugin, so no instruction of the game is ever touched.
     - IDirect3D9::CreateDevice (vtable slot 16) to set the mode at startup.
     - IDirect3DDevice9::Reset (vtable slot 16) to keep the mode.
     - IDirect3DDevice9::Present (vtable slot 17) to watch the first frames
       after startup, where there is no Reset to correct.

   Everything fails open. If a mode is not one the driver offers, or the ini
   cannot be read, the game's own value is used and the log says so. There is
   no code path in here that can leave the game unable to start.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <d3d9.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

#include "core/hook.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;

/* ---- vtable slots ---------------------------------------------------------
   Counted from the Windows SDK's shared\d3d9.h. In IDirect3D9 the non-obvious
   one is CheckDeviceFormatConversion, which puts CreateDevice at 16.
   IDirect3DDevice9 : CreateAdditionalSwapChain 13, GetSwapChain 14,
                      GetNumberOfSwapChains 15, **Reset 16**, **Present 17**,
                      GetSamplerState 68, **SetSamplerState 69** */
const int kVtableCreateDevice    = 16;
const int kVtableReset           = 16;
const int kVtablePresent         = 17;
const int kVtableSetSamplerState = 69;

typedef IDirect3D9* (WINAPI *Direct3DCreate9Fn)(UINT sdkVersion);
typedef HRESULT (STDMETHODCALLTYPE *CreateDeviceFn)(IDirect3D9*, UINT, D3DDEVTYPE,
                                                     HWND, DWORD,
                                                     D3DPRESENT_PARAMETERS*,
                                                     IDirect3DDevice9**);
typedef HRESULT (STDMETHODCALLTYPE *ResetFn)(IDirect3DDevice9*,
                                             D3DPRESENT_PARAMETERS*);
typedef HRESULT (STDMETHODCALLTYPE *PresentFn)(IDirect3DDevice9*, const RECT*,
                                               const RECT*, HWND,
                                               const RGNDATA*);
typedef HRESULT (STDMETHODCALLTYPE *SetSamplerStateFn)(
    IDirect3DDevice9*, DWORD, D3DSAMPLERSTATETYPE, DWORD);

Direct3DCreate9Fn g_realDirect3DCreate9 = NULL;
CreateDeviceFn    g_realCreateDevice = NULL;
ResetFn           g_realReset = NULL;
PresentFn         g_realPresent = NULL;
SetSamplerStateFn g_realSetSamplerState = NULL;

struct Settings {
    bool     enabled;
    bool     autoResolution;         /* loader picks the monitor mode at boot */
    unsigned width;
    unsigned height;
    unsigned refreshHz;
    int      fullscreen;             /* -1 leave, 0 windowed, 1 fullscreen */
    bool     borderless;             /* windowed, no frame, monitor-sized */
    int      vsync;                  /* -1 leave, 0 immediate,    1 one      */
    bool     keepResolutionOnReset;
    bool     keepEngineSize;
    bool     borderlessFallback;     /* a fullscreen mode the display lacks
                                        becomes borderless at the render size */
    int      fovMode;                /* 0 leave alone, 1 Hor+ wider than 16:9 */
    float    baseFov;                /* the game's own horizontal FOV */
    int      fovStrength;            /* percent of the calculated widening */
    float    fovFixed;               /* > 0 forces this FOV in degrees */
    float    fovMax;                 /* ceiling for the Hor+ mapping */
    unsigned maxAnisotropy;          /* raise D3DSAMP_MAXANISOTROPY to this; 0/1 off */
};

/* The display defaults change nothing; the one quality default is 16x
   anisotropic filtering, and MaxAnisotropy=0 turns it off. */
Settings g_settings = { true, true, 0, 0, 0, -1, false, 0, true, true, true,
                        1, 65.0f, 100, 0.0f, 90.0f, 16 };

std::string g_iniPath;

/* The configured size after the adapter has been asked whether a fullscreen
   mode of that size exists. It is the same as Width/Height unless the request
   is above what the display offers, in which case it becomes a mode the driver
   really has (normally the desktop mode). A windowed chain is never clamped:
   rendering above the monitor size is a legitimate borderless choice, because
   Direct3D stretches the backbuffer to the window. */
unsigned g_effectiveWidth = 0;
unsigned g_effectiveHeight = 0;
bool g_fullscreenSizeChecked = false;

/* Set when the configured fullscreen size is not a mode the display has and
   BorderlessFallback is on: the chain is created windowed at the requested
   render size and the window covers the monitor, so a 4K render runs on a
   1080p/1440p panel with Direct3D stretching it. */
bool g_autoBorderless = false;

/* A windowed chain we own - either by request (Fullscreen=0) or because the
   fullscreen mode fell back to borderless. */
bool OwnsWindowedChain() {
    return g_settings.enabled &&
           (g_settings.fullscreen == 0 || g_autoBorderless);
}

/* Borderless styling applies to an explicit borderless request as well as the
   automatic fallback. */
bool WantsBorderless() {
    return g_settings.enabled &&
           (g_settings.borderless || g_autoBorderless);
}

/* The size the patch has decided the screen is. Recorded every time the game's
   display parameters are accepted; 0 means nothing has been decided yet and the
   detours change nothing. It is declared here because the fullscreen check
   corrects it before the first engine resize. */
unsigned g_activeWidth = 0;
unsigned g_activeHeight = 0;
/* Whether the swap chain the game last asked for is windowed. Borderless only
   applies to a windowed chain; the mode can change on Reset. */
bool g_activeWindowed = false;

/* The IDirect3D9 the game created. It is the only reliable way to ask the
   adapter which modes it offers, and it exists before the engine's first
   viewport resize (see Direct3DCreate9Detour). */
IDirect3D9* g_d3d9 = NULL;

/* ---- logging -------------------------------------------------------------- */
void Log(int level, const char* format, ...) {
    char buffer[1200];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, format, args);
    va_end(args);
    if (g_api && g_api->Log) {
        g_api->Log(level, buffer);
    }
}

const char* IntervalName(DWORD interval) {
    switch (interval) {
        case D3DPRESENT_INTERVAL_DEFAULT:   return "default";
        case D3DPRESENT_INTERVAL_ONE:       return "one (vsync)";
        case D3DPRESENT_INTERVAL_TWO:       return "two";
        case D3DPRESENT_INTERVAL_THREE:     return "three";
        case D3DPRESENT_INTERVAL_FOUR:      return "four";
        case D3DPRESENT_INTERVAL_IMMEDIATE: return "immediate (no vsync)";
        default:                            return "?";
    }
}

/* ---- Hor+ field of view ---------------------------------------------------
   The gameplay FOV is the float at [this+0x58], read through the property
   getter at RVA 0xA61550 (entry). The getter runs every frame.

   The game animates that field: gameplay sits around 65 degrees and cutscenes
   push it in and out for the cinematic framing. Pinning one value therefore
   kills the authored zooms (F-155). Instead every call does a live Hor+ map:

       fov(base) = 2 * atan( tan(base / 2) * aspect / (16/9) )

   `base` is whatever the game wrote for that moment, so a cutscene zoom of
   65 -> 30 becomes 81.4 -> 39.7 and keeps its relative framing. The value we
   return is written back for the camera's direct read; the last authored value
   is remembered so a repeat read (the field still holds our output) is not
   transformed a second time. At 16:9 and narrower the map is the identity and
   nothing is touched.
   --------------------------------------------------------------------------- */
typedef void (__fastcall *FovGetterFn)(void*, void*, void*, void*);

FovGetterFn g_realFovGetter = NULL;
float g_fovAspect = 0.0f;        /* 0 = leave the field alone */
float g_lastWrittenFov = 0.0f;   /* our previous output */
float g_lastAuthoredFov = 0.0f;  /* the game's value that produced it */

float HorPlusFov(float base, float aspect) {
    const float pi = 3.14159265358979f;
    const float sixteenNine = 16.0f / 9.0f;
    const float half = base * pi / 360.0f;   /* degrees -> half radians */
    return 2.0f * atanf(tanf(half) * aspect / sixteenNine) * 180.0f / pi;
}

void __fastcall FovGetterDetour(void* self, void* edx, void* arg1, void* arg2) {
    if (g_settings.enabled && g_settings.fovMode == 1 && self) {
        __try {
            float* field = (float*)((unsigned char*)self + 0x58);
            if (g_settings.fovFixed > 0.0f) {
                *field = g_settings.fovFixed;
            } else if (g_fovAspect > 0.0f) {
                const float current = *field;
                /* If the field still holds our own output the game has not
                   written a new value yet: reuse the authored one it came from
                   instead of transforming the output again. */
                const float base =
                    (g_lastAuthoredFov > 0.0f &&
                     fabsf(current - g_lastWrittenFov) < 0.01f)
                        ? g_lastAuthoredFov
                        : current;
                if (base > 0.5f) {
                    const float horPlus = HorPlusFov(base, g_fovAspect);
                    const float strength =
                        (float)g_settings.fovStrength / 100.0f;
                    float target = base + (horPlus - base) * strength;
                    if (target < 10.0f) {
                        target = 10.0f;
                    }
                    if (target > 170.0f) {
                        target = 170.0f;
                    }
                    /* The speed/boost effect pushes the authored FOV to about
                       90; a full Hor+ map there reaches ~107 and reads as a
                       fisheye. The ceiling keeps the authored 16:9 upper bound
                       as the widest the 21:9 view may get. */
                    if (target > g_settings.fovMax) {
                        target = g_settings.fovMax;
                    }
                    *field = target;
                    g_lastWrittenFov = target;
                    g_lastAuthoredFov = base;

                    static float loggedBase = -1.0f;
                    if (fabsf(base - loggedBase) > 2.0f) {
                        loggedBase = base;
                        Log(EE_LEVEL_INFO, "display: FOV base %.1f -> %.1f "
                            "(Hor+, aspect %.3f, %d%%)", base, target,
                            g_fovAspect, g_settings.fovStrength);
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    if (g_realFovGetter) {
        g_realFovGetter(self, edx, arg1, arg2);
    }
}

void UpdateFovState() {
    g_fovAspect = 0.0f;
    g_lastWrittenFov = 0.0f;
    g_lastAuthoredFov = 0.0f;
    if (!g_settings.enabled || g_settings.fovMode != 1) {
        return;
    }
    const unsigned w = g_activeWidth ? g_activeWidth : g_settings.width;
    const unsigned h = g_activeHeight ? g_activeHeight : g_settings.height;
    if (w == 0 || h == 0) {
        return;
    }
    const float aspect = (float)w / (float)h;
    /* 16:9 and narrower is the authored presentation: identity map. */
    if (aspect <= (16.0f / 9.0f) + 0.001f) {
        Log(EE_LEVEL_INFO, "display: field of view %ux%u (aspect %.4f) is 16:9 "
            "or narrower; the game's own FOV and cutscene zooms are untouched",
            w, h, aspect);
        return;
    }
    g_fovAspect = aspect;
    Log(EE_LEVEL_INFO, "display: field of view %ux%u (aspect %.4f): live Hor+ "
        "map, base %.1f -> %.2f, %d%%, ceiling %.1f", w, h, aspect,
        g_settings.baseFov, HorPlusFov(g_settings.baseFov, aspect),
        g_settings.fovStrength, g_settings.fovMax);
}

bool InstallFovHook(uintptr_t base) {
    if (!g_settings.enabled || g_settings.fovMode != 1) {
        Log(EE_LEVEL_INFO, "display: FovMode=0 - the game's own field of view is "
            "left alone");
        return true;
    }

    unsigned char* target = (unsigned char*)(base + 0x00A61550u);
    /* mov eax,[esp+4]; inc dword [eax+0x18] (7 bytes). */
    static const unsigned char expected[7] = {
        0x8B, 0x44, 0x24, 0x04, 0xFF, 0x40, 0x18
    };
    for (int i = 0; i < 7; ++i) {
        if (target[i] != expected[i]) {
            Log(EE_LEVEL_WARN, "display: %08X does not start like the FOV getter "
                "this was written against - the field of view is left alone",
                (unsigned)(uintptr_t)target);
            return false;
        }
    }

    void* trampoline = hook::InstallJmpHook(target, (void*)&FovGetterDetour, 7);
    if (!trampoline) {
        Log(EE_LEVEL_WARN, "display: could not hook the FOV getter - the field "
            "of view is left alone");
        return false;
    }
    g_realFovGetter = (FovGetterFn)trampoline;
    Log(EE_LEVEL_INFO, "display: FOV getter at %08X hooked (real %p); Hor+ on "
        "screens wider than 16:9, base %.1f", (unsigned)(uintptr_t)target,
        trampoline, g_settings.baseFov);
    return true;
}

void DescribeParameters(const char* where, const D3DPRESENT_PARAMETERS* p) {
    if (!p) {
        return;
    }
    Log(EE_LEVEL_INFO, "display: %s: %ux%u, %u backbuffer(s), %s, interval %s, "
        "refresh %uHz",
        where, p->BackBufferWidth, p->BackBufferHeight, p->BackBufferCount,
        p->Windowed ? "windowed" : "fullscreen",
        IntervalName(p->PresentationInterval), p->FullScreen_RefreshRateInHz);
}

/* ---- what the driver really offers ----------------------------------------
   The game's own menu list is 15 entries compiled into the executable, so it
   is not evidence that a mode exists. The adapter's mode list is. */
D3DFORMAT PickModeFormat(IDirect3D9* d3d, unsigned adapter) {
    if (d3d->GetAdapterModeCount(adapter, D3DFMT_X8R8G8B8) > 0) {
        return D3DFMT_X8R8G8B8;
    }
    return D3DFMT_A8R8G8B8;
}

bool ModeExists(IDirect3D9* d3d, unsigned adapter, unsigned width,
                unsigned height, unsigned refreshHz) {
    if (!d3d) {
        return false;
    }
    const D3DFORMAT format = PickModeFormat(d3d, adapter);
    const UINT count = d3d->GetAdapterModeCount(adapter, format);
    for (UINT index = 0; index < count; ++index) {
        D3DDISPLAYMODE mode;
        ZeroMemory(&mode, sizeof(mode));
        if (FAILED(d3d->EnumAdapterModes(adapter, format, index, &mode))) {
            continue;
        }
        if (mode.Width != width || mode.Height != height) {
            continue;
        }
        if (refreshHz == 0 || mode.RefreshRate == refreshHz) {
            return true;
        }
    }
    return false;
}

/* Written next to the warning, so the log answers "then what *can* I ask for?"
   without a second run. Empty when the size itself is not offered. */
std::string OfferedRefreshes(IDirect3D9* d3d, unsigned adapter, unsigned width,
                             unsigned height) {
    std::string result;
    if (!d3d) {
        return result;
    }
    const D3DFORMAT format = PickModeFormat(d3d, adapter);
    const UINT count = d3d->GetAdapterModeCount(adapter, format);
    for (UINT index = 0; index < count; ++index) {
        D3DDISPLAYMODE mode;
        ZeroMemory(&mode, sizeof(mode));
        if (FAILED(d3d->EnumAdapterModes(adapter, format, index, &mode))) {
            continue;
        }
        if (mode.Width != width || mode.Height != height) {
            continue;
        }
        char refresh[16];
        _snprintf_s(refresh, sizeof(refresh), _TRUNCATE, "%s%u", result.empty() ? "" : "/",
                    mode.RefreshRate);
        result += refresh;
    }
    return result;
}

/* The mode a fullscreen request falls back to when the display does not offer
   the requested size. The desktop mode is already in use, so it is always a
   real mode; if that cannot be read, the largest offered mode no bigger than
   the request is used, so an over-monitor size comes down rather than up.
   Without a fallback the caller must leave the game's own size alone. */
bool PickFallbackMode(IDirect3D9* d3d, unsigned adapter, unsigned width,
                      unsigned height, unsigned* outWidth, unsigned* outHeight) {
    if (!d3d || !outWidth || !outHeight) {
        return false;
    }

    D3DDISPLAYMODE desktop;
    ZeroMemory(&desktop, sizeof(desktop));
    if (SUCCEEDED(d3d->GetAdapterDisplayMode(adapter, &desktop)) &&
        desktop.Width > 0 && desktop.Height > 0 &&
        ModeExists(d3d, adapter, desktop.Width, desktop.Height, 0)) {
        *outWidth = desktop.Width;
        *outHeight = desktop.Height;
        return true;
    }

    const D3DFORMAT format = PickModeFormat(d3d, adapter);
    const UINT count = d3d->GetAdapterModeCount(adapter, format);
    const unsigned long long requestedArea =
        (unsigned long long)width * (unsigned long long)height;
    unsigned bestWidth = 0, bestHeight = 0;
    unsigned long long bestArea = 0;
    unsigned largestWidth = 0, largestHeight = 0;
    unsigned long long largestArea = 0;
    for (UINT index = 0; index < count; ++index) {
        D3DDISPLAYMODE mode;
        ZeroMemory(&mode, sizeof(mode));
        if (FAILED(d3d->EnumAdapterModes(adapter, format, index, &mode))) {
            continue;
        }
        if (mode.Width == 0 || mode.Height == 0) {
            continue;
        }
        const unsigned long long area =
            (unsigned long long)mode.Width * (unsigned long long)mode.Height;
        if (area > largestArea) {
            largestArea = area;
            largestWidth = mode.Width;
            largestHeight = mode.Height;
        }
        if (area <= requestedArea && area > bestArea) {
            bestArea = area;
            bestWidth = mode.Width;
            bestHeight = mode.Height;
        }
    }
    if (bestArea) {
        *outWidth = bestWidth;
        *outHeight = bestHeight;
        return true;
    }
    if (largestArea) {
        *outWidth = largestWidth;
        *outHeight = largestHeight;
        return true;
    }
    return false;
}

/* Decide the size the engine is allowed to believe before it performs its first
   resize. The engine's viewport resize is what rebuilds the projection and the
   HUD canvas, so handing it a fullscreen size the display does not have leaves
   every later CreateDevice attempt impossible and the game never starts. The
   check is done once, as soon as the game has an IDirect3D9. Windowed requests
   are never clamped. */
void ValidateConfiguredFullscreenMode(IDirect3D9* d3d, bool fullscreen) {
    if (g_fullscreenSizeChecked || !d3d || !fullscreen) {
        return;
    }
    if (!g_settings.enabled || g_settings.width == 0 || g_settings.height == 0) {
        return;
    }

    g_fullscreenSizeChecked = true;
    g_effectiveWidth = g_settings.width;
    g_effectiveHeight = g_settings.height;

    if (!ModeExists(d3d, 0, g_effectiveWidth, g_effectiveHeight, 0)) {
        if (g_settings.borderlessFallback) {
            /* Preferred fallback: keep the requested render size and present it
               in a monitor-sized window. This is how a 4K render runs on a
               1080p or 1440p panel; a fullscreen fallback would have to drop to
               the panel's own mode and lose the higher resolution entirely. */
            g_autoBorderless = true;
            Log(EE_LEVEL_WARN, "display: this display has no %ux%u fullscreen "
                "mode - using a borderless window at that size instead, "
                "stretched to the monitor. Set BorderlessFallback=0 in "
                "display.ini to use the desktop mode in fullscreen instead.",
                g_effectiveWidth, g_effectiveHeight);
        } else {
            unsigned fallbackWidth = 0, fallbackHeight = 0;
            if (PickFallbackMode(d3d, 0, g_effectiveWidth, g_effectiveHeight,
                                 &fallbackWidth, &fallbackHeight)) {
                Log(EE_LEVEL_WARN, "display: this display has no %ux%u fullscreen "
                    "mode - using %ux%u instead. Width/Height in display.ini are "
                    "left as written; set them to a mode the display offers to use "
                    "the larger size.",
                    g_effectiveWidth, g_effectiveHeight, fallbackWidth, fallbackHeight);
                g_effectiveWidth = fallbackWidth;
                g_effectiveHeight = fallbackHeight;
            } else {
                Log(EE_LEVEL_WARN, "display: this display has no %ux%u fullscreen "
                    "mode and no safe fallback was found - the game's own resolution "
                    "will be used instead.",
                    g_effectiveWidth, g_effectiveHeight);
                g_effectiveWidth = 0;
                g_effectiveHeight = 0;
            }
        }
    }

    g_activeWidth = g_effectiveWidth;
    g_activeHeight = g_effectiveHeight;
}

/* ---- applying the settings ------------------------------------------------ */
bool ApplyDisplaySettings(IDirect3D9* d3d, unsigned adapter,
                          D3DPRESENT_PARAMETERS* p, const char* where) {
    if (!p) {
        return false;
    }
    bool changed = false;

    if (g_autoBorderless) {
        if (p->Windowed != TRUE) {
            Log(EE_LEVEL_INFO, "display: %s: %s -> windowed (borderless fallback "
                "for a fullscreen mode this display does not have)", where,
                p->Windowed ? "windowed" : "fullscreen");
            p->Windowed = TRUE;
            changed = true;
        }
    } else if (g_settings.fullscreen >= 0) {
        const BOOL want = g_settings.fullscreen ? FALSE : TRUE;
        if (p->Windowed != want) {
            Log(EE_LEVEL_INFO, "display: %s: %s -> %s", where,
                p->Windowed ? "windowed" : "fullscreen",
                want ? "windowed" : "fullscreen");
            p->Windowed = want;
            changed = true;
        }
    }

    const bool fullscreen = (p->Windowed == FALSE);

    /* A windowed chain uses the configured size as written (above-monitor
       rendering is the point of borderless); a fullscreen chain uses the size
       the adapter was proven to have. */
    const unsigned wantWidth = fullscreen ? g_effectiveWidth : g_settings.width;
    const unsigned wantHeight = fullscreen ? g_effectiveHeight : g_settings.height;

    if (wantWidth > 0 && wantHeight > 0) {
        if (p->BackBufferWidth == wantWidth &&
            p->BackBufferHeight == wantHeight) {
            Log(EE_LEVEL_INFO, "display: %s: resolution is already %ux%u", where,
                wantWidth, wantHeight);
        } else if (!fullscreen) {
            /* A window may be any size it likes; there is nothing to check. */
            Log(EE_LEVEL_INFO, "display: %s: resolution %ux%u -> %ux%u (windowed)",
                where, p->BackBufferWidth, p->BackBufferHeight,
                wantWidth, wantHeight);
            p->BackBufferWidth = wantWidth;
            p->BackBufferHeight = wantHeight;
            changed = true;
        } else if (ModeExists(d3d, adapter, wantWidth, wantHeight,
                              g_settings.refreshHz)) {
            Log(EE_LEVEL_INFO, "display: %s: resolution %ux%u -> %ux%u", where,
                p->BackBufferWidth, p->BackBufferHeight,
                wantWidth, wantHeight);
            p->BackBufferWidth = wantWidth;
            p->BackBufferHeight = wantHeight;
            changed = true;
        } else {
            const std::string refreshes = OfferedRefreshes(
                d3d, adapter, wantWidth, wantHeight);
            if (refreshes.empty()) {
                Log(EE_LEVEL_WARN, "display: %s: adapter %u does not offer %ux%u at "
                    "all - keeping the game's %ux%u. Check Width/Height in display.ini.",
                    where, adapter, wantWidth, wantHeight,
                    p->BackBufferWidth, p->BackBufferHeight);
            } else {
                Log(EE_LEVEL_WARN, "display: %s: adapter %u offers %ux%u at %sHz, not "
                    "at %uHz - keeping the game's %ux%u.",
                    where, adapter, wantWidth, wantHeight,
                    refreshes.c_str(), g_settings.refreshHz,
                    p->BackBufferWidth, p->BackBufferHeight);
            }
        }
    }

    /* The incoming size can itself be impossible when the game's own menu (or a
       stale ini value) asks for a fullscreen mode above the panel. Creating the
       device with it fails and the game never appears, so a fullscreen request
       whose size the adapter does not have is moved to a real mode. The engine
       has already been handed g_activeWidth/Height by then, so this is the last
       line of defence rather than the normal path. */
    if (fullscreen &&
        !ModeExists(d3d, adapter, p->BackBufferWidth, p->BackBufferHeight, 0)) {
        unsigned fallbackWidth = 0, fallbackHeight = 0;
        if (PickFallbackMode(d3d, adapter, p->BackBufferWidth,
                             p->BackBufferHeight, &fallbackWidth,
                             &fallbackHeight)) {
            Log(EE_LEVEL_WARN, "display: %s: the game asked for a %ux%u fullscreen "
                "mode this display does not have - using %ux%u instead.",
                where, p->BackBufferWidth, p->BackBufferHeight,
                fallbackWidth, fallbackHeight);
            p->BackBufferWidth = fallbackWidth;
            p->BackBufferHeight = fallbackHeight;
            changed = true;
        }
    }

    if (!fullscreen) {
        if (p->FullScreen_RefreshRateInHz != 0) {
            Log(EE_LEVEL_INFO, "display: %s: refresh %uHz -> 0 (windowed)", where,
                p->FullScreen_RefreshRateInHz);
            p->FullScreen_RefreshRateInHz = 0;
            changed = true;
        }
    } else if (g_settings.refreshHz > 0 &&
               p->FullScreen_RefreshRateInHz != g_settings.refreshHz) {
        if (ModeExists(d3d, adapter, p->BackBufferWidth, p->BackBufferHeight,
                       g_settings.refreshHz)) {
            Log(EE_LEVEL_INFO, "display: %s: refresh %uHz -> %uHz", where,
                p->FullScreen_RefreshRateInHz, g_settings.refreshHz);
            p->FullScreen_RefreshRateInHz = g_settings.refreshHz;
            changed = true;
        } else {
            const std::string refreshes = OfferedRefreshes(
                d3d, adapter, p->BackBufferWidth, p->BackBufferHeight);
            Log(EE_LEVEL_WARN, "display: %s: %ux%u is not offered at %uHz (offered: "
                "%sHz) - keeping the game's %uHz.",
                where, p->BackBufferWidth, p->BackBufferHeight, g_settings.refreshHz,
                refreshes.c_str(), p->FullScreen_RefreshRateInHz);
        }
    }

    if (g_settings.vsync >= 0) {
        const DWORD want = g_settings.vsync ? D3DPRESENT_INTERVAL_ONE
                                           : D3DPRESENT_INTERVAL_IMMEDIATE;
        if (p->PresentationInterval != want) {
            Log(EE_LEVEL_INFO, "display: %s: swap interval %s -> %s", where,
                IntervalName(p->PresentationInterval), IntervalName(want));
            p->PresentationInterval = want;
            changed = true;
        }
    }

    return changed;
}

void ApplyResetSettings(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* p,
                        const char* where) {
    if (!p) {
        return;
    }

    /* The size is pinned, but not because that protects the world - F-032
       measured the opposite. The game resizes its own render targets on the
       menu path no matter what Direct3D does, so refusing the size change
       leaves an unchanged backbuffer showing a shrunken picture in the corner,
       and the terrain is lost regardless.

       The pin earns its place a different way: the game asks for the *desktop*
       mode again on every level load (F-032), which would undo the player's
       choice a screen after startup. Refusing that is exactly right, because on
       that path the game's own render targets do not change - only Direct3D
       was about to. */
    if (g_settings.keepResolutionOnReset) {
        D3DPRESENT_PARAMETERS current;
        ZeroMemory(&current, sizeof(current));
        bool haveCurrent = false;

        IDirect3DSwapChain9* chain = NULL;
        if (SUCCEEDED(device->GetSwapChain(0, &chain)) && chain) {
            haveCurrent = SUCCEEDED(chain->GetPresentParameters(&current));
            chain->Release();
        }

        if (haveCurrent &&
            (p->BackBufferWidth != current.BackBufferWidth ||
             p->BackBufferHeight != current.BackBufferHeight)) {
            Log(EE_LEVEL_WARN, "display: %s asked for %ux%u while the game is "
                "running at %ux%u - keeping %ux%u.",
                where, p->BackBufferWidth, p->BackBufferHeight,
                current.BackBufferWidth, current.BackBufferHeight,
                current.BackBufferWidth, current.BackBufferHeight);
            Log(EE_LEVEL_WARN, "display: the engine resized its own viewport before "
                "asking Direct3D; the renderer is being moved back to %ux%u (F-044). "
                "If the world loses its ground, that is the engine's own damage "
                "(KI-014) and a checkpoint reload repairs it. If the game asked for "
                "the desktop mode by itself, there is nothing to move and this is "
                "routine.",
                current.BackBufferWidth, current.BackBufferHeight);
            p->BackBufferWidth = current.BackBufferWidth;
            p->BackBufferHeight = current.BackBufferHeight;
        }
    }

    if (g_settings.vsync >= 0) {
        const DWORD want = g_settings.vsync ? D3DPRESENT_INTERVAL_ONE
                                           : D3DPRESENT_INTERVAL_IMMEDIATE;
        if (p->PresentationInterval != want) {
            Log(EE_LEVEL_INFO, "display: %s: swap interval %s -> %s", where,
                IntervalName(p->PresentationInterval), IntervalName(want));
            p->PresentationInterval = want;
        }
    }

    if (p->Windowed) {
        if (p->FullScreen_RefreshRateInHz != 0) {
            p->FullScreen_RefreshRateInHz = 0;
        }
    } else if (g_settings.refreshHz > 0 &&
               p->FullScreen_RefreshRateInHz != g_settings.refreshHz) {
        Log(EE_LEVEL_INFO, "display: %s: refresh %uHz -> %uHz", where,
            p->FullScreen_RefreshRateInHz, g_settings.refreshHz);
        p->FullScreen_RefreshRateInHz = g_settings.refreshHz;
    }
}

/* The FD3D9Device vtable is the class check HookDevice uses. The old renderer
   viewport reconciliation (F-044/F-045) was retired once the engine's own resize
   request was rewritten (F-046/F-049): the engine never asks for the wrong size
   any more, so there is nothing to correct afterwards. */
const uintptr_t kRvaDeviceVtable = 0x01CA7298;

/* Recorded by EEPluginInitialize; the RVAs above are relative to it. */
uintptr_t g_mainBase = 0;

/* ---- the size the engine itself believes (F-046) ---------------------------
   F-045 proved where the fault is. Moving FD3D9Viewport (the renderer's own
   view; SizeX at +0x10) makes the 3D scene cover the backbuffer, but the engine
   keeps its own idea of the screen somewhere else - the object that owns that
   renderer view, whose SizeX is at +0x50 and SizeY at +0x54. The projection and
   the HUD canvas are both rebuilt from *that* number, which is why they stayed
   at 800x600 while the world stretched over 2560x1440.

   So the size has to be corrected before the engine writes it down, not after.
   Two entries carry the game's decision:

     - the engine's viewport resize entry, RVA 0x003C4640,
       `SetSize(INT bDestroy, INT Width, INT Height, INT bFullscreen)`,
       which stores Width/Height into +0x50/+0x54 and then drives the renderer;
     - the renderer's ResizeViewport, slot 54 (+0xD8) of the FD3D9Device
       vtable, RVA 0x0117E890, which writes the renderer view and starts the
       device reset.

   Both are wrapped: whatever size the game asks for, the engine is handed the
   size this patch has already decided on. The engine then performs its whole
   resize with one number, so the projection, the HUD canvas and the swap chain
   cannot disagree.

   Only fullscreen requests are rewritten. A windowed request is the size of the
   window, and forcing a larger viewport into a smaller window would crop the
   picture rather than fix it; the game passes the new fullscreen state as its
   last argument, so that is what decides.

   The viewport entry is not virtual and has no callers outside the renderer, so
   it can only be reached with a jump at its first instruction. Its first seven
   bytes are `push -1` and `push <scope table>` - two immediates, no branch and
   nothing that depends on where it sits - so they are safe to move verbatim
   into a trampoline. Both installations are done at plugin start, before the
   game has created a device or another thread that could be inside them. */
const uintptr_t kRvaFrameSetSize = 0x003C4640;
const size_t    kFrameSetSizeBytes = 7;
const int       kVtableDeviceResizeViewport = 54;

typedef void (__fastcall *FrameSetSizeFn)(void* self, void* unused, int destroy,
                                          int width, int height, int fullscreen);
typedef void (__fastcall *ResizeViewportFn)(void* self, void* unused,
                                            void* viewport, int width, int height,
                                            int fullscreen);

FrameSetSizeFn   g_realFrameSetSize = NULL;
ResizeViewportFn g_realResizeViewport = NULL;

bool SameSize(int width, int height) {
    return (unsigned)width == g_activeWidth && (unsigned)height == g_activeHeight;
}

/* Both of these are __thiscall in the game: `this` arrives in ecx and the rest
   on the stack. A free function cannot be declared __thiscall, so they are
   declared __fastcall and given a second argument for edx that both the
   wrappers and the originals simply overwrite. The stack and the callee's
   `ret 0x10` are identical either way. */
void __fastcall FrameSetSizeDetour(void* self, void* unused, int destroy,
                                   int width, int height, int fullscreen) {
    static bool firstCallLogged = false;
    if (!firstCallLogged) {
        firstCallLogged = true;
        Log(EE_LEVEL_INFO, "display: the engine resized its viewport for the "
            "first time: object %08X, %dx%d, %s, destroy=%d",
            (unsigned)(uintptr_t)self, width, height,
            fullscreen ? "fullscreen" : "windowed", destroy);
    }

    const bool windowedOwned = OwnsWindowedChain();
    const bool rewriteSize = windowedOwned || fullscreen != 0;
    if (windowedOwned) {
        fullscreen = 0;
    }
    if (g_settings.enabled && fullscreen != 0) {
        ValidateConfiguredFullscreenMode(g_d3d9, true);
    }
    if (g_settings.enabled && g_settings.keepEngineSize && destroy == 0 &&
        rewriteSize && g_activeWidth && g_activeHeight && width > 0 &&
        height > 0 && !SameSize(width, height)) {
        Log(EE_LEVEL_WARN, "display: the engine asked its viewport for %dx%d; "
            "giving it %ux%u instead (F-046)", width, height, g_activeWidth,
            g_activeHeight);
        width = (int)g_activeWidth;
        height = (int)g_activeHeight;
    }
    if (g_realFrameSetSize) {
        g_realFrameSetSize(self, unused, destroy, width, height, fullscreen);
    }
}

void __fastcall ResizeViewportDetour(void* self, void* unused, void* viewport,
                                     int width, int height, int fullscreen) {
    static bool firstCallLogged = false;
    if (!firstCallLogged) {
        firstCallLogged = true;
        Log(EE_LEVEL_INFO, "display: the engine resized its Direct3D viewport for "
            "the first time: viewport %08X, %dx%d, %s",
            (unsigned)(uintptr_t)viewport, width, height,
            fullscreen ? "fullscreen" : "windowed");
    }

    const bool windowedOwned = OwnsWindowedChain();
    const bool rewriteSize = windowedOwned || fullscreen != 0;
    if (windowedOwned) {
        fullscreen = 0;
    }
    if (g_settings.enabled && fullscreen != 0) {
        ValidateConfiguredFullscreenMode(g_d3d9, true);
    }
    if (g_settings.enabled && g_settings.keepEngineSize && rewriteSize &&
        g_activeWidth && g_activeHeight && width > 0 && height > 0 &&
        !SameSize(width, height)) {
        Log(EE_LEVEL_WARN, "display: the engine asked the renderer for a %dx%d "
            "viewport; using %ux%u instead (F-046)", width, height,
            g_activeWidth, g_activeHeight);
        width = (int)g_activeWidth;
        height = (int)g_activeHeight;
    }
    if (g_realResizeViewport) {
        g_realResizeViewport(self, unused, viewport, width, height, fullscreen);
    }
}

bool InstallFrameSetSizeHook() {
    if (!g_mainBase) {
        Log(EE_LEVEL_WARN, "display: no main module base - not hooking the "
            "engine's viewport resize entry");
        return false;
    }

    unsigned char* target = (unsigned char*)(g_mainBase + kRvaFrameSetSize);

    /* 6A FF              push -1
       68 xx xx xx xx     push <scope table>
       64 A1 00 00 00 00  mov  eax, fs:[0]      <- the byte after the jump */
    if (target[0] != 0x6A || target[1] != 0xFF || target[2] != 0x68 ||
        target[7] != 0x64 || target[8] != 0xA1) {
        Log(EE_LEVEL_ERROR, "display: %08X does not start like the viewport "
            "resize entry this was written against - not hooking it. The "
            "game's own resolution choice will win.",
            (unsigned)(uintptr_t)target);
        return false;
    }

    void* trampoline = hook::InstallJmpHook(target, (void*)&FrameSetSizeDetour,
                                            kFrameSetSizeBytes);
    if (!trampoline) {
        Log(EE_LEVEL_ERROR, "display: could not hook the engine's viewport "
            "resize entry. The game's own resolution choice will win.");
        return false;
    }

    g_realFrameSetSize = (FrameSetSizeFn)trampoline;
    Log(EE_LEVEL_INFO, "display: the engine's viewport resize entry at %08X is "
        "hooked (original %p)", (unsigned)(uintptr_t)target, trampoline);
    return true;
}

bool InstallResizeViewportHook() {
    if (!g_mainBase) {
        return false;
    }

    void** vtable = (void**)(g_mainBase + kRvaDeviceVtable);
    void* previous = hook::PatchVtable(vtable, kVtableDeviceResizeViewport,
                                       (void*)&ResizeViewportDetour);
    if (!previous) {
        Log(EE_LEVEL_WARN, "display: could not hook the renderer's "
            "ResizeViewport - the picture may still jump to a corner");
        return false;
    }
    if (!g_realResizeViewport) {
        g_realResizeViewport = (ResizeViewportFn)previous;
    }
    Log(EE_LEVEL_INFO, "display: the renderer's ResizeViewport (slot %d of %p) "
        "is hooked (original %p)", kVtableDeviceResizeViewport, (void*)vtable,
        previous);
    return true;
}

/* ---- hooks ---------------------------------------------------------------- */
bool g_insideCreateDevice = false;
bool g_insideReset = false;

/* A windowed swap chain presents into the window's client area. The game
   creates a fullscreen WS_POPUP window, so flipping Direct3D's Windowed flag
   alone leaves a fullscreen-looking window - which is why "windowed" appeared
   to do nothing. This gives it a normal frame and a client area exactly the
   backbuffer size. */
void ApplyWindowedStyle(HWND window, unsigned width, unsigned height) {
    if (!window || width == 0 || height == 0) {
        return;
    }
    const LONG style = GetWindowLongA(window, GWL_STYLE);
    const LONG wanted = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    const bool frameWrong = (style & WS_POPUP) != 0 || (style & WS_CAPTION) == 0;

    RECT client;
    const bool sizeWrong = !GetClientRect(window, &client) ||
        (unsigned)(client.right - client.left) != width ||
        (unsigned)(client.bottom - client.top) != height;
    if (!frameWrong && !sizeWrong) {
        return;
    }

    if (frameWrong) {
        SetWindowLongA(window, GWL_STYLE, wanted);
    }
    RECT frame = { 0, 0, (LONG)width, (LONG)height };
    AdjustWindowRect(&frame, wanted, FALSE);
    SetWindowPos(window, NULL, 0, 0, frame.right - frame.left,
                 frame.bottom - frame.top,
                 SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(window, SW_SHOW);
    ClipCursor(NULL);
    Log(EE_LEVEL_INFO, "display: window set to %ux%u with a normal frame", width,
        height);
}

/* The monitor the game window is on, in physical pixels. A borderless window
   uses the full monitor rect, not the work area, so the taskbar's strip is part
   of the picture and a resolution change never changes the window size. */
bool MonitorRect(HWND window, RECT* rect) {
    if (!window || !rect) {
        return false;
    }
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info;
    ZeroMemory(&info, sizeof(info));
    info.cbSize = sizeof(info);
    if (monitor && GetMonitorInfoA(monitor, &info)) {
        *rect = info.rcMonitor;
    } else {
        rect->left = 0;
        rect->top = 0;
        rect->right = GetSystemMetrics(SM_CXSCREEN);
        rect->bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    return rect->right > rect->left && rect->bottom > rect->top;
}

/* A windowed swap chain presents into the client area and Direct3D stretches
   the backbuffer to it. Keeping the client area at the full monitor while the
   backbuffer stays at the render resolution is therefore a borderless mode
   whose window size is independent of the resolution. */
HWND g_borderlessWindow = NULL;
WNDPROC g_borderlessOriginalProc = NULL;
void InstallBorderlessSubclass(HWND window);
LRESULT CALLBACK BorderlessWndProc(HWND window, UINT message, WPARAM wParam,
                                   LPARAM lParam);

void ApplyBorderlessStyle(HWND window, unsigned renderWidth,
                          unsigned renderHeight) {
    if (!window) {
        return;
    }
    InstallBorderlessSubclass(window);
    RECT target;
    if (!MonitorRect(window, &target)) {
        return;
    }

    const LONG wanted = WS_POPUP | WS_VISIBLE;
    const LONG style = GetWindowLongA(window, GWL_STYLE);
    const bool styleWrong = (style & WS_POPUP) == 0 ||
                            (style & WS_CAPTION) != 0 ||
                            (style & WS_THICKFRAME) != 0;

    RECT current;
    const bool rectWrong = !GetWindowRect(window, &current) ||
        current.left != target.left || current.top != target.top ||
        (current.right - current.left) != (target.right - target.left) ||
        (current.bottom - current.top) != (target.bottom - target.top);
    if (!styleWrong && !rectWrong) {
        return;
    }

    if (styleWrong) {
        SetWindowLongA(window, GWL_STYLE, wanted);
    }
    SetWindowPos(window, NULL, target.left, target.top,
                 target.right - target.left, target.bottom - target.top,
                 SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    ClipCursor(NULL);

    /* Correcting a fight every frame would fill the log; report it at most
       every five seconds, which is enough to see whether it is still happening. */
    static DWORD lastLog = 0;
    const DWORD now = GetTickCount();
    if (now - lastLog > 5000) {
        lastLog = now;
        Log(EE_LEVEL_INFO, "display: borderless window %ux%u at %ld,%ld "
            "(render %ux%u)", (unsigned)(target.right - target.left),
            (unsigned)(target.bottom - target.top), target.left, target.top,
            renderWidth, renderHeight);
    }
}

/* The game re-applies its own frame and size on level loads and focus changes;
   correcting it once a second leaves a title bar flashing in between. This
   subclass stops the changes before Windows applies them: the style is always
   a popup, the window position and size are always the monitor, and the window
   is topmost only while the game is the active application, so the taskbar is
   covered in play and available when the player alt-tabs away. */
LRESULT CALLBACK BorderlessWndProc(HWND window, UINT message, WPARAM wParam,
                                   LPARAM lParam) {
    switch (message) {
        case WM_STYLECHANGING:
            if (wParam == GWL_STYLE && lParam) {
                STYLESTRUCT* style = (STYLESTRUCT*)lParam;
                style->styleNew = WS_POPUP | WS_VISIBLE;
            }
            break;

        case WM_NCCALCSIZE:
            /* No non-client area, whatever style the game tried to apply. */
            if (wParam) {
                return 0;
            }
            break;

        case WM_WINDOWPOSCHANGING: {
            WINDOWPOS* position = (WINDOWPOS*)lParam;
            RECT target;
            if (position && !IsIconic(window) &&
                !(position->flags & SWP_HIDEWINDOW) &&
                MonitorRect(window, &target)) {
                if (!(position->flags & SWP_NOMOVE)) {
                    position->x = target.left;
                    position->y = target.top;
                }
                if (!(position->flags & SWP_NOSIZE)) {
                    position->cx = target.right - target.left;
                    position->cy = target.bottom - target.top;
                }
            }
            break;
        }

        case WM_ACTIVATEAPP:
            if (wParam) {
                SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            } else {
                SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            break;

        case WM_GETMINMAXINFO: {
            MINMAXINFO* info = (MINMAXINFO*)lParam;
            RECT target;
            if (info && MonitorRect(window, &target)) {
                info->ptMaxTrackSize.x = target.right - target.left;
                info->ptMaxTrackSize.y = target.bottom - target.top;
            }
            break;
        }

        case WM_NCDESTROY:
            if (g_borderlessOriginalProc) {
                SetWindowLongPtrA(window, GWLP_WNDPROC,
                                  (LONG_PTR)g_borderlessOriginalProc);
            }
            g_borderlessWindow = NULL;
            g_borderlessOriginalProc = NULL;
            break;
    }

    if (g_borderlessOriginalProc) {
        return CallWindowProcA(g_borderlessOriginalProc, window, message,
                               wParam, lParam);
    }
    return DefWindowProcA(window, message, wParam, lParam);
}

void InstallBorderlessSubclass(HWND window) {
    if (!window) {
        return;
    }
    WNDPROC current = (WNDPROC)GetWindowLongPtrA(window, GWLP_WNDPROC);
    if (current == BorderlessWndProc) {
        g_borderlessWindow = window;
        return;
    }
    /* Install once per window. Re-subclassing a procedure that may itself call
       the previous one would make the chain call back into this global original
       pointer and recurse. If the game ever replaces its procedure, the
       once-a-second Present check still restores the style and rect. */
    if (g_borderlessWindow == window) {
        return;
    }

    g_borderlessWindow = window;
    g_borderlessOriginalProc = current;
    SetWindowLongPtrA(window, GWLP_WNDPROC, (LONG_PTR)BorderlessWndProc);
    Log(EE_LEVEL_INFO, "display: borderless window subclass installed "
        "(previous procedure %p)", (void*)current);

    /* If the subclass was installed after the game was already active, no
       WM_ACTIVATEAPP will arrive, so cover the taskbar now. */
    if (GetForegroundWindow() == window) {
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

void HookDevice(IDirect3DDevice9* device);

HRESULT STDMETHODCALLTYPE CreateDeviceDetour(IDirect3D9* self, UINT adapter,
                                             D3DDEVTYPE type, HWND window,
                                             DWORD behaviorFlags,
                                             D3DPRESENT_PARAMETERS* parameters,
                                             IDirect3DDevice9** device) {
    if (g_insideCreateDevice) {
        Log(EE_LEVEL_ERROR, "display: CreateDevice re-entered - the recorded "
            "original is our own detour. Refusing to recurse.");
        return D3DERR_INVALIDCALL;
    }
    if (!g_realCreateDevice) {
        Log(EE_LEVEL_ERROR, "display: CreateDevice called but the real function "
            "was never recorded. Returning D3DERR_INVALIDCALL.");
        return D3DERR_INVALIDCALL;
    }

    g_insideCreateDevice = true;

    /* The game's own parameters, kept so that a refused setting can be undone
       without leaving the game unable to start. */
    D3DPRESENT_PARAMETERS requestedParameters;
    ZeroMemory(&requestedParameters, sizeof(requestedParameters));
    bool adjusted = false;

    if (g_settings.enabled && parameters) {
        requestedParameters = *parameters;

        DescribeParameters("device creation requested", parameters);
        adjusted = ApplyDisplaySettings(self, adapter, parameters, "device creation");
        if (adjusted) {
            Log(EE_LEVEL_INFO, "display: device creation adjusted");
        }
        DescribeParameters("device creation applied", parameters);

        g_activeWidth = parameters->BackBufferWidth;
        g_activeHeight = parameters->BackBufferHeight;
    }

    if (g_settings.enabled && parameters) {
        g_activeWindowed = parameters->Windowed != FALSE;
        HWND target = parameters->hDeviceWindow ? parameters->hDeviceWindow : window;
        if (g_activeWindowed) {
            if (WantsBorderless()) {
                ApplyBorderlessStyle(target, parameters->BackBufferWidth,
                                     parameters->BackBufferHeight);
            } else if (g_settings.fullscreen == 0) {
                ApplyWindowedStyle(target, parameters->BackBufferWidth,
                                   parameters->BackBufferHeight);
            }
        }
    }

    HRESULT result = g_realCreateDevice(self, adapter, type, window, behaviorFlags,
                                        parameters, device);

    /* A display setting the driver will not accept must not cost the player the
       game. Put the game's own parameters back and create the device with those,
       so the worst case is the setting being ignored and a loud line in the log. */
    if (FAILED(result) && adjusted) {
        Log(EE_LEVEL_WARN, "display: CreateDevice failed (0x%08X) with the settings "
            "from display.ini - retrying with the game's own.", (unsigned)result);

        *parameters = requestedParameters;
        g_activeWidth = requestedParameters.BackBufferWidth;
        g_activeHeight = requestedParameters.BackBufferHeight;
        g_activeWindowed = requestedParameters.Windowed != FALSE;
        if (device) {
            *device = NULL;
        }

        result = g_realCreateDevice(self, adapter, type, window, behaviorFlags,
                                    parameters, device);
        if (SUCCEEDED(result)) {
            Log(EE_LEVEL_WARN, "display: the game started with its own display "
                "settings. The values in display.ini were refused - check them.");
        } else {
            Log(EE_LEVEL_ERROR, "display: CreateDevice failed again (0x%08X) with the "
                "game's own settings too.", (unsigned)result);
        }
    }

    /* Last resort: even the game's own parameters can be an impossible
       fullscreen mode - a menu pick above the panel is written back to the ini
       and read again at the next boot. A windowed device at the desktop size is
       accepted by every driver, so the player still gets into the game instead
       of the process dying before a window appears. */
    if (FAILED(result) && g_d3d9) {
        D3DDISPLAYMODE desktop;
        ZeroMemory(&desktop, sizeof(desktop));
        if (SUCCEEDED(g_d3d9->GetAdapterDisplayMode(adapter, &desktop)) &&
            desktop.Width > 0 && desktop.Height > 0) {
            D3DPRESENT_PARAMETERS safe;
            ZeroMemory(&safe, sizeof(safe));
            if (parameters) {
                safe = *parameters;
            }
            safe.Windowed = TRUE;
            safe.BackBufferWidth = desktop.Width;
            safe.BackBufferHeight = desktop.Height;
            safe.BackBufferCount = 1;
            safe.FullScreen_RefreshRateInHz = 0;
            safe.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
            Log(EE_LEVEL_WARN, "display: no requested mode could be created - "
                "retrying as a %ux%u windowed device so the game can start.",
                desktop.Width, desktop.Height);
            if (device) {
                *device = NULL;
            }
            result = g_realCreateDevice(self, adapter, type, window,
                                        behaviorFlags, &safe, device);
            if (SUCCEEDED(result)) {
                if (parameters) {
                    *parameters = safe;
                }
                g_activeWidth = safe.BackBufferWidth;
                g_activeHeight = safe.BackBufferHeight;
                g_activeWindowed = true;
                HWND target = safe.hDeviceWindow ? safe.hDeviceWindow : window;
                if (g_settings.enabled) {
                    if (WantsBorderless()) {
                        ApplyBorderlessStyle(target, safe.BackBufferWidth,
                                             safe.BackBufferHeight);
                    } else {
                        ApplyWindowedStyle(target, safe.BackBufferWidth,
                                           safe.BackBufferHeight);
                    }
                }
                Log(EE_LEVEL_WARN, "display: started windowed at the desktop size "
                    "because no usable fullscreen mode was available.");
            }
        }
    }

    g_insideCreateDevice = false;

    if (FAILED(result)) {
        if (!adjusted) {
            Log(EE_LEVEL_WARN, "display: CreateDevice failed (0x%08X)", (unsigned)result);
        }
        return result;
    }

    if (device && *device) {
        D3DDISPLAYMODE mode;
        ZeroMemory(&mode, sizeof(mode));
        if (SUCCEEDED((*device)->GetDisplayMode(0, &mode))) {
            Log(EE_LEVEL_INFO, "display: device created, displaying %ux%u @%uHz",
                mode.Width, mode.Height, mode.RefreshRate);
        }

        HookDevice(*device);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE ResetDetour(IDirect3DDevice9* self,
                                      D3DPRESENT_PARAMETERS* parameters) {
    if (g_insideReset) {
        Log(EE_LEVEL_ERROR, "display: Reset re-entered - the recorded original is "
            "our own detour. Refusing to recurse.");
        return D3DERR_INVALIDCALL;
    }
    if (!g_realReset) {
        Log(EE_LEVEL_ERROR, "display: Reset called but the real function was "
            "never recorded. Returning D3DERR_INVALIDCALL.");
        return D3DERR_INVALIDCALL;
    }

    g_insideReset = true;

    if (g_settings.enabled && parameters) {
        DescribeParameters("reset requested", parameters);
        ApplyResetSettings(self, parameters, "the game");
        DescribeParameters("reset applied", parameters);

        g_activeWidth = parameters->BackBufferWidth;
        g_activeHeight = parameters->BackBufferHeight;
    }

    if (g_settings.enabled && parameters) {
        g_activeWindowed = parameters->Windowed != FALSE;
        HWND target = parameters->hDeviceWindow;
        if (g_activeWindowed) {
            if (WantsBorderless()) {
                ApplyBorderlessStyle(target, parameters->BackBufferWidth,
                                     parameters->BackBufferHeight);
            } else if (g_settings.fullscreen == 0) {
                ApplyWindowedStyle(target, parameters->BackBufferWidth,
                                   parameters->BackBufferHeight);
            }
        }
    }

    const HRESULT result = g_realReset(self, parameters);
    g_insideReset = false;

    Log(SUCCEEDED(result) ? EE_LEVEL_INFO : EE_LEVEL_WARN,
        "display: Reset -> 0x%08X", (unsigned)result);
    return result;
}

HRESULT STDMETHODCALLTYPE PresentDetour(IDirect3DDevice9* self, const RECT* source,
                                        const RECT* destination, HWND window,
                                        const RGNDATA* dirty) {
    if (!g_realPresent) {
        Log(EE_LEVEL_ERROR, "display: Present called but the real function was "
            "never recorded. Returning D3DERR_INVALIDCALL.");
        return D3DERR_INVALIDCALL;
    }

    /* The Hor+ value depends on the render aspect. Recompute it whenever the
       size the patch decided changes; Present is the one place that sees every
       path (startup, Reset, level load). */
    static unsigned fovWidth = 0, fovHeight = 0;
    if (g_activeWidth != fovWidth || g_activeHeight != fovHeight) {
        fovWidth = g_activeWidth;
        fovHeight = g_activeHeight;
        UpdateFovState();
    }

    /* The game may re-apply its own frame and client size on a level load or
       focus change. Borderless is checked every frame so a caption cannot
       survive into the presented image; the normal windowed frame is checked
       once a second. A minimised window is left alone. */
    if (g_settings.enabled && window && g_activeWidth && g_activeHeight &&
        !IsIconic(window)) {
        if (WantsBorderless() && g_activeWindowed) {
            RECT target;
            RECT current;
            const LONG style = GetWindowLongA(window, GWL_STYLE);
            const bool styleWrong = (style & WS_POPUP) == 0 ||
                                    (style & WS_CAPTION) != 0 ||
                                    (style & WS_THICKFRAME) != 0;
            const bool rectWrong = !MonitorRect(window, &target) ||
                !GetWindowRect(window, &current) ||
                current.left != target.left || current.top != target.top ||
                (current.right - current.left) !=
                    (target.right - target.left) ||
                (current.bottom - current.top) !=
                    (target.bottom - target.top);
            if (styleWrong || rectWrong) {
                ApplyBorderlessStyle(window, g_activeWidth, g_activeHeight);
            }
        } else if (g_settings.fullscreen == 0) {
            static DWORD lastWindowCheck = 0;
            const DWORD now = GetTickCount();
            if (now - lastWindowCheck > 1000) {
                lastWindowCheck = now;
                RECT client;
                const LONG style = GetWindowLongA(window, GWL_STYLE);
                const bool frameWrong = (style & WS_POPUP) != 0 ||
                                        (style & WS_CAPTION) == 0;
                const bool sizeWrong = !GetClientRect(window, &client) ||
                    (unsigned)(client.right - client.left) != g_activeWidth ||
                    (unsigned)(client.bottom - client.top) != g_activeHeight;
                if (frameWrong || sizeWrong) {
                    ApplyWindowedStyle(window, g_activeWidth, g_activeHeight);
                }
            }
        }
    }

    return g_realPresent(self, source, destination, window, dirty);
}

HRESULT STDMETHODCALLTYPE SetSamplerStateDetour(IDirect3DDevice9* self,
                                                DWORD sampler,
                                                D3DSAMPLERSTATETYPE type,
                                                DWORD value) {
    if (!g_realSetSamplerState) {
        return D3DERR_INVALIDCALL;
    }
    /* Only raise the ceiling. The game still decides which textures use
       anisotropic filtering through its own MinMagFilter settings; a texture
       that asks for point or linear filtering is left on it. */
    if (g_settings.enabled && g_settings.maxAnisotropy > 1 &&
        type == D3DSAMP_MAXANISOTROPY) {
        static bool reported = false;
        if (!reported) {
            reported = true;
            Log(EE_LEVEL_INFO, "display: first anisotropic sampler: the game "
                "requested %ux, the ceiling is %ux", value,
                g_settings.maxAnisotropy);
        }
        if (value < g_settings.maxAnisotropy) {
            static unsigned raised = 0;
            if (raised < 6) {
                Log(EE_LEVEL_INFO, "display: MaxAnisotropy %u -> %u "
                    "(sampler %u)", value, g_settings.maxAnisotropy, sampler);
                ++raised;
            }
            value = g_settings.maxAnisotropy;
        }
    }
    return g_realSetSamplerState(self, sampler, type, value);
}

void HookCreateDevice(void** vtable) {
    if (!vtable) {
        return;
    }
    if (vtable[kVtableCreateDevice] == (void*)&CreateDeviceDetour) {
        return;
    }
    void* previous = hook::PatchVtable(vtable, kVtableCreateDevice,
                                       (void*)&CreateDeviceDetour);
    if (!previous) {
        Log(EE_LEVEL_ERROR, "display: could not hook CreateDevice");
        return;
    }
    if (!g_realCreateDevice) {
        g_realCreateDevice = (CreateDeviceFn)previous;
    }
    Log(EE_LEVEL_INFO, "display: IDirect3D9::CreateDevice hooked (real %p)", previous);
}

void HookDevice(IDirect3DDevice9* device) {
    if (!device) {
        return;
    }
    void** vtable = *(void***)device;
    if (!vtable) {
        return;
    }

    if (g_settings.enabled && g_settings.maxAnisotropy > 1 &&
        vtable[kVtableSetSamplerState] != (void*)&SetSamplerStateDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableSetSamplerState,
                                           (void*)&SetSamplerStateDetour);
        if (!previous) {
            Log(EE_LEVEL_ERROR, "display: could not hook SetSamplerState");
        } else {
            if (!g_realSetSamplerState) {
                g_realSetSamplerState = (SetSamplerStateFn)previous;
            }
            Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::SetSamplerState "
                "hooked (real %p); anisotropy ceiling %ux", previous,
                g_settings.maxAnisotropy);
        }
    }

    if (vtable[kVtableReset] != (void*)&ResetDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableReset, (void*)&ResetDetour);
        if (!previous) {
            Log(EE_LEVEL_ERROR, "display: could not hook Reset");
        } else {
            if (!g_realReset) {
                g_realReset = (ResetFn)previous;
            }
            Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::Reset hooked (real %p)",
                previous);
        }
    }

    if (vtable[kVtablePresent] != (void*)&PresentDetour) {
        void* previous = hook::PatchVtable(vtable, kVtablePresent,
                                           (void*)&PresentDetour);
        if (!previous) {
            Log(EE_LEVEL_ERROR, "display: could not hook Present");
            return;
        }
        if (!g_realPresent) {
            g_realPresent = (PresentFn)previous;
        }
        Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::Present hooked (real %p)",
            previous);
    }
}

IDirect3D9* WINAPI Direct3DCreate9Detour(UINT sdkVersion) {
    IDirect3D9* direct3d = g_realDirect3DCreate9(sdkVersion);
    if (!direct3d) {
        Log(EE_LEVEL_ERROR, "display: Direct3DCreate9 returned null");
        return NULL;
    }
    g_d3d9 = direct3d;
    /* The device list is available now, before the engine performs its first
       viewport resize. Clamp an impossible fullscreen size here so the engine
       never rebuilds the projection and HUD from it. */
    ValidateConfiguredFullscreenMode(direct3d, g_settings.fullscreen == 1);
    HookCreateDevice(*(void***)direct3d);
    return direct3d;
}

/* ---- settings file -------------------------------------------------------- */
const char* kDefaultIni =
    "; Enslaved: Odyssey to the West - Enhanced by FrankenSama\r\n"
    "; Display settings. Edit, save, then restart the game.\r\n"
    ";\r\n"
    "; The game's own RESOLUTION row is inert while this is installed; change the values here instead.\r\n"
    "; Anything the driver does not offer falls back to the game's own value and is logged.\r\n"
    "\r\n"
    "[Display]\r\n"
    "; Master switch: 0 leaves the game's display settings untouched.\r\n"
    "Enabled=1\r\n"
    "\r\n"
    "; 1 = pick the monitor's current 16:9/21:9 mode at startup; 0 = use Width/Height below.\r\n"
    "AutoResolution=1\r\n"
    "\r\n"
    "; Render size in pixels; 0 = the game's choice, and ignored when AutoResolution=1.\r\n"
    "Width=0\r\n"
    "Height=0\r\n"
    "\r\n"
    "; -1 = as the game asked, 0 = windowed, 1 = fullscreen.\r\n"
    "Fullscreen=-1\r\n"
    "\r\n"
    "; 1 = borderless window covering the monitor; only used when Fullscreen=0.\r\n"
    "Borderless=0\r\n"
    "\r\n"
    "; 0 = no vertical sync, 1 = on; the game's own VSync row is ignored.\r\n"
    "VSync=0\r\n"
    "\r\n"
    "; Raise anisotropic filtering to this ceiling (16 = 16x); 0 or 1 leaves the game's value.\r\n"
    "MaxAnisotropy=16\r\n"
    "\r\n"
    "; 1 = Hor+ field of view on screens wider than 16:9; 0 = the game's own FOV.\r\n"
    "FovMode=1\r\n"
    "\r\n"
    "; Percent of the calculated FOV widening (100 = full Hor+).\r\n"
    "FovStrength=100\r\n"
    "\r\n"
    "; Maximum mapped FOV in degrees; 90 keeps the speed effect out of the fisheye range.\r\n"
    "FovMax=90\r\n"
    "\r\n"
    "; Fixed FOV in degrees; 0 = use the live Hor+ map (positive is a diagnostic override).\r\n"
    "FovFixed=0\r\n"
    "\r\n"
    "; Nominal FOV for the log line; the live value is read from the game.\r\n"
    "BaseFov=65\r\n"
    "\r\n"
    "; Fullscreen refresh rate in Hz; 0 = let Direct3D pick.\r\n"
    "RefreshHz=0\r\n"
    "\r\n"
    "; 1 = if the fullscreen size is unavailable, use a borderless window at that render size.\r\n"
    "BorderlessFallback=1\r\n"
    "\r\n"
    "; 1 = keep the chosen size when the game asks for the desktop mode on level loads.\r\n"
    "KeepResolutionOnReset=1\r\n"
    "\r\n"
    "; 1 = rewrite the engine's own resize request to the size above so world and HUD stay in sync.\r\n"
    "KeepEngineSize=1\r\n";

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
        Log(EE_LEVEL_WARN, "display: could not write %s", path.c_str());
        return;
    }
    DWORD written = 0;
    WriteFile(file, kDefaultIni, (DWORD)strlen(kDefaultIni), &written, NULL);
    CloseHandle(file);
    Log(EE_LEVEL_INFO, "display: wrote the default settings to %s", path.c_str());
}

void LoadSettings(const std::string& path) {
    const char* ini = path.empty() ? NULL : path.c_str();

    g_settings.enabled = GetPrivateProfileIntA("Display", "Enabled", 1, ini) != 0;
    g_settings.autoResolution = GetPrivateProfileIntA("Display", "AutoResolution", 1, ini) != 0;
    g_settings.width = (unsigned)GetPrivateProfileIntA("Display", "Width", 0, ini);
    g_settings.height = (unsigned)GetPrivateProfileIntA("Display", "Height", 0, ini);
    g_settings.refreshHz = (unsigned)GetPrivateProfileIntA("Display", "RefreshHz", 0, ini);
    g_settings.fullscreen = GetPrivateProfileIntA("Display", "Fullscreen", -1, ini);
    g_settings.borderless =
        GetPrivateProfileIntA("Display", "Borderless", 0, ini) != 0;
    g_settings.borderlessFallback =
        GetPrivateProfileIntA("Display", "BorderlessFallback", 1, ini) != 0;
    g_settings.vsync = GetPrivateProfileIntA("Display", "VSync", 0, ini);
    g_settings.keepResolutionOnReset =
        GetPrivateProfileIntA("Display", "KeepResolutionOnReset", 1, ini) != 0;
    g_settings.keepEngineSize =
        GetPrivateProfileIntA("Display", "KeepEngineSize", 1, ini) != 0;

    g_settings.fovMode = GetPrivateProfileIntA("Display", "FovMode", 1, ini);
    if (g_settings.fovMode != 0) {
        g_settings.fovMode = 1;
    }
    char fovBuffer[32];
    GetPrivateProfileStringA("Display", "BaseFov", "65", fovBuffer,
                             (DWORD)sizeof(fovBuffer), ini);
    g_settings.baseFov = (float)atof(fovBuffer);
    if (g_settings.baseFov < 10.0f || g_settings.baseFov > 170.0f) {
        g_settings.baseFov = 65.0f;
    }
    g_settings.fovStrength =
        GetPrivateProfileIntA("Display", "FovStrength", 100, ini);
    if (g_settings.fovStrength < 0) {
        g_settings.fovStrength = 0;
    }
    if (g_settings.fovStrength > 200) {
        g_settings.fovStrength = 200;
    }
    GetPrivateProfileStringA("Display", "FovFixed", "0", fovBuffer,
                             (DWORD)sizeof(fovBuffer), ini);
    g_settings.fovFixed = (float)atof(fovBuffer);
    if (g_settings.fovFixed < 0.0f) {
        g_settings.fovFixed = 0.0f;
    }
    GetPrivateProfileStringA("Display", "FovMax", "90", fovBuffer,
                             (DWORD)sizeof(fovBuffer), ini);
    g_settings.fovMax = (float)atof(fovBuffer);
    if (g_settings.fovMax < 30.0f) {
        g_settings.fovMax = 30.0f;
    }
    if (g_settings.fovMax > 170.0f) {
        g_settings.fovMax = 170.0f;
    }

    g_settings.maxAnisotropy =
        (unsigned)GetPrivateProfileIntA("Display", "MaxAnisotropy", 16, ini);
    if (g_settings.maxAnisotropy > 16) {
        g_settings.maxAnisotropy = 16;
    }

    if ((g_settings.width > 0) != (g_settings.height > 0)) {
        Log(EE_LEVEL_WARN, "display: Width and Height must be set together; "
            "ignoring the one that was given");
        g_settings.width = 0;
        g_settings.height = 0;
    }
}

void LogSettings() {
    char refresh[32];
    if (g_settings.refreshHz > 0) {
        _snprintf_s(refresh, sizeof(refresh), _TRUNCATE, "%uHz", g_settings.refreshHz);
    } else {
        _snprintf_s(refresh, sizeof(refresh), _TRUNCATE, "as the game asked");
    }

    char resolution[32];
    if (g_settings.width > 0) {
        _snprintf_s(resolution, sizeof(resolution), _TRUNCATE, "%ux%u",
                    g_settings.width, g_settings.height);
    } else {
        _snprintf_s(resolution, sizeof(resolution), _TRUNCATE, "as the game asked");
    }

    Log(EE_LEVEL_INFO, "display: settings: enabled=%d autoResolution=%d resolution=%s refresh=%s "
        "fullscreen=%d borderless=%d borderlessFallback=%d vsync=%d "
        "keepResolutionOnReset=%d keepEngineSize=%d",
        g_settings.enabled ? 1 : 0, g_settings.autoResolution ? 1 : 0,
        resolution, refresh, g_settings.fullscreen,
        g_settings.borderless ? 1 : 0, g_settings.borderlessFallback ? 1 : 0,
        g_settings.vsync,
        g_settings.keepResolutionOnReset ? 1 : 0,
        g_settings.keepEngineSize ? 1 : 0);

    Log(EE_LEVEL_INFO, "display: field of view: mode=%s base=%.1f strength=%d%% "
        "fixed=%.1f max=%.1f",
        g_settings.fovMode ? "Hor+ wider than 16:9" : "game's own",
        g_settings.baseFov, g_settings.fovStrength, g_settings.fovFixed,
        g_settings.fovMax);

    Log(EE_LEVEL_INFO, "display: anisotropic filtering: %s",
        g_settings.maxAnisotropy > 1 ? "raise every aniso sampler to the ceiling"
                                     : "leave the game's own value alone");

    if (!g_settings.enabled) {
        Log(EE_LEVEL_INFO, "display: disabled in display.ini; nothing will be changed");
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

} // namespace

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    const std::string directory = ModuleDirectory();
    g_iniPath = directory.empty() ? std::string() : directory + "\\display.ini";
    WriteDefaultIniIfMissing(g_iniPath);
    LoadSettings(g_iniPath);
    LogSettings();

    /* The engine asks for its viewport size before it creates the device - the
       log shows the request about 28 ms earlier. Seed the decided size now so
       that first request is rewritten too; without it a non-native resolution
       leaves the engine at its ini size while the device gets the configured
       one, which crops the picture instead of scaling it. A fullscreen size the
       display does not offer is corrected later, as soon as Direct3DCreate9 has
       returned an adapter to ask (ValidateConfiguredFullscreenMode). */
    g_effectiveWidth = g_settings.width;
    g_effectiveHeight = g_settings.height;
    if (g_settings.enabled && g_settings.keepEngineSize &&
        g_settings.width > 0 && g_settings.height > 0) {
        g_activeWidth = g_effectiveWidth;
        g_activeHeight = g_effectiveHeight;
        Log(EE_LEVEL_INFO, "display: engine size seeded to %ux%u before the game "
            "starts, so its first viewport request is rewritten too",
            g_activeWidth, g_activeHeight);
    }

    /* Hooking the import table redirects the game's own call site without
       changing a single instruction of its code. */
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    g_mainBase = mainModule;
    void* previous = hook::PatchIat(mainModule, "d3d9.dll", "Direct3DCreate9",
                                    (void*)&Direct3DCreate9Detour);
    if (!previous) {
        Log(EE_LEVEL_ERROR, "display: Direct3DCreate9 is not in the import table of "
            "%08X - nothing hooked", (unsigned)mainModule);
        return 0;
    }
    g_realDirect3DCreate9 = (Direct3DCreate9Fn)previous;
    Log(EE_LEVEL_INFO, "display: Direct3DCreate9 in %08X hooked (real %p)",
        (unsigned)mainModule, previous);

    /* The FOV getter is in the game's own code and can be hooked now, before
       any world exists. The target value is refreshed from the render aspect
       on the first Present and whenever the size changes. */
    InstallFovHook(mainModule);
    UpdateFovState();

    /* Both resize entries are patched here, at plugin start, while the process
       still has one thread and no device: nothing can be inside them yet. */
    if (g_settings.enabled && g_settings.keepEngineSize) {
        InstallFrameSetSizeHook();
        InstallResizeViewportHook();
    } else {
        Log(EE_LEVEL_INFO, "display: KeepEngineSize=0 - the game's own resolution "
            "choices will be passed through untouched");
    }
    return 1;
}
