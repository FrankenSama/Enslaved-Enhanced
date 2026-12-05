/* ---------------------------------------------------------------------------
   Enslaved Enhanced - cutscene probe
   ---------------------------------------------------------------------------
   Development tool. It changes nothing: every call is passed straight through
   and what it finds goes to the loader's log.

   Why it exists
     The chapter 13 Fore Chamber sequence mixes pre-rendered Bink films with
     in-engine camera work. To place a frame cap around the one bad transition
     we need to know when each cutscene starts and ends, and when the camera
     cuts without a film.

   What it prints
     - `BINK open` / `BINK close` with the pointer, flags and tick. The boot
       films are opened from memory (the name argument starts with `BIK`), so
       the name is not a path; the order and timing identify the film.
     - `CAM` when the camera object that feeds the FOV getter changes its basis
       by a visible amount, or once a second as a heartbeat. `0xAE8410` copies
       the basis from `+0x68..+0x74`, which is where an in-engine camera cut
       shows up as a discontinuity.

   Installed as `cutprobe.asi` for one recording session and removed after.
   Do not load it together with `framecap.asi`: both hook the camera update at
   0xAE8410, and two jump hooks on one address break each other.
   --------------------------------------------------------------------------- */
#include <windows.h>

#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>

#include "core/hook.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;
bool g_enabled = true;

const char* kDefaultIni =
    "; Cutscene probe - diagnostic only, changes nothing.\r\n"
    "[Probe]\r\n"
    "Enabled=1\r\n";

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

/* ---- Bink ----------------------------------------------------------------- */

typedef void* (__stdcall *BinkOpenFn)(const char* name, unsigned flags);
typedef void  (__stdcall *BinkCloseFn)(void* bink);

BinkOpenFn  g_realBinkOpen = NULL;
BinkCloseFn g_realBinkClose = NULL;

void* __stdcall BinkOpenDetour(const char* name, unsigned flags) {
    unsigned magic = 0;
    char text[200] = { 0 };
    if (name) {
        __try {
            magic = *(const unsigned*)name;
            if (magic != 0x694B4942u) {   /* not a memory `BIKi` blob */
                int i = 0;
                for (; i < (int)sizeof(text) - 1; ++i) {
                    const char c = name[i];
                    if (c == 0) {
                        break;
                    }
                    if (c < 32 || c > 126) {
                        i = 0;
                        break;
                    }
                    text[i] = c;
                }
                text[i] = 0;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            magic = 0;
            text[0] = 0;
        }
    }
    void* bink = g_realBinkOpen ? g_realBinkOpen(name, flags) : NULL;
    if (g_enabled) {
        if (text[0]) {
            Log(EE_LEVEL_INFO, "cutprobe: BINK open path=\"%s\" flags=%08X -> %p "
                "tick=%u", text, flags, bink, GetTickCount());
        } else {
            Log(EE_LEVEL_INFO, "cutprobe: BINK open memory first=%08X flags=%08X "
                "-> %p tick=%u", magic, flags, bink, GetTickCount());
        }
    }
    return bink;
}

void __stdcall BinkCloseDetour(void* bink) {
    if (g_enabled) {
        Log(EE_LEVEL_INFO, "cutprobe: BINK close %p tick=%u", bink,
            GetTickCount());
    }
    if (g_realBinkClose) {
        g_realBinkClose(bink);
    }
}

/* ---- camera --------------------------------------------------------------- */

typedef void (__fastcall *CamFn)(void*, void*);
CamFn g_realCam = NULL;

void __cdecl LogCam(void* self) {
    if (!g_enabled || !self) {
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
            v[i] = 0.0f;   /* a cutscene can leave this field uninitialised */
        }
    }

    static bool first = true;
    static float prev[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    static float prevFov = 0.0f;
    static DWORD lastReport = 0;
    static bool markDown = false;

    const float delta = fabsf(v[0] - prev[0]) + fabsf(v[1] - prev[1]) +
                        fabsf(v[2] - prev[2]) + fabsf(v[3] - prev[3]);
    const DWORD now = GetTickCount();

    /* F8 drops a user marker into the log so a cutscene can be labelled. */
    const bool mark = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (mark && !markDown) {
        Log(EE_LEVEL_INFO, "cutprobe: MARK fov=%.2f v=%.3f,%.3f,%.3f tick=%u",
            fov, v[0], v[1], v[2], now);
    }
    markDown = mark;

    if (first || delta >= 500.0f || fabsf(fov - prevFov) > 0.5f ||
        now - lastReport >= 5000) {
        Log(EE_LEVEL_INFO, "cutprobe: CAM self=%p fov=%.2f v=%.3f,%.3f,%.3f,"
            "%.3f delta=%.3f tick=%u", self, fov, v[0], v[1], v[2], v[3],
            delta, now);
        lastReport = now;
    }
    prev[0] = v[0];
    prev[1] = v[1];
    prev[2] = v[2];
    prev[3] = v[3];
    prevFov = fov;
    first = false;
}

/* The camera update takes stack arguments. A tail jump keeps the original
   stack and registers exactly as the caller left them, so the trampoline's
   prologue runs in the frame the function expects. */
extern "C" __declspec(naked) void CamDetour() {
    __asm {
        pushad
        pushfd
        push ecx            /* self; the update is __thiscall */
        call LogCam
        add esp, 4
        popfd
        popad
        jmp dword ptr [g_realCam]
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

void WriteDefaultIniIfMissing(const std::string& path) {
    if (path.empty() || GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, kDefaultIni, (DWORD)strlen(kDefaultIni), &written, NULL);
    CloseHandle(file);
}

} // namespace

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    const std::string directory = ModuleDirectory();
    const std::string ini = directory.empty() ? std::string()
                                              : directory + "\\cutprobe.ini";
    WriteDefaultIniIfMissing(ini);
    g_enabled = GetPrivateProfileIntA("Probe", "Enabled", 1,
                                      ini.empty() ? NULL : ini.c_str()) != 0;
    if (!g_enabled) {
        Log(EE_LEVEL_INFO, "cutprobe: disabled in cutprobe.ini");
        return 1;
    }

    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);

    void* previous = hook::PatchIat(mainModule, "binkw32.dll", "_BinkOpen@8",
                                    (void*)&BinkOpenDetour);
    if (previous) {
        g_realBinkOpen = (BinkOpenFn)previous;
        Log(EE_LEVEL_INFO, "cutprobe: BinkOpen hooked (real %p)", previous);
    } else {
        Log(EE_LEVEL_WARN, "cutprobe: BinkOpen is not in the import table");
    }
    previous = hook::PatchIat(mainModule, "binkw32.dll", "_BinkClose@4",
                              (void*)&BinkCloseDetour);
    if (previous) {
        g_realBinkClose = (BinkCloseFn)previous;
        Log(EE_LEVEL_INFO, "cutprobe: BinkClose hooked (real %p)", previous);
    } else {
        Log(EE_LEVEL_WARN, "cutprobe: BinkClose is not in the import table");
    }

    /* 0xAE8410 starts with push ebp; mov ebp,esp; and esp,0F0h (6 bytes). */
    unsigned char* camera = (unsigned char*)(mainModule + 0x00AE8410u);
    if (camera[0] == 0x55 && camera[1] == 0x8B && camera[2] == 0xEC &&
        camera[3] == 0x83 && camera[4] == 0xE4 && camera[5] == 0xF0) {
        void* trampoline = hook::InstallJmpHook(camera, (void*)&CamDetour, 6);
        if (trampoline) {
            g_realCam = (CamFn)trampoline;
            Log(EE_LEVEL_INFO, "cutprobe: camera update at %08X hooked (real %p)",
                (unsigned)(uintptr_t)camera, trampoline);
        } else {
            Log(EE_LEVEL_WARN, "cutprobe: could not hook the camera update");
        }
    } else {
        Log(EE_LEVEL_WARN, "cutprobe: %08X does not start like the camera update",
            (unsigned)(uintptr_t)camera);
    }

    return 1;
}
