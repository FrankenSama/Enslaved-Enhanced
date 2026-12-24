/* ---------------------------------------------------------------------------
   Enslaved Enhanced - in-game settings panel
   ---------------------------------------------------------------------------
   Draws a Dear ImGui window over the game and edits `hudscale.ini` while the
   game runs. It exists because tuning a dozen values through F6/F7/F8 hotkeys
   works for one number and falls apart for twenty: there is no label, no
   visible range, and no way to compare two values at once.

   How it fits together
     - This plugin owns the drawing and the input. It changes nothing inside the
       game's own code: the hooks are Direct3D's Present (to draw), the window
       procedure (to route keys and clicks to the panel while it is open) and
       DirectInput's device readers (to stop those same keys reaching the game
       at the same time).
     - It writes values to `hudscale.ini`. `hudscale` re-reads that file when
       its timestamp changes, so an edit lands within a frame or two and no
       restart is needed. The two plugins stay independent: the panel does not
       know how the HUD is implemented, only which keys it has.

   Why DirectInput has to be intercepted
     The game does not read the keyboard and mouse through window messages, it
     polls DirectInput devices. Blocking messages alone leaves the camera
     spinning behind the panel, which is exactly what happened on the first
     attempt - the panel worked and the game kept playing underneath it. While
     the panel is open, GetDeviceState and GetDeviceData return "nothing
     pressed", and the devices are unacquired so nothing accumulates either.

   Opening it
     F10 by default, configurable in hudgui.ini. The panel's own size is
     `UiScale`, in percent, because a 1440p screen makes a 13 px interface
     unreadable.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <float.h>
#include <winhttp.h>
#include <d3d9.h>
#include <d3d10.h>
#include <dxgi.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <xinput.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <string>

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"

#include "core/hook.h"
#include "include/eeloader_api.h"
#include "loader/version.h"

#pragma comment(lib, "winhttp.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg,
                                                            WPARAM wParam,
                                                            LPARAM lParam);

namespace {

const EELoaderApi* g_api = NULL;
std::string g_iniPath;
std::string g_hudIniPath;
std::string g_displayIniPath;
std::string g_visualsIniPath;
std::string g_framecapIniPath;
std::string g_logFolder;
std::string g_logPath;

/* Panel-only translations (English source strings are lookup keys). */
#include "hudgui_i18n.inl"

typedef int (__cdecl *SubtitleFontGetFn)(void);
typedef int (__cdecl *SubtitleFontSetFn)(int);
SubtitleFontGetFn g_subtitleFontGet = NULL;
SubtitleFontSetFn g_subtitleFontSet = NULL;

void ResolveSubtitleFont() {
    if (g_subtitleFontGet) {
        return;
    }
    HMODULE hud = GetModuleHandleA("hudscale.asi");
    if (!hud) {
        return;
    }
    g_subtitleFontGet =
        (SubtitleFontGetFn)GetProcAddress(hud, "EEGetSubtitleFont");
    g_subtitleFontSet =
        (SubtitleFontSetFn)GetProcAddress(hud, "EESetSubtitleFont");
}

struct PanelSettings {
    bool     enabled;
    int      toggleKey;
    unsigned uiScale;      /* extra size percent on top of automatic resolution scaling */
    float    opacity;      /* panel background opacity, 0.35-1.00 */
    int      statsAlways;  /* keep the top-right stats box visible while closed */
    char     language[24]; /* auto / en / es / fr / de / it / pt-BR */
};

PanelSettings g_settings = { true, VK_F10, 100, 0.85f, 0, "auto" };

const char* kDefaultIni =
    "; Enslaved Enhanced - in-game settings panel\r\n"
    "; Draws a window over the game and edits the plugin inis while it runs.\r\n"
    "[Panel]\r\n"
    "; Master switch: 0 turns the panel off completely.\r\n"
    "Enabled=1\r\n"
    "\r\n"
    "; Panel size percent on top of automatic resolution scaling; 100 = the same size at every resolution.\r\n"
    "UiScale=100\r\n"
    "; Panel background opacity, 0.35-1.00.\r\n"
    "Opacity=0.85\r\n"
    "; Keep the top-right stats box visible while the panel is closed (0/1).\r\n"
    "StatsAlways=0\r\n"
    "\r\n"
    "; Virtual-key code that opens the panel; 0x79 is F10.\r\n"
    "ToggleKey=0x79\r\n"
    "; Panel language: auto (Windows display language), en, es, fr, de, it, pt-BR, cs, hu, id, pl or ru.\r\n"
    "Language=auto\r\n";

float g_uiScale = 1.0f;
float g_autoScale = 1.0f;
unsigned g_panelWindowWidth = 0;
unsigned g_panelWindowHeight = 0;
unsigned g_panelBackbufferWidth = 0;
unsigned g_panelBackbufferHeight = 0;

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
    g_settings.enabled = GetPrivateProfileIntA("Panel", "Enabled", 1, ini) != 0;
    /* GetPrivateProfileInt does not understand "0x79", so a hex value would
       read as 0 and silently fall back to F10. Parse the text ourselves:
       hexadecimal only with a 0x/0X prefix, otherwise decimal (so "010" is 10,
       not octal 8). */
    char keyText[32] = { 0 };
    GetPrivateProfileStringA("Panel", "ToggleKey", "", keyText, sizeof(keyText), ini);
    const char* keyStart = keyText;
    while (*keyStart == ' ' || *keyStart == '\t') {
        ++keyStart;
    }
    const int keyBase =
        keyStart[0] == '0' && (keyStart[1] == 'x' || keyStart[1] == 'X') ? 16 : 10;
    char* keyEnd = NULL;
    const long keyValue = keyStart[0] ? strtol(keyStart, &keyEnd, keyBase) : 0;
    while (keyEnd && (*keyEnd == ' ' || *keyEnd == '\t')) {
        ++keyEnd;
    }
    const bool keyValid = keyStart[0] && keyEnd && keyEnd != keyStart &&
                          *keyEnd == '\0';
    g_settings.toggleKey = (keyValid && keyValue > 0 && keyValue <= 0xFF)
                               ? (int)keyValue
                               : VK_F10;
    if (keyStart[0] && (!keyValid || g_settings.toggleKey != VK_F10)) {
        Log(EE_LEVEL_WARN, "hudgui: ToggleKey \"%s\" is not a virtual-key code "
            "(1-255, decimal or 0x..); using F10", keyText);
    }
    g_settings.uiScale = (unsigned)GetPrivateProfileIntA("Panel", "UiScale", 100, ini);
    if (g_settings.uiScale < 60) g_settings.uiScale = 60;
    if (g_settings.uiScale > 300) g_settings.uiScale = 300;
    char buffer[32];
    GetPrivateProfileStringA("Panel", "Opacity", "0.85", buffer, sizeof(buffer), ini);
    g_settings.opacity = (float)atof(buffer);
    if (g_settings.opacity < 0.35f) g_settings.opacity = 0.35f;
    if (g_settings.opacity > 1.0f) g_settings.opacity = 1.0f;
    g_settings.statsAlways = GetPrivateProfileIntA("Panel", "StatsAlways", 0, ini) != 0 ? 1 : 0;
    GetPrivateProfileStringA("Panel", "Language", "auto", g_settings.language,
                             sizeof(g_settings.language), ini);
    if (!g_settings.language[0]) {
        _snprintf_s(g_settings.language, sizeof(g_settings.language), _TRUNCATE,
                    "auto");
    }
    g_panelLanguage = ResolveUiLanguage(g_settings.language);
    g_uiScale = ((float)g_settings.uiScale / 100.0f) * g_autoScale;
}

/* ---- the values this panel edits ------------------------------------------ */
struct HudValues {
    int enabled;
    int scalePercent, barIconScale, tripsStatusScale;
    int barIconOffsetX, barIconOffsetY;
    int orbTextDX, orbTextDY, debugOrb, debugOrbValue;
    int subtitleScale, captionDX;
    int textScale;
    int uiTextScale;
    int overlayScale;
    int overlayOffsetX, overlayOffsetY, overlayIconScale;
    int commandOffsetX, commandOffsetY;
    int hideHud;
};

HudValues g_values;
HudValues g_written;

int ReadKey(const char* key, int fallback) {
    return GetPrivateProfileIntA("HUD", key, fallback, g_hudIniPath.c_str());
}

/* New names first, then the key this value had before the elements were named
   after the game's own classes, so an older ini still loads. */
int ReadKeyCompat(const char* key, const char* legacy, int fallback) {
    const int missing = -123456789;
    int value = ReadKey(key, missing);
    if (value == missing) {
        value = ReadKey(legacy, fallback);
    }
    return value;
}

void WriteKey(const char* key, int value) {
    char text[16];
    _snprintf_s(text, sizeof(text), _TRUNCATE, "%d", value);
    WritePrivateProfileStringA("HUD", key, text, g_hudIniPath.c_str());
}

void LoadHudValues() {
    g_values.enabled         = ReadKey("Enabled", 1);
    g_values.scalePercent    = ReadKey("ScalePercent", 100);
    g_values.barIconScale      = ReadKeyCompat("BarIconScale", "IconScale", 100);
    g_values.tripsStatusScale  = ReadKeyCompat("TripsStatusScale", "CornerIconScale", 100);
    g_values.barIconOffsetX    = ReadKeyCompat("BarIconOffsetX", "IconOffsetX", 0);
    g_values.barIconOffsetY    = ReadKeyCompat("BarIconOffsetY", "IconOffsetY", 0);
    g_values.orbTextDX       = ReadKey("OrbTextDX", 0);
    g_values.orbTextDY       = ReadKey("OrbTextDY", 0);
    g_values.debugOrb        = ReadKey("DebugOrb", 0);
    g_values.debugOrbValue   = ReadKey("DebugOrbValue", 1234);
    g_values.subtitleScale   = ReadKey("SubtitleScale", 100);
    g_values.textScale       = ReadKey("TextScale", 100);
    g_values.uiTextScale     = ReadKey("UiTextScale", 100);
    g_values.captionDX       = ReadKey("CaptionDX", 0);
    g_values.overlayScale    = ReadKey("OverlayScale", 70);
    g_values.overlayOffsetX  = ReadKey("OverlayOffsetX", -12);
    g_values.overlayOffsetY  = ReadKey("OverlayOffsetY", -19);
    g_values.overlayIconScale = ReadKey("OverlayIconScale", 300);
    if (g_values.overlayIconScale > 300) {
        g_values.overlayIconScale = 300;
    }
    g_values.commandOffsetX = ReadKey("CommandOffsetX", 0);
    g_values.commandOffsetY = ReadKey("CommandOffsetY", 0);
    g_values.hideHud        = ReadKey("HideHud", 0);
    g_written = g_values;
}

/* A slider changes on every frame of a drag, and each write makes hudscale
   re-read the whole file. 120 ms is fast enough to look live and turns a drag
   into a handful of writes instead of one per frame. `force` is used when the
   panel closes, so no final value is left pending. */
DWORD g_lastFlush = 0;

void FlushHudValues(bool force) {
    if (memcmp(&g_values, &g_written, sizeof(g_values)) == 0) {
        return;
    }
    const DWORD now = GetTickCount();
    if (!force && now - g_lastFlush < 120) {
        return;
    }
    g_lastFlush = now;

    if (g_values.enabled != g_written.enabled) WriteKey("Enabled", g_values.enabled);
    if (g_values.scalePercent != g_written.scalePercent)
        WriteKey("ScalePercent", g_values.scalePercent);
    if (g_values.barIconScale != g_written.barIconScale)
        WriteKey("BarIconScale", g_values.barIconScale);
    if (g_values.tripsStatusScale != g_written.tripsStatusScale)
        WriteKey("TripsStatusScale", g_values.tripsStatusScale);
    if (g_values.barIconOffsetX != g_written.barIconOffsetX)
        WriteKey("BarIconOffsetX", g_values.barIconOffsetX);
    if (g_values.barIconOffsetY != g_written.barIconOffsetY)
        WriteKey("BarIconOffsetY", g_values.barIconOffsetY);
    if (g_values.orbTextDX != g_written.orbTextDX) WriteKey("OrbTextDX", g_values.orbTextDX);
    if (g_values.orbTextDY != g_written.orbTextDY) WriteKey("OrbTextDY", g_values.orbTextDY);
    if (g_values.debugOrb != g_written.debugOrb) WriteKey("DebugOrb", g_values.debugOrb);
    if (g_values.debugOrbValue != g_written.debugOrbValue)
        WriteKey("DebugOrbValue", g_values.debugOrbValue);
    if (g_values.subtitleScale != g_written.subtitleScale)
        WriteKey("SubtitleScale", g_values.subtitleScale);
    if (g_values.textScale != g_written.textScale)
        WriteKey("TextScale", g_values.textScale);
    if (g_values.uiTextScale != g_written.uiTextScale)
        WriteKey("UiTextScale", g_values.uiTextScale);
    if (g_values.captionDX != g_written.captionDX)
        WriteKey("CaptionDX", g_values.captionDX);
    if (g_values.overlayScale != g_written.overlayScale)
        WriteKey("OverlayScale", g_values.overlayScale);
    if (g_values.overlayOffsetX != g_written.overlayOffsetX)
        WriteKey("OverlayOffsetX", g_values.overlayOffsetX);
    if (g_values.overlayOffsetY != g_written.overlayOffsetY)
        WriteKey("OverlayOffsetY", g_values.overlayOffsetY);
    if (g_values.overlayIconScale != g_written.overlayIconScale)
        WriteKey("OverlayIconScale", g_values.overlayIconScale);
    if (g_values.commandOffsetX != g_written.commandOffsetX)
        WriteKey("CommandOffsetX", g_values.commandOffsetX);
    if (g_values.commandOffsetY != g_written.commandOffsetY)
        WriteKey("CommandOffsetY", g_values.commandOffsetY);
    if (g_values.hideHud != g_written.hideHud)
        WriteKey("HideHud", g_values.hideHud);
    g_written = g_values;
}

/* ---- display values -------------------------------------------------------
   Resolution and the rest of the display settings are written to display.ini
   and applied on the next launch. The engine's live resize path crashes with a
   world loaded, so there is deliberately no Apply-now path; Save flushes the
   file and the panel says so. */
struct DisplayValues {
    int enabled;
    int autoResolution;
    int width, height;
    int refreshHz;
    int fullscreen;   /* -1 leave, 0 windowed, 1 fullscreen */
    int borderless;   /* windowed, no frame, monitor-sized */
    int borderlessFallback; /* ini-only by request: a missing fullscreen mode
                               becomes borderless at that render size */
    int vsync;        /* -1 leave, 0 off, 1 on */
    int keepResolutionOnReset;
    int keepEngineSize;
};

DisplayValues g_displayValues;
DisplayValues g_displayWritten;

int g_frameLock = 0;
int g_frameMaxFps = 60;

int ReadDisplayKey(const char* key, int fallback) {
    return GetPrivateProfileIntA("Display", key, fallback,
                                 g_displayIniPath.c_str());
}

void WriteDisplayKey(const char* key, int value) {
    char text[16];
    _snprintf_s(text, sizeof(text), _TRUNCATE, "%d", value);
    WritePrivateProfileStringA("Display", key, text, g_displayIniPath.c_str());
}

void LoadDisplayValues() {
    g_displayValues.enabled    = ReadDisplayKey("Enabled", 1);
    g_displayValues.autoResolution = ReadDisplayKey("AutoResolution", 1);
    g_displayValues.width      = ReadDisplayKey("Width", 0);
    g_displayValues.height     = ReadDisplayKey("Height", 0);
    g_displayValues.refreshHz  = ReadDisplayKey("RefreshHz", 0);
    g_displayValues.fullscreen = ReadDisplayKey("Fullscreen", -1);
    g_displayValues.borderless = ReadDisplayKey("Borderless", 0);
    g_displayValues.borderlessFallback =
        ReadDisplayKey("BorderlessFallback", 1);
    g_displayValues.vsync      = ReadDisplayKey("VSync", 0);
    g_displayValues.keepResolutionOnReset =
        ReadDisplayKey("KeepResolutionOnReset", 1);
    g_displayValues.keepEngineSize = ReadDisplayKey("KeepEngineSize", 1);
    g_displayWritten = g_displayValues;
}

void FlushDisplayValues() {
    if (memcmp(&g_displayValues, &g_displayWritten, sizeof(g_displayValues)) == 0) {
        return;
    }
    if (g_displayValues.enabled != g_displayWritten.enabled)
        WriteDisplayKey("Enabled", g_displayValues.enabled);
    if (g_displayValues.autoResolution != g_displayWritten.autoResolution)
        WriteDisplayKey("AutoResolution", g_displayValues.autoResolution);
    if (g_displayValues.width != g_displayWritten.width)
        WriteDisplayKey("Width", g_displayValues.width);
    if (g_displayValues.height != g_displayWritten.height)
        WriteDisplayKey("Height", g_displayValues.height);
    if (g_displayValues.refreshHz != g_displayWritten.refreshHz)
        WriteDisplayKey("RefreshHz", g_displayValues.refreshHz);
    if (g_displayValues.fullscreen != g_displayWritten.fullscreen)
        WriteDisplayKey("Fullscreen", g_displayValues.fullscreen);
    if (g_displayValues.borderless != g_displayWritten.borderless)
        WriteDisplayKey("Borderless", g_displayValues.borderless);
    if (g_displayValues.borderlessFallback != g_displayWritten.borderlessFallback)
        WriteDisplayKey("BorderlessFallback", g_displayValues.borderlessFallback);
    if (g_displayValues.vsync != g_displayWritten.vsync)
        WriteDisplayKey("VSync", g_displayValues.vsync);
    if (g_displayValues.keepResolutionOnReset != g_displayWritten.keepResolutionOnReset)
        WriteDisplayKey("KeepResolutionOnReset", g_displayValues.keepResolutionOnReset);
    if (g_displayValues.keepEngineSize != g_displayWritten.keepEngineSize)
        WriteDisplayKey("KeepEngineSize", g_displayValues.keepEngineSize);
    g_displayWritten = g_displayValues;
}

/* ---- visual values --------------------------------------------------------
   Written to visuals.ini; display.asi polls it four times a second and pushes
   the GT7 strength/saturation into constant c10 of the modified uber post. */
struct VisualValues {
    int tonemapEnabled;
    float tonemapStrength;
    float saturation;
    int msaa;
    int renderScale;
    int bloomEnabled;
    float bloomThreshold;
    float bloomKnee;
    float bloomKaris;
    float bloomStrength;
    float mipBias;
    int modelLodBias;
    int shadowPCSS;
    float shadowPCSSScale;
    float shadowPCSSMinRadius;
    float shadowPCSSMaxRadius;
    float shadowPCSSSearchRadius;
};
VisualValues g_visualValues = { 1, 0.5f, 1.05f, 0, 100, 1, 1.15f, 0.8f, 1.0f, 1.0f, 0.0f, 0, 1, 1600.0f, 6.0f, 18.0f, 18.0f };
VisualValues g_visualWritten = { 1, 0.5f, 1.05f, 0, 100, 1, 1.15f, 0.8f, 1.0f, 1.0f, 0.0f, 0, 1, 1600.0f, 6.0f, 18.0f, 18.0f };

void LoadVisualValues() {
    if (g_visualsIniPath.empty()) {
        return;
    }
    char buffer[32];
    g_visualValues.tonemapEnabled = GetPrivateProfileIntA(
        "Visuals", "TonemapEnabled", 1, g_visualsIniPath.c_str());
    GetPrivateProfileStringA("Visuals", "TonemapStrength", "0.5", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.tonemapStrength = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "Saturation", "1.05", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.saturation = (float)atof(buffer);
    g_visualValues.msaa = GetPrivateProfileIntA("Visuals", "MSAA", 0,
                                                g_visualsIniPath.c_str());
    if (g_visualValues.msaa != 0 && g_visualValues.msaa != 2 &&
        g_visualValues.msaa != 4 && g_visualValues.msaa != 8) {
        g_visualValues.msaa = 0;
    }
    g_visualValues.renderScale = GetPrivateProfileIntA(
        "Visuals", "Supersampling", 100, g_visualsIniPath.c_str());
    g_visualValues.bloomEnabled = GetPrivateProfileIntA("Visuals", "Bloom", 1,
                                                        g_visualsIniPath.c_str());
    GetPrivateProfileStringA("Visuals", "BloomThreshold", "1.15", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.bloomThreshold = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "BloomKnee", "0.8", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.bloomKnee = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "BloomKaris", "1.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.bloomKaris = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "BloomStrength", "1.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.bloomStrength = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "MipBias", "0.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.mipBias = (float)atof(buffer);
    if (g_visualValues.mipBias < -3.0f) {
        g_visualValues.mipBias = -3.0f;
    }
    if (g_visualValues.mipBias > 1.0f) {
        g_visualValues.mipBias = 1.0f;
    }
    g_visualValues.modelLodBias = GetPrivateProfileIntA(
        "Visuals", "ModelLodBias", 0, g_visualsIniPath.c_str());
    if (g_visualValues.modelLodBias < -3) {
        g_visualValues.modelLodBias = -3;
    }
    if (g_visualValues.modelLodBias > 3) {
        g_visualValues.modelLodBias = 3;
    }
    g_visualValues.shadowPCSS =
        GetPrivateProfileIntA("Visuals", "ShadowPCSS", 1,
                              g_visualsIniPath.c_str()) != 0;
    GetPrivateProfileStringA("Visuals", "ShadowPCSSScale", "1600.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.shadowPCSSScale = (float)atof(buffer);
    if (g_visualValues.shadowPCSSScale < 0.0f) {
        g_visualValues.shadowPCSSScale = 0.0f;
    }
    if (g_visualValues.shadowPCSSScale > 20000.0f) {
        g_visualValues.shadowPCSSScale = 20000.0f;
    }
    GetPrivateProfileStringA("Visuals", "ShadowPCSSMinRadius", "6.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.shadowPCSSMinRadius = (float)atof(buffer);
    if (g_visualValues.shadowPCSSMinRadius < 0.0f) {
        g_visualValues.shadowPCSSMinRadius = 0.0f;
    }
    if (g_visualValues.shadowPCSSMinRadius > 64.0f) {
        g_visualValues.shadowPCSSMinRadius = 64.0f;
    }
    GetPrivateProfileStringA("Visuals", "ShadowPCSSMaxRadius", "18.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.shadowPCSSMaxRadius = (float)atof(buffer);
    if (g_visualValues.shadowPCSSMaxRadius < 0.0f) {
        g_visualValues.shadowPCSSMaxRadius = 0.0f;
    }
    if (g_visualValues.shadowPCSSMaxRadius > 64.0f) {
        g_visualValues.shadowPCSSMaxRadius = 64.0f;
    }
    GetPrivateProfileStringA("Visuals", "ShadowPCSSSearchRadius", "18.0",
                             buffer, sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.shadowPCSSSearchRadius = (float)atof(buffer);
    if (g_visualValues.shadowPCSSSearchRadius < 1.0f) {
        g_visualValues.shadowPCSSSearchRadius = 1.0f;
    }
    if (g_visualValues.shadowPCSSSearchRadius > 64.0f) {
        g_visualValues.shadowPCSSSearchRadius = 64.0f;
    }
    g_visualWritten = g_visualValues;
}

void WriteVisualFloat(const char* key, float value) {
    char text[32];
    _snprintf_s(text, sizeof(text), _TRUNCATE, "%.3f", value);
    WritePrivateProfileStringA("Visuals", key, text, g_visualsIniPath.c_str());
}

void FlushVisualValues(bool force) {
    if (memcmp(&g_visualValues, &g_visualWritten,
               sizeof(g_visualValues)) == 0) {
        return;
    }
    static DWORD last = 0;
    const DWORD now = GetTickCount();
    if (!force && now - last < 120) {
        return;
    }
    last = now;
    if (g_visualValues.tonemapEnabled != g_visualWritten.tonemapEnabled) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.tonemapEnabled);
        WritePrivateProfileStringA("Visuals", "TonemapEnabled", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.tonemapStrength != g_visualWritten.tonemapStrength) {
        WriteVisualFloat("TonemapStrength", g_visualValues.tonemapStrength);
    }
    if (g_visualValues.saturation != g_visualWritten.saturation) {
        WriteVisualFloat("Saturation", g_visualValues.saturation);
    }
    if (g_visualValues.msaa != g_visualWritten.msaa) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d", g_visualValues.msaa);
        WritePrivateProfileStringA("Visuals", "MSAA", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.renderScale != g_visualWritten.renderScale) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.renderScale);
        WritePrivateProfileStringA("Visuals", "Supersampling", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.bloomEnabled != g_visualWritten.bloomEnabled) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.bloomEnabled);
        WritePrivateProfileStringA("Visuals", "Bloom", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.bloomThreshold != g_visualWritten.bloomThreshold) {
        WriteVisualFloat("BloomThreshold", g_visualValues.bloomThreshold);
    }
    if (g_visualValues.bloomKnee != g_visualWritten.bloomKnee) {
        WriteVisualFloat("BloomKnee", g_visualValues.bloomKnee);
    }
    if (g_visualValues.bloomKaris != g_visualWritten.bloomKaris) {
        WriteVisualFloat("BloomKaris", g_visualValues.bloomKaris);
    }
    if (g_visualValues.bloomStrength != g_visualWritten.bloomStrength) {
        WriteVisualFloat("BloomStrength", g_visualValues.bloomStrength);
    }
    if (g_visualValues.mipBias != g_visualWritten.mipBias) {
        WriteVisualFloat("MipBias", g_visualValues.mipBias);
    }
    if (g_visualValues.modelLodBias != g_visualWritten.modelLodBias) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.modelLodBias);
        WritePrivateProfileStringA("Visuals", "ModelLodBias", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.shadowPCSS != g_visualWritten.shadowPCSS) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.shadowPCSS);
        WritePrivateProfileStringA("Visuals", "ShadowPCSS", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.shadowPCSSScale != g_visualWritten.shadowPCSSScale) {
        WriteVisualFloat("ShadowPCSSScale", g_visualValues.shadowPCSSScale);
    }
    if (g_visualValues.shadowPCSSMinRadius !=
        g_visualWritten.shadowPCSSMinRadius) {
        WriteVisualFloat("ShadowPCSSMinRadius",
                         g_visualValues.shadowPCSSMinRadius);
    }
    if (g_visualValues.shadowPCSSMaxRadius !=
        g_visualWritten.shadowPCSSMaxRadius) {
        WriteVisualFloat("ShadowPCSSMaxRadius",
                         g_visualValues.shadowPCSSMaxRadius);
    }
    if (g_visualValues.shadowPCSSSearchRadius !=
        g_visualWritten.shadowPCSSSearchRadius) {
        WriteVisualFloat("ShadowPCSSSearchRadius",
                         g_visualValues.shadowPCSSSearchRadius);
    }
    g_visualWritten = g_visualValues;
}

/* ---- frame cap values -----------------------------------------------------
   `framecap.asi` polls framecap.ini once a second, so these edits are live
   without touching the device or the engine. */
int ReadFramecapKey(const char* section, const char* key, int fallback) {
    return GetPrivateProfileIntA(section, key, fallback,
                                 g_framecapIniPath.c_str());
}

void WriteFramecapKey(const char* section, const char* key, int value) {
    char text[16];
    _snprintf_s(text, sizeof(text), _TRUNCATE, "%d", value);
    WritePrivateProfileStringA(section, key, text,
                               g_framecapIniPath.c_str());
}

void LoadFrameValues() {
    g_frameLock = ReadFramecapKey("Cap", "LockFps", 0);
    g_frameMaxFps = ReadFramecapKey("Cap", "MaxFps", 60);
    if (g_frameMaxFps < 20) {
        g_frameMaxFps = 20;
    }
    if (g_frameMaxFps > 300) {
        g_frameMaxFps = 300;
    }
}

/* ---- panel state ---------------------------------------------------------- */
bool g_open = false;
bool g_imguiReady = false;
bool g_padToggleHeld = false;
bool g_focusContentFirst = false;
bool g_focusShowCursor = false;
bool g_hadActiveOrPopup = false;
bool g_keyWasDown = false;
WNDPROC g_originalProc = NULL;
IDirect3DDevice9* g_device = NULL;
HWND g_window = NULL;

/* Which renderer the panel is drawing through. A D3D9 run only ever installs
   the Direct3D 9 hooks; the D3D10 path installs the D3D10/DXGI hooks instead
   and renders from display.asi's D3D10 Present detour. */
enum PanelBackend {
    kPanelBackendNone = 0,
    kPanelBackendDx9 = 1,
    kPanelBackendDx10 = 2
};
int g_backend = kPanelBackendNone;
ID3D10Device* g_device10 = NULL;
ID3D10Device* g_lastDevice10 = NULL;
IDXGISwapChain* g_swapChain10 = NULL;
HWND g_d3d10PanelWindow = NULL;
bool g_dx10InitTried = false;
ImGuiStyle g_baseStyle;

/* The game warps/clips the system cursor for gameplay. While the panel is
   open it must not fight the player for the pointer, so these two Win32 calls
   are neutralised until the panel closes. */
typedef BOOL (WINAPI* SetCursorPosFn)(int, int);
typedef BOOL (WINAPI* ClipCursorFn)(const RECT*);
SetCursorPosFn g_realSetCursorPos = NULL;
ClipCursorFn g_realClipCursor = NULL;

BOOL WINAPI SetCursorPosDetour(int x, int y) {
    if (g_open) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            Log(EE_LEVEL_INFO, "hudgui: game cursor warp blocked while the "
                "panel is open");
        }
        return TRUE;
    }
    return g_realSetCursorPos ? g_realSetCursorPos(x, y) : FALSE;
}

BOOL WINAPI ClipCursorDetour(const RECT* rect) {
    if (g_open) {
        return g_realClipCursor ? g_realClipCursor(NULL) : FALSE;
    }
    return g_realClipCursor ? g_realClipCursor(rect) : FALSE;
}

/* The game reads its controller through XInput (ordinal 2 of XINPUT1_3.dll),
   not DirectInput, so the DirectInput neutering above does not cover it. Feed
   the game a neutral controller while the panel is open: ImGui polls its own
   XInput handle (xinput1_4) and still sees the real pad. Also hide the L3+R3
   panel chord from the game on the frame it opens, so clicking both sticks
   cannot trigger an action underneath the panel. */
typedef DWORD (WINAPI* XInputGetStateFn)(DWORD, XINPUT_STATE*);
XInputGetStateFn g_realXInputGetState = NULL;
DWORD g_fakeXInputPacket = 0;

DWORD WINAPI XInputGetStateDetour(DWORD index, XINPUT_STATE* state) {
    if (!g_realXInputGetState) {
        return ERROR_DEVICE_NOT_CONNECTED;
    }
    const DWORD result = g_realXInputGetState(index, state);
    if (result == ERROR_SUCCESS && state) {
        if (g_open) {
            memset(&state->Gamepad, 0, sizeof(state->Gamepad));
            state->dwPacketNumber = ++g_fakeXInputPacket;
        } else if ((state->Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_THUMB) &&
                   (state->Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB)) {
            state->Gamepad.wButtons &=
                (WORD)~(XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB);
        }
    }
    return result;
}

/* ImGui 1.92+ scales text with `style.FontScaleMain`; the font itself is added
   once at its default size. Re-adding it at a different size later trips an
   assertion inside AddFontDefault, because its font-selection heuristic depends
   on the size passed - which is exactly the crash the first version produced. */
/* ---- theme --------------------------------------------------------------- */
ImU32 Col(float r, float g, float b, float a = 1.0f) {
    return IM_COL32((int)(r * 255.0f + 0.5f), (int)(g * 255.0f + 0.5f),
                    (int)(b * 255.0f + 0.5f), (int)(a * 255.0f + 0.5f));
}

const ImVec4 kTextColor = ImVec4(0.88f, 0.92f, 0.97f, 1.0f);
const ImVec4 kDimTextColor = ImVec4(0.52f, 0.63f, 0.78f, 1.0f);
const ImVec4 kAccentColor = ImVec4(0.14f, 0.42f, 0.76f, 1.0f);
const ImVec4 kAccentBright = ImVec4(0.22f, 0.56f, 0.93f, 1.0f);
const ImVec4 kAccentHover = ImVec4(0.28f, 0.63f, 0.98f, 1.0f);
const ImVec4 kAccentPressed = ImVec4(0.10f, 0.32f, 0.58f, 1.0f);
const ImVec4 kSelectedColor = ImVec4(0.11f, 0.36f, 0.66f, 0.95f);
const ImVec4 kHoverColor = ImVec4(0.08f, 0.24f, 0.44f, 0.85f);
const ImVec4 kBorderColor = ImVec4(0.17f, 0.35f, 0.60f, 0.95f);
const ImVec4 kTrackColor = ImVec4(0.07f, 0.22f, 0.40f, 0.95f);
const ImVec4 kTrackHover = ImVec4(0.09f, 0.27f, 0.48f, 0.98f);
const ImVec4 kTrackActive = ImVec4(0.08f, 0.24f, 0.44f, 1.0f);

void ApplyBaseTheme() {
    ImGuiStyle& st = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    st.WindowPadding = ImVec2(6.0f, 4.0f);
    st.FramePadding = ImVec2(6.0f, 3.0f);
    st.ItemSpacing = ImVec2(8.0f, 6.0f);
    st.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    st.WindowRounding = 0.0f;
    st.ChildRounding = 0.0f;
    st.FrameRounding = 0.0f;
    st.PopupRounding = 0.0f;
    st.ScrollbarRounding = 0.0f;
    st.GrabRounding = 0.0f;
    st.WindowBorderSize = 1.0f;
    st.ChildBorderSize = 1.0f;
    st.FrameBorderSize = 0.0f;
    st.PopupBorderSize = 1.0f;
    st.ScrollbarSize = 7.0f;
    st.GrabMinSize = 12.0f;
    st.FontSizeBase = 15.0f;
    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = kTextColor;
    c[ImGuiCol_TextDisabled] = kDimTextColor;
    c[ImGuiCol_WindowBg] = ImVec4(0.035f, 0.055f, 0.094f, 0.88f);
    c[ImGuiCol_ChildBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_PopupBg] = ImVec4(0.040f, 0.065f, 0.110f, 0.98f);
    c[ImGuiCol_Border] = kBorderColor;
    c[ImGuiCol_FrameBg] = kTrackColor;
    c[ImGuiCol_FrameBgHovered] = kTrackHover;
    c[ImGuiCol_FrameBgActive] = kTrackActive;
    c[ImGuiCol_SliderGrab] = kAccentBright;
    c[ImGuiCol_SliderGrabActive] = kAccentHover;
    c[ImGuiCol_CheckMark] = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    c[ImGuiCol_Button] = kAccentColor;
    c[ImGuiCol_ButtonHovered] = kAccentBright;
    c[ImGuiCol_ButtonActive] = kAccentPressed;
    c[ImGuiCol_Header] = kSelectedColor;
    c[ImGuiCol_HeaderHovered] = kHoverColor;
    c[ImGuiCol_HeaderActive] = kSelectedColor;
    c[ImGuiCol_Separator] = kBorderColor;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.12f, 0.30f, 0.52f, 0.8f);
    c[ImGuiCol_ScrollbarGrabHovered] = kAccentColor;
    c[ImGuiCol_ScrollbarGrabActive] = kAccentBright;
    c[ImGuiCol_ResizeGrip] = kAccentColor;
    c[ImGuiCol_ResizeGripHovered] = kAccentBright;
    c[ImGuiCol_ResizeGripActive] = kAccentHover;
    c[ImGuiCol_NavCursor] = ImVec4(0.92f, 0.96f, 1.0f, 1.0f);
}

void ApplyUiScale(float scale) {
    ImGui::GetStyle() = g_baseStyle;
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui::GetStyle().FontScaleMain = scale;
}

void RecomputeUiScale() {
    float scale = g_autoScale * ((float)g_settings.uiScale / 100.0f);
    if (scale < 0.35f) {
        scale = 0.35f;
    }
    if (scale > 4.0f) {
        scale = 4.0f;
    }
    if (fabsf(scale - g_uiScale) > 0.001f) {
        g_uiScale = scale;
        ApplyUiScale(g_uiScale);
    }
}

void SetCursorVisible(bool visible) {
    if (visible) {
        while (ShowCursor(TRUE) < 0) { }
    } else {
        ShowCursor(FALSE);
    }
}

/* ---- performance stats box ------------------------------------------------ */
double g_fps = 0.0;
double g_frameMs = 0.0;
double g_statAccum = 0.0;
int g_statFrames = 0;
int g_statClockReady = 0;
LARGE_INTEGER g_statFreq;
LARGE_INTEGER g_statLast;
DWORD g_lastSysQuery = 0;
unsigned g_vaUsedMiB = 0;
unsigned g_vaTotalMiB = 0;
unsigned g_freeBlockMiB = 0;
unsigned g_vramFreeMiB = 0;

void UpdateFrameStats() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!g_statClockReady) {
        QueryPerformanceFrequency(&g_statFreq);
        g_statLast = now;
        g_statClockReady = 1;
        return;
    }
    const double dt = (double)(now.QuadPart - g_statLast.QuadPart) /
                      (double)g_statFreq.QuadPart;
    g_statLast = now;
    if (dt <= 0.0) {
        return;
    }
    g_statAccum += dt;
    g_statFrames++;
    if (g_statAccum >= 0.5) {
        g_fps = (double)g_statFrames / g_statAccum;
        g_frameMs = 1000.0 * g_statAccum / (double)g_statFrames;
        g_statAccum = 0.0;
        g_statFrames = 0;
    }
}

void UpdateSystemStats(IDirect3DDevice9* device) {
    const DWORD now = GetTickCount();
    if (g_lastSysQuery != 0 && now - g_lastSysQuery < 1000) {
        return;
    }
    g_lastSysQuery = now;
    if (device) {
        const UINT avail = device->GetAvailableTextureMem();
        g_vramFreeMiB = avail / (1024u * 1024u);
    }
    unsigned totalMiB = 0;
    MEMORYSTATUSEX ms;
    ZeroMemory(&ms, sizeof(ms));
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        totalMiB = (unsigned)(ms.ullTotalVirtual / (1024ull * 1024ull));
    }
    unsigned long long freeBytes = 0;
    unsigned long long largest = 0;
    uintptr_t addr = 0x10000u;
    while (addr < 0xFFF00000u) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery((LPCVOID)addr, &mbi, sizeof(mbi)) == 0) {
            break;
        }
        if (mbi.State == MEM_FREE) {
            freeBytes += (unsigned long long)mbi.RegionSize;
            if ((unsigned long long)mbi.RegionSize > largest) {
                largest = (unsigned long long)mbi.RegionSize;
            }
        }
        const uintptr_t next =
            (uintptr_t)mbi.BaseAddress + (uintptr_t)mbi.RegionSize;
        if (next <= addr) {
            break;
        }
        addr = next;
    }
    unsigned freeMiB = (unsigned)(freeBytes / (1024ull * 1024ull));
    if (totalMiB == 0 || freeMiB > totalMiB) {
        totalMiB = freeMiB;
    }
    g_vaTotalMiB = totalMiB;
    g_vaUsedMiB = (totalMiB > freeMiB) ? (totalMiB - freeMiB) : 0;
    g_freeBlockMiB = (unsigned)(largest / (1024ull * 1024ull));
}

void DrawStatsBox() {
    const float s = g_uiScale;
    ImGuiIO& io = ImGui::GetIO();
    const unsigned pct = g_vaTotalMiB > 0
                             ? (g_vaUsedMiB * 100u) / g_vaTotalMiB
                             : 0u;
    char line2[96];
    _snprintf_s(line2, sizeof(line2), _TRUNCATE, "%u / %u MiB (%u%%)",
                g_vaUsedMiB, g_vaTotalMiB, pct);
    char line3[160];
    _snprintf_s(line3, sizeof(line3), _TRUNCATE,
                Tr("Free Block: %u MiB  |  VRAM: %u MiB free"),
                g_freeBlockMiB, g_vramFreeMiB);
    const float padX = 13.0f * s;
    const float padY = 9.0f * s;
    ImGui::PushFont(NULL, 14.0f);
    const float lineH = ImGui::GetTextLineHeight();
    const float spacing = 4.0f * s;
    float width = ImGui::CalcTextSize(line3).x;
    const float w2 = ImGui::CalcTextSize(line2).x +
                     ImGui::CalcTextSize(Tr("32-bit VA:")).x +
                     ImGui::CalcTextSize(" (4GB LAA)").x + 4.0f * s;
    const float w1 = ImGui::CalcTextSize("000.0 FPS (00.00 ms)").x;
    if (w2 > width) {
        width = w2;
    }
    if (w1 > width) {
        width = w1;
    }
    width += padX * 2.0f + 4.0f * s;
    const float height = padY * 2.0f + lineH * 3.0f + spacing * 2.0f;
    ImVec2 pos(io.DisplaySize.x - width - 16.0f * s, 14.0f * s);
    if (pos.x < 0.0f) {
        pos.x = 0.0f;
    }
    if (pos.y < 0.0f) {
        pos.y = 0.0f;
    }
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, padY));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * s, spacing));
    ImGui::PushStyleColor(ImGuiCol_WindowBg,
                          ImVec4(0.035f, 0.055f, 0.094f, 0.80f));
    ImGui::PushStyleColor(ImGuiCol_Border, kBorderColor);
    ImGui::Begin("##statsbox", NULL,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::TextColored(ImVec4(0.68f, 0.87f, 1.0f, 1.0f),
                       "%.1f FPS (%.2f ms)", g_fps, g_frameMs);
    ImGui::TextColored(ImVec4(0.45f, 0.86f, 0.62f, 1.0f), "%s", Tr("32-bit VA:"));
    ImGui::SameLine(0.0f, 4.0f * s);
    ImGui::TextUnformatted(line2);
    ImGui::SameLine(0.0f, 6.0f * s);
    ImGui::TextDisabled("(%s)", g_vaTotalMiB > 2048 ? "4GB LAA" : "2GB");
    ImGui::TextColored(ImVec4(0.58f, 0.80f, 1.0f, 1.0f), "%s", line3);
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
    ImGui::PopFont();
}

/* ---- custom controls ----------------------------------------------------- */
struct RowMetrics {
    ImVec2 pos;
    float labelWidth;
    float controlWidth;
    float liveX;
    float gap;
    float scale;
    float labelHeight;
};

RowMetrics BeginRow(const char* label) {
    RowMetrics m;
    const float s = g_uiScale;
    const float avail = ImGui::GetContentRegionAvail().x;
    const float gap = 8.0f * s;
    const float liveW = 44.0f * s;
    const float labelW = floorf(avail * 0.42f);
    m.pos = ImGui::GetCursorScreenPos();
    m.labelWidth = labelW;
    m.controlWidth = avail - labelW - liveW - gap * 2.0f;
    if (m.controlWidth < 70.0f * s) {
        m.controlWidth = 70.0f * s;
    }
    m.liveX = m.pos.x + labelW + m.controlWidth + gap * 1.5f;
    m.gap = gap;
    m.scale = s;
    m.labelHeight = 0.0f;
    const float labelLocalX = ImGui::GetCursorPosX();
    ImGui::PushStyleColor(ImGuiCol_Text, kTextColor);
    ImGui::PushTextWrapPos(labelLocalX + labelW - gap);
    ImGui::TextUnformatted(label);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    m.labelHeight = ImGui::GetItemRectSize().y;
    if (m.labelHeight < ImGui::GetTextLineHeight()) {
        m.labelHeight = ImGui::GetTextLineHeight();
    }
    ImGui::SetCursorScreenPos(ImVec2(m.pos.x + labelW, m.pos.y));
    return m;
}

void EndRow(const RowMetrics& m, float controlHeight, const char* live) {
    const float s = m.scale;
    const float rowH =
        m.labelHeight > controlHeight ? m.labelHeight : controlHeight;
    if (live && live[0]) {
        const float lineH = ImGui::GetTextLineHeight();
        const bool isLive = strcmp(live, "live") == 0;
        const ImU32 col = isLive ? Col(0.45f, 0.86f, 0.62f, 1.0f)
                                 : Col(0.62f, 0.74f, 0.90f, 1.0f);
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(m.liveX, m.pos.y + (rowH - lineH) * 0.5f), col, live);
    }
    ImGui::SetCursorScreenPos(ImVec2(m.pos.x, m.pos.y + rowH + 7.0f * s));
}

bool BlueButton(const char* label, const ImVec2& size = ImVec2(0.0f, 0.0f)) {
    const bool clicked = ImGui::Button(label, size);
    return clicked;
}

bool RowCheckbox(const char* label, bool* value, const char* live = "live") {
    RowMetrics m = BeginRow(label);
    const float box = 17.0f * m.scale;
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float lineH = ImGui::GetTextLineHeight();
    if (lineH > box) {
        p.y += (lineH - box) * 0.5f;
    }
    ImGui::SetCursorScreenPos(p);
    ImGui::PushID(label);
    const bool clicked = ImGui::InvisibleButton(
        "##cb", ImVec2(box, box), ImGuiButtonFlags_EnableNav);
    ImGui::PopID();
    const bool hovered = ImGui::IsItemHovered();
    const bool focused = ImGui::IsItemFocused();
    if (clicked) {
        *value = !*value;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = p;
    const ImVec2 b(p.x + box, p.y + box);
    const ImU32 fill = *value
                           ? Col(0.22f, 0.57f, 0.94f, 1.0f)
                           : ((hovered || focused) ? Col(0.10f, 0.27f, 0.48f, 1.0f)
                                                   : Col(0.07f, 0.19f, 0.35f, 1.0f));
    dl->AddRectFilled(a, b, fill);
    dl->AddRect(a, b,
                *value ? Col(0.34f, 0.68f, 1.0f, 1.0f)
                       : Col(0.16f, 0.36f, 0.62f, 1.0f),
                0.0f, 0, 1.0f * m.scale);
    if (focused) {
        const float pad = 2.0f * m.scale;
        const float thickness = 1.5f * m.scale > 2.0f ? 1.5f * m.scale : 2.0f;
        dl->AddRect(ImVec2(a.x - pad, a.y - pad),
                    ImVec2(b.x + pad, b.y + pad),
                    Col(0.92f, 0.96f, 1.0f, 1.0f), 0.0f, 0, thickness);
    }
    if (*value) {
        const ImU32 tick = Col(0.96f, 0.98f, 1.0f, 1.0f);
        const float th = 2.0f * m.scale;
        const ImVec2 p1(p.x + box * 0.22f, p.y + box * 0.52f);
        const ImVec2 p2(p.x + box * 0.43f, p.y + box * 0.73f);
        const ImVec2 p3(p.x + box * 0.80f, p.y + box * 0.27f);
        dl->AddLine(p1, p2, tick, th);
        dl->AddLine(p2, p3, tick, th);
    }
    const float labelLineH = ImGui::GetTextLineHeight();
    EndRow(m, box > labelLineH ? box : labelLineH, live);
    return clicked;
}

bool RowSliderInt(const char* label, int* value, int minV, int maxV,
                  const char* format = "%d", const char* live = "live") {
    RowMetrics m = BeginRow(label);
    ImGui::PushID(label);
    ImGui::SetNextItemWidth(m.controlWidth);
    const bool changed = ImGui::SliderInt("##v", value, minV, maxV, format);
    ImGui::PopID();
    const float h = ImGui::GetItemRectSize().y;
    EndRow(m, h, live);
    return changed;
}

bool RowSliderFloat(const char* label, float* value, float minV, float maxV,
                    const char* format = "%.2f",
                    const char* live = "live") {
    RowMetrics m = BeginRow(label);
    ImGui::PushID(label);
    ImGui::SetNextItemWidth(m.controlWidth);
    const bool changed = ImGui::SliderFloat("##v", value, minV, maxV, format);
    ImGui::PopID();
    const float h = ImGui::GetItemRectSize().y;
    EndRow(m, h, live);
    return changed;
}

bool RowCombo(const char* label, int* current, const char* const items[],
              int count, const char* live = "") {
    RowMetrics m = BeginRow(label);
    ImGui::PushID(label);
    ImGui::SetNextItemWidth(m.controlWidth);
    const bool changed = ImGui::Combo("##v", current, items, count, count);
    ImGui::PopID();
    const float h = ImGui::GetItemRectSize().y;
    EndRow(m, h, live);
    return changed;
}

bool RowInputInt(const char* label, int* value, const char* live = "",
                 int gamepadStep = 1) {
    RowMetrics m = BeginRow(label);
    ImGui::PushID(label);
    ImGui::SetNextItemWidth(m.controlWidth);
    const bool changed = ImGui::InputInt("##v", value, 0, 0);
    const bool focused = ImGui::IsItemFocused();
    const bool active = ImGui::IsItemActive();
    ImGui::PopID();
    bool adjusted = false;
    const ImGuiIO& io = ImGui::GetIO();
    const bool padActive =
        (io.ConfigFlags & ImGuiConfigFlags_NavEnableGamepad) != 0 &&
        (io.BackendFlags & ImGuiBackendFlags_HasGamepad) != 0;
    if (padActive && focused && !active) {
        int delta = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight, true)) {
            delta += gamepadStep;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft, true)) {
            delta -= gamepadStep;
        }
        if (delta != 0) {
            *value += delta;
            adjusted = true;
        }
    }
    const float h = ImGui::GetItemRectSize().y;
    EndRow(m, h, live);
    return changed || adjusted;
}

void Hint(const char* text) {
    const float s = g_uiScale;
    ImGui::PushStyleColor(ImGuiCol_Text, kDimTextColor);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0.0f, 3.0f * s));
}

/* Colored status line for the update checker (wrapped like a hint). */
void Notice(const char* text, const ImVec4& color) {
    const float s = g_uiScale;
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0.0f, 3.0f * s));
}

void SectionHeader(const char* title) {
    const float s = g_uiScale;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float avail = ImGui::GetContentRegionAvail().x;
    const float lineH = ImGui::GetTextLineHeight();
    const float yMid = p.y + lineH * 0.5f;
    float x = p.x;
    dl->AddRectFilled(ImVec2(x, yMid - 2.0f * s),
                      ImVec2(x + 8.0f * s, yMid + 2.0f * s),
                      Col(0.28f, 0.60f, 0.95f, 1.0f));
    x += 13.0f * s;
    const ImVec2 ts = ImGui::CalcTextSize(title);
    dl->AddText(ImVec2(x, p.y), Col(0.90f, 0.94f, 0.99f, 1.0f), title);
    x += ts.x + 8.0f * s;
    if (x < p.x + avail) {
        dl->AddLine(ImVec2(x, yMid), ImVec2(p.x + avail, yMid),
                    Col(0.17f, 0.35f, 0.60f, 0.75f), 1.0f * s);
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + lineH + 7.0f * s));
}

/* ---- categories ---------------------------------------------------------- */
void DrawHudPage() {
    const float s = g_uiScale;
    Hint(Tr("Edits hudscale.ini; the game applies it live."));

    SectionHeader(Tr("HUD"));
    bool hudOn = g_values.enabled != 0;
    if (RowCheckbox(Tr("HUD fixes enabled"), &hudOn, "live")) {
        g_values.enabled = hudOn ? 1 : 0;
    }
    if (!hudOn) {
        Hint(Tr("Off: the game's original HUD is drawn."));
    }
    bool hideHud = g_values.hideHud != 0;
    if (RowCheckbox(Tr("Hide the gameplay HUD"), &hideHud, "live")) {
        g_values.hideHud = hideHud ? 1 : 0;
    }
    Hint(Tr("Health, ring, orb, prompts and reticle; menus and subtitles stay visible."));

    SectionHeader(Tr("Size"));
    RowSliderInt(Tr("Whole HUD %"), &g_values.scalePercent, 50, 200, "%d%%", "live");
    Hint(Tr("Applies to every element below."));

    SectionHeader(Tr("Health & shield bars"));
    RowSliderInt(Tr("Glyph size %"), &g_values.barIconScale, 25, 200, "%d%%", "live");
    RowSliderInt(Tr("Glyph offset X"), &g_values.barIconOffsetX, -100, 100, "%d", "live");
    RowSliderInt(Tr("Glyph offset Y"), &g_values.barIconOffsetY, -100, 100, "%d", "live");
    Hint(Tr("Top-left vitals. The bars follow the HUD size; these are their glyphs."));

    SectionHeader(Tr("Trip's Status"));
    RowSliderInt(Tr("Status size %"), &g_values.tripsStatusScale, 25, 200, "%d%%", "live");
    RowSliderInt(Tr("Locator ring %"), &g_values.overlayScale, 25, 200, "%d%%", "live");
    RowSliderInt(Tr("Ring offset X %"), &g_values.overlayOffsetX, -25, 25, "%d%%", "live");
    RowSliderInt(Tr("Ring offset Y %"), &g_values.overlayOffsetY, -25, 25, "%d%%", "live");
    RowSliderInt(Tr("Command icon %"), &g_values.overlayIconScale, 0, 300, "%d%%", "live");
    RowSliderInt(Tr("Wheel offset X %"), &g_values.commandOffsetX, -25, 25, "%d%%", "live");
    RowSliderInt(Tr("Wheel offset Y %"), &g_values.commandOffsetY, -25, 25, "%d%%", "live");
    Hint(Tr("Bottom-left condition, Decoy ring and EMP meter. Ring and icon offsets are percent of the screen."));

    SectionHeader(Tr("Orb counter"));
    Hint(Tr("The counter is hidden until you pick an orb up."));
    bool debug = g_values.debugOrb != 0;
    if (RowCheckbox(Tr("Hold the counter on"), &debug, "live")) {
        g_values.debugOrb = debug ? 1 : 0;
    }
    if (debug) {
        RowSliderInt(Tr("Shown value"), &g_values.debugOrbValue, 0, 9999, "%d", "live");
        Hint(Tr("A fixed number, so its text can be placed without waiting for a pickup."));
    }
    RowSliderInt(Tr("Text X"), &g_values.orbTextDX, -100, 200, "%d", "live");
    RowSliderInt(Tr("Text Y"), &g_values.orbTextDY, -100, 200, "%d", "live");

    SectionHeader(Tr("HUD text"));
    RowSliderInt(Tr("HUD text %"), &g_values.textScale, 50, 200, "%d%%", "live");
    RowSliderInt(Tr("UI text %"), &g_values.uiTextScale, 50, 300, "%d%%", "live");
    Hint(Tr("Plain Canvas text (tips, prompts, orb number) and UI scene text (menus, EXTRAS, tutorial tips)."));

    SectionHeader(Tr("Subtitles"));
    RowSliderInt(Tr("Text size %"), &g_values.subtitleScale, 50, 300, "%d%%", "live");
    RowSliderInt(Tr("Centre shift"), &g_values.captionDX, -300, 300, "%d", "live");
    ResolveSubtitleFont();
    if (g_subtitleFontGet && g_subtitleFontSet) {
        int choice = g_subtitleFontGet() == 0 ? 1 : 0;
        const char* fonts[] = { Tr("Game default"), "Eurostile" };
        if (RowCombo(Tr("Font"), &choice, fonts, 2, "")) {
            if (!g_subtitleFontSet(choice == 0 ? 1 : 0)) {
                Hint(Tr("Could not save the font choice; see the log."));
            }
        }
        Hint(Tr("Applies on the next launch; the size is live."));
    } else {
        Hint(Tr("Font choice: hudscale not ready yet."));
    }

    ImGui::Dummy(ImVec2(0.0f, 5.0f * s));
    if (BlueButton(Tr("Reset HUD to established defaults"))) {
        g_values.enabled = 1;
        g_values.scalePercent = 92;
        g_values.barIconScale = 68;
        g_values.tripsStatusScale = 81;
        g_values.barIconOffsetX = -3;
        g_values.barIconOffsetY = -7;
        g_values.orbTextDX = 50;
        g_values.orbTextDY = 39;
        g_values.debugOrb = 0;
        g_values.debugOrbValue = 1234;
        g_values.subtitleScale = 130;
        g_values.captionDX = 0;
        g_values.textScale = 100;
        g_values.uiTextScale = 100;
        g_values.overlayScale = 70;
        g_values.overlayOffsetX = -12;
        g_values.overlayOffsetY = -19;
        g_values.overlayIconScale = 300;
        g_values.commandOffsetX = 0;
        g_values.commandOffsetY = 0;
        g_values.hideHud = 0;
    }
    Hint(Tr("92% HUD, bars 68/-3/-7, status 81, ring 70, offset -12/-19, "
            "icon 300, UI text 100."));
}

void DrawDisplayPage() {
    const float s = g_uiScale;
    Hint(Tr("Changes are saved to display.ini and apply on the next launch. Press Save before quitting."));

    SectionHeader(Tr("Display"));
    bool displayOn = g_displayValues.enabled != 0;
    if (RowCheckbox(Tr("Manage the game's display"), &displayOn, "")) {
        g_displayValues.enabled = displayOn ? 1 : 0;
    }
    if (!displayOn) {
        Hint(Tr("Off: the game's own display options are in charge."));
    }
    bool autoResolution = g_displayValues.autoResolution != 0;
    if (RowCheckbox(Tr("Match my monitor on startup"), &autoResolution, "")) {
        g_displayValues.autoResolution = autoResolution ? 1 : 0;
    }
    Hint(Tr("Picks the 16:9, 16:10 or 21:9 preset that matches the primary monitor's current mode at the next launch."));

    SectionHeader(Tr("Resolution"));
    {
        RowMetrics m = BeginRow(Tr("16:9 presets"));
        const float bw = 58.0f * s;
        const float bh = 22.0f * s;
        if (ImGui::Button("720p##169", ImVec2(bw, bh))) {
            g_displayValues.width = 1280;
            g_displayValues.height = 720;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        ImGui::SameLine(0.0f, 5.0f * s);
        if (ImGui::Button("1080p##169", ImVec2(bw, bh))) {
            g_displayValues.width = 1920;
            g_displayValues.height = 1080;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        ImGui::SameLine(0.0f, 5.0f * s);
        if (ImGui::Button("1440p##169", ImVec2(bw, bh))) {
            g_displayValues.width = 2560;
            g_displayValues.height = 1440;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        ImGui::SameLine(0.0f, 5.0f * s);
        if (ImGui::Button("4K##169", ImVec2(bw, bh))) {
            g_displayValues.width = 3840;
            g_displayValues.height = 2160;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        EndRow(m, bh, "");
    }
    {
        RowMetrics m = BeginRow(Tr("16:10 presets"));
        const float bw = 58.0f * s;
        const float bh = 22.0f * s;
        if (ImGui::Button("800p##1610", ImVec2(bw, bh))) {
            g_displayValues.width = 1280;
            g_displayValues.height = 800;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        ImGui::SameLine(0.0f, 5.0f * s);
        if (ImGui::Button("1200p##1610", ImVec2(bw, bh))) {
            g_displayValues.width = 1920;
            g_displayValues.height = 1200;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        ImGui::SameLine(0.0f, 5.0f * s);
        if (ImGui::Button("1600p##1610", ImVec2(bw, bh))) {
            g_displayValues.width = 2560;
            g_displayValues.height = 1600;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        ImGui::SameLine(0.0f, 5.0f * s);
        if (ImGui::Button("2400p##1610", ImVec2(bw, bh))) {
            g_displayValues.width = 3840;
            g_displayValues.height = 2400;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        EndRow(m, bh, "");
    }
    {
        RowMetrics m = BeginRow(Tr("21:9 presets"));
        const float bw = 58.0f * s;
        const float bh = 22.0f * s;
        if (ImGui::Button("720p##219", ImVec2(bw, bh))) {
            g_displayValues.width = 1680;
            g_displayValues.height = 720;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        ImGui::SameLine(0.0f, 5.0f * s);
        if (ImGui::Button("1080p##219", ImVec2(bw, bh))) {
            g_displayValues.width = 2560;
            g_displayValues.height = 1080;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        ImGui::SameLine(0.0f, 5.0f * s);
        if (ImGui::Button("1440p##219", ImVec2(bw, bh))) {
            g_displayValues.width = 3440;
            g_displayValues.height = 1440;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        ImGui::SameLine(0.0f, 5.0f * s);
        if (ImGui::Button("1600p##219", ImVec2(bw, bh))) {
            g_displayValues.width = 3840;
            g_displayValues.height = 1600;
            g_displayValues.autoResolution = 0;
            g_values.overlayIconScale = 300;
        }
        EndRow(m, bh, "");
    }
    const int oldWidth = g_displayValues.width;
    const int oldHeight = g_displayValues.height;
    RowInputInt(Tr("Width"), &g_displayValues.width, "", 16);
    RowInputInt(Tr("Height"), &g_displayValues.height, "", 8);
    if (g_displayValues.width != oldWidth || g_displayValues.height != oldHeight) {
        g_displayValues.autoResolution = 0;
    }
    Hint(Tr("0 x 0 = the game's choice. With a gamepad, focus a field and "
            "press left/right to adjust it; A edits the number."));

    ImGui::Dummy(ImVec2(0.0f, 4.0f * s));
    static char saveNote[256] = "";
    if (BlueButton(Tr("Save display settings"))) {
        FlushDisplayValues();
        if (g_displayValues.autoResolution != 0) {
            _snprintf_s(saveNote, sizeof(saveNote), _TRUNCATE, "%s",
                        Tr("Saved. The matching monitor preset will be chosen at the next launch."));
        } else {
            _snprintf_s(saveNote, sizeof(saveNote), _TRUNCATE,
                        Tr("Saved. Restart the game to apply %dx%d."),
                        g_displayValues.width, g_displayValues.height);
        }
    }
    if (saveNote[0]) {
        Hint(saveNote);
    }
    if (g_backend == kPanelBackendDx10 && g_swapChain10) {
        DXGI_SWAP_CHAIN_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        if (SUCCEEDED(g_swapChain10->GetDesc(&desc))) {
            char nowText[96];
            _snprintf_s(nowText, sizeof(nowText), _TRUNCATE,
                        "Now: %ux%u %s (D3D10)", desc.BufferDesc.Width,
                        desc.BufferDesc.Height,
                        desc.Windowed ? "windowed" : "fullscreen");
            ImGui::TextColored(ImVec4(0.76f, 0.86f, 0.96f, 1.0f), "%s", nowText);
        }
        ImGui::TextColored(kDimTextColor, "Desktop: %ux%u",
                           (unsigned)GetSystemMetrics(SM_CXSCREEN),
                           (unsigned)GetSystemMetrics(SM_CYSCREEN));
    } else if (g_device) {
        IDirect3DSwapChain9* chain = NULL;
        D3DPRESENT_PARAMETERS present;
        ZeroMemory(&present, sizeof(present));
        if (SUCCEEDED(g_device->GetSwapChain(0, &chain)) && chain) {
            if (SUCCEEDED(chain->GetPresentParameters(&present))) {
                char nowText[128];
                _snprintf_s(nowText, sizeof(nowText), _TRUNCATE,
                            Tr("Now: %ux%u %s"), present.BackBufferWidth,
                            present.BackBufferHeight,
                            present.Windowed ? Tr("windowed") : Tr("fullscreen"));
                ImGui::TextColored(ImVec4(0.76f, 0.86f, 0.96f, 1.0f), "%s", nowText);
            }
            chain->Release();
        }
        D3DDISPLAYMODE mode;
        ZeroMemory(&mode, sizeof(mode));
        if (SUCCEEDED(g_device->GetDisplayMode(0, &mode))) {
            ImGui::TextColored(kDimTextColor, Tr("Desktop: %ux%u @%u Hz"),
                               mode.Width, mode.Height, mode.RefreshRate);
        }
    }

    SectionHeader(Tr("Window"));
    const char* windowModes[] = { Tr("As the game asked"), Tr("Borderless"),
                                  Tr("Windowed"), Tr("Fullscreen") };
    int windowMode = 0;
    if (g_displayValues.fullscreen == 1) {
        windowMode = 3;
    } else if (g_displayValues.fullscreen == 0 &&
               g_displayValues.borderless != 0) {
        windowMode = 1;
    } else if (g_displayValues.fullscreen == 0) {
        windowMode = 2;
    }
    if (RowCombo(Tr("Window Mode"), &windowMode, windowModes, 4, "")) {
        switch (windowMode) {
            case 1:
                g_displayValues.fullscreen = 0;
                g_displayValues.borderless = 1;
                break;
            case 2:
                g_displayValues.fullscreen = 0;
                g_displayValues.borderless = 0;
                break;
            case 3:
                g_displayValues.fullscreen = 1;
                g_displayValues.borderless = 0;
                break;
            default:
                g_displayValues.fullscreen = -1;
                g_displayValues.borderless = 0;
                break;
        }
    }
    bool vsync = g_displayValues.vsync == 1;
    if (RowCheckbox("VSync", &vsync, "")) {
        g_displayValues.vsync = vsync ? 1 : 0;
    }
    Hint(Tr("Uses the patch's swap interval."));

    SectionHeader(Tr("Frame rate"));
    Hint(Tr("Applies immediately."));
    bool lock = g_frameLock != 0;
    if (RowCheckbox(Tr("Lock frame rate"), &lock, "live")) {
        g_frameLock = lock ? 1 : 0;
        WriteFramecapKey("Cap", "LockFps", g_frameLock);
    }
    RowSliderInt(Tr("Target FPS"), &g_frameMaxFps, 30, 300, "%d", "live");
    Hint(Tr("30-300 FPS. The Chapter 13 softlock guard uses 60 FPS while it is armed, then returns to this setting."));
    Hint(Tr("Restart the game to apply. The game's RESOLUTION row stays inert while this is on."));
}

void DrawVisualsPage() {
    const float s = g_uiScale;
    SectionHeader(Tr("GT7 tonemap"));
    bool tonemap = g_visualValues.tonemapEnabled != 0;
    if (RowCheckbox(Tr("Enable GT7 tonemap"), &tonemap, "live")) {
        g_visualValues.tonemapEnabled = tonemap ? 1 : 0;
    }
    RowSliderFloat(Tr("GT7 strength"), &g_visualValues.tonemapStrength, 0.0f, 1.0f,
                   "%.2f", "live");
    RowSliderFloat(Tr("Saturation"), &g_visualValues.saturation, 0.8f, 1.4f,
                   "%.2f", "live");

    SectionHeader(Tr("Supersampling"));
    RowSliderInt(Tr("Supersampling (% pixels)"), &g_visualValues.renderScale, 100,
                 400, "%d%%", "load");
    const float linearScale =
        sqrtf((float)g_visualValues.renderScale / 100.0f);
    char scaleNote[320];
    _snprintf_s(scaleNote, sizeof(scaleNote), _TRUNCATE,
                Tr("Renders above the window, then downsamples. 100%% = off. "
                   "Current linear scale: %.2fx. Applies on the next level load or reset."),
                linearScale);
    Hint(scaleNote);

    SectionHeader(Tr("MSAA (experimental)"));
    const char* msaaItems[] = { Tr("Off"), "2x", "4x", "8x" };
    const int msaaSamples[] = { 0, 2, 4, 8 };
    int msaaIndex = 0;
    for (int i = 0; i < 4; ++i) {
        if (msaaSamples[i] == g_visualValues.msaa) {
            msaaIndex = i;
        }
    }
    if (RowCombo(Tr("Offscreen world MSAA"), &msaaIndex, msaaItems, 4, "load")) {
        g_visualValues.msaa = msaaSamples[msaaIndex];
    }
    Hint(Tr("Multisamples the world render target before the post chain. "
            "The pair is built once: enabling needs a restart, off is live. "
            "MSAA shifts depth at geometric edges (AO/fog/shadows)."));

    SectionHeader(Tr("Bloom"));
    bool bloom = g_visualValues.bloomEnabled != 0;
    if (RowCheckbox(Tr("Enable Bloom"), &bloom, "live")) {
        g_visualValues.bloomEnabled = bloom ? 1 : 0;
    }

    SectionHeader(Tr("Shadows (PCSS)"));
    bool pcss = g_visualValues.shadowPCSS != 0;
    if (RowCheckbox(Tr("Enable PCSS soft shadows"), &pcss, "live")) {
        g_visualValues.shadowPCSS = pcss ? 1 : 0;
    }
    Hint(Tr("Percentage-Closer Soft Shadows (D3D10 renderer): blocker search + "
            "adaptive PCF radius, so contact shadows stay crisp while distant "
            "shadows soften. Live."));
    RowSliderFloat(Tr("PCSS scale"), &g_visualValues.shadowPCSSScale, 200.0f,
                   4000.0f, "%.0f", "live");
    Hint(Tr("Penumbra width per unit of receiver-blocker depth difference. "
            "Default 1600."));
    RowSliderFloat(Tr("PCSS min radius"), &g_visualValues.shadowPCSSMinRadius,
                   1.0f, 16.0f, "%.1f", "live");
    RowSliderFloat(Tr("PCSS max radius"), &g_visualValues.shadowPCSSMaxRadius,
                   8.0f, 32.0f, "%.1f", "live");
    RowSliderFloat(Tr("PCSS search radius"), &g_visualValues.shadowPCSSSearchRadius,
                   4.0f, 32.0f, "%.1f", "live");
    Hint(Tr("Radii in shadow-map texels. Tuned defaults: scale 1600, min 6, "
            "max 18, search 18. With 32 PCF taps keep max around 18; larger "
            "values can show sparse-tap stipple."));

    SectionHeader(Tr("Texture"));
    RowSliderFloat(Tr("Texture LOD bias"), &g_visualValues.mipBias, -3.0f, 1.0f,
                   "%.2f", "live");
    Hint(Tr("Negative values sample higher-resolution mips for sharper textures; 0 = the game's default."));

    SectionHeader(Tr("Models"));
    RowSliderInt(Tr("Model LOD bias"), &g_visualValues.modelLodBias, -3, 3, "%d",
                 "live");
    Hint(Tr("Negative values keep higher-detail model LODs at longer distances "
            "(up to 8x at -3); positive values switch to lower-detail LODs "
            "sooner (down to 1/8 at +3). 0 = the game's default. Applies to "
            "models with multiple LODs."));

    ImGui::Dummy(ImVec2(0.0f, 8.0f * s));
    if (BlueButton(Tr("Reset category to defaults"))) {
        g_visualValues.tonemapEnabled = 1;
        g_visualValues.tonemapStrength = 0.5f;
        g_visualValues.saturation = 1.05f;
        g_visualValues.msaa = 0;
        g_visualValues.renderScale = 100;
        g_visualValues.bloomEnabled = 1;
        g_visualValues.mipBias = 0.0f;
        g_visualValues.modelLodBias = 0;
        g_visualValues.shadowPCSS = 1;
        g_visualValues.shadowPCSSScale = 1600.0f;
        g_visualValues.shadowPCSSMinRadius = 6.0f;
        g_visualValues.shadowPCSSMaxRadius = 18.0f;
        g_visualValues.shadowPCSSSearchRadius = 18.0f;
    }
}

/* ---- GitHub release update check -------------------------------------------
   The button starts a short worker thread that asks the GitHub API for the
   repository's latest release, so the render thread never blocks on the
   network. Only `tag_name` and `html_url` are used; the response is small JSON.
   The check is panel-only and opt-in: closing the panel never starts it. */
const wchar_t* const kUpdateApiHost = L"api.github.com";
const wchar_t* const kUpdateApiPath =
    L"/repos/FrankenSama/EnslavedEnhanced/releases/latest";
const char* const kUpdateReleasesPage =
    "https://github.com/FrankenSama/EnslavedEnhanced/releases/latest";

enum UpdateCheckState {
    kUpdateIdle = 0,
    kUpdateChecking,
    kUpdateUpToDate,
    kUpdateAvailable,
    kUpdateFailed
};

SRWLOCK g_updateLock = SRWLOCK_INIT;
volatile LONG g_updateState = kUpdateIdle;
char g_updateTag[64] = "";
char g_updateUrl[512] = "";
char g_updateError[192] = "";
LONG g_updateLastLogged = -1;

void SetUpdateResult(LONG state, const char* tag, const char* url,
                     const char* error) {
    AcquireSRWLockExclusive(&g_updateLock);
    _snprintf_s(g_updateTag, sizeof(g_updateTag), _TRUNCATE, "%s",
                tag ? tag : "");
    _snprintf_s(g_updateUrl, sizeof(g_updateUrl), _TRUNCATE, "%s",
                url ? url : "");
    _snprintf_s(g_updateError, sizeof(g_updateError), _TRUNCATE, "%s",
                error ? error : "");
    InterlockedExchange(&g_updateState, state);
    ReleaseSRWLockExclusive(&g_updateLock);
}

void CopyUpdateState(LONG* state, char* tag, size_t tagSize, char* url,
                     size_t urlSize, char* error, size_t errorSize) {
    AcquireSRWLockShared(&g_updateLock);
    if (state) {
        *state = g_updateState;
    }
    if (tag && tagSize) {
        _snprintf_s(tag, tagSize, _TRUNCATE, "%s", g_updateTag);
    }
    if (url && urlSize) {
        _snprintf_s(url, urlSize, _TRUNCATE, "%s", g_updateUrl);
    }
    if (error && errorSize) {
        _snprintf_s(error, errorSize, _TRUNCATE, "%s", g_updateError);
    }
    ReleaseSRWLockShared(&g_updateLock);
}

struct PanelVersion {
    int parts[3];
};

bool ParsePanelVersion(const char* text, PanelVersion* out) {
    if (!text || !out) {
        return false;
    }
    out->parts[0] = out->parts[1] = out->parts[2] = 0;
    const char* p = text;
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    if (*p == 'v' || *p == 'V') {
        ++p;
    }
    int count = 0;
    while (count < 3 && *p >= '0' && *p <= '9') {
        int value = 0;
        while (*p >= '0' && *p <= '9') {
            value = value * 10 + (*p - '0');
            if (value > 1000000) {
                return false;
            }
            ++p;
        }
        out->parts[count++] = value;
        if (*p != '.') {
            break;
        }
        ++p;
        if (*p < '0' || *p > '9') {
            return false;
        }
    }
    return count > 0;
}

int ComparePanelVersion(const PanelVersion& a, const PanelVersion& b) {
    for (int i = 0; i < 3; ++i) {
        if (a.parts[i] != b.parts[i]) {
            return a.parts[i] < b.parts[i] ? -1 : 1;
        }
    }
    return 0;
}

int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Reads one JSON string value for a top-level key. Escapes used by the GitHub
   API (quotes, slashes and \uXXXX) are decoded; anything else is kept. */
bool JsonGetString(const std::string& body, const char* key, std::string* out) {
    if (!key || !out) {
        return false;
    }
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = body.find(needle);
    if (pos == std::string::npos) {
        return false;
    }
    pos += needle.size();
    while (pos < body.size() &&
           (body[pos] == ' ' || body[pos] == '\t' || body[pos] == '\r' ||
            body[pos] == '\n')) {
        ++pos;
    }
    if (pos >= body.size() || body[pos] != ':') {
        return false;
    }
    ++pos;
    while (pos < body.size() &&
           (body[pos] == ' ' || body[pos] == '\t' || body[pos] == '\r' ||
            body[pos] == '\n')) {
        ++pos;
    }
    if (pos >= body.size() || body[pos] != '"') {
        return false;
    }
    ++pos;
    std::string result;
    while (pos < body.size()) {
        const char c = body[pos++];
        if (c == '"') {
            *out = result;
            return true;
        }
        if (c != '\\') {
            result.push_back(c);
            continue;
        }
        if (pos >= body.size()) {
            break;
        }
        const char esc = body[pos++];
        switch (esc) {
        case '"': result.push_back('"'); break;
        case '\\': result.push_back('\\'); break;
        case '/': result.push_back('/'); break;
        case 'b': result.push_back('\b'); break;
        case 'f': result.push_back('\f'); break;
        case 'n': result.push_back('\n'); break;
        case 'r': result.push_back('\r'); break;
        case 't': result.push_back('\t'); break;
        case 'u': {
            if (pos + 4 > body.size()) {
                return false;
            }
            unsigned code = 0;
            for (int i = 0; i < 4; ++i) {
                const int digit = HexDigit(body[pos + i]);
                if (digit < 0) {
                    return false;
                }
                code = (code << 4) | (unsigned)digit;
            }
            pos += 4;
            if (code < 0x80u) {
                result.push_back((char)code);
            } else if (code < 0x800u) {
                result.push_back((char)(0xC0u | (code >> 6)));
                result.push_back((char)(0x80u | (code & 0x3Fu)));
            } else {
                result.push_back((char)(0xE0u | (code >> 12)));
                result.push_back((char)(0x80u | ((code >> 6) & 0x3Fu)));
                result.push_back((char)(0x80u | (code & 0x3Fu)));
            }
            break;
        }
        default: result.push_back(esc); break;
        }
    }
    return false;
}

void TrimPanelText(std::string* text) {
    if (!text) {
        return;
    }
    size_t start = 0;
    while (start < text->size() &&
           ((*text)[start] == ' ' || (*text)[start] == '\t' ||
            (*text)[start] == '\r' || (*text)[start] == '\n')) {
        ++start;
    }
    size_t end = text->size();
    while (end > start &&
           ((*text)[end - 1] == ' ' || (*text)[end - 1] == '\t' ||
            (*text)[end - 1] == '\r' || (*text)[end - 1] == '\n')) {
        --end;
    }
    if (start > 0 || end < text->size()) {
        *text = text->substr(start, end - start);
    }
}

void FormatWinHttpError(char* out, size_t outSize, const char* prefix,
                        DWORD code) {
    _snprintf_s(out, outSize, _TRUNCATE, "%s %lu", prefix,
                (unsigned long)code);
}

DWORD WINAPI UpdateCheckThread(LPVOID) {
    char error[192] = "";
    DWORD winError = 0;
    HINTERNET session = NULL;
    HINTERNET connection = NULL;
    HINTERNET request = NULL;
    std::string body;
    for (;;) {
        session = WinHttpOpen(L"EnslavedEnhanced",
                              WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
                              0);
        if (!session) {
            winError = GetLastError();
            FormatWinHttpError(error, sizeof(error), "WinHTTP error", winError);
            break;
        }
        WinHttpSetTimeouts(session, 6000, 6000, 8000, 8000);
        connection = WinHttpConnect(session, kUpdateApiHost,
                                    INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (!connection) {
            winError = GetLastError();
            FormatWinHttpError(error, sizeof(error), "WinHTTP error", winError);
            break;
        }
        request = WinHttpOpenRequest(
            connection, L"GET", kUpdateApiPath, NULL, WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!request) {
            winError = GetLastError();
            FormatWinHttpError(error, sizeof(error), "WinHTTP error", winError);
            break;
        }
        static const wchar_t kHeaders[] =
            L"Accept: application/vnd.github+json\r\n"
            L"User-Agent: EnslavedEnhanced\r\n"
            L"X-GitHub-Api-Version: 2022-11-28\r\n";
        if (!WinHttpSendRequest(request, kHeaders, (DWORD)-1L,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, NULL)) {
            winError = GetLastError();
            FormatWinHttpError(error, sizeof(error), "WinHTTP error", winError);
            break;
        }
        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        if (!WinHttpQueryHeaders(
                request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                WINHTTP_NO_HEADER_INDEX)) {
            winError = GetLastError();
            FormatWinHttpError(error, sizeof(error), "WinHTTP error", winError);
            break;
        }
        if (status != 200) {
            _snprintf_s(error, sizeof(error), _TRUNCATE, "HTTP %lu",
                        (unsigned long)status);
            break;
        }
        char buffer[4096];
        for (;;) {
            DWORD read = 0;
            if (!WinHttpReadData(request, buffer, sizeof(buffer), &read)) {
                winError = GetLastError();
                FormatWinHttpError(error, sizeof(error), "WinHTTP error",
                                   winError);
                break;
            }
            if (read == 0) {
                break;
            }
            body.append(buffer, read);
            if (body.size() > 262144) {
                break;
            }
        }
        if (error[0]) {
            break;
        }
        std::string tag;
        std::string url;
        if (!JsonGetString(body, "tag_name", &tag) || tag.empty()) {
            _snprintf_s(error, sizeof(error), _TRUNCATE,
                        "unexpected GitHub response");
            break;
        }
        TrimPanelText(&tag);
        if (!JsonGetString(body, "html_url", &url) || url.empty()) {
            url = kUpdateReleasesPage;
        }
        PanelVersion latest;
        PanelVersion current;
        if (!ParsePanelVersion(tag.c_str(), &latest) ||
            !ParsePanelVersion(EE_VERSION, &current)) {
            _snprintf_s(error, sizeof(error), _TRUNCATE,
                        "unrecognized version tag");
            break;
        }
        SetUpdateResult(ComparePanelVersion(latest, current) > 0
                            ? kUpdateAvailable
                            : kUpdateUpToDate,
                        tag.c_str(), url.c_str(), "");
        break;
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
    if (error[0]) {
        SetUpdateResult(kUpdateFailed, "", "", error);
    }
    return 0;
}

void StartUpdateCheck() {
    AcquireSRWLockExclusive(&g_updateLock);
    if (g_updateState == kUpdateChecking) {
        ReleaseSRWLockExclusive(&g_updateLock);
        return;
    }
    g_updateTag[0] = 0;
    g_updateUrl[0] = 0;
    g_updateError[0] = 0;
    InterlockedExchange(&g_updateState, kUpdateChecking);
    ReleaseSRWLockExclusive(&g_updateLock);
    g_updateLastLogged = -1;
    Log(EE_LEVEL_INFO, "hudgui: update check: asking GitHub for the latest release");
    HANDLE thread = CreateThread(NULL, 0, UpdateCheckThread, NULL, 0, NULL);
    if (!thread) {
        SetUpdateResult(kUpdateFailed, "", "", "could not start the worker thread");
        return;
    }
    CloseHandle(thread);
}

void LogUpdateStateIfChanged(LONG state, const char* tag, const char* url,
                             const char* error) {
    if (state == kUpdateIdle || state == kUpdateChecking ||
        state == g_updateLastLogged) {
        return;
    }
    g_updateLastLogged = state;
    if (state == kUpdateUpToDate) {
        Log(EE_LEVEL_INFO, "hudgui: update check: GitHub latest %s, running %s -> no newer release",
            tag, EE_VERSION);
    } else if (state == kUpdateAvailable) {
        Log(EE_LEVEL_INFO, "hudgui: update check: update available %s (running %s) %s",
            tag, EE_VERSION, url);
    } else if (state == kUpdateFailed) {
        Log(EE_LEVEL_WARN, "hudgui: update check failed: %s", error);
    }
}

void DrawPanelPage() {
    const float s = g_uiScale;
    SectionHeader(Tr("Panel"));
    int scale = (int)g_settings.uiScale;
    if (RowSliderInt(Tr("Panel size %"), &scale, 60, 300, "%d%%", "live")) {
        g_settings.uiScale = (unsigned)scale;
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d", scale);
        WritePrivateProfileStringA("Panel", "UiScale", text, g_iniPath.c_str());
        RecomputeUiScale();
    }
    Hint(Tr("100% = the same panel size at every resolution; the layout scales with the render height."));

    if (RowSliderFloat(Tr("Opacity"), &g_settings.opacity, 0.35f, 1.0f, "%.2f",
                       "live")) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f", g_settings.opacity);
        WritePrivateProfileStringA("Panel", "Opacity", text, g_iniPath.c_str());
    }

    bool stats = g_settings.statsAlways != 0;
    if (RowCheckbox(Tr("Stats box while closed"), &stats, "live")) {
        g_settings.statsAlways = stats ? 1 : 0;
        WritePrivateProfileStringA("Panel", "StatsAlways",
                                   g_settings.statsAlways ? "1" : "0",
                                   g_iniPath.c_str());
    }
    Hint(Tr("Top-right box: FPS and frame time, 32-bit address space, largest free block and free VRAM. "
            "It is always shown while this panel is open."));

    SectionHeader(Tr("Language"));
    {
        const char* languageItems[kUiLanguageCount + 1];
        languageItems[0] = Tr("Automatic (Windows language)");
        for (int i = 0; i < kUiLanguageCount; ++i) {
            languageItems[i + 1] = kUiLanguages[i].nativeName;
        }
        int languageIndex = 0;
        if (_stricmp(g_settings.language, "auto") != 0) {
            const int found = FindUiLanguageByCode(g_settings.language);
            if (found >= 0) {
                languageIndex = found + 1;
            }
        }
        if (RowCombo(Tr("Panel language"), &languageIndex, languageItems,
                     kUiLanguageCount + 1, "")) {
            if (languageIndex <= 0) {
                _snprintf_s(g_settings.language, sizeof(g_settings.language),
                            _TRUNCATE, "auto");
                g_panelLanguage = DetectUiLanguage();
            } else {
                _snprintf_s(g_settings.language, sizeof(g_settings.language),
                            _TRUNCATE, "%s", kUiLanguages[languageIndex - 1].code);
                g_panelLanguage = languageIndex - 1;
            }
            WritePrivateProfileStringA("Panel", "Language", g_settings.language,
                                       g_iniPath.c_str());
            Log(EE_LEVEL_INFO, "hudgui: language %s (%s, from %s)",
                kUiLanguages[g_panelLanguage].code,
                kUiLanguages[g_panelLanguage].nativeName, g_settings.language);
        }
    }
    Hint(Tr("The panel language only; the game's own text and subtitles are not changed."));

    SectionHeader(Tr("Updates"));
    {
        char versionLine[160];
        _snprintf_s(versionLine, sizeof(versionLine), _TRUNCATE,
                    Tr("Installed version: %s"), EE_VERSION);
        Hint(versionLine);
        LONG updateState = kUpdateIdle;
        char updateTag[64] = "";
        char updateUrl[512] = "";
        char updateError[192] = "";
        CopyUpdateState(&updateState, updateTag, sizeof(updateTag), updateUrl,
                        sizeof(updateUrl), updateError, sizeof(updateError));
        LogUpdateStateIfChanged(updateState, updateTag, updateUrl, updateError);
        const bool checking = updateState == kUpdateChecking;
        ImGui::BeginDisabled(checking);
        if (BlueButton(Tr("Check for updates"))) {
            StartUpdateCheck();
        }
        ImGui::EndDisabled();
        if (updateState == kUpdateChecking) {
            Notice(Tr("Checking for updates..."), kDimTextColor);
        } else if (updateState == kUpdateUpToDate) {
            char line[320];
            _snprintf_s(line, sizeof(line), _TRUNCATE,
                        Tr("No newer release found (latest on GitHub: %s)."),
                        updateTag);
            Notice(line, ImVec4(0.45f, 0.86f, 0.62f, 1.0f));
        } else if (updateState == kUpdateAvailable) {
            char line[320];
            _snprintf_s(line, sizeof(line), _TRUNCATE,
                        Tr("Update available: %s (you have v%s)."), updateTag,
                        EE_VERSION);
            Notice(line, ImVec4(0.96f, 0.82f, 0.35f, 1.0f));
            if (BlueButton(Tr("Open release page")) && updateUrl[0]) {
                ShellExecuteA(NULL, "open", updateUrl, NULL, NULL,
                              SW_SHOWNORMAL);
            }
        } else if (updateState == kUpdateFailed) {
            char line[384];
            _snprintf_s(line, sizeof(line), _TRUNCATE,
                        Tr("Could not check for updates: %s"), updateError);
            Notice(line, ImVec4(0.96f, 0.52f, 0.45f, 1.0f));
        }
        Hint(Tr("Checks GitHub for a newer release. Requires an internet connection."));
    }

    SectionHeader(Tr("Troubleshooting"));
    if (BlueButton(Tr("Open log folder")) && !g_logFolder.empty()) {
        ShellExecuteA(NULL, "open", g_logFolder.c_str(), NULL, NULL,
                      SW_SHOWNORMAL);
    }
    ImGui::SameLine(0.0f, 6.0f * s);
    if (BlueButton(Tr("Copy log path")) && !g_logPath.empty()) {
        ImGui::SetClipboardText(g_logPath.c_str());
    }
    Hint(Tr("Attach EnslavedEnhanced.log and its .previous.log."));
    Hint(Tr("F10 opens and closes this panel; Esc, B or Start closes it. "
            "Hold L3+R3 to open or close it with a gamepad."));
    Hint(Tr("Gamepad: D-pad or left stick moves, A toggles buttons or tweaks "
            "sliders, left/right adjusts, LB/RB switches page."));
    Hint(Tr("On a slider: A starts adjusting with left/right (hold LB/RB for "
            "slow/fast); A confirms, B reverts."));
}

ImVec2 g_panelPos = ImVec2(0.0f, 0.0f);
bool g_panelPosInit = false;

void DrawMainPanel() {
    const float s = g_uiScale;
    ImGuiIO& io = ImGui::GetIO();
    static int activeCategory = 0;
    const char* const categories[] = { Tr("HUD"), Tr("Display"),
                                       Tr("Visuals"), Tr("Panel") };
    const int categoryCount =
        (int)(sizeof(categories) / sizeof(categories[0]));
    const ImVec2 display = io.DisplaySize;
    float winW = 820.0f * s;
    float winH = 540.0f * s;
    const float margin = 12.0f * s;
    if (winW > display.x - margin * 2.0f) {
        winW = display.x - margin * 2.0f;
    }
    if (winH > display.y - margin * 2.0f) {
        winH = display.y - margin * 2.0f;
    }
    if (winW < 320.0f * s) {
        winW = 320.0f * s;
    }
    if (winH < 220.0f * s) {
        winH = 220.0f * s;
    }
    if (!g_panelPosInit) {
        g_panelPos = ImVec2((display.x - winW) * 0.5f, (display.y - winH) * 0.5f);
        g_panelPosInit = true;
    }
    if (g_panelPos.x < 0.0f) {
        g_panelPos.x = 0.0f;
    }
    if (g_panelPos.y < 0.0f) {
        g_panelPos.y = 0.0f;
    }
    if (g_panelPos.x + winW > display.x) {
        g_panelPos.x = display.x - winW;
    }
    if (g_panelPos.y + winH > display.y) {
        g_panelPos.y = display.y - winH;
    }

    ImGui::SetNextWindowPos(g_panelPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(winW, winH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const float opacity = g_settings.opacity;
    ImGui::PushStyleColor(ImGuiCol_WindowBg,
                          ImVec4(0.035f, 0.055f, 0.094f, opacity));
    ImGui::PushStyleColor(ImGuiCol_Border, kBorderColor);
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBringToFrontOnFocus;
    const bool open = ImGui::Begin("##enhanced_panel", NULL, flags);
    const ImVec2 wp = ImGui::GetWindowPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float titleH = 34.0f * s;
    const float barH = 32.0f * s;
    const float sideW = 190.0f * s;
    if (open) {
        const bool padNav =
            (io.ConfigFlags & ImGuiConfigFlags_NavEnableGamepad) != 0 &&
            (io.BackendFlags & ImGuiBackendFlags_HasGamepad) != 0;
        const bool canSwitchPage =
            !ImGui::IsAnyItemActive() &&
            !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId |
                                        ImGuiPopupFlags_AnyPopupLevel);
        if (padNav && canSwitchPage) {
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) {
                activeCategory = (activeCategory + categoryCount - 1) % categoryCount;
                g_focusContentFirst = true;
                g_focusShowCursor = true;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) {
                activeCategory = (activeCategory + 1) % categoryCount;
                g_focusContentFirst = true;
                g_focusShowCursor = true;
            }
        }
        const float chromeA = opacity < 0.98f ? opacity : 0.98f;
        dl->AddRectFilled(ImVec2(wp.x + 1.0f, wp.y + 1.0f),
                          ImVec2(wp.x + winW - 1.0f, wp.y + titleH),
                          Col(0.050f, 0.082f, 0.135f, chromeA));
        dl->AddLine(ImVec2(wp.x + 1.0f, wp.y + titleH),
                    ImVec2(wp.x + winW - 1.0f, wp.y + titleH),
                    Col(0.17f, 0.35f, 0.60f, 0.95f), 1.0f * s);
        dl->AddRectFilled(ImVec2(wp.x + 1.0f, wp.y + titleH + 1.0f),
                          ImVec2(wp.x + winW - 1.0f, wp.y + titleH + barH),
                          Col(0.030f, 0.050f, 0.086f, chromeA));
        dl->AddLine(ImVec2(wp.x + 1.0f, wp.y + titleH + barH),
                    ImVec2(wp.x + winW - 1.0f, wp.y + titleH + barH),
                    Col(0.17f, 0.35f, 0.60f, 0.95f), 1.0f * s);
        const float bodyY = wp.y + titleH + barH + 1.0f;
        const float bodyH = winH - titleH - barH - 3.0f;
        dl->AddRectFilled(ImVec2(wp.x + 1.0f, bodyY),
                          ImVec2(wp.x + sideW, bodyY + bodyH),
                          Col(0.025f, 0.042f, 0.074f, chromeA));
        dl->AddLine(ImVec2(wp.x + sideW, bodyY),
                    ImVec2(wp.x + sideW, bodyY + bodyH),
                    Col(0.17f, 0.35f, 0.60f, 0.95f), 1.0f * s);

        const char* title = Tr("Enslaved Enhanced Settings");
        const ImVec2 titleSize = ImGui::CalcTextSize(title);
        dl->AddText(ImVec2(wp.x + 14.0f * s,
                           wp.y + (titleH - titleSize.y) * 0.5f),
                    Col(0.90f, 0.94f, 0.99f, 1.0f), title);

        const float closeBox = 22.0f * s;
        const ImVec2 cmin(wp.x + winW - 12.0f * s - closeBox,
                          wp.y + (titleH - closeBox) * 0.5f);
        ImGui::SetCursorScreenPos(cmin);
        ImGui::PushID("##close_square");
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        const bool closeClicked =
            ImGui::InvisibleButton("##x", ImVec2(closeBox, closeBox));
        const bool closeHover = ImGui::IsItemHovered();
        ImGui::PopItemFlag();
        ImGui::PopID();
        dl->AddRectFilled(cmin, ImVec2(cmin.x + closeBox, cmin.y + closeBox),
                          closeHover ? Col(0.18f, 0.42f, 0.72f, 0.95f)
                                     : Col(0.08f, 0.17f, 0.30f, 0.80f));
        dl->AddRect(cmin, ImVec2(cmin.x + closeBox, cmin.y + closeBox),
                    Col(0.25f, 0.50f, 0.80f, 0.95f), 0.0f, 0, 1.0f * s);
        const float xpad = 6.0f * s;
        const ImU32 xcol = Col(0.90f, 0.94f, 0.99f, 1.0f);
        dl->AddLine(ImVec2(cmin.x + xpad, cmin.y + xpad),
                    ImVec2(cmin.x + closeBox - xpad, cmin.y + closeBox - xpad),
                    xcol, 1.6f * s);
        dl->AddLine(ImVec2(cmin.x + closeBox - xpad, cmin.y + xpad),
                    ImVec2(cmin.x + xpad, cmin.y + closeBox - xpad),
                    xcol, 1.6f * s);
        if (closeClicked) {
            g_open = false;
        }

        ImGui::SetCursorScreenPos(ImVec2(wp.x, wp.y));
        ImGui::PushID("##title_drag_area");
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        ImGui::InvisibleButton("##drag",
                               ImVec2(winW - closeBox - 24.0f * s, titleH));
        if (ImGui::IsItemActive() &&
            (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f)) {
            g_panelPos = ImVec2(g_panelPos.x + io.MouseDelta.x,
                                g_panelPos.y + io.MouseDelta.y);
            ImGui::SetWindowPos(g_panelPos);
        }
        ImGui::PopItemFlag();
        ImGui::PopID();

        const ImVec2 barOrigin(wp.x, wp.y + titleH);
        const float opSliderW = 120.0f * s;
        const float opSliderH = 20.0f * s;
        ImGui::SetCursorScreenPos(
            ImVec2(barOrigin.x + 14.0f * s,
                   barOrigin.y + (barH - opSliderH) * 0.5f));
        ImGui::SetNextItemWidth(opSliderW);
        ImGui::PushID("##toolbar_opacity");
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        if (ImGui::SliderFloat("##op", &g_settings.opacity, 0.35f, 1.0f,
                               "%.2f")) {
            char text[16];
            _snprintf_s(text, sizeof(text), _TRUNCATE, "%.2f",
                        g_settings.opacity);
            WritePrivateProfileStringA("Panel", "Opacity", text,
                                       g_iniPath.c_str());
        }
        ImGui::PopItemFlag();
        ImGui::PopID();
        const ImVec2 opItemMin = ImGui::GetItemRectMin();
        const ImVec2 opItemMax = ImGui::GetItemRectMax();
        dl->AddText(ImVec2(opItemMax.x + 8.0f * s,
                           opItemMin.y +
                               (opItemMax.y - opItemMin.y -
                                ImGui::GetTextLineHeight()) *
                                   0.5f),
                    Col(0.70f, 0.80f, 0.93f, 1.0f), Tr("Opacity"));

        const float closeH = 22.0f * s;
        const char* closeLabelBase = Tr("Close");
        float closeW = 60.0f * s;
        {
            const float closeTextW = ImGui::CalcTextSize(closeLabelBase).x;
            if (closeTextW + 18.0f * s > closeW) {
                closeW = closeTextW + 18.0f * s;
            }
        }
        const char* closeHint = Tr("F10 / Esc closes");
        const ImVec2 chSize = ImGui::CalcTextSize(closeHint);
        const float closeBtnX = wp.x + winW - 14.0f * s - closeW;
        dl->AddText(ImVec2(closeBtnX - 12.0f * s - chSize.x,
                           barOrigin.y + (barH - chSize.y) * 0.5f),
                    Col(0.60f, 0.71f, 0.85f, 1.0f), closeHint);
        ImGui::SetCursorScreenPos(
            ImVec2(closeBtnX, barOrigin.y + (barH - closeH) * 0.5f));
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        char closeLabel[80];
        _snprintf_s(closeLabel, sizeof(closeLabel), _TRUNCATE, "%s##top",
                    closeLabelBase);
        if (BlueButton(closeLabel, ImVec2(closeW, closeH))) {
            g_open = false;
        }
        ImGui::PopItemFlag();

        const float catH = 30.0f * s;
        const float catGap = 4.0f * s;
        float catY = bodyY + 10.0f * s;
        for (int i = 0; i < categoryCount; ++i) {
            const ImVec2 p(wp.x + 8.0f * s, catY);
            const ImVec2 sz(sideW - 16.0f * s, catH);
            ImGui::SetCursorScreenPos(p);
            ImGui::PushID(i);
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            const bool clicked = ImGui::InvisibleButton("##cat", sz);
            const bool hovered = ImGui::IsItemHovered();
            ImGui::PopItemFlag();
            ImGui::PopID();
            if (activeCategory == i) {
                dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y),
                                  Col(0.11f, 0.36f, 0.66f, 0.95f));
            } else if (hovered) {
                dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y),
                                  Col(0.08f, 0.24f, 0.44f, 0.80f));
            }
            const ImVec2 ts = ImGui::CalcTextSize(categories[i]);
            const ImU32 tc =
                activeCategory == i
                    ? Col(0.95f, 0.97f, 1.0f, 1.0f)
                    : (hovered ? Col(0.88f, 0.92f, 0.97f, 1.0f)
                               : Col(0.68f, 0.78f, 0.90f, 1.0f));
            dl->AddText(ImVec2(p.x + 12.0f * s, p.y + (catH - ts.y) * 0.5f),
                        tc, categories[i]);
            if (clicked && activeCategory != i) {
                activeCategory = i;
                g_focusContentFirst = true;
                g_focusShowCursor = false;
            }
            catY += catH + catGap;
        }

        ImGui::SetCursorScreenPos(ImVec2(wp.x + sideW + 1.0f, bodyY));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(24.0f * s, 12.0f * s));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        /* ImGui only honours WindowPadding on a borderless child when
           AlwaysUseWindowPadding is passed; without it the child forces the
           horizontal padding to zero and the page text touches the sidebar. */
        ImGui::BeginChild("##content", ImVec2(winW - sideW - 2.0f, bodyH),
                          ImGuiChildFlags_AlwaysUseWindowPadding);
        if (g_focusContentFirst) {
            g_focusContentFirst = false;
            /* Put keyboard/gamepad focus inside the page and initialise it on
               the first item. SetKeyboardFocusHere() would activate an
               inputable first item (the Panel page starts with a slider) and
               open text entry, so use a plain navigation-init request. */
            ImGuiWindow* child = ImGui::GetCurrentWindow();
            ImGui::FocusWindow(child);
            ImGui::NavInitWindow(child, true);
            if (g_focusShowCursor) {
                ImGui::SetNavCursorVisible(true);
            }
            g_focusShowCursor = false;
        }
        switch (activeCategory) {
            case 0:
                DrawHudPage();
                break;
            case 1:
                DrawDisplayPage();
                break;
            case 2:
                DrawVisualsPage();
                break;
            default:
                DrawPanelPage();
                break;
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();

        const ImVec2 br(wp.x + winW - 2.0f, wp.y + winH - 2.0f);
        const float gsz = 10.0f * s;
        dl->AddTriangleFilled(ImVec2(br.x, br.y - gsz),
                              ImVec2(br.x - gsz, br.y), br,
                              Col(0.24f, 0.56f, 0.92f, 0.95f));
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
}

void DrawPanel() {
    const bool padCancel = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
    if (g_open && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                   ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) ||
                   (padCancel && !g_hadActiveOrPopup))) {
        g_open = false;
    }
    if (g_open || g_settings.statsAlways) {
        DrawStatsBox();
    }
    if (g_open) {
        DrawMainPanel();
    }

    /* While the panel stays open the plugins pick these ini edits up on their
       own timers; Flush* is throttled to 120 ms and is a no-op when nothing
       changed. Force the last drag out when the panel closes. */
    FlushHudValues(!g_open);
    FlushDisplayValues();
    FlushVisualValues(!g_open);
}

/* Mouse messages carry window-client pixels; the overlay is laid out in
   backbuffer pixels (Present sets io.DisplaySize from the swap chain). ImGui
   1.93 turns queued Win32 events into io.MousePos inside ImGui::NewFrame, so
   writing io.MousePos in Present is overwritten. Scale the message before the
   backend queues it instead: click position, delta and drag origin then all
   stay in the same coordinate space. */
bool OverlayMouseScale(float* scaleX, float* scaleY) {
    if (!scaleX || !scaleY || g_panelWindowWidth == 0 ||
        g_panelWindowHeight == 0 || g_panelBackbufferWidth == 0 ||
        g_panelBackbufferHeight == 0) {
        return false;
    }
    *scaleX = (float)g_panelBackbufferWidth / (float)g_panelWindowWidth;
    *scaleY = (float)g_panelBackbufferHeight / (float)g_panelWindowHeight;
    return *scaleX != 1.0f || *scaleY != 1.0f;
}

void ScaleMouseLParam(LPARAM* lParam) {
    float scaleX = 1.0f, scaleY = 1.0f;
    if (!lParam || !OverlayMouseScale(&scaleX, &scaleY)) {
        return;
    }
    POINT position = { GET_X_LPARAM(*lParam), GET_Y_LPARAM(*lParam) };
    position.x = (LONG)(position.x * scaleX + 0.5f);
    position.y = (LONG)(position.y * scaleY + 0.5f);
    *lParam = MAKELPARAM(position.x, position.y);
}

LRESULT CALLBACK PanelWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_imguiReady && msg == WM_DEVICECHANGE) {
        /* Keep ImGui's gamepad availability check alive even while the panel
           is closed, so a controller connected after launch is picked up. */
        ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam);
    } else if (g_open && g_imguiReady) {
        if (msg == WM_MOUSEMOVE) {
            ScaleMouseLParam(&lParam);
        }
        if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
            return 1;
        }
        /* Swallow the input messages as well: the panel owns the keyboard and
           mouse while it is open, and letting these through lets the game
           navigate its menus behind it. */
        switch (msg) {
        case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
        case WM_CHAR: case WM_SYSCHAR:
        case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN:
        case WM_MBUTTONUP: case WM_MOUSEWHEEL: case WM_LBUTTONDBLCLK:
            return 0;
        default:
            break;
        }
    }
    return g_originalProc
               ? CallWindowProcW(g_originalProc, hwnd, msg, wParam, lParam)
               : DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ApplyPanelOpen(bool open) {
    if (g_open == open) {
        return;
    }
    if (!open) {
        FlushHudValues(true);   /* do not lose the last drag */
        FlushDisplayValues();
        FlushVisualValues(true);
    }
    g_open = open;
    SetCursorVisible(!open);
    Log(EE_LEVEL_INFO, "hudgui: panel %s", open ? "opened" : "closed");
    if (open) {
        LoadHudValues();
        LoadDisplayValues();
        LoadFrameValues();
        LoadVisualValues();
        g_focusContentFirst = true;
        g_focusShowCursor = true;
        /* ImGui's Win32 backend samples the cursor only until its first
           WM_MOUSEMOVE. Give it one now, scaled by the window procedure,
           so the cursor is aligned on the first frame the panel is
           visible even if the pointer has not moved yet. */
        if (g_window) {
            POINT position = { 0, 0 };
            if (GetCursorPos(&position) &&
                ScreenToClient(g_window, &position)) {
                LPARAM message = MAKELPARAM(position.x, position.y);
                ScaleMouseLParam(&message);
                ImGui_ImplWin32_WndProcHandler(g_window, WM_MOUSEMOVE,
                                               0, message);
            }
        }
    }
}

/* Draw the panel pointer directly into the back buffer after ImGui. This
   guarantees it is above the translucent panel on every backend (including
   Proton/Wine on the Steam Deck) instead of relying on the OS/software
   cursor layer. A full state block captures and restores the game's device
   state so drawing the overlay neither leaks fixed-function state nor breaks
   the game's MSAA/render settings. */
void DrawPanelCursor(IDirect3DDevice9* device, const ImVec2& pos, float scale) {
    if (!device) {
        return;
    }
    IDirect3DStateBlock9* block = NULL;
    if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &block)) || !block) {
        return;
    }
    if (FAILED(block->Capture())) {
        block->Release();
        return;
    }
    struct CursorVertex {
        float x, y, z, rhw;
        D3DCOLOR color;
    };
    /* Local arrow silhouette: a head triangle plus a small tail quad. */
    static const float head[3][2] = {
        { 0.0f, 0.0f }, { 0.0f, 16.0f }, { 10.5f, 10.8f }
    };
    static const float tail[4][2] = {
        { 3.8f, 11.4f }, { 6.9f, 17.8f }, { 9.8f, 16.6f }, { 6.7f, 10.3f }
    };
    const ImGuiIO& io = ImGui::GetIO();
    D3DVIEWPORT9 vp;
    vp.X = 0;
    vp.Y = 0;
    vp.Width = (DWORD)(io.DisplaySize.x > 1.0f ? io.DisplaySize.x : 1.0f);
    vp.Height = (DWORD)(io.DisplaySize.y > 1.0f ? io.DisplaySize.y : 1.0f);
    vp.MinZ = 0.0f;
    vp.MaxZ = 1.0f;
    device->SetViewport(&vp);
    device->SetVertexShader(NULL);
    device->SetPixelShader(NULL);
    device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    device->SetTexture(0, NULL);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    device->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    device->SetRenderState(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetRenderState(D3DRS_CLIPPING, FALSE);
    device->SetRenderState(D3DRS_COLORWRITEENABLE,
                           D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
                               D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
    device->SetStreamSource(0, NULL, 0, 0);
    device->SetIndices(NULL);
    auto emit = [&](float ox, float oy, D3DCOLOR color) {
        CursorVertex v[9];
        const float baseX = pos.x - 0.5f + ox;
        const float baseY = pos.y - 0.5f + oy;
        for (int i = 0; i < 3; ++i) {
            v[i].x = baseX + head[i][0] * scale;
            v[i].y = baseY + head[i][1] * scale;
            v[i].z = 0.5f;
            v[i].rhw = 1.0f;
            v[i].color = color;
        }
        const int order[6] = { 0, 1, 2, 0, 2, 3 };
        for (int i = 0; i < 6; ++i) {
            const int k = order[i];
            v[3 + i].x = baseX + tail[k][0] * scale;
            v[3 + i].y = baseY + tail[k][1] * scale;
            v[3 + i].z = 0.5f;
            v[3 + i].rhw = 1.0f;
            v[3 + i].color = color;
        }
        device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 3, v, sizeof(CursorVertex));
    };
    emit(1.5f * scale, 1.5f * scale, D3DCOLOR_ARGB(150, 0, 0, 0));
    emit(0.0f, 0.0f, D3DCOLOR_ARGB(255, 248, 250, 252));
    block->Apply();
    block->Release();
}

/* ---- D3D10 panel backend ---------------------------------------------------
   The native D3D10 renderer draws through ID3D10Device and a DXGI swap chain,
   which the D3D9 ImGui backend cannot touch. This backend renders ImGui's draw
   data with precompiled SM4 shaders (hudgui_d3d10_shaders.inc; nothing is
   compiled at runtime), a dynamic vertex/index buffer, one linear-clamp
   sampler and the usual alpha blend. Every device state it changes is saved
   and restored because the engine's D3D10 RHI caches its own state between
   passes. display.asi calls EEHudGuiRender10 from its D3D10 Present detour,
   after the HUD overlay composite and before the real Present, so the panel
   always draws on top of the frame. */
#include "hudgui_d3d10_shaders.inc"

struct ImGui10Texture {
    ID3D10Texture2D* texture;
    ID3D10ShaderResourceView* srv;
};

bool g_imgui10Ready = false;
ID3D10VertexShader* g_imgui10VS = NULL;
ID3D10PixelShader* g_imgui10PS = NULL;
ID3D10InputLayout* g_imgui10IL = NULL;
ID3D10Buffer* g_imgui10VB = NULL;
UINT g_imgui10VBSize = 0;
ID3D10Buffer* g_imgui10IB = NULL;
UINT g_imgui10IBSize = 0;
ID3D10Buffer* g_imgui10CB = NULL;
ID3D10BlendState* g_imgui10Blend = NULL;
ID3D10RasterizerState* g_imgui10Raster = NULL;
ID3D10DepthStencilState* g_imgui10Depth = NULL;
ID3D10SamplerState* g_imgui10Sampler = NULL;

bool InitD3D10ImGuiRenderer(ID3D10Device* device) {
    if (!device) {
        return false;
    }
    if (FAILED(device->CreateVertexShader(kHudGuiD3D10VS,
                                          sizeof(kHudGuiD3D10VS),
                                          &g_imgui10VS))) {
        return false;
    }
    if (FAILED(device->CreatePixelShader(kHudGuiD3D10PS,
                                         sizeof(kHudGuiD3D10PS),
                                         &g_imgui10PS))) {
        return false;
    }
    const D3D10_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
          D3D10_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8,
          D3D10_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16,
          D3D10_INPUT_PER_VERTEX_DATA, 0 },
    };
    if (FAILED(device->CreateInputLayout(layout, 3, kHudGuiD3D10VS,
                                         sizeof(kHudGuiD3D10VS),
                                         &g_imgui10IL))) {
        return false;
    }
    D3D10_BUFFER_DESC cb;
    ZeroMemory(&cb, sizeof(cb));
    cb.ByteWidth = 64;
    cb.Usage = D3D10_USAGE_DEFAULT;
    cb.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateBuffer(&cb, NULL, &g_imgui10CB))) {
        return false;
    }
    D3D10_BLEND_DESC blend;
    ZeroMemory(&blend, sizeof(blend));
    blend.BlendEnable[0] = TRUE;
    blend.SrcBlend = D3D10_BLEND_SRC_ALPHA;
    blend.DestBlend = D3D10_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = D3D10_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D10_BLEND_ONE;
    blend.DestBlendAlpha = D3D10_BLEND_INV_SRC_ALPHA;
    blend.BlendOpAlpha = D3D10_BLEND_OP_ADD;
    blend.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device->CreateBlendState(&blend, &g_imgui10Blend))) {
        return false;
    }
    D3D10_RASTERIZER_DESC raster;
    ZeroMemory(&raster, sizeof(raster));
    raster.FillMode = D3D10_FILL_SOLID;
    raster.CullMode = D3D10_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.ScissorEnable = TRUE;
    if (FAILED(device->CreateRasterizerState(&raster, &g_imgui10Raster))) {
        return false;
    }
    D3D10_DEPTH_STENCIL_DESC depth;
    ZeroMemory(&depth, sizeof(depth));
    depth.DepthEnable = FALSE;
    depth.DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ZERO;
    depth.DepthFunc = D3D10_COMPARISON_ALWAYS;
    depth.StencilEnable = FALSE;
    if (FAILED(device->CreateDepthStencilState(&depth, &g_imgui10Depth))) {
        return false;
    }
    D3D10_SAMPLER_DESC sampler;
    ZeroMemory(&sampler, sizeof(sampler));
    sampler.Filter = D3D10_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D10_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressV = D3D10_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D10_COMPARISON_NEVER;
    sampler.MaxAnisotropy = 1;
    sampler.MinLOD = -FLT_MAX;
    sampler.MaxLOD = FLT_MAX;
    if (FAILED(device->CreateSamplerState(&sampler, &g_imgui10Sampler))) {
        return false;
    }
    ImGuiIO& io = ImGui::GetIO();
    io.BackendRendererName = "hudgui_d3d10";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGuiPlatformIO& platformIo = ImGui::GetPlatformIO();
    platformIo.Renderer_TextureMaxWidth = 4096;
    platformIo.Renderer_TextureMaxHeight = 4096;
    g_imgui10Ready = true;
    return true;
}

bool UploadImGui10Texture(ImTextureData* tex) {
    if (!tex || !tex->BackendUserData) {
        return false;
    }
    ImGui10Texture* wrapper = (ImGui10Texture*)tex->BackendUserData;
    D3D10_MAPPED_TEXTURE2D mapped;
    ZeroMemory(&mapped, sizeof(mapped));
    if (FAILED(wrapper->texture->Map(0, D3D10_MAP_WRITE_DISCARD, 0, &mapped))) {
        return false;
    }
    const unsigned char* src = (const unsigned char*)tex->GetPixels();
    const unsigned rowBytes = (unsigned)tex->Width * 4u;
    for (int y = 0; y < tex->Height; ++y) {
        memcpy((unsigned char*)mapped.pData + (size_t)y * mapped.RowPitch,
               src + (size_t)y * rowBytes, rowBytes);
    }
    wrapper->texture->Unmap(0);
    return true;
}

void UpdateImGui10Texture(ImTextureData* tex) {
    if (!tex || !g_device10) {
        return;
    }
    if (tex->Status == ImTextureStatus_WantCreate) {
        D3D10_TEXTURE2D_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        desc.Width = (UINT)tex->Width;
        desc.Height = (UINT)tex->Height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D10_USAGE_DYNAMIC;
        desc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
        desc.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
        ImGui10Texture* wrapper = new ImGui10Texture();
        wrapper->texture = NULL;
        wrapper->srv = NULL;
        if (FAILED(g_device10->CreateTexture2D(&desc, NULL, &wrapper->texture)) ||
            !wrapper->texture ||
            FAILED(g_device10->CreateShaderResourceView(wrapper->texture, NULL,
                                                        &wrapper->srv)) ||
            !wrapper->srv) {
            if (wrapper->texture) {
                wrapper->texture->Release();
            }
            delete wrapper;
            tex->SetStatus(ImTextureStatus_Destroyed);
            return;
        }
        tex->BackendUserData = wrapper;
        tex->SetTexID((ImTextureID)(intptr_t)wrapper->srv);
        UploadImGui10Texture(tex);
        tex->SetStatus(ImTextureStatus_OK);
    } else if (tex->Status == ImTextureStatus_WantUpdates) {
        UploadImGui10Texture(tex);
        tex->SetStatus(ImTextureStatus_OK);
    } else if (tex->Status == ImTextureStatus_WantDestroy) {
        ImGui10Texture* wrapper = (ImGui10Texture*)tex->BackendUserData;
        if (wrapper) {
            if (wrapper->srv) {
                wrapper->srv->Release();
            }
            if (wrapper->texture) {
                wrapper->texture->Release();
            }
            delete wrapper;
            tex->BackendUserData = NULL;
        }
        tex->SetTexID(ImTextureID_Invalid);
        tex->SetStatus(ImTextureStatus_Destroyed);
    }
}

bool EnsureImGui10Buffers(ImDrawData* draw_data) {
    const UINT needVtx = (UINT)(draw_data->TotalVtxCount + 5000);
    const UINT needIdx = (UINT)(draw_data->TotalIdxCount + 10000);
    if (!g_imgui10VB || g_imgui10VBSize < (UINT)draw_data->TotalVtxCount) {
        if (g_imgui10VB) {
            g_imgui10VB->Release();
            g_imgui10VB = NULL;
        }
        D3D10_BUFFER_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        desc.ByteWidth = needVtx * (UINT)sizeof(ImDrawVert);
        desc.Usage = D3D10_USAGE_DYNAMIC;
        desc.BindFlags = D3D10_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
        if (FAILED(g_device10->CreateBuffer(&desc, NULL, &g_imgui10VB))) {
            g_imgui10VB = NULL;
            return false;
        }
        g_imgui10VBSize = needVtx;
    }
    if (!g_imgui10IB || g_imgui10IBSize < (UINT)draw_data->TotalIdxCount) {
        if (g_imgui10IB) {
            g_imgui10IB->Release();
            g_imgui10IB = NULL;
        }
        D3D10_BUFFER_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        desc.ByteWidth = needIdx * (UINT)sizeof(ImDrawIdx);
        desc.Usage = D3D10_USAGE_DYNAMIC;
        desc.BindFlags = D3D10_BIND_INDEX_BUFFER;
        desc.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
        if (FAILED(g_device10->CreateBuffer(&desc, NULL, &g_imgui10IB))) {
            g_imgui10IB = NULL;
            return false;
        }
        g_imgui10IBSize = needIdx;
    }
    return true;
}

void RenderImGui10(IDXGISwapChain* swapChain, ImDrawData* draw_data) {
    if (!draw_data || !g_device10 || !g_imgui10Ready || !swapChain) {
        return;
    }
    if (draw_data->DisplaySize.x <= 0.0f || draw_data->DisplaySize.y <= 0.0f ||
        draw_data->TotalVtxCount <= 0 || draw_data->TotalIdxCount <= 0) {
        return;
    }
    if (draw_data->Textures) {
        for (ImTextureData* tex : *draw_data->Textures) {
            if (tex->Status != ImTextureStatus_OK) {
                UpdateImGui10Texture(tex);
            }
        }
    }
    if (!EnsureImGui10Buffers(draw_data)) {
        return;
    }
    ID3D10Texture2D* backBuffer = NULL;
    if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D10Texture2D),
                                    (void**)&backBuffer)) || !backBuffer) {
        return;
    }
    ID3D10RenderTargetView* rtv = NULL;
    const HRESULT rtvResult =
        g_device10->CreateRenderTargetView(backBuffer, NULL, &rtv);
    backBuffer->Release();
    if (FAILED(rtvResult) || !rtv) {
        return;
    }

    void* vbMapped = NULL;
    void* ibMapped = NULL;
    if (FAILED(g_imgui10VB->Map(D3D10_MAP_WRITE_DISCARD, 0, &vbMapped)) ||
        FAILED(g_imgui10IB->Map(D3D10_MAP_WRITE_DISCARD, 0, &ibMapped))) {
        if (vbMapped) {
            g_imgui10VB->Unmap();
        }
        rtv->Release();
        return;
    }
    ImDrawIdx* idxDst = (ImDrawIdx*)ibMapped;
    ImDrawVert* vtxDst = (ImDrawVert*)vbMapped;
    for (const ImDrawList* drawList : draw_data->CmdLists) {
        if (drawList->VtxBuffer.Size > 0) {
            memcpy(vtxDst, drawList->VtxBuffer.Data,
                   (size_t)drawList->VtxBuffer.Size * sizeof(ImDrawVert));
            vtxDst += drawList->VtxBuffer.Size;
        }
        if (drawList->IdxBuffer.Size > 0) {
            memcpy(idxDst, drawList->IdxBuffer.Data,
                   (size_t)drawList->IdxBuffer.Size * sizeof(ImDrawIdx));
            idxDst += drawList->IdxBuffer.Size;
        }
    }
    g_imgui10VB->Unmap();
    g_imgui10IB->Unmap();

    {
        const float L = draw_data->DisplayPos.x;
        const float R = draw_data->DisplayPos.x + draw_data->DisplaySize.x;
        const float T = draw_data->DisplayPos.y;
        const float B = draw_data->DisplayPos.y + draw_data->DisplaySize.y;
        const float matrix[16] = {
            2.0f / (R - L), 0.0f, 0.0f, 0.0f,
            0.0f, 2.0f / (T - B), 0.0f, 0.0f,
            0.0f, 0.0f, 0.5f, 0.0f,
            (L + R) / (L - R), (T + B) / (B - T), 0.5f, 1.0f
        };
        g_device10->UpdateSubresource(g_imgui10CB, 0, NULL, matrix, 0, 0);
    }

    /* Save every state touched below so the engine's cached D3D10 RHI state
       stays valid after the overlay draw. */
    ID3D10RenderTargetView* savedRtv[8] = { NULL };
    ID3D10DepthStencilView* savedDsv = NULL;
    g_device10->OMGetRenderTargets(8, savedRtv, &savedDsv);
    ID3D10BlendState* savedBlend = NULL;
    FLOAT savedBlendFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    UINT savedSampleMask = 0xFFFFFFFF;
    g_device10->OMGetBlendState(&savedBlend, savedBlendFactor, &savedSampleMask);
    ID3D10DepthStencilState* savedDepth = NULL;
    UINT savedStencilRef = 0;
    g_device10->OMGetDepthStencilState(&savedDepth, &savedStencilRef);
    ID3D10RasterizerState* savedRaster = NULL;
    g_device10->RSGetState(&savedRaster);
    UINT savedVpCount = 1;
    D3D10_VIEWPORT savedVp;
    ZeroMemory(&savedVp, sizeof(savedVp));
    g_device10->RSGetViewports(&savedVpCount, &savedVp);
    UINT savedScissorCount = 8;
    D3D10_RECT savedScissors[8];
    ZeroMemory(savedScissors, sizeof(savedScissors));
    g_device10->RSGetScissorRects(&savedScissorCount, savedScissors);
    ID3D10InputLayout* savedLayout = NULL;
    g_device10->IAGetInputLayout(&savedLayout);
    ID3D10Buffer* savedVb = NULL;
    UINT savedVbStride = 0;
    UINT savedVbOffset = 0;
    g_device10->IAGetVertexBuffers(0, 1, &savedVb, &savedVbStride, &savedVbOffset);
    ID3D10Buffer* savedIb = NULL;
    DXGI_FORMAT savedIbFormat = DXGI_FORMAT_UNKNOWN;
    UINT savedIbOffset = 0;
    g_device10->IAGetIndexBuffer(&savedIb, &savedIbFormat, &savedIbOffset);
    D3D10_PRIMITIVE_TOPOLOGY savedTopology = D3D10_PRIMITIVE_TOPOLOGY_UNDEFINED;
    g_device10->IAGetPrimitiveTopology(&savedTopology);
    ID3D10VertexShader* savedVs = NULL;
    g_device10->VSGetShader(&savedVs);
    ID3D10Buffer* savedVsCb = NULL;
    g_device10->VSGetConstantBuffers(0, 1, &savedVsCb);
    ID3D10GeometryShader* savedGs = NULL;
    g_device10->GSGetShader(&savedGs);
    ID3D10PixelShader* savedPs = NULL;
    g_device10->PSGetShader(&savedPs);
    ID3D10ShaderResourceView* savedSrv = NULL;
    g_device10->PSGetShaderResources(0, 1, &savedSrv);
    ID3D10SamplerState* savedSampler = NULL;
    g_device10->PSGetSamplers(0, 1, &savedSampler);
    ID3D10Buffer* savedPsCb = NULL;
    g_device10->PSGetConstantBuffers(0, 1, &savedPsCb);

    const UINT viewWidth = (UINT)(draw_data->DisplaySize.x > 1.0f ? draw_data->DisplaySize.x : 1.0f);
    const UINT viewHeight = (UINT)(draw_data->DisplaySize.y > 1.0f ? draw_data->DisplaySize.y : 1.0f);
    D3D10_VIEWPORT vp;
    vp.TopLeftX = 0;
    vp.TopLeftY = 0;
    vp.Width = viewWidth;
    vp.Height = viewHeight;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    g_device10->RSSetViewports(1, &vp);
    D3D10_RECT full = { 0, 0, (LONG)viewWidth, (LONG)viewHeight };
    g_device10->RSSetScissorRects(1, &full);
    g_device10->OMSetRenderTargets(1, &rtv, NULL);
    const FLOAT blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    g_device10->OMSetBlendState(g_imgui10Blend, blendFactor, 0xFFFFFFFF);
    g_device10->OMSetDepthStencilState(g_imgui10Depth, 0);
    g_device10->RSSetState(g_imgui10Raster);
    g_device10->IASetInputLayout(g_imgui10IL);
    const UINT stride = (UINT)sizeof(ImDrawVert);
    const UINT vertexOffset = 0;
    g_device10->IASetVertexBuffers(0, 1, &g_imgui10VB, &stride, &vertexOffset);
    g_device10->IASetIndexBuffer(g_imgui10IB,
                                 sizeof(ImDrawIdx) == 2 ? DXGI_FORMAT_R16_UINT
                                                        : DXGI_FORMAT_R32_UINT,
                                 0);
    g_device10->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_device10->VSSetShader(g_imgui10VS);
    g_device10->VSSetConstantBuffers(0, 1, &g_imgui10CB);
    g_device10->GSSetShader(NULL);
    g_device10->PSSetShader(g_imgui10PS);
    g_device10->PSSetSamplers(0, 1, &g_imgui10Sampler);
    g_device10->PSSetConstantBuffers(0, 1, &g_imgui10CB);

    const ImVec2 clipOffset = draw_data->DisplayPos;
    int globalVtxOffset = 0;
    int globalIdxOffset = 0;
    for (const ImDrawList* drawList : draw_data->CmdLists) {
        for (int i = 0; i < drawList->CmdBuffer.Size; ++i) {
            const ImDrawCmd* cmd = &drawList->CmdBuffer[i];
            if (cmd->UserCallback) {
                cmd->UserCallback(drawList, cmd);
                continue;
            }
            ImVec2 clipMin(cmd->ClipRect.x - clipOffset.x,
                           cmd->ClipRect.y - clipOffset.y);
            ImVec2 clipMax(cmd->ClipRect.z - clipOffset.x,
                           cmd->ClipRect.w - clipOffset.y);
            if (clipMax.x <= clipMin.x || clipMax.y <= clipMin.y) {
                continue;
            }
            if (clipMin.x < 0.0f) {
                clipMin.x = 0.0f;
            }
            if (clipMin.y < 0.0f) {
                clipMin.y = 0.0f;
            }
            if (clipMax.x > (float)viewWidth) {
                clipMax.x = (float)viewWidth;
            }
            if (clipMax.y > (float)viewHeight) {
                clipMax.y = (float)viewHeight;
            }
            if (clipMax.x <= clipMin.x || clipMax.y <= clipMin.y) {
                continue;
            }
            D3D10_RECT rect;
            rect.left = (LONG)clipMin.x;
            rect.top = (LONG)clipMin.y;
            rect.right = (LONG)clipMax.x;
            rect.bottom = (LONG)clipMax.y;
            g_device10->RSSetScissorRects(1, &rect);
            ID3D10ShaderResourceView* srv =
                (ID3D10ShaderResourceView*)(intptr_t)cmd->GetTexID();
            g_device10->PSSetShaderResources(0, 1, &srv);
            g_device10->DrawIndexed(cmd->ElemCount,
                                    (UINT)(cmd->IdxOffset + globalIdxOffset),
                                    (INT)(cmd->VtxOffset + globalVtxOffset));
        }
        globalIdxOffset += drawList->IdxBuffer.Size;
        globalVtxOffset += drawList->VtxBuffer.Size;
    }

    /* Restore the engine's state. */
    g_device10->OMSetRenderTargets(8, savedRtv, savedDsv);
    for (int i = 0; i < 8; ++i) {
        if (savedRtv[i]) {
            savedRtv[i]->Release();
        }
    }
    if (savedDsv) {
        savedDsv->Release();
    }
    g_device10->OMSetBlendState(savedBlend, savedBlendFactor, savedSampleMask);
    if (savedBlend) {
        savedBlend->Release();
    }
    g_device10->OMSetDepthStencilState(savedDepth, savedStencilRef);
    if (savedDepth) {
        savedDepth->Release();
    }
    g_device10->RSSetState(savedRaster);
    if (savedRaster) {
        savedRaster->Release();
    }
    if (savedVpCount == 0) {
        savedVpCount = 1;
    }
    g_device10->RSSetViewports(savedVpCount, &savedVp);
    if (savedScissorCount == 0) {
        savedScissorCount = 1;
    }
    if (savedScissorCount > 8) {
        savedScissorCount = 8;
    }
    g_device10->RSSetScissorRects(savedScissorCount, savedScissors);
    g_device10->IASetInputLayout(savedLayout);
    if (savedLayout) {
        savedLayout->Release();
    }
    if (savedVb) {
        g_device10->IASetVertexBuffers(0, 1, &savedVb, &savedVbStride,
                                       &savedVbOffset);
        savedVb->Release();
    } else {
        ID3D10Buffer* nullVb = NULL;
        g_device10->IASetVertexBuffers(0, 1, &nullVb, &savedVbStride,
                                       &savedVbOffset);
    }
    g_device10->IASetIndexBuffer(savedIb, savedIbFormat, savedIbOffset);
    if (savedIb) {
        savedIb->Release();
    }
    g_device10->IASetPrimitiveTopology(savedTopology);
    g_device10->VSSetShader(savedVs);
    if (savedVs) {
        savedVs->Release();
    }
    g_device10->VSSetConstantBuffers(0, 1, &savedVsCb);
    if (savedVsCb) {
        savedVsCb->Release();
    }
    g_device10->GSSetShader(savedGs);
    if (savedGs) {
        savedGs->Release();
    }
    g_device10->PSSetShader(savedPs);
    if (savedPs) {
        savedPs->Release();
    }
    g_device10->PSSetShaderResources(0, 1, &savedSrv);
    if (savedSrv) {
        savedSrv->Release();
    }
    g_device10->PSSetSamplers(0, 1, &savedSampler);
    if (savedSampler) {
        savedSampler->Release();
    }
    g_device10->PSSetConstantBuffers(0, 1, &savedPsCb);
    if (savedPsCb) {
        savedPsCb->Release();
    }
    rtv->Release();
}

void AddPanelCursor10(const ImVec2& pos, float scale) {
    ImDrawList* drawList = ImGui::GetForegroundDrawList();
    if (!drawList) {
        return;
    }
    static const float head[3][2] = {
        { 0.0f, 0.0f }, { 0.0f, 16.0f }, { 10.5f, 10.8f }
    };
    static const float tail[4][2] = {
        { 3.8f, 11.4f }, { 6.9f, 17.8f }, { 9.8f, 16.6f }, { 6.7f, 10.3f }
    };
    auto emit = [&](float ox, float oy, ImU32 color) {
        const float baseX = pos.x - 0.5f + ox;
        const float baseY = pos.y - 0.5f + oy;
        ImVec2 h[3];
        for (int i = 0; i < 3; ++i) {
            h[i] = ImVec2(baseX + head[i][0] * scale,
                          baseY + head[i][1] * scale);
        }
        drawList->AddTriangleFilled(h[0], h[1], h[2], color);
        ImVec2 q[4];
        for (int i = 0; i < 4; ++i) {
            q[i] = ImVec2(baseX + tail[i][0] * scale,
                          baseY + tail[i][1] * scale);
        }
        drawList->AddQuadFilled(q[0], q[1], q[2], q[3], color);
    };
    emit(1.5f * scale, 1.5f * scale, IM_COL32(0, 0, 0, 150));
    emit(0.0f, 0.0f, IM_COL32(248, 250, 252, 255));
}

void CreateImGuiContext(HWND window) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    io.IniFilename = NULL;   /* never write imgui.ini next to the game */

    /* The conflicting-ID popup is a development aid. Every control here has a
       unique label (two were both "Size %" once, which is what it caught), so
       it has nothing left to report, and a player should never see a Dear
       ImGui banner over the game. */
    io.ConfigDebugHighlightIdConflicts = false;

    ApplyBaseTheme();
    g_baseStyle = ImGui::GetStyle();

    /* The vector default is chosen explicitly. `AddFontDefault()` guesses
       between the bitmap and vector font from `13 x FontScaleMain x dpi >= 15`,
       stores that answer, and re-checks it on frame 2; anything that changes the
       DPI or the scale in between makes the two answers disagree and asserts -
       which is the dialog that appeared on boot. The explicit call is not
       tracked by that check at all, and the vector glyphs stay sharp when
       scaled, so it is the right default for a panel that is usually above
       100%. */
    ApplyUiScale(g_uiScale);
    ImGui::GetIO().Fonts->AddFontDefaultVector();
    /* The embedded vector font covers ASCII; merge the Windows UI font as a
       fallback so accented characters in the panel translations render. */
    {
        char winDir[MAX_PATH] = { 0 };
        const UINT winLen = GetWindowsDirectoryA(winDir, MAX_PATH);
        if (winLen > 0 && winLen < MAX_PATH) {
            const std::string fontPath =
                std::string(winDir) + "\\Fonts\\segoeui.ttf";
            if (GetFileAttributesA(fontPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
                ImFontConfig fallback;
                fallback.MergeMode = true;
                fallback.SizePixels = 13.0f;
                ImFont* merged = io.Fonts->AddFontFromFileTTF(
                    fontPath.c_str(), 13.0f, &fallback);
                if (!merged) {
                    Log(EE_LEVEL_WARN, "hudgui: could not load the fallback "
                        "font for translated panel text");
                }
            }
        }
    }

    ImGui_ImplWin32_Init(window);
}

void InitialiseImGui(HWND window, IDirect3DDevice9* device) {
    CreateImGuiContext(window);
    g_backend = kPanelBackendDx9;
    ImGui_ImplDX9_Init(device);
    g_window = window;

    g_originalProc = (WNDPROC)SetWindowLongPtrW(window, GWLP_WNDPROC,
                                                (LONG_PTR)&PanelWndProc);
    if (!g_originalProc) {
        Log(EE_LEVEL_WARN, "hudgui: could not subclass the game window; "
                           "the panel may not receive mouse input");
    }
    g_imguiReady = true;
    LoadHudValues();
    Log(EE_LEVEL_INFO, "hudgui: panel ready on window %08X (toggle key %02X, "
        "scale %u%%), editing %s", (unsigned)(uintptr_t)window,
        g_settings.toggleKey, g_settings.uiScale, g_hudIniPath.c_str());
}

void InitialiseImGui10(HWND window, ID3D10Device* device) {
    CreateImGuiContext(window);
    g_backend = kPanelBackendDx10;
    const bool rendererReady = InitD3D10ImGuiRenderer(device);
    g_window = window;
    g_originalProc = (WNDPROC)SetWindowLongPtrW(window, GWLP_WNDPROC,
                                                (LONG_PTR)&PanelWndProc);
    if (!g_originalProc) {
        Log(EE_LEVEL_WARN, "hudgui: could not subclass the game window; "
                           "the panel may not receive mouse input");
    }
    g_imguiReady = rendererReady;
    if (!rendererReady) {
        Log(EE_LEVEL_WARN, "hudgui: D3D10 panel renderer could not be created; "
                           "the F10 panel is unavailable on the D3D10 path");
        return;
    }
    LoadHudValues();
    Log(EE_LEVEL_INFO, "hudgui: D3D10 panel ready on window %08X (toggle key "
        "%02X, scale %u%%), editing %s", (unsigned)(uintptr_t)window,
        g_settings.toggleKey, g_settings.uiScale, g_hudIniPath.c_str());
}

/* ---- DirectInput, so the game stops receiving input while the panel is open -- */
typedef HRESULT (STDMETHODCALLTYPE *GetDeviceStateFn)(IDirectInputDevice8A*, DWORD, LPVOID);
typedef HRESULT (STDMETHODCALLTYPE *GetDeviceDataFn)(IDirectInputDevice8A*, DWORD,
                                                     DIDEVICEOBJECTDATA*, DWORD*, DWORD);
typedef HRESULT (STDMETHODCALLTYPE *CreateInputDeviceFn)(IDirectInput8A*, REFGUID,
                                                         IDirectInputDevice8A**,
                                                         LPUNKNOWN);

GetDeviceStateFn    g_realGetDeviceState = NULL;
GetDeviceDataFn     g_realGetDeviceData = NULL;
CreateInputDeviceFn g_realCreateInputDevice = NULL;

/* Describes each device the first time the game polls it. GetDeviceInfo is not
   reliable immediately after CreateDevice, but it is by the first poll - and a
   device that is created but never polled is exactly what this is looking for. */
struct PolledDevice {
    IDirectInputDevice8A* device;
};
PolledDevice g_polled[16];
unsigned g_polledCount = 0;

/* The state buffer size identifies the device without relying on
   GetDeviceInfo: 256 = keyboard, 20 = mouse, 272 = joystick. GetCapabilities
   gives the official type when the device is initialised. */
void NoteDevicePoll(IDirectInputDevice8A* device, DWORD stateSize) {
    for (unsigned i = 0; i < g_polledCount; ++i) {
        if (g_polled[i].device == device) {
            return;
        }
    }
    if (g_polledCount >= 16) {
        return;
    }
    g_polled[g_polledCount++].device = device;

    DIDEVCAPS caps;
    ZeroMemory(&caps, sizeof(caps));
    caps.dwSize = sizeof(caps);
    if (SUCCEEDED(device->GetCapabilities(&caps))) {
        const DWORD type = GET_DIDEVICE_TYPE(caps.dwDevType);
        Log(EE_LEVEL_INFO, "hudgui: DirectInput device %08X type %u, state size "
            "%u", (unsigned)(uintptr_t)device, type, (unsigned)stateSize);
        if (type == DI8DEVTYPE_MOUSE) {
            Log(EE_LEVEL_INFO, "hudgui: the game is polling the mouse device");
        }
        return;
    }

    Log(EE_LEVEL_INFO, "hudgui: DirectInput device %08X polled, state size %u "
        "(capabilities unavailable)", (unsigned)(uintptr_t)device,
        (unsigned)stateSize);
    if (stateSize == 20) {
        Log(EE_LEVEL_INFO, "hudgui: the game is polling the mouse device");
    }
}

typedef HRESULT (WINAPI *DirectInput8CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
DirectInput8CreateFn g_realDirectInput8Create = NULL;

HRESULT STDMETHODCALLTYPE GetDeviceStateDetour(IDirectInputDevice8A* self, DWORD size,
                                               LPVOID data) {
    if (!g_realGetDeviceState) {
        return DIERR_NOTINITIALIZED;
    }
    NoteDevicePoll(self, size);
    HRESULT result = g_realGetDeviceState(self, size, data);
    if (g_open && SUCCEEDED(result) && data) {
        memset(data, 0, size);   /* nothing pressed, camera still */
    }
    return result;
}

HRESULT STDMETHODCALLTYPE GetDeviceDataDetour(IDirectInputDevice8A* self, DWORD size,
                                              DIDEVICEOBJECTDATA* data, DWORD* count,
                                              DWORD flags) {
    if (!g_realGetDeviceData) {
        return DIERR_NOTINITIALIZED;
    }
    NoteDevicePoll(self, 0);
    HRESULT result = g_realGetDeviceData(self, size, data, count, flags);
    if (g_open && SUCCEEDED(result) && count) {
        *count = 0;
    }
    return result;
}

HRESULT STDMETHODCALLTYPE CreateInputDeviceDetour(IDirectInput8A* self, REFGUID guid,
                                                  IDirectInputDevice8A** device,
                                                  LPUNKNOWN outer) {
    if (!g_realCreateInputDevice) {
        return DIERR_NOTINITIALIZED;
    }
    HRESULT result = g_realCreateInputDevice(self, guid, device, outer);
    if (SUCCEEDED(result) && device && *device) {
        void** vtable = *(void***)(*device);
        if (vtable) {
            if (!g_realGetDeviceState) {
                g_realGetDeviceState = (GetDeviceStateFn)hook::PatchVtable(
                    vtable, 9, (void*)&GetDeviceStateDetour);
            }
            if (!g_realGetDeviceData) {
                g_realGetDeviceData = (GetDeviceDataFn)hook::PatchVtable(
                    vtable, 10, (void*)&GetDeviceDataDetour);
            }
            Log(EE_LEVEL_INFO, "hudgui: DirectInput device %08X wrapped (state %p, "
                "data %p)", (unsigned)(uintptr_t)*device,
                (void*)g_realGetDeviceState, (void*)g_realGetDeviceData);
        }
    }
    return result;
}

HRESULT WINAPI DirectInput8CreateDetour(HINSTANCE instance, DWORD version, REFIID iid,
                                        LPVOID* out, LPUNKNOWN outer) {
    if (!g_realDirectInput8Create) {
        return DIERR_NOTINITIALIZED;
    }
    HRESULT result = g_realDirectInput8Create(instance, version, iid, out, outer);
    if (SUCCEEDED(result) && out && *out) {
        void** vtable = *(void***)(*out);
        if (vtable && !g_realCreateInputDevice) {
            g_realCreateInputDevice = (CreateInputDeviceFn)hook::PatchVtable(
                vtable, 3, (void*)&CreateInputDeviceDetour);
        }
    }
    return result;
}

/* ---- Direct3D ------------------------------------------------------------- */
typedef HRESULT (STDMETHODCALLTYPE *PresentFn)(IDirect3DDevice9*, const RECT*,
                                               const RECT*, HWND, const RGNDATA*);
typedef HRESULT (STDMETHODCALLTYPE *ResetFn)(IDirect3DDevice9*,
                                             D3DPRESENT_PARAMETERS*);
typedef HRESULT (STDMETHODCALLTYPE *CreateDeviceFn)(IDirect3D9*, UINT, D3DDEVTYPE,
                                                    HWND, DWORD, D3DPRESENT_PARAMETERS*,
                                                    IDirect3DDevice9**);
typedef IDirect3D9* (WINAPI *Direct3DCreate9Fn)(UINT);

PresentFn         g_realPresent = NULL;
ResetFn           g_realReset = NULL;
CreateDeviceFn    g_realCreateDevice = NULL;
Direct3DCreate9Fn g_realDirect3DCreate9 = NULL;

HRESULT STDMETHODCALLTYPE PresentDetour(IDirect3DDevice9* device, const RECT* source,
                                        const RECT* dest, HWND window,
                                        const RGNDATA* dirty);

HRESULT STDMETHODCALLTYPE ResetDetour(IDirect3DDevice9* device,
                                      D3DPRESENT_PARAMETERS* parameters) {
    if (!g_realReset) {
        return D3DERR_INVALIDCALL;
    }
    const bool imguiReady = g_imguiReady;
    if (imguiReady) {
        ImGui_ImplDX9_InvalidateDeviceObjects();
    }
    const HRESULT result = g_realReset(device, parameters);
    if (imguiReady && SUCCEEDED(result)) {
        ImGui_ImplDX9_CreateDeviceObjects();
    }
    Log(SUCCEEDED(result) ? EE_LEVEL_INFO : EE_LEVEL_WARN,
        "hudgui: Reset -> 0x%08X; overlay device objects rebuilt",
        (unsigned)result);
    return result;
}

HRESULT STDMETHODCALLTYPE CreateDeviceDetour(IDirect3D9* self, UINT adapter,
                                             D3DDEVTYPE type, HWND window, DWORD flags,
                                             D3DPRESENT_PARAMETERS* parameters,
                                             IDirect3DDevice9** device) {
    if (!g_realCreateDevice) {
        return D3DERR_INVALIDCALL;
    }
    const HRESULT result = g_realCreateDevice(self, adapter, type, window, flags,
                                              parameters, device);
    if (SUCCEEDED(result) && device && *device && !g_realPresent) {
        void** vtable = *(void***)(*device);
        if (vtable) {
            g_realPresent = (PresentFn)hook::PatchVtable(vtable, 17,
                                                         (void*)&PresentDetour);
            if (g_realPresent) {
                g_device = *device;
                Log(EE_LEVEL_INFO, "hudgui: Present hooked on device %08X",
                    (unsigned)(uintptr_t)*device);
            }
            if (!g_realReset) {
                g_realReset = (ResetFn)hook::PatchVtable(vtable, 16,
                                                         (void*)&ResetDetour);
                if (g_realReset) {
                    Log(EE_LEVEL_INFO, "hudgui: Reset hooked on device %08X",
                        (unsigned)(uintptr_t)*device);
                }
            }
        }
    }
    return result;
}

IDirect3D9* WINAPI Direct3DCreate9Detour(UINT sdkVersion) {
    if (!g_realDirect3DCreate9) {
        return NULL;
    }
    IDirect3D9* d3d = g_realDirect3DCreate9(sdkVersion);
    if (d3d) {
        void** vtable = *(void***)d3d;
        if (vtable && !g_realCreateDevice) {
            g_realCreateDevice = (CreateDeviceFn)hook::PatchVtable(
                vtable, 16, (void*)&CreateDeviceDetour);
        }
    }
    return d3d;
}

void RunPanelFrame(HWND window, IDXGISwapChain* swapChain10) {
    if (!g_settings.enabled) {
        return;
    }
    const bool dx10 = (g_backend == kPanelBackendDx10);
    if (!g_imguiReady) {
        if (dx10) {
            if (!g_dx10InitTried && g_device10 && window) {
                g_dx10InitTried = true;
                InitialiseImGui10(window, g_device10);
            }
        } else if (g_device) {
            D3DDEVICE_CREATION_PARAMETERS params;
            if (SUCCEEDED(g_device->GetCreationParameters(&params)) &&
                params.hFocusWindow) {
                InitialiseImGui(params.hFocusWindow, g_device);
            }
        }
    }

    const bool down = (GetAsyncKeyState(g_settings.toggleKey) & 0x8000) != 0;
    if (down && !g_keyWasDown) {
        ApplyPanelOpen(!g_open);
    }
    g_keyWasDown = down;

    if (!g_imguiReady) {
        return;
    }

    /* The game hides the system cursor and keeps it hidden, so a single
       ShowCursor on open is cancelled a frame later - which is why the
       pointer was invisible over the panel. A solid pointer is drawn into the
       back buffer after the panel, and the system one is pushed back down
       every frame while the panel is open so the two never appear together. */
    ImGui::GetIO().MouseDrawCursor = false;
    if (g_open) {
        while (ShowCursor(FALSE) >= 0) { }
    }

    if (!dx10) {
        ImGui_ImplDX9_NewFrame();
    }
    ImGui_ImplWin32_NewFrame();

    /* In borderless mode the window client is the monitor (for example
       2560x1440) while the backbuffer is the render resolution (for example
       3840x2160, or larger with supersampling). The Win32 backend sizes ImGui
       from the window, so size the overlay from the actual backbuffer. The
       mouse is scaled in PanelWndProc, before the backend queues it: writing
       io.MousePos here is overwritten when ImGui::NewFrame processes the
       event queue. */
    unsigned backbufferWidth = 0;
    unsigned backbufferHeight = 0;
    if (dx10) {
        if (swapChain10) {
            DXGI_SWAP_CHAIN_DESC desc;
            ZeroMemory(&desc, sizeof(desc));
            if (SUCCEEDED(swapChain10->GetDesc(&desc)) &&
                desc.BufferDesc.Width > 0 && desc.BufferDesc.Height > 0) {
                backbufferWidth = desc.BufferDesc.Width;
                backbufferHeight = desc.BufferDesc.Height;
            }
        }
    } else if (g_device) {
        IDirect3DSwapChain9* chain = NULL;
        D3DPRESENT_PARAMETERS present;
        ZeroMemory(&present, sizeof(present));
        if (SUCCEEDED(g_device->GetSwapChain(0, &chain)) && chain) {
            if (SUCCEEDED(chain->GetPresentParameters(&present)) &&
                present.BackBufferWidth > 0 && present.BackBufferHeight > 0) {
                backbufferWidth = present.BackBufferWidth;
                backbufferHeight = present.BackBufferHeight;
            }
            chain->Release();
        }
    }
    if (backbufferWidth > 0 && backbufferHeight > 0) {
        g_autoScale = (float)backbufferHeight / 1080.0f;
        RecomputeUiScale();
        ImGuiIO& io = ImGui::GetIO();
        const float windowW = io.DisplaySize.x;
        const float windowH = io.DisplaySize.y;
        g_panelWindowWidth = (unsigned)windowW;
        g_panelWindowHeight = (unsigned)windowH;
        g_panelBackbufferWidth = backbufferWidth;
        g_panelBackbufferHeight = backbufferHeight;
        if (windowW > 0.0f && windowH > 0.0f &&
            ((unsigned)windowW != backbufferWidth ||
             (unsigned)windowH != backbufferHeight)) {
            io.DisplaySize = ImVec2((float)backbufferWidth,
                                    (float)backbufferHeight);
            static bool logged = false;
            if (!logged) {
                logged = true;
                Log(EE_LEVEL_INFO, "hudgui: overlay sized to the "
                    "%ux%u backbuffer (window %gx%g)",
                    backbufferWidth, backbufferHeight, windowW, windowH);
            }
        }
    }

    UpdateFrameStats();
    if (g_open || g_settings.statsAlways) {
        UpdateSystemStats(dx10 ? NULL : g_device);
    }
    /* NewFrame processes the B/Start/Escape cancel request. Remember
       whether a widget or popup was open beforehand so B closes a
       combo/slider first and the panel only on the next press. */
    g_hadActiveOrPopup =
        ImGui::IsAnyItemActive() ||
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId |
                                   ImGuiPopupFlags_AnyPopupLevel);
    ImGui::NewFrame();

    {
        ImGuiIO& padIo = ImGui::GetIO();
        const bool padActive =
            (padIo.ConfigFlags & ImGuiConfigFlags_NavEnableGamepad) != 0 &&
            (padIo.BackendFlags & ImGuiBackendFlags_HasGamepad) != 0;
        static int lastPadActive = -1;
        const int padState = padActive ? 1 : 0;
        if (padState != lastPadActive) {
            lastPadActive = padState;
            Log(EE_LEVEL_INFO, "hudgui: gamepad %s",
                padActive ? "detected" : "not available");
        }
        const bool padCombo = padActive &&
            ImGui::IsKeyDown(ImGuiKey_GamepadL3) &&
            ImGui::IsKeyDown(ImGuiKey_GamepadR3);
        if (padCombo && !g_padToggleHeld) {
            ApplyPanelOpen(!g_open);
        }
        g_padToggleHeld = padCombo;
    }

    const bool wasOpen = g_open;
    DrawPanel();
    if (wasOpen && !g_open) {
        /* Closed with the title-bar X, not the F10 key: flush and put
           the system cursor back. */
        FlushHudValues(true);
        FlushDisplayValues();
        FlushVisualValues(true);
        SetCursorVisible(true);
    }
    if (dx10) {
        if (g_open) {
            ImGuiIO& io = ImGui::GetIO();
            const ImVec2 mp = io.MousePos;
            if (mp.x > -100000.0f && mp.y > -100000.0f &&
                mp.x < io.DisplaySize.x + 64.0f &&
                mp.y < io.DisplaySize.y + 64.0f) {
                AddPanelCursor10(mp, g_uiScale > 1.0f ? g_uiScale : 1.0f);
            }
        }
    }
    ImGui::Render();

    if (dx10) {
        RenderImGui10(swapChain10, ImGui::GetDrawData());
    } else if (g_device) {
        g_device->SetVertexDeclaration(NULL);
        g_device->SetPixelShader(NULL);
        ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
        if (g_open) {
            ImGuiIO& io = ImGui::GetIO();
            const ImVec2 mp = io.MousePos;
            if (mp.x > -100000.0f && mp.y > -100000.0f &&
                mp.x < io.DisplaySize.x + 64.0f &&
                mp.y < io.DisplaySize.y + 64.0f) {
                DrawPanelCursor(g_device, mp,
                                g_uiScale > 1.0f ? g_uiScale : 1.0f);
            }
        }
    }
}

HRESULT STDMETHODCALLTYPE PresentDetour(IDirect3DDevice9* device, const RECT* source,
                                        const RECT* dest, HWND window,
                                        const RGNDATA* dirty) {
    if (g_settings.enabled && device) {
        g_device = device;
        RunPanelFrame(window, NULL);
    }
    if (!g_realPresent) {
        return D3DERR_INVALIDCALL;
    }
    return g_realPresent(device, source, dest, window, dirty);
}

/* ---- Direct3D 10 path ------------------------------------------------------
   Only installed when the game is actually going to run its D3D10 renderer
   (-d3d10 or AllowD3D10=True), so a D3D9 run never loads d3d10.dll or dxgi.dll
   or installs these hooks. display.asi composites its HUD overlay and then
   calls EEHudGuiRender10 from its own D3D10 Present detour. */
typedef HRESULT (WINAPI *D3D10CreateDevicePanelFn)(
    IDXGIAdapter*, D3D10_DRIVER_TYPE, HMODULE, UINT, UINT, ID3D10Device**);
typedef HRESULT (WINAPI *CreateDXGIFactoryPanelFn)(REFIID, void**);
typedef HRESULT (STDMETHODCALLTYPE *CreateSwapChainPanelFn)(
    IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);

D3D10CreateDevicePanelFn g_realD3D10CreateDevice = NULL;
CreateDXGIFactoryPanelFn g_realCreateDXGIFactory10 = NULL;
CreateSwapChainPanelFn g_realCreateSwapChain10 = NULL;

HRESULT WINAPI D3D10CreateDevicePanelDetour(IDXGIAdapter* adapter,
                                            D3D10_DRIVER_TYPE driverType,
                                            HMODULE software, UINT flags,
                                            UINT sdkVersion,
                                            ID3D10Device** device) {
    if (!g_realD3D10CreateDevice) {
        return E_FAIL;
    }
    const HRESULT result = g_realD3D10CreateDevice(adapter, driverType,
                                                   software, flags, sdkVersion,
                                                   device);
    if (SUCCEEDED(result) && device && *device) {
        /* The game creates and releases a probe device first; remember the
           latest one, and prefer the device passed to CreateSwapChain below
           when the real swap chain is created. */
        if (g_lastDevice10 != *device) {
            if (g_lastDevice10) {
                g_lastDevice10->Release();
            }
            g_lastDevice10 = *device;
            g_lastDevice10->AddRef();
        }
    }
    return result;
}

HRESULT STDMETHODCALLTYPE CreateSwapChainPanelDetour(
    IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc,
    IDXGISwapChain** swapChain) {
    if (!g_realCreateSwapChain10) {
        return DXGI_ERROR_INVALID_CALL;
    }
    const HRESULT result = g_realCreateSwapChain10(factory, device, desc,
                                                    swapChain);
    if (SUCCEEDED(result) && swapChain && *swapChain) {
        if (g_swapChain10 != *swapChain) {
            if (g_swapChain10) {
                g_swapChain10->Release();
            }
            g_swapChain10 = *swapChain;
            g_swapChain10->AddRef();
        }
        /* The IUnknown* DXGI receives in CreateSwapChain is not the
           ID3D10Device pointer the game calls (under ReShade it is the inner
           device pointer, 0x10 before the wrapper). Draw through the device
           returned by D3D10CreateDevice, which is the one the engine and
           display.asi use. */
        ID3D10Device* activeDevice = g_lastDevice10;
        if (!activeDevice) {
            activeDevice = (ID3D10Device*)device;
        }
        if (activeDevice && g_device10 != activeDevice) {
            if (g_device10) {
                g_device10->Release();
            }
            g_device10 = activeDevice;
            g_device10->AddRef();
        }
        g_backend = kPanelBackendDx10;
        if (desc && desc->OutputWindow) {
            g_d3d10PanelWindow = desc->OutputWindow;
        }
        static bool logged = false;
        if (!logged) {
            logged = true;
            Log(EE_LEVEL_INFO, "hudgui: D3D10 swap chain %08X %ux%u %s "
                "(device %08X, window %08X); the panel renders from display's "
                "D3D10 Present", (unsigned)(uintptr_t)*swapChain,
                desc ? desc->BufferDesc.Width : 0u,
                desc ? desc->BufferDesc.Height : 0u,
                (desc && desc->Windowed) ? "windowed" : "fullscreen",
                (unsigned)(uintptr_t)activeDevice,
                (unsigned)(uintptr_t)g_d3d10PanelWindow);
        }
    }
    return result;
}

HRESULT WINAPI CreateDXGIFactoryPanelDetour(REFIID riid, void** factory) {
    if (!g_realCreateDXGIFactory10) {
        return E_FAIL;
    }
    const HRESULT result = g_realCreateDXGIFactory10(riid, factory);
    if (SUCCEEDED(result) && factory && *factory) {
        void** vtable = *(void***)*factory;
        if (vtable && vtable[10] != (void*)&CreateSwapChainPanelDetour) {
            void* previous = hook::PatchVtable(
                vtable, 10, (void*)&CreateSwapChainPanelDetour);
            if (previous) {
                g_realCreateSwapChain10 = (CreateSwapChainPanelFn)previous;
                Log(EE_LEVEL_INFO, "hudgui: DXGI CreateSwapChain hooked for the "
                    "D3D10 panel");
            }
        }
    }
    return result;
}

bool CommandLineMentionsD3D10Panel() {
    const char* commandLine = GetCommandLineA();
    if (!commandLine) {
        return false;
    }
    for (const char* p = commandLine; *p; ++p) {
        if (_strnicmp(p, "d3d10", 5) == 0) {
            return true;
        }
    }
    return false;
}

bool WantsD3D10Panel() {
    if (CommandLineMentionsD3D10Panel()) {
        return true;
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

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    const std::string directory = ModuleDirectory();
    g_iniPath = directory.empty() ? std::string() : directory + "\\hudgui.ini";
    g_hudIniPath = directory.empty() ? std::string() : directory + "\\hudscale.ini";
    g_displayIniPath = directory.empty() ? std::string() : directory + "\\display.ini";
    g_visualsIniPath = directory.empty() ? std::string() : directory + "\\visuals.ini";
    g_framecapIniPath = directory.empty() ? std::string() : directory + "\\framecap.ini";
    if (!directory.empty()) {
        const size_t slash = directory.find_last_of("\\/");
        g_logFolder = (slash == std::string::npos) ? directory
                                                   : directory.substr(0, slash);
        g_logPath = g_logFolder + "\\EnslavedEnhanced.log";
    }
    LoadFrameValues();
    LoadVisualValues();
    WriteDefaultIniIfMissing(g_iniPath);
    LoadSettings(g_iniPath);

    if (!g_settings.enabled) {
        Log(EE_LEVEL_INFO, "hudgui: disabled in hudgui.ini");
        return 1;
    }

    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);

    g_realSetCursorPos = (SetCursorPosFn)hook::PatchIat(
        mainModule, "user32.dll", "SetCursorPos", (void*)&SetCursorPosDetour);
    g_realClipCursor = (ClipCursorFn)hook::PatchIat(
        mainModule, "user32.dll", "ClipCursor", (void*)&ClipCursorDetour);
    if (!g_realSetCursorPos || !g_realClipCursor) {
        Log(EE_LEVEL_WARN, "hudgui: could not intercept the game's cursor "
            "warp/clip imports");
    }

    g_realDirectInput8Create = (DirectInput8CreateFn)hook::PatchIat(
        mainModule, "dinput8.dll", "DirectInput8Create",
        (void*)&DirectInput8CreateDetour);
    if (!g_realDirectInput8Create) {
        Log(EE_LEVEL_WARN, "hudgui: DirectInput8Create is not in the import table "
            "- the game will keep reading input while the panel is open");
    }

    /* XInput is imported by ordinal from XINPUT1_3.dll (2 = XInputGetState).
       Block it for the game while the panel is open; ImGui has its own
       xinput1_4 handle and keeps reading the real controller. */
    g_realXInputGetState = (XInputGetStateFn)hook::PatchIatOrdinal(
        mainModule, "XINPUT1_3.dll", 2, (void*)&XInputGetStateDetour);
    if (!g_realXInputGetState) {
        Log(EE_LEVEL_WARN, "hudgui: XInputGetState is not in the import table "
            "- the game will keep reading the gamepad while the panel is open");
    }

    if (WantsD3D10Panel()) {
        void* previousFactory = hook::PatchDelayIat(
            mainModule, "dxgi.dll", "CreateDXGIFactory",
            (void*)&CreateDXGIFactoryPanelDetour);
        void* previousDevice = hook::PatchDelayIat(
            mainModule, "d3d10.dll", "D3D10CreateDevice",
            (void*)&D3D10CreateDevicePanelDetour);
        g_realCreateDXGIFactory10 = (CreateDXGIFactoryPanelFn)previousFactory;
        g_realD3D10CreateDevice = (D3D10CreateDevicePanelFn)previousDevice;
        if (!g_realCreateDXGIFactory10) {
            HMODULE dxgi = GetModuleHandleA("dxgi.dll");
            if (!dxgi) {
                dxgi = LoadLibraryA("dxgi.dll");
            }
            g_realCreateDXGIFactory10 = (CreateDXGIFactoryPanelFn)(dxgi
                ? GetProcAddress(dxgi, "CreateDXGIFactory") : NULL);
        }
        if (!g_realD3D10CreateDevice) {
            HMODULE d3d10 = GetModuleHandleA("d3d10.dll");
            if (!d3d10) {
                d3d10 = LoadLibraryA("d3d10.dll");
            }
            g_realD3D10CreateDevice = (D3D10CreateDevicePanelFn)(d3d10
                ? GetProcAddress(d3d10, "D3D10CreateDevice") : NULL);
        }
        if (!g_realCreateDXGIFactory10 || !g_realD3D10CreateDevice) {
            Log(EE_LEVEL_ERROR, "hudgui: D3D10 or DXGI entry points not found "
                "- no panel on the D3D10 path");
            return 0;
        }
        Log(EE_LEVEL_INFO, "hudgui: D3D10 panel armed (AllowD3D10 / -d3d10); "
            "panel enabled, toggle key %02X, scale %u%%, editing %s",
            g_settings.toggleKey, g_settings.uiScale, g_hudIniPath.c_str());
        return 1;
    }

    g_realDirect3DCreate9 = (Direct3DCreate9Fn)hook::PatchIat(
        mainModule, "d3d9.dll", "Direct3DCreate9", (void*)&Direct3DCreate9Detour);
    if (!g_realDirect3DCreate9) {
        Log(EE_LEVEL_ERROR, "hudgui: Direct3DCreate9 is not in the import table "
            "- no panel");
        return 0;
    }

    Log(EE_LEVEL_INFO, "hudgui: panel enabled (v%s), toggle key %02X, scale %u%%, "
        "language %s (%s, setting %s), updating %s", EE_VERSION,
        g_settings.toggleKey, g_settings.uiScale,
        kUiLanguages[g_panelLanguage].code, kUiLanguages[g_panelLanguage].nativeName,
        g_settings.language, g_hudIniPath.c_str());
    return 1;
}

/* Called by display.asi from its D3D10 swap-chain Present detour, after the
   HUD overlay composite and before the real Present. */
extern "C" __declspec(dllexport) void __cdecl EEHudGuiRender10(
    IDXGISwapChain* swapChain) {
    if (g_settings.enabled && g_backend == kPanelBackendDx10 && swapChain) {
        RunPanelFrame(g_d3d10PanelWindow, swapChain);
    }
}
