/* ---------------------------------------------------------------------------
   Enslaved Enhanced - Direct3D 9 diagnostic plugin
   ---------------------------------------------------------------------------
   Measures the game's graphics setup instead of guessing at it. It never
   changes a value: every call is passed straight through and the results are
   written to the loader's log.

   What it answers
     - Which display modes does the driver actually offer? (Is 1440p or 4K
       selectable at all, and is the game's 15-entry menu list a subset?)
     - What does the game ask Direct3D for at device creation - backbuffer
       size, windowed or not, swap interval, backbuffer count, multisampling?
     - How fast does it really present, and is it capped or vsynced? Frame
       intervals are summarised every ten seconds.
     - Does it ever call Reset (windowed/fullscreen toggle, resolution change)?

   How it hooks, and why this way
     - `Direct3DCreate9` is replaced in the *import table* of the main module.
       One pointer, no code overwritten, and the real function is still
       reachable through the pointer the hook returns.
     - The returned IDirect3D9 gets one vtable slot swapped (CreateDevice),
       and the device it produces gets two more (Reset, Present). COM vtables
       are the game's own calling path, so there is nothing to disassemble and
       nothing to relocate.

   This is a development tool. It ships disabled (as `d3d9diag.asi.off`) so a
   normal install never pays for the logging.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <d3d9.h>

#include <stdarg.h>
#include <stdio.h>
#include <string>
#include <vector>

#include "core/hook.h"
#include "core/pe.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;

/* ---- vtable slots ---------------------------------------------------------
   Counted from the Windows SDK's shared\d3d9.h, not from memory: an interface
   method that is easy to forget shifts everything after it. In IDirect3D9 that
   is CheckDeviceFormatConversion, which is why CreateDevice is 16 and not the
   15 an older summary suggests.

   IDirect3D9 : IUnknown 0-2, RegisterSoftwareDevice 3, GetAdapterCount 4,
                GetAdapterIdentifier 5, GetAdapterModeCount 6,
                EnumAdapterModes 7, GetAdapterDisplayMode 8, CheckDeviceType 9,
                CheckDeviceFormat 10, CheckDeviceMultiSampleType 11,
                CheckDepthStencilMatch 12, CheckDeviceFormatConversion 13,
                GetDeviceCaps 14, GetAdapterMonitor 15, **CreateDevice 16**
   IDirect3DDevice9 : IUnknown 0-2, TestCooperativeLevel 3,
                GetAvailableTextureMem 4, EvictManagedResources 5,
                GetDirect3D 6, GetDeviceCaps 7, GetDisplayMode 8,
                GetCreationParameters 9, SetCursorProperties 10,
                SetCursorPosition 11, ShowCursor 12,
                CreateAdditionalSwapChain 13, GetSwapChain 14,
                GetNumberOfSwapChains 15, **Reset 16**, **Present 17**          */
const int kVtableCreateDevice = 16;
const int kVtableReset        = 16;
const int kVtablePresent      = 17;

/* Resource and state slots, counted the same way. The five after Present are
   the ones a depth effect lives or dies on: the two that create a surface and
   the two that bind it (plus the colour target, so the summary can say which
   pass was being drawn when the frame was presented). */
const int kVtableCreateTexture       = 23;
const int kVtableCreateRenderTarget  = 28;
const int kVtableCreateDepthStencil  = 29;
const int kVtableSetRenderTarget     = 37;
const int kVtableSetDepthStencil     = 39;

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
typedef HRESULT (STDMETHODCALLTYPE *CreateTextureFn)(IDirect3DDevice9*, UINT, UINT,
                                                     UINT, DWORD, D3DFORMAT,
                                                     D3DPOOL, IDirect3DTexture9**,
                                                     HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE *CreateRenderTargetFn)(IDirect3DDevice9*, UINT,
                                                          UINT, D3DFORMAT,
                                                          D3DMULTISAMPLE_TYPE,
                                                          DWORD, BOOL,
                                                          IDirect3DSurface9**,
                                                          HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE *CreateDepthStencilFn)(IDirect3DDevice9*, UINT,
                                                          UINT, D3DFORMAT,
                                                          D3DMULTISAMPLE_TYPE,
                                                          DWORD, BOOL,
                                                          IDirect3DSurface9**,
                                                          HANDLE*);
typedef HRESULT (STDMETHODCALLTYPE *SetRenderTargetFn)(IDirect3DDevice9*, DWORD,
                                                       IDirect3DSurface9*);
typedef HRESULT (STDMETHODCALLTYPE *SetDepthStencilFn)(IDirect3DDevice9*,
                                                       IDirect3DSurface9*);

Direct3DCreate9Fn g_realDirect3DCreate9 = NULL;
CreateDeviceFn    g_realCreateDevice = NULL;
ResetFn           g_realReset = NULL;
PresentFn         g_realPresent = NULL;
CreateTextureFn       g_realCreateTexture = NULL;
CreateRenderTargetFn  g_realCreateRenderTarget = NULL;
CreateDepthStencilFn  g_realCreateDepthStencil = NULL;
SetRenderTargetFn     g_realSetRenderTarget = NULL;
SetDepthStencilFn     g_realSetDepthStencil = NULL;

struct FrameStats {
    LARGE_INTEGER frequency;
    LARGE_INTEGER bannerTime;      // when the plugin started
    LARGE_INTEGER firstPresent;    // 0 until the first frame
    LARGE_INTEGER lastPresent;
    LARGE_INTEGER windowStart;
    unsigned long long framesThisWindow;
    unsigned long long framesTotal;
    double minimumMs;
    double maximumMs;
    double totalMs;
};

FrameStats g_frames = {};

/* The game calls Direct3DCreate9 more than once; the adapter inventory is only
   worth printing on the first. */
bool g_reportedAdapters = false;

/* The device the game is drawing into. The frame summary reads its state, so a
   change that arrives after CreateDevice or Reset is still noticed. */
IDirect3DDevice9* g_lastDevice = NULL;

/* ---- depth and render-target tracking -------------------------------------
   A surface is described once, when it is created or first bound, and the
   record is only ever read afterwards. The pointers are borrowed, never
   AddRef'd: recording a resource must not keep it alive, or the diagnostic
   changes the game's memory behaviour. A pointer is dereferenced only at the
   moment the game hands it to us, when it is by definition still alive.

   The table is fixed-size because shadow cascades and post-process targets are
   created in bursts and a vector here would allocate inside a render call. */
const int kMaxTrackedSurfaces = 128;

struct TrackedSurface {
    IDirect3DSurface9* surface;
    D3DSURFACE_DESC desc;
    bool depthStencil;
    unsigned long long binds;
};

TrackedSurface g_trackedSurfaces[kMaxTrackedSurfaces];
int g_trackedSurfaceCount = 0;

IDirect3DSurface9* g_autoDepth = NULL;       /* the device's own depth stencil */
IDirect3DSurface9* g_boundDepth = NULL;      /* last successful depth bind     */
IDirect3DSurface9* g_boundColor0 = NULL;     /* last successful rt0 bind       */

unsigned long long g_depthBinds = 0;
unsigned long long g_colorBinds = 0;
/* (colour, depth) pairs seen while depth binds. One line per pair at the next
   summary tells which colour target each depth pass actually draws into. */
struct PairStat {
    IDirect3DSurface9* rt;
    IDirect3DSurface9* depth;
    unsigned long long count;
    D3DSURFACE_DESC rtDesc;
};
const int kMaxPairs = 24;
PairStat g_pairs[kMaxPairs];
int g_pairCount = 0;
unsigned long long g_depthCreatedLogs = 0;
unsigned long long g_depthBindLogs = 0;
unsigned long long g_colorCreatedLogs = 0;
unsigned long long g_colorBindLogs = 0;
bool g_reportedDepthConvention = false;

/* The frame summary is driven by 600 frames, which is ten seconds only at 60
   fps. An uncapped menu presents several hundred times a second, so the depth
   summary gets its own wall-clock throttle instead. */
LARGE_INTEGER g_lastDepthSummary = {};

/* Zeroed defaults would break the minimum: nothing is smaller than zero, so it
   would report 0.00 ms forever. Start it out of reach instead. */
void ResetFrameWindow() {
    g_frames.framesThisWindow = 0;
    g_frames.totalMs = 0.0;
    g_frames.minimumMs = 1.0e30;
    g_frames.maximumMs = 0.0;
}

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

double MillisecondsSince(const LARGE_INTEGER& since, const LARGE_INTEGER& now) {
    if (g_frames.frequency.QuadPart == 0) {
        return 0.0;
    }
    const double ticks = (double)(now.QuadPart - since.QuadPart);
    return ticks * 1000.0 / (double)g_frames.frequency.QuadPart;
}

const char* FormatName(D3DFORMAT format) {
    switch (format) {
        case D3DFMT_X8R8G8B8:  return "X8R8G8B8";
        case D3DFMT_A8R8G8B8:  return "A8R8G8B8";
        case D3DFMT_R5G6B5:    return "R5G6B5";
        case D3DFMT_X1R5G5B5:  return "X1R5G5B5";
        case D3DFMT_A2R10G10B10: return "A2R10G10B10";
        case D3DFMT_A16B16G16R16:  return "A16B16G16R16";
        case D3DFMT_A16B16G16R16F: return "A16B16G16R16F";
        case D3DFMT_A32B32G32R32F: return "A32B32G32R32F";
        case D3DFMT_R32F:      return "R32F";
        case D3DFMT_R16F:      return "R16F";
        case D3DFMT_G16R16F:   return "G16R16F";
        case D3DFMT_G32R32F:   return "G32R32F";
        case D3DFMT_L16:       return "L16";
        case D3DFMT_L8:        return "L8";
        case D3DFMT_A8:        return "A8";
        case D3DFMT_A8L8:      return "A8L8";
        case D3DFMT_D24S8:     return "D24S8";
        case D3DFMT_D24X8:     return "D24X8";
        case D3DFMT_D24X4S4:   return "D24X4S4";
        case D3DFMT_D16:       return "D16";
        case D3DFMT_D16_LOCKABLE: return "D16_LOCKABLE";
        case D3DFMT_D32:       return "D32";
        case D3DFMT_D15S1:     return "D15S1";
        case D3DFMT_D32F_LOCKABLE: return "D32F_LOCKABLE";
        case D3DFMT_D24FS8:    return "D24FS8";
        case D3DFMT_UNKNOWN:   return "UNKNOWN";
        default:               return "other";
    }
}

const char* DeviceTypeName(D3DDEVTYPE type) {
    switch (type) {
        case D3DDEVTYPE_HAL:         return "HAL";
        case D3DDEVTYPE_NULLREF:     return "NULLREF";
        case D3DDEVTYPE_REF:         return "REF";
        case D3DDEVTYPE_SW:          return "SW";
        default:                     return "?";
    }
}

const char* IntervalName(DWORD interval) {
    switch (interval) {
        case D3DPRESENT_INTERVAL_DEFAULT:   return "Default";
        case D3DPRESENT_INTERVAL_ONE:       return "One (vsync)";
        case D3DPRESENT_INTERVAL_TWO:       return "Two";
        case D3DPRESENT_INTERVAL_THREE:     return "Three";
        case D3DPRESENT_INTERVAL_FOUR:      return "Four";
        case D3DPRESENT_INTERVAL_IMMEDIATE: return "Immediate (uncapped)";
        default:                            return "?";
    }
}

const char* SwapEffectName(D3DSWAPEFFECT effect) {
    switch (effect) {
        case D3DSWAPEFFECT_DISCARD:   return "Discard";
        case D3DSWAPEFFECT_FLIP:      return "Flip";
        case D3DSWAPEFFECT_COPY:      return "Copy";
        case D3DSWAPEFFECT_OVERLAY:   return "Overlay";
        default:                      return "?";
    }
}

/* ---- surface tracking -----------------------------------------------------
   `GetDesc` is the only call made on a game surface, and only while the game
   has just created or bound it. Nothing here changes a return value, a
   parameter or a piece of device state. */
void ClearTrackedSurfaces() {
    g_trackedSurfaceCount = 0;
    g_autoDepth = NULL;
    g_boundDepth = NULL;
    g_boundColor0 = NULL;
}

void TrackSurface(IDirect3DSurface9* surface, bool depthStencil) {
    if (!surface) {
        return;
    }

    for (int i = 0; i < g_trackedSurfaceCount; ++i) {
        if (g_trackedSurfaces[i].surface == surface) {
            g_trackedSurfaces[i].depthStencil = depthStencil;
            return;
        }
    }

    if (g_trackedSurfaceCount >= kMaxTrackedSurfaces) {
        return;
    }

    D3DSURFACE_DESC desc;
    ZeroMemory(&desc, sizeof(desc));
    if (FAILED(surface->GetDesc(&desc))) {
        return;
    }

    TrackedSurface& entry = g_trackedSurfaces[g_trackedSurfaceCount++];
    entry.surface = surface;
    entry.desc = desc;
    entry.depthStencil = depthStencil;
    entry.binds = 0;
}

/* A bind is counted against the surface record, not logged every time: the game
   rebinds depth thousands of times a second at an uncapped menu, and a per-call
   line would bury the shape of the frame in noise. */
void NoteSurfaceBind(IDirect3DSurface9* surface, bool depthStencil) {
    if (!surface) {
        return;
    }
    TrackSurface(surface, depthStencil);
    for (int i = 0; i < g_trackedSurfaceCount; ++i) {
        if (g_trackedSurfaces[i].surface == surface) {
            ++g_trackedSurfaces[i].binds;
            return;
        }
    }
}

/* One line that describes a bound surface well enough to identify it in the
   log: size, format, usage and whether it is the device's own depth stencil.
   The address matters because the same size and format appear many times. */
void LogSurface(const char* label, IDirect3DSurface9* surface) {
    if (!surface) {
        Log(EE_LEVEL_INFO, "%s: none", label);
        return;
    }

    D3DSURFACE_DESC desc;
    ZeroMemory(&desc, sizeof(desc));
    if (FAILED(surface->GetDesc(&desc))) {
        Log(EE_LEVEL_WARN, "%s: %p (GetDesc failed)", label, (void*)surface);
        return;
    }

    Log(EE_LEVEL_INFO, "%s: %p %ux%u %s, usage=0x%08X, pool=%u, ms=%u/%u%s",
        label, (void*)surface, desc.Width, desc.Height, FormatName(desc.Format),
        (unsigned)desc.Usage, (unsigned)desc.Pool, desc.MultiSampleType,
        desc.MultiSampleQuality, surface == g_autoDepth ? " (auto depth stencil)" : "");
}

/* The device's own depth stencil is created by CreateDevice/CreateDeviceEx when
   EnableAutoDepthStencil is set, not by CreateDepthStencilSurface. Ask for it
   once after creation and after every Reset; that pointer is the one the world
   normally renders against. */
void CaptureAutoDepth(IDirect3DDevice9* device, const D3DPRESENT_PARAMETERS* parameters) {
    if (!device || !parameters || !parameters->EnableAutoDepthStencil) {
        return;
    }

    IDirect3DSurface9* depth = NULL;
    if (SUCCEEDED(device->GetDepthStencilSurface(&depth)) && depth) {
        g_autoDepth = depth;
        TrackSurface(depth, true);
        Log(EE_LEVEL_INFO, "auto depth stencil: %p (%s)",
            (void*)depth, FormatName(parameters->AutoDepthStencilFormat));
        LogSurface("    auto depth", depth);
        depth->Release();
    }
}

/* A diagnostic must never take the game down. Every pointer that comes from
   outside this DLL is checked before it is dereferenced: if a slot index or a
   calling convention is ever wrong, the log says so instead of the process
   dying. */
bool IsReadable(const void* address, size_t size) {
    if (!address) {
        return false;
    }

    /* Walk the whole range, not just its first byte: a structure can start in a
       readable page and run off the end of it, and that is precisely the case
       this check exists to catch. */
    const unsigned char* current = (const unsigned char*)address;
    const unsigned char* end = current + size;

    while (current < end) {
        MEMORY_BASIC_INFORMATION information;
        if (VirtualQuery(current, &information, sizeof(information)) == 0) {
            return false;
        }
        if (information.State != MEM_COMMIT) {
            return false;
        }
        if ((information.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return false;
        }

        const unsigned char* regionEnd =
            (const unsigned char*)information.BaseAddress + information.RegionSize;
        if (regionEnd <= current) {
            return false;   /* no forward progress: never spin */
        }
        current = regionEnd;
    }
    return true;
}

void LogPresentParameters(const char* label, const D3DPRESENT_PARAMETERS* parameters) {
    if (!parameters) {
        Log(EE_LEVEL_WARN, "%s: present parameters are null", label);
        return;
    }
    if (!IsReadable(parameters, sizeof(D3DPRESENT_PARAMETERS))) {
        Log(EE_LEVEL_ERROR, "%s: present parameters at %p are not readable - wrong call?",
            label, (const void*)parameters);
        return;
    }
    Log(EE_LEVEL_INFO, "%s: backbuffer %ux%u, backbufferCount=%u, format=%s",
        label, parameters->BackBufferWidth, parameters->BackBufferHeight,
        parameters->BackBufferCount, FormatName(parameters->BackBufferFormat));
    Log(EE_LEVEL_INFO, "    windowed=%u, swapEffect=%s, multisample=%u/%u, flags=0x%08X",
        parameters->Windowed, SwapEffectName(parameters->SwapEffect),
        parameters->MultiSampleType, parameters->MultiSampleQuality,
        parameters->Flags);
    Log(EE_LEVEL_INFO, "    refreshRateInHz=%u, presentationInterval=%s, autoDepthStencil=%u (%s)",
        parameters->FullScreen_RefreshRateInHz,
        IntervalName(parameters->PresentationInterval),
        parameters->EnableAutoDepthStencil,
        FormatName(parameters->AutoDepthStencilFormat));
}

/* Which monitor is this, and what is it actually running at right now? The
   device's own report can say one thing while the monitor says another, and
   telling those apart is the whole point. */
void LogMonitor(const char* label, HMONITOR monitor) {
    if (!monitor) {
        Log(EE_LEVEL_WARN, "%s: no monitor to report", label);
        return;
    }

    MONITORINFOEXA information;
    ZeroMemory(&information, sizeof(information));
    information.cbSize = sizeof(information);
    if (!GetMonitorInfoA(monitor, &information)) {
        Log(EE_LEVEL_WARN, "%s: GetMonitorInfo failed (%lu)", label,
            (unsigned long)GetLastError());
        return;
    }

    /* Ask the display itself what mode it is in. EnumDisplaySettings is used
       rather than GetDeviceCaps because a process that is not DPI aware has its
       desktop metrics virtualised, which reports a plausible looking size that
       is simply wrong. */
    DEVMODEA mode;
    ZeroMemory(&mode, sizeof(mode));
    mode.dmSize = sizeof(mode);

    int width = 0;
    int height = 0;
    int refresh = 0;
    if (EnumDisplaySettingsA(information.szDevice, ENUM_CURRENT_SETTINGS, &mode)) {
        width   = (int)mode.dmPelsWidth;
        height  = (int)mode.dmPelsHeight;
        refresh = (int)mode.dmDisplayFrequency;
    }

    Log(EE_LEVEL_INFO, "%s: %s %dx%d @%dHz%s", label, information.szDevice,
        width, height, refresh,
        (information.dwFlags & MONITORINFOF_PRIMARY) ? " (primary)" : "");
}

/* These are defined below, after the functions that call them. */
void LogMonitor(const char* label, HMONITOR monitor);
void LogWindowState(const char* label, HWND window);

/* What the device and swap chain really ended up with, as opposed to what was
   asked for. Direct3D is allowed to adjust the request, and a resolution that
   silently changes the refresh rate is exactly the kind of thing that is
   invisible from the parameters alone. */
void LogAppliedState(const char* label, IDirect3DDevice9* device) {
    if (!device) {
        return;
    }

    D3DDISPLAYMODE mode;
    ZeroMemory(&mode, sizeof(mode));
    if (SUCCEEDED(device->GetDisplayMode(0, &mode))) {
        Log(EE_LEVEL_INFO, "%s: display mode now %ux%u @%uHz format=%s", label,
            mode.Width, mode.Height, mode.RefreshRate, FormatName(mode.Format));
    }

    IDirect3DSwapChain9* chain = NULL;
    if (SUCCEEDED(device->GetSwapChain(0, &chain)) && chain) {
        D3DPRESENT_PARAMETERS applied;
        ZeroMemory(&applied, sizeof(applied));
        if (SUCCEEDED(chain->GetPresentParameters(&applied))) {
            Log(EE_LEVEL_INFO,
                "%s: swap chain applied %ux%u, count=%u, windowed=%u, interval=%s, refresh=%u",
                label, applied.BackBufferWidth, applied.BackBufferHeight,
                applied.BackBufferCount, applied.Windowed,
                IntervalName(applied.PresentationInterval),
                applied.FullScreen_RefreshRateInHz);
            Log(EE_LEVEL_INFO,
                "%s:     swapEffect=%s, flags=0x%08X, multisample=%u/%u, autoDepthStencil=%s",
                label, SwapEffectName(applied.SwapEffect), (unsigned)applied.Flags,
                applied.MultiSampleType, applied.MultiSampleQuality,
                applied.EnableAutoDepthStencil ? FormatName(applied.AutoDepthStencilFormat) : "no");
        }
        chain->Release();
    }

    D3DDEVICE_CREATION_PARAMETERS creation;
    ZeroMemory(&creation, sizeof(creation));
    if (SUCCEEDED(device->GetCreationParameters(&creation))) {
        Log(EE_LEVEL_INFO, "%s: adapter ordinal %u", label, creation.AdapterOrdinal);
        LogMonitor("    monitor holding the window",
                   MonitorFromWindow(creation.hFocusWindow, MONITOR_DEFAULTTONEAREST));
        LogWindowState("    window", creation.hFocusWindow);
    }
}

/* Every monitor in the system, with the mode each is actually in. */
BOOL CALLBACK LogMonitorProc(HMONITOR monitor, HDC dc, LPRECT rect, LPARAM data) {
    (void)dc;
    (void)rect;
    LogMonitor((const char*)data, monitor);
    return TRUE;
}

void LogAllMonitors(const char* label) {
    EnumDisplayMonitors(NULL, NULL, LogMonitorProc, (LPARAM)label);
}

/* A fullscreen game is a window with WS_POPUP; a borderless window without it
   is a different thing, and which one the game is using changes who drives
   presentation. Decode the bits rather than describing them. */
void LogWindowState(const char* label, HWND window) {
    if (!window || !IsWindow(window)) {
        Log(EE_LEVEL_WARN, "%s: not a window (%p)", label, (void*)window);
        return;
    }

    const unsigned long style = (unsigned long)GetWindowLongA(window, GWL_STYLE);

    char bits[200] = "";
    struct { unsigned long bit; const char* name; } const kBits[] = {
        { WS_POPUP,        "WS_POPUP"        },
        { WS_CAPTION,      "WS_CAPTION"      },
        { WS_THICKFRAME,   "WS_THICKFRAME"   },
        { WS_VISIBLE,      "WS_VISIBLE"      },
        { WS_CLIPSIBLINGS, "WS_CLIPSIBLINGS" },
        { WS_SYSMENU,      "WS_SYSMENU"      }
    };
    for (size_t i = 0; i < sizeof(kBits) / sizeof(kBits[0]); ++i) {
        if ((style & kBits[i].bit) != 0) {
            strcat_s(bits, sizeof(bits), kBits[i].name);
            strcat_s(bits, sizeof(bits), " ");
        }
    }

    RECT frame;
    RECT client;
    ZeroMemory(&frame, sizeof(frame));
    ZeroMemory(&client, sizeof(client));
    GetWindowRect(window, &frame);
    GetClientRect(window, &client);

    Log(EE_LEVEL_INFO, "%s: style=0x%08X (%s), window %ldx%ld at (%ld,%ld), client %ldx%ld",
        label, style, bits,
        frame.right - frame.left, frame.bottom - frame.top, frame.left, frame.top,
        client.right - client.left, client.bottom - client.top);
}

/* What the device is drawing into right now, and which depth surface is bound
   when the frame reaches Present. This is the single question a depth effect
   lives or dies on: a buffer can exist all frame and be unbound by the time the
   frame is presented. "none bound" is therefore a result, not an error. */
void LogDepthState() {
    if (!g_lastDevice) {
        return;
    }

    D3DVIEWPORT9 viewport;
    ZeroMemory(&viewport, sizeof(viewport));
    if (SUCCEEDED(g_lastDevice->GetViewport(&viewport))) {
        Log(EE_LEVEL_INFO, "    viewport %ux%u at (%u,%u) z=[%.3f..%.3f]",
            viewport.Width, viewport.Height, viewport.X, viewport.Y,
            viewport.MinZ, viewport.MaxZ);
    }

    IDirect3DSurface9* color = NULL;
    if (SUCCEEDED(g_lastDevice->GetRenderTarget(0, &color)) && color) {
        LogSurface("    rt0@present", color);
        color->Release();
    } else {
        Log(EE_LEVEL_INFO, "    rt0@present: none");
    }

    IDirect3DSurface9* depth = NULL;
    if (SUCCEEDED(g_lastDevice->GetDepthStencilSurface(&depth)) && depth) {
        LogSurface("    depth@present", depth);
        if (!g_autoDepth) {
            g_autoDepth = depth;
        }
        depth->Release();
    } else {
        Log(EE_LEVEL_INFO, "    depth@present: none bound");
    }

    Log(EE_LEVEL_INFO, "    binds since start: depth %llu, rt0 %llu",
        g_depthBinds, g_colorBinds);

    /* What depth surfaces were actually used, not just created. The present-time
       line can say "none" while the frame bound a surface thousands of times;
       this list is what tells those two facts apart. */
    int listed = 0;
    for (int i = 0; i < g_trackedSurfaceCount; ++i) {
        const TrackedSurface& entry = g_trackedSurfaces[i];
        if (!entry.depthStencil || entry.binds == 0) {
            continue;
        }
        Log(EE_LEVEL_INFO, "    depth used: %p %ux%u %s, binds=%llu",
            (void*)entry.surface, entry.desc.Width, entry.desc.Height,
            FormatName(entry.desc.Format), entry.binds);
        if (++listed >= 20) {
            Log(EE_LEVEL_INFO, "    (further depth surfaces omitted)");
            break;
        }
    }
    if (listed == 0) {
        Log(EE_LEVEL_INFO, "    depth used: none");
    }

    /* Which colour target each depth pass draws into, with the bind counts, so
       a frame's pass structure is visible at a glance. */
    for (int i = 0; i < g_pairCount; ++i) {
        Log(EE_LEVEL_INFO, "    pair used: depth %p -> rt %p %ux%u %s, binds=%llu",
            (void*)g_pairs[i].depth, (void*)g_pairs[i].rt,
            g_pairs[i].rtDesc.Width, g_pairs[i].rtDesc.Height,
            FormatName(g_pairs[i].rtDesc.Format), g_pairs[i].count);
    }
}

/* The present-time summary runs on its own ten-second clock: 600 frames is less
   than a second at the uncapped frontend, and the log has to stay readable. */
void MaybeLogDepthState() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_lastDepthSummary.QuadPart != 0 &&
        MillisecondsSince(g_lastDepthSummary, now) < 10000.0) {
        return;
    }
    g_lastDepthSummary = now;
    LogDepthState();
}

/* A snapshot of everything that can change under the game's feet, taken with
   each frame summary. Reading the state only at CreateDevice and Reset would
   miss a change that arrives later, and a frame rate stuck at a different
   display's refresh rate is exactly what something changing later looks like. */
void SnapshotState() {
    if (!g_lastDevice) {
        return;
    }

    D3DDISPLAYMODE mode;
    ZeroMemory(&mode, sizeof(mode));
    if (SUCCEEDED(g_lastDevice->GetDisplayMode(0, &mode))) {
        Log(EE_LEVEL_INFO, "    device says %ux%u @%uHz", mode.Width, mode.Height,
            mode.RefreshRate);
    }

    IDirect3DSwapChain9* chain = NULL;
    if (SUCCEEDED(g_lastDevice->GetSwapChain(0, &chain)) && chain) {
        D3DPRESENT_PARAMETERS applied;
        ZeroMemory(&applied, sizeof(applied));
        if (SUCCEEDED(chain->GetPresentParameters(&applied))) {
            Log(EE_LEVEL_INFO,
                "    swap chain says %ux%u, windowed=%u, interval=%s, refresh=%u, swapEffect=%s",
                applied.BackBufferWidth, applied.BackBufferHeight, applied.Windowed,
                IntervalName(applied.PresentationInterval),
                applied.FullScreen_RefreshRateInHz, SwapEffectName(applied.SwapEffect));
        }
        chain->Release();
    }

    LogAllMonitors("    monitor");

    D3DDEVICE_CREATION_PARAMETERS creation;
    ZeroMemory(&creation, sizeof(creation));
    if (SUCCEEDED(g_lastDevice->GetCreationParameters(&creation))) {
        LogWindowState("    window", creation.hFocusWindow);
    }
}

/* Anything injected into the process can cap the frame rate or take over
   presentation, and a cap that comes from outside the game looks exactly like
   a bug in the game. Name them rather than guessing later. */
void ReportPotentialFrameLimiters() {
    static const char* kSuspects[] = {
        "rtss", "riva", "nvspcap", "nvinject", "nvd3d", "discord", "overlay",
        "fraps", "bandicam", "obs", "easyhook", "detours", "hook"
    };

    std::vector<pe::Module> modules;
    if (!pe::GetModules(modules)) {
        Log(EE_LEVEL_WARN, "could not list loaded modules");
        return;
    }

    Log(EE_LEVEL_INFO, "frames are affected by anything injected into the process;"
                       " %u modules are loaded and these look relevant:",
        (unsigned)modules.size());

    int found = 0;
    for (size_t i = 0; i < modules.size(); ++i) {
        std::string name(modules[i].name);
        for (size_t c = 0; c < name.size(); ++c) {
            name[c] = (char)tolower((unsigned char)name[c]);
        }
        for (size_t s = 0; s < sizeof(kSuspects) / sizeof(kSuspects[0]); ++s) {
            if (name.find(kSuspects[s]) != std::string::npos) {
                Log(EE_LEVEL_INFO, "    %-24s %08X", modules[i].name,
                    (unsigned)modules[i].base);
                ++found;
                break;
            }
        }
    }
    if (found == 0) {
        Log(EE_LEVEL_INFO, "    none of them");
    }
}

/* ---- frame timing --------------------------------------------------------- */
void RecordFrame() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    if (g_frames.firstPresent.QuadPart == 0) {
        g_frames.firstPresent = now;
        g_frames.windowStart = now;
        ResetFrameWindow();
        Log(EE_LEVEL_INFO, "first Present arrived %.0f ms after the plugin started",
            MillisecondsSince(g_frames.bannerTime, now));
    }

    if (g_frames.lastPresent.QuadPart != 0) {
        const double interval = MillisecondsSince(g_frames.lastPresent, now);
        if (interval < g_frames.minimumMs) g_frames.minimumMs = interval;
        if (interval > g_frames.maximumMs) g_frames.maximumMs = interval;
        g_frames.totalMs += interval;
    }
    g_frames.lastPresent = now;
    ++g_frames.framesThisWindow;
    ++g_frames.framesTotal;

    if (g_frames.windowStart.QuadPart == 0) {
        g_frames.windowStart = now;
        return;
    }

    /* Report every 600 frames, which is ten seconds at 60 fps, or every ten
       seconds when the frame rate is lower than that. */
    const double windowMs = MillisecondsSince(g_frames.windowStart, now);
    if (g_frames.framesThisWindow >= 600 || windowMs >= 10000.0) {
        const unsigned long long frames = g_frames.framesThisWindow;
        const double seconds = windowMs / 1000.0;
        if (frames > 1) {
            Log(EE_LEVEL_INFO,
                "frames: %llu in %.2fs = %.1f fps | interval avg %.2f ms, min %.2f, max %.2f",
                frames, seconds, (double)frames / seconds,
                g_frames.totalMs / (double)(frames - 1),
                g_frames.minimumMs, g_frames.maximumMs);
        } else {
            Log(EE_LEVEL_INFO, "frames: %llu in %.2fs", frames, seconds);
        }

        /* What the device, the monitors and the window look like right now. */
        SnapshotState();

        ResetFrameWindow();
        g_frames.windowStart = now;
    }
}

/* ---- detours -------------------------------------------------------------- */
HRESULT STDMETHODCALLTYPE PresentDetour(IDirect3DDevice9* device, const RECT* source,
                                        const RECT* destination, HWND window,
                                        const RGNDATA* dirty) {
    RecordFrame();
    MaybeLogDepthState();
    return g_realPresent(device, source, destination, window, dirty);
}

HRESULT STDMETHODCALLTYPE ResetDetour(IDirect3DDevice9* device,
                                      D3DPRESENT_PARAMETERS* parameters) {
    Log(EE_LEVEL_INFO, "--- Reset ---");
    LogPresentParameters("Reset", parameters);

    const HRESULT result = g_realReset(device, parameters);
    Log(EE_LEVEL_INFO, "Reset -> 0x%08X", (unsigned)result);

    /* What the swap chain and the monitor ended up with. If a resolution change
       also moves the refresh rate or the monitor, it shows up here and nowhere
       else. */
    if (SUCCEEDED(result)) {
        /* Reset destroys every default-pool resource, including the auto depth
           stencil. The recorded pointers describe surfaces that no longer
           exist, so forget them before reading the new ones. */
        ClearTrackedSurfaces();
        CaptureAutoDepth(device, parameters);
        LogAppliedState("Reset", device);
    }
    return result;
}

/* ---- resource and state detours ------------------------------------------- */
HRESULT STDMETHODCALLTYPE CreateTextureDetour(IDirect3DDevice9* device,
                                               UINT width, UINT height, UINT levels,
                                               DWORD usage, D3DFORMAT format,
                                               D3DPOOL pool,
                                               IDirect3DTexture9** texture,
                                               HANDLE* sharedHandle) {
    const HRESULT result = g_realCreateTexture(device, width, height, levels, usage,
                                               format, pool, texture, sharedHandle);
    if (SUCCEEDED(result) && texture && *texture &&
        (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0) {
        static unsigned logged = 0;
        if (logged < 48) {
            ++logged;
            IDirect3DSurface9* level0 = NULL;
            if (SUCCEEDED((*texture)->GetSurfaceLevel(0, &level0)) && level0) {
                D3DSURFACE_DESC sd;
                ZeroMemory(&sd, sizeof(sd));
                level0->GetDesc(&sd);
                Log(EE_LEVEL_INFO,
                    "texture created: %p level0=%p %ux%u %s usage=0x%08X levels=%u pool=%u",
                    (void*)*texture, (void*)level0, width, height, FormatName(format),
                    (unsigned)usage, levels, (unsigned)pool);
                level0->Release();
            }
        }
    }
    return result;
}

HRESULT STDMETHODCALLTYPE CreateRenderTargetDetour(IDirect3DDevice9* device,
                                                    UINT width, UINT height,
                                                    D3DFORMAT format,
                                                    D3DMULTISAMPLE_TYPE multisample,
                                                    DWORD quality, BOOL lockable,
                                                    IDirect3DSurface9** surface,
                                                    HANDLE* sharedHandle) {
    const HRESULT result = g_realCreateRenderTarget(device, width, height, format,
                                                    multisample, quality, lockable,
                                                    surface, sharedHandle);
    if (SUCCEEDED(result) && surface && *surface) {
        TrackSurface(*surface, false);
        if (g_colorCreatedLogs < 24) {
            Log(EE_LEVEL_INFO, "render target created: %p %ux%u %s, ms=%u/%u, lockable=%u",
                (void*)*surface, width, height, FormatName(format),
                multisample, quality, lockable);
            ++g_colorCreatedLogs;
        }
    }
    return result;
}

HRESULT STDMETHODCALLTYPE CreateDepthStencilDetour(IDirect3DDevice9* device,
                                                    UINT width, UINT height,
                                                    D3DFORMAT format,
                                                    D3DMULTISAMPLE_TYPE multisample,
                                                    DWORD quality, BOOL discard,
                                                    IDirect3DSurface9** surface,
                                                    HANDLE* sharedHandle) {
    const HRESULT result = g_realCreateDepthStencil(device, width, height, format,
                                                    multisample, quality, discard,
                                                    surface, sharedHandle);
    if (SUCCEEDED(result) && surface && *surface) {
        TrackSurface(*surface, true);
        if (g_depthCreatedLogs < 80) {
            Log(EE_LEVEL_INFO, "depth surface created: %p %ux%u %s, ms=%u/%u, discard=%u",
                (void*)*surface, width, height, FormatName(format),
                multisample, quality, discard);
            ++g_depthCreatedLogs;
        }
        if (!g_reportedDepthConvention) {
            g_reportedDepthConvention = true;
            Log(EE_LEVEL_INFO, "    depth convention: D3D9 window-space z is [0,1] with near=0;"
                               " reversed or logarithmic depth cannot be read from the"
                               " format alone and is decided from the projection");
        }
    }
    return result;
}

HRESULT STDMETHODCALLTYPE SetRenderTargetDetour(IDirect3DDevice9* device,
                                                 DWORD index,
                                                 IDirect3DSurface9* target) {
    const HRESULT result = g_realSetRenderTarget(device, index, target);
    if (SUCCEEDED(result) && index == 0) {
        ++g_colorBinds;
        NoteSurfaceBind(target, false);
        if (target != g_boundColor0) {
            if (g_colorBindLogs < 40) {
                LogSurface("rt0 bind", target);
                ++g_colorBindLogs;
            }
            g_boundColor0 = target;
        }
    }
    return result;
}

HRESULT STDMETHODCALLTYPE SetDepthStencilDetour(IDirect3DDevice9* device,
                                                 IDirect3DSurface9* surface) {
    const HRESULT result = g_realSetDepthStencil(device, surface);
    if (SUCCEEDED(result)) {
        ++g_depthBinds;
        NoteSurfaceBind(surface, true);
        /* Census of (colour, depth) pairs: one entry per distinct pair, counted.
           The summary prints them, so the shape of a frame is visible without a
           log line per draw. */
        if (surface) {
            IDirect3DSurface9* rt = NULL;
            if (SUCCEEDED(device->GetRenderTarget(0, &rt)) && rt) {
                int slot = -1;
                for (int i = 0; i < g_pairCount; ++i) {
                    if (g_pairs[i].rt == rt && g_pairs[i].depth == surface) {
                        slot = i;
                        break;
                    }
                }
                if (slot < 0 && g_pairCount < kMaxPairs) {
                    slot = g_pairCount++;
                    g_pairs[slot].rt = rt;
                    g_pairs[slot].depth = surface;
                    g_pairs[slot].count = 0;
                    ZeroMemory(&g_pairs[slot].rtDesc, sizeof(D3DSURFACE_DESC));
                    rt->GetDesc(&g_pairs[slot].rtDesc);
                }
                if (slot >= 0) {
                    ++g_pairs[slot].count;
                    if (g_pairs[slot].count == 6) {
                        Log(EE_LEVEL_INFO,
                            "pair: depth %p -> rt %p %ux%u %s usage=0x%08X",
                            (void*)surface, (void*)rt, g_pairs[slot].rtDesc.Width,
                            g_pairs[slot].rtDesc.Height,
                            FormatName(g_pairs[slot].rtDesc.Format),
                            (unsigned)g_pairs[slot].rtDesc.Usage);
                    }
                }
                rt->Release();
            }
        }
        if (surface != g_boundDepth) {
            if (g_depthBindLogs < 40) {
                LogSurface("depth bind", surface);
                ++g_depthBindLogs;
            }
            g_boundDepth = surface;
        }
    }
    return result;
}

void HookDevice(IDirect3DDevice9* device) {
    if (!device) {
        return;
    }

    g_lastDevice = device;

    void** vtable = *(void***)device;
    if (vtable[kVtablePresent] != (void*)&PresentDetour) {
        g_realPresent = (PresentFn)hook::PatchVtable(vtable, kVtablePresent,
                                                     (void*)&PresentDetour);
        Log(EE_LEVEL_INFO, "device: Present hooked (real %p)", (void*)g_realPresent);
    } else if (!g_realPresent) {
        Log(EE_LEVEL_ERROR, "device: Present already points at us but the real "
                            "function was never recorded - not calling it");
        return;
    }
    if (vtable[kVtableReset] != (void*)&ResetDetour) {
        g_realReset = (ResetFn)hook::PatchVtable(vtable, kVtableReset,
                                                 (void*)&ResetDetour);
        Log(EE_LEVEL_INFO, "device: Reset hooked (real %p)", (void*)g_realReset);
    }

    /* The resource and bind slots. These are what make the difference between
       "a depth buffer exists somewhere" and "a depth buffer is bound while the
       world is drawn". They are installed once per shared vtable; on a second
       device the slot already holds our thunk and is left alone. */
    if (vtable[kVtableCreateTexture] != (void*)&CreateTextureDetour) {
        g_realCreateTexture = (CreateTextureFn)hook::PatchVtable(
            vtable, kVtableCreateTexture, (void*)&CreateTextureDetour);
        Log(EE_LEVEL_INFO, "device: CreateTexture hooked (real %p)",
            (void*)g_realCreateTexture);
    }
    if (vtable[kVtableCreateRenderTarget] != (void*)&CreateRenderTargetDetour) {
        g_realCreateRenderTarget = (CreateRenderTargetFn)hook::PatchVtable(
            vtable, kVtableCreateRenderTarget, (void*)&CreateRenderTargetDetour);
        Log(EE_LEVEL_INFO, "device: CreateRenderTarget hooked (real %p)",
            (void*)g_realCreateRenderTarget);
    }
    if (vtable[kVtableCreateDepthStencil] != (void*)&CreateDepthStencilDetour) {
        g_realCreateDepthStencil = (CreateDepthStencilFn)hook::PatchVtable(
            vtable, kVtableCreateDepthStencil, (void*)&CreateDepthStencilDetour);
        Log(EE_LEVEL_INFO, "device: CreateDepthStencilSurface hooked (real %p)",
            (void*)g_realCreateDepthStencil);
    }
    if (vtable[kVtableSetRenderTarget] != (void*)&SetRenderTargetDetour) {
        g_realSetRenderTarget = (SetRenderTargetFn)hook::PatchVtable(
            vtable, kVtableSetRenderTarget, (void*)&SetRenderTargetDetour);
        Log(EE_LEVEL_INFO, "device: SetRenderTarget hooked (real %p)",
            (void*)g_realSetRenderTarget);
    }
    if (vtable[kVtableSetDepthStencil] != (void*)&SetDepthStencilDetour) {
        g_realSetDepthStencil = (SetDepthStencilFn)hook::PatchVtable(
            vtable, kVtableSetDepthStencil, (void*)&SetDepthStencilDetour);
        Log(EE_LEVEL_INFO, "device: SetDepthStencilSurface hooked (real %p)",
            (void*)g_realSetDepthStencil);
    }

    D3DDEVICE_CREATION_PARAMETERS creation;
    ZeroMemory(&creation, sizeof(creation));
    if (SUCCEEDED(device->GetCreationParameters(&creation))) {
        Log(EE_LEVEL_INFO, "device: adapter=%u type=%s window=%p behaviour=0x%08X",
            creation.AdapterOrdinal, DeviceTypeName(creation.DeviceType),
            (void*)creation.hFocusWindow, (unsigned)creation.BehaviorFlags);
    }

    LogAppliedState("device", device);
}

/* A hook must never be able to call itself. If it ever does, the honest answer
   is to fail the call and say so, rather than recurse until the stack is gone:
   that is a crash the operator cannot read anything useful from. */
bool g_insideCreateDevice = false;

HRESULT STDMETHODCALLTYPE CreateDeviceDetour(IDirect3D9* self, UINT adapter,
                                             D3DDEVTYPE type, HWND window,
                                             DWORD behaviorFlags,
                                             D3DPRESENT_PARAMETERS* parameters,
                                             IDirect3DDevice9** device) {
    if (g_insideCreateDevice) {
        Log(EE_LEVEL_ERROR, "CreateDevice re-entered - the recorded original is our "
                            "own detour. Refusing to recurse; returning D3DERR_INVALIDCALL.");
        return D3DERR_INVALIDCALL;
    }
    if (!g_realCreateDevice) {
        Log(EE_LEVEL_ERROR, "CreateDevice called but the real function was never "
                            "recorded; returning D3DERR_INVALIDCALL.");
        return D3DERR_INVALIDCALL;
    }

    g_insideCreateDevice = true;

    Log(EE_LEVEL_INFO, "--- CreateDevice ---");
    Log(EE_LEVEL_INFO, "request: adapter=%u, type=%s, behaviourFlags=0x%08X",
        adapter, DeviceTypeName(type), (unsigned)behaviorFlags);
    LogPresentParameters("request", parameters);

    const HRESULT result = g_realCreateDevice(self, adapter, type, window,
                                              behaviorFlags, parameters, device);
    Log(EE_LEVEL_INFO, "CreateDevice -> 0x%08X, device %p", (unsigned)result,
        device ? (void*)*device : NULL);

    if (SUCCEEDED(result) && device && *device) {
        HookDevice(*device);
        CaptureAutoDepth(*device, parameters);
    }

    g_insideCreateDevice = false;
    return result;
}

/* ---- installing the hooks -------------------------------------------------
   `hook::PatchVtable` returns whatever was in the slot, and that is only the
   real function the *first* time. The game calls `Direct3DCreate9` twice and
   both objects share one vtable, so the second install would have handed back
   our own detour as the original - and the detour then called itself until the
   stack overflowed (0xc00000fd, 271,967 log lines in one millisecond, three
   crashes at launch).

   So: never patch a slot that already holds our own thunk, and never trust a
   hook to be installed only once. These functions are safe to call repeatedly
   and from any of the game's own entry points. */
void HookCreateDevice(void** vtable) {
    if (!vtable) {
        return;
    }
    if (vtable[kVtableCreateDevice] == (void*)&CreateDeviceDetour) {
        Log(EE_LEVEL_INFO, "IDirect3D9: CreateDevice already hooked (real %p), left alone",
            (void*)g_realCreateDevice);
        return;
    }
    g_realCreateDevice = (CreateDeviceFn)hook::PatchVtable(vtable, kVtableCreateDevice,
                                                           (void*)&CreateDeviceDetour);
    Log(EE_LEVEL_INFO, "IDirect3D9: CreateDevice hooked (real %p)",
        (void*)g_realCreateDevice);
}

IDirect3D9* WINAPI Direct3DCreate9Detour(UINT sdkVersion) {
    Log(EE_LEVEL_INFO, "=== Direct3DCreate9(sdkVersion=0x%X) ===", sdkVersion);

    IDirect3D9* direct3d = g_realDirect3DCreate9(sdkVersion);
    if (!direct3d) {
        Log(EE_LEVEL_ERROR, "Direct3DCreate9 returned null");
        return NULL;
    }

    /* The game calls this twice, so the inventory is only worth printing once.
       A single adapter list is 280 lines on this machine. */
    if (!g_reportedAdapters) {
        g_reportedAdapters = true;

        const UINT adapters = direct3d->GetAdapterCount();
        Log(EE_LEVEL_INFO, "adapters: %u", adapters);

        for (UINT adapter = 0; adapter < adapters; ++adapter) {
            D3DADAPTER_IDENTIFIER9 identifier;
            ZeroMemory(&identifier, sizeof(identifier));
            if (SUCCEEDED(direct3d->GetAdapterIdentifier(adapter, 0, &identifier))) {
                Log(EE_LEVEL_INFO, "  adapter %u: %s | driver %s", adapter,
                    identifier.Description, identifier.Driver);
            }

            char monitorLabel[64];
            _snprintf_s(monitorLabel, sizeof(monitorLabel), _TRUNCATE,
                        "  adapter %u monitor", adapter);
            LogMonitor(monitorLabel, direct3d->GetAdapterMonitor(adapter));

            D3DDISPLAYMODE mode;
            ZeroMemory(&mode, sizeof(mode));
            if (SUCCEEDED(direct3d->GetAdapterDisplayMode(adapter, &mode))) {
                Log(EE_LEVEL_INFO, "  desktop mode: %ux%u @%uHz format=%s",
                    mode.Width, mode.Height, mode.RefreshRate, FormatName(mode.Format));
            }

            const UINT count = direct3d->GetAdapterModeCount(adapter, D3DFMT_X8R8G8B8);
            Log(EE_LEVEL_INFO, "  fullscreen modes offered by the driver: %u", count);
            for (UINT index = 0; index < count; ++index) {
                D3DDISPLAYMODE entry;
                ZeroMemory(&entry, sizeof(entry));
                if (SUCCEEDED(direct3d->EnumAdapterModes(adapter, D3DFMT_X8R8G8B8,
                                                         index, &entry))) {
                    Log(EE_LEVEL_INFO, "      [%2u] %ux%u @%uHz", index,
                        entry.Width, entry.Height, entry.RefreshRate);
                }
            }
        }
    }

    HookCreateDevice(*(void***)direct3d);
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

    QueryPerformanceFrequency(&g_frames.frequency);
    QueryPerformanceCounter(&g_frames.bannerTime);
    g_frames.framesTotal = 0;
    ResetFrameWindow();

    /* The main module is where Direct3DCreate9 is imported. Hooking the import
       table means the game's own call site is redirected without touching a
       single instruction of its code. */
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    void* previous = hook::PatchIat(mainModule, "d3d9.dll", "Direct3DCreate9",
                                    (void*)&Direct3DCreate9Detour);
    if (!previous) {
        Log(EE_LEVEL_ERROR,
            "d3d9diag: Direct3DCreate9 is not in the import table of %08X - nothing hooked",
            (unsigned)mainModule);
        return 0;
    }

    g_realDirect3DCreate9 = (Direct3DCreate9Fn)previous;
    Log(EE_LEVEL_INFO, "d3d9diag: Direct3DCreate9 in %08X hooked (real %p)",
        (unsigned)mainModule, previous);

    ReportPotentialFrameLimiters();
    return 1;
}
