/* ---------------------------------------------------------------------------
   Enslaved Enhanced - HUD probe
   ---------------------------------------------------------------------------
   A development tool. It changes nothing: the frame it hooks is called and
   allowed to run to completion exactly as before, and the widget is only read
   afterwards. Everything it finds goes to the loader's log. It ships disabled,
   as `hudprobe.asi.off`, in the same way as `resprobe.asi` and `d3d9diag.asi`.

   Why it exists
     KI-008: the HUD is drawn in fixed pixels authored for 1280x720, so at
     2560x1440 it is half size. Three ini keys were tested and none works
     (F-016, F-052, F-053), because the HUD's geometry is computed in
     UnrealScript and cached, while the ini only ever supplies class defaults
     that the transition system overwrites (F-055).

     The native side does hand us the object once per widget per frame, in
     `UMKHUDWidget::UpdateTransitions` (RVA 0x12246E0 on build F0C4BEBE).
     That is where a fix will write `m_WidgetScale`, so that is where this
     probe reads. It reports what the widget actually holds, so the offsets
     recovered statically can be checked against live values before anything
     in the game is written to.

   What it prints
     - One line per distinct widget object, the first time it is seen, and a
       second line after `SampleAt` sightings so that values which settle
       during the first frames (the screen size in particular) are captured
       as well.
     - Per widget: the vtable (which names the class), the parent pointer,
       `m_WidgetScale` (+0x78), `m_Size` (+0x80/+0x84), the bool dword
       (+0x7C), the cached scale and size (+0x154, +0x158), the screen size
       the widget believes it has (+0x140/+0x144), and the HUD object (+0x4C).
     - A closing summary: how many calls and how many distinct widgets.

   The check that matters
     The health bar's `m_Size` should read 256 x 256, because that is what
     `[MonkeyGame.MKHUD_HealthBars]` says in `MonkeyHUDWidgets.ini`. If it
     does, the +0x80/+0x84 offset inherited from exp-021 is right and a fix
     may write there. If it reads something else, the probe has done its job
     by stopping us from writing to the wrong field.

   Cost
     One hook, a handful of loads per widget per frame, and at most
     `MaxWidgets * 2` log lines. No allocations, no writes, no scanning.
   --------------------------------------------------------------------------- */
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>

#include "core/hook.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;
std::string g_iniPath;

/* ---- the widget, as recovered in exp-021 (F-055) -------------------------
   Offsets into the 0x170-byte UMKHUDWidget object. They are read here, never
   written; this file exists to prove them before a feature relies on them. */
const uintptr_t kOffHud            = 0x4C;
const uintptr_t kOffParentWidget   = 0x50;
const uintptr_t kOffWidgetScale    = 0x78;
const uintptr_t kOffFlags          = 0x7C;
const uintptr_t kOffSizeX          = 0x80;
const uintptr_t kOffSizeY          = 0x84;
const uintptr_t kOffScreenWidth    = 0x140;
const uintptr_t kOffScreenHeight   = 0x144;
const uintptr_t kOffCachedScale    = 0x154;
const uintptr_t kOffCachedSizeX    = 0x158;
const uintptr_t kOffCachedSizeY    = 0x15C;

/* `UMKHUDWidget::UpdateTransitions`. The signature below is chosen from the
   bytes rather than guessed: the function begins `push ecx; push esi;
   mov esi, ecx`, so it takes its object in ecx and no arguments, and returns
   nothing. A free function cannot be declared __thiscall (C3865), so this is
   __fastcall with a spare edx that is passed straight back through. */
typedef void (__fastcall *UpdateTransitionsFn)(void* self, void* edx);

/* The function is found by name, not by bytes, because the build contains two
   byte-identical copies of this body (UpdateFade's and UpdateTransitions') that
   differ only in the displacement of one relative call - a pattern cannot tell
   them apart, and encoding the displacement would be hardcoding the layout.

   UE3 keeps a table of native script functions in .data as
   { const TCHAR* Name; void* Thunk; } and the thunk ends by calling the real
   body. So: name -> table entry -> thunk -> the call target. Every step is a
   property of the engine's own structures, not of this build's addresses. */
const wchar_t* kTransitionsExecName = L"intUMKHUDWidgetexecUpdateTransitions";

const size_t kHookBytes = 10;   /* push, push, mov, mov imm32 - all four
                                   position independent, verified before the
                                   jump is written. */

UpdateTransitionsFn g_realUpdateTransitions = NULL;

struct Settings {
    bool     enabled;
    unsigned maxWidgets;
    unsigned sampleAt;
    bool     onlyRoots;
};

Settings g_settings = { true, 48, 60, false };

void Log(int level, const char* format, ...);

/* ---- what one widget holds ------------------------------------------------ */
struct Sample {
    unsigned vtable;
    unsigned hud;
    unsigned parent;
    unsigned flags;
    float    widgetScale;
    float    sizeX;
    float    sizeY;
    float    cachedScale;
    float    cachedSizeX;
    float    cachedSizeY;
    float    screenWidth;
    float    screenHeight;
};

/* No C++ objects in here: a function containing __try may not also contain
   anything that needs unwinding. */
bool ReadSample(void* self, Sample* out) {
    __try {
        const unsigned char* p = (const unsigned char*)self;
        out->vtable       = *(const unsigned*)p;
        out->hud          = *(const unsigned*)(p + kOffHud);
        out->parent       = *(const unsigned*)(p + kOffParentWidget);
        out->widgetScale  = *(const float*)(p + kOffWidgetScale);
        out->flags        = *(const unsigned*)(p + kOffFlags);
        out->sizeX        = *(const float*)(p + kOffSizeX);
        out->sizeY        = *(const float*)(p + kOffSizeY);
        out->cachedScale  = *(const float*)(p + kOffCachedScale);
        out->cachedSizeX  = *(const float*)(p + kOffCachedSizeX);
        out->cachedSizeY  = *(const float*)(p + kOffCachedSizeY);
        out->screenWidth  = *(const float*)(p + kOffScreenWidth);
        out->screenHeight = *(const float*)(p + kOffScreenHeight);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

/* An open-addressed set of pointers. Small and fixed: a session has tens of
   widgets, not thousands, and this file must not allocate while a frame is
   being drawn. */
const unsigned kMaxSeen = 256;
void*    g_seen[kMaxSeen];
unsigned g_sightings[kMaxSeen];
unsigned g_seenCount = 0;
unsigned g_calls = 0;

unsigned FindSeen(void* self) {
    for (unsigned i = 0; i < g_seenCount; ++i) {
        if (g_seen[i] == self) {
            return i;
        }
    }
    return kMaxSeen;
}

void LogSample(const char* when, unsigned index, void* self, const Sample& s) {
    Log(EE_LEVEL_INFO,
        "hudprobe: %s #%u %08X vtable=%08X parent=%08X hud=%08X scale=%g "
        "size=%gx%g flags=%08X cachedScale=%g cachedSize=%gx%g screen=%gx%g",
        when, index, (unsigned)(uintptr_t)self, s.vtable, s.parent, s.hud,
        s.widgetScale, s.sizeX, s.sizeY, s.flags, s.cachedScale,
        s.cachedSizeX, s.cachedSizeY, s.screenWidth, s.screenHeight);
}

void __fastcall UpdateTransitionsDetour(void* self, void* edx) {
    ++g_calls;

    /* The original runs first and to completion, exactly as it would without
       us. `UpdateTransitions` calls `UpdateScale`, which is what writes
       m_WidgetScale, so anything read before this call would be stale. */
    if (g_realUpdateTransitions) {
        g_realUpdateTransitions(self, edx);
    }

    if (!self) {
        return;
    }

    Sample sample;
    if (!ReadSample(self, &sample)) {
        return;
    }

    if (g_settings.onlyRoots && sample.parent != 0) {
        return;
    }

    unsigned index = FindSeen(self);
    if (index == kMaxSeen) {
        if (g_seenCount >= g_settings.maxWidgets || g_seenCount >= kMaxSeen) {
            return;
        }
        index = g_seenCount++;
        g_seen[index] = self;
        g_sightings[index] = 0;
    }

    ++g_sightings[index];
    if (g_sightings[index] == 1) {
        LogSample("first seen", index, self, sample);
    } else if (g_settings.sampleAt > 0 && g_sightings[index] == g_settings.sampleAt) {
        LogSample("settled", index, self, sample);
    } else if (g_seenCount >= g_settings.maxWidgets && g_sightings[index] == g_settings.sampleAt + 1) {
        Log(EE_LEVEL_INFO, "hudprobe: widget limit reached (%u); further widgets "
            "are counted only", g_settings.maxWidgets);
    }
}

/* ---- settings ------------------------------------------------------------- */

const char* kDefaultIni =
    "; HUD probe - a development tool, not part of a normal install.\r\n"
    "; It reads the HUD widget once per frame and writes nothing but the log.\r\n"
    "; See the header of hudprobe.cpp for what each number means.\r\n"
    "[Probe]\r\n"
    "; 0 stops the probe completely.\r\n"
    "Enabled=1\r\n"
    "; How many distinct widget objects are described. The rest are counted.\r\n"
    "MaxWidgets=48\r\n"
    "; Log each widget a second time after this many sightings, so values that\r\n"
    "; settle over the first frames are captured too. 0 disables the second line.\r\n"
    "SampleAt=60\r\n"
    "; 1 = only widgets with no parent, which is where a scale fix will write.\r\n"
    "OnlyRoots=0\r\n";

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
        Log(EE_LEVEL_WARN, "hudprobe: could not write %s", path.c_str());
        return;
    }
    DWORD written = 0;
    WriteFile(file, kDefaultIni, (DWORD)strlen(kDefaultIni), &written, NULL);
    CloseHandle(file);
    Log(EE_LEVEL_INFO, "hudprobe: wrote the default settings to %s", path.c_str());
}

void LoadSettings(const std::string& path) {
    const char* ini = path.empty() ? NULL : path.c_str();
    g_settings.enabled = GetPrivateProfileIntA("Probe", "Enabled", 1, ini) != 0;
    g_settings.onlyRoots = GetPrivateProfileIntA("Probe", "OnlyRoots", 0, ini) != 0;
    g_settings.maxWidgets = (unsigned)GetPrivateProfileIntA("Probe", "MaxWidgets", 48, ini);
    g_settings.sampleAt = (unsigned)GetPrivateProfileIntA("Probe", "SampleAt", 60, ini);
    if (g_settings.maxWidgets == 0 || g_settings.maxWidgets > kMaxSeen) {
        g_settings.maxWidgets = kMaxSeen;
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

/* ---- finding the function ------------------------------------------------ */

size_t ModuleImageSize(uintptr_t base) {
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return 0;
    }
    const IMAGE_NT_HEADERS32* nt =
        (const IMAGE_NT_HEADERS32*)(base + (uintptr_t)dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return 0;
    }
    return nt->OptionalHeader.SizeOfImage;
}

/* First occurrence of a NUL-terminated wide string inside the image, or 0. */
uintptr_t FindWideString(uintptr_t base, size_t size, const wchar_t* text) {
    const size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    const unsigned char* image = (const unsigned char*)base;
    if (bytes > size) {
        return 0;
    }
    for (size_t i = 0; i + bytes <= size; ++i) {
        if (image[i] == (unsigned char)(text[0] & 0xFF) &&
            memcmp(image + i, text, bytes) == 0) {
            return base + i;
        }
    }
    return 0;
}

/* Every exec thunk in this engine starts the same way, because they are all
   produced by the same macro. Recognising the head is what separates the real
   table entry from a stray dword that happens to equal the name's address. */
bool LooksLikeExecThunk(uintptr_t address, uintptr_t moduleBase, size_t moduleSize) {
    static const unsigned char kHead[] = {
        0x8B, 0x44, 0x24, 0x04,   /* mov  eax, [esp+4]   */
        0xFF, 0x40, 0x18,         /* inc  [eax+0x18]     */
        0x56, 0x8B, 0xF1          /* push esi; mov esi,ecx */
    };
    if (address < moduleBase || address + sizeof(kHead) >= moduleBase + moduleSize) {
        return false;
    }
    return memcmp((const void*)address, kHead, sizeof(kHead)) == 0;
}

/* Finds the table entry that points at the name, and the thunk it carries. */
bool FindExecThunk(uintptr_t moduleBase, size_t moduleSize, uintptr_t name,
                   uintptr_t* entryOut, uintptr_t* thunkOut) {
    const uint32_t needle = (uint32_t)name;
    const unsigned char* image = (const unsigned char*)moduleBase;
    for (size_t i = 0; i + 2 * sizeof(uint32_t) <= moduleSize; i += sizeof(uint32_t)) {
        if (*(const uint32_t*)(image + i) != needle) {
            continue;
        }
        uintptr_t thunk = 0;
        memcpy(&thunk, image + i + sizeof(uint32_t), sizeof(thunk));
        if (LooksLikeExecThunk(thunk, moduleBase, moduleSize)) {
            *entryOut = moduleBase + i;
            *thunkOut = thunk;
            return true;
        }
    }
    return false;
}

/* The thunk loads the object into ecx and then calls the body:
       mov ecx, esi ; call rel32 ; pop esi ; ret 8
   Only the thunk's own first 64 bytes are searched, so the shape does not have
   to be unique across the image. */
uintptr_t BodyFromThunk(uintptr_t thunk, uintptr_t moduleBase, size_t moduleSize) {
    const unsigned char* p = (const unsigned char*)thunk;
    for (unsigned i = 0; i + 8 <= 64; ++i) {
        if (p[i] == 0x8B && p[i + 1] == 0xCE && p[i + 2] == 0xE8) {
            int32_t relative = 0;
            memcpy(&relative, p + i + 3, sizeof(relative));
            const uintptr_t target = thunk + i + 3 + 4 + (uintptr_t)relative;
            if (target >= moduleBase && target < moduleBase + moduleSize) {
                return target;
            }
        }
    }
    return 0;
}

bool InstallUpdateTransitionsHook() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        Log(EE_LEVEL_ERROR, "hudprobe: no main module - nothing hooked");
        return false;
    }

    const size_t imageSize = ModuleImageSize(mainModule);
    if (imageSize == 0) {
        Log(EE_LEVEL_ERROR, "hudprobe: the main module has no readable PE header "
            "- nothing hooked");
        return false;
    }

    const uintptr_t name = FindWideString(mainModule, imageSize, kTransitionsExecName);
    if (!name) {
        Log(EE_LEVEL_ERROR, "hudprobe: the exec table has no entry called "
            "\"intUMKHUDWidgetexecUpdateTransitions\" - this build does not name "
            "the function, so it is not the one the probe was written against");
        return false;
    }

    uintptr_t entry = 0;
    uintptr_t thunk = 0;
    if (!FindExecThunk(mainModule, imageSize, name, &entry, &thunk)) {
        Log(EE_LEVEL_ERROR, "hudprobe: found the name at %08X but no exec-table "
            "entry pointing at it with a recognisable thunk - the table layout is "
            "not what was expected", (unsigned)name);
        return false;
    }

    unsigned char* target = (unsigned char*)BodyFromThunk(thunk, mainModule, imageSize);
    if (!target) {
        Log(EE_LEVEL_ERROR, "hudprobe: the thunk at %08X does not end in a call to "
            "a body inside the game - not hooking", (unsigned)thunk);
        return false;
    }

    Log(EE_LEVEL_INFO, "hudprobe: name %08X, table entry %08X, thunk %08X (RVA %08X), "
        "body %08X (RVA %08X)", (unsigned)name, (unsigned)entry, (unsigned)thunk,
        (unsigned)(thunk - mainModule), (unsigned)(uintptr_t)target,
        (unsigned)((uintptr_t)target - mainModule));

    /* Belt and braces: the ten bytes the jump will overwrite must be the four
       instructions the trawl expects. If they are not, nothing is written. */
    if (target[0] != 0x51 || target[1] != 0x56 || target[2] != 0x8B ||
        target[3] != 0xF1 || target[4] != 0x8B || target[5] != 0x0D) {
        Log(EE_LEVEL_ERROR, "hudprobe: %08X does not start like UpdateTransitions "
            "- not hooking", (unsigned)(uintptr_t)target);
        return false;
    }

    void* trampoline = hook::InstallJmpHook(target, (void*)&UpdateTransitionsDetour,
                                            kHookBytes);
    if (!trampoline) {
        Log(EE_LEVEL_ERROR, "hudprobe: could not install the jump at %08X",
            (unsigned)(uintptr_t)target);
        return false;
    }

    g_realUpdateTransitions = (UpdateTransitionsFn)trampoline;
    Log(EE_LEVEL_INFO, "hudprobe: UpdateTransitions body at %08X is hooked "
        "(original %p, %u relocated bytes)", (unsigned)(uintptr_t)target,
        trampoline, (unsigned)kHookBytes);
    return true;
}

} // namespace

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    const std::string directory = ModuleDirectory();
    g_iniPath = directory.empty() ? std::string() : directory + "\\hudprobe.ini";
    WriteDefaultIniIfMissing(g_iniPath);
    LoadSettings(g_iniPath);

    if (!g_settings.enabled) {
        Log(EE_LEVEL_INFO, "hudprobe: disabled in hudprobe.ini; nothing will be read");
        return 1;
    }

    Log(EE_LEVEL_INFO, "hudprobe: enabled, maxWidgets=%u sampleAt=%u onlyRoots=%d "
        "- read-only, nothing is written to the game",
        g_settings.maxWidgets, g_settings.sampleAt, g_settings.onlyRoots ? 1 : 0);

    if (!InstallUpdateTransitionsHook()) {
        return 0;
    }
    return 1;
}
