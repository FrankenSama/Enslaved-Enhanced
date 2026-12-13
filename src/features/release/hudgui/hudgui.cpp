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
#include <d3d9.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <string>

#include "imgui.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"

#include "core/hook.h"
#include "include/eeloader_api.h"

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

typedef int (__cdecl *SubtitleFontGetFn)(void);
typedef int (__cdecl *SubtitleFontSetFn)(int);
SubtitleFontGetFn g_subtitleFontGet = NULL;
SubtitleFontSetFn g_subtitleFontSet = NULL;

typedef int (__cdecl *HideUiGetFn)(void);
typedef void (__cdecl *HideUiSetFn)(int);
HideUiGetFn g_hideUiGet = NULL;
HideUiSetFn g_hideUiSet = NULL;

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
    g_hideUiGet = (HideUiGetFn)GetProcAddress(hud, "EEGetHideUi");
    g_hideUiSet = (HideUiSetFn)GetProcAddress(hud, "EESetHideUi");
}

struct PanelSettings {
    bool     enabled;
    int      toggleKey;
    unsigned uiScale;      /* percent */
};

PanelSettings g_settings = { true, VK_F10, 100 };

const char* kDefaultIni =
    "; Enslaved Enhanced - in-game settings panel\r\n"
    "; Draws a window over the game and edits the plugin inis while it runs.\r\n"
    "[Panel]\r\n"
    "; Master switch: 0 turns the panel off completely.\r\n"
    "Enabled=1\r\n"
    "; Panel size in percent; raise it on a large screen.\r\n"
    "UiScale=100\r\n"
    "; Virtual-key code that opens the panel; 0x79 is F10.\r\n"
    "ToggleKey=0x79\r\n";

float g_uiScale = 1.0f;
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
    g_settings.toggleKey = GetPrivateProfileIntA("Panel", "ToggleKey", VK_F10, ini);
    if (g_settings.toggleKey <= 0 || g_settings.toggleKey > 0xFF) {
        g_settings.toggleKey = VK_F10;
    }
    g_settings.uiScale = (unsigned)GetPrivateProfileIntA("Panel", "UiScale", 100, ini);
    if (g_settings.uiScale < 60) g_settings.uiScale = 60;
    if (g_settings.uiScale > 300) g_settings.uiScale = 300;
    g_uiScale = (float)g_settings.uiScale / 100.0f;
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
    int contactEnabled;
    float contactStrength;
    float contactBias;
    float contactThickness;
    int contactDebug;
    int bloomEnabled;
    float bloomThreshold;
    float bloomKnee;
    float bloomKaris;
    float bloomStrength;
    int motionEnabled;
    float motionStrength;
    float motionDepth;
    int motionForceStatic;
    int motionDebug;
    float motionShutterAngle;
    int motionHighQuality;
    float motionJitter;
    float motionMaxBlur;
    float shadowBias;
    float shadowSlopeBias;
    int upscalerEnabled;
    int upscalerMotion;
    float mipBias;
    float sharpen;
};
VisualValues g_visualValues = { 1, 0.5f, 1.05f, 0, 100, 1, 0.35f, 3.0f, 60.0f, 0, 1,
                                1.15f, 0.8f, 1.0f, 1.0f, 1, 1.0f, 60.0f, 0, 0,
                                180.0f, 1, 1.0f, 0.02f, 0.0005f, 2.0f, 1, 1, -1.0f,
                                0.15f };
VisualValues g_visualWritten = { 1, 0.5f, 1.05f, 0, 100, 1, 0.35f, 3.0f, 60.0f, 0, 1,
                                 1.15f, 0.8f, 1.0f, 1.0f, 1, 1.0f, 60.0f, 0, 0,
                                 180.0f, 1, 1.0f, 0.02f, 0.0005f, 2.0f, 1, 1, -1.0f,
                                 0.15f };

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
    g_visualValues.renderScale = GetPrivateProfileIntA(
        "Visuals", "Supersampling", 100, g_visualsIniPath.c_str());
    g_visualValues.contactEnabled =
        GetPrivateProfileIntA("Visuals", "ContactShadows", 1,
                              g_visualsIniPath.c_str());
    GetPrivateProfileStringA("Visuals", "ContactStrength", "0.35", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.contactStrength = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "ContactBias", "3", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.contactBias = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "ContactThickness", "60", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.contactThickness = (float)atof(buffer);
    g_visualValues.contactDebug = GetPrivateProfileIntA("Visuals", "ContactDebug",
                                                        0,
                                                        g_visualsIniPath.c_str());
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
    g_visualValues.motionEnabled = GetPrivateProfileIntA(
        "Visuals", "MotionBlurQuality", 1, g_visualsIniPath.c_str());
    GetPrivateProfileStringA("Visuals", "MotionBlurStrength", "1.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.motionStrength = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "MotionBlurDepth", "60", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.motionDepth = (float)atof(buffer);
    g_visualValues.motionForceStatic = GetPrivateProfileIntA(
        "Visuals", "MotionForceCamera", 0, g_visualsIniPath.c_str());
    g_visualValues.motionDebug = GetPrivateProfileIntA(
        "Visuals", "MotionDebug", 0, g_visualsIniPath.c_str());
    GetPrivateProfileStringA("Visuals", "MotionShutterAngle", "180", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.motionShutterAngle = (float)atof(buffer);
    g_visualValues.motionHighQuality = GetPrivateProfileIntA(
        "Visuals", "MotionHighQuality", 1, g_visualsIniPath.c_str());
    GetPrivateProfileStringA("Visuals", "MotionBlurJitter", "1.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.motionJitter = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "MotionBlurMaxUV", "0.02", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.motionMaxBlur = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "ShadowBias", "0.0005", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.shadowBias = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "ShadowSlopeBias", "2.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.shadowSlopeBias = (float)atof(buffer);
    g_visualValues.upscalerEnabled =
        GetPrivateProfileIntA("Visuals", "Upscaler", 1,
                              g_visualsIniPath.c_str()) != 0 ? 1 : 0;
    g_visualValues.upscalerMotion =
        GetPrivateProfileIntA("Visuals", "UpscalerMotion", 1,
                              g_visualsIniPath.c_str()) != 0 ? 1 : 0;
    GetPrivateProfileStringA("Visuals", "MipBias", "-1.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.mipBias = (float)atof(buffer);
    GetPrivateProfileStringA("Visuals", "Sharpen", "0.15", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visualValues.sharpen = (float)atof(buffer);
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
    if (g_visualValues.contactEnabled != g_visualWritten.contactEnabled) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.contactEnabled);
        WritePrivateProfileStringA("Visuals", "ContactShadows", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.contactStrength != g_visualWritten.contactStrength) {
        WriteVisualFloat("ContactStrength", g_visualValues.contactStrength);
    }
    if (g_visualValues.contactBias != g_visualWritten.contactBias) {
        WriteVisualFloat("ContactBias", g_visualValues.contactBias);
    }
    if (g_visualValues.contactThickness != g_visualWritten.contactThickness) {
        WriteVisualFloat("ContactThickness", g_visualValues.contactThickness);
    }
    if (g_visualValues.contactDebug != g_visualWritten.contactDebug) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.contactDebug);
        WritePrivateProfileStringA("Visuals", "ContactDebug", text,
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
    if (g_visualValues.motionEnabled != g_visualWritten.motionEnabled) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.motionEnabled);
        WritePrivateProfileStringA("Visuals", "MotionBlurQuality", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.motionStrength != g_visualWritten.motionStrength) {
        WriteVisualFloat("MotionBlurStrength", g_visualValues.motionStrength);
    }
    if (g_visualValues.motionDepth != g_visualWritten.motionDepth) {
        WriteVisualFloat("MotionBlurDepth", g_visualValues.motionDepth);
    }
    if (g_visualValues.motionForceStatic != g_visualWritten.motionForceStatic) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.motionForceStatic);
        WritePrivateProfileStringA("Visuals", "MotionForceCamera", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.motionDebug != g_visualWritten.motionDebug) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.motionDebug);
        WritePrivateProfileStringA("Visuals", "MotionDebug", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.motionShutterAngle !=
        g_visualWritten.motionShutterAngle) {
        WriteVisualFloat("MotionShutterAngle",
                         g_visualValues.motionShutterAngle);
    }
    if (g_visualValues.motionHighQuality !=
        g_visualWritten.motionHighQuality) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.motionHighQuality);
        WritePrivateProfileStringA("Visuals", "MotionHighQuality", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.motionJitter != g_visualWritten.motionJitter) {
        WriteVisualFloat("MotionBlurJitter", g_visualValues.motionJitter);
    }
    if (g_visualValues.motionMaxBlur != g_visualWritten.motionMaxBlur) {
        WriteVisualFloat("MotionBlurMaxUV", g_visualValues.motionMaxBlur);
    }
    if (g_visualValues.shadowBias != g_visualWritten.shadowBias) {
        WriteVisualFloat("ShadowBias", g_visualValues.shadowBias);
    }
    if (g_visualValues.shadowSlopeBias != g_visualWritten.shadowSlopeBias) {
        WriteVisualFloat("ShadowSlopeBias", g_visualValues.shadowSlopeBias);
    }
    if (g_visualValues.upscalerEnabled != g_visualWritten.upscalerEnabled) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.upscalerEnabled);
        WritePrivateProfileStringA("Visuals", "Upscaler", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.upscalerMotion != g_visualWritten.upscalerMotion) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d",
                    g_visualValues.upscalerMotion);
        WritePrivateProfileStringA("Visuals", "UpscalerMotion", text,
                                   g_visualsIniPath.c_str());
    }
    if (g_visualValues.mipBias != g_visualWritten.mipBias) {
        WriteVisualFloat("MipBias", g_visualValues.mipBias);
    }
    if (g_visualValues.sharpen != g_visualWritten.sharpen) {
        WriteVisualFloat("Sharpen", g_visualValues.sharpen);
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
bool g_keyWasDown = false;
WNDPROC g_originalProc = NULL;
IDirect3DDevice9* g_device = NULL;
HWND g_window = NULL;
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

/* ImGui 1.92+ scales text with `style.FontScaleMain`; the font itself is added
   once at its default size. Re-adding it at a different size later trips an
   assertion inside AddFontDefault, because its font-selection heuristic depends
   on the size passed - which is exactly the crash the first version produced. */
void ApplyUiScale(float scale) {
    ImGui::GetStyle() = g_baseStyle;
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui::GetStyle().FontScaleMain = scale;
}

void SetCursorVisible(bool visible) {
    if (visible) {
        while (ShowCursor(TRUE) < 0) { }
    } else {
        ShowCursor(FALSE);
    }
}

void DrawPanel() {
    if (!g_open) {
        return;
    }

    ImGui::SetNextWindowSize(ImVec2(450 * g_uiScale, 580 * g_uiScale),
                             ImGuiCond_FirstUseEver);
    ImGui::Begin("Enslaved Enhanced - Settings", &g_open);

    if (ImGui::BeginTabBar("##settings-tabs")) {
        if (ImGui::BeginTabItem("HUD")) {
            ImGui::TextDisabled("Edits hudscale.ini; the game applies it live.");
            ImGui::Separator();

            /* The same switch as `Enabled` in hudscale.ini: 0 leaves the HUD
               exactly as the game draws it, which is the reference every other
               value is judged against. */
            bool hudOn = g_values.enabled != 0;
            if (ImGui::Checkbox("HUD fixes enabled", &hudOn)) {
                g_values.enabled = hudOn ? 1 : 0;
            }
            if (!hudOn) {
                ImGui::SameLine();
                ImGui::TextDisabled("(the game's original HUD)");
            }

            ImGui::Separator();
            bool hideHud = g_values.hideHud != 0;
            if (ImGui::Checkbox("Hide the gameplay HUD", &hideHud)) {
                g_values.hideHud = hideHud ? 1 : 0;
            }
            ImGui::TextDisabled("Health, ring, orb, prompts and reticle; menus");
            ImGui::TextDisabled("and subtitles stay visible.");

            ImGui::Separator();

            if (ImGui::CollapsingHeader("Size", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::SliderInt("Whole HUD %", &g_values.scalePercent, 50, 200);
                ImGui::TextDisabled("Applies to every element below.");
            }
            ImGui::Separator();
            if (ImGui::CollapsingHeader("Health & shield bars",
                                        ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::TextDisabled("Top-left vitals. The bars follow the HUD");
                ImGui::TextDisabled("size; these are their glyphs.");
                ImGui::SliderInt("Glyph size %", &g_values.barIconScale, 25, 200);
                ImGui::SliderInt("Glyph offset X", &g_values.barIconOffsetX, -100, 100);
                ImGui::SliderInt("Glyph offset Y", &g_values.barIconOffsetY, -100, 100);
            }
            ImGui::Separator();
            if (ImGui::CollapsingHeader("Trip's Status",
                                        ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::TextDisabled("Bottom-left condition, Decoy ring and EMP meter.");
                ImGui::SliderInt("Status size %", &g_values.tripsStatusScale, 25, 200);
                ImGui::SliderInt("Locator ring %", &g_values.overlayScale, 25, 200);
                ImGui::TextDisabled("The LB ring around Trip; 100 is authored.");
                ImGui::SliderInt("Ring offset X %", &g_values.overlayOffsetX, -25, 25);
                ImGui::SliderInt("Ring offset Y %", &g_values.overlayOffsetY, -25, 25);
                ImGui::TextDisabled("Shift in percent of the screen; 0,0 is authored.");
                ImGui::SliderInt("Command icon %", &g_values.overlayIconScale, 0, 300);
                ImGui::TextDisabled("Icons around the ring; 0 follows the ring. Capped at 300.");
                ImGui::SliderInt("Wheel offset X %", &g_values.commandOffsetX, -25, 25);
                ImGui::SliderInt("Wheel offset Y %", &g_values.commandOffsetY, -25, 25);
                ImGui::TextDisabled("Moves the command wheel icons on screen.");
            }
            ImGui::Separator();
            if (ImGui::CollapsingHeader("Orb counter",
                                        ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::TextDisabled("The counter is hidden until you pick an orb up.");
                bool debug = g_values.debugOrb != 0;
                if (ImGui::Checkbox("Hold the counter on", &debug)) {
                    g_values.debugOrb = debug ? 1 : 0;
                }
                if (debug) {
                    ImGui::SliderInt("Shown value", &g_values.debugOrbValue, 0, 9999);
                    ImGui::TextDisabled("A fixed number, so its text can be placed");
                    ImGui::TextDisabled("without waiting for a pickup.");
                }
                ImGui::SliderInt("Text X", &g_values.orbTextDX, -100, 200);
                ImGui::SliderInt("Text Y", &g_values.orbTextDY, -100, 200);
            }
            ImGui::Separator();
            if (ImGui::CollapsingHeader("HUD text",
                                        ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::SliderInt("HUD text %", &g_values.textScale, 50, 200);
                ImGui::TextDisabled("Plain Canvas text: tips, prompts, orb number.");
                ImGui::SliderInt("UI text %", &g_values.uiTextScale, 50, 300);
                ImGui::TextDisabled("UI scenes: menus, EXTRAS, tutorial tips.");
            }
            ImGui::Separator();
            if (ImGui::CollapsingHeader("Subtitles",
                                        ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::SliderInt("Text size %", &g_values.subtitleScale, 50, 300);
                ImGui::SliderInt("Centre shift", &g_values.captionDX, -300, 300);

                ResolveSubtitleFont();
                if (g_subtitleFontGet && g_subtitleFontSet) {
                    int choice = g_subtitleFontGet() == 0 ? 1 : 0;
                    const char* fonts[] = { "Game default", "Eurostile" };
                    if (ImGui::Combo("Font", &choice, fonts, 2)) {
                        if (!g_subtitleFontSet(choice == 0 ? 1 : 0)) {
                            ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.25f, 1.0f),
                                "Could not save the font choice; see the log.");
                        }
                    }
                    ImGui::TextDisabled("Applies on the next launch; the size is live.");
                } else {
                    ImGui::TextDisabled("Font choice: hudscale not ready yet.");
                }
            }

            ImGui::Separator();
            if (ImGui::Button("Reset HUD to established defaults")) {
                g_values.enabled          = 1;
                g_values.scalePercent     = 92;
                g_values.barIconScale     = 68;
                g_values.tripsStatusScale = 81;
                g_values.barIconOffsetX   = -3;
                g_values.barIconOffsetY   = -7;
                g_values.orbTextDX        = 72;
                g_values.orbTextDY        = 39;
                g_values.debugOrb         = 0;
                g_values.debugOrbValue    = 1234;
                g_values.subtitleScale    = 130;
                g_values.captionDX        = 0;
                g_values.textScale        = 100;
                g_values.uiTextScale      = 100;
                g_values.overlayScale     = 70;
                g_values.overlayOffsetX   = -12;
                g_values.overlayOffsetY   = -19;
                g_values.overlayIconScale = 300;
                g_values.commandOffsetX   = 0;
                g_values.commandOffsetY   = 0;
                g_values.hideHud          = 0;
            }
            ImGui::TextDisabled("92% HUD, bars 68/-3/-7, status 81, ring 70,");
            ImGui::TextDisabled("offset -12/-19, icon 300, UI text 100.");

            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Display")) {
            ImGui::TextDisabled("Changes are saved to display.ini and apply on");
            ImGui::TextDisabled("the next launch. Press Save before quitting.");
            ImGui::Separator();

            bool displayOn = g_displayValues.enabled != 0;
            if (ImGui::Checkbox("Manage the game's display", &displayOn)) {
                g_displayValues.enabled = displayOn ? 1 : 0;
            }
            if (!displayOn) {
                ImGui::TextDisabled("Off: the game's own display options are in charge.");
            }

            ImGui::Separator();
            bool autoResolution = g_displayValues.autoResolution != 0;
            if (ImGui::Checkbox("Match my monitor on startup", &autoResolution)) {
                g_displayValues.autoResolution = autoResolution ? 1 : 0;
            }
            ImGui::TextDisabled("Picks the 16:9 or 21:9 preset that matches the");
            ImGui::TextDisabled("primary monitor's current mode at the next launch.");

            ImGui::Separator();
            ImGui::TextDisabled("Resolution presets:");
            ImGui::TextDisabled("16:9");
            if (ImGui::Button("720p##169")) {
                g_displayValues.width = 1280;
                g_displayValues.height = 720;
                g_displayValues.autoResolution = 0;
            }
            ImGui::SameLine();
            if (ImGui::Button("1080p##169")) {
                g_displayValues.width = 1920;
                g_displayValues.height = 1080;
                g_displayValues.autoResolution = 0;
            }
            ImGui::SameLine();
            if (ImGui::Button("1440p##169")) {
                g_displayValues.width = 2560;
                g_displayValues.height = 1440;
                g_displayValues.autoResolution = 0;
            }
            ImGui::SameLine();
            if (ImGui::Button("4K##169")) {
                g_displayValues.width = 3840;
                g_displayValues.height = 2160;
                g_displayValues.autoResolution = 0;
            }
            ImGui::TextDisabled("21:9");
            if (ImGui::Button("720p##219")) {
                g_displayValues.width = 1680;
                g_displayValues.height = 720;
                g_displayValues.autoResolution = 0;
                g_values.overlayIconScale = 136;
            }
            ImGui::SameLine();
            if (ImGui::Button("1080p##219")) {
                g_displayValues.width = 2560;
                g_displayValues.height = 1080;
                g_displayValues.autoResolution = 0;
                g_values.overlayIconScale = 215;
            }
            ImGui::SameLine();
            if (ImGui::Button("1440p##219")) {
                g_displayValues.width = 3440;
                g_displayValues.height = 1440;
                g_displayValues.autoResolution = 0;
                g_values.overlayIconScale = 290;
            }
            ImGui::SameLine();
            if (ImGui::Button("1600p##219")) {
                g_displayValues.width = 3840;
                g_displayValues.height = 1600;
                g_displayValues.autoResolution = 0;
                g_values.overlayIconScale = 300;
            }
            const int oldWidth = g_displayValues.width;
            const int oldHeight = g_displayValues.height;
            ImGui::InputInt("Width", &g_displayValues.width, 0);
            ImGui::InputInt("Height", &g_displayValues.height, 0);
            if (g_displayValues.width != oldWidth ||
                g_displayValues.height != oldHeight) {
                g_displayValues.autoResolution = 0;
            }
            ImGui::TextDisabled("0 x 0 = the game's choice");

            ImGui::Separator();
            static char saveNote[160] = "";
            if (ImGui::Button("Save display settings")) {
                FlushDisplayValues();
                if (g_displayValues.autoResolution != 0) {
                    _snprintf_s(saveNote, sizeof(saveNote), _TRUNCATE,
                                "Saved. The matching monitor preset will be "
                                "chosen at the next launch.");
                } else {
                    _snprintf_s(saveNote, sizeof(saveNote), _TRUNCATE,
                                "Saved. Restart the game to apply %dx%d.",
                                g_displayValues.width, g_displayValues.height);
                }
            }
            ImGui::SameLine();
            ImGui::TextDisabled("the game reads display.ini at startup");
            if (saveNote[0]) {
                ImGui::TextWrapped("%s", saveNote);
            }
            if (g_device) {
                /* The swap chain is what the game is actually drawing into; the
                   display mode is the desktop, which is different in windowed
                   mode and used to read as if the setting had not applied. */
                IDirect3DSwapChain9* chain = NULL;
                D3DPRESENT_PARAMETERS present;
                ZeroMemory(&present, sizeof(present));
                if (SUCCEEDED(g_device->GetSwapChain(0, &chain)) && chain) {
                    if (SUCCEEDED(chain->GetPresentParameters(&present))) {
                        ImGui::Text("Now: %ux%u %s", present.BackBufferWidth,
                                    present.BackBufferHeight,
                                    present.Windowed ? "windowed" : "fullscreen");
                    }
                    chain->Release();
                }
                D3DDISPLAYMODE mode;
                ZeroMemory(&mode, sizeof(mode));
                if (SUCCEEDED(g_device->GetDisplayMode(0, &mode))) {
                    ImGui::TextDisabled("Desktop: %ux%u @%u Hz", mode.Width,
                                        mode.Height, mode.RefreshRate);
                }
            }

            ImGui::Separator();

            const char* windowModes[] = { "As the game asked", "Borderless",
                                          "Windowed", "Fullscreen" };
            int windowMode = 0;
            if (g_displayValues.fullscreen == 1) {
                windowMode = 3;
            } else if (g_displayValues.fullscreen == 0 &&
                       g_displayValues.borderless != 0) {
                windowMode = 1;
            } else if (g_displayValues.fullscreen == 0) {
                windowMode = 2;
            }
            if (ImGui::Combo("Window Mode", &windowMode, windowModes, 4)) {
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

            ImGui::Separator();
            bool vsync = g_displayValues.vsync == 1;
            if (ImGui::Checkbox("VSync", &vsync)) {
                g_displayValues.vsync = vsync ? 1 : 0;
            }
            ImGui::TextDisabled("Uses the patch's swap interval.");

            ImGui::Separator();
            ImGui::TextDisabled("Frame rate (applies immediately):");
            bool lock = g_frameLock != 0;
            if (ImGui::Checkbox("Lock frame rate", &lock)) {
                g_frameLock = lock ? 1 : 0;
                WriteFramecapKey("Cap", "LockFps", g_frameLock);
            }
            if (ImGui::SliderInt("Target FPS", &g_frameMaxFps, 30, 300)) {
                WriteFramecapKey("Cap", "MaxFps", g_frameMaxFps);
            }
            ImGui::TextDisabled("30-300 FPS. The Chapter 13 softlock guard uses 60 FPS");
            ImGui::TextDisabled("while it is armed, then returns to this setting.");

            ImGui::Separator();
            ImGui::TextDisabled("Restart the game to apply. The game's RESOLUTION");
            ImGui::TextDisabled("row stays inert while this is on.");
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Visuals")) {
            bool tonemap = g_visualValues.tonemapEnabled != 0;
            if (ImGui::Checkbox("GT7 tonemap", &tonemap)) {
                g_visualValues.tonemapEnabled = tonemap ? 1 : 0;
            }
            ImGui::SliderFloat("GT7 strength", &g_visualValues.tonemapStrength,
                               0.0f, 1.0f, "%.2f");
            ImGui::SliderFloat("Saturation", &g_visualValues.saturation, 0.8f,
                               1.4f, "%.2f");
            ImGui::TextDisabled("Live: display.asi reads visuals.ini.");

            ImGui::Separator();
            ImGui::SliderInt("Supersampling (% pixels)",
                             &g_visualValues.renderScale, 100, 400, "%d%%");
            const float linearScale =
                sqrtf((float)g_visualValues.renderScale / 100.0f);
            ImGui::TextDisabled("Renders above the window, then downsamples.");
            ImGui::TextDisabled("100%% = off. Current linear scale: %.2fx.",
                                linearScale);
            ImGui::TextDisabled("Applies on the next level load or reset.");
            const char* msaaLabels[] = { "MSAA: off", "MSAA: 2x", "MSAA: 4x",
                                         "MSAA: 8x" };
            const int msaaSamples[] = { 0, 2, 4, 8 };
            int msaaIndex = 0;
            for (int i = 0; i < 4; ++i) {
                if (msaaSamples[i] == g_visualValues.msaa) {
                    msaaIndex = i;
                }
            }
            if (ImGui::Combo("Offscreen world MSAA (experimental)", &msaaIndex,
                             msaaLabels, 4)) {
                g_visualValues.msaa = msaaSamples[msaaIndex];
            }
            ImGui::TextDisabled("Multisamples the world render target before the post chain.");
            ImGui::TextDisabled("The engine reads depth from the scene alpha, so resolving");
            ImGui::TextDisabled("MSAA shifts depth at geometric edges (AO/fog/shadows).");
            ImGui::TextDisabled("The pair is built once: enabling needs a restart; off is live.");

            ImGui::Separator();
            bool bloom = g_visualValues.bloomEnabled != 0;
            if (ImGui::Checkbox("Bloom (tighter extract)", &bloom)) {
                g_visualValues.bloomEnabled = bloom ? 1 : 0;
            }
            ImGui::TextDisabled("Locked at threshold 1.15, knee 0.80, Karis 1.0, strength 1.0.");
            ImGui::TextDisabled("16-sample gather; values in visuals.ini.");

            ImGui::Separator();
            bool motion = g_visualValues.motionEnabled != 0;
            if (ImGui::Checkbox("Motion blur (quality)", &motion)) {
                g_visualValues.motionEnabled = motion ? 1 : 0;
            }
            ImGui::TextDisabled("Locked at 180 deg, 15 taps, jitter 1.0, max UV 0.02.");
            ImGui::TextDisabled("Depth guard 60; game Motion Blur must be on.");

            ImGui::Separator();
            bool upscaler = g_visualValues.upscalerEnabled != 0;
            if (ImGui::Checkbox("DLAA (upscaler)", &upscaler)) {
                g_visualValues.upscalerEnabled = upscaler ? 1 : 0;
            }
            bool upscalerMotion = g_visualValues.upscalerMotion != 0;
            if (ImGui::Checkbox("Upscaler motion (native velocity)",
                                &upscalerMotion)) {
                g_visualValues.upscalerMotion = upscalerMotion ? 1 : 0;
            }
            ImGui::SliderFloat("Texture LOD bias", &g_visualValues.mipBias,
                               -3.0f, 1.0f, "%.2f");
            ImGui::SliderFloat("Scene sharpen", &g_visualValues.sharpen,
                               0.0f, 1.0f, "%.2f");
            ImGui::TextDisabled("Toggle DLAA live for A/B screenshots.");
            ImGui::TextDisabled("LOD bias restores scene texture detail at 1:1.");
            ImGui::TextDisabled("Sharpen: pre-DOF mask on the resolved scene colour.");
            ImGui::TextDisabled("Helper restarts on the next enabled frame.");

            ImGui::Separator();
            ImGui::TextDisabled("Specular AA: baked into the light shaders (0.50 / 64).");
            ImGui::TextDisabled("Widens the specular lobe where normals vary.");
            ImGui::TextDisabled("AA: CMAA2 via ReShade (Tier 3, post-HUD).");

            ImGui::SliderFloat("Shadow bias", &g_visualValues.shadowBias,
                               0.0f, 0.1f, "%.4f");
            ImGui::SliderFloat("Shadow slope bias",
                               &g_visualValues.shadowSlopeBias, 0.0f, 16.0f,
                               "%.1f");
            ImGui::TextDisabled("Receiver-side bias in the shadow projection.");
            ResolveSubtitleFont();
            bool hideUi = g_hideUiGet && g_hideUiGet() != 0;
            if (ImGui::Checkbox("Photo mode (hide UI while paused)", &hideUi)) {
                if (g_hideUiSet) {
                    g_hideUiSet(hideUi ? 1 : 0);
                }
            }
            ImGui::TextDisabled("Pause with Esc, then tick this to see the frozen world.");
            ImGui::TextDisabled("Contact shadows: not viable in this pass; pending light-pass work.");
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Panel")) {
            int scale = (int)g_settings.uiScale;
            if (ImGui::SliderInt("Panel scale %", &scale, 60, 300)) {
                g_settings.uiScale = (unsigned)scale;
                g_uiScale = (float)scale / 100.0f;
                ApplyUiScale(g_uiScale);
                char text[16];
                _snprintf_s(text, sizeof(text), _TRUNCATE, "%d", scale);
                WritePrivateProfileStringA("Panel", "UiScale", text, g_iniPath.c_str());
            }
            ImGui::TextDisabled("Only this overlay; it does not affect the game.");

            ImGui::Separator();
            ImGui::TextDisabled("Troubleshooting:");
            if (ImGui::Button("Open log folder") && !g_logFolder.empty()) {
                ShellExecuteA(NULL, "open", g_logFolder.c_str(), NULL, NULL,
                              SW_SHOWNORMAL);
            }
            ImGui::SameLine();
            if (ImGui::Button("Copy log path") && !g_logPath.empty()) {
                ImGui::SetClipboardText(g_logPath.c_str());
            }
            ImGui::TextDisabled("Attach EnslavedEnhanced.log and its .previous.log.");
            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
    }

    ImGui::Separator();
    ImGui::TextDisabled("F10 toggles this panel.");
    ImGui::End();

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
    if (g_open && g_imguiReady) {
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

void InitialiseImGui(HWND window, IDirect3DDevice9* device) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = NULL;   /* never write imgui.ini next to the game */

    /* The conflicting-ID popup is a development aid. Every control here has a
       unique label (two were both "Size %" once, which is what it caught), so
       it has nothing left to report, and a player should never see a Dear
       ImGui banner over the game. */
    io.ConfigDebugHighlightIdConflicts = false;

    ImGui::StyleColorsDark();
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

    ImGui_ImplWin32_Init(window);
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

HRESULT STDMETHODCALLTYPE PresentDetour(IDirect3DDevice9* device, const RECT* source,
                                        const RECT* dest, HWND window,
                                        const RGNDATA* dirty) {
    if (g_settings.enabled && device) {
        if (!g_imguiReady) {
            D3DDEVICE_CREATION_PARAMETERS params;
            if (SUCCEEDED(device->GetCreationParameters(&params)) && params.hFocusWindow) {
                InitialiseImGui(params.hFocusWindow, device);
            }
        }

        const bool down = (GetAsyncKeyState(g_settings.toggleKey) & 0x8000) != 0;
        if (down && !g_keyWasDown) {
            if (g_open) {
                FlushHudValues(true);   /* do not lose the last drag */
                FlushDisplayValues();
                FlushVisualValues(true);
            }
            g_open = !g_open;
            SetCursorVisible(!g_open);
            if (g_open) {
                LoadHudValues();
                LoadDisplayValues();
                LoadFrameValues();
                LoadVisualValues();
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
        g_keyWasDown = down;

        if (g_imguiReady) {
            /* The game hides the system cursor and keeps it hidden, so a single
               ShowCursor on open is cancelled a frame later - which is why the
               pointer was invisible over the panel. ImGui draws its own cursor
               instead, and the system one is pushed back down every frame while
               the panel is open so the two never appear together. */
            ImGui::GetIO().MouseDrawCursor = g_open;
            if (g_open) {
                while (ShowCursor(FALSE) >= 0) { }
            }

            ImGui_ImplDX9_NewFrame();
            ImGui_ImplWin32_NewFrame();

            /* In borderless mode the window client is the monitor (for example
               2560x1440) while the backbuffer is the render resolution (for
               example 3840x2160). The Win32 backend sizes ImGui from the
               window, so the DX9 renderer set a 2560x1440 viewport and the
               panel was clipped to the top-left of the 4K image. Size the
               overlay from the actual backbuffer. The mouse is scaled in
               PanelWndProc, before the backend queues it: writing io.MousePos
               here is overwritten when ImGui::NewFrame processes the event
               queue, which is what left the cursor magnetised at every render
               size except the one that needed no scaling. */
            {
                IDirect3DSwapChain9* chain = NULL;
                D3DPRESENT_PARAMETERS present;
                ZeroMemory(&present, sizeof(present));
                if (SUCCEEDED(device->GetSwapChain(0, &chain)) && chain) {
                    if (SUCCEEDED(chain->GetPresentParameters(&present)) &&
                        present.BackBufferWidth > 0 && present.BackBufferHeight > 0) {
                        ImGuiIO& io = ImGui::GetIO();
                        const float windowW = io.DisplaySize.x;
                        const float windowH = io.DisplaySize.y;
                        g_panelWindowWidth = (unsigned)windowW;
                        g_panelWindowHeight = (unsigned)windowH;
                        g_panelBackbufferWidth = present.BackBufferWidth;
                        g_panelBackbufferHeight = present.BackBufferHeight;
                        if (windowW > 0.0f && windowH > 0.0f &&
                            ((unsigned)windowW != present.BackBufferWidth ||
                             (unsigned)windowH != present.BackBufferHeight)) {
                            io.DisplaySize = ImVec2((float)present.BackBufferWidth,
                                                    (float)present.BackBufferHeight);
                            static bool logged = false;
                            if (!logged) {
                                logged = true;
                                Log(EE_LEVEL_INFO, "hudgui: overlay sized to the "
                                    "%ux%u backbuffer (window %gx%g)",
                                    present.BackBufferWidth, present.BackBufferHeight,
                                    windowW, windowH);
                            }
                        }
                    }
                    chain->Release();
                }
            }

            ImGui::NewFrame();

            if (g_open) {
                static DWORD lastMouseLog = 0;
                const DWORD now = GetTickCount();
                if (now - lastMouseLog > 1000) {
                    lastMouseLog = now;
                    ImGuiIO& io = ImGui::GetIO();
                    POINT cursor = { 0, 0 };
                    GetCursorPos(&cursor);
                    if (window) {
                        ScreenToClient(window, &cursor);
                    }
                    RECT client = { 0, 0, 0, 0 };
                    if (window) {
                        GetClientRect(window, &client);
                    }
                    Log(EE_LEVEL_INFO, "hudgui: mouse display=%gx%g "
                        "backbuffer=%ux%u window=%ldx%ld clientCursor=%ld,%ld "
                        "ioMouse=%g,%g", io.DisplaySize.x, io.DisplaySize.y,
                        g_panelBackbufferWidth, g_panelBackbufferHeight,
                        client.right - client.left, client.bottom - client.top,
                        cursor.x, cursor.y, io.MousePos.x, io.MousePos.y);
                }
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
            ImGui::Render();

            device->SetVertexDeclaration(NULL);
            device->SetPixelShader(NULL);
            ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
        }
    }

    if (!g_realPresent) {
        return D3DERR_INVALIDCALL;
    }
    return g_realPresent(device, source, dest, window, dirty);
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

    g_realDirect3DCreate9 = (Direct3DCreate9Fn)hook::PatchIat(
        mainModule, "d3d9.dll", "Direct3DCreate9", (void*)&Direct3DCreate9Detour);
    if (!g_realDirect3DCreate9) {
        Log(EE_LEVEL_ERROR, "hudgui: Direct3DCreate9 is not in the import table "
            "- no panel");
        return 0;
    }

    Log(EE_LEVEL_INFO, "hudgui: panel enabled, toggle key %02X, scale %u%%, "
        "editing %s", g_settings.toggleKey, g_settings.uiScale,
        g_hudIniPath.c_str());
    return 1;
}
