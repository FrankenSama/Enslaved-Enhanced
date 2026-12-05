/* ---------------------------------------------------------------------------
   Enslaved Enhanced - startup logo skip
   ---------------------------------------------------------------------------
   Skips the six boot films without asking anyone to edit Steam launch options.

   The first attempt hooked `BinkOpen` and filtered by file name. The log showed
   why that cannot work in this build: the strings it received began with `BIK`
   - the game opens each film **from memory** (flags `0x4000000`) and passes the
   image, not a path. There is no name at that layer to match.

   The correct layer is the startup queue itself. `0x250AF0` is the function the
   engine calls to play the next boot film. It begins by parsing the
   `-nostartupmovies` token; if present it returns immediately, and that is the
   whole implementation of the launch option. This plugin reproduces the same
   early return: a jump is written over the function entry, and the detour
   returns 1 - the value the parameter-present path leaves in eax - so callers
   see exactly what they see when the option is used.

   Where the function is found
     The token `nostartupmovies` exists once in the image, as a UTF-16 literal.
     The only code that references it does `push esi; push <token>; call
     FParse::Param`. Scanning the image for the token's address, and requiring
     the two preceding bytes to be `56 68` (push esi, push imm32), identifies
     the function entry without a hardcoded offset. If the shape is not there,
     the plugin logs and installs nothing.

   Safety
     `-nostartupmovies` returning early does not affect loading films or story
     cutscenes: the function belongs to the boot queue only. This is the same
     code path, not a filter around it. If the option is already on the command
     line the plugin stands down rather than hooking a second time.
   --------------------------------------------------------------------------- */
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <wchar.h>
#include <string>

#include "core/hook.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;
std::string g_iniPath;
bool g_enabled = true;

const char* kDefaultIni =
    "; Startup logo skip - removes the six boot films without a launch option.\r\n"
    "[Intro]\r\n"
    "; 1 = skip the startup movies. 0 leaves them alone.\r\n"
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

void LoadSettings(const std::string& path) {
    const char* ini = path.empty() ? NULL : path.c_str();
    g_enabled = GetPrivateProfileIntA("Intro", "Enabled", 1, ini) != 0;
}

bool HasNoStartupMoviesParam() {
    const char* commandLine = GetCommandLineA();
    const char token[] = "nostartupmovies";
    if (!commandLine) {
        return false;
    }
    for (const char* p = commandLine; *p; ++p) {
        if (*p != '-' && *p != '/') {
            continue;
        }
        const char* q = p + 1;
        size_t i = 0;
        while (token[i] && q[i] &&
               tolower((unsigned char)q[i]) == token[i]) {
            ++i;
        }
        if (token[i] == 0 && (q[i] == 0 || q[i] == ' ' || q[i] == '\t')) {
            return true;
        }
    }
    return false;
}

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

uintptr_t FindWideString(uintptr_t base, size_t size, const wchar_t* text) {
    const size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    const unsigned char* image = (const unsigned char*)base;
    if (bytes > size) {
        return 0;
    }
    for (size_t i = 0; i + bytes <= size; ++i) {
        if (memcmp(image + i, text, bytes) == 0) {
            return base + i;
        }
    }
    return 0;
}

/* The game's own early return: when `-nostartupmovies` is present, the startup
   function returns with eax = 1 (FParse::Param's result) after popping esi. No
   stack arguments and no `ret n`, so this is the whole detour. */
extern "C" __declspec(naked) void SkipStartupMovies() {
    __asm {
        mov eax, 1
        ret
    }
}

} // namespace

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    const std::string directory = ModuleDirectory();
    g_iniPath = directory.empty() ? std::string() : directory + "\\introskip.ini";
    WriteDefaultIniIfMissing(g_iniPath);
    LoadSettings(g_iniPath);

    if (!g_enabled) {
        Log(EE_LEVEL_INFO, "introskip: disabled in introskip.ini; the game's own "
            "startup films play");
        return 1;
    }

    if (HasNoStartupMoviesParam()) {
        Log(EE_LEVEL_INFO, "introskip: standing down - -nostartupmovies is already "
            "on the command line, so the game already skips them");
        return 1;
    }

    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    const size_t imageSize = ModuleImageSize(mainModule);
    if (!mainModule || imageSize == 0) {
        Log(EE_LEVEL_ERROR, "introskip: could not read the module image - startup "
            "films are left alone");
        return 0;
    }

    const uintptr_t token = FindWideString(mainModule, imageSize, L"nostartupmovies");
    if (!token) {
        Log(EE_LEVEL_ERROR, "introskip: the nostartupmovies token is not in this "
            "build - startup films are left alone");
        return 0;
    }

    /* The only reference is `push esi; push <token>` at the function entry. */
    const unsigned char* image = (const unsigned char*)mainModule;
    uintptr_t target = 0;
    for (size_t i = 2; i + 4 <= imageSize; ++i) {
        if (*(const uint32_t*)(image + i) != (uint32_t)token) {
            continue;
        }
        if (image[i - 1] == 0x68 && image[i - 2] == 0x56) {
            target = mainModule + i - 2;
            break;
        }
    }
    if (!target) {
        Log(EE_LEVEL_ERROR, "introskip: found the token at %08X but not the "
            "push esi/push token pair that marks the startup function",
            (unsigned)token);
        return 0;
    }

    /* The entry must be followed by the call to the parameter parser. */
    const size_t targetRva = (size_t)(target - mainModule);
    if (targetRva + 9 > imageSize || image[targetRva + 8] != 0xE8) {
        Log(EE_LEVEL_ERROR, "introskip: %08X does not look like the startup "
            "function (no call after the prologue)", (unsigned)target);
        return 0;
    }

    void* trampoline = hook::InstallJmpHook((void*)target, (void*)&SkipStartupMovies, 6);
    if (!trampoline) {
        Log(EE_LEVEL_ERROR, "introskip: could not write the jump at %08X",
            (unsigned)target);
        return 0;
    }

    Log(EE_LEVEL_INFO, "introskip: startup queue function at %08X (RVA %08X), token "
        "at %08X; its early return is now the default", (unsigned)target,
        (unsigned)targetRva, (unsigned)token);
    return 1;
}
