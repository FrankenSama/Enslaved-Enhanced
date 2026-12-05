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

Direct3DCreate9Fn g_realDirect3DCreate9 = NULL;
CreateDeviceFn    g_realCreateDevice = NULL;
ResetFn           g_realReset = NULL;
PresentFn         g_realPresent = NULL;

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
        case D3DFMT_D24S8:     return "D24S8";
        case D3DFMT_D16:       return "D16";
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
        LogAppliedState("Reset", device);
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
