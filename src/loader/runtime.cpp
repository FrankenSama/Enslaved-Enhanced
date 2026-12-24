#include "loader/runtime.h"

#include "core/pe.h"
#include "core/hook.h"
#include "include/eeloader_api.h"
#include "loader/log.h"
#include "loader/version.h"

#include <stdio.h>
#include <string.h>
#include <intrin.h>
#include <string>
#include <vector>

namespace ee {
namespace {

/* ---------------------------------------------------------------------------
   The builds this patch was written for.
   A pattern scan on an unknown executable can patch the wrong bytes, so the
   loader refuses to load plugins unless it recognises the build (or the user
   explicitly allows it).
   --------------------------------------------------------------------------- */
struct KnownBuild {
    unsigned long long fileSize;
    DWORD              timeDateStamp;
    DWORD              sizeOfImage;
    DWORD              entryPoint;
};

const KnownBuild kKnownBuilds[] = {
    /* Enslaved.exe - Steam PC, 2013-12-17 17:06:06 UTC. See the known-build table below. */
    { 35601408ull, 0x52B0847Eu, 0x02346000u, 0x014F44F6u },
};

struct Settings {
    bool enabled;
    bool diagnostics;
    bool plugins;
    bool allowUnsupportedBuild;
    bool debugMenu;
    bool menuAspect;
    bool menuProbe;
};

/* Cached at startup. Modules do not come and go in this game, and the plugin
   API is allowed to look names up. */
std::vector<pe::Module> g_modules;

/* ---------------------------------------------------------------------------
   paths
   --------------------------------------------------------------------------- */
std::string ModulePath(HMODULE module) {
    char buffer[MAX_PATH * 2];
    const DWORD length = GetModuleFileNameA(module, buffer, (DWORD)sizeof(buffer));
    if (length == 0 || length >= sizeof(buffer)) {
        return std::string();
    }
    return std::string(buffer, length);
}

std::string ParentDirectory(const std::string& path) {
    const size_t slash = path.find_last_of("\\/");
    if (slash == std::string::npos) {
        return std::string();
    }
    return path.substr(0, slash);
}

bool FileExists(const std::string& path) {
    const DWORD attributes = GetFileAttributesA(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

void EnsureDirectory(const std::string& path) {
    CreateDirectoryA(path.c_str(), NULL);
}

/* ---------------------------------------------------------------------------
   settings
   --------------------------------------------------------------------------- */
const char kDefaultIni[] =
    "; Enslaved Enhanced - loader settings\r\n"
    "; Delete this file to restore these values. 1 = on, 0 = off.\r\n"
    "\r\n"
    "[Core]\r\n"
    "; Master switch: 0 starts the game exactly as Steam delivers it.\r\n"
    "Enabled=1\r\n"
    "; Load the .asi plugins in EnslavedEnhanced\\plugins.\r\n"
    "Plugins=1\r\n"
    "\r\n"
    "; Add module/section dumps and the pattern-scanner self-test to the log; 0 keeps the log small.\r\n"
    "Diagnostics=0\r\n"
    "\r\n"
    "; Unlock the retail debug menu (Backspace+Escape, Back+Start, Select+Start) and console (~); 0 keeps them locked.\r\n"
    "DebugMenu=0\r\n"
    "; Diagnostic: log the perspective-matrix builders; 0 for normal play.\r\n"
    "MenuProbe=0\r\n"
    "\r\n"
    "; 1 = 16:9 frontend capture; 0 keeps the retail stretched look (hudscale owns the tuned capture here).\r\n"
    "MenuAspect=0\r\n"
    "\r\n"
    "; Allow plugins on an unrecognised game build; leave 0 because a wrong scan can patch the wrong bytes.\r\n"
    "AllowUnsupportedBuild=0\r\n";

void WriteDefaultIniIfMissing(const std::string& iniPath) {
    if (FileExists(iniPath)) {
        return;
    }
    HANDLE file = CreateFileA(iniPath.c_str(), GENERIC_WRITE, 0, NULL,
                              CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, kDefaultIni, (DWORD)(sizeof(kDefaultIni) - 1), &written, NULL);
    CloseHandle(file);
}

/* ---------------------------------------------------------------------------
   subtitle font choice

   The panel saves the choice in plugins\hudscale.ini. Writing the engine's
   in-memory SubtitleFontName does not stick: the game saves its own copy of
   the config at exit and overwrites it. Instead, rewrite the saved
   `SubtitleFontName=` line here, before the engine reads MonkeyEngine.ini, so
   the chosen font is what the engine loads on this launch (F-170).
   --------------------------------------------------------------------------- */
bool ReadWholeFile(const std::string& path, std::string& out) {
    HANDLE file = CreateFileA(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 ||
        size.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(file);
        return false;
    }
    out.resize((size_t)size.QuadPart);
    DWORD read = 0;
    const BOOL ok = ReadFile(file, &out[0], (DWORD)out.size(), &read, NULL);
    CloseHandle(file);
    return ok && read == out.size();
}

bool WriteWholeFile(const std::string& path, const std::string& text) {
    HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const BOOL ok = WriteFile(file, text.data(), (DWORD)text.size(),
                              &written, NULL);
    CloseHandle(file);
    return ok && written == text.size();
}

void ApplySubtitleFont(const std::string& dataDir) {
    const std::string pluginIni = dataDir + "\\plugins\\hudscale.ini";
    char name[128] = { 0 };
    GetPrivateProfileStringA("HUD", "SubtitleFont", "", name,
                             (DWORD)sizeof(name), pluginIni.c_str());
    if (!name[0]) {
        /* New default: the game's own font, not the Eurostile captions. */
        strcpy_s(name, sizeof(name), "MonkeyFonts.BasicFont");
        EE_LOG_INFO("subtitle font: no panel choice - using the game default");
    }
    if (_stricmp(name, "Frontend_Skins.Eurostile30") != 0 &&
        _stricmp(name, "MonkeyFonts.BasicFont") != 0) {
        EE_LOG_WARN("subtitle font: unknown font \"%s\" - not applied", name);
        return;
    }

    /* Documents can be redirected (OneDrive), so ask the shell first and fall
       back to %USERPROFILE%\Documents. shell32 is loaded dynamically because
       the loader does not link against it. */
    char documents[MAX_PATH * 2] = { 0 };
    bool haveDocuments = false;
    HMODULE shell = GetModuleHandleA("shell32.dll");
    if (!shell) {
        shell = LoadLibraryA("shell32.dll");
    }
    if (shell) {
        typedef HRESULT (WINAPI *GetFolderPathAFn)(HWND, int, HANDLE, DWORD,
                                                   char*);
        GetFolderPathAFn getFolderPath = (GetFolderPathAFn)GetProcAddress(
            shell, "SHGetFolderPathA");
        if (getFolderPath &&
            getFolderPath(NULL, 0x0005 /* CSIDL_PERSONAL */, NULL, 0,
                          documents) == S_OK &&
            documents[0]) {
            haveDocuments = true;
        }
    }
    if (!haveDocuments) {
        const DWORD profileLength = GetEnvironmentVariableA(
            "USERPROFILE", documents, (DWORD)sizeof(documents));
        if (profileLength != 0 && profileLength < sizeof(documents)) {
            const std::string joined = std::string(documents) + "\\Documents";
            if (joined.size() < sizeof(documents)) {
                memcpy(documents, joined.c_str(), joined.size() + 1);
                haveDocuments = true;
            }
        }
    }
    if (!haveDocuments) {
        EE_LOG_WARN("subtitle font: could not locate the Documents folder");
        return;
    }
    const std::string config = std::string(documents) +
        "\\My Games\\UnrealEngine3\\MonkeyGame\\Config\\MonkeyEngine.ini";

    std::string text;
    if (!ReadWholeFile(config, text)) {
        EE_LOG_WARN("subtitle font: could not read %s", config.c_str());
        return;
    }

    static const char kKey[] = "SubtitleFontName=";
    const size_t keyLength = sizeof(kKey) - 1;
    bool found = false;
    bool changed = false;
    size_t lineStart = 0;
    while (lineStart <= text.size()) {
        size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string::npos) {
            lineEnd = text.size();
        }
        size_t contentEnd = lineEnd;
        if (contentEnd > lineStart && text[contentEnd - 1] == '\r') {
            --contentEnd;
        }
        size_t first = lineStart;
        while (first < contentEnd &&
               (text[first] == ' ' || text[first] == '\t')) {
            ++first;
        }
        if (contentEnd - first >= keyLength &&
            _strnicmp(text.c_str() + first, kKey, keyLength) == 0) {
            found = true;
            const std::string replacement = std::string(kKey) + name;
            if (text.compare(first, contentEnd - first, replacement) != 0) {
                text.replace(first, contentEnd - first, replacement);
                changed = true;
            }
            break;
        }
        if (lineEnd == std::string::npos) {
            break;
        }
        lineStart = lineEnd + 1;
    }

    if (!found) {
        EE_LOG_WARN("subtitle font: no SubtitleFontName line in %s",
                    config.c_str());
        return;
    }
    if (!changed) {
        EE_LOG_INFO("subtitle font: already %s", name);
        return;
    }

    /* Write beside the original and replace it, so a failed write cannot leave
       the engine without a config. The live MonkeyEngine.ini is read-only on
       purpose (the engine must not rewrite the tuned keys on exit), so clear
       that attribute for the swap and put it back afterwards. */
    const std::string temp = config + ".ee-" +
        std::to_string((unsigned long)GetCurrentProcessId()) + ".tmp";
    const DWORD originalAttributes = GetFileAttributesA(config.c_str());
    const bool wasReadOnly =
        originalAttributes != INVALID_FILE_ATTRIBUTES &&
        (originalAttributes & FILE_ATTRIBUTE_READONLY) != 0;
    if (wasReadOnly) {
        SetFileAttributesA(config.c_str(),
                           originalAttributes & ~FILE_ATTRIBUTE_READONLY);
    }
    bool replaced = WriteWholeFile(temp, text);
    if (replaced &&
        !ReplaceFileA(config.c_str(), temp.c_str(), NULL,
                      REPLACEFILE_IGNORE_MERGE_ERRORS, NULL, NULL)) {
        replaced = MoveFileExA(temp.c_str(), config.c_str(),
                               MOVEFILE_REPLACE_EXISTING |
                               MOVEFILE_WRITE_THROUGH) != FALSE;
    }
    if (!replaced) {
        DeleteFileA(temp.c_str());
        if (wasReadOnly) {
            SetFileAttributesA(config.c_str(), originalAttributes);
        }
        EE_LOG_WARN("subtitle font: could not write %s", config.c_str());
        return;
    }
    if (wasReadOnly) {
        SetFileAttributesA(config.c_str(), originalAttributes);
    }
    EE_LOG_INFO("subtitle font: %s applied before the engine started", name);
}

/* ---------------------------------------------------------------------------
   native D3D10 renderer by default (DXVK edition)

   The DXVK edition runs the game's native D3D10 renderer through DXVK 3.2.
   The engine picks that renderer from [SystemSettings] AllowD3D10 in the
   user MonkeyEngine.ini, which a stock or D3D9 config leaves False. Rewrite
   the saved value to True here, before the engine reads the config, so every
   launch (Steam included, with no launch options) starts on D3D10. The file
   is read-only on purpose; the attribute is preserved across the rewrite.
   --------------------------------------------------------------------------- */
bool FindUserMonkeyEngineIni(std::string* out) {
    char documents[MAX_PATH * 2] = { 0 };
    bool haveDocuments = false;
    HMODULE shell = GetModuleHandleA("shell32.dll");
    if (!shell) {
        shell = LoadLibraryA("shell32.dll");
    }
    if (shell) {
        typedef HRESULT (WINAPI *GetFolderPathAFn)(HWND, int, HANDLE, DWORD,
                                                   char*);
        GetFolderPathAFn getFolderPath = (GetFolderPathAFn)GetProcAddress(
            shell, "SHGetFolderPathA");
        if (getFolderPath &&
            getFolderPath(NULL, 0x0005 /* CSIDL_PERSONAL */, NULL, 0,
                          documents) == S_OK &&
            documents[0]) {
            haveDocuments = true;
        }
    }
    if (!haveDocuments) {
        const DWORD profileLength = GetEnvironmentVariableA(
            "USERPROFILE", documents, (DWORD)sizeof(documents));
        if (profileLength != 0 && profileLength < sizeof(documents)) {
            const std::string joined = std::string(documents) + "\\Documents";
            if (joined.size() < sizeof(documents)) {
                memcpy(documents, joined.c_str(), joined.size() + 1);
                haveDocuments = true;
            }
        }
    }
    if (!haveDocuments) {
        return false;
    }
    *out = std::string(documents) +
        "\\My Games\\UnrealEngine3\\MonkeyGame\\Config\\MonkeyEngine.ini";
    return true;
}

void ApplyD3D10Renderer() {
    std::string config;
    if (!FindUserMonkeyEngineIni(&config)) {
        EE_LOG_WARN("d3d10: could not locate the user MonkeyEngine.ini");
        return;
    }
    std::string text;
    if (!ReadWholeFile(config, text)) {
        EE_LOG_WARN("d3d10: could not read %s", config.c_str());
        return;
    }

    static const char kSection[] = "[SystemSettings]";
    static const char kKey[] = "AllowD3D10=";
    const size_t keyLength = sizeof(kKey) - 1;
    bool inSystemSettings = false;
    bool found = false;
    bool enabled = false;
    bool changed = false;
    size_t insertAt = std::string::npos;
    std::string lineEnding = "\r\n";
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) {
            eol = text.size();
        }
        size_t contentEnd = eol;
        if (contentEnd > pos && text[contentEnd - 1] == '\r') {
            --contentEnd;
        }
        size_t first = pos;
        while (first < contentEnd &&
               (text[first] == ' ' || text[first] == '\t')) {
            ++first;
        }
        const size_t trimmedLength = contentEnd - first;
        if (trimmedLength > 0 && text[first] == '[') {
            inSystemSettings =
                trimmedLength == sizeof(kSection) - 1 &&
                _strnicmp(text.c_str() + first, kSection,
                          sizeof(kSection) - 1) == 0;
            if (inSystemSettings && insertAt == std::string::npos) {
                insertAt = (eol < text.size()) ? eol + 1 : text.size();
                if (eol > pos && text[eol - 1] == '\r') {
                    lineEnding = "\r\n";
                } else if (eol < text.size()) {
                    lineEnding = "\n";
                }
            }
        } else if (inSystemSettings && trimmedLength >= keyLength &&
                   _strnicmp(text.c_str() + first, kKey, keyLength) == 0) {
            found = true;
            size_t valueStart = first + keyLength;
            size_t valueEnd = contentEnd;
            while (valueStart < valueEnd &&
                   (text[valueStart] == ' ' || text[valueStart] == '\t')) {
                ++valueStart;
            }
            while (valueEnd > valueStart &&
                   (text[valueEnd - 1] == ' ' || text[valueEnd - 1] == '\t')) {
                --valueEnd;
            }
            const size_t valueLength = valueEnd - valueStart;
            enabled = (valueLength == 4 &&
                       _strnicmp(text.c_str() + valueStart, "true", 4) == 0) ||
                      (valueLength == 1 && text[valueStart] == '1');
            if (!enabled) {
                /* Keep any indentation and the line ending: replace only the
                   value with True. */
                text.replace(valueStart, valueLength, "True");
                changed = true;
            }
            break;
        }
        if (eol == std::string::npos) {
            break;
        }
        pos = eol + 1;
    }

    if (!found) {
        if (insertAt == std::string::npos) {
            /* No [SystemSettings] section: append one. */
            if (!text.empty() && text.back() != '\n') {
                text += lineEnding;
            }
            text += kSection;
            text += lineEnding;
            text += kKey;
            text += "True";
            text += lineEnding;
        } else {
            const std::string line = std::string(kKey) + "True" + lineEnding;
            text.insert(insertAt, line);
        }
        changed = true;
        enabled = true;
    }

    if (found && enabled) {
        EE_LOG_INFO("d3d10: AllowD3D10=True already set in %s",
                    config.c_str());
        return;
    }
    if (!changed) {
        return;
    }

    const std::string temp = config + ".ee-" +
        std::to_string((unsigned long)GetCurrentProcessId()) + ".tmp";
    const DWORD originalAttributes = GetFileAttributesA(config.c_str());
    const bool wasReadOnly =
        originalAttributes != INVALID_FILE_ATTRIBUTES &&
        (originalAttributes & FILE_ATTRIBUTE_READONLY) != 0;
    if (wasReadOnly) {
        SetFileAttributesA(config.c_str(),
                           originalAttributes & ~FILE_ATTRIBUTE_READONLY);
    }
    bool replaced = WriteWholeFile(temp, text);
    if (replaced &&
        !ReplaceFileA(config.c_str(), temp.c_str(), NULL,
                      REPLACEFILE_IGNORE_MERGE_ERRORS, NULL, NULL)) {
        replaced = MoveFileExA(temp.c_str(), config.c_str(),
                               MOVEFILE_REPLACE_EXISTING |
                               MOVEFILE_WRITE_THROUGH) != FALSE;
    }
    if (!replaced) {
        DeleteFileA(temp.c_str());
        if (wasReadOnly) {
            SetFileAttributesA(config.c_str(), originalAttributes);
        }
        EE_LOG_WARN("d3d10: could not write %s", config.c_str());
        return;
    }
    if (wasReadOnly) {
        SetFileAttributesA(config.c_str(), originalAttributes);
    }
    EE_LOG_INFO("d3d10: AllowD3D10=True applied before the engine started "
                "(native D3D10 renderer)");
}

/* ---------------------------------------------------------------------------
   automatic resolution

   AutoResolution=1 in display.ini means "use the monitor's current mode at
   startup". The desktop mode tells us the family (16:9, 16:10 or 21:9); the
   nearest preset by height is written back to display.ini before display.asi
   reads it. The same family mapping sets the 300% reference command-icon
   scale in hudscale.ini (hudscale.asi scales it by canvas height / 2160 on
   16:9, 16:10 and 21:9 so every aspect keeps the recorded 4K look; the
   earlier 21:9 / 1600 recorded-3840x1600 variant is historical, F-279).
   --------------------------------------------------------------------------- */
struct AutoResolution {
    unsigned width;
    unsigned height;
    const char* family;
};

bool PickAutoResolution(unsigned desktopWidth, unsigned desktopHeight,
                        AutoResolution* out) {
    static const unsigned k169[][2] = {
        { 1280, 720 }, { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 }
    };
    static const unsigned k1610[][2] = {
        { 1280, 800 }, { 1920, 1200 }, { 2560, 1600 }, { 3840, 2400 }
    };
    static const unsigned k219[][2] = {
        { 1680, 720 }, { 2560, 1080 }, { 3440, 1440 }, { 3840, 1600 }
    };
    if (!out || desktopWidth == 0 || desktopHeight == 0) {
        return false;
    }
    const double aspect = (double)desktopWidth / (double)desktopHeight;
    const unsigned (*table)[2] = k169;
    const char* family = "16:9";
    if (aspect >= 2.1) {
        table = k219;
        family = "21:9";
    } else if (aspect >= 1.5 && aspect < 1.7) {
        table = k1610;
        family = "16:10";
    }
    int best = 0;
    unsigned bestHeightDiff = 0xFFFFFFFFu;
    unsigned bestWidthDiff = 0xFFFFFFFFu;
    for (int i = 0; i < 4; ++i) {
        const unsigned heightDiff =
            table[i][1] > desktopHeight ? table[i][1] - desktopHeight
                                        : desktopHeight - table[i][1];
        const unsigned widthDiff =
            table[i][0] > desktopWidth ? table[i][0] - desktopWidth
                                       : desktopWidth - table[i][0];
        if (heightDiff < bestHeightDiff ||
            (heightDiff == bestHeightDiff && widthDiff < bestWidthDiff)) {
            best = i;
            bestHeightDiff = heightDiff;
            bestWidthDiff = widthDiff;
        }
    }
    out->width = table[best][0];
    out->height = table[best][1];
    out->family = family;
    return true;
}

void ApplyAutoResolution(const std::string& dataDir) {
    const std::string displayIni = dataDir + "\\plugins\\display.ini";
    if (!FileExists(displayIni)) {
        return;   /* display.asi writes its defaults on the first run */
    }
    if (GetPrivateProfileIntA("Display", "Enabled", 1,
                              displayIni.c_str()) == 0) {
        return;
    }
    if (GetPrivateProfileIntA("Display", "AutoResolution", 1,
                              displayIni.c_str()) == 0) {
        return;
    }

    DEVMODEA mode;
    ZeroMemory(&mode, sizeof(mode));
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &mode) ||
        mode.dmPelsWidth == 0 || mode.dmPelsHeight == 0) {
        EE_LOG_WARN("display: auto resolution: could not read the desktop mode");
        return;
    }

    AutoResolution chosen;
    if (!PickAutoResolution(mode.dmPelsWidth, mode.dmPelsHeight, &chosen)) {
        return;
    }

    char text[32];
    const unsigned oldWidth = (unsigned)GetPrivateProfileIntA(
        "Display", "Width", 0, displayIni.c_str());
    const unsigned oldHeight = (unsigned)GetPrivateProfileIntA(
        "Display", "Height", 0, displayIni.c_str());
    bool wrote = true;
    if (oldWidth != chosen.width) {
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%u", chosen.width);
        wrote = WritePrivateProfileStringA("Display", "Width", text,
                                           displayIni.c_str()) != FALSE;
    }
    if (wrote && oldHeight != chosen.height) {
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%u", chosen.height);
        wrote = WritePrivateProfileStringA("Display", "Height", text,
                                           displayIni.c_str()) != FALSE;
    }
    if (!wrote) {
        EE_LOG_WARN("display: auto resolution: could not write %s",
                    displayIni.c_str());
        return;
    }
    EE_LOG_INFO("display: auto resolution: desktop %ux%u -> %ux%u (%s)",
                mode.dmPelsWidth, mode.dmPelsHeight, chosen.width,
                chosen.height, chosen.family);
}

void ApplyAutoIconScale(const std::string& dataDir) {
    const std::string displayIni = dataDir + "\\plugins\\display.ini";
    const std::string hudIni = dataDir + "\\plugins\\hudscale.ini";
    if (!FileExists(displayIni) || !FileExists(hudIni)) {
        return;
    }
    if (GetPrivateProfileIntA("Display", "Enabled", 1,
                              displayIni.c_str()) == 0 ||
        GetPrivateProfileIntA("Display", "AutoResolution", 1,
                              displayIni.c_str()) == 0) {
        return;
    }
    const unsigned width = (unsigned)GetPrivateProfileIntA(
        "Display", "Width", 0, displayIni.c_str());
    const unsigned height = (unsigned)GetPrivateProfileIntA(
        "Display", "Height", 0, displayIni.c_str());
    if (width == 0 || height == 0) {
        return;
    }

    /* Every aspect family shares the 300% reference stored in hudscale.ini:
       hudscale.asi scales it by canvasH / 2160 on 16:9, 16:10 and 21:9 so
       every resolution keeps the recorded 4K look (21:9 owner-approved
       default, F-280). The old measured per-resolution tables (16:10 800p
       138, 21:9 136/215/290) are superseded. */
    const unsigned scale = 300;

    char current[16] = { 0 };
    GetPrivateProfileStringA("HUD", "OverlayIconScale", "", current,
                             (DWORD)sizeof(current), hudIni.c_str());
    char text[16];
    _snprintf_s(text, sizeof(text), _TRUNCATE, "%u", scale);
    if (_stricmp(current, text) != 0) {
        WritePrivateProfileStringA("HUD", "OverlayIconScale", text,
                                   hudIni.c_str());
        EE_LOG_INFO("display: auto icon scale %u%% for %ux%u", scale, width,
                    height);
    }
}

Settings LoadSettings(const std::string& iniPath) {
    Settings settings;
    settings.enabled               = GetPrivateProfileIntA("Core", "Enabled", 1, iniPath.c_str()) != 0;
    settings.diagnostics          = GetPrivateProfileIntA("Core", "Diagnostics", 0, iniPath.c_str()) != 0;
    settings.plugins               = GetPrivateProfileIntA("Core", "Plugins", 1, iniPath.c_str()) != 0;
    settings.allowUnsupportedBuild = GetPrivateProfileIntA("Core", "AllowUnsupportedBuild", 0, iniPath.c_str()) != 0;
    settings.debugMenu             = GetPrivateProfileIntA("Core", "DebugMenu", 0, iniPath.c_str()) != 0;
    settings.menuAspect            = GetPrivateProfileIntA("Core", "MenuAspect", 0, iniPath.c_str()) != 0;
    settings.menuProbe             = GetPrivateProfileIntA("Core", "MenuProbe", 0, iniPath.c_str()) != 0;
    return settings;
}

/* ---------------------------------------------------------------------------
   plugin API
   --------------------------------------------------------------------------- */
void __cdecl ApiLog(int level, const char* message) {
    eelog::Write(level, "[plugin] %s", message ? message : "(null)");
}

uintptr_t __cdecl ApiGetModuleBase(const char* fileName) {
    const pe::Module* module = pe::Find(g_modules, fileName);
    return module ? module->base : 0;
}

uint32_t __cdecl ApiScanModule(uintptr_t moduleBase, const char* pattern,
                               uintptr_t* hits, uint32_t maxHits) {
    if (!moduleBase || !pattern || !hits || maxHits == 0) {
        return 0;
    }
    bool knownModule = false;
    for (size_t i = 0; i < g_modules.size(); ++i) {
        if (g_modules[i].base == moduleBase) {
            knownModule = true;
            break;
        }
    }
    if (!knownModule) {
        return 0;   /* never let a plugin scan an arbitrary address */
    }
    if (maxHits > 4096) {
        maxHits = 4096;   /* bounded: maxHits comes from the plugin */
    }
    pe::Pattern parsed;
    if (!pe::ParsePattern(pattern, parsed)) {
        return 0;
    }
    return (uint32_t)pe::ScanModuleHits(moduleBase, parsed, hits, maxHits);
}

const EELoaderApi g_api = {
    (uint32_t)sizeof(EELoaderApi),
    EE_LOADER_API_VERSION,
    &ApiLog,
    &ApiGetModuleBase,
    &ApiScanModule
};

/* ---------------------------------------------------------------------------
   diagnostics
   --------------------------------------------------------------------------- */
void LogBanner(const std::string& root, const std::string& dllPath,
               const std::string& dataDir) {
    OSVERSIONINFOEXA version;
    ZeroMemory(&version, sizeof(version));
    version.dwOSVersionInfoSize = sizeof(version);
    GetVersionExA((OSVERSIONINFOA*)&version);

    EE_LOG_INFO("================================================================");
    EE_LOG_INFO("%s %s - %s", EE_PRODUCT_NAME, EE_VERSION, EE_LOADER_ROLE);
    EE_LOG_INFO("built %s", EE_BUILD_DATE);
    EE_LOG_INFO("process id      : %lu", (unsigned long)GetCurrentProcessId());
    EE_LOG_INFO("windows         : %lu.%lu build %lu (platform %lu)",
                (unsigned long)version.dwMajorVersion,
                (unsigned long)version.dwMinorVersion,
                (unsigned long)version.dwBuildNumber,
                (unsigned long)version.dwPlatformId);
    EE_LOG_INFO("game folder     : %s", root.c_str());
    EE_LOG_INFO("loader          : %s", dllPath.c_str());
    EE_LOG_INFO("data folder     : %s", dataDir.c_str());
}

void LogModules() {
    for (size_t i = 0; i < g_modules.size(); ++i) {
        const pe::Module& module = g_modules[i];
        EE_LOG_INFO("    %08X  %8u  %-24s %s",
                    (unsigned)module.base, (unsigned)module.size,
                    module.name, module.path);
    }
}

void LogSections(uintptr_t exeBase) {
    std::vector<pe::Section> sections;
    if (!pe::GetSections(exeBase, sections)) {
        EE_LOG_WARN("sections: could not read the game image headers");
        return;
    }
    EE_LOG_INFO("game sections:");
    for (size_t i = 0; i < sections.size(); ++i) {
        const pe::Section& section = sections[i];
        EE_LOG_INFO("    %-8s %08X  %8u  flags=%08X%s",
                    section.name, (unsigned)section.start, (unsigned)section.size,
                    (unsigned)section.flags, section.scannable ? "" : "  (not scanned)");
    }
}

bool VerifyBuild(const std::string& exePath, uintptr_t exeBase) {
    const IMAGE_NT_HEADERS32* nt = pe::NtHeaders(exeBase);
    if (!nt) {
        EE_LOG_ERROR("build check: the game module does not look like a PE32 image");
        return false;
    }

    unsigned long long fileSize = 0;
    WIN32_FILE_ATTRIBUTE_DATA attributes;
    ZeroMemory(&attributes, sizeof(attributes));
    if (GetFileAttributesExA(exePath.c_str(), GetFileExInfoStandard, &attributes)) {
        fileSize = ((unsigned long long)attributes.nFileSizeHigh << 32) |
                   attributes.nFileSizeLow;
    }

    const DWORD stamp = nt->FileHeader.TimeDateStamp;
    const DWORD image = nt->OptionalHeader.SizeOfImage;
    const DWORD entry = nt->OptionalHeader.AddressOfEntryPoint;

    EE_LOG_INFO("build check:");
    EE_LOG_INFO("    exe           : %s", exePath.c_str());
    EE_LOG_INFO("    file size     : %llu", fileSize);
    EE_LOG_INFO("    link stamp    : %08X", (unsigned)stamp);
    EE_LOG_INFO("    image size    : %08X", (unsigned)image);
    EE_LOG_INFO("    entry point   : %08X", (unsigned)entry);

    for (size_t i = 0; i < sizeof(kKnownBuilds) / sizeof(kKnownBuilds[0]); ++i) {
        const KnownBuild& known = kKnownBuilds[i];
        if (known.fileSize == fileSize && known.timeDateStamp == stamp &&
            known.sizeOfImage == image && known.entryPoint == entry) {
            EE_LOG_INFO("build check: recognised, this is the supported executable");
            return true;
        }
    }

    EE_LOG_WARN("build check: NOT recognised - this is a different executable");
    EE_LOG_WARN("             patterns may point at the wrong bytes; plugins stay unloaded");
    return false;
}

/* Builds "AA BB ?? ..." from memory so the scanner can be exercised on bytes
   whose expected location is known in advance. */
void BytesToPattern(const unsigned char* bytes, size_t count,
                    size_t wildcardTail, char* out, size_t outSize) {
    size_t used = 0;
    for (size_t i = 0; i < count && used + 4 < outSize; ++i) {
        const int written =
            (i + 1 + wildcardTail > count)
                ? _snprintf_s(out + used, outSize - used, _TRUNCATE, "?? ")
                : _snprintf_s(out + used, outSize - used, _TRUNCATE, "%02X ",
                              bytes[i]);
        if (written < 0) {
            break;
        }
        used += (size_t)written;
    }
    if (used > 0 && used < outSize) {
        out[used - 1] = '\0';
    }
}

bool RunScannerSelfTest(uintptr_t exeBase) {
    const IMAGE_NT_HEADERS32* nt = pe::NtHeaders(exeBase);
    if (!nt) {
        return false;
    }

    const uintptr_t entry = exeBase + nt->OptionalHeader.AddressOfEntryPoint;
    const unsigned char* code = (const unsigned char*)entry;

    char text[3 * 16 + 8];
    BytesToPattern(code, 16, 0, text, sizeof(text));

    pe::Pattern pattern;
    if (!pe::ParsePattern(text, pattern)) {
        EE_LOG_ERROR("self test: could not build a pattern from the entry point");
        return false;
    }

    const pe::ScanResult exact = pe::ScanModule(exeBase, pattern, 8);
    EE_LOG_INFO("self test: entry point bytes %s", text);
    EE_LOG_INFO("    expected at   : %08X", (unsigned)entry);
    EE_LOG_INFO("    first hit     : %08X (%u hit%s)", (unsigned)exact.address,
                (unsigned)exact.hits, exact.hits == 1 ? "" : "s");

    bool passed = exact.hits > 0 && exact.address == entry;

    /* Wildcards have their own code path, so exercise it too. */
    const uintptr_t sample = entry + 0x40;
    BytesToPattern((const unsigned char*)sample, 16, 4, text, sizeof(text));
    pe::Pattern wildcard;
    if (pe::ParsePattern(text, wildcard)) {
        const pe::ScanResult loose = pe::ScanModule(exeBase, wildcard, 8);
        EE_LOG_INFO("self test: wildcard pattern %s", text);
        EE_LOG_INFO("    hits          : %u (first %08X)", (unsigned)loose.hits,
                    (unsigned)loose.address);
        if (loose.hits == 0) {
            passed = false;
        }
    }

    EE_LOG_INFO("self test: %s", passed ? "PASSED" : "FAILED");
    return passed;
}

/* ---------------------------------------------------------------------------
   plugins
   --------------------------------------------------------------------------- */
void LoadPlugins(const std::string& dataDir) {
    const std::string pluginDir = dataDir + "\\plugins";
    EnsureDirectory(pluginDir);

    WIN32_FIND_DATAA entry;
    HANDLE find = FindFirstFileA((pluginDir + "\\*.asi").c_str(), &entry);
    if (find == INVALID_HANDLE_VALUE) {
        EE_LOG_INFO("plugins: none present (%s)", pluginDir.c_str());
        return;
    }

    int loaded = 0;
    int failed = 0;

    do {
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }

        const std::string path = pluginDir + "\\" + entry.cFileName;

        /* A .off file next to a plugin disables it without deleting it. */
        if (FileExists(path + ".off")) {
            EE_LOG_INFO("plugins: %s skipped (.off file present)", entry.cFileName);
            continue;
        }

        HMODULE module = LoadLibraryA(path.c_str());
        if (!module) {
            EE_LOG_ERROR("plugins: %s failed to load (error %lu)", entry.cFileName,
                         (unsigned long)GetLastError());
            ++failed;
            continue;
        }

        EE_LOG_INFO("plugins: %s loaded at %08X", entry.cFileName, (unsigned)module);

        EEPluginInitializeFn initialize =
            (EEPluginInitializeFn)GetProcAddress(module, EE_PLUGIN_ENTRY_POINT);
        if (!initialize) {
            EE_LOG_WARN("plugins: %s has no %s export", entry.cFileName,
                        EE_PLUGIN_ENTRY_POINT);
            FreeLibrary(module);
            ++failed;
            continue;
        }

        if (initialize(&g_api)) {
            EE_LOG_INFO("plugins: %s accepted the api (v%u, %u bytes)",
                        entry.cFileName, (unsigned)g_api.version,
                        (unsigned)g_api.size);
            ++loaded;
        } else {
            EE_LOG_WARN("plugins: %s refused to initialise", entry.cFileName);
            FreeLibrary(module);
            ++failed;
        }
    } while (FindNextFileA(find, &entry));

    FindClose(find);
    EE_LOG_INFO("plugins: %d loaded, %d failed", loaded, failed);
}

/* ---------------------------------------------------------------------------
   PC debug menu
   The retail build gates the debug UI behind a "gold master" build flag. Two
   code sites in the build-flag parser write 1 to that pair; changing the
   immediate to 0 is the same unlock as the RPCS3 "li r3, 0" patch and as
   dron_3's PC debug-menu proxy. Only the known image is touched, and only when
   DebugMenu=1 in EnslavedEnhanced.ini.
   --------------------------------------------------------------------------- */
bool ApplyDebugMenuPatch(uintptr_t base) {
    const IMAGE_NT_HEADERS32* nt = pe::NtHeaders(base);
    if (!nt) {
        EE_LOG_WARN("debug menu: no PE headers at %08X - not patching", (unsigned)base);
        return false;
    }
    if (nt->OptionalHeader.SizeOfImage != 0x02346000u) {
        EE_LOG_WARN("debug menu: image size %08X is not the known build - not patching",
                    (unsigned)nt->OptionalHeader.SizeOfImage);
        return false;
    }

    unsigned char* first = (unsigned char*)(base + 0x00A71423u);
    unsigned char* second = (unsigned char*)(base + 0x00A71430u);
    /* UGameViewportClient::IsNTGoldMaster() (the console gate in
       UGameViewportClient::Init) is a separate native thunk at RVA 0x003F02F0
       whose call to the shared `return true` helper (RVA 0x00A663C0) is at
       RVA 0x003F0314: E8 A7 60 67 00 (`call 0x00A663C0`). The two gold-master
       build-flag writes above only belong to NTWorldInfo::IsNTGoldMaster(),
       which is why DebugMenu=1 opens the debug UI but the ViewportConsole is
       still never created. Replace only this call with `xor eax, eax` + nops
       so GameViewportClient::IsNTGoldMaster returns false while the shared
       helper (also called from four unrelated sites) is left untouched. */
    unsigned char* consoleCall = (unsigned char*)(base + 0x003F0314u);
    __try {
        /* `mov dword ptr [eax], 1` and `mov dword ptr [ecx], 1`; only the
           second byte of each immediate becomes 0. */
        if (first[0] != 0xC7 || first[1] != 0x00 || first[2] != 0x01 ||
            second[0] != 0xC7 || second[1] != 0x01 || second[2] != 0x01 ||
            consoleCall[0] != 0xE8 || consoleCall[1] != 0xA7 ||
            consoleCall[2] != 0x60 || consoleCall[3] != 0x67 ||
            consoleCall[4] != 0x00) {
            EE_LOG_WARN("debug menu: unexpected code at %08X/%08X/%08X - not patching",
                        (unsigned)(uintptr_t)first, (unsigned)(uintptr_t)second,
                        (unsigned)(uintptr_t)consoleCall);
            return false;
        }

        SYSTEM_INFO info;
        GetSystemInfo(&info);
        const uintptr_t page =
            (uintptr_t)first & ~((uintptr_t)info.dwPageSize - 1);
        DWORD oldProtect = 0;
        if (!VirtualProtect((void*)page, info.dwPageSize,
                            PAGE_EXECUTE_READWRITE, &oldProtect)) {
            EE_LOG_WARN("debug menu: VirtualProtect failed (error %lu)",
                        (unsigned long)GetLastError());
            return false;
        }
        first[2] = 0x00;
        second[2] = 0x00;
        VirtualProtect((void*)page, info.dwPageSize, oldProtect, &oldProtect);
        FlushInstructionCache(GetCurrentProcess(), (void*)page, info.dwPageSize);

        const uintptr_t callPage =
            (uintptr_t)consoleCall & ~((uintptr_t)info.dwPageSize - 1);
        DWORD oldCallProtect = 0;
        if (!VirtualProtect((void*)callPage, info.dwPageSize,
                            PAGE_EXECUTE_READWRITE, &oldCallProtect)) {
            EE_LOG_WARN("debug menu: VirtualProtect (console gate) failed (error %lu)",
                        (unsigned long)GetLastError());
            return false;
        }
        /* xor eax, eax; nop; nop; nop -> the thunk's result is 0 (false). */
        consoleCall[0] = 0x31;
        consoleCall[1] = 0xC0;
        consoleCall[2] = 0x90;
        consoleCall[3] = 0x90;
        consoleCall[4] = 0x90;
        VirtualProtect((void*)callPage, info.dwPageSize, oldCallProtect,
                       &oldCallProtect);
        FlushInstructionCache(GetCurrentProcess(), (void*)callPage,
                              info.dwPageSize);

        EE_LOG_INFO("debug menu: retail gold-master flags forced off "
                    "(PC build %08X); Backspace+Escape / Back+Start opens the "
                    "debug menu, ~ opens the console",
                    (unsigned)nt->OptionalHeader.SizeOfImage);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        EE_LOG_WARN("debug menu: patch faulted at %08X - not applied",
                    (unsigned)(uintptr_t)first);
        return false;
    }
}

/* ---------------------------------------------------------------------------
   Menu capture aspect
   The frontend 3D backdrop is a SceneCapture2DComponent. It asks the surface it
   renders into for a width/height pair (two virtual calls at RVA 0x00DC396A /
   0x00DC3978) and stores them in the frame slots the projection is built from
   (RVA 0x00DC413B..0x00DC4194 calls FPerspectiveMatrix at 0x0058F950 with
   (Width, Height) taken from those slots). The retail frontend surface is 4:3,
   so the capture projects 4:3 and the UI then stretches it across the 16:9
   screen - the menu character looks squashed.

   This replaces the two stores with a 1280x720 pair, so the capture projects
   16:9 and the drawn image keeps its proportions. Only the width/height used
   for the projection change; the surface size is untouched. Menu only.
   --------------------------------------------------------------------------- */
bool ApplyMenuCaptureAspectPatch(uintptr_t base) {
    const IMAGE_NT_HEADERS32* nt = pe::NtHeaders(base);
    if (!nt) {
        EE_LOG_WARN("menu capture: no PE headers at %08X - not patching", (unsigned)base);
        return false;
    }
    if (nt->OptionalHeader.SizeOfImage != 0x02346000u) {
        EE_LOG_WARN("menu capture: image size %08X is not the known build - not patching",
                    (unsigned)nt->OptionalHeader.SizeOfImage);
        return false;
    }

    /* mov ecx,[ebx+8] / mov [esp+30h],eax / mov eax,[ecx] /
       mov edx,[eax+0Ch] / call edx / mov [esp+2Ch],eax */
    static const unsigned char kExpected[18] = {
        0x8B, 0x4B, 0x08,
        0x89, 0x44, 0x24, 0x30,
        0x8B, 0x01,
        0x8B, 0x50, 0x0C,
        0xFF, 0xD2,
        0x89, 0x44, 0x24, 0x2C,
    };
    /* mov dword ptr [esp+2Ch],1280 / mov dword ptr [esp+30h],720 / nop / nop */
    static const unsigned char kPatch[18] = {
        0xC7, 0x44, 0x24, 0x2C, 0x00, 0x05, 0x00, 0x00,
        0xC7, 0x44, 0x24, 0x30, 0xD0, 0x02, 0x00, 0x00,
        0x90, 0x90,
    };

    unsigned char* site = (unsigned char*)(base + 0x00DC396Cu);
    __try {
        if (memcmp(site, kExpected, sizeof(kExpected)) != 0) {
            EE_LOG_WARN("menu capture: unexpected code at %08X - not patching",
                        (unsigned)(uintptr_t)site);
            return false;
        }

        /* The retail path can also project with an explicit aspect at
           [view+378h] when [view+374h] is non-zero. Both branch sites are
           forced to the surface-size path so the 1280x720 pair above is the one
           that reaches the projection. je rel32 -> jmp rel32 + nop. */
        static const unsigned char kBranchExpected[6] = { 0x0F, 0x84, 0x85, 0x00, 0x00, 0x00 };
        static const unsigned char kBranchPatch[6]    = { 0xE9, 0x86, 0x00, 0x00, 0x00, 0x90 };
        static const unsigned char kBranch2Expected[6] = { 0x0F, 0x84, 0xEE, 0x00, 0x00, 0x00 };
        static const unsigned char kBranch2Patch[6]    = { 0xE9, 0xEF, 0x00, 0x00, 0x00, 0x90 };
        unsigned char* branch = (unsigned char*)(base + 0x00DC40B0u);
        unsigned char* branch2 = (unsigned char*)(base + 0x00DC41BEu);
        if (memcmp(branch, kBranchExpected, 6) != 0 ||
            memcmp(branch2, kBranch2Expected, 6) != 0) {
            EE_LOG_WARN("menu capture: unexpected branch code at %08X/%08X - not patching",
                        (unsigned)(uintptr_t)branch, (unsigned)(uintptr_t)branch2);
            return false;
        }

        SYSTEM_INFO info;
        GetSystemInfo(&info);
        uintptr_t lo = (uintptr_t)site;
        uintptr_t hi = (uintptr_t)site + sizeof(kExpected) - 1;
        if ((uintptr_t)branch < lo) lo = (uintptr_t)branch;
        if ((uintptr_t)branch2 < lo) lo = (uintptr_t)branch2;
        if ((uintptr_t)branch + 5 > hi) hi = (uintptr_t)branch + 5;
        if ((uintptr_t)branch2 + 5 > hi) hi = (uintptr_t)branch2 + 5;
        const uintptr_t first = lo & ~((uintptr_t)info.dwPageSize - 1);
        const uintptr_t last = hi & ~((uintptr_t)info.dwPageSize - 1);
        const SIZE_T span = (SIZE_T)(last - first) + info.dwPageSize;

        DWORD oldProtect = 0;
        if (!VirtualProtect((void*)first, span, PAGE_EXECUTE_READWRITE, &oldProtect)) {
            EE_LOG_WARN("menu capture: VirtualProtect failed (error %lu)",
                        (unsigned long)GetLastError());
            return false;
        }
        memcpy(site, kPatch, sizeof(kPatch));
        memcpy(branch, kBranchPatch, 6);
        memcpy(branch2, kBranch2Patch, 6);
        VirtualProtect((void*)first, span, oldProtect, &oldProtect);
        FlushInstructionCache(GetCurrentProcess(), (void*)first, span);

        EE_LOG_INFO("menu capture: 16:9 projection forced (1280x720) at %08X, branches at %08X/%08X",
                    (unsigned)(uintptr_t)site, (unsigned)(uintptr_t)branch,
                    (unsigned)(uintptr_t)branch2);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        EE_LOG_WARN("menu capture: patch faulted at %08X - not applied",
                    (unsigned)(uintptr_t)site);
        return false;
    }
}

/* ---------------------------------------------------------------------------
   Menu probe (diagnostic)
   Both capture paths build their projection with a small builder that takes
   (HalfFOV, H, W, MinZ, MaxZ) on the stack and the output matrix in ecx:
   0x0058F950 and 0x0056A370. The hook logs each distinct (caller, H, W) once so
   the menu capture's real projected size can be read from the log instead of
   guessed. Diagnostics only; off by default.
   --------------------------------------------------------------------------- */
typedef void (__fastcall* PerspectiveFn)(void*, void*, float, float, float, float, float);
typedef void (__fastcall* Perspective4Fn)(void*, void*, float, float, float, float);
typedef void (__fastcall* ViewSetupFn)(void*, void*);

PerspectiveFn  g_perspective58 = NULL;
Perspective4Fn g_perspective56 = NULL;
ViewSetupFn    g_viewSetupDC = NULL;
ViewSetupFn    g_viewSetup58 = NULL;
ViewSetupFn    g_viewSetup25 = NULL;
ViewSetupFn    g_projC = NULL;
uintptr_t      g_exeBase = 0;
volatile long  g_viewDCEntered = 0;
volatile long  g_view58Entered = 0;

struct MenuProbeEntry {
    uintptr_t caller;
    float     a2;
    float     a3;
};

MenuProbeEntry g_menuProbe[32];
int g_menuProbeCount = 0;

void MenuProbeReport(uintptr_t caller, float halfFov, float height, float width) {
    for (int i = 0; i < g_menuProbeCount; ++i) {
        if (g_menuProbe[i].caller == caller && g_menuProbe[i].a2 == height &&
            g_menuProbe[i].a3 == width) {
            return;
        }
    }
    if (g_menuProbeCount >= (int)(sizeof(g_menuProbe) / sizeof(g_menuProbe[0]))) {
        return;
    }
    g_menuProbe[g_menuProbeCount].caller = caller;
    g_menuProbe[g_menuProbeCount].a2 = height;
    g_menuProbe[g_menuProbeCount].a3 = width;
    ++g_menuProbeCount;

    EE_LOG_INFO("menu probe: caller RVA %08X halfFov=%.4f arg2(h)=%.4f arg3(w)=%.4f aspect=%.4f",
                (unsigned)(caller - g_exeBase), halfFov, height, width,
                width != 0.0f ? height / width : 0.0f);
}

void __fastcall MenuProbe58(void* out, void* unused, float a1, float a2, float a3,
                            float a4, float a5) {
    MenuProbeReport((uintptr_t)_ReturnAddress(), a1, a2, a3);
    g_perspective58(out, unused, a1, a2, a3, a4, a5);
}

void __fastcall MenuProbe56(void* out, void* unused, float a1, float a2, float a3,
                            float a4) {
    MenuProbeReport((uintptr_t)_ReturnAddress(), a1, a2, a3);
    g_perspective56(out, unused, a1, a2, a3, a4);
}

/* Entry probes: report which of the two view-setup functions the menu uses. */
void __fastcall ViewProbeDC(void* self, void* unused) {
    if (InterlockedExchange(&g_viewDCEntered, 1) == 0) {
        EE_LOG_INFO("menu probe: view setup 0xDC36D0 entered (this %08X)",
                    (unsigned)(uintptr_t)self);
    }
    g_viewSetupDC(self, unused);
}

void __fastcall ViewProbe58(void* self, void* unused) {
    if (InterlockedExchange(&g_view58Entered, 1) == 0) {
        EE_LOG_INFO("menu probe: view setup 0x584AB0 entered (this %08X)",
                    (unsigned)(uintptr_t)self);
    }
    g_viewSetup58(self, unused);
}

volatile long g_view25Entered = 0;
void __fastcall ViewProbe25(void* self, void* unused) {
    if (InterlockedExchange(&g_view25Entered, 1) == 0) {
        float fov = 0.0f, aspect = 0.0f;
        __try {
            fov = *(float*)((unsigned char*)self + 0xA8);
            aspect = *(float*)((unsigned char*)self + 0xAC);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        EE_LOG_INFO("menu probe: view setup 0x255A40 entered (this %08X fov=%.4f aspect=%.4f)",
                    (unsigned)(uintptr_t)self, fov, aspect);
    }
    g_viewSetup25(self, unused);
}

/* The two size virtuals on the viewport object return a float in st(0). */
float CallSizeX(void* object) {
    float value = -1.0f;
    __asm {
        mov ecx, object
        mov eax, dword ptr [ecx]
        call dword ptr [eax + 0x128]
        fstp dword ptr [value]
    }
    return value;
}

float CallSizeY(void* object) {
    float value = -1.0f;
    __asm {
        mov ecx, object
        mov eax, dword ptr [ecx]
        call dword ptr [eax + 0x124]
        fstp dword ptr [value]
    }
    return value;
}

volatile long g_projCEntered = 0;
bool     g_menuAspectFix = false;
unsigned* g_captureSizeX = NULL;

void __fastcall ProbeProjC(void* self, void* unused) {
    unsigned target = 0;
    if (InterlockedExchange(&g_projCEntered, 1) == 0) {
        unsigned globW = 0, globH = 0;
        float viewW = -1.0f, viewH = -1.0f;
        __try {
            unsigned char* p = (unsigned char*)self;
            target = *(unsigned*)(p + 0x7C);
            globW = *(unsigned*)(g_exeBase + 0x02048810u);
            globH = *(unsigned*)(g_exeBase + 0x0204880Cu);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        if (target) {
            viewW = CallSizeX((void*)target);
            viewH = CallSizeY((void*)target);
        }
        unsigned vt = 0, fnX = 0, fnY = 0;
        __try {
            vt = *(unsigned*)target;
            fnX = *(unsigned*)(vt + 0x128);
            fnY = *(unsigned*)(vt + 0x124);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        EE_LOG_INFO("menu probe: camera projection 0x596C40 this=%08X target=%08X view=%.1fx%.1f globals=%ux%u vt=%08X getx=%08X gety=%08X",
                    (unsigned)(uintptr_t)self, target, viewW, viewH, globW, globH,
                    vt - (unsigned)g_exeBase, fnX - (unsigned)g_exeBase,
                    fnY - (unsigned)g_exeBase);
    }

    if (g_menuAspectFix) {
        if (!target) {
            __try {
                target = *(unsigned*)((unsigned char*)self + 0x7C);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                target = 0;
            }
        }
        if (target && !g_captureSizeX) {
            __try {
                unsigned* q = (unsigned*)((unsigned char*)target + 0x20);
                for (int off = 0x20; off < 0x400; off += 4, ++q) {
                    if (q[0] == 1024u && q[1] == 1024u) {
                        const unsigned saved = q[0];
                        q[0] = 1820u;
                        if (CallSizeX((void*)target) == 1820.0f) {
                            g_captureSizeX = q;
                            q[0] = saved;
                            EE_LOG_INFO("menu capture: viewport SizeX found at +0x%X", off);
                            break;
                        }
                        q[0] = saved;
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        if (g_captureSizeX) {
            __try {
                const unsigned saved = *g_captureSizeX;
                *g_captureSizeX = 1820u;   /* 1024 * 16/9 */
                g_projC(self, unused);
                *g_captureSizeX = saved;
                return;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
    }

    g_projC(self, unused);
}

volatile long g_proj75Entered = 0;
typedef void (__cdecl* Proj7533Fn)(void*, int, int, float, float);
Proj7533Fn g_proj75 = NULL;

void __cdecl ProbeProj75(void* out, int width, int height, float fovDeg, float extra) {
    if (InterlockedExchange(&g_proj75Entered, 1) == 0) {
        EE_LOG_INFO("menu probe: 0x7533A0 out=%08X w=%d h=%d fov=%.4f extra=%.4f (w/h=%.4f)",
                    (unsigned)(uintptr_t)out, width, height, fovDeg, extra,
                    height != 0 ? (float)width / (float)height : 0.0f);
    }
    g_proj75(out, width, height, fovDeg, extra);
}

bool InstallMenuProbe(uintptr_t base) {
    const IMAGE_NT_HEADERS32* nt = pe::NtHeaders(base);
    if (!nt) {
        EE_LOG_WARN("menu probe: no PE headers - not installing");
        return false;
    }
    if (nt->OptionalHeader.SizeOfImage != 0x02346000u) {
        EE_LOG_WARN("menu probe: image size %08X is not the known build - not installing",
                    (unsigned)nt->OptionalHeader.SizeOfImage);
        return false;
    }

    g_exeBase = base;
    /* Both builders start with: push ebp; mov ebp,esp; and esp,0F0h; sub esp,10h */
    g_perspective58 = (PerspectiveFn)hook::InstallJmpHook(
        (void*)(base + 0x0058F950u), (void*)&MenuProbe58, 9);
    g_perspective56 = (Perspective4Fn)hook::InstallJmpHook(
        (void*)(base + 0x0056A370u), (void*)&MenuProbe56, 9);

    /* Entry probes: both start with push ebp; mov ebp,esp; and esp,0F0h (6 bytes). */
    g_viewSetupDC = (ViewSetupFn)hook::InstallJmpHook(
        (void*)(base + 0x00DC36D0u), (void*)&ViewProbeDC, 6);
    g_viewSetup58 = (ViewSetupFn)hook::InstallJmpHook(
        (void*)(base + 0x00584AB0u), (void*)&ViewProbe58, 6);
    g_viewSetup25 = (ViewSetupFn)hook::InstallJmpHook(
        (void*)(base + 0x00255A40u), (void*)&ViewProbe25, 6);
    /* Both of these return with a plain `ret`, so a two-argument hook cannot
       unbalance the stack. */
    g_projC = (ViewSetupFn)hook::InstallJmpHook(
        (void*)(base + 0x00596C40u), (void*)&ProbeProjC, 6);
    g_proj75 = (Proj7533Fn)hook::InstallJmpHook(
        (void*)(base + 0x007533A0u), (void*)&ProbeProj75, 6);

    if (!g_perspective58 || !g_perspective56 || !g_viewSetupDC || !g_viewSetup58 ||
        !g_viewSetup25 || !g_projC || !g_proj75) {
        EE_LOG_WARN("menu probe: hook install failed (%08X/%08X/%08X/%08X/%08X/%08X/%08X)",
                    (unsigned)(uintptr_t)g_perspective58,
                    (unsigned)(uintptr_t)g_perspective56,
                    (unsigned)(uintptr_t)g_viewSetupDC,
                    (unsigned)(uintptr_t)g_viewSetup58,
                    (unsigned)(uintptr_t)g_viewSetup25,
                    (unsigned)(uintptr_t)g_projC,
                    (unsigned)(uintptr_t)g_proj75);
        return false;
    }
    EE_LOG_INFO("menu probe: watching the projection builders at %08X/%08X",
                (unsigned)(base + 0x0058F950u), (unsigned)(base + 0x0056A370u));
    return true;
}

/* ---------------------------------------------------------------------------
   Menu capture projection
   0x00596D20 in the capture camera's projection builder:
       divss xmm1,[esp+14h]      ; xScale = yScale / width
       mulss xmm1,[esp+18h]      ;          * height
   With the frontend viewport reporting 1024x1024 that yields a square
   projection, which the UI then stretches across 16:9. Replacing the pair with
   a single multiply by 9/16 (the only 0.5625f in .rdata, RVA 0x1D6A9B3) makes
   the horizontal scale 16:9 relative to the vertical FOV, whatever the surface
   size is. Menu only, gated by MenuAspect.
   --------------------------------------------------------------------------- */
bool ApplyMenuCaptureProjectionPatch(uintptr_t base) {
    const IMAGE_NT_HEADERS32* nt = pe::NtHeaders(base);
    if (!nt) {
        EE_LOG_WARN("menu capture: no PE headers at %08X - not patching", (unsigned)base);
        return false;
    }
    if (nt->OptionalHeader.SizeOfImage != 0x02346000u) {
        EE_LOG_WARN("menu capture: image size %08X is not the known build - not patching",
                    (unsigned)nt->OptionalHeader.SizeOfImage);
        return false;
    }

    unsigned char* site = (unsigned char*)(base + 0x00596D20u);
    static const unsigned char kExpected[12] = {
        0xF3, 0x0F, 0x5E, 0x4C, 0x24, 0x14,
        0xF3, 0x0F, 0x59, 0x4C, 0x24, 0x18,
    };
    /* divss xmm1, dword ptr [base+1D6A9B3h] ; nop x4
       xScale (stored into M[1][1]) becomes yScale / 0.5625 = 1.7778 * yScale,
       so M[0][0]/M[1][1] = 9/16: a 16:9 projection. */
    const unsigned char kPatch[12] = {
        0xF3, 0x0F, 0x5E, 0x0D,
        (unsigned char)((base + 0x01D6A9B3u) & 0xFF),
        (unsigned char)(((base + 0x01D6A9B3u) >> 8) & 0xFF),
        (unsigned char)(((base + 0x01D6A9B3u) >> 16) & 0xFF),
        (unsigned char)(((base + 0x01D6A9B3u) >> 24) & 0xFF),
        0x90, 0x90, 0x90, 0x90,
    };

    __try {
        if (memcmp(site, kExpected, sizeof(kExpected)) != 0) {
            EE_LOG_WARN("menu capture: unexpected projection code at %08X - not patching",
                        (unsigned)(uintptr_t)site);
            return false;
        }
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        const uintptr_t first = (uintptr_t)site & ~((uintptr_t)info.dwPageSize - 1);
        DWORD oldProtect = 0;
        if (!VirtualProtect((void*)first, info.dwPageSize, PAGE_EXECUTE_READWRITE, &oldProtect)) {
            EE_LOG_WARN("menu capture: VirtualProtect failed (error %lu)",
                        (unsigned long)GetLastError());
            return false;
        }
        memcpy(site, kPatch, sizeof(kPatch));
        VirtualProtect((void*)first, info.dwPageSize, oldProtect, &oldProtect);
        FlushInstructionCache(GetCurrentProcess(), (void*)first, info.dwPageSize);
        EE_LOG_INFO("menu capture: projection forced to 16:9 at %08X",
                    (unsigned)(uintptr_t)site);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        EE_LOG_WARN("menu capture: projection patch faulted at %08X - not applied",
                    (unsigned)(uintptr_t)site);
        return false;
    }
}

/* ---------------------------------------------------------------------------
   startup
   --------------------------------------------------------------------------- */
DWORD WINAPI InitThread(LPVOID parameter) {
    const DWORD startedAt = GetTickCount();
    const HMODULE self = (HMODULE)parameter;

    const std::string dllPath = ModulePath(self);
    const std::string root = ParentDirectory(dllPath);
    const std::string dataDir = root + "\\EnslavedEnhanced";
    const std::string iniPath = dataDir + "\\EnslavedEnhanced.ini";
    const std::string logPath = dataDir + "\\EnslavedEnhanced.log";

    EnsureDirectory(dataDir);
    if (!eelog::Open(logPath.c_str())) {
        OutputDebugStringA("[Enslaved Enhanced] the log file could not be created\r\n");
    }

    LogBanner(root, dllPath, dataDir);
    WriteDefaultIniIfMissing(iniPath);

    const Settings settings = LoadSettings(iniPath);
    EE_LOG_INFO("settings: Enabled=%d Diagnostics=%d Plugins=%d AllowUnsupportedBuild=%d DebugMenu=%d MenuAspect=%d MenuProbe=%d",
                settings.enabled ? 1 : 0, settings.diagnostics ? 1 : 0,
                settings.plugins ? 1 : 0, settings.allowUnsupportedBuild ? 1 : 0,
                settings.debugMenu ? 1 : 0, settings.menuAspect ? 1 : 0,
                settings.menuProbe ? 1 : 0);

    if (!settings.enabled) {
        EE_LOG_INFO("disabled by EnslavedEnhanced.ini - the game runs untouched");
        return 0;
    }

    /* DXVK edition default: select the game's native D3D10 renderer before
       the engine reads MonkeyEngine.ini, so a normal Steam launch (no launch
       options) always starts on D3D10 -> DXVK -> Vulkan. */
    ApplyD3D10Renderer();

    /* Before anything else reads the engine config: make the panel's subtitle
       font choice the value the engine loads on this launch. */
    ApplySubtitleFont(dataDir);

    /* display.asi reads display.ini once at startup, so pick the monitor mode
       before the plugins are loaded. */
    ApplyAutoResolution(dataDir);

    /* If hudscale.ini already exists, set the matching icon scale before
       hudscale reads it; the post-load call below covers a fresh install. */
    ApplyAutoIconScale(dataDir);

    const std::string exePath = ModulePath(NULL);
    const uintptr_t exeBase = (uintptr_t)GetModuleHandleA(NULL);
    EE_LOG_INFO("game executable : %s (base %08X)", exePath.c_str(), (unsigned)exeBase);

    if (!pe::GetModules(g_modules)) {
        EE_LOG_ERROR("could not enumerate the loaded modules (error %lu)",
                     (unsigned long)GetLastError());
    } else {
        EE_LOG_INFO("modules: %u loaded", (unsigned)g_modules.size());
        if (settings.diagnostics) {
            LogModules();
        }
    }

    const bool knownBuild = VerifyBuild(exePath, exeBase);

    if (settings.debugMenu) {
        if (knownBuild) {
            ApplyDebugMenuPatch(exeBase);
        } else {
            EE_LOG_WARN("debug menu: unrecognised build - not patching");
        }
    }

    if (settings.menuAspect || settings.menuProbe) {
        if (knownBuild) {
            g_menuAspectFix = false;   /* superseded by the code patch above */
            if (settings.menuAspect) {
                ApplyMenuCaptureProjectionPatch(exeBase);
            }
            if (settings.menuProbe) {
                InstallMenuProbe(exeBase);
            }
        } else {
            EE_LOG_WARN("menu capture: unrecognised build - not patching");
        }
    }

    if (settings.diagnostics) {
        LogSections(exeBase);
        RunScannerSelfTest(exeBase);
    }

    if (settings.plugins) {
        if (knownBuild || settings.allowUnsupportedBuild) {
            LoadPlugins(dataDir);
        } else {
            EE_LOG_WARN("plugins: skipped on an unrecognised build (AllowUnsupportedBuild=0)");
        }
    }

    /* The plugin defaults exist after the load; apply the matching command-icon
       scale there too. hudscale re-reads its ini every 60 widget updates. */
    ApplyAutoIconScale(dataDir);

    EE_LOG_INFO("loader ready in %lu ms", (unsigned long)(GetTickCount() - startedAt));
    return 0;
}

} // namespace

void StartRuntime(HMODULE self) {
    HANDLE thread = CreateThread(NULL, 0, InitThread, (LPVOID)self, 0, NULL);
    if (thread) {
        CloseHandle(thread);
    }
}

} // namespace ee
