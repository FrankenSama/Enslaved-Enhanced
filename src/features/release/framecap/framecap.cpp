/* ---------------------------------------------------------------------------
   Enslaved Enhanced - frame cap
   ---------------------------------------------------------------------------
   A Present-based frame limiter with an F10 panel tab, plus a guard for the
   chapter 13 Fore Chamber softlock.

   The limiter
     A front-edge active-wait limiter, the RTSS "front edge sync" placement:
     the delay is applied immediately before the real Present, on a QPC grid,
     sleeping the bulk of the wait and spinning the last slice (capped at 3 ms)
     so the Present call lands on the target edge. The F10 Display tab locks a
     manual cap and sets the target; the plugin watches framecap.ini and applies
     changes live. A five-second log line reports the front-edge and back-edge
     standard deviation and worst sample.

   The guard
     In the Fore Chamber, Pigsy's third bomb throw can stall above 60 FPS and
     leave him spinning in place. Capping the whole chapter is heavy-handed, so
     the guard watches the chapter's own cutscene events instead:

       arm    when `ReleaseClamp1.bik` opens (the penultimate cutscene, after
              the first two bomb spots),
        disarm when the next cutscene starts - the last one, where Pigsy throws
               the bomb, is an in-engine camera cut: the FOV jumps and the camera
               position teleports in the same frame. The test is relative to the
               FOV just after the arm movie, so it is aspect-ratio independent
               and a speed/boost FOV change alone does not release it - or when
               any later movie opens, the camera object changes (level load /
               menu), or the timeout expires.

     The guard is armed only while `[Softlock] Enabled=1`. While it is armed it
     overrides the manual lock at GuardFps (60 by default); when it releases,
     the manual lock (or no cap) resumes.

   Every trigger is logged, so a session can be checked against the game's own
   timeline after the fact.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <shlobj.h>
#include <d3d9.h>
#include <dxgi.h>

#include <float.h>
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

const int kVtableCreateDevice = 16;
const int kVtablePresent = 17;
const int kVtable10CreateSwapChain = 10;
const int kVtable10Present = 8;

typedef IDirect3D9* (WINAPI *Direct3DCreate9Fn)(UINT);
typedef HRESULT (STDMETHODCALLTYPE *CreateDeviceFn)(IDirect3D9*, UINT,
                                                    D3DDEVTYPE, HWND, DWORD,
                                                    D3DPRESENT_PARAMETERS*,
                                                    IDirect3DDevice9**);
typedef HRESULT (STDMETHODCALLTYPE *PresentFn)(IDirect3DDevice9*, const RECT*,
                                               const RECT*, HWND,
                                               const RGNDATA*);
typedef HRESULT (WINAPI *CreateDXGIFactoryFn)(REFIID, void**);
typedef HRESULT (STDMETHODCALLTYPE *CreateSwapChain10Fn)(
    IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
typedef HRESULT (STDMETHODCALLTYPE *Present10Fn)(IDXGISwapChain*, UINT, UINT);
typedef void* (__stdcall *BinkOpenFn)(const char*, unsigned);
typedef void (__fastcall *CameraFn)(void*, void*);

Direct3DCreate9Fn g_realDirect3DCreate9 = NULL;
CreateDeviceFn    g_realCreateDevice = NULL;
PresentFn         g_realPresent = NULL;
CreateDXGIFactoryFn  g_realCreateFactory10 = NULL;
CreateSwapChain10Fn  g_realCreateSwapChain10 = NULL;
Present10Fn          g_realPresent10 = NULL;
BinkOpenFn        g_realBinkOpen = NULL;
CameraFn          g_realCamera = NULL;

struct Settings {
    bool     enabled;
    bool     lockFps;                /* manual lock (F10 Frame tab) */
    unsigned maxFps;                 /* manual target */

    bool        softlock;
    std::string armMovie;
    float       disarmFovDelta;      /* degrees from the post-movie baseline */
    unsigned    disarmCameraDelta;   /* world units in one frame */
    unsigned    guardFps;            /* safe cap while the guard is armed */
    unsigned    timeoutSeconds;
};

Settings g_settings = {
    true, false, 60,
    true, std::string("ReleaseClamp1.bik"), 2.0f, 500, 60, 180
};

/* Written by the camera / Bink threads (guard) and the Present thread (manual
   lock), read by the Present thread. volatile keeps each access a real load or
   store; LimitFrame additionally takes one snapshot so a concurrent SetCap can
   never change the value between its zero check and its division. */
volatile bool g_capOn = false;
volatile unsigned g_capFps = 0;
volatile bool g_guardArmed = false;
void* volatile g_guardCamera = NULL;
float g_guardFov = 0.0f;          /* baseline after the arm movie */
DWORD g_guardStart = 0;
std::string g_iniPath;

LARGE_INTEGER g_frequency;
LARGE_INTEGER g_nextFrame;
volatile LONG g_resetSchedule = 0;
bool g_highResTimer = false;

/* Front-edge interval telemetry: one summary line every five seconds. */
LARGE_INTEGER g_lastFrontEdge;
LONGLONG g_edgeSum = 0;
LONGLONG g_edgeSqSum = 0;
LONGLONG g_edgeMin = 0;
LONGLONG g_edgeMax = 0;
unsigned g_edgeCount = 0;
LONGLONG g_lateMax = 0;
unsigned g_lateCount = 0;
LONGLONG g_overMax = 0;
unsigned g_overCount = 0;
LONGLONG g_workMax = 0;

/* The back edge is when the real Present returns. It includes the present
   call itself, so it is the closest internal proxy for an overlay's frametime
   graph. */
LARGE_INTEGER g_lastBackEdge;
LONGLONG g_backSum = 0;
LONGLONG g_backSqSum = 0;
LONGLONG g_backMax = 0;
unsigned g_backCount = 0;

void ResetEdgeTelemetry() {
    g_lastFrontEdge.QuadPart = 0;
    g_edgeSum = 0;
    g_edgeSqSum = 0;
    g_edgeMin = 0;
    g_edgeMax = 0;
    g_edgeCount = 0;
    g_lateMax = 0;
    g_lateCount = 0;
    g_overMax = 0;
    g_overCount = 0;
    g_workMax = 0;
    g_lastBackEdge.QuadPart = 0;
    g_backSum = 0;
    g_backSqSum = 0;
    g_backMax = 0;
    g_backCount = 0;
}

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

bool EndsWithNoCase(const char* text, const char* suffix) {
    if (!text || !suffix || !suffix[0]) {
        return false;
    }
    const size_t textLength = strlen(text);
    const size_t suffixLength = strlen(suffix);
    if (textLength < suffixLength) {
        return false;
    }
    return _stricmp(text + textLength - suffixLength, suffix) == 0;
}

/* ---- limiter -------------------------------------------------------------- */

void BeginTimerResolution() {
    HMODULE winmm = LoadLibraryA("winmm.dll");
    if (!winmm) {
        return;
    }
    typedef UINT (WINAPI *TimeBeginPeriodFn)(UINT);
    TimeBeginPeriodFn begin =
        (TimeBeginPeriodFn)GetProcAddress(winmm, "timeBeginPeriod");
    if (begin && begin(1) == 0) {
        g_highResTimer = true;
        Log(EE_LEVEL_INFO, "framecap: 1 ms timer enabled for the limiter");
    }
}

void SetCap(unsigned fps, const char* reason) {
    const bool on = fps != 0;
    if (g_capOn == on && g_capFps == fps) {
        return;
    }
    g_capOn = on;
    g_capFps = fps;
    InterlockedExchange(&g_resetSchedule, 1);   /* start a fresh schedule */
    ResetEdgeTelemetry();
    if (on) {
        Log(EE_LEVEL_INFO, "framecap: cap ON at %u FPS (%s)", fps, reason);
    } else {
        Log(EE_LEVEL_INFO, "framecap: cap OFF (%s)", reason);
    }
}

void ApplyCapState() {
    if ((g_settings.lockFps || g_guardArmed) && !g_highResTimer) {
        BeginTimerResolution();
    }
    if (g_guardArmed) {
        SetCap(g_settings.guardFps, "softlock guard");
    } else if (g_settings.lockFps) {
        SetCap(g_settings.maxFps, "manual lock");
    } else {
        SetCap(0, "manual lock off");
    }
}

void LimitFrame() {
    const unsigned capFps = g_capFps;   /* one read: see g_capFps above */
    if (!g_capOn || capFps == 0) {
        return;
    }
    if (InterlockedExchange(&g_resetSchedule, 0)) {
        g_nextFrame.QuadPart = 0;
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const LONGLONG interval = g_frequency.QuadPart / capFps;
    const bool fresh = g_nextFrame.QuadPart == 0;
    if (fresh) {
        /* Anchor the grid on this frame but let it present right away; waiting
           a full interval here would add one long frame every time the cap or
           the guard switches on. */
        g_nextFrame = now;
        return;
    }
    g_nextFrame.QuadPart += interval;
    if (g_nextFrame.QuadPart < now.QuadPart) {
        g_nextFrame = now;   /* behind: do not try to catch up */
    }

    /* Front-edge active wait, the RTSS "active wait" shape: sleep the bulk,
       then spin the last slice so the Present call lands on the target edge.
       The spin window is capped at 3 ms and at half the frame interval, so a
       high target cannot burn a core. */
    const LONGLONG oneMillisecond = g_frequency.QuadPart / 1000;
    const bool entryLate = now.QuadPart > g_nextFrame.QuadPart;
    if (entryLate) {
        const LONGLONG late = now.QuadPart - g_nextFrame.QuadPart;
        if (late > oneMillisecond / 4) {
            ++g_lateCount;
            if (late > g_lateMax) {
                g_lateMax = late;
            }
        }
    }
    LONGLONG spin = interval / 2;
    if (spin > oneMillisecond * 3) {
        spin = oneMillisecond * 3;
    }
    if (spin < oneMillisecond / 4) {
        spin = oneMillisecond / 4;
    }
    while (now.QuadPart < g_nextFrame.QuadPart) {
        const LONGLONG remaining = g_nextFrame.QuadPart - now.QuadPart;
        if (remaining > spin) {
            if (g_highResTimer) {
                Sleep(1);
            } else {
                SwitchToThread();
            }
        } else {
            YieldProcessor();
        }
        QueryPerformanceCounter(&now);
    }
    if (!entryLate && now.QuadPart > g_nextFrame.QuadPart) {
        const LONGLONG over = now.QuadPart - g_nextFrame.QuadPart;
        if (over > oneMillisecond / 4) {
            ++g_overCount;
            if (over > g_overMax) {
                g_overMax = over;
            }
        }
    }
}

/* ---- guard ---------------------------------------------------------------- */

void DisarmGuard(const char* reason) {
    if (!g_guardArmed) {
        return;
    }
    g_guardArmed = false;
    g_guardCamera = NULL;
    g_guardFov = 0.0f;
    Log(EE_LEVEL_INFO, "framecap: guard released: %s", reason);
    ApplyCapState();
}

void ArmGuard(const char* movie) {
    if (!g_settings.softlock || g_guardArmed) {
        return;
    }
    g_guardArmed = true;
    g_guardCamera = NULL;
    g_guardFov = 0.0f;
    g_guardStart = GetTickCount();
    ApplyCapState();
    Log(EE_LEVEL_INFO, "framecap: guard armed by \"%s\" - Pigsy's bomb window "
        "is capped at %u FPS until the next cutscene (timeout %us)",
        movie ? movie : "?", g_settings.guardFps, g_settings.timeoutSeconds);
}

/* ---- Bink ----------------------------------------------------------------- */

void* __stdcall BinkOpenDetour(const char* name, unsigned flags) {
    unsigned magic = 0;
    char path[260] = { 0 };
    if (name) {
        __try {
            magic = *(const unsigned*)name;
            if (magic != 0x694B4942u) {   /* not a memory "BIKi" blob */
                int i = 0;
                for (; i < (int)sizeof(path) - 1; ++i) {
                    const char c = name[i];
                    if (c == 0) {
                        break;
                    }
                    if (c < 32 || c > 126) {
                        i = 0;
                        break;
                    }
                    path[i] = c;
                }
                path[i] = 0;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            magic = 0;
            path[0] = 0;
        }
    }

    void* bink = g_realBinkOpen ? g_realBinkOpen(name, flags) : NULL;

    if (path[0]) {
        Log(EE_LEVEL_INFO, "framecap: movie open \"%s\" flags=%08X -> %p",
            path, flags, bink);
        if (g_settings.softlock &&
            EndsWithNoCase(path, g_settings.armMovie.c_str())) {
            ArmGuard(path);
        } else if (g_guardArmed) {
            DisarmGuard("the next movie started");
        }
    } else {
        Log(EE_LEVEL_INFO, "framecap: movie open (memory) first=%08X flags=%08X "
            "-> %p", magic, flags, bink);
        if (g_guardArmed) {
            DisarmGuard("the next movie started");
        }
    }
    return bink;
}

/* ---- camera ---------------------------------------------------------------
   0xAE8410 is the camera POV update. It copies the POV into a cache and runs
   once per rendered frame; +0x58 is the authored FOV and +0x68..+0x70 the POV
   location. A cut shows up as a one-frame jump in that location.

   The detour is a tail jump: the update takes no register arguments beyond
   `this` in ECX and must see the caller's stack unchanged.
   --------------------------------------------------------------------------- */

void __cdecl CameraTick(void* self) {
    if (!self || !g_guardArmed) {
        return;
    }

    float fov = 0.0f;
    float v[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    __try {
        fov = *(const float*)((const unsigned char*)self + 0x58);
        v[0] = *(const float*)((const unsigned char*)self + 0x68);
        v[1] = *(const float*)((const unsigned char*)self + 0x6C);
        v[2] = *(const float*)((const unsigned char*)self + 0x70);
        v[3] = *(const float*)((const unsigned char*)self + 0x74);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    for (int i = 0; i < 4; ++i) {
        if (!_finite(v[i])) {
            v[i] = 0.0f;
        }
    }
    if (!_finite(fov)) {
        fov = 0.0f;
    }

    const DWORD now = GetTickCount();

    static bool first = true;
    static float previous[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    static float previousFov = 0.0f;
    static DWORD lastReport = 0;

    const float delta = fabsf(v[0] - previous[0]) + fabsf(v[1] - previous[1]) +
                        fabsf(v[2] - previous[2]) + fabsf(v[3] - previous[3]);

    if (g_guardArmed) {
        bool firstArmedTick = false;
        if (!g_guardCamera) {
            g_guardCamera = self;
            g_guardFov = fov;
            firstArmedTick = true;
        }
        if (self != g_guardCamera) {
            DisarmGuard("the camera object changed");
        } else if (!firstArmedTick && g_settings.disarmFovDelta > 0.0f &&
                   fabsf(fov - g_guardFov) >= g_settings.disarmFovDelta &&
                   delta >= (float)g_settings.disarmCameraDelta) {
            const float baseline = g_guardFov;
            DisarmGuard("the next cutscene started");
            Log(EE_LEVEL_INFO, "framecap: cutscene release - FOV %.2f "
                "(baseline %.2f), camera delta %.0f", fov, baseline, delta);
        } else if (g_settings.timeoutSeconds > 0 &&
                   now - g_guardStart > g_settings.timeoutSeconds * 1000u) {
            DisarmGuard("guard timeout");
        }
    }

    if (first || delta >= 300.0f || fabsf(fov - previousFov) > 1.0f ||
        now - lastReport >= 5000) {
        Log(EE_LEVEL_INFO, "framecap: camera fov=%.2f pos=%.0f,%.0f,%.0f "
            "delta=%.0f tick=%u%s", fov, v[0], v[1], v[2], delta, now,
            g_guardArmed ? " [guard]" : "");
        lastReport = now;
    }
    previous[0] = v[0];
    previous[1] = v[1];
    previous[2] = v[2];
    previous[3] = v[3];
    previousFov = fov;
    first = false;
}

extern "C" __declspec(naked) void CameraDetour() {
    __asm {
        pushad
        pushfd
        push ecx            /* this */
        call CameraTick
        add esp, 4
        popfd
        popad
        jmp dword ptr [g_realCamera]
    }
}

/* ---- Present -------------------------------------------------------------- */

bool g_insideCreateDevice = false;

void PollManualSettings() {
    if (g_iniPath.empty()) {
        return;
    }
    static DWORD lastPoll = 0;
    const DWORD now = GetTickCount();
    if (lastPoll && now - lastPoll < 1000) {
        return;
    }
    lastPoll = now;

    /* One GetFileAttributesEx per second instead of two profile reads: the
       profile API opens and parses the file, which is avoidable while the
       panel is not editing it. */
    static FILETIME cachedWrite = { 0, 0 };
    static DWORD cachedSize = 0;
    static bool haveCache = false;
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (GetFileAttributesExA(g_iniPath.c_str(), GetFileExInfoStandard,
                             &info)) {
        if (haveCache &&
            cachedWrite.dwLowDateTime ==
                info.ftLastWriteTime.dwLowDateTime &&
            cachedWrite.dwHighDateTime ==
                info.ftLastWriteTime.dwHighDateTime &&
            cachedSize == info.nFileSizeLow) {
            return;
        }
        cachedWrite = info.ftLastWriteTime;
        cachedSize = info.nFileSizeLow;
        haveCache = true;
    }

    const bool lock = GetPrivateProfileIntA("Cap", "LockFps", 0,
                                           g_iniPath.c_str()) != 0;
    unsigned fps = (unsigned)GetPrivateProfileIntA("Cap", "MaxFps", 60,
                                                   g_iniPath.c_str());
    if (fps < 20) {
        fps = 20;
    }
    if (fps > 300) {
        fps = 300;
    }
    if (lock != g_settings.lockFps || fps != g_settings.maxFps) {
        g_settings.lockFps = lock;
        g_settings.maxFps = fps;
        ApplyCapState();
        Log(EE_LEVEL_INFO, "framecap: manual lock %s at %u FPS",
            lock ? "on" : "off", fps);
    }
}

void PresentBefore() {
    if (g_settings.enabled) {
        if (g_capOn && g_lastBackEdge.QuadPart) {
            LARGE_INTEGER workNow;
            QueryPerformanceCounter(&workNow);
            if (workNow.QuadPart > g_lastBackEdge.QuadPart) {
                const LONGLONG work = workNow.QuadPart - g_lastBackEdge.QuadPart;
                if (work > g_workMax) {
                    g_workMax = work;
                }
            }
        }
        PollManualSettings();
        LimitFrame();

        /* Record the interval between successive front edges (the moment the
           real Present is entered). The five-second line reports its standard
           deviation and worst sample, so the pacing can be judged without an
           external overlay. */
        LARGE_INTEGER edge;
        QueryPerformanceCounter(&edge);
        if (g_capOn) {
            if (g_lastFrontEdge.QuadPart) {
                const LONGLONG delta = edge.QuadPart - g_lastFrontEdge.QuadPart;
                if (delta > 0) {
                    g_edgeSum += delta;
                    g_edgeSqSum += delta * delta;
                    if (g_edgeMin == 0 || delta < g_edgeMin) {
                        g_edgeMin = delta;
                    }
                    if (delta > g_edgeMax) {
                        g_edgeMax = delta;
                    }
                    ++g_edgeCount;
                }
            }
            g_lastFrontEdge = edge;
        }

        /* A rate line every five seconds while the cap is on, so a recording
           shows whether the limiter actually held the target. */
        static DWORD windowStart = 0;
        static unsigned frames = 0;
        static bool lastCap = false;
        ++frames;
        const DWORD now = GetTickCount();
        if (windowStart == 0 || lastCap != g_capOn) {
            windowStart = now;
            frames = 0;
        }
        if (g_capOn && now - windowStart >= 5000) {
            double sdMs = 0.0;
            double maxMs = 0.0;
            if (g_edgeCount > 1) {
                const double mean = (double)g_edgeSum / (double)g_edgeCount;
                double variance =
                    (double)g_edgeSqSum / (double)g_edgeCount - mean * mean;
                if (variance < 0.0) {
                    variance = 0.0;
                }
                sdMs = sqrt(variance) * 1000.0 / (double)g_frequency.QuadPart;
                maxMs = (double)g_edgeMax * 1000.0 / (double)g_frequency.QuadPart;
            }
            double backSdMs = 0.0;
            double backMaxMs = 0.0;
            if (g_backCount > 1) {
                const double mean = (double)g_backSum / (double)g_backCount;
                double variance =
                    (double)g_backSqSum / (double)g_backCount - mean * mean;
                if (variance < 0.0) {
                    variance = 0.0;
                }
                backSdMs =
                    sqrt(variance) * 1000.0 / (double)g_frequency.QuadPart;
                backMaxMs =
                    (double)g_backMax * 1000.0 / (double)g_frequency.QuadPart;
            }
            const double qpcToMs = 1000.0 / (double)g_frequency.QuadPart;
            Log(EE_LEVEL_INFO, "framecap: ~%.1f FPS (target %u), front-edge "
                "sd=%.2f max=%.2f ms, back-edge sd=%.2f max=%.2f ms, "
                "late %.2f/%u over %.2f/%u work max %.2f ms",
                frames * 1000.0f / (float)(now - windowStart), g_capFps,
                sdMs, maxMs, backSdMs, backMaxMs,
                (double)g_lateMax * qpcToMs, g_lateCount,
                (double)g_overMax * qpcToMs, g_overCount,
                (double)g_workMax * qpcToMs);
            ResetEdgeTelemetry();
            windowStart = now;
            frames = 0;
        }
        lastCap = g_capOn;
    }

}

void PresentAfter() {
    if (g_settings.enabled && g_capOn) {
        LARGE_INTEGER back;
        QueryPerformanceCounter(&back);
        if (g_lastBackEdge.QuadPart) {
            const LONGLONG delta = back.QuadPart - g_lastBackEdge.QuadPart;
            if (delta > 0) {
                g_backSum += delta;
                g_backSqSum += delta * delta;
                if (delta > g_backMax) {
                    g_backMax = delta;
                }
                ++g_backCount;
            }
        }
        g_lastBackEdge = back;
    }
}

HRESULT STDMETHODCALLTYPE PresentDetour(IDirect3DDevice9* self,
                                        const RECT* source,
                                        const RECT* destination, HWND window,
                                        const RGNDATA* dirty) {
    PresentBefore();
    const HRESULT presentResult =
        g_realPresent ? g_realPresent(self, source, destination, window, dirty)
                      : D3DERR_INVALIDCALL;
    PresentAfter();
    return presentResult;
}

HRESULT STDMETHODCALLTYPE Present10Detour(IDXGISwapChain* swapChain,
                                          UINT syncInterval, UINT flags) {
    PresentBefore();
    const HRESULT presentResult =
        g_realPresent10 ? g_realPresent10(swapChain, syncInterval, flags)
                        : DXGI_ERROR_INVALID_CALL;
    PresentAfter();
    return presentResult;
}

HRESULT STDMETHODCALLTYPE CreateSwapChain10Detour(
    IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc,
    IDXGISwapChain** swapChain) {
    if (!g_realCreateSwapChain10) {
        return DXGI_ERROR_INVALID_CALL;
    }
    const HRESULT result =
        g_realCreateSwapChain10(factory, device, desc, swapChain);
    if (SUCCEEDED(result) && swapChain && *swapChain) {
        void** vtable = *(void***)*swapChain;
        if (vtable && vtable[kVtable10Present] != (void*)&Present10Detour) {
            void* previous = hook::PatchVtable(vtable, kVtable10Present,
                                               (void*)&Present10Detour);
            if (previous) {
                g_realPresent10 = (Present10Fn)previous;
                Log(EE_LEVEL_INFO, "framecap: D3D10 Present hooked (real %p)",
                    previous);
            }
        }
    }
    return result;
}

HRESULT WINAPI CreateDXGIFactoryDetour(REFIID riid, void** factory) {
    if (!g_realCreateFactory10) {
        return E_FAIL;
    }
    const HRESULT result = g_realCreateFactory10(riid, factory);
    if (SUCCEEDED(result) && factory && *factory) {
        void** vtable = *(void***)*factory;
        if (vtable &&
            vtable[kVtable10CreateSwapChain] !=
                (void*)&CreateSwapChain10Detour) {
            void* previous = hook::PatchVtable(
                vtable, kVtable10CreateSwapChain,
                (void*)&CreateSwapChain10Detour);
            if (previous) {
                g_realCreateSwapChain10 = (CreateSwapChain10Fn)previous;
                Log(EE_LEVEL_INFO,
                    "framecap: DXGI CreateSwapChain hooked for D3D10 (real %p)",
                    previous);
            }
        }
    }
    return result;
}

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
                                              behaviorFlags, parameters,
                                              device);
    g_insideCreateDevice = false;
    if (SUCCEEDED(result) && device && *device) {
        void** vtable = *(void***)*device;
        if (vtable && vtable[kVtablePresent] != (void*)&PresentDetour) {
            void* previous = hook::PatchVtable(vtable, kVtablePresent,
                                               (void*)&PresentDetour);
            if (previous) {
                g_realPresent = (PresentFn)previous;
                Log(EE_LEVEL_INFO, "framecap: Present hooked (real %p)",
                    previous);
            }
        }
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

/* ---- settings ------------------------------------------------------------- */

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

const char* kDefaultIni =
    "; Frame cap and Chapter 13 softlock guard.\r\n"
    "; The Display tab locks the manual cap; the guard caps only the Fore Chamber bomb window.\r\n"
    "[Cap]\r\n"
    "; Master switch: 0 turns the cap and the guard off.\r\n"
    "Enabled=1\r\n"
    "; 1 = lock the frame rate to MaxFps.\r\n"
    "LockFps=0\r\n"
    "; Manual target in FPS (20-300).\r\n"
    "MaxFps=60\r\n"
    "\r\n"
    "[Softlock]\r\n"
    "; 1 = enable the Chapter 13 softlock guard.\r\n"
    "Enabled=1\r\n"
    "; Safe cap while the guard is armed.\r\n"
    "GuardFps=60\r\n"
    "; The cutscene that opens the dangerous window.\r\n"
    "ArmMovie=ReleaseClamp1.bik\r\n"
    "\r\n"
    "; The guard releases when the FOV moves by at least this many degrees and the camera jumps DisarmCameraDelta units in one frame.\r\n"
    "DisarmFovDelta=2\r\n"
    "; The camera jump in world units that, with the FOV jump, ends the guard.\r\n"
    "DisarmCameraDelta=500\r\n"
    "; Safety net if the next cutscene never arrives.\r\n"
    "TimeoutSeconds=180\r\n";

void WriteDefaultIniIfMissing(const std::string& path) {
    if (path.empty() ||
        GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, kDefaultIni, (DWORD)strlen(kDefaultIni), &written, NULL);
    CloseHandle(file);
}

void LoadSettings(const std::string& path) {
    const char* ini = path.empty() ? NULL : path.c_str();

    g_settings.enabled = GetPrivateProfileIntA("Cap", "Enabled", 1, ini) != 0;
    g_settings.lockFps =
        GetPrivateProfileIntA("Cap", "LockFps", 0, ini) != 0;
    g_settings.maxFps =
        (unsigned)GetPrivateProfileIntA("Cap", "MaxFps", 60, ini);

    if (g_settings.maxFps < 20) {
        g_settings.maxFps = 20;
    }
    if (g_settings.maxFps > 300) {
        g_settings.maxFps = 300;
    }

    g_settings.softlock =
        GetPrivateProfileIntA("Softlock", "Enabled", 1, ini) != 0;
    char movie[260] = { 0 };
    GetPrivateProfileStringA("Softlock", "ArmMovie", "ReleaseClamp1.bik",
                             movie, (DWORD)sizeof(movie), ini);
    g_settings.armMovie = movie[0] ? movie : "ReleaseClamp1.bik";

    char fov[64] = { 0 };
    GetPrivateProfileStringA("Softlock", "DisarmFovDelta", "2", fov,
                             (DWORD)sizeof(fov), ini);
    g_settings.disarmFovDelta = (float)atof(fov);
    if (g_settings.disarmFovDelta < 0.0f) {
        g_settings.disarmFovDelta = 0.0f;
    }
    if (g_settings.disarmFovDelta > 90.0f) {
        g_settings.disarmFovDelta = 90.0f;
    }
    g_settings.disarmCameraDelta = (unsigned)GetPrivateProfileIntA(
        "Softlock", "DisarmCameraDelta", 500, ini);
    if (g_settings.disarmCameraDelta > 100000u) {
        g_settings.disarmCameraDelta = 100000u;
    }

    g_settings.guardFps = (unsigned)GetPrivateProfileIntA(
        "Softlock", "GuardFps", 60, ini);
    if (g_settings.guardFps < 20) {
        g_settings.guardFps = 20;
    }
    if (g_settings.guardFps > 120) {
        g_settings.guardFps = 120;
    }

    const int timeout =
        GetPrivateProfileIntA("Softlock", "TimeoutSeconds", 180, ini);
    g_settings.timeoutSeconds = timeout > 0 ? (unsigned)timeout : 0;
}

bool WantsD3D10RendererForFrameCap() {
    const char* commandLine = GetCommandLineA();
    if (commandLine) {
        for (const char* p = commandLine; *p; ++p) {
            if (_strnicmp(p, "d3d10", 5) == 0) {
                return true;
            }
        }
    }
    char documents[MAX_PATH] = { 0 };
    if (FAILED(SHGetFolderPathA(NULL, CSIDL_PERSONAL, NULL, 0, documents))) {
        return false;
    }
    char path[MAX_PATH];
    sprintf_s(path, sizeof(path),
              "%s\\My Games\\UnrealEngine3\\MonkeyGame\\Config\\MonkeyEngine.ini",
              documents);
    char value[32] = { 0 };
    GetPrivateProfileStringA("SystemSettings", "AllowD3D10", "", value,
                             sizeof(value), path);
    if (!value[0]) {
        return false;
    }
    return !(_stricmp(value, "false") == 0 || strcmp(value, "0") == 0);
}

} // namespace

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(
    const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    const std::string directory = ModuleDirectory();
    const std::string ini =
        directory.empty() ? std::string() : directory + "\\framecap.ini";
    g_iniPath = ini;
    WriteDefaultIniIfMissing(ini);
    LoadSettings(ini);

    QueryPerformanceFrequency(&g_frequency);
    g_nextFrame.QuadPart = 0;

    if (!g_settings.enabled) {
        Log(EE_LEVEL_INFO, "framecap: disabled in framecap.ini");
        return 1;
    }

    ApplyCapState();

    Log(EE_LEVEL_INFO, "framecap: manual lock %s at %u FPS, softlock guard %s "
        "(\"%s\", %u FPS, release at FOV +%.1f and camera %.0f, timeout %us)",
        g_settings.lockFps ? "on" : "off", g_settings.maxFps,
        g_settings.softlock ? "on" : "off", g_settings.armMovie.c_str(),
        g_settings.guardFps, g_settings.disarmFovDelta,
        (float)g_settings.disarmCameraDelta, g_settings.timeoutSeconds);

    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);

    g_realDirect3DCreate9 = (Direct3DCreate9Fn)hook::PatchIat(
        mainModule, "d3d9.dll", "Direct3DCreate9",
        (void*)&Direct3DCreate9Detour);
    if (!g_realDirect3DCreate9) {
        Log(EE_LEVEL_ERROR, "framecap: Direct3DCreate9 is not in the import "
            "table; the cap cannot work");
        return 0;
    }
    if (WantsD3D10RendererForFrameCap()) {
        g_realCreateFactory10 = (CreateDXGIFactoryFn)hook::PatchDelayIat(
            mainModule, "dxgi.dll", "CreateDXGIFactory",
            (void*)&CreateDXGIFactoryDetour);
        if (g_realCreateFactory10) {
            Log(EE_LEVEL_INFO, "framecap: DXGI CreateDXGIFactory hooked for "
                "D3D10 Present");
        } else {
            Log(EE_LEVEL_WARN, "framecap: CreateDXGIFactory delay import not "
                "found; the D3D10 Present hook is unavailable");
        }
    } else {
        Log(EE_LEVEL_INFO, "framecap: D3D9 renderer selected; the D3D10/DXGI "
            "Present hook is not installed");
    }

    if (g_settings.softlock) {
        void* previous = hook::PatchIat(mainModule, "binkw32.dll",
                                        "_BinkOpen@8",
                                        (void*)&BinkOpenDetour);
        if (previous) {
            g_realBinkOpen = (BinkOpenFn)previous;
        } else {
            Log(EE_LEVEL_WARN, "framecap: BinkOpen is not in the import "
                "table; the guard cannot arm");
            g_settings.softlock = false;
        }

        /* 0xAE8410 starts with push ebp; mov ebp,esp; and esp,0F0h (6 bytes). */
        unsigned char* camera = (unsigned char*)(mainModule + 0x00AE8410u);
        if (camera[0] == 0x55 && camera[1] == 0x8B && camera[2] == 0xEC &&
            camera[3] == 0x83 && camera[4] == 0xE4 && camera[5] == 0xF0) {
            void* trampoline =
                hook::InstallJmpHook(camera, (void*)&CameraDetour, 6);
            if (trampoline) {
                g_realCamera = (CameraFn)trampoline;
                Log(EE_LEVEL_INFO, "framecap: camera update at %08X hooked "
                    "(real %p)", (unsigned)(uintptr_t)camera, trampoline);
            } else {
                Log(EE_LEVEL_WARN, "framecap: could not hook the camera "
                    "update; the guard is off");
                g_settings.softlock = false;
            }
        } else {
            Log(EE_LEVEL_WARN, "framecap: %08X does not start like the camera "
                "update; the guard is off",
                (unsigned)(uintptr_t)camera);
            g_settings.softlock = false;
        }
    }

    Log(EE_LEVEL_INFO, "framecap: ready - manual lock is %s at %u FPS, guard "
        "%u FPS", g_settings.lockFps ? "on" : "off", g_settings.maxFps,
        g_settings.guardFps);
    return 1;
}
