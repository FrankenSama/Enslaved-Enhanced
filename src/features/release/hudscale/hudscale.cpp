/* ---------------------------------------------------------------------------
   Enslaved Enhanced - HUD scale
   ---------------------------------------------------------------------------
   KI-008: the HUD is drawn in fixed pixels authored for 1280x720, so at any
   higher resolution it shrinks. At 2560x1440 it is half size.

   Why this is code and not an ini key (F-016, F-052, F-053, F-055)
     Three keys were tested and none can work. `m_WidgetScale` is loaded and
     then overwritten by the transition system every update; `HudCanvasScale` is
     replaced by the engine during the session; `m_Size` is replaced before the
     HUD is built, because `MonkeyHUDWidgets.ini` is regenerated five seconds
     after launch. The values the HUD actually draws from are script fields,
     cached per frame, and an ini edit only ever reaches class defaults.

   What this does (F-056, measured)
     The drawn size is `m_CachedSize = m_Size * m_WidgetScale`, and the native
     `UMKHUDWidget::UpdateTransitions` runs for every widget every frame with
     the object in ecx. After it has finished - it calls `UpdateScale`, which is
     what writes `m_WidgetScale` - this plugin multiplies the engine's own value
     by `screenHeight / 720` on each **root** widget (no parent), which is where
     a widget's scale is read from and where the script's `GetScale` starts
     multiplying down the tree.

     The engine's own 1.5 is preserved: at 1440p a widget authored at 256 px
     with a 1.5 scale currently draws 384 px, and this makes it 768 px, which is
     the same proportion it has at 720p.

   Why it is safe
     One 10-byte jump in a function that already ran to completion, on a widget
     whose pointer and fields were read live in a session (F-056). Nothing is
     written when the setting is off, when the widget has a parent, when its
     size is zero, or when no screen height is known yet. The multiplication
     cannot compound: a widget's original value is remembered and re-used on any
     frame where the engine did not rewrite the field itself.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <intrin.h>
#include <math.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <string>

#include "core/hook.h"
#include "core/pe.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;
std::string g_iniPath;

bool CanvasSize(void* canvas, unsigned* width, unsigned* height);

/* Offsets in the 0x170-byte UMKHUDWidget object (exp-021, confirmed live in
   F-056). */
const uintptr_t kOffParentWidget  = 0x50;
const uintptr_t kOffWidgetScale   = 0x78;
const uintptr_t kOffFlags         = 0x7C;
const uintptr_t kOffSizeX         = 0x80;
const uintptr_t kOffSizeY         = 0x84;
const uintptr_t kOffScreenHeight  = 0x144;

/* The two cache-valid bits in the flag dword. Cleared after a write so the
   script recomputes the size instead of returning a stale one. */
const unsigned kFlagCacheScaleGood = 0x10;
const unsigned kFlagCacheSizeGood  = 0x20;

typedef void (__fastcall *UpdateTransitionsFn)(void* self, void* edx);
UpdateTransitionsFn g_realUpdateTransitions = NULL;

/* Finds the function through the engine's own native-function table, because
   this build contains two byte-identical copies of the body and a byte pattern
   cannot tell UpdateFade's from UpdateTransitions' (see exp-022). */
const wchar_t* kTransitionsExecName = L"intUMKHUDWidgetexecUpdateTransitions";
const size_t kHookBytes = 10;   /* push ecx; push esi; mov esi,ecx; mov ecx,[abs] */

struct Settings {
    bool     enabled;
    unsigned referenceHeight;   /* the height the HUD was authored for */
    unsigned logFirst;          /* how many widget writes to describe */
    unsigned scalePercent;      /* 100 = faithful to the authored size */
    bool     logTiles;          /* diagnostic: log every HUD tile rectangle */
    bool     logTextures;       /* diagnostic: dump the texture draw arguments */
    int      barIconOffsetX;       /* whole-sheet shift, percent of the quad */
    int      barIconOffsetY;
    int      barIconScale;         /* glyph size, percent of authored */
    unsigned textScale;         /* HUD text size, percent of the HUD factor */
    unsigned tripsStatusScale;      /* Trip's Status size, percent of the factor */
    unsigned overlayScale;      /* Trip locator ring size, percent of authored */
    int      overlayOffsetX;    /* ring shift, percent of the screen width */
    int      overlayOffsetY;    /* ring shift, percent of the screen height */
    int      commandOffsetX;    /* command icons shift, percent of screen */
    int      commandOffsetY;
    unsigned overlayIconScale;  /* command icons, percent; 0 follows the ring */
    unsigned reticleScale;      /* aim reticle, percent of the HUD factor */
    unsigned uiTextScale;       /* UI-scene text, percent of the canvas factor */
    unsigned uiTextReferenceHeight; /* height the UI text is proportioned to */
    unsigned frontendTextScale; /* frontend overlay text, percent; 0 = off */
    unsigned frontendTextReferenceHeight; /* height those labels are authored for */
    unsigned infoTextScale;     /* EXTRAS info-box copy, percent; 0 = off */
    unsigned infoTextReferenceHeight; /* its own reference (720 = console) */
    unsigned subtitleScale;     /* subtitle text size, percent */
    int      captionDX;         /* caption horizontal shift, design px */
    int      orbTextDX, orbTextDY;  /* nudge for the orb counter text */
    bool     debugOrb;          /* hold the orb counter on for tuning */
    int      debugOrbValue;     /* the number it shows while held */
    bool     logBlitter;        /* diagnostic: name every text caller */
    bool     logScale;          /* diagnostic: log base adoption at a toggle */
    bool     hideHud;           /* skip the gameplay HUD draws */
    unsigned materialBrightness; /* HUD material HUDAlpha, percent (100 = game) */
};

/* Read by the naked text detour, which cannot touch the struct directly. */
extern "C" { unsigned g_hideHud = 0; }

/* Photo-mode switch: skips every canvas UI draw (HUD, menus, pause overlay) so
   a paused frame shows the frozen world and nothing else. Toggled live from the
   panel; it is not persisted because it is a temporary viewing mode. */
extern "C" { unsigned g_hideUi = 0; }

/* Defaults locked in from the owner's tuning session, 2026-11-28:
   ScalePercent 92, whole sheet, BarIconOffsetX -3, BarIconOffsetY -7,
   BarIconScale 68, Trip's Status 81, subtitles 130, orb text offset 72,39.
   The sheet is only ever drawn whole: splitting it placed the glyphs precisely
   but cut the glow against the sub-rectangle edge (F-062 to F-065). */
Settings g_settings = { true, 720, 8, 92, false, false,
                        -3, -7, 68, 100, 81, 100, 0, 0, 0, 0, 0,
                        100, 100, 720, 100, 1440, 100, 720, 130, 0, 72, 39,
                        false, 1234, false, false, false, 100 };

void Log(int level, const char* format, ...);

/* Defined with the subtitle machinery; the HUD update logs the current font
   once, so the reader needs a declaration above it. */
bool ReadSubtitleFontName(wchar_t* out, int count);

/* Defined with the subtitle machinery; used by the per-widget derived values to
   know the canvas width even before the first HUD tile is drawn. */
unsigned WindowClientWidth();
unsigned WindowClientHeight();

/* Defined with the tile funnel below; declared here because the widget
   identification captures it earlier. */
extern "C" { extern void* g_hudCanvas; extern float g_textFactor;
               extern unsigned g_textCalls[2];
               extern float g_captionDX;
               extern float g_subScale;
               extern float g_subScaleMinusOne;
               extern float g_captionCentre;
               extern float g_captionOneMinusK;
               extern unsigned g_canvasWidth;
               extern float g_uiTextFactor;
               extern unsigned g_uiTextHits;
               extern float g_uiTileFactor;
               extern unsigned g_uiTileHits;
               extern unsigned g_uiTileUiHits;
               extern float g_menuCaptureDivider;
               extern float g_menuCaptureDividerLive;
               extern float g_menuHFov;
               extern int g_menuFaceY;
               extern int g_menuFrameY;
               }
void LoadSettings(const std::string& path);
void SyncMenuCaptureDivider();
extern unsigned g_textPairCount;

/* Defined with the radial-ring material code below; the master switch calls
   this to put the original scalar values back when HUD fixes are disabled. */
void RestoreRingMasks(void* mi);
extern void* g_ringStaticMI;

/* The render canvas width, not the window client width. In borderless mode the
   window is always the monitor size while the canvas follows the render
   resolution, so using the window here shifted every caption at 720p, 1080p
   and 4K. UCanvas::SizeX is at +0x60. */
unsigned RenderCanvasWidth() {
    if (g_hudCanvas) {
        __try {
            const int width =
                *(const int*)((const unsigned char*)g_hudCanvas + 0x60);
            if (width > 0 && width < 16384) {
                return (unsigned)width;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return g_canvasWidth;
}

/* The render canvas height, for the frontend text before the first HUD update.
   UCanvas::SizeY is at +0x64 (SizeX is +0x60, above). */
unsigned RenderCanvasHeight() {
    if (g_hudCanvas) {
        __try {
            const int height =
                *(const int*)((const unsigned char*)g_hudCanvas + 0x64);
            if (height > 0 && height < 16384) {
                return (unsigned)height;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return 0;
}

/* ---- per-widget memory ---------------------------------------------------
   Enough for every HUD widget and then some. Linear search is fine: the log
   showed twenty widgets, and this runs once per widget per frame. */
const unsigned kMaxTracked = 128;
struct TrackedWidget {
    void*    self;
    float    base;      /* the engine's own value, before we touched it */
    float    written;   /* what we last wrote, so compounding is detectable */
    unsigned changes;
    unsigned lastSeen;  /* frame counter, for eviction */
    float    textOffX, textOffY;   /* MKHUD_TechOrbHUD m_TextOffsetLocation */
    bool     textOffCaptured;
    /* Command icons around the radial menu take their size from m_Size, not
       from the animated scale, so scaling the size leaves the icon's own
       open/close transition untouched. */
    float    baseSizeX, baseSizeY;
    float    writtenSizeX, writtenSizeY;
    bool     sizeCaptured;
};
TrackedWidget g_tracked[kMaxTracked];
unsigned g_trackedCount = 0;

/* The last positive screen height seen on any widget. Some widgets report 0
   before their screen info is filled in (F-056), and one rule for all of them
   keeps the first frames consistent. */
float g_lastScreenHeight = 0.0f;
/* The HUD canvas root's screen height is the render height, which is the one
   text must follow. Some widgets carry a stale m_ScreenHeight (the log showed
   600 while the canvas was 2160), so text and the orb nudge use this instead of
   the current widget's value. */
float g_hudCanvasHeight = 0.0f;

unsigned g_calls = 0;
unsigned g_writes = 0;
unsigned g_described = 0;

/* A level load creates new widget objects, so this table has to recycle or
   the whole HUD stops scaling after a few loads. The least recently used entry
   is replaced. */
unsigned g_frameCounter = 0;

TrackedWidget* FindOrAdd(void* self) {
    for (unsigned i = 0; i < g_trackedCount; ++i) {
        if (g_tracked[i].self == self) {
            return &g_tracked[i];
        }
    }
    if (g_trackedCount >= kMaxTracked) {
        unsigned oldest = 0;
        for (unsigned i = 1; i < g_trackedCount; ++i) {
            if (g_tracked[i].lastSeen < g_tracked[oldest].lastSeen) {
                oldest = i;
            }
        }
        TrackedWidget* entry = &g_tracked[oldest];
        entry->self = self;
        entry->base = 0.0f;
        entry->written = 0.0f;
        entry->changes = 0;
        entry->lastSeen = g_frameCounter;


        entry->textOffCaptured = false;
        entry->sizeCaptured = false;
        entry->baseSizeX = entry->baseSizeY = 0.0f;
        entry->writtenSizeX = entry->writtenSizeY = 0.0f;
        return entry;
    }
    TrackedWidget* entry = &g_tracked[g_trackedCount++];
    entry->self = self;
    entry->base = 0.0f;
    entry->written = 0.0f;
    entry->changes = 0;
    entry->lastSeen = g_frameCounter;
    entry->textOffCaptured = false;
    entry->sizeCaptured = false;
    entry->baseSizeX = entry->baseSizeY = 0.0f;
    entry->writtenSizeX = entry->writtenSizeY = 0.0f;
    return entry;
}

/* All field access is guarded: a widget being torn down while the frame is
   drawn is possible, and a diagnostic that crashes the game is worse than one
   that misses a frame. */
bool ReadWidget(void* self, float* scale, float* sizeX, float* sizeY,
                float* screenHeight, unsigned* parent, unsigned* flags) {
    __try {
        const unsigned char* p = (const unsigned char*)self;
        *parent       = *(const unsigned*)(p + kOffParentWidget);
        *scale        = *(const float*)(p + kOffWidgetScale);
        *flags        = *(const unsigned*)(p + kOffFlags);
        *sizeX        = *(const float*)(p + kOffSizeX);
        *sizeY        = *(const float*)(p + kOffSizeY);
        *screenHeight = *(const float*)(p + kOffScreenHeight);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool WriteScale(void* self, float scale) {
    __try {
        unsigned char* p = (unsigned char*)self;
        *(float*)(p + kOffWidgetScale) = scale;
        *(unsigned*)(p + kOffFlags) &= ~(kFlagCacheScaleGood | kFlagCacheSizeGood);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool WriteSize(void* self, float sizeX, float sizeY) {
    __try {
        unsigned char* p = (unsigned char*)self;
        *(float*)(p + kOffSizeX) = sizeX;
        *(float*)(p + kOffSizeY) = sizeY;
        *(unsigned*)(p + kOffFlags) &= ~(kFlagCacheSizeGood | kFlagCacheScaleGood);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

/* ---- the health and shield bars (exp-024) --------------------------------
   These are not drawn from the widget's size at all. `MKHUD_HealthBars.DrawBar`
   passes `HUDBarParameters.Size` straight to `Canvas.DrawMaterialTile`, and the
   parameters come from four config arrays on the object:

     +0x408 m_HealthBarValues   +0x414 m_ShieldBarValues
     +0x420 m_HealthGlowValues  +0x42C m_ShieldGlowValues

   Each array is a 12-byte TArray (Data, Num, Max) of 20-byte elements:
   Location.X +0, Location.Y +4, Size.X +8, Size.Y +0xC, Parameter +0x10.

   Only Size is scaled. Location is normalised and already resolution
   independent, and Parameter is the material's xMultiplier.

   The class is script-only and has no native vtable of its own, so it is
   identified once by its data: the widget with m_Size 256x256 whose first array
   passes a strict shape test. After that the class pointer at +0x30 identifies
   it, and the arrays are checked again before every write. */
const unsigned kOffObjectClass = 0x30;
const unsigned kBarArrayOffsets[4] = { 0x408, 0x414, 0x420, 0x42C };
const unsigned kBarStride = 20;
const unsigned kBarSizeXOffset = 8;
const unsigned kBarSizeYOffset = 12;
const unsigned kMaxBarElements = 16;

void* g_healthBarsClass = NULL;

/* The orb counter only ticks while the game considers it active, so pinning it
   from its own update is not enough when the debug hold is switched on at
   runtime. The widget and its class are remembered here and pinned from
   whichever update runs; the class is re-checked so a level change cannot
   leave a stale pointer being written. */
void* g_orbWidget = NULL;
void* g_orbClass = NULL;
bool  g_orbPinLogged = false;

/* `MKHUD_TechOrbHUD.RenderSelf` draws the background tile and then the number
   with `SetDrawColor(255,255,255, 225 * m_fFadeAlpha * HUD.GetHUDAlpha())`.
   So showing the counter is not just `m_bActive`: the widget must be enabled,
   its fade alpha must be 1, and the alphat tile needs a material. Layout from
   exp-024 section 4 (base 0x170):

     0x40 Alpha (float)      0x44 m_bEnabled    0x170 m_bActive bit 0
     0x174 m_iOldTechOrbCount      0x17C m_iCountTicksRemaining
     0x180 m_iVisualDelay    0x184 m_fFadeAlpha
     0x190 m_BackgroundSource      0x194 m_BackgroundCurrent                 */
void PinOrbWidget(void* orb, int value) {
    __try {
        unsigned char* p = (unsigned char*)orb;
        *(float*)(p + 0x40) = 1.0f;              /* Alpha */
        *(unsigned char*)(p + 0x44) = 1;         /* m_bEnabled */
        *(unsigned*)(p + 0x170) |= 1u;           /* m_bActive */
        *(int*)(p + 0x174) = value;              /* m_iOldTechOrbCount */
        *(int*)(p + 0x17C) = 0;                  /* m_iCountTicksRemaining */
        *(int*)(p + 0x180) = 0;                  /* m_iVisualDelay */
        *(float*)(p + 0x184) = 1.0f;             /* m_fFadeAlpha */
        if (*(void**)(p + 0x194) == NULL) {
            /* Until the widget has been activated the current background is
               never assigned; the source is what the game copies into it. */
            *(void**)(p + 0x194) = *(void**)(p + 0x190);
        }
        if (!g_orbPinLogged) {
            g_orbPinLogged = true;
            Log(EE_LEVEL_INFO, "hudscale: orb counter pinned on %08X (enabled, "
                "alpha, fade alpha, background %08X)",
                (unsigned)(uintptr_t)orb,
                (unsigned)(uintptr_t)*(void**)(p + 0x194));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_orbWidget = NULL;
        g_orbClass = NULL;
    }
}

/* How many times a fresh base was refused as too large a jump (see the base
   adoption in UpdateTransitionsDetour). Logged with the text summary. */
unsigned g_baseJumpsIgnored = 0;

/* MKHUD_TripRadialMenu: the command wheel that opens around Trip on LB. It is
   anchored to her world position and authored at m_Size 1280x720 with
   m_WidgetScale 0.2; scaling it inflates the wheel and moves its centre, so it
   is left at the game's own size. Identified by that signature on first sight,
   then by its class. */
void* g_radialMenuClass = NULL;

/* The LB Trip indicator is a root authored at the full screen size (2560x1440
   at 1440p) with a small scale of 0.2, and a 1200x1200 child that draws the
   ring. Its size and scale animate, so matching a fixed 1280x720/0.2 signature
   missed it on the first frame and we scaled it before the class rule could
   catch the later state. Match the full-screen root + small scale instead and
   remember the class. */
void* g_fullscreenOverlayClass = NULL;
void* g_fullscreenOverlayRoot = NULL;
/* The radial menu has two child classes: MKHUD_TripCommandIcon (the eight
   icons, authored 128x128) and MKHUD_MenuBackground (the ring, authored
   1200x1200). Once a class is known it decides the treatment, so an icon that
   has been scaled past 200 px is still an icon. */
void* g_overlayIconClass = NULL;
void* g_overlayBackgroundClass = NULL;

/* The radial background's materials, captured from MKHUD_MenuBackground:
   IntroCurrentMI, StaticCurrentMI and CurrentMI immediately after the base
   class. Only tiles using one of these are the ring; a large default-UV square
   from elsewhere (the Trip damage/threatened circle, for example) must not be
   shaped or it gets dragged away from its widget. */
void* g_ringMaterials[3] = { NULL, NULL, NULL };
unsigned g_ringMaterialCount = 0;
bool g_ringMaterialLogged = false;

extern void* g_menuBackground;
extern void* g_ringIntroMI;
extern void* g_ringStaticMI;
extern void* g_ringCurrentMI;

void CaptureRingMaterials(void* background) {
    if (!background) {
        return;
    }
    g_menuBackground = background;
    void* candidates[3] = { NULL, NULL, NULL };
    __try {
        candidates[0] = *(void**)((unsigned char*)background + 0x178);
        candidates[1] = *(void**)((unsigned char*)background + 0x17C);
        candidates[2] = *(void**)((unsigned char*)background + 0x180);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    g_ringIntroMI = candidates[0];
    g_ringStaticMI = candidates[1];
    g_ringCurrentMI = candidates[2];
    for (unsigned i = 0; i < 3; ++i) {
        if (candidates[i] == NULL) {
            continue;
        }
        bool known = false;
        for (unsigned j = 0; j < g_ringMaterialCount; ++j) {
            if (g_ringMaterials[j] == candidates[i]) {
                known = true;
                break;
            }
        }
        if (!known && g_ringMaterialCount < 3) {
            g_ringMaterials[g_ringMaterialCount++] = candidates[i];
        }
    }
    if (!g_ringMaterialLogged && g_ringMaterialCount > 0) {
        g_ringMaterialLogged = true;
        Log(EE_LEVEL_INFO, "hudscale: radial ring materials %08X %08X %08X",
            (unsigned)(uintptr_t)g_ringMaterials[0],
            (unsigned)(uintptr_t)g_ringMaterials[1],
            (unsigned)(uintptr_t)g_ringMaterials[2]);
    }
}

/* The eight command icons are MKHUD_TripCommandIcon children. Their material
   (MIC, first field after the 0x170 MKHUDWidget base) identifies their draw
   tiles exactly, including a selected icon whose scaled rect can be larger
   than the ring background. Capture them from HUDMenuElements[0..7] at
   root+0x170. */
void* g_commandIconMaterials[8] = { NULL, NULL, NULL, NULL,
                                    NULL, NULL, NULL, NULL };
unsigned g_commandIconMaterialCount = 0;
bool g_commandIconLogged = false;
void* g_commandIconRoot = NULL;

void CaptureCommandIconMaterials(void* root) {
    if (!root) {
        return;
    }
    g_commandIconRoot = root;
    unsigned found = 0;
    __try {
        void** elements = (void**)((unsigned char*)root + 0x170);
        for (unsigned i = 0; i < 8; ++i) {
            void* icon = elements[i];
            void* material = NULL;
            if (icon != NULL) {
                material = *(void**)((unsigned char*)icon + 0x170);
            }
            g_commandIconMaterials[i] = material;
            if (material != NULL) {
                ++found;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    g_commandIconMaterialCount = 8;
    if (!g_commandIconLogged && found > 0) {
        g_commandIconLogged = true;
        Log(EE_LEVEL_INFO, "hudscale: command icon materials captured (%u of 8)",
            found);
        for (unsigned i = 0; i < 8; ++i) {
            Log(EE_LEVEL_INFO, "hudscale: command icon %u material %08X", i,
                (unsigned)(uintptr_t)g_commandIconMaterials[i]);
        }
    }
}

int CommandIconIndex(void* material) {
    if (material == NULL || g_commandIconMaterialCount == 0) {
        return -1;
    }
    for (unsigned i = 0; i < g_commandIconMaterialCount; ++i) {
        if (g_commandIconMaterials[i] == material) {
            return (int)i;
        }
    }
    return -1;
}

bool FindCommandPositions(void* root);
void* ObjectClass(void* self);

void RegisterRadialRoot(void* self) {
    if (!self) {
        return;
    }
    g_fullscreenOverlayClass = ObjectClass(self);
    g_fullscreenOverlayRoot = self;
    CaptureCommandIconMaterials(self);
    FindCommandPositions(self);
}

/* The command icons are positioned by MKHUD_TripRadialMenu.MenuPositions, an
   array of eight Vector2D values copied onto the widget. Scaling the ring does
   not move them, so they have to be transformed around the screen centre:
   p' = centre + (p - centre) * ringScale + offset. The array is found by its
   TArray header and the authored first two entries, then kept as the base so
   repeated updates never compound. */
void* g_commandRoot = NULL;
void* g_commandPositions = NULL;
float g_commandBase[8][2];
bool g_commandBaseValid = false;
bool g_commandLogged = false;

bool FindCommandPositions(void* root) {
    if (!root) {
        return false;
    }
    for (unsigned offset = 0x170; offset < 0x500; offset += 4) {
        unsigned char* field = (unsigned char*)root + offset;
        __try {
            const unsigned data = *(const unsigned*)field;
            const unsigned count = *(const unsigned*)(field + 4);
            const unsigned maximum = *(const unsigned*)(field + 8);
            if (data == 0 || count != 8 || maximum < 8 || data < 0x10000) {
                continue;
            }
            const float* values = (const float*)(uintptr_t)data;
            if (!(values[0] > 0.45f && values[0] < 0.55f &&
                  values[1] > 0.15f && values[1] < 0.22f &&
                  values[2] > 0.58f && values[2] < 0.66f &&
                  values[3] > 0.24f && values[3] < 0.32f)) {
                continue;
            }
            g_commandPositions = (void*)(uintptr_t)data;
            for (unsigned i = 0; i < 8; ++i) {
                g_commandBase[i][0] = values[i * 2];
                g_commandBase[i][1] = values[i * 2 + 1];
            }
            g_commandBaseValid = true;
            if (!g_commandLogged) {
                g_commandLogged = true;
                Log(EE_LEVEL_INFO, "hudscale: radial MenuPositions found at "
                    "+0x%X (data %08X), first %.4f,%.4f",
                    offset, data, g_commandBase[0][0], g_commandBase[0][1]);
            }
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return false;
}

void ApplyCommandPositions() {
    if (!g_commandPositions || !g_commandBaseValid) {
        return;
    }
    const float k = (float)g_settings.overlayScale / 100.0f;
    const float offsetX = (float)(g_settings.overlayOffsetX +
                                  g_settings.commandOffsetX) / 100.0f;
    const float offsetY = (float)(g_settings.overlayOffsetY +
                                  g_settings.commandOffsetY) / 100.0f;
    __try {
        float* values = (float*)g_commandPositions;
        for (unsigned i = 0; i < 8; ++i) {
            values[i * 2] = 0.5f + (g_commandBase[i][0] - 0.5f) * k + offsetX;
            values[i * 2 + 1] =
                0.5f + (g_commandBase[i][1] - 0.5f) * k + offsetY;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void UpdateCommandLayout(void* root) {
    if (!root) {
        return;
    }
    if (g_commandRoot != root) {
        g_commandRoot = root;
        g_commandPositions = NULL;
        g_commandBaseValid = false;
    }
    if (!g_commandBaseValid) {
        FindCommandPositions(root);
        static bool scanReported = false;
        if (!g_commandBaseValid && !scanReported) {
            scanReported = true;
            Log(EE_LEVEL_WARN, "hudscale: radial MenuPositions not found on "
                "root %08X; the command offset sliders are inactive",
                (unsigned)(uintptr_t)root);
        }
    }
    ApplyCommandPositions();
}

/* The tech-orb counter is a 200x200 widget whose background is a default-UV
   square tile, exactly like the radial menu's tiles. Its material is captured
   from m_BackgroundCurrent (+0x194) so the ring's draw-time shaping can skip
   it: the orb counter keeps following the HUD factor, not OverlayScale. */
void* g_orbTileMaterial = NULL;

/* The orb counter also draws a red "flavour" orb (Extra_Counter, a
   FlavourEffect struct) with default UVs, so that material must be excluded
   from the ring's icon rule as well. The struct begins with SourceMI and
   CurrentMI, immediately after m_BackgroundCurrent. */
void* g_orbFlavourMaterials[4] = { NULL, NULL, NULL, NULL };
unsigned g_orbFlavourCount = 0;

/* The first 1280x720 root is the HUD canvas. Any other *class* of full-screen
   root is a separate overlay - MKHUD_ThreatDisplay draws the big LB ring - and
   scaling it inflates the ring and moves its world anchor. Those are left
   untouched. */
void* g_hudRootClass = NULL;

struct BarArrayOriginals {
    unsigned char* data;
    int            count;
    unsigned       lastSeen;
    float          locationX[kMaxBarElements];
    float          locationY[kMaxBarElements];
    float          sizeX[kMaxBarElements];
    float          sizeY[kMaxBarElements];
    float          parameter[kMaxBarElements];
};
const unsigned kMaxBarArrays = 8;
BarArrayOriginals g_barArrays[kMaxBarArrays];
unsigned g_barArrayCount = 0;
unsigned g_barArraysDescribed = 0;
unsigned g_barParameterLogs = 0;

/* Defined below, but used by the bar-material probe here. */
void LogHudMaterialScalars(unsigned material, float width, float height);
bool MarkHudMaterialSeen(unsigned material);
void ApplyBarMaterialScalars(void* self);
void ProbeParentObjects(void* self);
void MarkHudDraw(float width, float height);
void SetActiveCanvas(void* canvas);
void SetActiveFCanvas(void* fcanvas);

void LogBarMaterialScalars(void* self) {
    if (!self) {
        return;
    }
    const unsigned offsets[4] = { 0x1C4, 0x1CC, 0x1D4, 0x1DC };
    const char* labels[4] = { "healthBar", "shieldBar", "healthGlow",
                              "shieldGlow" };
    __try {
        for (int i = 0; i < 4; ++i) {
            void* material = *(void**)((unsigned char*)self + offsets[i]);
            if (!material) {
                continue;
            }
            const unsigned value = (unsigned)(uintptr_t)material;
            if (!MarkHudMaterialSeen(value)) {
                continue;
            }
            Log(EE_LEVEL_INFO, "hudscale: bar material %s=%08X", labels[i],
                value);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool ReadBarArray(void* self, unsigned offset, unsigned char** data, int* count) {
    __try {
        const unsigned char* p = (const unsigned char*)self;
        unsigned char* d = *(unsigned char**)(p + offset);
        const int n = *(const int*)(p + offset + 4);
        const int m = *(const int*)(p + offset + 8);
        if (!d || n <= 0 || n > (int)kMaxBarElements || m < n) {
            return false;
        }
        *data = d;
        *count = n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

/* A strict shape test: real bar elements have a normalised location, a sane
   pixel size, and a material parameter between 0 and 1. A stray TArray or an
   object that is not this class will not pass it, and nothing is written until
   it does. */
bool PlausibleBarArray(unsigned char* data, int count) {
    __try {
        for (int i = 0; i < count; ++i) {
            const float* e = (const float*)(data + (size_t)i * kBarStride);
            const float locationX = e[0];
            const float locationY = e[1];
            const float sizeX = e[2];
            const float sizeY = e[3];
            const float parameter = e[4];
            if (!(locationX > -4.0f && locationX < 4.0f) ||
                !(locationY > -4.0f && locationY < 4.0f) ||
                !(sizeX > 1.0f && sizeX < 8192.0f) ||
                !(sizeY > 1.0f && sizeY < 8192.0f) ||
                !(parameter >= 0.0f && parameter < 10.0f)) {
                return false;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

BarArrayOriginals* FindBarArray(unsigned char* data) {
    for (unsigned i = 0; i < g_barArrayCount; ++i) {
        if (g_barArrays[i].data == data) {
            return &g_barArrays[i];
        }
    }
    return NULL;
}

BarArrayOriginals* RememberBarArray(unsigned char* data, int count) {
    BarArrayOriginals* entry = NULL;
    if (g_barArrayCount >= kMaxBarArrays) {
        unsigned oldest = 0;
        for (unsigned i = 1; i < g_barArrayCount; ++i) {
            if (g_barArrays[i].lastSeen < g_barArrays[oldest].lastSeen) {
                oldest = i;
            }
        }
        entry = &g_barArrays[oldest];
    } else {
        entry = &g_barArrays[g_barArrayCount++];
    }
    if (!PlausibleBarArray(data, count)) {
        return NULL;
    }
    entry->data = data;
    entry->count = count;
    entry->lastSeen = g_frameCounter;
    __try {
        for (int i = 0; i < count; ++i) {
            const float* e = (const float*)(data + (size_t)i * kBarStride);
            entry->locationX[i] = e[0];
            entry->locationY[i] = e[1];
            entry->sizeX[i] = e[2];
            entry->sizeY[i] = e[3];
            entry->parameter[i] = e[4];
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return NULL;
    }
    return entry;
}

void* ObjectClass(void* self) {
    void* objectClass = NULL;
    __try {
        objectClass = *(void**)((unsigned char*)self + kOffObjectClass);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return NULL;
    }
    return objectClass;
}

void IdentifyHealthBars(void* self, float sizeX, float sizeY) {
    /* The canvas changes with the HUD, so it is refreshed on every widget we
       see, not only on the first. */
    __try {
        const unsigned hud = *(const unsigned*)((const unsigned char*)self + 0x4C);
        if (hud) {
            void* canvas = *(void**)((unsigned char*)(uintptr_t)hud + 0x48C);
            if (canvas) {
                g_hudCanvas = canvas;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }

    if (g_healthBarsClass) {
        return;
    }
    if (sizeX != 256.0f || sizeY != 256.0f) {
        return;
    }
    unsigned char* data = NULL;
    int count = 0;
    if (!ReadBarArray(self, kBarArrayOffsets[0], &data, &count) ||
        !PlausibleBarArray(data, count)) {
        return;
    }
    unsigned char* shieldData = NULL;
    int shieldCount = 0;
    if (!ReadBarArray(self, kBarArrayOffsets[1], &shieldData, &shieldCount) ||
        !PlausibleBarArray(shieldData, shieldCount)) {
        return;
    }

    void* objectClass = NULL;
    __try {
        objectClass = *(void**)((unsigned char*)self + kOffObjectClass);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (!objectClass) {
        return;
    }

    g_healthBarsClass = objectClass;

    /* The HUD's own canvas is what the tile log gates on. `HUD` is at +0x4C of
       the widget and its `Canvas` at +0x48C (exp-021, `UpdateWorldToScreen`). */
    __try {
        const unsigned hud = *(const unsigned*)((const unsigned char*)self + 0x4C);
        if (hud) {
            g_hudCanvas = *(void**)((unsigned char*)(uintptr_t)hud + 0x48C);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_hudCanvas = NULL;
    }

    Log(EE_LEVEL_INFO, "hudscale: health-bar widget %08X identified (class %08X, "
        "%d health entries, %d shield entries, canvas %08X)",
        (unsigned)(uintptr_t)self, (unsigned)(uintptr_t)objectClass, count,
        shieldCount, (unsigned)(uintptr_t)g_hudCanvas);

    /* The shield and plus icons are `FlavourEffect` structs drawn with the
       widget's own scale, and their geometry is not in the ini - it comes from
       the class defaults. These are logged once so the numbers can be compared
       with what is on screen instead of guessed at.

         FlavourEffect: ScreenCoords +0x2C, TestXL +0x34, TestYL +0x38
         m_HealthBarIconFE      +0x1F8   ShieldAdjust   +0x244
         ShieldRechargingEffect +0x294   ShieldDepletingEffect +0x2E0
         HealthBarIcons (object) +0x1E8 */
    __try {
        const unsigned char* p = (const unsigned char*)self;
        const unsigned effects[4] = { 0x1F8, 0x244, 0x294, 0x2E0 };
        const char* names[4] = { "m_HealthBarIconFE", "ShieldAdjust",
                                 "ShieldRechargingEffect", "ShieldDepletingEffect" };
        Log(EE_LEVEL_INFO, "hudscale: HealthBarIcons=%08X widget position=%g,%g size=%gx%g",
            *(const unsigned*)(p + 0x1E8),
            *(const float*)(p + 0x38), *(const float*)(p + 0x3C),
            *(const float*)(p + 0x80), *(const float*)(p + 0x84));
        for (int i = 0; i < 4; ++i) {
            const unsigned char* e = p + effects[i];
            Log(EE_LEVEL_INFO, "hudscale: %s coords=%g,%g test=%gx%g",
                names[i], *(const float*)(e + 0x2C), *(const float*)(e + 0x30),
                *(const float*)(e + 0x34), *(const float*)(e + 0x38));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Log(EE_LEVEL_WARN, "hudscale: could not read the icon effects");
    }
}

/* The glow arrays are *not* anchored to the bar's end: every entry in
   `m_HealthGlowValues` shares one `Location` (0.1625, 0.0819) regardless of the
   bar width it belongs to, so the glow is a fixed screen-space highlight. It
   therefore needs no adjustment when the bar's size is multiplied - moving it
   was tried and made it worse (owner, 2026-11-28). Only Size is scaled. */

void ScaleBarArrays(void* self, float factor) {
    LogBarMaterialScalars(self);
    ApplyBarMaterialScalars(self);
    for (unsigned a = 0; a < 4; ++a) {
        unsigned char* data = NULL;
        int count = 0;
        if (!ReadBarArray(self, kBarArrayOffsets[a], &data, &count)) {
            continue;
        }
        BarArrayOriginals* originals = FindBarArray(data);
        if (originals) {
            originals->lastSeen = g_frameCounter;
        }
        if (!originals) {
            originals = RememberBarArray(data, count);
            if (!originals) {
                continue;
            }
            if (g_barArraysDescribed < 8) {
                ++g_barArraysDescribed;
                Log(EE_LEVEL_INFO, "hudscale: bar array %08X, %d entries, "
                    "first %gx%g", (unsigned)(uintptr_t)data, count,
                    originals->sizeX[0], originals->sizeY[0]);
            }
        }
        if (originals->count != count) {
            continue;
        }
        __try {
            for (int i = 0; i < count; ++i) {
                float* e = (float*)(data + (size_t)i * kBarStride);
                e[kBarSizeXOffset / 4] = originals->sizeX[i] * factor;
                e[kBarSizeYOffset / 4] = originals->sizeY[i] * factor;
                e[4] = originals->parameter[i];
                if (g_barParameterLogs < 8) {
                    Log(EE_LEVEL_INFO,
                        "hudscale: bar parameter array=%08X entry=%d %g -> %g",
                        (unsigned)(uintptr_t)data, i, originals->parameter[i],
                        e[4]);
                    ++g_barParameterLogs;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            continue;
        }
    }
}

unsigned g_lastHudUpdateTick = 0;

void __fastcall UpdateTransitionsDetour(void* self, void* edx) {
    ++g_calls;
    ++g_frameCounter;
    /* Read by menumouse: a recent widget update means the game is drawing its
       HUD, i.e. the player is in gameplay rather than the frontend. */
    g_lastHudUpdateTick = GetTickCount();

    /* The engine's own update runs first and to completion. It calls
       UpdateScale, which is what writes m_WidgetScale, so anything read before
       this point is stale and anything written before it is discarded. */
    if (g_realUpdateTransitions) {
        g_realUpdateTransitions(self, edx);
    }

    static bool loggedSubtitleFont = false;
    if (!loggedSubtitleFont) {
        loggedSubtitleFont = true;
        wchar_t subtitleName[128];
        if (ReadSubtitleFontName(
                subtitleName,
                (int)(sizeof(subtitleName) / sizeof(subtitleName[0])))) {
            Log(EE_LEVEL_INFO, "hudscale: subtitle font \"%ls\"", subtitleName);
        }
    }

    /* One pin per millisecond is plenty: the widget is static while held, and
       this runs from every widget update in the frame. */
    static DWORD lastOrbPin = 0;
    const DWORD orbNow = GetTickCount();
    if (g_settings.debugOrb && g_orbWidget != NULL && orbNow != lastOrbPin) {
        lastOrbPin = orbNow;
        __try {
            if (*(void**)((unsigned char*)g_orbWidget + kOffObjectClass) == g_orbClass) {
                PinOrbWidget(g_orbWidget, g_settings.debugOrbValue);
            } else {
                g_orbWidget = NULL;
                g_orbClass = NULL;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_orbWidget = NULL;
            g_orbClass = NULL;
        }
    }

    if (!self) {
        return;
    }

    float scale = 0.0f, sizeX = 0.0f, sizeY = 0.0f, screenHeight = 0.0f;
    unsigned parent = 0, flags = 0;
    if (!ReadWidget(self, &scale, &sizeX, &sizeY, &screenHeight, &parent, &flags)) {
        return;
    }

    if (screenHeight > 0.0f) {
        g_lastScreenHeight = screenHeight;
    } else {
        screenHeight = g_lastScreenHeight;
    }

    /* Diagnostic: name every large widget the first time it is seen, including
       children, so the LB ring's object can be identified by its class, size,
       parent and flags rather than guessed from behaviour. */
    if (sizeX >= 256.0f || sizeY >= 256.0f) {
        static void* seenWidgets[48];
        static unsigned seenCount = 0;
        bool known = false;
        for (unsigned i = 0; i < seenCount; ++i) {
            if (seenWidgets[i] == self) {
                known = true;
                break;
            }
        }
        if (!known && seenCount < 48) {
            seenWidgets[seenCount++] = self;
            Log(EE_LEVEL_INFO, "hudscale: widget %08X class %08X size=%gx%g "
                "scale=%g parent=%08X flags=%08X",
                (unsigned)(uintptr_t)self, (unsigned)(uintptr_t)ObjectClass(self),
                sizeX, sizeY, scale, parent, flags);
        }
    }

    /* The Trip radial menu is a root that the script resizes to the screen
       resolution (2560x1440 at 1440p) with an animated scale from 0.2 to 1.0;
       its MKHUD_MenuBackground child draws the ring. The closed state is
       exactly 1280x720, so any root larger than that, of a class other than the
       HUD canvas, is a full-screen animated overlay. Remember its class from
       the first state seen and leave it completely alone: the script reads the
       current scale when a transition starts, so even writing the authored
       value back would change the animation. */
    if (parent == 0) {
        void* rootClass = ObjectClass(self);
        if (rootClass != NULL) {
            if (g_fullscreenOverlayClass != NULL &&
                rootClass == g_fullscreenOverlayClass) {
                /* The script creates a new widget object for each opening, so
                   the pointer must be refreshed here: the child is matched
                   against the current root, not the first one ever seen. */
                g_fullscreenOverlayRoot = self;
                RegisterRadialRoot(self);
                return;
            }
            if (rootClass != g_hudRootClass &&
                (sizeX > 1280.0f || sizeY > 720.0f)) {
                g_fullscreenOverlayClass = rootClass;
                g_fullscreenOverlayRoot = self;
                RegisterRadialRoot(self);
                Log(EE_LEVEL_INFO, "hudscale: full-screen overlay %08X class %08X "
                    "size=%gx%g scale=%g left untouched (Trip radial menu)",
                    (unsigned)(uintptr_t)self, (unsigned)(uintptr_t)rootClass,
                    sizeX, sizeY, scale);
                return;
            }
        }
    }

    /* bUseWorldToScreen (flag bit 1 at +0x7C): the widget's position and size
       are derived from an actor's world position. Scaling one changes the
       screen-space size *and* moves its anchor, which is exactly the LB ring
       symptom. These are not screen-space HUD and are left untouched. */
    if (flags & 0x2u) {
        void* worldClass = ObjectClass(self);
        static void* reported[12];
        static unsigned reportedCount = 0;
        for (unsigned i = 0; i < reportedCount; ++i) {
            if (reported[i] == worldClass) {
                return;
            }
        }
        if (reportedCount < 12) {
            reported[reportedCount++] = worldClass;
            Log(EE_LEVEL_INFO, "hudscale: world-anchored widget %08X class %08X "
                "size=%gx%g scale=%g left untouched (bUseWorldToScreen)",
                (unsigned)(uintptr_t)self, (unsigned)(uintptr_t)worldClass,
                sizeX, sizeY, scale);
        }
        return;
    }

    /* MKHUD_TripRadialMenu is the command wheel that opens around Trip. It is
       anchored to her world position and authored at 1280x720 with a scale of
       0.2. Scaling it inflates the ring and moves its centre; writing even the
       authored value back would pin its open/close transition. Leave it
       entirely alone. Identified by that size/scale signature, then by class. */
    void* radialClass = ObjectClass(self);
    if (g_radialMenuClass != NULL && radialClass == g_radialMenuClass) {
        RegisterRadialRoot(self);
        return;
    }
    if (radialClass != NULL && sizeX == 1280.0f && sizeY == 720.0f &&
        scale > 0.0f && scale < 0.25f) {
        g_radialMenuClass = radialClass;
        RegisterRadialRoot(self);
        Log(EE_LEVEL_INFO, "hudscale: Trip radial menu identified (widget %08X, "
            "class %08X, authored scale %g); left completely untouched",
            (unsigned)(uintptr_t)self, (unsigned)(uintptr_t)radialClass, scale);
        return;
    }

    if (parent == 0 && sizeX == 1280.0f && sizeY == 720.0f &&
        scale > 1.0f) {
        void* rootClass = ObjectClass(self);
        if ((g_hudRootClass == NULL || rootClass == g_hudRootClass) &&
            screenHeight > 0.0f) {
            g_hudCanvasHeight = screenHeight;
        }
        if (g_hudRootClass == NULL) {
            g_hudRootClass = rootClass;
            Log(EE_LEVEL_INFO, "hudscale: HUD root class %08X (1280x720) is the "
                "scaled canvas", (unsigned)(uintptr_t)rootClass);
        } else if (rootClass != g_hudRootClass) {
            g_fullscreenOverlayClass = rootClass;
            g_fullscreenOverlayRoot = self;
            RegisterRadialRoot(self);
            static bool logged = false;
            if (!logged) {
                logged = true;
                Log(EE_LEVEL_INFO, "hudscale: full-screen root %08X class %08X is "
                    "not the HUD canvas; left untouched (Trip radial menu)",
                    (unsigned)(uintptr_t)self, (unsigned)(uintptr_t)rootClass);
            }
            return;
        }
    }

    float factor = (screenHeight > 0.0f && g_settings.referenceHeight > 0)
                       ? (screenHeight / (float)g_settings.referenceHeight) *
                         (g_settings.scalePercent / 100.0f)
                       : 0.0f;

    /* Trip's Status (MKHUD_TripECGDisplay) comes out larger than the console's
       relative to the bars, so it takes its own multiplier. The authored size
       is 180x131 (measured: 131 x 1.84 is about the 215 px the circle occupies
       at 1440p); 128x128 is kept because that widget is in the same corner of
       the HUD and was the first guess. Whatever matches is logged once, so a
       wrong guess names itself instead of doing nothing.

       This runs before the switch is applied, so `factor` below is always the
       multiplier the HUD uses when the switch is on - including the corner
       correction - which is exactly the value the game hands back and must be
       recognised as ours. */
    if (factor > 0.0f &&
        ((sizeX == 180.0f && sizeY == 131.0f) ||
         (sizeX == 128.0f && sizeY == 128.0f))) {
        static bool reported = false;
        if (!reported) {
            reported = true;
            Log(EE_LEVEL_INFO, "hudscale: Trip's Status widget is %gx%g, scale %u%%",
                sizeX, sizeY, g_settings.tripsStatusScale);
        }
        factor *= (float)g_settings.tripsStatusScale / 100.0f;
    }

    /* What this widget's scale is when correctly scaled. The game re-applies a
       remembered value at times - the log shows 1.5 becoming 2.76 while the
       switch was off - so this is how our own product is told apart from a
       value the game authored. */
    const float productFactor = factor;

    /* With the switch off, the factor becomes 1: every value this plugin has
       already written is set back to what the game authored, instead of simply
       stopping - which would leave the last scaled values in place. */
    if (!g_settings.enabled) {
        factor = 1.0f;
        RestoreRingMasks(g_ringStaticMI);
    }

    /* Text follows the HUD canvas height, not the current widget's
       m_ScreenHeight: some widgets report a stale 600 while the canvas is
       2160, which made the text scale and the orb nudge wrong at non-native
       render sizes. */
    float textFactor = factor;
    if (g_hudCanvasHeight > 0.0f && g_settings.referenceHeight > 0) {
        textFactor = (g_hudCanvasHeight / (float)g_settings.referenceHeight) *
                     (g_settings.scalePercent / 100.0f);
    }

    /* UI scenes (menus, EXTRAS, tutorial tips) are laid out in screen pixels
       but their glyphs are fixed-size; scale them against the same canvas
       height so they stay legible as resolution rises. */
    if (g_settings.enabled && g_hudCanvasHeight > 0.0f &&
        g_settings.uiTextReferenceHeight > 0) {
        float uiFactor =
            (g_hudCanvasHeight / (float)g_settings.uiTextReferenceHeight) *
            ((float)g_settings.uiTextScale / 100.0f);
        if (uiFactor < 0.25f) {
            uiFactor = 0.25f;
        }
        if (uiFactor > 4.0f) {
            uiFactor = 4.0f;
        }
        static float loggedUiFactor = -1.0f;
        if (uiFactor != loggedUiFactor) {
            loggedUiFactor = uiFactor;
            Log(EE_LEVEL_INFO, "hudscale: UI text factor %g (canvas %g / %u x "
                "%u%%)", uiFactor, g_hudCanvasHeight,
                g_settings.uiTextReferenceHeight, g_settings.uiTextScale);
        }
        g_uiTextFactor = uiFactor;
        g_uiTileFactor = uiFactor;
    } else {
        g_uiTextFactor = 1.0f;
        g_uiTileFactor = 1.0f;
    }

    if (textFactor > 0.0f) {
        g_textFactor = textFactor * (g_settings.textScale / 100.0f);
        g_captionDX = (float)g_settings.captionDX * textFactor;
        /* Subtitles are drawn at a fixed pixel size, so without a resolution
           term they shrink as the canvas grows. 1440p is the height the current
           look was tuned at, so SubtitleScale means "percent of the 1440p size"
           and the same proportion is reproduced at every height. */
        float subtitleResolution = 1.0f;
        if (g_hudCanvasHeight > 0.0f) {
            subtitleResolution = g_hudCanvasHeight / 1440.0f;
            if (subtitleResolution < 0.25f) subtitleResolution = 0.25f;
            if (subtitleResolution > 4.0f) subtitleResolution = 4.0f;
        }
        g_subScale = (float)g_settings.subtitleScale / 100.0f * subtitleResolution;
        g_subScaleMinusOne = g_subScale - 1.0f;
        g_captionOneMinusK = 1.0f - g_subScale;
        static float loggedSubFactor = -1.0f;
        if (g_subScale != loggedSubFactor) {
            loggedSubFactor = g_subScale;
            Log(EE_LEVEL_INFO, "hudscale: subtitle factor %g (canvas %g, %u%% of 1440p)",
                g_subScale, g_hudCanvasHeight, g_settings.subtitleScale);
        }
        unsigned captionWidth = RenderCanvasWidth();
        if (captionWidth == 0) {
            captionWidth = WindowClientWidth();
        }
        g_captionCentre = (float)captionWidth * 0.5f;
        if (!g_settings.enabled) {
            g_subScale = 1.0f;
            g_subScaleMinusOne = 0.0f;
            g_captionOneMinusK = 0.0f;
            g_textFactor = 1.0f;
            g_captionDX = 0.0f;
        }
    }

    /* The settings panel writes this ini while the game runs, so re-read it when
       the file changes. Cheap: a file-time check every 60 widget updates. */
    static unsigned reloadTick = 0;
    if (++reloadTick >= 60) {
        reloadTick = 0;
        WIN32_FILE_ATTRIBUTE_DATA info;
        if (GetFileAttributesExA(g_iniPath.c_str(), GetFileExInfoStandard, &info)) {
            static FILETIME lastWrite = { 0, 0 };
            if (lastWrite.dwLowDateTime != info.ftLastWriteTime.dwLowDateTime ||
                lastWrite.dwHighDateTime != info.ftLastWriteTime.dwHighDateTime) {
                if (lastWrite.dwLowDateTime != 0 || lastWrite.dwHighDateTime != 0) {
                    LoadSettings(g_iniPath);
                    Log(EE_LEVEL_INFO, "hudscale: settings reloaded from disk "
                        "(HUD %u%%, icons %d%%, subtitles %u%%, ring %u%%, "
                        "command icons %u%%)",
                        g_settings.scalePercent, g_settings.barIconScale,
                        g_settings.subtitleScale, g_settings.overlayScale,
                        g_settings.overlayIconScale);
                }
                lastWrite = info.ftLastWriteTime;
            }
        }
    }

    /* One summary per 1200 widget updates, so a session that reached dialogue
       says how many text calls each path saw. */
    static unsigned summaryTick = 0;
    if (++summaryTick >= 1200) {
        summaryTick = 0;
        Log(EE_LEVEL_INFO, "hudscale: text calls plain %u, clipped %u, distinct "
            "pairs %u, base jumps ignored %u, UI text hooks %u, UI tile hits %u "
            "(UI caller %u)", g_textCalls[0], g_textCalls[1], g_textPairCount,
            g_baseJumpsIgnored, g_uiTextHits, g_uiTileHits, g_uiTileUiHits);
    }

    /* The bars are independent of the widget's size (exp-024), so they are
       handled before the root-only rule below - the health-bar widget happens
       to be a root, but nothing here depends on that. */
    if (factor > 0.0f) {
        IdentifyHealthBars(self, sizeX, sizeY);
        if (g_healthBarsClass != NULL && ObjectClass(self) == g_healthBarsClass) {
            ScaleBarArrays(self, factor);
        }
    }

    /* Only root widgets are scaled directly: GetScale multiplies the parent's
       scale in, so scaling a child as well would compound by depth. Full-screen
       children are the exception in the other direction: the threat/locator
       ring (MKHUD_ThreatDisplay, 1280x720) is drawn inside a 1280x720 child and
       inherits the root's HUD factor, which inflates the ring and moves its
       world anchor. Dividing the factor back out of the child's own scale
       keeps the ring at the size the game authored. */
    if (parent != 0) {
        bool overlayChild = false;
        if (g_fullscreenOverlayClass != NULL) {
            if (g_fullscreenOverlayRoot != NULL &&
                (void*)parent == g_fullscreenOverlayRoot) {
                overlayChild = true;
            } else if (ObjectClass((void*)parent) == g_fullscreenOverlayClass) {
                /* Widget objects are recreated per opening; the parent's class
                   is the stable identity. */
                g_fullscreenOverlayRoot = (void*)parent;
                overlayChild = true;
            }
        }
        if (overlayChild) {
            /* The ring background is shaped at draw time on its tile; the
               command icons are identified by their own materials and shaped
               in the same pass. Nothing on the child widgets is written. */
            if (sizeX >= 200.0f && sizeY >= 200.0f) {
                CaptureRingMaterials(self);
            }
            return;
        }
        if (sizeX == 1280.0f && sizeY == 720.0f && factor > 0.0f) {
            TrackedWidget* child = FindOrAdd(self);
            if (child) {
                child->lastSeen = g_frameCounter;
                if (child->written != 0.0f && scale == child->written) {
                    scale = child->base;
                } else {
                    child->base = scale;
                }
                const float target = child->base / factor;
                const float diff = target - scale;
                if (diff > 0.001f || diff < -0.001f) {
                    if (WriteScale(self, target)) {
                        child->written = target;
                        ++g_writes;
                    }
                } else {
                    child->written = scale;
                }
                if (child->changes == 0) {
                    ++child->changes;
                    Log(EE_LEVEL_INFO, "hudscale: full-screen child %08X size=%gx%g "
                        "authored scale %g -> %g (parent factor %g cancelled)",
                        (unsigned)(uintptr_t)self, sizeX, sizeY, child->base, target,
                        factor);
                }
            }
        }
        return;
    }

    /* Nothing to scale, and nothing sensible to scale it by. */
    if (sizeX <= 0.0f || sizeY <= 0.0f || factor <= 0.0f) {
        return;
    }

    TrackedWidget* entry = FindOrAdd(self);
    if (!entry) {
        return;
    }
    entry->lastSeen = g_frameCounter;

    /* The orb counter draws its number at `m_TextOffsetLocation` (+0x188),
       which the game treats as absolute pixels; a larger font therefore starts
       at the old anchor and runs right. Rather than scale every text
       measurement in the engine, nudge this one widget's offset, scaled like
       everything else. The orb is the only widget authored at 200x200. */
    if (sizeX == 200.0f && sizeY == 200.0f && factor > 0.0f) {
        __try {
            float* offset = (float*)((unsigned char*)self + 0x188);
            if (!entry->textOffCaptured) {
                entry->textOffX = offset[0];
                entry->textOffY = offset[1];
                entry->textOffCaptured = true;
            }
            if (g_orbWidget != self) {
                g_orbWidget = self;
                __try {
                    g_orbClass = *(void**)((unsigned char*)self + kOffObjectClass);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    g_orbClass = NULL;
                }
                __try {
                    void* material =
                        *(void**)((unsigned char*)self + 0x194);
                    if (material != NULL) {
                        g_orbTileMaterial = material;
                        static bool materialLogged = false;
                        if (!materialLogged) {
                            materialLogged = true;
                            Log(EE_LEVEL_INFO, "hudscale: orb counter tile "
                                "material %08X excluded from the ring",
                                (unsigned)(uintptr_t)material);
                        }
                    }
                    /* Extra_Counter.SourceMI at +0x198, .CurrentMI at +0x19C:
                       the red orb effect drawn beside the counter. */
                    void* flavour[2] = {
                        *(void**)((unsigned char*)self + 0x198),
                        *(void**)((unsigned char*)self + 0x19C)
                    };
                    for (unsigned i = 0; i < 2; ++i) {
                        if (flavour[i] == NULL) {
                            continue;
                        }
                        bool known = false;
                        for (unsigned j = 0; j < g_orbFlavourCount; ++j) {
                            if (g_orbFlavourMaterials[j] == flavour[i]) {
                                known = true;
                                break;
                            }
                        }
                        if (!known && g_orbFlavourCount < 4) {
                            g_orbFlavourMaterials[g_orbFlavourCount++] = flavour[i];
                            Log(EE_LEVEL_INFO, "hudscale: orb counter flavour "
                                "material %08X excluded from the ring",
                                (unsigned)(uintptr_t)flavour[i]);
                        }
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                }
            }
            if (!g_settings.enabled) {
                /* Give the authored anchor back, otherwise turning the switch
                   off leaves the number where scaling last put it. */
                offset[0] = entry->textOffX;
                offset[1] = entry->textOffY;
            } else {
                /* m_TextOffsetLocation is in raw pixels and the game does not
                   scale it. The approved 1440p values were 112 + 72*1.84 and
                   35 + 39*1.84, so divide the authored part by that reference
                   factor and scale the whole design offset with the canvas.
                   Scaling only the nudge left the fixed 112/35 behind at 720p
                   and 4K, which is the offset seen in the screenshots. */
                const float kOrbReferenceFactor = 1.84f;
                const float designX = entry->textOffX / kOrbReferenceFactor +
                                      (float)g_settings.orbTextDX;
                const float designY = entry->textOffY / kOrbReferenceFactor +
                                      (float)g_settings.orbTextDY;

                /* The orb *icon* is placed by the HUD's own scale, whose
                   relationship to the number's offset is not linear with
                   resolution. The owner's four tuned anchors, relative to the
                   `OrbTextDX` 1440p base, are: 720p +11, 1080p +12,
                   1440p 0, 4K -9 design px. Use them directly, interpolated
                   between heights, and hold the ends. This also keeps a 2x
                   supersampled backbuffer correct (the base holds at 4K while
                   the glyph scale doubles). */
                const float kOrbCurve[4][2] = {
                    {  720.0f, 11.0f },
                    { 1080.0f, 12.0f },
                    { 1440.0f,  0.0f },
                    { 2160.0f, -9.0f },
                };
                float heightCurve = kOrbCurve[0][1];
                if (g_hudCanvasHeight > 0.0f) {
                    for (unsigned ci = 1; ci < 4; ++ci) {
                        if (g_hudCanvasHeight <= kOrbCurve[ci][0]) {
                            const float h0 = kOrbCurve[ci - 1][0];
                            const float h1 = kOrbCurve[ci][0];
                            const float t =
                                (g_hudCanvasHeight - h0) / (h1 - h0);
                            heightCurve = kOrbCurve[ci - 1][1] +
                                t * (kOrbCurve[ci][1] - kOrbCurve[ci - 1][1]);
                            break;
                        }
                        heightCurve = kOrbCurve[ci][1];
                    }
                }
                offset[0] = (designX + heightCurve) * textFactor;
                offset[1] = designY * textFactor;

                static float loggedCanvasHeight = -1.0f;
                static int loggedDX = -123456789;
                static int loggedDY = -123456789;
                if (g_hudCanvasHeight != loggedCanvasHeight ||
                    g_settings.orbTextDX != loggedDX ||
                    g_settings.orbTextDY != loggedDY) {
                    loggedCanvasHeight = g_hudCanvasHeight;
                    loggedDX = g_settings.orbTextDX;
                    loggedDY = g_settings.orbTextDY;
                    Log(EE_LEVEL_INFO, "hudscale: orb text uses canvas height %g, "
                        "text factor %g, widget screen height %g; authored %g,%g "
                        "design %g,%g curve %+g offset %g,%g",
                        g_hudCanvasHeight, textFactor, screenHeight,
                        entry->textOffX, entry->textOffY,
                        designX, designY, heightCurve, offset[0], offset[1]);
                }

                if (g_settings.debugOrb) {
                    PinOrbWidget(self, g_settings.debugOrbValue);
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }


    /* If the field still holds exactly what we wrote last frame, the engine did
       not rewrite it and `scale` is our own product - use the remembered
       original so the multiplication cannot compound. Otherwise the engine has
       written a fresh value, and that is the new original. */
    if (entry->written != 0.0f && scale == entry->written) {
        scale = entry->base;
    } else if (entry->base > 0.0f && productFactor > 0.0f &&
               scale > entry->base * productFactor * 0.99f &&
               scale < entry->base * productFactor * 1.01f) {
        /* The value is exactly what we produce when the HUD is scaled: the game
           has handed our own product back, not an authored value. Adopting it
           would multiply it again on the next write, which is the growth seen
           when the switch was toggled. The base is kept. */
        ++g_baseJumpsIgnored;
        if (g_settings.logScale && g_baseJumpsIgnored <= 40) {
            Log(EE_LEVEL_WARN, "hudscale: ignored our own product on %08X: "
                "base %g, saw %g (product %g, switch %s, written %g)",
                (unsigned)(uintptr_t)self, entry->base, scale,
                entry->base * productFactor,
                g_settings.enabled ? "on" : "off", entry->written);
        }
    } else if (entry->base > 0.0f && scale > entry->base * 1.5f) {
        /* Backstop for a feed-back that is not exactly the product: a
           transition moves in small steps, so a jump this large is not
           authored either. */
        ++g_baseJumpsIgnored;
        if (g_settings.logScale && g_baseJumpsIgnored <= 40) {
            Log(EE_LEVEL_WARN, "hudscale: ignored base jump on %08X: %g -> %g "
                "(factor %g, written %g)",
                (unsigned)(uintptr_t)self, entry->base, scale, factor,
                entry->written);
        }
    } else {
        entry->base = scale;
    }

    const float target = entry->base * factor;

    /* Within a rounding error of what is already there: leave the field alone
       so the common case writes nothing. */
    const float difference = target - scale;
    if (difference < 0.001f && difference > -0.001f) {
        entry->written = scale;
        return;
    }

    if (!WriteScale(self, target)) {
        return;
    }
    entry->written = target;
    ++entry->changes;
    ++g_writes;

    if (entry->changes == 1 && g_described < g_settings.logFirst) {
        ++g_described;
        Log(EE_LEVEL_INFO, "hudscale: %08X size=%gx%g engine scale=%g -> %g "
            "(screen height %g, reference %u)",
            (unsigned)(uintptr_t)self, sizeX, sizeY, entry->base, target,
            screenHeight, g_settings.referenceHeight);
    }
}

/* ---- settings ------------------------------------------------------------- */

const char* kDefaultIni =
    "; Enslaved Enhanced - HUD scaling\r\n"
    "; All sizes are percentages; negatives move left/up. The F10 panel edits this file.\r\n"
    "[HUD]\r\n"
    "\r\n"
    "; Master switch: 0 leaves the HUD exactly as the game draws it.\r\n"
    "Enabled=1\r\n"
    "; 1 = hide the gameplay HUD; menus, the F10 panel and subtitles stay.\r\n"
    "HideHud=0\r\n"
    "\r\n"
    "; Whole-HUD size, percent of the authored proportion (92 = console look).\r\n"
    "ScalePercent=92\r\n"
    "\r\n"
    "; HUD text size, percent of the HUD's own scale (100 = same proportion).\r\n"
    "TextScale=100\r\n"
    "\r\n"
    "; Subtitle size, percent of the authored bitmap font (130 matches the console).\r\n"
    "SubtitleScale=130\r\n"
    "; Subtitle font: MonkeyFonts.BasicFont (game default) or Frontend_Skins.Eurostile30.\r\n"
    "SubtitleFont=MonkeyFonts.BasicFont\r\n"
    "; Extra caption nudge in design pixels on top of automatic centring (0 = centred).\r\n"
    "CaptionDX=0\r\n"
    "\r\n"
    "; Health/shield glyph size, percent of the authored art (68 matches the console).\r\n"
    "BarIconScale=68\r\n"
    "; Glyph sheet shift, percent of its width (-3 is about -17 px at 1440p).\r\n"
    "BarIconOffsetX=-3\r\n"
    "; Glyph sheet shift, percent of its height (-7 is about -40 px at 1440p).\r\n"
    "BarIconOffsetY=-7\r\n"
    "\r\n"
    "; Trip's Status size, percent of the authored element (81 matches the console).\r\n"
    "TripsStatusScale=81\r\n"
    "\r\n"
    "; LB locator ring size, percent of the authored size.\r\n"
    "OverlayScale=70\r\n"
    "; Ring shift, percent of the screen width (-12 is the PS3 position).\r\n"
    "OverlayOffsetX=-12\r\n"
    "; Ring shift, percent of the screen height (-19 is the PS3 position).\r\n"
    "OverlayOffsetY=-19\r\n"
    "; Command icons around the ring as a 0-300 4K-reference percentage (300 default; 0 follows OverlayScale), scaled by canvas height below 4K and editable at 4K.\r\n"
    "OverlayIconScale=300\r\n"
    "; Command-wheel icon shift left/right, percent of the screen (0 = authored).\r\n"
    "CommandOffsetX=0\r\n"
    "; Command-wheel icon shift up/down, percent of the screen (0 = authored).\r\n"
    "CommandOffsetY=0\r\n"
    "; Aim reticle size, percent of the HUD factor; 0 turns it off.\r\n"
    "ReticleScale=100\r\n"
    "\r\n"
    "; Orb counter number nudge left/right in design pixels.\r\n"
    "OrbTextDX=50\r\n"
    "; Orb counter number nudge up/down in design pixels.\r\n"
    "OrbTextDY=39\r\n"
    "; 1 = hold the counter on screen with DebugOrbValue.\r\n"
    "DebugOrb=0\r\n"
    "; The number shown while DebugOrb is on.\r\n"
    "DebugOrbValue=1234\r\n"
    "\r\n"
    "; UI-scene text (menus, EXTRAS, tutorial tips), percent of the 720p size.\r\n"
    "UiTextScale=100\r\n"
    "; Height the UI text is proportioned against (720 matches the HUD canvas).\r\n"
    "UiTextReferenceHeight=720\r\n"
    "\r\n"
    "; Frontend overlay text, percent of the 1440p size; 0 turns it off.\r\n"
    "FrontendTextScale=100\r\n"
    "; Height the frontend labels are proportioned against (1440 = authored).\r\n"
    "FrontendTextReferenceHeight=1440\r\n"
    "; EXTRAS info-box copy, percent of the 720p size; 0 turns it off.\r\n"
    "InfoTextScale=100\r\n"
    "; Height the info-box copy is proportioned against.\r\n"
    "InfoTextReferenceHeight=720\r\n"
    "\r\n"
    "; HUD material brightness (HUDAlpha), percent; 100 = the game's value.\r\n"
    "MaterialBrightness=100\r\n"
    "; HUD authoring height; leave at 720.\r\n"
    "ReferenceHeight=720\r\n"
    "; Main-menu capture aspect divider (750 = owner-locked).\r\n"
    "MenuAspectPerMille=750\r\n"
    "; Main-menu capture horizontal FOV in degrees (45 = owner-locked).\r\n"
    "MenuHFov=45\r\n"
    "; Main-menu face up/down offset, -100..100 (0 = owner-locked).\r\n"
    "MenuFaceY=0\r\n"
    "; Main-menu reflection frame up/down offset, -100..100 (-7 = owner-locked).\r\n"
    "MenuFrameY=-7\r\n"
    "\r\n"
    "; Diagnostics: widgets described in the log on first scale.\r\n"
    "LogFirst=8\r\n"
    "; Log every HUD tile rectangle once.\r\n"
    "LogTiles=0\r\n"
    "; Log every distinct HUD texture draw.\r\n"
    "LogTextures=0\r\n"
    "; Name every caption/text caller and record each text line's geometry.\r\n"
    "LogTextCallers=0\r\n"
    "; Log scale-base adoption around a switch change.\r\n"
    "LogScale=0\r\n";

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
    if (path.empty() || GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        Log(EE_LEVEL_WARN, "hudscale: could not write %s", path.c_str());
        return;
    }
    DWORD written = 0;
    WriteFile(file, kDefaultIni, (DWORD)strlen(kDefaultIni), &written, NULL);
    CloseHandle(file);
    Log(EE_LEVEL_INFO, "hudscale: wrote the default settings to %s", path.c_str());
}

/* Reads a HUD key, falling back to the name it had before the elements were
   named after the game's own classes, so an existing ini keeps working. */
int ReadHudInt(const char* key, const char* legacy, int fallback, const char* ini) {
    const int missing = -123456789;
    int value = GetPrivateProfileIntA("HUD", key, missing, ini);
    if (value == missing && legacy != NULL) {
        value = GetPrivateProfileIntA("HUD", legacy, fallback, ini);
    }
    return value;
}

void LoadSettings(const std::string& path) {
    const char* ini = path.empty() ? NULL : path.c_str();
    g_settings.enabled =
        GetPrivateProfileIntA("HUD", "Enabled", 1, ini) != 0;
    const bool hideHud =
        GetPrivateProfileIntA("HUD", "HideHud", 0, ini) != 0;
    g_settings.hideHud = hideHud;
    /* The master switch stays authoritative: with HUD fixes off the game's
       HUD is drawn exactly as shipped, including no hide. */
    g_hideHud = (g_settings.enabled && hideHud) ? 1u : 0u;
    g_settings.referenceHeight =
        (unsigned)GetPrivateProfileIntA("HUD", "ReferenceHeight", 720, ini);
    g_settings.logFirst =
        (unsigned)GetPrivateProfileIntA("HUD", "LogFirst", 8, ini);
    g_settings.scalePercent =
        (unsigned)GetPrivateProfileIntA("HUD", "ScalePercent", 100, ini);
    g_settings.materialBrightness =
        (unsigned)GetPrivateProfileIntA("HUD", "MaterialBrightness", 100, ini);
    if (g_settings.materialBrightness < 10) {
        g_settings.materialBrightness = 10;
    }
    if (g_settings.materialBrightness > 100) {
        g_settings.materialBrightness = 100;
    }
    g_settings.logTiles =
        GetPrivateProfileIntA("HUD", "LogTiles", 0, ini) != 0;
    g_settings.logTextures =
        GetPrivateProfileIntA("HUD", "LogTextures", 0, ini) != 0;
    g_settings.barIconOffsetX =
        ReadHudInt("BarIconOffsetX", "IconOffsetX", 0, ini);
    if (g_settings.barIconOffsetX < -100) g_settings.barIconOffsetX = -100;
    if (g_settings.barIconOffsetX > 100) g_settings.barIconOffsetX = 100;
    g_settings.barIconOffsetY =
        ReadHudInt("BarIconOffsetY", "IconOffsetY", -10, ini);
    if (g_settings.barIconOffsetY < -100) g_settings.barIconOffsetY = -100;
    if (g_settings.barIconOffsetY > 100) g_settings.barIconOffsetY = 100;
    g_settings.barIconScale = ReadHudInt("BarIconScale", "IconScale", 100, ini);
    if (g_settings.barIconScale < 25) g_settings.barIconScale = 25;
    if (g_settings.barIconScale > 300) g_settings.barIconScale = 300;
    g_settings.textScale =
        (unsigned)GetPrivateProfileIntA("HUD", "TextScale", 100, ini);
    if (g_settings.textScale > 300) {
        g_settings.textScale = 300;
    }
    g_settings.captionDX = GetPrivateProfileIntA("HUD", "CaptionDX", 0, ini);
    if (g_settings.captionDX < -300) g_settings.captionDX = -300;
    if (g_settings.captionDX > 300) g_settings.captionDX = 300;

    /* Frontend capture aspect. 750 / 45 deg is the owner-locked framing;
       keep a wide safety clamp for hand-edited values. */
    {
        int perMille = GetPrivateProfileIntA("HUD", "MenuAspectPerMille", 750, ini);
        if (perMille < 400) perMille = 400;
        if (perMille > 1200) perMille = 1200;
        g_menuCaptureDivider = (float)perMille / 1000.0f;
    }
    {
        int hfov = GetPrivateProfileIntA("HUD", "MenuHFov", 45, ini);
        if (hfov < 10) hfov = 10;
        if (hfov > 150) hfov = 150;
        g_menuHFov = (float)hfov;
    }
    {
        int faceY = GetPrivateProfileIntA("HUD", "MenuFaceY", 0, ini);
        if (faceY < -100) faceY = -100;
        if (faceY > 100) faceY = 100;
        g_menuFaceY = faceY;
    }
    {
        int frameY = GetPrivateProfileIntA("HUD", "MenuFrameY", -7, ini);
        if (frameY < -100) frameY = -100;
        if (frameY > 100) frameY = 100;
        g_menuFrameY = frameY;
    }
    SyncMenuCaptureDivider();
    g_settings.subtitleScale =
        (unsigned)GetPrivateProfileIntA("HUD", "SubtitleScale", 100, ini);
    if (g_settings.subtitleScale < 50) g_settings.subtitleScale = 50;
    if (g_settings.subtitleScale > 300) g_settings.subtitleScale = 300;
    g_settings.tripsStatusScale =
        (unsigned)ReadHudInt("TripsStatusScale", "CornerIconScale", 100, ini);
    if (g_settings.tripsStatusScale < 25) {
        g_settings.tripsStatusScale = 25;
    }
    if (g_settings.tripsStatusScale > 200) {
        g_settings.tripsStatusScale = 200;
    }
    g_settings.overlayScale =
        (unsigned)GetPrivateProfileIntA("HUD", "OverlayScale", 70, ini);
    if (g_settings.overlayScale < 25) {
        g_settings.overlayScale = 25;
    }
    if (g_settings.overlayScale > 200) {
        g_settings.overlayScale = 200;
    }
    g_settings.overlayOffsetX =
        GetPrivateProfileIntA("HUD", "OverlayOffsetX", -12, ini);
    if (g_settings.overlayOffsetX < -25) {
        g_settings.overlayOffsetX = -25;
    }
    if (g_settings.overlayOffsetX > 25) {
        g_settings.overlayOffsetX = 25;
    }
    g_settings.overlayOffsetY =
        GetPrivateProfileIntA("HUD", "OverlayOffsetY", -19, ini);
    if (g_settings.overlayOffsetY < -25) {
        g_settings.overlayOffsetY = -25;
    }
    if (g_settings.overlayOffsetY > 25) {
        g_settings.overlayOffsetY = 25;
    }
    g_settings.overlayIconScale =
        (unsigned)GetPrivateProfileIntA("HUD", "OverlayIconScale", 300, ini);
    if (g_settings.overlayIconScale > 300) {
        g_settings.overlayIconScale = 300;
    }
    g_settings.reticleScale =
        (unsigned)GetPrivateProfileIntA("HUD", "ReticleScale", 100, ini);
    if (g_settings.reticleScale > 300) {
        g_settings.reticleScale = 300;
    }
    g_settings.commandOffsetX =
        GetPrivateProfileIntA("HUD", "CommandOffsetX", 0, ini);
    if (g_settings.commandOffsetX < -25) {
        g_settings.commandOffsetX = -25;
    }
    if (g_settings.commandOffsetX > 25) {
        g_settings.commandOffsetX = 25;
    }
    g_settings.commandOffsetY =
        GetPrivateProfileIntA("HUD", "CommandOffsetY", 0, ini);
    if (g_settings.commandOffsetY < -25) {
        g_settings.commandOffsetY = -25;
    }
    if (g_settings.commandOffsetY > 25) {
        g_settings.commandOffsetY = 25;
    }
    g_settings.uiTextScale =
        (unsigned)GetPrivateProfileIntA("HUD", "UiTextScale", 100, ini);
    if (g_settings.uiTextScale < 50) {
        g_settings.uiTextScale = 50;
    }
    if (g_settings.uiTextScale > 300) {
        g_settings.uiTextScale = 300;
    }
    g_settings.uiTextReferenceHeight =
        (unsigned)GetPrivateProfileIntA("HUD", "UiTextReferenceHeight", 720, ini);
    if (g_settings.uiTextReferenceHeight < 480) {
        g_settings.uiTextReferenceHeight = 480;
    }
    if (g_settings.uiTextReferenceHeight > 2160) {
        g_settings.uiTextReferenceHeight = 2160;
    }
    g_settings.frontendTextScale =
        (unsigned)GetPrivateProfileIntA("HUD", "FrontendTextScale", 100, ini);
    if (g_settings.frontendTextScale > 300) {
        g_settings.frontendTextScale = 300;
    }
    g_settings.frontendTextReferenceHeight =
        (unsigned)GetPrivateProfileIntA("HUD", "FrontendTextReferenceHeight", 1440, ini);
    if (g_settings.frontendTextReferenceHeight < 480) {
        g_settings.frontendTextReferenceHeight = 480;
    }
    if (g_settings.frontendTextReferenceHeight > 4320) {
        g_settings.frontendTextReferenceHeight = 4320;
    }
    g_settings.infoTextScale =
        (unsigned)GetPrivateProfileIntA("HUD", "InfoTextScale", 100, ini);
    if (g_settings.infoTextScale > 300) {
        g_settings.infoTextScale = 300;
    }
    g_settings.infoTextReferenceHeight =
        (unsigned)GetPrivateProfileIntA("HUD", "InfoTextReferenceHeight", 720, ini);
    if (g_settings.infoTextReferenceHeight < 480) {
        g_settings.infoTextReferenceHeight = 480;
    }
    if (g_settings.infoTextReferenceHeight > 4320) {
        g_settings.infoTextReferenceHeight = 4320;
    }
    g_settings.orbTextDX = GetPrivateProfileIntA("HUD", "OrbTextDX", 50, ini);
    g_settings.orbTextDY = GetPrivateProfileIntA("HUD", "OrbTextDY", 39, ini);
    g_settings.debugOrb = GetPrivateProfileIntA("HUD", "DebugOrb", 0, ini) != 0;
    g_settings.debugOrbValue = GetPrivateProfileIntA("HUD", "DebugOrbValue", 1234, ini);
    g_settings.logBlitter =
        GetPrivateProfileIntA("HUD", "LogTextCallers", 0, ini) != 0;
    g_settings.logScale = GetPrivateProfileIntA("HUD", "LogScale", 0, ini) != 0;
    if (g_settings.scalePercent < 10) {
        g_settings.scalePercent = 10;
    }
    if (g_settings.scalePercent > 400) {
        g_settings.scalePercent = 400;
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

/* ---- locating the function, as in exp-022 -------------------------------- */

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

uintptr_t FindWideStringAfter(uintptr_t base, size_t size, uintptr_t start,
                              const wchar_t* text) {
    const size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    const unsigned char* image = (const unsigned char*)base;
    if (bytes > size || start < base || start >= base + size) {
        return 0;
    }
    size_t i = (size_t)(start - base);
    for (; i + bytes <= size; ++i) {
        if (image[i] == (unsigned char)(text[0] & 0xFF) &&
            memcmp(image + i, text, bytes) == 0) {
            return base + i;
        }
    }
    return 0;
}

uintptr_t FindWideString(uintptr_t base, size_t size, const wchar_t* text) {
    return FindWideStringAfter(base, size, base, text);
}

bool LooksLikeExecThunk(uintptr_t address, uintptr_t moduleBase, size_t moduleSize) {
    static const unsigned char kHead[] = {
        0x8B, 0x44, 0x24, 0x04,   /* mov  eax, [esp+4]    */
        0xFF, 0x40, 0x18,         /* inc  [eax+0x18]      */
        0x56, 0x8B, 0xF1          /* push esi; mov esi,ecx */
    };
    if (address < moduleBase || address + sizeof(kHead) >= moduleBase + moduleSize) {
        return false;
    }
    return memcmp((const void*)address, kHead, sizeof(kHead)) == 0;
}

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

/* ---- the tile funnel, and the icon split -----------------------------------
   Every material tile in the HUD ends in one call:

       0075FEA1  call 0x75FC70      __thiscall, canvas in ecx

   with the material on the stack and eight floats above it: X, Y, W, H, U, V,
   UL, VL. Swapping that five-byte call for a five-byte call of our own is the
   whole hook: no relocation, no trampoline, and the caller's stack is
   untouched.

   The shield and plus glyphs are two regions of ONE 4:3 sheet, drawn by a
   single call whose quad maps `uv 0,0 1x0.75` (F-060, F-061). Because it is
   one draw, one offset cannot centre both - they need -36 px and -75 px
   respectively. So when `SplitIcons` is on, that call is replaced by two:
   each glyph is drawn from its own sub-rectangle of the sheet and centred on
   the bar it belongs to.

   The sub-rectangles and sizes are fractions of the quad, so they hold at any
   resolution:

       shield  u 0.0195  v 0.0443  ul 0.0820  vl 0.0964  size 0.0820 x 0.1285
       plus    u 0.0104  v 0.1967  ul 0.1003  vl 0.0820  size 0.1003 x 0.1093

   The bar centres are captured from the bar tiles themselves on the previous
   frame (the atlas is drawn before the bars), so nothing here depends on the
   resolution or on the bar's upgrade slot.
   --------------------------------------------------------------------------- */
typedef void (__fastcall *DrawTileFn)(void* canvas, void* edx, void* material,
                                      float x, float y, float w, float h,
                                      float u, float v, float ul, float vl);

extern "C" {
    void* g_hudCanvas = NULL;
}
DrawTileFn g_realDrawTile = NULL;

/* ---- the diagnostic tile log ---------------------------------------------- */

struct TileSeen {
    unsigned material;
    float    x, y, w, h, u, v, ul, vl;
    unsigned stable;
    bool     logged;
};
const unsigned kMaxTiles = 96;
const unsigned kStableDraws = 20;
TileSeen g_tiles[kMaxTiles];
unsigned g_tileCount = 0;

bool SameRect(const TileSeen& t, void* material, float x, float y, float w, float h,
              float u, float v, float ul, float vl) {
    return t.material == (unsigned)(uintptr_t)material &&
           t.x == x && t.y == y && t.w == w && t.h == h &&
           t.u == u && t.v == v && t.ul == ul && t.vl == vl;
}

void RecordTile(void* material, float x, float y, float w, float h,
                float u, float v, float ul, float vl) {
    if (!material) {
        return;
    }

    TileSeen* pending = NULL;
    for (unsigned i = 0; i < g_tileCount; ++i) {
        if (g_tiles[i].material == (unsigned)(uintptr_t)material && !g_tiles[i].logged) {
            pending = &g_tiles[i];
            break;
        }
    }

    if (!pending) {
        for (unsigned i = 0; i < g_tileCount; ++i) {
            if (g_tiles[i].logged && SameRect(g_tiles[i], material, x, y, w, h, u, v, ul, vl)) {
                return;   /* already reported */
            }
        }
        if (g_tileCount >= kMaxTiles) {
            return;
        }
        pending = &g_tiles[g_tileCount++];
        pending->material = (unsigned)(uintptr_t)material;
        pending->x = x; pending->y = y; pending->w = w; pending->h = h;
        pending->u = u; pending->v = v; pending->ul = ul; pending->vl = vl;
        pending->stable = 1;
        pending->logged = false;
        return;
    }

    if (SameRect(*pending, material, x, y, w, h, u, v, ul, vl)) {
        ++pending->stable;
        if (pending->stable >= kStableDraws) {
            pending->logged = true;
            if (w != 0.0f || h != 0.0f) {
                Log(EE_LEVEL_INFO,
                    "hudscale: tile mat=%08X x=%g y=%g w=%g h=%g uv=%g,%g %gx%g",
                    (unsigned)(uintptr_t)material, x, y, w, h, u, v, ul, vl);
            }
        }
    } else {
        pending->x = x; pending->y = y; pending->w = w; pending->h = h;
        pending->u = u; pending->v = v; pending->ul = ul; pending->vl = vl;
        pending->stable = 1;
    }
}

/* ---- the split ------------------------------------------------------------ */

/* The icon sheet is the SQUARE 576x576 quad that `m_HealthBarIconFE` draws at
   (-30,-96), mapping the top-left 0.75 x 0.75 of its texture. The earlier
   guess - a 4:3 quad mapping 1 x 0.75 - was a different element entirely,
   which is why splitting it changed nothing on screen (F-062). */
bool IsIconAtlas(float w, float h, float u, float v, float ul, float vl) {
    if (w <= 0.0f || h <= 0.0f) {
        return false;
    }
    return ul > 0.73f && ul < 0.77f &&
           vl > 0.73f && vl < 0.77f &&
           u > -0.01f && u < 0.01f &&
           v > -0.01f && v < 0.01f &&
           w - h > -1.0f && w - h < 1.0f;
}

/* The caption re-centre needs the canvas width. UCanvas::SizeX/SizeY are ints,
   not floats - the engine reads them with cvtsi2ss ([ecx+0x60]/[edx+0x64]) -
   and the tile path is the one place with the canvas in hand every frame. */
void NoteCanvasWidth(void* canvas) {
    __try {
        const int width = *(const int*)((const unsigned char*)canvas + 0x60);
        if (width > 0 && width < 16384) {
            if (g_canvasWidth != (unsigned)width) {
                Log(EE_LEVEL_INFO, "hudscale: render canvas is %d px wide", width);
            }
            g_canvasWidth = (unsigned)width;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

/* ---- the Trip radial menu, shaped at draw time ---------------------------
   MKHUD_TripRadialMenu sizes its background to the screen and animates the
   root scale; writing either changes the animation. Its background and its
   eight command icons are the only HUD tiles drawn with default UVs, and they
   are squares: the background is the large one, the icons are small. Shaping
   the tile rectangles leaves every widget field untouched, so the animation
   keeps running and the radius, centre and icon layout stay consistent.

   The ring is shrunk about its own centre, not its top-left, so shrinking it
   no longer pulls it off the character. OverlayOffsetX/Y then move it exactly
   where the character sits. Icons follow the same factor towards the ring's
   centre, so they stay on the new circumference. */
bool IsDefaultTileUV(float u, float v, float ul, float vl) {
    return u > -0.001f && u < 0.001f && v > -0.001f && v < 0.001f &&
           ul > 0.999f && ul < 1.001f && vl > 0.999f && vl < 1.001f;
}

bool g_ringRectValid = false;
bool g_ringDrawValid = false;
float g_ringX = 0.0f, g_ringY = 0.0f;
float g_ringW = 0.0f, g_ringH = 0.0f;
float g_ringDrawX = 0.0f, g_ringDrawY = 0.0f;
float g_ringDrawW = 0.0f, g_ringDrawH = 0.0f;
float g_ringK = 1.0f;
float g_ringOffX = 0.0f, g_ringOffY = 0.0f;
DWORD g_lastRingDraw = 0;
bool g_isRingTile = false;
unsigned g_tileSequence = 0;
unsigned g_ringTileSequence = 0;
void* g_menuBackground = NULL;
void* g_ringIntroMI = NULL;
void* g_ringStaticMI = NULL;
void* g_ringCurrentMI = NULL;
DWORD g_ringOpenTick = 0;

/* The command icons are drawn before the ring background (the background was
   added last), so the ring line crosses the icons. Keep the final icon rect and
   redraw it after the ring, which puts the icon on top and restores the padding
   its own art provides around the silhouette. */
struct CommandIconDraw {
    void* material;
    float x, y, w, h, u, v, ul, vl;
    unsigned sequence;
    bool valid;
};
CommandIconDraw g_commandIconDraws[8];

/* MaterialInstanceConstant::ScalarParameterValues. In this 32-bit UE3 build
   each element is a 28-byte ScalarParameterValue: FName (8), float (4), GUID
   (16). The array header is {Data, Num, Max}. The field offset is not in the
   script, so scan the MI object and validate the entries. */
struct UEScalarName {
    int index;
    int number;
};
struct UEScalarValue {
    UEScalarName name;
    float value;
    unsigned char guid[16];
};
struct RingMaskOriginal {
    UEScalarName name;
    float value;
};
bool g_ringMasksApplied = false;
RingMaskOriginal g_ringMaskOriginal[16];
unsigned g_ringMaskOriginalCount = 0;
bool g_ringMaskOriginalStored = false;
void RestoreRingMasks(void* mi);
extern void* g_ringStaticMI;

bool SetRingScalar(void* mi, UEScalarName name, float value) {
    if (!mi) return false;
    typedef void (__fastcall *SetScalarFn)(void*, void*, UEScalarName, float);
    bool set = false;
    __try {
        void** vt = *(void***)mi;
        if (vt) {
            void* fn = vt[0x1D4 / 4];
            const uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
            const uintptr_t p = (uintptr_t)fn;
            if (fn && p >= base && p < base + 0x02400000) {
                ((SetScalarFn)fn)(mi, NULL, name, value);
                set = true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        set = false;
    }
    return set;
}

bool FindScalarParameterArray(void* mi, unsigned char** data, int* count,
                              int* maximum, unsigned* headerOffset) {
    if (!mi || !data || !count || !maximum || !headerOffset) {
        return false;
    }
    unsigned char* bestData = NULL;
    int bestCount = 0, bestMax = 0;
    unsigned bestOffset = 0;
    int bestScore = -1;
    for (unsigned offset = 0x28; offset < 0x400; offset += 4) {
        __try {
            unsigned char* field = (unsigned char*)mi + offset;
            unsigned char* values = *(unsigned char**)field;
            const int num = *(const int*)(field + 4);
            const int max = *(const int*)(field + 8);
            if (!values || (uintptr_t)values < 0x10000) continue;
            if (num < 1 || num > 64 || max < num || max > 128) continue;
            int plausible = 0;
            int binary = 0;
            for (int i = 0; i < num; ++i) {
                UEScalarValue* e =
                    (UEScalarValue*)(values + (size_t)i * sizeof(UEScalarValue));
                if (e->name.index >= 0 && e->name.index < 0x100000 &&
                    e->name.number >= -1 && e->name.number < 0x10000 &&
                    e->value > -1000.0f && e->value < 1000.0f) {
                    ++plausible;
                }
                if (e->value >= -0.001f && e->value <= 1.001f) {
                    ++binary;
                }
            }
            if (plausible != num) continue;
            const int score = binary * 1000 + num;
            if (score > bestScore) {
                bestScore = score;
                bestData = values;
                bestCount = num;
                bestMax = max;
                bestOffset = offset;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    if (bestScore < 0) return false;
    *data = bestData;
    *count = bestCount;
    *maximum = bestMax;
    *headerOffset = bestOffset;
    return true;
}

/* ---- FName text -----------------------------------------------------------
   The scalar entries store FNames, so the log only has indices. The engine
   name table is a TArray<FNameEntry*> global in the module's writable data;
   find it by shape - a huge pointer array whose first entry is "None" - rather
   than a hardcoded address, then read an entry as ANSI or wide text. This is a
   diagnostic and also lets the ring masks be identified by their real names
   ('1'..'8', set by MKHUD_TripRadialMenu.UpdateMenuMasks). */
void** g_nameTable = NULL;
int g_nameTableCount = 0;
bool g_nameTableTried = false;
DWORD g_nameTableNextAttempt = 0;
bool g_nameTableWarned = false;
unsigned g_fnameTextOffset = 0;   /* 4 or 8, learned from the "None" entry */

bool ReadNameAt(void* entry, char* out, size_t size, unsigned textOffset,
                bool wide) {
    if (!entry || !out || size < 2) {
        return false;
    }
    bool ok = false;
    __try {
        size_t i = 0;
        if (wide) {
            const wchar_t* name =
                (const wchar_t*)((const unsigned char*)entry + textOffset);
            for (; i + 1 < size && name[i] != 0; ++i) {
                const wchar_t c = name[i];
                out[i] = (c >= 32 && c < 127) ? (char)c : '?';
            }
        } else {
            const char* name =
                (const char*)((const unsigned char*)entry + textOffset);
            for (; i + 1 < size && name[i] != 0; ++i) {
                const unsigned char c = (unsigned char)name[i];
                out[i] = (c >= 32 && c < 127) ? (char)c : '?';
            }
        }
        out[i] = 0;
        ok = i > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}

bool ReadFNameEntry(void* entry, char* out, size_t size) {
    if (!entry || !out || size < 2) {
        return false;
    }
    /* The table may place the text at +8 (HashNext then Index) or at +4
       (the 1-bit wide + 31-bit index word). The table scan learns which from
       the first "None" entry; until then try +8. */
    const unsigned textOffset = g_fnameTextOffset ? g_fnameTextOffset : 8;
    bool ok = false;
    __try {
        const unsigned indexWord =
            *(const unsigned*)((const unsigned char*)entry + 4);
        const bool wideFirst = (indexWord & 0x80000000u) != 0;
        ok = ReadNameAt(entry, out, size, textOffset, wideFirst) ||
             ReadNameAt(entry, out, size, textOffset, !wideFirst);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}

bool IsNoneEntryAt(void* entry, unsigned textOffset) {
    char text[16];
    if (ReadNameAt(entry, text, sizeof(text), textOffset, false) &&
        (strcmp(text, "None") == 0 || strcmp(text, "Constants") == 0 ||
         strcmp(text, "ByteProperty") == 0)) {
        return true;
    }
    if (ReadNameAt(entry, text, sizeof(text), textOffset, true) &&
        (strcmp(text, "None") == 0 || strcmp(text, "Constants") == 0 ||
         strcmp(text, "ByteProperty") == 0)) {
        return true;
    }
    return false;
}

bool IsNoneEntry(void* entry) {
    return IsNoneEntryAt(entry, 4) || IsNoneEntryAt(entry, 8);
}

bool ScanWritableSectionForNames(const unsigned char* start, size_t size,
                                 void*** outTable, int* outCount) {
    __try {
        unsigned candidates = 0;
        for (size_t offset = 0; offset + 12 <= size; offset += 4) {
            const unsigned char* p = start + offset;
            void** data = *(void***)p;
            const int count = *(const int*)(p + 4);
            const int maximum = *(const int*)(p + 8);
            if (!data || count < 500 || count > 5000000 ||
                maximum < count || maximum > count + 4000000) {
                continue;
            }
            MEMORY_BASIC_INFORMATION info;
            if (VirtualQuery(data, &info, sizeof(info)) == 0 ||
                info.State != MEM_COMMIT ||
                (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 ||
                info.RegionSize < (SIZE_T)count * sizeof(void*)) {
                continue;
            }
            ++candidates;
            for (int i = 0; i < 8; ++i) {
                void* entry = NULL;
                __try {
                    entry = data[i];
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    entry = NULL;
                }
                if (!entry) {
                    continue;
                }
                if (IsNoneEntryAt(entry, 4) || IsNoneEntryAt(entry, 8)) {
                    g_fnameTextOffset = IsNoneEntryAt(entry, 4) ? 4u : 8u;
                    *outTable = data;
                    *outCount = count;
                    return true;
                }
            }
            if (candidates <= 8) {
                char first[64];
                first[0] = '?';
                first[1] = 0;
                void* entry0 = NULL;
                __try {
                    entry0 = data[0];
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    entry0 = NULL;
                }
                if (entry0) {
                    if (!ReadNameAt(entry0, first, sizeof(first), 8, false) &&
                        !ReadNameAt(entry0, first, sizeof(first), 8, true) &&
                        !ReadNameAt(entry0, first, sizeof(first), 4, false) &&
                        !ReadNameAt(entry0, first, sizeof(first), 4, true)) {
                        first[0] = '?';
                        first[1] = 0;
                    }
                }
                Log(EE_LEVEL_INFO, "hudscale: FName candidate data=%08X count=%d "
                    "max=%d first0=%08X first=%s",
                    (unsigned)(uintptr_t)data, count, maximum,
                    (unsigned)(uintptr_t)entry0, first);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

void FindNameTable() {
    if (g_nameTable) {
        return;
    }
    const DWORD now = GetTickCount();
    if (now < g_nameTableNextAttempt) {
        return;
    }
    g_nameTableNextAttempt = now + 2000;

    const uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
    std::vector<pe::Section> sections;
    if (!pe::GetSections(base, sections)) {
        return;
    }
    for (size_t s = 0; s < sections.size(); ++s) {
        const pe::Section& section = sections[s];
        if ((section.flags & IMAGE_SCN_MEM_WRITE) == 0 ||
            (section.flags & IMAGE_SCN_MEM_READ) == 0) {
            continue;
        }
        void** table = NULL;
        int count = 0;
        if (ScanWritableSectionForNames(
                (const unsigned char*)section.start, section.size,
                &table, &count)) {
            g_nameTable = table;
            g_nameTableCount = count;
            Log(EE_LEVEL_INFO, "hudscale: FName table at %08X (%d names)",
                (unsigned)(uintptr_t)table, count);
            return;
        }
    }
    if (!g_nameTableWarned) {
        g_nameTableWarned = true;
        Log(EE_LEVEL_WARN, "hudscale: FName table not found - parameter names "
            "will stay numeric");
    }
}

const char* ResolveFName(const UEScalarName& name) {
    static char buffer[128];
    buffer[0] = '?';
    buffer[1] = 0;
    if (!g_nameTable) {
        FindNameTable();
    }
    if (!g_nameTable || name.index < 0 || name.index >= g_nameTableCount) {
        return buffer;
    }
    if (!ReadFNameEntry(g_nameTable[name.index], buffer, sizeof(buffer))) {
        buffer[0] = '?';
        buffer[1] = 0;
    }
    return buffer;
}

int FindFNameIndexInRange(const char* name, int start, int end) {
    if (!g_nameTable || !name) {
        return -1;
    }
    if (start < 0) {
        start = 0;
    }
    if (end > g_nameTableCount) {
        end = g_nameTableCount;
    }
    char text[128];
    for (int i = start; i < end; ++i) {
        if (ReadFNameEntry(g_nameTable[i], text, sizeof(text)) &&
            strcmp(text, name) == 0) {
            return i;
        }
    }
    return -1;
}

/* HUDAlpha's runtime FName index. The engine itself builds this FName from the
   UTF-16 literal at RVA 0x1CF7774 inside UpdateWidgetMaterials (0x1229FC0).
   Calling the same FName constructor (0x1B2060) with the same arguments
   returns the index, so the global name table is not needed. */
int g_hudAlphaIndex = -1;
bool g_hudAlphaIndexTried = false;
bool g_barScalarApplied = false;

int ResolveHudAlphaIndex() {
    if (g_hudAlphaIndex >= 0 || g_hudAlphaIndexTried) {
        return g_hudAlphaIndex;
    }
    g_hudAlphaIndexTried = true;
    const uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
    if (!base) {
        return -1;
    }
    typedef void* (__thiscall *FNameCtorFn)(void*, const wchar_t*, int, int);
    FNameCtorFn ctor = (FNameCtorFn)(base + 0x1B2060);
    UEScalarName name;
    name.index = -1;
    name.number = 0;
    __try {
        ctor(&name, (const wchar_t*)(base + 0x1CF7774), 1, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        name.index = -1;
    }
    if (name.index >= 0 && name.index < 0x4000000) {
        g_hudAlphaIndex = name.index;
        Log(EE_LEVEL_INFO, "hudscale: HUDAlpha FName index %d", name.index);
    } else {
        Log(EE_LEVEL_WARN, "hudscale: could not resolve the HUDAlpha FName");
    }

    /* One-time sanity check: UE3 always has "None" at index 0. If that and the
       known material parameters resolve to distinct indices, the constructor
       and the 25495 reading are trustworthy. */
    {
        const wchar_t* probes[4] = { L"None", L"xMultiplier", L"HUDAlpha",
                                     L"Alpha" };
        for (int i = 0; i < 4; ++i) {
            UEScalarName probe;
            probe.index = -1;
            probe.number = 0;
            __try {
                ctor(&probe, probes[i], 1, 1);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                probe.index = -1;
            }
            Log(EE_LEVEL_INFO, "hudscale: FName \"%ls\" = %d:%d", probes[i],
                probe.index, probe.number);
        }
    }
    return g_hudAlphaIndex;
}

/* The bar and glow materials inherit HUDAlpha from their parent material and
   the game overwrites it from UpdateWidgetMaterials, so it is re-applied every
   frame after UpdateTransitions - before the bar draw. */
void ApplyBarMaterialScalars(void* self) {
    if (!self) {
        return;
    }
    /* With the master switch off the brightness is the game's (100). If a lower
       value was already applied, it is written back as 1.0 rather than left. */
    const unsigned brightness =
        g_settings.enabled ? g_settings.materialBrightness : 100u;
    if (brightness >= 100 && !g_barScalarApplied) {
        return;
    }
    const int index = ResolveHudAlphaIndex();
    if (index < 0) {
        return;
    }
    const float value = (float)brightness / 100.0f;

    const unsigned offsets[4] = { 0x1C4, 0x1CC, 0x1D4, 0x1DC };
    int applied = 0;
    for (int i = 0; i < 4; ++i) {
        void* mi = NULL;
        __try {
            mi = *(void**)((unsigned char*)self + offsets[i]);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            mi = NULL;
        }
        if (!mi) {
            continue;
        }
        UEScalarName name;
        name.index = index;
        name.number = 0;
        if (SetRingScalar(mi, name, value)) {
            ++applied;
        }
    }

    if (brightness >= 100) {
        /* Back to the game's own HUDAlpha: stop writing after a successful
           restore so the early-return path is used again from now on. */
        if (applied > 0) {
            g_barScalarApplied = false;
        }
    } else if (!g_barScalarApplied && applied > 0) {
        g_barScalarApplied = true;
        Log(EE_LEVEL_INFO,
            "hudscale: HUDAlpha=%g applied to %d bar/glow materials "
            "(FName index %d)", value, applied, index);
    }
}

/* ---- UI scene object probe ------------------------------------------------
   The menu labels are UIComp_DrawString/UIString, not the HUD tile quads, and
   the menu scene is a 1024x768 canvas stretched to 16:9. This one-shot probe
   walks the GEngine field table and logs the objects that look like the
   viewport/UI interaction/scene client, so the canvas matrix or scene size can
   be targeted without guessing. */
bool ReadablePointer(void* pointer) {
    if (!pointer) {
        return false;
    }
    MEMORY_BASIC_INFORMATION info;
    if (VirtualQuery(pointer, &info, sizeof(info)) == 0) {
        return false;
    }
    return info.State == MEM_COMMIT &&
           (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0;
}

bool LogScalarNameArray(void* object, const char* label) {
    if (!object) {
        return false;
    }
    for (unsigned offset = 0; offset < 0x800; offset += 4) {
        void* data = NULL;
        int count = 0;
        int maximum = 0;
        __try {
            const unsigned char* p = (const unsigned char*)object + offset;
            data = *(void**)p;
            count = *(const int*)(p + 4);
            maximum = *(const int*)(p + 8);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            continue;
        }
        if (!data || count < 2 || count > 64 || maximum < count ||
            maximum > 4096 || !ReadablePointer(data)) {
            continue;
        }
        bool hasXMultiplier = false;
        __try {
            for (int i = 0; i < count; ++i) {
                const UEScalarName* entry =
                    (const UEScalarName*)((const unsigned char*)data +
                                          (size_t)i * sizeof(UEScalarName));
                if (entry->index == 25495) {
                    hasXMultiplier = true;
                    break;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            continue;
        }
        if (!hasXMultiplier) {
            continue;
        }
        Log(EE_LEVEL_INFO, "hudscale: %s scalar-name array object=%08X "
            "field=0x%X count=%d", label, (unsigned)(uintptr_t)object, offset,
            count);
        __try {
            for (int i = 0; i < count; ++i) {
                const UEScalarName* entry =
                    (const UEScalarName*)((const unsigned char*)data +
                                          (size_t)i * sizeof(UEScalarName));
                Log(EE_LEVEL_INFO, "    name[%d] = %d:%d", i, entry->index,
                    entry->number);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        return true;
    }
    return false;
}

bool ProbeObjectForNameArray(void* object, const char* label, int depth,
                             int* budget) {
    if (!object || depth > 4 || !budget || *budget <= 0) {
        return false;
    }
    if (LogScalarNameArray(object, label)) {
        return true;
    }
    for (unsigned offset = 0; offset < 0x200 && *budget > 0; offset += 4) {
        void* pointer = NULL;
        __try {
            pointer = *(void**)((unsigned char*)object + offset);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            continue;
        }
        if (!pointer || !ReadablePointer(pointer) || pointer == object) {
            continue;
        }
        if (depth == 0 && strcmp(label, "healthBar") == 0) {
            Log(EE_LEVEL_INFO, "hudscale: parent field +0x%X -> %08X", offset,
                (unsigned)(uintptr_t)pointer);
        }
        --(*budget);
        if (ProbeObjectForNameArray(pointer, label, depth + 1, budget)) {
            return true;
        }
    }
    return false;
}

void ProbeParentChain(void* object, const char* label) {
    void* current = object;
    for (int depth = 0; depth < 4 && current; ++depth) {
        Log(EE_LEVEL_INFO, "hudscale: %s parent[%d]=%08X", label, depth,
            (unsigned)(uintptr_t)current);
        if (depth == 0 && strcmp(label, "healthBar") == 0) {
            __try {
                for (unsigned offset = 0x30; offset <= 0xD0; offset += 4) {
                    Log(EE_LEVEL_INFO, "    mi +0x%X = %08X", offset,
                        *(unsigned*)((unsigned char*)current + offset));
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        if (LogScalarNameArray(current, label)) {
            return;
        }
        const unsigned parentOffsets[5] = { 0x70, 0x88, 0x38, 0x3C, 0x40 };
        void* parent = NULL;
        unsigned usedOffset = 0;
        for (int i = 0; i < 5; ++i) {
            void* candidate = NULL;
            __try {
                candidate = *(void**)((unsigned char*)current +
                                      parentOffsets[i]);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                candidate = NULL;
            }
            if (candidate && candidate != current &&
                ReadablePointer(candidate)) {
                parent = candidate;
                usedOffset = parentOffsets[i];
                break;
            }
        }
        if (!parent) {
            return;
        }
        Log(EE_LEVEL_INFO, "hudscale: %s parent[%d] via +0x%X = %08X", label,
            depth + 1, usedOffset, (unsigned)(uintptr_t)parent);
        current = parent;
    }
}

void ProbeParentObjects(void* self) {
    if (!self) {
        return;
    }
    static int probes = 0;
    if (probes >= 4) {
        return;
    }
    ++probes;

    const unsigned offsets[4] = { 0x1C4, 0x1CC, 0x1D4, 0x1DC };
    const char* labels[4] = { "healthBar", "shieldBar", "healthGlow",
                              "shieldGlow" };
    for (int i = 0; i < 4; ++i) {
        void* material = NULL;
        __try {
            material = *(void**)((unsigned char*)self + offsets[i]);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            material = NULL;
        }
        if (!material) {
            continue;
        }
        ProbeParentChain(material, labels[i]);
    }
}

const char* ObjectClassName(void* object) {
    static char buffer[96];
    buffer[0] = '?';
    buffer[1] = 0;
    if (!object) {
        return buffer;
    }
    void* objectClass = NULL;
    __try {
        /* This build keeps the UObject Class pointer at +0x30 and the Name
           FName at +0x34 (the widget code reads the class at +0x30). */
        objectClass = *(void**)((unsigned char*)object + 0x30);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return buffer;
    }
    if (!objectClass) {
        return buffer;
    }
    UEScalarName name;
    __try {
        name = *(UEScalarName*)((unsigned char*)objectClass + 0x34);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return buffer;
    }
    const char* text = ResolveFName(name);
    if (text && text[0] && text[0] != '?') {
        strncpy_s(buffer, sizeof(buffer), text, _TRUNCATE);
    }
    return buffer;
}

const char* ObjectName(void* object) {
    static char buffer[96];
    buffer[0] = '?';
    buffer[1] = 0;
    if (!object) {
        return buffer;
    }
    UEScalarName name;
    __try {
        name = *(UEScalarName*)((unsigned char*)object + 0x34);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return buffer;
    }
    const char* text = ResolveFName(name);
    if (text && text[0] && text[0] != '?') {
        strncpy_s(buffer, sizeof(buffer), text, _TRUNCATE);
    }
    return buffer;
}

void ProbeUiGraphOnce() {
    static bool probed = false;
    if (probed) {
        return;
    }
    probed = true;

    const uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
    void* engine = *(void**)(base + 0x02039988u);
    if (!ReadablePointer(engine)) {
        Log(EE_LEVEL_WARN, "hudscale: UI probe could not read GEngine");
        return;
    }
    Log(EE_LEVEL_INFO, "hudscale: UI probe GEngine=%08X class=%s name=%s",
        (unsigned)(uintptr_t)engine, ObjectClassName(engine), ObjectName(engine));
    for (unsigned classOffset = 0; classOffset <= 0x30; classOffset += 4) {
        if (classOffset != 0x0C && classOffset != 0x10 && classOffset != 0x30) {
            continue;
        }
        void* cls = NULL;
        __try {
            cls = *(void**)((unsigned char*)engine + classOffset);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            continue;
        }
        const char* name = "?";
        if (ReadablePointer(cls)) {
            UEScalarName fname;
            __try {
                fname = *(UEScalarName*)((unsigned char*)cls + 0x10);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                fname.index = -1;
                fname.number = 0;
            }
            name = ResolveFName(fname);
        }
        Log(EE_LEVEL_INFO, "hudscale: UI probe engine class@%02X=%08X name=%s",
            classOffset, (unsigned)(uintptr_t)cls, name);
    }

    for (unsigned offset = 0; offset < 0x600; offset += 4) {
        void* target = NULL;
        __try {
            target = *(void**)((unsigned char*)engine + offset);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            break;
        }
        if (!ReadablePointer(target)) {
            continue;
        }
        const char* className = ObjectClassName(target);
        if (!className || className[0] == '?') {
            continue;
        }
        if (strstr(className, "Viewport") || strstr(className, "UI") ||
            strstr(className, "Scene") || strstr(className, "Game") ||
            strstr(className, "Player") || strstr(className, "Interaction")) {
            Log(EE_LEVEL_INFO, "hudscale: GEngine+%03X = %08X class=%s name=%s",
                offset, (unsigned)(uintptr_t)target, className, ObjectName(target));
        }
    }
}

/* The UI canvas matrix is the 1024x768 -> screen transform. At 1440p a 1024x768
   scene gives 2.5 horizontally and 1.875 vertically; a 1024x1024 scene gives
   2.5/1.40625. Log any 2D matrix with one of those scale pairs, so the stretch
   can be corrected without needing the FName table. */
void ProbeUiMatrixOnce() {
    static bool probed = false;
    if (probed) {
        return;
    }
    probed = true;

    const float targets[4][2] = {
        { 2.5f, 1.875f }, { 2.5f, 1.40625f },
        { 3.75f, 2.8125f }, { 3.75f, 2.109375f }
    };
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    unsigned char* cursor = (unsigned char*)info.lpMinimumApplicationAddress;
    unsigned char* limit = (unsigned char*)info.lpMaximumApplicationAddress;
    int logged = 0;

    while (cursor < limit && logged < 24) {
        MEMORY_BASIC_INFORMATION region;
        if (VirtualQuery(cursor, &region, sizeof(region)) == 0) {
            break;
        }
        unsigned char* base = (unsigned char*)region.BaseAddress;
        const size_t size = region.RegionSize;
        if (region.State == MEM_COMMIT &&
            (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0 &&
            region.Type == MEM_PRIVATE && size >= 0x40 &&
            size <= 64u * 1024u * 1024u) {
            unsigned char* end = base + size - 0x40;
            for (unsigned char* p = base; p < end && logged < 24; p += 4) {
                __try {
                    const float m00 = *(const float*)p;
                    const float m01 = *(const float*)(p + 0x04);
                    const float m02 = *(const float*)(p + 0x08);
                    const float m03 = *(const float*)(p + 0x0C);
                    const float m11 = *(const float*)(p + 0x14);
                    const float m12 = *(const float*)(p + 0x18);
                    const float m13 = *(const float*)(p + 0x1C);
                    const float m22 = *(const float*)(p + 0x28);
                    const float m33 = *(const float*)(p + 0x3C);
                    if (m01 != 0.0f || m02 != 0.0f || m03 != 0.0f ||
                        m12 != 0.0f || m13 != 0.0f) {
                        continue;
                    }
                    if (fabsf(m22 - 1.0f) > 0.01f ||
                        fabsf(m33 - 1.0f) > 0.01f) {
                        continue;
                    }
                    for (int t = 0; t < 4; ++t) {
                        if (fabsf(m00 - targets[t][0]) < 0.01f &&
                            (fabsf(m11 - targets[t][1]) < 0.01f ||
                             fabsf(m11 + targets[t][1]) < 0.01f)) {
                            Log(EE_LEVEL_INFO, "hudscale: UI matrix candidate %08X "
                                "scale %g,%g diag %g,%g", (unsigned)(uintptr_t)p,
                                m00, m11, m22, m33);
                            ++logged;
                            break;
                        }
                    }
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    break;
                }
            }
        }
        cursor = base + size;
    }
}

/* MKHUD_TripRadialMenu.UpdateMenuMasks writes scalars named '1'..'8': 1 cuts
   a hole for that command's icon, 0 leaves the ring solid. The game rewrites
   them every frame, so a one-time write is lost; map the entries once, then
   apply the values from the tile path (after the script's own write). */
int g_maskEntry[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
bool g_maskEntriesMapped = false;

void MapMaskEntries(void* mi) {
    if (g_maskEntriesMapped) {
        return;
    }
    unsigned char* data = NULL;
    int count = 0, maximum = 0;
    unsigned headerOffset = 0;
    if (!FindScalarParameterArray(mi, &data, &count, &maximum, &headerOffset)) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        UEScalarValue* e =
            (UEScalarValue*)(data + (size_t)i * sizeof(UEScalarValue));
        const char* text = ResolveFName(e->name);
        if (text[0] >= '1' && text[0] <= '8' && text[1] == 0) {
            g_maskEntry[text[0] - '1'] = i;
        }
    }
    g_maskEntriesMapped = true;
    Log(EE_LEVEL_INFO, "hudscale: ring mask entries: 1=%d 2=%d 3=%d 4=%d "
        "5=%d 6=%d 7=%d 8=%d", g_maskEntry[0], g_maskEntry[1], g_maskEntry[2],
        g_maskEntry[3], g_maskEntry[4], g_maskEntry[5], g_maskEntry[6],
        g_maskEntry[7]);
}

void ApplyVisibleIconMasks(void* mi) {
    if (!mi) {
        return;
    }
    if (!g_maskEntriesMapped) {
        MapMaskEntries(mi);
    }
    if (!g_ringDrawValid) {
        return;
    }

    /* Which of the eight positions has a command icon this frame? The icons
       are drawn just before the background, so their final rects are known
       here. The direction from the ring centre names the mask. */
    const float centreX = g_ringDrawX + g_ringDrawW * 0.5f;
    const float centreY = g_ringDrawY + g_ringDrawH * 0.5f;
    static const float kDirX[8] = { 1.0f, 0.7071f, 0.0f, -0.7071f,
                                    -1.0f, -0.7071f, 0.0f, 0.7071f };
    static const float kDirY[8] = { 0.0f, -0.7071f, -1.0f, -0.7071f,
                                    0.0f, 0.7071f, 1.0f, 0.7071f };
    static const int kDirMask[8] = { 3, 2, 1, 8, 7, 6, 5, 4 };
    unsigned wanted = 0;
    for (unsigned i = 0; i < 8; ++i) {
        const CommandIconDraw& draw = g_commandIconDraws[i];
        if (!draw.valid ||
            g_tileSequence - draw.sequence > 300) {
            continue;
        }
        const float dx = (draw.x + draw.w * 0.5f) - centreX;
        const float dy = (draw.y + draw.h * 0.5f) - centreY;
        const float length = dx * dx + dy * dy;
        if (length < 0.0001f) {
            continue;
        }
        int best = 0;
        float bestDot = -2.0f;
        for (int d = 0; d < 8; ++d) {
            const float dot = (dx * kDirX[d] + dy * kDirY[d]);
            if (dot > bestDot) {
                bestDot = dot;
                best = d;
            }
        }
        wanted |= 1u << (kDirMask[best] - 1);
    }

    unsigned char* data = NULL;
    int count = 0, maximum = 0;
    unsigned headerOffset = 0;
    if (!FindScalarParameterArray(mi, &data, &count, &maximum, &headerOffset)) {
        return;
    }
    unsigned changed = 0;
    for (int digit = 0; digit < 8; ++digit) {
        const int index = g_maskEntry[digit];
        if (index < 0 || index >= count) {
            continue;
        }
        const float target = (wanted & (1u << digit)) ? 1.0f : 0.0f;
        UEScalarValue* e =
            (UEScalarValue*)(data + (size_t)index * sizeof(UEScalarValue));
        if (e->value == target) {
            continue;
        }
        if (!SetRingScalar(mi, e->name, target)) {
            e->value = target;
        }
        ++changed;
    }
    if (changed != 0) {
        static unsigned lastWanted = 0xFFFFFFFFu;
        if (wanted != lastWanted) {
            lastWanted = wanted;
            Log(EE_LEVEL_INFO, "hudscale: ring icon holes %02X (%u mask "
                "writes)", wanted, changed);
        }
    }
}

void ApplyRingMasks(void* mi) {
    if (!mi) return;
    unsigned char* data = NULL;
    int count = 0, maximum = 0;
    unsigned headerOffset = 0;
    if (!FindScalarParameterArray(mi, &data, &count, &maximum, &headerOffset)) {
        Log(EE_LEVEL_INFO, "hudscale: static ring MI %08X has no scalar parameter "
            "array", (unsigned)(uintptr_t)mi);
        return;
    }
    if (!g_ringMaskOriginalStored) {
        g_ringMaskOriginalCount = 0;
        for (int i = 0; i < count && g_ringMaskOriginalCount < 16; ++i) {
            UEScalarValue* e =
                (UEScalarValue*)(data + (size_t)i * sizeof(UEScalarValue));
            if (e->value >= -0.001f && e->value <= 1.001f) {
                g_ringMaskOriginal[g_ringMaskOriginalCount].name = e->name;
                g_ringMaskOriginal[g_ringMaskOriginalCount].value = e->value;
                ++g_ringMaskOriginalCount;
            }
        }
        g_ringMaskOriginalStored = true;
        Log(EE_LEVEL_INFO, "hudscale: stored %u original ring scalar values",
            g_ringMaskOriginalCount);
    }
    Log(EE_LEVEL_INFO, "hudscale: static ring MI %08X scalar array at +0x%X "
        "(num %d max %d)", (unsigned)(uintptr_t)mi, headerOffset, count, maximum);
    for (int i = 0; i < count; ++i) {
        UEScalarValue* e =
            (UEScalarValue*)(data + (size_t)i * sizeof(UEScalarValue));
        Log(EE_LEVEL_INFO, "hudscale:   scalar [%d] name=%d:%d \"%s\" value=%g",
            i, e->name.index, e->name.number, ResolveFName(e->name), e->value);
    }
    /* The values themselves are applied after the script's UpdateMenuMasks
       write, from the tile path (ApplyVisibleIconMasks). */
}

void RestoreRingMasks(void* mi) {
    if (!mi || !g_ringMaskOriginalStored || g_ringMaskOriginalCount == 0) {
        return;
    }
    unsigned restored = 0;
    for (unsigned i = 0; i < g_ringMaskOriginalCount; ++i) {
        if (SetRingScalar(mi, g_ringMaskOriginal[i].name,
                          g_ringMaskOriginal[i].value)) {
            ++restored;
        }
    }
    Log(EE_LEVEL_INFO, "hudscale: restored %u ring scalar values from the "
        "original material", restored);
    g_ringMaskOriginalStored = false;
    g_ringMaskOriginalCount = 0;
    g_ringMasksApplied = false;
}

bool IsOrbMaterial(void* material) {
    if (material == NULL) {
        return false;
    }
    if (material == g_orbTileMaterial) {
        return true;
    }
    for (unsigned i = 0; i < g_orbFlavourCount; ++i) {
        if (material == g_orbFlavourMaterials[i]) {
            return true;
        }
    }
    return false;
}

/* While the radial menu is open, name each default-UV square tile once so the
   command icons and any other square overlay can be identified from the log. */
void LogRadialCandidate(void* material, float x, float y, float w, float h) {
    if (!g_settings.logTiles) {
        return;
    }
    if (GetTickCount() - g_lastRingDraw > 200) {
        return;
    }
    static void* seen[24];
    static unsigned count = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (seen[i] == material) {
            return;
        }
    }
    if (count < 24) {
        seen[count++] = material;
        Log(EE_LEVEL_INFO, "hudscale: radial candidate mat=%08X x=%g y=%g "
            "w=%g h=%g", (unsigned)(uintptr_t)material, x, y, w, h);
    }
}

bool CanvasSize(void* canvas, unsigned* width, unsigned* height) {
    __try {
        const int w = *(const int*)((const unsigned char*)canvas + 0x60);
        const int h = *(const int*)((const unsigned char*)canvas + 0x64);
        if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
            return false;
        }
        *width = (unsigned)w;
        *height = (unsigned)h;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void ScaleTripRadialTile(void* canvas, void* material,
                         float* x, float* y, float* w, float* h,
                         float u, float v, float ul, float vl) {
    g_isRingTile = false;
    if (IsOrbMaterial(material)) {
        return;   /* the tech-orb counter keeps the HUD's own scaling */
    }
    /* The eight command icons are matched by material, not by UV or shape:
       they arrive as ordinary square 153x153 pixel tiles at the centre of the
       wheel, while the ring background is a stretched 540x400 tile. */
    const int iconIndex = CommandIconIndex(material);
    if (iconIndex < 0 && !IsDefaultTileUV(u, v, ul, vl)) {
        return;
    }

    unsigned canvasW = 0, canvasH = 0;
    if (!CanvasSize(canvas, &canvasW, &canvasH)) {
        return;
    }

    /* The HUD canvas is authored 1280x720 and mapped to the whole viewport, so
       its X and Y scales are only equal at 16:9. A square tile therefore
       arrives stretched by scaleX/scaleY on a wider screen, and the old
       `*w == *h` test rejected the ring and its command icons outright. Undo
       the stretch in the authored width first, then test squareness: the same
       factor also keeps the ring a circle when it is drawn. */
    const float scaleX = (float)canvasW / 1280.0f;
    const float scaleY = (float)canvasH / 720.0f;
    const float aspectComp = (scaleX > 0.0f) ? (scaleY / scaleX) : 1.0f;

    if (iconIndex < 0 && fabsf(*w * aspectComp - *h) > 1.0f) {
        return;   /* a ring tile must be square once the stretch is removed */
    }
    if (*w <= 8.0f) {
        return;
    }

    LogRadialCandidate(material, *x, *y, *w, *h);

    const float k = (float)g_settings.overlayScale / 100.0f;
    const float offX = (float)g_settings.overlayOffsetX / 100.0f * canvasW;
    const float offY = (float)g_settings.overlayOffsetY / 100.0f * canvasH;
    const float cx = *x + *w * 0.5f;
    const float cy = *y + *h * 0.5f;

    if (*w >= 200.0f && iconIndex < 0) {
        bool isRing = false;
        for (unsigned i = 0; i < g_ringMaterialCount; ++i) {
            if (g_ringMaterials[i] == material) {
                isRing = true;
                break;
            }
        }
        if (!isRing) {
            /* A large default-UV square that is not the radial background is
               some other effect (the Trip threatened/damage circle, for
               example). Keep it only if it sits in the middle of the screen;
               the status effects live in the bottom-left corner. */
            unsigned guardW = 0, guardH = 0;
            if (!CanvasSize(canvas, &guardW, &guardH) ||
                cx < guardW * 0.20f || cx > guardW * 0.80f ||
                cy < guardH * 0.20f || cy > guardH * 0.80f) {
                return;
            }
        }
        /* The intro ring material has no per-command mask; only the static
           material has '1'..'8'. If the game is still drawing the intro after
           the 0.5 s fade, switch CurrentMI to the static instance ourselves so
           the command gaps exist. */
        const DWORD ringNow = GetTickCount();
        if (ringNow - g_lastRingDraw > 200) {
            g_ringOpenTick = ringNow;
            g_ringMasksApplied = false;
        }
        if (g_menuBackground && g_ringStaticMI) {
            void* ringCurrent = NULL;
            __try {
                ringCurrent = *(void**)((unsigned char*)g_menuBackground + 0x180);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                ringCurrent = NULL;
            }
            static void* loggedCurrent = (void*)-1;
            if (ringCurrent != loggedCurrent) {
                loggedCurrent = ringCurrent;
                Log(EE_LEVEL_INFO, "hudscale: menu background current MI %08X "
                    "(intro %08X, static %08X)", (unsigned)(uintptr_t)ringCurrent,
                    (unsigned)(uintptr_t)g_ringIntroMI,
                    (unsigned)(uintptr_t)g_ringStaticMI);
            }
            if (ringCurrent != NULL && ringCurrent != g_ringStaticMI &&
                ringNow - g_ringOpenTick > 700) {
                __try {
                    *(void**)((unsigned char*)g_menuBackground + 0x180) =
                        g_ringStaticMI;
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                }
                static bool forcedLogged = false;
                if (!forcedLogged) {
                    forcedLogged = true;
                    Log(EE_LEVEL_INFO, "hudscale: ring switched to the static "
                        "material after the intro (masks active)");
                }
            }
            if (ringCurrent == g_ringStaticMI && g_ringStaticMI) {
                if (!g_ringMasksApplied) {
                    g_ringMasksApplied = true;
                    ApplyRingMasks(g_ringStaticMI);
                }
                /* The script rewrites the masks every frame in its own
                   RenderSelf. Apply ours here, inside the ring's draw, so the
                   last write before rendering is the one that cuts the holes. */
                ApplyVisibleIconMasks(g_ringStaticMI);
            }
        }
        static void* loggedRingMaterial = (void*)-1;
        if (material != loggedRingMaterial) {
            loggedRingMaterial = material;
            Log(EE_LEVEL_INFO, "hudscale: ring tile material %08X (intro %08X, "
                "static %08X)", (unsigned)(uintptr_t)material,
                (unsigned)(uintptr_t)g_ringIntroMI,
                (unsigned)(uintptr_t)g_ringStaticMI);
        }

        /* The ring background. Remember the authored rect and factor for the
           icons, which are drawn either just before or just after it. */
        g_ringX = *x;
        g_ringY = *y;
        g_ringW = *w;
        g_ringH = *h;
        g_ringK = k;
        g_ringOffX = offX;
        g_ringOffY = offY;
        g_ringRectValid = true;
        g_lastRingDraw = GetTickCount();

        /* The tile rect is already in final pixels: the game scaled the
           authored 1200x1200 square non-uniformly (540x400 at 2.4:1). Use the
           height for both axes so the ring is a circle again. */
        const float nw = *h * k;
        const float nh = *h * k;
        *x = cx - nw * 0.5f + offX;
        *y = cy - nh * 0.5f + offY;
        *w = nw;
        *h = nh;
        g_ringDrawX = *x;
        g_ringDrawY = *y;
        g_ringDrawW = nw;
        g_ringDrawH = nh;
        g_ringDrawValid = true;
        g_isRingTile = true;
        g_ringTileSequence = g_tileSequence;

        static bool logged = false;
        if (!logged) {
            logged = true;
            Log(EE_LEVEL_INFO, "hudscale: Trip radial tile %gx%g at %g,%g; "
                "ring %u%%, offset %d,%d%%, icons %s",
                g_ringW, g_ringH, g_ringX, g_ringY,
                g_settings.overlayScale, g_settings.overlayOffsetX,
                g_settings.overlayOffsetY,
                g_settings.overlayIconScale == 0 ? "follow ring" : "own scale");
        }
        return;
    }

    if (iconIndex < 0) {
        return;
    }
    if (!g_ringDrawValid) {
        return;
    }
    if (GetTickCount() - g_lastRingDraw > 150) {
        return;   /* the menu is closed; leave ordinary HUD squares alone */
    }

    /* The command icon is an overlay on the locator disc: use its authored
       MenuPosition only as a fraction inside the authored 600x600 ring tile,
       then place it on the ring's actual draw rect. This follows the ring even
       when the ring is world-anchored, and it is one transform, not a
       screen-space transform plus a second one around the ring. */
    static const float kTileX = 0.265625f;
    static const float kTileY = 0.08333f;
    static const float kTileW = 600.0f / 1280.0f;
    static const float kTileH = 600.0f / 720.0f;
    static const float kFallbackMenuPositions[8][2] = {
        { 0.5000f, 0.1875f }, { 0.6242f, 0.2791f },
        { 0.6757f, 0.5000f }, { 0.6242f, 0.7208f },
        { 0.5000f, 0.8125f }, { 0.3757f, 0.7208f },
        { 0.3242f, 0.5000f }, { 0.3757f, 0.2791f }
    };
    const unsigned index = (unsigned)iconIndex;
    const float baseX = (g_commandBaseValid && index < 8)
                            ? g_commandBase[index][0]
                            : kFallbackMenuPositions[index][0];
    const float baseY = (g_commandBaseValid && index < 8)
                            ? g_commandBase[index][1]
                            : kFallbackMenuPositions[index][1];
    const float relativeX = (baseX - kTileX) / kTileW;
    const float relativeY = (baseY - kTileY) / kTileH;

    float iconPct = g_settings.overlayIconScale == 0
                        ? (float)g_settings.overlayScale
                        : (float)g_settings.overlayIconScale;
    /* Command icons arrive as a fixed ~153.5 px engine tile at every
       resolution, while the ring scales with the canvas height. Scale the
       icon percentage by the aspect family's recorded reference height so
       the stored 300% reference keeps the same icon-to-screen ratio at
       every resolution. 300% is the default on every preset including 4K,
       and the slider value stays editable and honoured at 4K too (F-283):
         16:9 / 16:10 -> canvasH / 2160 (recorded 3840x2160 look; at 4K this
           is the stored value itself):
           300% -> 100/150/200/300% at 720p/1080p/1440p/4K,
           300% -> 111/167/222/333% at 800p/1200p/1600p/2400p
           (same 21.32% of screen height tile rect);
         21:9 (aspect >= 2.1) -> canvasH / 2160 as well (owner-approved
           default, F-280: matches the 4K 16:9 look; the earlier F-279
           variant used H/1600 for the recorded 3840x1600 look):
           300% -> 100% at 1680x720, 150% at 2560x1080, 200% at 3440x1440,
           222.2% at 3840x1600 (same 21.32% of screen height tile rect). */
    if (canvasW > 0 &&
        ((unsigned long long)canvasW * 9ull ==
             (unsigned long long)canvasH * 16ull ||
         (unsigned long long)canvasW * 10ull ==
             (unsigned long long)canvasH * 16ull)) {
        iconPct *= (float)canvasH / 2160.0f;
    } else if (canvasW > 0 &&
               (unsigned long long)canvasW * 10ull >=
                   (unsigned long long)canvasH * 21ull) {
        iconPct *= (float)canvasH / 2160.0f;
    }
    /* The incoming icon rect is already in final pixels (153x153 at 21:9), so
       the percentage applies to it directly. Scaling by canvasH/720 here would
       double-scale it and is why the control looked inert. */
    const float nw = *h * (iconPct / 100.0f);
    const float nh = *h * (iconPct / 100.0f);
    static bool iconSizeLogged = false;
    if (!iconSizeLogged) {
        iconSizeLogged = true;
        Log(EE_LEVEL_INFO, "hudscale: command icon tile %gx%g -> %gx%g "
            "(icon %.0f%%, canvas %ux%u)", *w, *h, nw, nh, iconPct, canvasW,
            canvasH);
    }
    const float commandX =
        (float)g_settings.commandOffsetX / 100.0f * canvasW;
    const float commandY =
        (float)g_settings.commandOffsetY / 100.0f * canvasH;
    const float ncx = g_ringDrawX + relativeX * g_ringDrawW + commandX;
    const float ncy = g_ringDrawY + relativeY * g_ringDrawH + commandY;
    *x = ncx - nw * 0.5f;
    *y = ncy - nh * 0.5f;
    *w = nw;
    *h = nh;

    if (index < 8) {
        CommandIconDraw& draw = g_commandIconDraws[index];
        draw.material = material;
        draw.x = *x;
        draw.y = *y;
        draw.w = *w;
        draw.h = *h;
        draw.u = u;
        draw.v = v;
        draw.ul = ul;
        draw.vl = vl;
        draw.sequence = g_tileSequence;
        draw.valid = true;
    }

    static bool loggedIcon = false;
    if (!loggedIcon) {
        loggedIcon = true;
        Log(EE_LEVEL_INFO, "hudscale: command icon overlay index %u ring "
            "%g,%g %gx%g relative %.3f,%.3f size %gx%g",
            index, g_ringDrawX, g_ringDrawY, g_ringDrawW, g_ringDrawH,
            relativeX, relativeY, nw, nh);
    }
}

void RedrawCommandIcons(void* canvas, void* edx) {
    if (!g_realDrawTile) {
        return;
    }
    for (unsigned i = 0; i < 8; ++i) {
        const CommandIconDraw& draw = g_commandIconDraws[i];
        if (!draw.valid || draw.sequence >= g_ringTileSequence ||
            g_ringTileSequence - draw.sequence > 300) {
            continue;
        }
        g_realDrawTile(canvas, edx, draw.material, draw.x, draw.y, draw.w,
                       draw.h, draw.u, draw.v, draw.ul, draw.vl);
    }
}

/* The aim reticle is the only square HUD tile drawn at the canvas centre. It is
   not attached to the widget tree, so it never receives the HUD scale factor and
   stays a fixed pixel size at every resolution. */
bool IsCentreReticle(void* canvas, float x, float y, float w, float h) {
    if (w < 4.0f || w > 256.0f || h < 4.0f || h > 256.0f) {
        return false;
    }
    if (w > h + 1.0f || h > w + 1.0f) {
        return false;
    }
    unsigned cw = 0, ch = 0;
    if (!CanvasSize(canvas, &cw, &ch) || cw == 0 || ch == 0) {
        return false;
    }
    const float cx = x + w * 0.5f;
    const float cy = y + h * 0.5f;
    const float dx = (cx - (float)cw * 0.5f) / (float)cw;
    const float dy = (cy - (float)ch * 0.5f) / (float)ch;
    return dx > -0.06f && dx < 0.06f && dy > -0.06f && dy < 0.06f;
}

void __fastcall TileDetour(void* canvas, void* edx, void* material,
                           float x, float y, float w, float h,
                           float u, float v, float ul, float vl) {
    if (g_hideUi) {
        return;
    }
    bool ringTile = false;
    ++g_tileSequence;

    /* Tell the D3D10 overlay that a HUD tile is queued. The game is
       single-threaded, so the next D3D10 draws are this canvas flush. */
    if (canvas != NULL && canvas == g_hudCanvas) {
        SetActiveCanvas(canvas);
        MarkHudDraw(w, h);
    }

    /* One-time UCanvas dump while the real draw path is active. exp-024's
       +0x68 is not a live FCanvas here; find the render-target/SceneView fields
       from the object itself. */
    static bool loggedCanvas = false;
    if (!loggedCanvas && canvas != NULL && canvas == g_hudCanvas) {
        loggedCanvas = true;
        Log(EE_LEVEL_INFO, "hudscale: UCanvas dump %08X (tile mat %08X)",
            (unsigned)(uintptr_t)canvas, (unsigned)(uintptr_t)material);
        __try {
            for (unsigned off = 0; off <= 0x80; off += 4) {
                const unsigned raw = *(const unsigned*)((const unsigned char*)canvas + off);
                float f = 0.0f;
                memcpy(&f, &raw, sizeof(f));
                Log(EE_LEVEL_INFO, "hudscale:   canvas +0x%02X = %08X (%g)",
                    off, raw, f);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    if (canvas != NULL && canvas == g_hudCanvas) {
        NoteCanvasWidth(canvas);
        if (g_hideHud) {
            static bool loggedHide = false;
            if (!loggedHide) {
                loggedHide = true;
                Log(EE_LEVEL_INFO, "hudscale: hide - skipping the HUD tile draws");
            }
            return;
        }
        if (g_settings.logTiles) {
            RecordTile(material, x, y, w, h, u, v, ul, vl);
        }
        if (g_settings.enabled && g_settings.reticleScale > 0 &&
            IsCentreReticle(canvas, x, y, w, h)) {
            float hudFactor = 1.0f;
            if (g_hudCanvasHeight > 0.0f && g_settings.referenceHeight > 0) {
                hudFactor = (g_hudCanvasHeight / (float)g_settings.referenceHeight) *
                            (g_settings.scalePercent / 100.0f);
            }
            const float scale = hudFactor * (g_settings.reticleScale / 100.0f);
            const float cx = x + w * 0.5f;
            const float cy = y + h * 0.5f;
            const float nw = w * scale;
            const float nh = h * scale;
            static unsigned loggedReticle = 0;
            if (loggedReticle != (unsigned)(uintptr_t)material) {
                loggedReticle = (unsigned)(uintptr_t)material;
                Log(EE_LEVEL_INFO, "hudscale: reticle scaled mat=%08X %gx%g -> %gx%g (x%g, %u%%)",
                    (unsigned)(uintptr_t)material, w, h, nw, nh, scale,
                    g_settings.reticleScale);
            }
            if (g_realDrawTile) {
                g_realDrawTile(canvas, edx, material,
                               cx - nw * 0.5f, cy - nh * 0.5f, nw, nh, u, v, ul, vl);
            }
            return;
        }
        if (g_settings.enabled) {
            ScaleTripRadialTile(canvas, material, &x, &y, &w, &h, u, v, ul, vl);
        }
        ringTile = g_isRingTile;
        if (g_settings.enabled && IsIconAtlas(w, h, u, v, ul, vl)) {
            /* Move the sheet as a whole. Both glyphs shift together, so each
               stays a little off its bar - but the artwork, including the glow,
               is exactly the game's own, with nothing to clip. */
            static bool reported = false;
            if (!reported) {
                reported = true;
                Log(EE_LEVEL_INFO, "hudscale: icons drawn as one sheet, offset "
                    "%d,%d%%, scale %d%%, HUD %u%%",
                    g_settings.barIconOffsetX, g_settings.barIconOffsetY,
                    g_settings.barIconScale, g_settings.scalePercent);
            }
            const float dx = (float)g_settings.barIconOffsetX / 100.0f * w;
            const float dy = (float)g_settings.barIconOffsetY / 100.0f * h;
            const float scale = (float)g_settings.barIconScale / 100.0f;
            const float sw = w * scale;
            const float sh = h * scale;
            g_realDrawTile(canvas, edx, material,
                           x + (w - sw) * 0.5f + dx, y + (h - sh) * 0.5f + dy,
                           sw, sh, u, v, ul, vl);
            return;
        }
    }

    if (g_realDrawTile) {
        g_realDrawTile(canvas, edx, material, x, y, w, h, u, v, ul, vl);
        if (ringTile) {
            RedrawCommandIcons(canvas, edx);
        }
    }
}

bool InstallTileProbe() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        return false;
    }

    const size_t imageSize = ModuleImageSize(mainModule);
    if (imageSize == 0) {
        return false;
    }

    /* This entry stores the function *body* directly rather than a thunk, and
       the name occurs twice in the image, so every occurrence and every pointer
       to it is tried. A candidate is accepted only when its first 0x400 bytes
       contain exactly one tile call. */
    const wchar_t* kDrawMaterialTileName = L"intUCanvasexecDrawMaterialTile";
    const unsigned char* image = (const unsigned char*)mainModule;
    unsigned char* site = NULL;
    uintptr_t search = mainModule;
    for (int attempt = 0; attempt < 4 && !site; ++attempt) {
        const uintptr_t name = FindWideStringAfter(mainModule, imageSize, search,
                                                   kDrawMaterialTileName);
        if (!name) {
            break;
        }
        search = name + 2;
        for (size_t i = 0; i + 8 <= imageSize && !site; i += 4) {
            if (*(const uint32_t*)(image + i) != (uint32_t)name) {
                continue;
            }
            uintptr_t function = 0;
            memcpy(&function, image + i + 4, 4);
            if (function < mainModule || function >= mainModule + imageSize) {
                continue;
            }
            unsigned char* candidate = (unsigned char*)function;
            unsigned char* found = NULL;
            unsigned matches = 0;
            for (unsigned k = 0; k + 11 <= 0x400; ++k) {
                unsigned char* p = candidate + k;
                if (p[0] == 0xE8 && p[5] == 0xF3 && p[6] == 0x0F && p[7] == 0x10 &&
                    p[8] == 0x44 && p[9] == 0x24 && p[10] == 0x28) {
                    ++matches;
                    if (!found) {
                        found = p;
                    }
                }
            }
            if (matches == 1) {
                site = found;
                break;
            }
        }
    }
    if (!site) {
        Log(EE_LEVEL_ERROR, "hudscale: could not find the tile call inside "
            "DrawMaterialTile - the tile log and the icon split are off");
        return false;
    }

    int32_t relative = 0;
    memcpy(&relative, site + 1, 4);
    void* target = (void*)(site + 5 + relative);
    if ((uintptr_t)target < mainModule || (uintptr_t)target >= mainModule + imageSize) {
        Log(EE_LEVEL_ERROR, "hudscale: the tile call points outside the game (%p)",
            target);
        return false;
    }

    unsigned char patch[5];
    patch[0] = 0xE8;
    int32_t forward = (int32_t)((unsigned char*)&TileDetour - (site + 5));
    memcpy(patch + 1, &forward, 4);

    g_realDrawTile = (DrawTileFn)target;
    if (!hook::WriteBytes(site, patch, 5)) {
        Log(EE_LEVEL_ERROR, "hudscale: could not write the tile call at %08X",
            (unsigned)(uintptr_t)site);
        g_realDrawTile = NULL;
        return false;
    }

    Log(EE_LEVEL_INFO, "hudscale: tile call hooked at %08X -> %08X (RVA %08X)",
        (unsigned)(uintptr_t)site, (unsigned)(uintptr_t)target,
        (unsigned)((uintptr_t)target - mainModule));
    return true;
}



/* ---- HUD text -------------------------------------------------------------
   Every Canvas string goes through `UCanvas::DrawText`, whose non-clipped path
   ends in one call:

       0076D038  call 0x76C630     __thiscall, the canvas in ecx

   with the scale pair as the first two stack arguments: `[esp]` is XScale and
   `[esp+4]` is YScale (the `.uc` declares them as the two optional floats after
   `Text` and `CR`). The catch is that most call sites pass nothing, so the
   engine's own default of 1.0 arrives here and the text is drawn at the font's
   fixed pixel size however large the screen is.

   This scales the pair by `TextScale` percent of the HUD factor, and only when
   both are exactly 1.0 - a call site that passes its own scale (the D-pad ammo
   numbers do) is already sizing itself and must not be multiplied again.

   Anchors are a known limitation: right-aligned text (the orb counter uses
   `DrawTextRA`, which offsets by the *unscaled* measured width) grows to the
   right of its anchor rather than staying centred on it. That is why this is
   one knob and not a blanket "fix text": judge it per element. */
extern "C" {
    float g_textFactor = 1.0f;
    void* g_realTextHelper = NULL;
}

const unsigned kTextHookBytes = 5;   /* the call itself */

/* Declared ahead of the assembly below, which refers to them by name. */
extern "C" {
    extern float g_textX, g_textY;
    extern unsigned g_textPath;
    extern unsigned g_textFont;
    extern void NoteTextPair();
    extern void NoteTextHidden();
}

extern "C" void NoteTextHidden() {
    static bool loggedHide = false;
    if (!loggedHide) {
        loggedHide = true;
        Log(EE_LEVEL_INFO, "hudscale: hide - skipping the HUD text draws");
    }
}

extern "C" __declspec(naked) void TextDetour() {
    __asm {
        push eax
        push ecx
        /* Photo mode: drop every canvas string, whatever canvas it targets. */
        cmp dword ptr [g_hideUi], 0
        je text_ui_visible
        pop ecx
        pop eax
        ret 0x24
    text_ui_visible:
        /* Hide the HUD's plain Canvas.DrawText strings (health numbers, orb
           count, prompts). Subtitles and cutscene captions use their own
           paths, so they stay. The helper at the hooked call was entered with
           nine pushed dwords and cleans them with `ret 0x24`; emulate exactly
           that when skipping, or the caller's stack stays 0x1C too high. */
        mov eax, dword ptr [esp]          /* saved ecx: the canvas */
        cmp eax, dword ptr [g_hudCanvas]
        jne text_visible
        cmp dword ptr [g_hideHud], 0
        je text_visible
        call NoteTextHidden
        pop ecx
        pop eax
        ret 0x24
    text_visible:
        /* The call is made with four further values already pushed
           (`push ecx / edx / eax / 1` at 0x76D031-0x76D034), so at this point
           YScale is [esp+28] and XScale is [esp+32] - not +12/+16, which is
           what the first version read (it logged 1 and 4, the integer 1 and a
           small pointer, as denormal floats). */
        movss xmm0, dword ptr [esp + 32]
        movss dword ptr [g_textX], xmm0
        movss xmm0, dword ptr [esp + 28]
        movss dword ptr [g_textY], xmm0
        mov dword ptr [g_textPath], 0
        mov eax, dword ptr [esp + 24]
        mov dword ptr [g_textFont], eax
        call NoteTextPair

        mov eax, dword ptr [esp + 32]
        cmp eax, 0x3F800000          /* 1.0f */
        jne pass
        mov eax, dword ptr [esp + 28]
        cmp eax, 0x3F800000
        jne pass
        movss xmm0, dword ptr [esp + 32]
        mulss xmm0, dword ptr [g_textFactor]
        movss dword ptr [esp + 32], xmm0
        movss xmm0, dword ptr [esp + 28]
        mulss xmm0, dword ptr [g_textFactor]
        movss dword ptr [esp + 28], xmm0
    pass:
        pop ecx
        pop eax
        jmp dword ptr [g_realTextHelper]
    }
}

/* ---- the clipped text path (subtitles) ------------------------------------
   Canvas.DrawText has two draws: the plain one (hooked above) and a clipped one
   for text that passes a RenderInfo, which is what the subtitle system uses.
   The clipped call is the other call in the same function, preceded by
   `push ecx`, and its two floats are computed rather than the 1.0 default -
   so this build only records them. Once their meaning is known they can be
   scaled the same way. */
extern "C" {
    void* g_realClippedText = NULL;
    float g_clippedX = 0.0f, g_clippedY = 0.0f;
    /* shared with the plain path below */
    float g_textX = 0.0f, g_textY = 0.0f;
    unsigned g_textPath = 0;
    unsigned g_textCalls[2] = { 0, 0 };
    unsigned g_textFont = 0;   /* the pointer pushed just before the pair */
}

/* Every distinct (path, XScale, YScale) is logged once, with a call count, so
   a run that contains subtitles shows exactly what the UI renderer passes and
   whether it uses one of these two paths at all. */
struct TextPair { unsigned path; float x, y; unsigned font; };
TextPair g_textPairs[32];
unsigned g_textPairCount = 0;

extern "C" void NoteTextPair() {
    const unsigned path = g_textPath & 1;
    g_textCalls[path]++;
    for (unsigned i = 0; i < g_textPairCount; ++i) {
        if (g_textPairs[i].path == path && g_textPairs[i].x == g_textX &&
            g_textPairs[i].y == g_textY && g_textPairs[i].font == g_textFont) {
            return;
        }
    }
    if (g_textPairCount < 32) {
        g_textPairs[g_textPairCount].path = path;
        g_textPairs[g_textPairCount].x = g_textX;
        g_textPairs[g_textPairCount].y = g_textY;
        g_textPairs[g_textPairCount].font = g_textFont;
        ++g_textPairCount;
        Log(EE_LEVEL_INFO, "hudscale: %s text scale %g,%g font/arg %08X",
            path ? "clipped" : "plain", g_textX, g_textY, g_textFont);
    }
}

extern "C" void NoteClippedPair() {
    g_textX = g_clippedX;
    g_textY = g_clippedY;
    g_textPath = 1;
    NoteTextPair();
}

extern "C" __declspec(naked) void ClippedTextDetour() {
    __asm {
        push eax
        push ecx
        /* Three values are pushed before the pair here (`push ebx / edx / ecx`
           at 0x76CF9E-0x76CFCB), so Y is [esp+24] and X is [esp+28]. */
        movss xmm0, dword ptr [esp + 28]
        movss dword ptr [g_clippedX], xmm0
        movss xmm0, dword ptr [esp + 24]
        movss dword ptr [g_clippedY], xmm0
        call NoteClippedPair
        pop ecx
        pop eax
        jmp dword ptr [g_realClippedText]
    }
}

bool InstallTextScale() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        return false;
    }
    const size_t imageSize = ModuleImageSize(mainModule);
    if (imageSize == 0) {
        return false;
    }

    /* The same call shape appears twice in the image; bound the search to
       Canvas.DrawText's own body, resolved by name through the exec table. */
    const wchar_t* kDrawTextName = L"intUCanvasexecDrawText";
    const unsigned char* image = (const unsigned char*)mainModule;
    unsigned char* site = NULL;
    uintptr_t search = mainModule;

    for (int attempt = 0; attempt < 4 && !site; ++attempt) {
        const uintptr_t name = FindWideStringAfter(mainModule, imageSize, search,
                                                   kDrawTextName);
        if (!name) {
            break;
        }
        search = name + 2;
        for (size_t i = 0; i + 8 <= imageSize && !site; i += 4) {
            if (*(const uint32_t*)(image + i) != (uint32_t)name) {
                continue;
            }
            uintptr_t function = 0;
            memcpy(&function, image + i + 4, 4);
            if (function < mainModule || function >= mainModule + imageSize) {
                continue;
            }
            unsigned char* candidate = (unsigned char*)function;
            unsigned char* found = NULL;
            unsigned matches = 0;
            for (unsigned k = 0; k + 7 <= 0x400; ++k) {
                unsigned char* q = candidate + k;
                if (q[0] == 0xE8 && q[5] == 0x39 && q[6] == 0x7C && q[7] == 0x24) {
                    ++matches;
                    if (!found) {
                        found = q;
                    }
                }
            }
            if (matches == 1) {
                site = found;
                break;
            }
        }
    }
    if (!site) {
        Log(EE_LEVEL_ERROR, "hudscale: could not find the text draw call inside "
            "Canvas.DrawText - text scaling is off");
        return false;
    }

    int32_t relative = 0;
    memcpy(&relative, site + 1, 4);
    void* target = (void*)(site + 5 + relative);
    if ((uintptr_t)target < mainModule || (uintptr_t)target >= mainModule + imageSize) {
        Log(EE_LEVEL_ERROR, "hudscale: the text call points outside the game");
        return false;
    }

    unsigned char patch[5];
    patch[0] = 0xE8;
    int32_t forward = (int32_t)((unsigned char*)&TextDetour - (site + 5));
    memcpy(patch + 1, &forward, 4);

    g_realTextHelper = target;
    if (!hook::WriteBytes(site, patch, 5)) {
        Log(EE_LEVEL_ERROR, "hudscale: could not write the text call at %08X",
            (unsigned)(uintptr_t)site);
        g_realTextHelper = NULL;
        return false;
    }

    Log(EE_LEVEL_INFO, "hudscale: text draw hooked at %08X -> %08X (RVA %08X), "
        "TextScale %u%%", (unsigned)(uintptr_t)site, (unsigned)(uintptr_t)target,
        (unsigned)((uintptr_t)target - mainModule), g_settings.textScale);

    /* The clipped path: locate the `push ecx; call` earlier in the same
       function and record what it passes.

       This hook only feeds the diagnostic log (it has never fired in normal
       play: subtitles take a different path), so it is installed only when
       LogTextCallers=1 - normal runs leave the game's code alone. `51 E8` can
       also occur inside other instructions, so the match must be unambiguous:
       if the window holds more than one candidate, nothing is patched. */
    unsigned char* clippedSite = NULL;
    if (!g_settings.logBlitter) {
        Log(EE_LEVEL_INFO, "hudscale: clipped text recorder not installed "
            "(diagnostic only; LogTextCallers=0)");
        return true;
    }
    unsigned clippedMatches = 0;
    for (int offset = -0x200; offset <= 0x200; ++offset) {
        unsigned char* q = site + offset;
        if (q[0] == 0x51 && q[1] == 0xE8) {
            int32_t rel = 0;
            memcpy(&rel, q + 2, 4);
            const uintptr_t tgt = (uintptr_t)(q + 6) + (uintptr_t)rel;
            if (tgt >= mainModule && tgt < mainModule + imageSize &&
                tgt != (uintptr_t)target) {
                ++clippedMatches;
                if (!clippedSite) {
                    clippedSite = q + 1;
                    g_realClippedText = (void*)tgt;
                }
            }
        }
    }
    if (clippedMatches > 1) {
        Log(EE_LEVEL_WARN, "hudscale: %u candidate clipped text calls near %08X "
            "- ambiguous, not hooking", clippedMatches,
            (unsigned)(uintptr_t)site);
        clippedSite = NULL;
        g_realClippedText = NULL;
    }
    if (clippedSite && g_realClippedText) {
        unsigned char cpatch[5];
        cpatch[0] = 0xE8;
        int32_t cfwd = (int32_t)((unsigned char*)&ClippedTextDetour - (clippedSite + 5));
        memcpy(cpatch + 1, &cfwd, 4);
        if (hook::WriteBytes(clippedSite, cpatch, 5)) {
            Log(EE_LEVEL_INFO, "hudscale: clipped text recorded at %08X -> %08X",
                (unsigned)(uintptr_t)clippedSite,
                (unsigned)(uintptr_t)g_realClippedText);
        } else {
            g_realClippedText = NULL;
        }
    } else if (clippedMatches == 0) {
        Log(EE_LEVEL_WARN, "hudscale: no clipped text call found near %08X",
            (unsigned)(uintptr_t)site);
    }

    return true;
}

/* ---- subtitle text --------------------------------------------------------
   Subtitles do not go through UCanvas::DrawText (F-071). They end in the thin
   wrapper at `0x76F7E0`, which measures the string, centres it, and calls the
   glyph blitter `0x76B480` with ScaleX = ScaleY = 1.0 hard-coded.

   The hook sits on the store that hands the centred X to the blitter:

       0076F87E  F3 0F 11 0C 24   movss [esp], xmm1

   At that instruction `xmm0` still holds the half-width used to centre the
   string and `xmm1` holds the centred X, while the two outgoing scales are at
   `[esp+0x14]` (X) and `[esp+0x18]` (Y). So the transform is:

       scaleX *= k;  scaleY *= k;  xmm1 -= xmm0 * (k - 1)

   The last term keeps the string centred: without it the text would still
   start at the old left edge and grow to the right.

   Note that this wrapper has 23 call sites, 15 of them subtitle passes; the
   rest is other centred text, which is why this is a switch (100 = untouched)
   rather than always on. Also note a bitmap font resampled above 100% is
   softer, not crisper. */
extern "C" {
    float g_subScale = 1.0f;
    float g_subScaleMinusOne = 0.0f;
    float g_oneValue = 1.0f;
    void* g_subTrampoline = NULL;
}

const char* kSubtitlePattern =
    "F3 0F 5C C8 F3 0F 11 0C 24 51 E8";   /* subss xmm1,xmm0; movss [esp],xmm1; push ecx; call */

extern "C" __declspec(naked) void SubtitleScaleDetour() {
    __asm {
        movss xmm2, dword ptr [g_subScale]
        ucomiss xmm2, dword ptr [g_oneValue]
        je skip
        movss xmm3, dword ptr [esp + 0x14]
        mulss xmm3, xmm2
        movss dword ptr [esp + 0x14], xmm3
        movss xmm3, dword ptr [esp + 0x18]
        mulss xmm3, xmm2
        movss dword ptr [esp + 0x18], xmm3
        movss xmm3, dword ptr [g_subScaleMinusOne]
        mulss xmm3, xmm0
        subss xmm1, xmm3
    skip:
        jmp dword ptr [g_subTrampoline]
    }
}

bool InstallSubtitleScale() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        return false;
    }

    uintptr_t hits[4] = { 0 };
    const unsigned count = g_api->ScanModule(mainModule, kSubtitlePattern, hits, 4);
    if (count != 1) {
        Log(EE_LEVEL_ERROR, "hudscale: the subtitle pattern matched %u places "
            "(expected 1) - subtitle scaling is off", count);
        return false;
    }

    unsigned char* site = (unsigned char*)hits[0] + 4;   /* the movss itself */
    if (site[0] != 0xF3 || site[1] != 0x0F || site[2] != 0x11 || site[3] != 0x0C) {
        Log(EE_LEVEL_ERROR, "hudscale: %08X is not the expected store - subtitle "
            "scaling is off", (unsigned)(uintptr_t)site);
        return false;
    }

    void* trampoline = hook::InstallJmpHook(site, (void*)&SubtitleScaleDetour, 5);
    if (!trampoline) {
        Log(EE_LEVEL_ERROR, "hudscale: could not hook the subtitle store at %08X",
            (unsigned)(uintptr_t)site);
        return false;
    }
    g_subTrampoline = trampoline;
    Log(EE_LEVEL_INFO, "hudscale: subtitle store hooked at %08X (RVA %08X), "
        "SubtitleScale %u%%", (unsigned)(uintptr_t)site,
        (unsigned)((uintptr_t)site - mainModule), g_settings.subtitleScale);
    return true;
}

/* ---- subtitle font choice -------------------------------------------------
   [Engine.Engine] SubtitleFontName is the FString at GEngine+0x80 and the
   loaded UFont* is GEngine+0x7C. The fields at +0x40..+0x78 are the four
   engine font names (Tiny/Small/Medium/Large), which is why the subtitle name
   is just after them.

   Writing that FString while the game runs is not persistent: the engine saves
   its own copy at exit and overwrites the change (F-170). The panel therefore
   stores the choice as `[HUD] SubtitleFont` in hudscale.ini, and the loader
   rewrites the saved `SubtitleFontName=` line in MonkeyEngine.ini before the
   engine reads it on the next launch. This module only reads the engine value
   for the diagnostic log and as the fallback when no panel choice is set. */
const wchar_t* kSubtitleEurostile = L"Frontend_Skins.Eurostile30";
const wchar_t* kSubtitleOriginal = L"MonkeyFonts.BasicFont";
const char* kSubtitleEurostileA = "Frontend_Skins.Eurostile30";
const char* kSubtitleOriginalA = "MonkeyFonts.BasicFont";

bool SubtitleFontStorage(void** engine, wchar_t** data, int* num, int* max) {
    const uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
    __try {
        void* gengine = *(void**)(base + 0x02039988u);
        if (!gengine) {
            return false;
        }
        wchar_t* text = *(wchar_t**)((unsigned char*)gengine + 0x80);
        const int length = *(int*)((unsigned char*)gengine + 0x84);
        const int capacity = *(int*)((unsigned char*)gengine + 0x88);
        if (!text || length < 1 || length > 256 || capacity < length) {
            return false;
        }
        *engine = gengine;
        *data = text;
        *num = length;
        *max = capacity;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadSubtitleFontName(wchar_t* out, int count) {
    if (!out || count < 2) {
        return false;
    }
    out[0] = 0;
    void* engine = NULL;
    wchar_t* data = NULL;
    int num = 0, max = 0;
    if (!SubtitleFontStorage(&engine, &data, &num, &max)) {
        return false;
    }
    int n = num - 1;
    if (n > count - 1) {
        n = count - 1;
    }
    for (int i = 0; i < n; ++i) {
        out[i] = data[i];
    }
    out[n] = 0;
    return true;
}

/* The panel's saved choice, or empty when it has never been set. */
bool ReadSubtitleFontSetting(char* out, int count) {
    if (!out || count < 2 || g_iniPath.empty()) {
        return false;
    }
    out[0] = 0;
    GetPrivateProfileStringA("HUD", "SubtitleFont", "", out, count,
                             g_iniPath.c_str());
    return out[0] != 0;
}

int SubtitleFontChoice() {
    char stored[128];
    if (ReadSubtitleFontSetting(stored, (int)sizeof(stored))) {
        if (_stricmp(stored, kSubtitleEurostileA) == 0) {
            return 0;
        }
        if (_stricmp(stored, kSubtitleOriginalA) == 0) {
            return 1;
        }
        return -1;
    }

    /* No panel choice yet: the game's original font is the default. */
    return 1;
}

/* ---- UI scene text (menus, EXTRAS, tutorial tips) -------------------------
   UIComp_DrawString::RenderString builds the final glyph scale as
   style.TextScale * AutoScale and overwrites the incoming FRenderParameters
   Scaling at 0x7809B5/0x7809C6. The font pixels therefore stay fixed while
   the UI layout grows with the resolution. The hook below sits on the two
   stores of that final scale (pattern + 0x12 = 0x780B08) and multiplies both
   values before they are written; the next instruction is at pattern + 0x24
   (0x780B1A), so both original stores are skipped. This is the path that draws
   UIScene/UILabel text, not UCanvas::DrawText and not the subtitle wrapper. */
extern "C" {
    float g_uiTextFactor = 1.0f;
    void* g_uiTextResume = NULL;
    unsigned g_uiTextHits = 0;
}

const char* kUiTextPattern =
    "F3 0F 59 8C 24 8C 00 00 00 "
    "F3 0F 59 84 24 90 00 00 00 "
    "F3 0F 11 8C 24 8C 00 00 00 "
    "F3 0F 11 84 24 90 00 00 00";

extern "C" __declspec(naked) void UiTextScaleDetour() {
    __asm {
        inc dword ptr [g_uiTextHits]
        mulss xmm1, dword ptr [g_uiTextFactor]
        mulss xmm0, dword ptr [g_uiTextFactor]
        movss dword ptr [esp + 0x8C], xmm1
        movss dword ptr [esp + 0x90], xmm0
        jmp dword ptr [g_uiTextResume]
    }
}

bool InstallUiTextScale() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        return false;
    }
    uintptr_t hits[2] = { 0 };
    const unsigned count = g_api->ScanModule(mainModule, kUiTextPattern, hits, 2);
    if (count != 1) {
        Log(EE_LEVEL_ERROR, "hudscale: the UI text pattern matched %u places "
            "(expected 1) - UI scene text scaling is off", count);
        return false;
    }
    unsigned char* site = (unsigned char*)hits[0] + 0x12;
    g_uiTextResume = (void*)(hits[0] + 0x24);
    unsigned char jump[5] = { 0xE9, 0, 0, 0, 0 };
    const int32_t relative =
        (int32_t)((unsigned char*)&UiTextScaleDetour - (site + 5));
    memcpy(jump + 1, &relative, 4);
    if (!hook::WriteBytes(site, jump, sizeof(jump))) {
        Log(EE_LEVEL_ERROR, "hudscale: could not hook UI text scaling at %08X",
            (unsigned)(uintptr_t)site);
        return false;
    }
    Log(EE_LEVEL_INFO, "hudscale: UI text scale hooked at %08X (RVA %08X), "
        "resume %08X", (unsigned)(uintptr_t)site,
        (unsigned)((uintptr_t)site - mainModule), (unsigned)(uintptr_t)g_uiTextResume);
    return true;
}

/* ---- the real UI label path ------------------------------------------------
   The 0x780B08 hook is never reached for UIScene labels. The PC UI object
   renderer calls 0x803DE0, which calls the tile/text renderer at 0x76AA10 with
   a quad. Only the call made from 0x803F1A (return 0x803F1F) is the UI label
   text; other 0x76AA10 callers are left alone. At entry the width and height
   are the fourth and fifth float arguments ([esp+0x10]/[esp+0x14]); the detour
   scales those two only, so the position stays anchored. */
extern "C" {
    float g_uiTileFactor = 1.0f;
    /* The configured divider (750 = the owner-approved framing). The patched
       frontend capture projection does not read this directly but
       g_menuCaptureDividerLive below, which is this value while the master
       switch is on and 1.0 while it is off. */
    float g_menuCaptureDivider = 0.75f;
    /* Read by the patched frontend capture projection (see
       InstallMenuCaptureAspect). The capture surface is square, so the stock
       code (yScale / width * height) equals a divide by 1.0. */
    float g_menuCaptureDividerLive = 1.0f;
    /* Horizontal FOV in degrees for the capture camera (see
       InstallMenuProjectionHook). */
    float g_menuHFov = 45.0f;
    /* Menu face vertical shift in -100..100 units (100 = +0.5 NDC up). */
    int g_menuFaceY = 0;
    /* Main-menu reflection frame shift in -100..100 units (positive = frame
       up, revealing more forehead/hair). Applied live by display.asi to the
       reflection quad's VS transform. -7 is the owner-locked default. */
    int g_menuFrameY = -7;
    void* g_uiTileTrampoline = NULL;
    unsigned g_uiTileReturn = 0;
    unsigned g_uiTileHits = 0;
    unsigned g_uiTileUiHits = 0;
    unsigned g_uiFontMaterial = 0;
    unsigned g_uiScaleTextTile = 0;
}

/* The patched projection reads g_menuCaptureDividerLive. With the master
   switch off that must reproduce the stock projection (a divide by 1.0 on the
   square capture surface), so the menu character is the game's own. */
void SyncMenuCaptureDivider() {
    g_menuCaptureDividerLive =
        g_settings.enabled ? g_menuCaptureDivider : 1.0f;
}

const char* kUiTilePattern = "55 8B EC 83 E4 F0 6A FF 68 C8 DD 96 01";

/* Read-only probe over the tile renderer: identifies every distinct caller and
   the quad it draws. This is how we find the text class that the EXTRAS column
   and button prompts actually use. */
/* The D3D10 overlay plugin exposes a marker for Canvas/HUD tile draws. In D3D9
   the module is absent (or .off), so this resolves to nothing and the marker
   stays null. */
typedef void (__cdecl *MarkHudFn)(float, float);
MarkHudFn g_markHud = NULL;
bool g_markHudResolved = false;

void MarkHudDraw(float width, float height) {
    if (!g_markHudResolved) {
        g_markHudResolved = true;
        HMODULE module = GetModuleHandleA("d3d10diag.asi");
        if (module) {
            g_markHud = (MarkHudFn)GetProcAddress(module, "EED3D10MarkHud");
        }
    }
    if (g_markHud) {
        g_markHud(width, height);
    }
}

typedef void (__cdecl *SetActiveCanvasFn)(void*);
SetActiveCanvasFn g_setActiveCanvas = NULL;
bool g_setActiveCanvasResolved = false;

void SetActiveCanvas(void* canvas) {
    if (!g_setActiveCanvasResolved) {
        g_setActiveCanvasResolved = true;
        HMODULE module = GetModuleHandleA("d3d10diag.asi");
        if (module) {
            g_setActiveCanvas = (SetActiveCanvasFn)GetProcAddress(
                module, "EED3D10SetActiveCanvas");
        }
    }
    if (g_setActiveCanvas) {
        g_setActiveCanvas(canvas);
    }
}

typedef void (__cdecl *SetActiveFCanvasFn)(void*);
SetActiveFCanvasFn g_setActiveFCanvas = NULL;
bool g_setActiveFCanvasResolved = false;

void SetActiveFCanvas(void* fcanvas) {
    if (!g_setActiveFCanvasResolved) {
        g_setActiveFCanvasResolved = true;
        HMODULE module = GetModuleHandleA("d3d10diag.asi");
        if (module) {
            g_setActiveFCanvas = (SetActiveFCanvasFn)GetProcAddress(
                module, "EED3D10SetActiveFCanvas");
        }
        Log(EE_LEVEL_INFO, "hudscale: SetActiveFCanvas module=%08X fn=%08X",
            (unsigned)(uintptr_t)module,
            (unsigned)(uintptr_t)g_setActiveFCanvas);
    }
    if (g_setActiveFCanvas) {
        g_setActiveFCanvas(fcanvas);
    }
}

/* HUD tiles are drawn into the HDR target before tonemap on the D3D10 path, so
   their bright values clip to white. Scaling the tile's draw colour at the
   engine level keeps the authored green/teal and lets the tonemap preserve it.
   The scale is applied from a cached base so a persistent canvas colour cannot
   compound frame after frame. */
const int kMaxHudTileColors = 64;

struct HudTileColor {
    unsigned material;
    unsigned char base[16];
    unsigned char last[16];
    unsigned size;
    bool valid;
};

HudTileColor g_hudTileColors[kMaxHudTileColors];
int g_hudTileColorCount = 0;
unsigned g_hudTileColorLogs = 0;

void ScaleHudTileColor(unsigned colourPointer, unsigned material,
                       float width, float height) {
    if (!colourPointer || width <= 0.0f || height <= 0.0f) {
        return;
    }
    /* Full-width strips, backgrounds and menu captures are left alone. */
    if (width > 1600.0f || height > 900.0f) {
        return;
    }
    if (width * height >= 500000.0f) {
        return;
    }

    unsigned char* bytes = (unsigned char*)colourPointer;
    __try {
        float first = 0.0f;
        memcpy(&first, bytes, 4);
        const bool linear = first >= 0.0f && first <= 1.0f;
        const unsigned size = linear ? 16u : 4u;

        HudTileColor* entry = NULL;
        for (int i = 0; i < g_hudTileColorCount; ++i) {
            if (g_hudTileColors[i].material == material) {
                entry = &g_hudTileColors[i];
                break;
            }
        }
        if (!entry) {
            if (g_hudTileColorCount >= kMaxHudTileColors) {
                return;
            }
            entry = &g_hudTileColors[g_hudTileColorCount++];
            entry->material = material;
            entry->size = 0;
            entry->valid = false;
        }

        if (!entry->valid || entry->size != size ||
            memcmp(bytes, entry->last, size) != 0) {
            memcpy(entry->base, bytes, size);
            entry->size = size;
            entry->valid = true;
        }

        memcpy(bytes, entry->base, size);
        if (linear) {
            float* values = (float*)bytes;
            values[0] *= 0.5f;
            values[1] *= 0.5f;
            values[2] *= 0.5f;
        } else {
            bytes[0] = (unsigned char)(bytes[0] / 2);
            bytes[1] = (unsigned char)(bytes[1] / 2);
            bytes[2] = (unsigned char)(bytes[2] / 2);
        }
        memcpy(entry->last, bytes, size);

        if (g_hudTileColorLogs < 8) {
            Log(EE_LEVEL_INFO,
                "hudscale: tile colour material=%08X linear=%d scaled to 50%%",
                material, linear ? 1 : 0);
            ++g_hudTileColorLogs;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

unsigned g_hudMaterialScalarLogs = 0;
unsigned g_seenHudMaterials[64];
int g_seenHudMaterialCount = 0;

bool MarkHudMaterialSeen(unsigned material) {
    for (int i = 0; i < g_seenHudMaterialCount; ++i) {
        if (g_seenHudMaterials[i] == material) {
            return false;
        }
    }
    if (g_seenHudMaterialCount >= 64) {
        return false;
    }
    g_seenHudMaterials[g_seenHudMaterialCount++] = material;
    return true;
}

void LogHudMaterialScalars(unsigned material, float width, float height) {
    if (!material) {
        return;
    }
    unsigned char* data = NULL;
    int count = 0;
    int maximum = 0;
    unsigned headerOffset = 0;
    if (!FindScalarParameterArray((void*)material, &data, &count, &maximum,
                                  &headerOffset) ||
        !data || count <= 0) {
        Log(EE_LEVEL_INFO,
            "hudscale: material %08X W=%g H=%g has no scalar array",
            material, width, height);
        return;
    }
    Log(EE_LEVEL_INFO,
        "hudscale: material %08X W=%g H=%g scalars=%d header=%u",
        material, width, height, count, headerOffset);
    const int limit = count < 16 ? count : 16;
    for (int i = 0; i < limit; ++i) {
        const UEScalarValue* entry =
            (const UEScalarValue*)(data + (size_t)i * sizeof(UEScalarValue));
        Log(EE_LEVEL_INFO, "    scalar[%d] name=%d:%d \"%s\" value=%g", i,
            entry->name.index, entry->name.number, ResolveFName(entry->name),
            entry->value);
    }
}

extern "C" void NoteTileCall(const unsigned* p) {
    __try {
        /* Final safety gate: with the master switch off, no HUD/UI text or tile
           path may keep a scaled factor, even if the last settings reload
           happened in a menu where HUD widgets were not updating. */
        if (!g_settings.enabled) {
            g_uiTextFactor = 1.0f;
            g_uiTileFactor = 1.0f;
            g_textFactor = 1.0f;
            g_subScale = 1.0f;
            g_subScaleMinusOne = 0.0f;
            g_captionOneMinusK = 0.0f;
            g_captionDX = 0.0f;
            RestoreRingMasks(g_ringStaticMI);
        }
        const unsigned ret = p[0];
        const unsigned item = p[1];
        SetActiveFCanvas((void*)(uintptr_t)item);
        const float x = *(const float*)&p[2];
        const float y = *(const float*)&p[3];
        const float w = *(const float*)&p[4];
        const float h = *(const float*)&p[5];
        const float u = *(const float*)&p[6];
        const float v = *(const float*)&p[7];
        const float ul = *(const float*)&p[8];
        const float vl = *(const float*)&p[9];
        const unsigned colour = p[10];
        const unsigned material = p[11];
        /* Tile-colour scaling is disabled: it dimmed menu highlights but not
           the HUD bars. The bars use the material xMultiplier below. */
        if (material != 0 && w >= 40.0f && w <= 800.0f &&
            h >= 4.0f && h <= 120.0f && MarkHudMaterialSeen(material)) {
            LogHudMaterialScalars(material, w, h);
        }

        /* Diagnostic for the EXTRAS panel: the generic tile log is capped, and
           the blue panel is a large quad that can fall past it. Record every
           large quad once, with its full rect and UV, while LogTextCallers is
           on. Read-only. */
        if (g_settings.logBlitter &&
            (w > 400.0f || h > 400.0f || w * h > 120000.0f)) {
            static struct {
                unsigned mat, x, y, w, h;
            } big[96];
            static unsigned bigCount = 0;
            const unsigned bx = (unsigned)(x + 0.5f);
            const unsigned by = (unsigned)(y + 0.5f);
            const unsigned bw = (unsigned)(w + 0.5f);
            const unsigned bh = (unsigned)(h + 0.5f);
            bool bigKnown = false;
            for (unsigned i = 0; i < bigCount; ++i) {
                if (big[i].mat == material && big[i].x == bx &&
                    big[i].y == by && big[i].w == bw && big[i].h == bh) {
                    bigKnown = true;
                    break;
                }
            }
            if (!bigKnown && bigCount < 96) {
                big[bigCount].mat = material;
                big[bigCount].x = bx;
                big[bigCount].y = by;
                big[bigCount].w = bw;
                big[bigCount].h = bh;
                ++bigCount;
                Log(EE_LEVEL_INFO, "hudscale: large quad ret=%08X mat=%08X "
                    "col=%08X X=%g Y=%g W=%g H=%g U=%g V=%g UL=%g VL=%g",
                    ret, material, colour, x, y, w, h, u, v, ul, vl);
            }
        }

        /* UI text is drawn as wide, short pre-rendered line quads from the
           UnUserInterface blit (for example 398x24 and 512x48 with varied UV).
           The angular selection/highlighter is drawn as roughly square varied
           quads (56x66, 118x120) and must not be scaled. Set a per-draw flag
           for the detour; the font atlas is logged only for confirmation. */
        const bool variedUV =
            !(u <= 0.001f && v <= 0.001f && ul >= 0.999f && vl >= 0.999f);
        const bool textLine = variedUV && h >= 8.0f && h <= 80.0f &&
                              w >= h * 4.0f && w <= 1600.0f;
        /* These wide/short quads are the decorative frames and underlines
           around the labels, not the glyphs. Keep the probe for diagnostics,
           but do not scale them: the labels belong to UIComp_DrawString/UIString
           and need the UI scene/font path instead. */
        g_uiScaleTextTile = 0u;
        (void)textLine;

        if (ret == g_uiTileReturn && material != 0 && textLine) {
            static struct {
                unsigned material;
                unsigned count;
            } candidates[24];
            static unsigned candidateCount = 0;
            bool known = false;
            for (unsigned i = 0; i < candidateCount; ++i) {
                if (candidates[i].material == material) {
                    ++candidates[i].count;
                    if (candidates[i].count >= 12 && g_uiFontMaterial == 0) {
                        g_uiFontMaterial = material;
                        Log(EE_LEVEL_INFO, "hudscale: UI text-line material %08X "
                            "selected after %u wide/short quads", material,
                            candidates[i].count);
                    }
                    known = true;
                    break;
                }
            }
            if (!known && candidateCount < 24) {
                candidates[candidateCount].material = material;
                candidates[candidateCount].count = 1;
                ++candidateCount;
            }
        }

        static unsigned seen[512][4];
        static unsigned count = 0;
        const unsigned k2 = material;
        const unsigned k3 =
            (unsigned)(w * 2) ^ ((unsigned)(h * 2) << 8) ^
            ((unsigned)(u * 64) << 16) ^ ((unsigned)(v * 64) << 24);
        for (unsigned i = 0; i < count; ++i) {
            if (seen[i][0] == ret && seen[i][1] == k2 &&
                seen[i][2] == k3 && seen[i][3] == colour) {
                return;
            }
        }
        if (count >= 512) {
            return;
        }
        seen[count][0] = ret;
        seen[count][1] = k2;
        seen[count][2] = k3;
        seen[count][3] = colour;
        ++count;
        Log(EE_LEVEL_INFO, "hudscale: tile caller ret=%08X item=%08X "
            "mat=%08X col=%08X X=%g Y=%g W=%g H=%g U=%g V=%g UL=%g VL=%g",
            ret, item, material, colour, x, y, w, h, u, v, ul, vl);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

extern "C" __declspec(naked) void UiTileTextDetour() {
    __asm {
        inc dword ptr [g_uiTileHits]
        pushad
        mov eax, esp
        add eax, 32
        push eax
        call NoteTileCall
        add esp, 4
        popad

        push eax
        /* Photo mode: collapse every UI tile (menu panels, labels drawn as
           pre-rendered line quads, button glyphs) to zero size. The args are
           (ret, item, x, y, w, h, ...) at [esp], so after this push w is
           [esp+0x14] and h is [esp+0x18]. */
        cmp dword ptr [g_hideUi], 0
        je hide_done
        mov dword ptr [esp + 0x14], 0
        mov dword ptr [esp + 0x18], 0
    hide_done:
        mov eax, dword ptr [esp + 4]
        cmp eax, dword ptr [g_uiTileReturn]
        jne pass
        cmp dword ptr [g_uiScaleTextTile], 0
        je pass
        movss xmm0, dword ptr [esp + 0x14]
        mulss xmm0, dword ptr [g_uiTileFactor]
        movss dword ptr [esp + 0x14], xmm0
        movss xmm0, dword ptr [esp + 0x18]
        mulss xmm0, dword ptr [g_uiTileFactor]
        movss dword ptr [esp + 0x18], xmm0
    pass:
        pop eax
        jmp dword ptr [g_uiTileTrampoline]
    }
}

bool InstallUiTileTextScale() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        return false;
    }
    uintptr_t hits[4] = { 0 };
    const unsigned count = g_api->ScanModule(mainModule, kUiTilePattern, hits, 4);
    if (count == 0) {
        Log(EE_LEVEL_ERROR, "hudscale: the UI tile pattern was not found - UI "
            "label text scaling is off");
        return false;
    }
    void* site = NULL;
    for (unsigned i = 0; i < count; ++i) {
        if (hits[i] >= mainModule && (hits[i] - mainModule) < 0x800000) {
            site = (void*)hits[i];
            break;
        }
    }
    if (!site) {
        Log(EE_LEVEL_ERROR, "hudscale: no primary UI tile renderer below 0x800000");
        return false;
    }
    g_uiTileReturn = (unsigned)(mainModule + 0x9AEFE5);
    void* trampoline = hook::InstallJmpHook(site, (void*)&UiTileTextDetour, 6);
    if (!trampoline) {
        Log(EE_LEVEL_ERROR, "hudscale: could not hook the UI tile renderer at %08X",
            (unsigned)(uintptr_t)site);
        return false;
    }
    g_uiTileTrampoline = trampoline;
    Log(EE_LEVEL_INFO, "hudscale: UI tile text hooked at %08X (RVA %08X), "
        "caller %08X", (unsigned)(uintptr_t)site,
        (unsigned)((uintptr_t)site - mainModule), g_uiTileReturn);
    return true;
}

/* ---- read-only probe: the texture-font renderer ---------------------------
   The 0x76AA10 tiles are generic texture quads; the UI label string is drawn
   by the texture-font renderer at 0x9B1A80, one glyph tile per character. This
   probe records the item passed to it and the first fields of that item, so the
   per-draw scale pair can be identified before any write is attempted. */
extern "C" {
    void* g_uiFontProbeTrampoline = NULL;
}

const char* kUiFontPattern = "55 8B EC 83 E4 F0 6A FF 68 50 4D 96 01";

extern "C" void NoteUiFontCall(const unsigned* p) {
    __try {
        const unsigned ret = p[0];
        const unsigned item = p[1];
        if (item == 0) {
            return;
        }
        static unsigned seen[32];
        static unsigned count = 0;
        for (unsigned i = 0; i < count; ++i) {
            if (seen[i] == item) {
                return;
            }
        }
        if (count >= 32) {
            return;
        }
        seen[count++] = item;
        const unsigned* fields = (const unsigned*)(uintptr_t)item;
        Log(EE_LEVEL_INFO, "hudscale: UI font probe ret=%08X item=%08X "
            "fields %08X %08X %08X %08X %08X %08X %08X %08X",
            ret, item, fields[0], fields[1], fields[2], fields[3],
            fields[4], fields[5], fields[6], fields[7]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

extern "C" __declspec(naked) void UiFontProbeDetour() {
    __asm {
        pushad
        mov eax, esp
        add eax, 32
        push eax
        call NoteUiFontCall
        add esp, 4
        popad
        jmp dword ptr [g_uiFontProbeTrampoline]
    }
}

bool InstallUiFontProbe() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        return false;
    }
    uintptr_t hits[2] = { 0 };
    const unsigned count = g_api->ScanModule(mainModule, kUiFontPattern, hits, 2);
    if (count != 1) {
        Log(EE_LEVEL_ERROR, "hudscale: the UI font pattern matched %u places "
            "(expected 1) - the UI font probe is off", count);
        return false;
    }
    void* trampoline = hook::InstallJmpHook((void*)hits[0],
                                            (void*)&UiFontProbeDetour, 6);
    if (!trampoline) {
        Log(EE_LEVEL_ERROR, "hudscale: could not hook the UI font renderer at %08X",
            (unsigned)(uintptr_t)hits[0]);
        return false;
    }
    g_uiFontProbeTrampoline = trampoline;
    Log(EE_LEVEL_INFO, "hudscale: UI font probe hooked at %08X (RVA %08X)",
        (unsigned)(uintptr_t)hits[0],
        (unsigned)((uintptr_t)hits[0] - mainModule));
    return true;
}

/* ---- who draws text, and from where --------------------------------------
   Every text draw in the engine ends in the glyph blitter `0x76B480`
   (exp-028). Hooking its entry and recording the return address names the
   caller, which is the cheapest way to find a renderer we have not met yet:
   cutscene captions do not use the subtitle manager's wrapper (F-073), so
   during a cutscene a new caller address is the caption path.

   Read-only: the detour only records and jumps to the original. */
extern "C" {
    unsigned g_blitterReturn = 0;
    void* g_blitterTrampoline = NULL;
}

const unsigned kMaxBlitCallers = 40;
unsigned g_blitCallers[kMaxBlitCallers];
unsigned g_blitCallerCount = 0;

extern "C" void NoteBlitterCaller() {
    if (!g_settings.logBlitter) {
        return;
    }
    for (unsigned i = 0; i < g_blitCallerCount; ++i) {
        if (g_blitCallers[i] == g_blitterReturn) {
            return;
        }
    }
    if (g_blitCallerCount < kMaxBlitCallers) {
        g_blitCallers[g_blitCallerCount++] = g_blitterReturn;
        Log(EE_LEVEL_INFO, "hudscale: text blitter caller %08X",
            g_blitterReturn);
    }
}

/* One caption line is drawn five times (four outline passes and a fill) from
   five consecutive sites at `0xA508CD`-`0xA50C29`, straight into the blitter -
   they never touch the subtitle wrapper, which is why the tips scaled and the
   captions did not (F-073, F-074). The scale arguments are arg7/arg8 of the
   blitter, i.e. `[esp+28]` and `[esp+32]` at entry. */
/* The range is filled in at install time from the module base: the return
   address the detour sees is a virtual address, and comparing it with a bare
   RVA can never match - which is exactly why the first attempt did nothing. */
const unsigned kCaptionFirstRva = 0x00A50800u;
const unsigned kCaptionLastRva  = 0x00A50D00u;

extern "C" {
    unsigned g_captionScaled = 0;
    unsigned g_captionLow = 0;
    unsigned g_captionHigh = 0;
    float    g_captionDX = 0.0f;   /* already scaled with the HUD */
    float    g_captionCentre = 0.0f;   /* half the canvas width */
    float    g_captionOneMinusK = 0.0f;
    unsigned g_canvasWidth = 0;
}

/* The canvas width usually comes from a HUD tile, but a cutscene can run before
   the first tile of the session is drawn - the screenshots that exposed this
   were exactly that. The game's window client area is the backbuffer size, so
   it is a correct fallback and costs one call per second. */
BOOL CALLBACK FindGameWindowProc(HWND window, LPARAM param) {
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(window)) {
        *(HWND*)param = window;
        return FALSE;
    }
    return TRUE;
}

unsigned WindowClientWidth() {
    static DWORD lastCheck = 0;
    static HWND cached = NULL;
    static unsigned width = 0;
    const DWORD now = GetTickCount();
    if (now - lastCheck < 1000 && width != 0) {
        return width;
    }
    lastCheck = now;
    if (!cached || !IsWindow(cached)) {
        cached = NULL;
        EnumWindows(&FindGameWindowProc, (LPARAM)&cached);
    }
    RECT client;
    if (cached && GetClientRect(cached, &client) && client.right > client.left) {
        width = (unsigned)(client.right - client.left);
    }
    return width;
}

unsigned WindowClientHeight() {
    static DWORD lastCheck = 0;
    static HWND cached = NULL;
    static unsigned height = 0;
    const DWORD now = GetTickCount();
    if (now - lastCheck < 1000 && height != 0) {
        return height;
    }
    lastCheck = now;
    if (!cached || !IsWindow(cached)) {
        cached = NULL;
        EnumWindows(&FindGameWindowProc, (LPARAM)&cached);
    }
    RECT client;
    if (cached && GetClientRect(cached, &client) && client.bottom > client.top) {
        height = (unsigned)(client.bottom - client.top);
    }
    return height;
}

extern "C" void EnsureCaptionCentre() {
    unsigned width = RenderCanvasWidth();
    if (width == 0) {
        /* Before the first HUD tile or health-bar identification there is no
           canvas to ask. The window is only a fallback; in borderless it is the
           monitor size, not the render size. */
        width = WindowClientWidth();
        if (width == 0) {
            return;
        }
        static bool reported = false;
        if (!reported) {
            reported = true;
            Log(EE_LEVEL_INFO, "hudscale: no HUD canvas yet; using the window's "
                "%u px for the caption centre (temporary)", width);
        }
    }
    if (g_canvasWidth != width) {
        g_canvasWidth = width;
    }
    const float centre = (float)width * 0.5f;
    if (g_captionCentre != centre) {
        g_captionCentre = centre;
    }
}

/* ---- detailed text-draw probe ---------------------------------------------
   With `LogTextCallers=1` the blitter probe stops being just a caller list and
   records the geometry of every text draw. Draws are grouped by caller and by
   the scale pair they receive, so one visible line - whether the renderer sends
   it as a single pre-rendered quad or as one call per glyph - becomes one row
   with its horizontal span and baseline. That is how the main-menu
   "PRESS START OR ENTER" line, the copyright strip and the chapter card can be
   named without guessing which renderer owns them.

   Read-only: the game's arguments are only read, never written. */
struct TextDrawLine {
    unsigned ret;
    float    sx;
    float    sy;
    float    y;
    float    minX;
    float    maxX;
    float    loggedMinX;
    float    loggedMaxX;
    unsigned count;
    DWORD    lastLog;
    bool     logged;
};

const unsigned kMaxTextLines = 64;
TextDrawLine g_textLines[kMaxTextLines];
unsigned     g_textLineCount = 0;
DWORD        g_lastTextDrawTick = 0;

void FlushTextLines() {
    const DWORD now = GetTickCount();
    for (unsigned i = 0; i < g_textLineCount; ++i) {
        TextDrawLine* line = &g_textLines[i];
        const float grewLow  = line->loggedMinX - line->minX;
        const float grewHigh = line->maxX - line->loggedMaxX;
        if (line->logged && grewLow <= 6.0f && grewHigh <= 6.0f) {
            continue;
        }
        if (line->logged && now - line->lastLog < 500) {
            continue;
        }
        line->logged = true;
        line->lastLog = now;
        line->loggedMinX = line->minX;
        line->loggedMaxX = line->maxX;
        Log(EE_LEVEL_INFO, "hudscale: text line ret=%08X SX=%g SY=%g "
            "X=%g..%g Y=%g draws=%u", line->ret, line->sx, line->sy,
            line->minX, line->maxX, line->y, line->count);
    }
}

extern "C" void NoteTextDraw(const unsigned* p) {
    if (!g_settings.logBlitter) {
        return;
    }
    __try {
        const unsigned ret = p[0];
        const float x  = *(const float*)&p[2];
        const float y  = *(const float*)&p[3];
        const float sx = *(const float*)&p[7];
        const float sy = *(const float*)&p[8];

        /* One raw argument dump per caller: names the font/colour operands so a
           renderer can be recognised before its geometry is fully understood. */
        static unsigned callers[24];
        static unsigned callerCount = 0;
        bool knownCaller = false;
        for (unsigned i = 0; i < callerCount; ++i) {
            if (callers[i] == ret) {
                knownCaller = true;
                break;
            }
        }
        if (!knownCaller && callerCount < 24) {
            callers[callerCount++] = ret;
            Log(EE_LEVEL_INFO, "hudscale: text caller ret=%08X a1=%08X a2=%08X "
                "a3=%08X a4=%08X a5=%08X a6=%08X a7=%08X a8=%08X",
                ret, p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8]);
        }

        if (!(x == x) || !(y == y) || !(sx == sx) || !(sy == sy)) {
            return;
        }

        const DWORD now = GetTickCount();
        if (g_lastTextDrawTick != 0 && now - g_lastTextDrawTick > 250) {
            FlushTextLines();
        }
        g_lastTextDrawTick = now;

        TextDrawLine* line = NULL;
        for (unsigned i = 0; i < g_textLineCount; ++i) {
            TextDrawLine* c = &g_textLines[i];
            if (c->ret != ret) continue;
            if (sx < c->sx - 0.002f || sx > c->sx + 0.002f) continue;
            if (sy < c->sy - 0.002f || sy > c->sy + 0.002f) continue;
            if (y < c->y - 2.0f || y > c->y + 2.0f) continue;
            line = c;
            break;
        }
        if (!line) {
            if (g_textLineCount >= kMaxTextLines) {
                return;
            }
            line = &g_textLines[g_textLineCount++];
            line->ret = ret;
            line->sx = sx;
            line->sy = sy;
            line->y = y;
            line->minX = x;
            line->maxX = x;
            line->loggedMinX = x;
            line->loggedMaxX = x;
            line->count = 0;
            line->lastLog = 0;
            line->logged = false;
        }
        if (x < line->minX) line->minX = x;
        if (x > line->maxX) line->maxX = x;
        ++line->count;

        /* A line whose span has settled and has not been reported yet is logged
           once. Further rows only appear if the span really grows, so a static
           screen writes a couple of rows per line and cannot flood the log. */
        if (!line->logged && line->count >= 2) {
            line->logged = true;
            line->lastLog = now;
            line->loggedMinX = line->minX;
            line->loggedMaxX = line->maxX;
            Log(EE_LEVEL_INFO, "hudscale: text line ret=%08X SX=%g SY=%g "
                "X=%g..%g Y=%g draws=%u", line->ret, line->sx, line->sy,
                line->minX, line->maxX, line->y, line->count);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

extern "C" __declspec(naked) void BlitterDetour() {
    __asm {
        pushad
        mov eax, esp
        add eax, 32                       /* entry esp: the return address */
        push eax
        call NoteTextDraw
        add esp, 4
        popad

        push eax
        push ecx
        mov eax, dword ptr [esp + 8]      /* the return address */
        mov dword ptr [g_blitterReturn], eax
        call NoteBlitterCaller

        /* Caption range? The two pushes above moved the arguments down 8. */
        mov eax, dword ptr [g_blitterReturn]
        cmp eax, dword ptr [g_captionLow]
        jb  notCaption
        cmp eax, dword ptr [g_captionHigh]
        jae notCaption

        /* Make sure the centre is known even if no HUD tile has been drawn yet
           (a cutscene straight after loading has none). The pushed arguments
           stay on the stack across the call; cdecl takes no arguments. */
        call EnsureCaptionCentre
        movss xmm2, dword ptr [g_subScale]
        ucomiss xmm2, dword ptr [g_oneValue]
        je  notCaption
        movss xmm3, dword ptr [esp + 36]   /* arg7 = ScaleX */
        mulss xmm3, xmm2
        movss dword ptr [esp + 36], xmm3
        movss xmm3, dword ptr [esp + 40]   /* arg8 = ScaleY */
        mulss xmm3, xmm2
        movss dword ptr [esp + 40], xmm3
        mov dword ptr [g_captionScaled], 1

        /* Re-centre exactly. The caller computed X = centre - halfWidth with the
           *unscaled* width, and the log confirms the same callers produce X from
           1004 to 1228 depending on the line - so one fixed shift cannot fit
           them all. The centre is recoverable (half the canvas width), so:

               X' = X * k + centre * (1 - k)

           which puts every line's centre back on the screen's centre whatever
           its length. CaptionDX remains as a manual nudge on top. */
        movss xmm3, dword ptr [esp + 16]
        mulss xmm3, dword ptr [g_subScale]
        movss xmm4, dword ptr [g_captionCentre]
        mulss xmm4, dword ptr [g_captionOneMinusK]
        addss xmm3, xmm4
        addss xmm3, dword ptr [g_captionDX]
        movss dword ptr [esp + 16], xmm3

    notCaption:
        pop ecx
        pop eax
        jmp dword ptr [g_blitterTrampoline]
    }
}

bool InstallBlitterProbe() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        return false;
    }

    /* The blitter's own prologue is far too common to be a signature. Derive
       the address instead: the subtitle wrapper's unique pattern ends in the
       `call` that invokes it. */
    uintptr_t hits[4] = { 0 };
    const unsigned count = g_api->ScanModule(mainModule, kSubtitlePattern, hits, 4);
    if (count != 1) {
        Log(EE_LEVEL_ERROR, "hudscale: the subtitle pattern matched %u places - "
            "the caller probe is off", count);
        return false;
    }

    unsigned char* match = (unsigned char*)hits[0];   /* subss xmm1,xmm0 */
    unsigned char* callOp = match + 10;               /* the E8 */
    if (callOp[0] != 0xE8) {
        Log(EE_LEVEL_ERROR, "hudscale: %08X is not the blitter call - the caller "
            "probe is off", (unsigned)(uintptr_t)callOp);
        return false;
    }
    int32_t rel = 0;
    memcpy(&rel, callOp + 1, 4);
    uintptr_t blitter = (uintptr_t)(callOp + 5) + (uintptr_t)rel;
    if (blitter < mainModule || blitter >= mainModule + 0x02000000) {
        Log(EE_LEVEL_ERROR, "hudscale: the blitter call points outside the game");
        return false;
    }

    static const unsigned char kBlitterHead[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0 };
    if (memcmp((const void*)blitter, kBlitterHead, sizeof(kBlitterHead)) != 0) {
        Log(EE_LEVEL_ERROR, "hudscale: %08X does not start like the text blitter",
            (unsigned)blitter);
        return false;
    }

    void* trampoline = hook::InstallJmpHook((void*)blitter,
                                            (void*)&BlitterDetour, 6);
    if (!trampoline) {
        Log(EE_LEVEL_ERROR, "hudscale: could not hook the text blitter at %08X",
            (unsigned)blitter);
        return false;
    }
    g_blitterTrampoline = trampoline;
    g_captionLow = (unsigned)(mainModule + kCaptionFirstRva);
    g_captionHigh = (unsigned)(mainModule + kCaptionLastRva);
    Log(EE_LEVEL_INFO, "hudscale: text blitter caller probe at %08X (RVA %08X), "
        "caption range %08X-%08X", (unsigned)blitter,
        (unsigned)(blitter - mainModule), g_captionLow, g_captionHigh);
    return true;
}

/* ---- UCanvas::DrawString caller probe -------------------------------------
   Every Canvas text line the game draws - UI-scene labels, HUD prompts, the
   chapter card and the frontend's "PRESS START OR ENTER" - ends in the same
   virtual text renderer at RVA 0x811810. What differs is *who* calls it and the
   scale in the text item. This probe records that return address together with
   the item's position/scale (and, when the item holds a UE3 string, the text
   itself), so one run on a screen separates the raw, unscaled lines from the
   already resolution-scaled UI-scene labels.

   Read-only. */
extern "C" {
    void* g_drawStringTrampoline = NULL;
    unsigned g_drawStringEcx = 0;
    /* Set by NoteDrawString when it has drawn a line itself; the detour then
       returns without calling the original. */
    int g_skipDrawString = 0;
}

typedef void (__thiscall *DrawStringFn)(void* self, unsigned arg1, unsigned item);
DrawStringFn g_drawStringOriginal = NULL;

/* Fresh while the EXTRAS header is on screen; scopes the info-box re-wrap so it
   cannot touch unrelated 0.7-scale literals elsewhere. */
DWORD g_extrasUntil = 0;

struct DrawStringSeen {
    unsigned vt;
    unsigned xKey;
    unsigned yKey;
    unsigned scaleKey;
};

const unsigned kMaxDrawStringSeen = 96;
DrawStringSeen g_drawStringSeen[kMaxDrawStringSeen];
unsigned       g_drawStringSeenCount = 0;

bool ReadWidePreview(unsigned pointer, unsigned count, char* out, unsigned outSize) {
    if (!pointer || count == 0 || count > 200 || outSize < 8) {
        return false;
    }
    const wchar_t* text = (const wchar_t*)(uintptr_t)pointer;
    __try {
        unsigned i = 0;
        for (; i < count && i + 1 < outSize; ++i) {
            const wchar_t c = text[i];
            if (c == 0) {
                break;
            }
            if (c < 0x20 || c > 0x7e) {
                if (c != 0x2019 && c != 0x2014 && c != 0x2122) {
                    return false;
                }
            }
            out[i] = (char)(c < 0x80 ? c : '?');
        }
        out[i] = 0;
        return i >= 3;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/* Scan a block for a UE3 string: {TCHAR* Data; int Num; int Max}. */
bool FindWideStringIn(const unsigned* base, unsigned bytes, char* out, unsigned outSize) {
    __try {
        for (unsigned off = 0; off + 12 <= bytes; off += 4) {
            const unsigned ptr = base[off / 4];
            const unsigned num = base[off / 4 + 1];
            const unsigned max = base[off / 4 + 2];
            if (num >= 1 && num <= 200 && max >= num && max <= 0x1000 &&
                ReadWidePreview(ptr, num, out, outSize)) {
                return true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return false;
}

/* ---- frontend overlay text -------------------------------------------------
   The port leaves a handful of frontend labels at their authored pixel size:
   the chapter card (`ui_MissionNameNN`), PRESS START, the legal line and the
   controller prompts. They share the UI-string renderer with the scene labels
   that *do* scale, so the reliable discriminator is the label's localisation
   key. The node keeps that key as an FString at +0x0C
   (`<Strings:MonkeyGame.Frontend.ui_...>`), which is language independent.

   Matched lines are scaled by canvasHeight / FrontendTextReferenceHeight with
   720 - the authored console size - as the reference. Each line is resized
   about its own anchor: centred lines stay centred, right-hand prompts grow
   leftwards, so nothing slides off the screen. A long line that would not fit
   is capped at the screen width. */

const char* kFrontendOverlayKeys[] = {
    "ui_PressToStart",
    "ui_LegalText",
    "ui_Loading",
    "ui_Paused",
    "ui_ExitWarning",
    "ui_Select",
    "ui_Back",
    "ui_MissionName",
    "ui_Saving",
    "ui_Checkpoint",
    "ui_Autosave",
    "ui_OK",
    "ui_Ok",
    "ui_Confirm",
    "ui_Cancel",
    "ui_Yes",
    "ui_No",
    "ui_Accept",
    "ui_Decline",
    "ui_Close",
};

/* Button prompts are laid out to the right of their icon; the layout already
   put their left edge in the right place, so they grow to the right instead of
   being re-anchored. */
bool LeftAnchoredFrontendKey(const char* key) {
    static const char* kLeft[] = {
        "ui_Select", "ui_Back", "ui_OK", "ui_Ok",
    };
    for (unsigned i = 0; i < sizeof(kLeft) / sizeof(kLeft[0]); ++i) {
        if (strncmp(key, kLeft[i], strlen(kLeft[i])) == 0) {
            return true;
        }
    }
    return false;
}

/* Only these overlay families have numbered / suffixed localisation variants
   that are still the same raw overlay label (the chapter card mission names,
   the saving-info lines, the JPN loading label and the storage-device prompt).
   Every other key must end at a token boundary: a bare prefix test let
   "ui_No" swallow the scene-scaled "ui_Normal" / "ui_None" difficulty and
   option labels, so they were double-scaled and drifted right (F-237). */
bool FrontendOverlayKeyAllowsSuffix(const char* candidate) {
    static const char* kStems[] = {
        "ui_MissionName", "ui_Saving", "ui_Loading", "ui_Select",
    };
    for (unsigned i = 0; i < sizeof(kStems) / sizeof(kStems[0]); ++i) {
        if (strcmp(candidate, kStems[i]) == 0) {
            return true;
        }
    }
    return false;
}

bool MatchFrontendOverlayKey(const wchar_t* data, unsigned count,
                             char* out, unsigned outSize) {
    if (!ReadWidePreview((unsigned)(uintptr_t)data, count, out, outSize)) {
        return false;
    }
    const char* key = strstr(out, "ui_");
    if (!key) {
        return false;
    }
    for (unsigned i = 0;
         i < sizeof(kFrontendOverlayKeys) / sizeof(kFrontendOverlayKeys[0]); ++i) {
        const char* candidate = kFrontendOverlayKeys[i];
        const unsigned len = (unsigned)strlen(candidate);
        if (strncmp(key, candidate, len) != 0) {
            continue;
        }
        if (FrontendOverlayKeyAllowsSuffix(candidate)) {
            return true;
        }
        const unsigned char next = (unsigned char)key[len];
        const bool ident = (next >= '0' && next <= '9') ||
                           (next >= 'A' && next <= 'Z') ||
                           (next >= 'a' && next <= 'z') || next == '_';
        if (!ident) {
            return true;
        }
    }
    return false;
}

const unsigned kMaxScaledFrontendKeys = 32;
unsigned g_scaledFrontendKeys[kMaxScaledFrontendKeys];
unsigned g_scaledFrontendKeyCount = 0;

/* ---- Level Up (Upgrade) screen ---------------------------------------------
   The upgrade screen is a UI scene like the frontend: its text nodes arrive
   with raw styles (0.7 node labels, 1.0 titles / description / buttons, 1.3
   headers) while the scene layout scales with the canvas. At the 1440p
   reference the raw look is the approved one, so on this screen every node is
   multiplied by k = canvasHeight / FrontendTextReferenceHeight and the layout
   keeps its own positions (the scene already scaled the layout Y; no Y lift).

   The description paragraph is wrapped by the game to the raw box width, which
   grows with the layout, so it is re-wrapped and re-drawn here at the 1440p
   line length: the panel's right edge is centre + 0.658 x height in the scene,
   the paragraph's left edge centre + 0.2 x height. Inline button glyphs are
   atomic words in the same stream. One-frame lag, like the EXTRAS info block. */
DWORD g_upgradeUntil = 0;

struct UpgradeToken {
    wchar_t  text[512];
    float    width;
    float    x, y;
    float    sx, sy;
    float    itemH;
    unsigned nodePtr;
    unsigned arg1;
    unsigned nodeCopy[0x80 / 4];
    unsigned itemCopy[0x60 / 4];
};

struct UpgradeBlock {
    bool     valid;
    DWORD    last;
    unsigned count;
    float    x0, y0;
    float    lastY, lastX;
    unsigned lastNode;
    UpgradeToken tokens[16];
};

UpgradeBlock g_upPending;
UpgradeBlock g_upDraw;
bool g_upDrawValid = false;
bool g_upDrewThisBlock = false;

void DrawUpgradePiece(const UpgradeToken* tok, const wchar_t* text,
                      unsigned start, unsigned end, float x, float y, float k) {
    if (end <= start) {
        return;
    }
    wchar_t piece[512];
    const unsigned n = end - start;
    if (n == 0 || n > 511) {
        return;
    }
    memcpy(piece, text + start, n * sizeof(wchar_t));
    piece[n] = 0;
    unsigned char nodeCopy[0x80];
    unsigned char itemCopy[0x60];
    memcpy(nodeCopy, tok->nodeCopy, sizeof(nodeCopy));
    memcpy(itemCopy, tok->itemCopy, sizeof(itemCopy));
    *(unsigned*)(nodeCopy + 0x2c) = (unsigned)(uintptr_t)piece;
    *(unsigned*)(nodeCopy + 0x30) = n + 1;
    *(unsigned*)(nodeCopy + 0x34) = n + 1;
    *(float*)(itemCopy + 0x00) = x;
    *(float*)(itemCopy + 0x04) = y;
    *(float*)(itemCopy + 0x10) = tok->sx * k;
    *(float*)(itemCopy + 0x14) = tok->sy * k;
    g_drawStringOriginal(nodeCopy, tok->arg1, (unsigned)(uintptr_t)itemCopy);
}

void DrawUpgradeDescription() {
    if (!g_upDrawValid || g_upDraw.count == 0 || g_drawStringOriginal == NULL) {
        return;
    }
    float canvasW = (float)RenderCanvasWidth();
    if (canvasW <= 0.0f) {
        canvasW = (float)WindowClientWidth();
    }
    float canvasH = g_hudCanvasHeight;
    if (canvasH <= 0.0f) {
        canvasH = (float)RenderCanvasHeight();
    }
    if (canvasH <= 0.0f) {
        canvasH = (float)WindowClientHeight();
    }
    if (canvasW <= 0.0f || canvasH <= 0.0f) {
        return;
    }
    float k = (canvasH / (float)g_settings.frontendTextReferenceHeight) *
              ((float)g_settings.frontendTextScale / 100.0f);
    if (k < 0.25f) k = 0.25f;
    if (k > 4.0f) k = 4.0f;

    const float x0 = g_upDraw.x0;
    /* The UI scene lays its horizontal geometry out against the screen width
       (the 16:9 4K reference had width 3840 -> 2160 for the offset scale)
       while vertical geometry scales with the canvas height. Using canvasH
       here pushed the right edge 0.658 x 240 = 158 px past the orange box on
       16:10 (3840x2400). */
    const float layoutH = canvasW * 9.0f / 16.0f;
    const float right = canvasW * 0.5f + 0.658f * layoutH;
    const float pitch = g_upDraw.tokens[0].itemH * 0.75f * k;
    float cursorX = x0;
    float lineY = g_upDraw.y0;
    unsigned lines = 1;
    unsigned draws = 0;

    for (unsigned t = 0; t < g_upDraw.count; ++t) {
        const UpgradeToken* tok = &g_upDraw.tokens[t];
        const wchar_t* text = tok->text;
        unsigned len = 0;
        while (len < 511 && text[len] != 0) {
            ++len;
        }
        if (len == 0) {
            continue;
        }
        const float W = tok->width * k;
        bool hasSpace = false;
        for (unsigned c = 0; c < len; ++c) {
            if (text[c] == L' ' || text[c] == L'\t') {
                hasSpace = true;
                break;
            }
        }
        if (!hasSpace) {
            /* Atomic fragment: a button glyph or a single word. */
            if (cursorX > x0 + 0.5f && cursorX + W > right) {
                cursorX = x0;
                lineY += pitch;
                ++lines;
            }
            DrawUpgradePiece(tok, text, 0, len, cursorX, lineY, k);
            ++draws;
            cursorX += W;
            continue;
        }
        unsigned first = 0;
        if (cursorX <= x0 + 0.5f) {
            while (first < len && (text[first] == L' ' || text[first] == L'\t')) {
                ++first;
            }
        }
        const float perChar = W / (float)len;
        const float wholeW = (float)(len - first) * perChar;
        if (cursorX + wholeW <= right + 0.5f) {
            /* Fits whole: one continuous run keeps the game's kerning and word
               spacing exactly. */
            unsigned end = len;
            unsigned start = first;
            while (end > start &&
                   (text[end - 1] == L' ' || text[end - 1] == L'\t')) {
                --end;
            }
            if (end > start) {
                DrawUpgradePiece(tok, text, start, end, cursorX, lineY, k);
                ++draws;
                cursorX += wholeW;
            }
            continue;
        }
        /* Too long for the line: break at word boundaries. Each line's piece
           is still drawn as one substring, so only the break choice uses the
           proportional estimate. */
        unsigned i = first;
        unsigned pieceStart = 0;
        unsigned pieceEnd = 0;
        bool gapPending = false;
        while (i < len) {
            unsigned ws = i;
            while (ws < len && (text[ws] == L' ' || text[ws] == L'\t')) {
                ++ws;
            }
            if (ws > i && ws > first) {
                gapPending = true;
            }
            i = ws;
            while (i < len && text[i] != L' ' && text[i] != L'\t') {
                ++i;
            }
            if (i <= ws) {
                break;
            }
            const float wordW = (float)(i - ws) * perChar;
            if (pieceEnd > pieceStart &&
                cursorX + ((float)(pieceEnd - pieceStart) * perChar) + wordW >
                    right + 0.5f) {
                DrawUpgradePiece(tok, text, pieceStart, pieceEnd, cursorX, lineY,
                                 k);
                ++draws;
                cursorX = x0;
                lineY += pitch;
                ++lines;
                pieceStart = pieceEnd = 0;
                gapPending = false;
            }
            if (pieceEnd <= pieceStart) {
                pieceStart = ws;
                if (gapPending && cursorX > x0 + 0.5f) {
                    cursorX += perChar;
                }
            }
            pieceEnd = i;
            gapPending = false;
        }
        if (pieceEnd > pieceStart) {
            DrawUpgradePiece(tok, text, pieceStart, pieceEnd, cursorX, lineY, k);
            ++draws;
            cursorX += ((float)(pieceEnd - pieceStart) * perChar);
        }
    }
    static unsigned loggedRuns = 0;
    if (loggedRuns < 4) {
        ++loggedRuns;
        Log(EE_LEVEL_INFO, "hudscale: upgrade description re-wrapped: %u "
            "tokens, %u draws, %u lines, X0=%g right=%g pitch=%g k=%.3f",
            g_upDraw.count, draws, lines, x0, right, pitch, k);
    }
}

bool HandleUpgradeDescription(unsigned node, unsigned item, unsigned arg1,
                              DWORD now) {
    __try {
        const wchar_t* text = *(const wchar_t**)(uintptr_t)(node + 0x2c);
        const unsigned num = *(const unsigned*)(uintptr_t)(node + 0x30);
        if (!text || num < 1 || num > 512) {
            return false;
        }
        unsigned len = num;
        while (len > 0 && text[len - 1] == 0) {
            --len;
        }
        if (len == 0 || len > 511) {
            return false;
        }
        const float x = *(const float*)(uintptr_t)(item + 0x00);
        const float y = *(const float*)(uintptr_t)(item + 0x04);
        const float itemH = *(const float*)(uintptr_t)(item + 0x0c);
        const float sx = *(const float*)(uintptr_t)(item + 0x10);
        const float sy = *(const float*)(uintptr_t)(item + 0x14);
        if (itemH < 1.0f) {
            return false;
        }

        const bool newBlock = !g_upPending.valid || g_upPending.count == 0 ||
            now - g_upPending.last > 300 ||
            y < g_upPending.lastY - 0.5f ||
            (fabsf(y - g_upPending.lastY) < 0.5f &&
             x <= g_upPending.lastX + 0.01f) ||
            node == g_upPending.lastNode;
        if (newBlock) {
            if (g_upPending.valid && g_upPending.count > 0) {
                g_upDraw = g_upPending;
                g_upDrawValid = true;
            } else {
                g_upDrawValid = false;
            }
            g_upPending.valid = true;
            g_upPending.count = 0;
            g_upPending.last = now;
            g_upPending.x0 = x;
            g_upPending.y0 = y;
            g_upPending.lastY = y;
            g_upPending.lastX = x;
            g_upPending.lastNode = node;
            g_upDrewThisBlock = false;
        }
        if (g_upPending.count < 16) {
            UpgradeToken* t = &g_upPending.tokens[g_upPending.count++];
            memcpy(t->text, text, len * sizeof(wchar_t));
            t->text[len] = 0;
            t->width = *(const float*)(uintptr_t)(node + 0x18);
            t->x = x;
            t->y = y;
            t->sx = sx;
            t->sy = sy;
            t->itemH = itemH;
            t->nodePtr = node;
            t->arg1 = arg1;
            memcpy(t->nodeCopy, (const void*)(uintptr_t)node,
                   sizeof(t->nodeCopy));
            memcpy(t->itemCopy, (const void*)(uintptr_t)item,
                   sizeof(t->itemCopy));
        }
        g_upPending.last = now;
        g_upPending.lastY = y;
        g_upPending.lastX = x;
        g_upPending.lastNode = node;

        if (g_upDrawValid && g_upDraw.count > 0) {
            if (!g_upDrewThisBlock) {
                g_upDrewThisBlock = true;
                DrawUpgradeDescription();
            }
            return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool UpgradeOrbCounterNode(unsigned node) {
    __try {
        const wchar_t* text = *(const wchar_t**)(uintptr_t)(node + 0x2c);
        const unsigned num = *(const unsigned*)(uintptr_t)(node + 0x30);
        if (!text || num < 1 || num > 24) {
            return false;
        }
        unsigned digits = 0;
        for (unsigned i = 0; i < 12 && text[i] != 0; ++i) {
            if (text[i] >= L'0' && text[i] <= L'9') {
                ++digits;
            } else if (text[i] != L',') {
                return false;
            }
        }
        return digits > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ScaleFrontendOverlay(unsigned node, unsigned item, unsigned arg1) {
    __try {
        const wchar_t* data = *(const wchar_t**)(uintptr_t)(node + 0x0c);
        const unsigned count = *(const unsigned*)(uintptr_t)(node + 0x10);
        char key[160];
        key[0] = 0;
        const DWORD nowTick = GetTickCount();
        bool matched = false;
        if (data && count > 0 &&
            ReadWidePreview((unsigned)(uintptr_t)data, count, key,
                            sizeof(key))) {
            if (strstr(key, "MonkeyGame.Upgrades.") != NULL) {
                g_upgradeUntil = nowTick + 300;
            }
            matched = MatchFrontendOverlayKey(data, count, key, sizeof(key));
        }
        const char* keyName = matched ? strstr(key, "ui_") : NULL;
        /* Any frontend text (Press To Start, legal strip, loading, mission
           name, select prompt) means the frontend is still on screen. */

        float height = g_hudCanvasHeight;
        if (height <= 0.0f) {
            height = (float)RenderCanvasHeight();
        }
        if (height <= 0.0f) {
            height = (float)WindowClientHeight();
        }
        unsigned width = RenderCanvasWidth();
        if (width == 0) {
            width = WindowClientWidth();
        }
        if (height <= 0.0f || width == 0) {
            return false;
        }
        float k = (height / (float)g_settings.frontendTextReferenceHeight) *
                  ((float)g_settings.frontendTextScale / 100.0f);
        if (k < 0.25f) k = 0.25f;
        if (k > 4.0f) k = 4.0f;

        const float authored = *(const float*)(uintptr_t)(item + 0x10);
        float* x  = (float*)(uintptr_t)(item + 0x00);
        float* y  = (float*)(uintptr_t)(item + 0x04);
        float* sx = (float*)(uintptr_t)(item + 0x10);
        float* sy = (float*)(uintptr_t)(item + 0x14);
        const float oldX = *x;
        const float oldY = *y;
        const float oldSx = *sx;
        const float itemH = *(const float*)(uintptr_t)(item + 0x0c);
        const float centre = (float)width * 0.5f;

        /* Prompt-line state, declared before the orb-counter check so a
           digit-only style run inside a tutorial line is not mistaken for the
           Level Up orb counter (F-238). */
        static float linePrevOldX = -1.0f;
        static float linePrevNewX = 0.0f;
        static float linePrevW = 0.0f;
        static float lineY = 0.0f;
        static DWORD lineTick = 0;
        const float lineAdvance = (linePrevOldX >= 0.0f) ? (oldX - linePrevOldX)
                                                         : 0.0f;
        const bool sameLine = linePrevOldX >= 0.0f &&
                              lineAdvance > 0.5f && lineAdvance < 300.0f &&
                              fabsf(oldY - lineY) < itemH * 0.75f &&
                              nowTick - lineTick < 100;

        if (authored > 0.95f && authored < 1.05f &&
            UpgradeOrbCounterNode(node)) {
            /* The Level Up flow (category wheel and upgrade tree) draws its
               orb counter as a raw 1.0 UI string positioned by the menu
               layout, not at the in-game HUD widget's anchor. Centre it in the
               menu chip: measured on the 4K captures, the chip slot centre is
               centre + 0.4984 x height in X and 0.16505 x height in Y, and the
               ink sits half the advance wide and 12.67 x k below the item Y.
               Its presence also marks both upgrade screens - the category
               wheel has no Upgrades.* localisation keys of its own.

               Only the standalone chip number qualifies: it lives in the
               top-right orb chip. A rich-text button glyph such as
               <Styles:TutorialButtons>1<Styles:/> is also a digit-only node at
               raw 1.0, but sits in the bottom prompt line. Without this guard
               it was moved to the chip and armed the 300 ms upgrade latch,
               which threw the rest of the prompt (" to open the Command Menu")
               to the top-right of the screen. */
            const bool orbChipRegion = oldX > (float)width * 0.55f &&
                                       oldY < (float)height * 0.45f;
            if (orbChipRegion) {
                g_upgradeUntil = nowTick + 300;
                const float w = *(const float*)(uintptr_t)(node + 0x18);
                const float layoutH = (float)width * 9.0f / 16.0f;
                *x = (float)width * 0.5f + 0.4984f * layoutH - 0.5f * w * k;
                *y = 0.16505f * height - 12.67f * k;
                *sx *= k;
                *sy *= k;
                return false;
            }
        }
        const bool upgrade = nowTick < g_upgradeUntil;
        if (upgrade) {
            if (k > 0.999f && k < 1.001f) {
                return false;
            }
            const float ux = *(const float*)(uintptr_t)(item + 0x00);
            const float uy = *(const float*)(uintptr_t)(item + 0x04);
            const float centreX = (float)width * 0.5f;
            const float layoutH = (float)width * 9.0f / 16.0f;
            const bool lit = authored > 0.95f && authored < 1.05f;
            const bool desc = lit &&
                ux >= centreX + 0.19f * layoutH &&
                ux < centreX + 0.65f * layoutH &&
                uy >= 0.51f * height && uy <= 0.72f * height;
            if (desc) {
                return HandleUpgradeDescription(node, item, arg1, nowTick);
            }
            if (!lit) {
                /* 0.7 node labels and 1.3 category headers: left-aligned at a
                   layout position that already scales with the canvas.
                   The selected category label in the middle of the Level Up
                   wheel (SHIELD, ATTACK, ...) is also raw 1.3, but the scene
                   centred its box on the screen centre using the unscaled
                   advance width. Scaling the glyphs from the top-left corner
                   leaves that left edge fixed, so the label drifts right (and
                   down) with k. Re-anchor centred labels to the screen centre
                   with the same k-scaled offset and half-height lift used for
                   centred frontend lines. */
                const float w = *(const float*)(uintptr_t)(node + 0x18);
                if (w > 1.0f &&
                    fabsf((oldX + 0.5f * w) - centre) < 2.0f) {
                    *x = centre + k * (oldX - centre);
                    *y = oldY - (k - 1.0f) * itemH * 0.5f;
                }
                *(float*)(uintptr_t)(item + 0x10) *= k;
                *(float*)(uintptr_t)(item + 0x14) *= k;
                return false;
            }
            /* 1.0-scale titles, UNLOCKED and the button prompt use the overlay
               anchoring below; the Y lift is skipped for this screen because
               the scene has already scaled the layout Y. */
        } else if (!matched) {
            /* Literal labels (the EXTRAS/OPTIONS headers) sit at 1.0. Do not
               touch the info-box copy at 0.7: its lines are pre-wrapped to the
               panel width and its line pitch is fixed by the layout, so scaling
               the glyphs alone makes it overlap and run past the panel. That
               panel needs to be scaled as a unit (a separate task). */
            if (!(authored > 0.95f && authored < 1.05f)) {
                return false;
            }
            /* Scene-scaled labels arrive at canvasHeight / 768 (F-148). At
               800p that is 1.0417, inside the raw-1.0 literal window: leave
               them alone instead of scaling/re-anchoring them a second time
               (which shrinks the text and drifts each line by its width). */
            const float sceneScale = height / 768.0f;
            if (fabsf(authored - sceneScale) < 0.01f) {
                return false;
            }
            const wchar_t* resolved =
                *(const wchar_t**)(uintptr_t)(node + 0x2c);
            const unsigned resolvedCount =
                *(const unsigned*)(uintptr_t)(node + 0x30);
            key[0] = 0;
            ReadWidePreview((unsigned)(uintptr_t)resolved, resolvedCount,
                            key, sizeof(key));
        }

        if (!upgrade && strstr(key, "EXTRAS")) {
            g_extrasUntil = nowTick + 1200;
        }

        /* Do not let a long line (the legal strip) run off the screen. The node
           width is the string advance; the glyphs render a little wider. */
        const float w = *(const float*)(uintptr_t)(node + 0x18);
        if (k > 1.0f && w > 1.0f) {
            const float maxWidth = 0.88f * (float)width;
            if (w * k > maxWidth) {
                k = maxWidth / w;
            }
            if (k < 1.0f) k = 1.0f;
        }
        if (k > 0.999f && k < 1.001f) {
            return false;
        }

        /* A prompt line is several text items: "Press ", the button glyph,
           " to carry her". The game reuses one item and advances X by the
           *authored* advance, so scaling the font makes the fragments overlap,
           and lifting Y each time makes the line slope. Track the line and lay
           each fragment out along the scaled advance at one shared Y. */
        if (sameLine) {
            /* Continue the same line. At the 1440p reference the authored
               advance is correct; above it the scaled glyph width caps the
               step (no overlap) and the authored advance caps the inline-icon
               gap (the accepted 2160p spacing); below it the advance must
               shrink with k or the half-size glyphs leave gaps that read as
               drift. */
            const float scaledPrev = linePrevW * k;
            const float ceiling = (scaledPrev > lineAdvance) ? scaledPrev
                                                             : lineAdvance;
            const float scaledAdvance = lineAdvance * k;
            const float base = (scaledAdvance > scaledPrev) ? scaledAdvance
                                                            : scaledPrev;
            /* A small proportional gap: the glyph ink is a little wider than
               its advance, so at half size the words touch. The ceiling keeps
               the accepted 2160p spacing and the inline-icon gap unchanged. */
            const float marginStep = base * 1.12f;
            const float step = (marginStep < ceiling) ? marginStep : ceiling;
            *x = linePrevNewX + step;
            *y = lineY;
        } else {
            if (keyName && LeftAnchoredFrontendKey(keyName)) {
                /* Keep the layout's left edge: the prompt grows to the right. */
            } else if (oldX <= centre && oldX + w >= centre) {
                /* Centred line: keep its centre on the screen centre. */
                *x = centre + k * (oldX - centre);
            } else if (oldX > centre) {
                /* Right-hand title: keep the right edge where it was. */
                *x = oldX + w * (1.0f - k);
            }
            if (upgrade) {
                /* The upgrade scene scaled the layout Y with the canvas. */
                *y = oldY;
            } else {
                /* The blitter grows the line downward from Y, so the box would
                   sit low. Move Y up by half the added height to keep its
                   centre. */
                *y = oldY - (k - 1.0f) * itemH * 0.5f;
            }
            lineY = *y;
        }
        linePrevOldX = oldX;
        linePrevNewX = *x;
        linePrevW = w;
        lineTick = nowTick;
        *sx *= k;
        *sy *= k;

        /* One row per key, so a test run proves exactly which labels were hit. */
        unsigned hash = 2166136261u;
        for (const char* c = key; *c; ++c) {
            hash = (hash ^ (unsigned char)*c) * 16777619u;
        }
        for (unsigned i = 0; i < g_scaledFrontendKeyCount; ++i) {
            if (g_scaledFrontendKeys[i] == hash) {
                return false;
            }
        }
        if (g_scaledFrontendKeyCount < kMaxScaledFrontendKeys) {
            g_scaledFrontendKeys[g_scaledFrontendKeyCount++] = hash;
            Log(EE_LEVEL_INFO, "hudscale: frontend text key=\"%s\" "
                "X=%g->%g Y=%g->%g SX=%g->%g canvas %ux%g scale=%.3f",
                key, oldX, *x, oldY, *y, oldSx, *sx, width, height, k);
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

float CanvasHeightNow() {
    float height = g_hudCanvasHeight;
    if (height <= 0.0f) {
        height = (float)RenderCanvasHeight();
    }
    if (height <= 0.0f) {
        height = (float)WindowClientHeight();
    }
    return height;
}

/* ---- EXTRAS info-box re-wrap ----------------------------------------------
   The blue panel's copy arrives as four pre-wrapped lines at scale 0.7, with a
   fixed pitch of 0.75 x the line height. The panel itself is not on the 2D path
   we can scale, so instead each line is split into `q` word-boundary pieces and
   drawn at the larger size on a scaled pitch. `q = ceil(k * 1.15)` keeps every
   piece inside the original panel width even with kerning variance, and the
   block simply grows downward - it only occupies the top of a tall panel.

   Scoped by the EXTRAS header (g_extrasUntil), so 0.7-scale literals elsewhere
   are untouched. Each original line draws its own pieces and is then skipped. */
/* Collects the authored info-box lines so the whole paragraph can be joined and
   re-wrapped as one block. One-frame lag: the draw uses the previous frame's
   four lines, which are stable, so the first frame simply shows the original. */
struct InfoLineText {
    wchar_t text[512];
    float   width;
};

struct InfoBlockCache {
    bool     valid;
    int      xKey;
    float    scale;
    float    x, y0, pitch, sx, sy, itemH;
    unsigned count;
    DWORD    last;
    InfoLineText lines[16];
};

InfoBlockCache g_infoPending;
InfoBlockCache g_infoDraw;

void ClearInfoBlock(InfoBlockCache* block) {
    memset(block, 0, sizeof(*block));
}

unsigned WideLength(const wchar_t* text) {
    unsigned n = 0;
    while (text[n] != 0) {
        ++n;
    }
    return n;
}

void DrawWrappedInfo(const InfoBlockCache& block, unsigned node, unsigned item,
                     unsigned arg1, float k) {
    wchar_t paragraph[2048];
    unsigned p = 0;
    float totalWidth = 0.0f;
    float maxWidth = 0.0f;
    for (unsigned i = 0; i < block.count; ++i) {
        totalWidth += block.lines[i].width;
        if (block.lines[i].width > maxWidth) {
            maxWidth = block.lines[i].width;
        }
        const wchar_t* s = block.lines[i].text;
        while (*s == L' ' || *s == L'\t') {
            ++s;
        }
        if (p > 0 && p < 2047 && paragraph[p - 1] != L'-') {
            paragraph[p++] = L' ';
        }
        while (*s != 0 && p < 2047) {
            wchar_t c = *s++;
            if (c == L'\t') {
                c = L' ';
            }
            if (c == L' ' && p > 0 && paragraph[p - 1] == L' ') {
                continue;
            }
            paragraph[p++] = c;
        }
        while (p > 0 && paragraph[p - 1] == L' ') {
            --p;
        }
    }
    paragraph[p] = 0;
    if (p < 8 || totalWidth <= 0.0f || maxWidth <= 0.0f) {
        return;
    }

    /* Characters per line: the longest authored line fills the panel, and the
       average advance comes from the authored lines themselves. */
    const float avg = totalWidth / (float)p;
    if (avg <= 0.1f) {
        return;
    }
    const float panel = maxWidth * 1.02f;
    unsigned charsPerLine = (unsigned)((panel / (avg * k)) * 0.90f);
    if (charsPerLine < 8) charsPerLine = 8;
    if (charsPerLine > 250) charsPerLine = 250;

    wchar_t lines[26][512];
    unsigned lineCount = 0;
    unsigned i = 0;
    while (i < p && lineCount < 26) {
        unsigned lineStart = 0;
        unsigned lineEnd = 0;
        unsigned lineChars = 0;
        unsigned j = i;
        while (j < p) {
            unsigned ws = j;
            while (ws < p && paragraph[ws] == L' ') {
                ++ws;
            }
            unsigned we = ws;
            while (we < p && paragraph[we] != L' ') {
                ++we;
            }
            const unsigned wordLen = we - ws;
            if (wordLen == 0) {
                j = we;
                continue;
            }
            const unsigned add = (lineChars > 0 ? 1u : 0u) + wordLen;
            if (lineChars > 0 && lineChars + add > charsPerLine) {
                break;
            }
            if (lineChars == 0) {
                lineStart = ws;
            }
            lineChars += add;
            j = we;
            lineEnd = we;
        }
        if (lineEnd <= lineStart) {
            break;
        }
        unsigned n = lineEnd - lineStart;
        if (n > 511) n = 511;
        memcpy(lines[lineCount], paragraph + lineStart, n * sizeof(wchar_t));
        lines[lineCount][n] = 0;
        ++lineCount;
        i = lineEnd;
    }
    if (lineCount == 0) {
        return;
    }

    unsigned char nodeCopy[0x80];
    memcpy(nodeCopy, (void*)(uintptr_t)node, sizeof(nodeCopy));
    unsigned char itemCopy[0x60];
    memcpy(itemCopy, (void*)(uintptr_t)item, sizeof(itemCopy));
    const float newPitch = block.pitch * k;
    for (unsigned j = 0; j < lineCount; ++j) {
        const unsigned n = WideLength(lines[j]);
        *(unsigned*)(nodeCopy + 0x2c) = (unsigned)(uintptr_t)lines[j];
        *(unsigned*)(nodeCopy + 0x30) = n + 1;
        *(unsigned*)(nodeCopy + 0x34) = n + 1;
        *(float*)(itemCopy + 0x00) = block.x;
        *(float*)(itemCopy + 0x04) = block.y0 + (float)j * newPitch;
        *(float*)(itemCopy + 0x10) = block.sx * k;
        *(float*)(itemCopy + 0x14) = block.sy * k;
        g_drawStringOriginal(nodeCopy, arg1, (unsigned)(uintptr_t)itemCopy);
    }

    static bool logged = false;
    if (!logged) {
        logged = true;
        Log(EE_LEVEL_INFO, "hudscale: info block X=%g Y0=%g k=%.3f "
            "lines=%u chars/line=%u pitch=%g", block.x, block.y0, k,
            lineCount, charsPerLine, newPitch);
    }
}

bool DrawInfoBlock(unsigned node, unsigned item, unsigned arg1) {
    if (g_drawStringOriginal == NULL) {
        return false;
    }
    const DWORD now = GetTickCount();
    __try {
        const float authored = *(const float*)(uintptr_t)(item + 0x10);
        if (!(authored > 0.4f && authored < 0.95f)) {
            return false;
        }
        const float itemH = *(const float*)(uintptr_t)(item + 0x0c);
        if (itemH < 1.0f) {
            return false;
        }
        const wchar_t* text = *(const wchar_t**)(uintptr_t)(node + 0x2c);
        unsigned num = *(const unsigned*)(uintptr_t)(node + 0x30);
        if (!text || num < 2 || num > 512) {
            return false;
        }
        unsigned len = num;
        while (len > 0 && text[len - 1] == 0) {
            --len;
        }
        if (len < 4 || len > 511 || text[0] == L'<') {
            return false;
        }

        const float height = CanvasHeightNow();
        if (height <= 0.0f || g_settings.infoTextScale == 0) {
            return false;
        }
        float k = (height / (float)g_settings.infoTextReferenceHeight) *
                  ((float)g_settings.infoTextScale / 100.0f);
        if (k <= 1.02f) {
            return false;
        }
        if (k > 3.5f) {
            k = 3.5f;
        }

        const float x  = *(const float*)(uintptr_t)(item + 0x00);
        const float y  = *(const float*)(uintptr_t)(item + 0x04);
        const float sx = *(const float*)(uintptr_t)(item + 0x10);
        const float sy = *(const float*)(uintptr_t)(item + 0x14);
        const float pitch = itemH * 0.75f;

        /* The info panel's copy starts at a fixed fraction of the screen width
           (about 17.2%) at every resolution. Gate on that instead of on the
           EXTRAS header being drawn first, which depends on item order. */
        unsigned canvasWidth = RenderCanvasWidth();
        if (canvasWidth == 0) {
            canvasWidth = WindowClientWidth();
        }
        if (canvasWidth == 0) {
            return false;
        }
        const float xFraction = x / (float)canvasWidth;
        if (xFraction < 0.155f || xFraction > 0.19f) {
            return false;
        }
        if (pitch < 1.0f) {
            return false;
        }

        const int xKey = (int)(x + 0.5f);
        if (!g_infoPending.valid ||
            g_infoPending.xKey != xKey ||
            g_infoPending.scale < authored - 0.01f ||
            g_infoPending.scale > authored + 0.01f ||
            y < g_infoPending.y0 - pitch * 0.5f ||
            y > g_infoPending.y0 + 64.0f * pitch ||
            now - g_infoPending.last > 1500) {
            ClearInfoBlock(&g_infoPending);
            ClearInfoBlock(&g_infoDraw);
            g_infoPending.valid = true;
            g_infoPending.xKey = xKey;
            g_infoPending.scale = authored;
            g_infoPending.x = x;
            g_infoPending.y0 = y;
            g_infoPending.pitch = pitch;
            g_infoPending.sx = sx;
            g_infoPending.sy = sy;
            g_infoPending.itemH = itemH;
        }

        /* The block is drawn top to bottom every frame, so line 0 is the one at
           y0. Match on Y0 itself: the layout's line spacing scales with
           resolution while the glyph height does not, so a pitch-derived test
           misclassifies line 1 at 1080p. */
        const bool firstLine = g_infoPending.count == 0 ||
            (y > g_infoPending.y0 - 1.0f && y < g_infoPending.y0 + 1.0f);
        if (firstLine) {
            if (g_infoPending.count >= 2) {
                g_infoDraw = g_infoPending;
            }
            g_infoPending.count = 0;
        }
        if (g_infoPending.count < 16) {
            InfoLineText* line = &g_infoPending.lines[g_infoPending.count++];
            memcpy(line->text, text, len * sizeof(wchar_t));
            line->text[len] = 0;
            line->width = *(const float*)(uintptr_t)(node + 0x18);
        }
        g_infoPending.last = now;

        if (g_infoDraw.valid && g_infoDraw.count >= 2) {
            if (firstLine) {
                DrawWrappedInfo(g_infoDraw, node, item, arg1, k);
            }
            return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

extern "C" void NoteDrawString(const unsigned* p) {
    g_skipDrawString = 0;
    const unsigned item = p[2];
    const unsigned node = g_drawStringEcx;
    if (item == 0 || node == 0) {
        return;
    }

    /* The fix runs even when the diagnostic log is off. */
    if (g_settings.enabled && g_settings.frontendTextScale > 0) {
        if (ScaleFrontendOverlay(node, item, p[1])) {
            g_skipDrawString = 1;
            return;
        }
        if (DrawInfoBlock(node, item, p[1])) {
            g_skipDrawString = 1;
            return;
        }
    }

    if (!g_settings.logBlitter) {
        return;
    }
    __try {
        const unsigned ret = p[0];
        const float x   = *(const float*)(uintptr_t)(item + 0x00);
        const float y   = *(const float*)(uintptr_t)(item + 0x04);
        const float ih  = *(const float*)(uintptr_t)(item + 0x0c);
        const float sx  = *(const float*)(uintptr_t)(item + 0x10);
        const float sy  = *(const float*)(uintptr_t)(item + 0x14);
        const unsigned vt = *(const unsigned*)(uintptr_t)node;
        const unsigned scaleKey =
            (unsigned)(sx * 1000.0f) ^ ((unsigned)(sy * 1000.0f) << 12);
        const unsigned xKey = (unsigned)(x + 0.5f);
        const unsigned yKey = (unsigned)(y + 0.5f);

        for (unsigned i = 0; i < g_drawStringSeenCount; ++i) {
            const DrawStringSeen* s = &g_drawStringSeen[i];
            if (s->vt == vt && s->scaleKey == scaleKey &&
                s->xKey == xKey && s->yKey == yKey) {
                return;
            }
        }
        if (g_drawStringSeenCount >= kMaxDrawStringSeen) {
            return;
        }
        DrawStringSeen* seen = &g_drawStringSeen[g_drawStringSeenCount++];
        seen->vt = vt;
        seen->xKey = xKey;
        seen->yKey = yKey;
        seen->scaleKey = scaleKey;

        char preview[72];
        preview[0] = 0;
        if (!FindWideStringIn((const unsigned*)(uintptr_t)node, 0x100,
                              preview, sizeof(preview))) {
            FindWideStringIn((const unsigned*)(uintptr_t)item, 0x58,
                             preview, sizeof(preview));
        }

        const float* n = (const float*)(uintptr_t)node;
        Log(EE_LEVEL_INFO, "hudscale: textnode vt=%08X node=%08X item=%08X "
            "ret=%08X X=%g Y=%g SX=%g SY=%g itemH=%g "
            "n18=%g n1c=%g n28=%g n2c=%g n30=%g n34=%g text=\"%s\"",
            vt, node, item, ret, x, y, sx, sy, ih,
            n[0x18 / 4], n[0x1c / 4], n[0x28 / 4], n[0x2c / 4],
            n[0x30 / 4], n[0x34 / 4], preview);

        const unsigned* d = (const unsigned*)(uintptr_t)node;
        Log(EE_LEVEL_INFO, "hudscale: textnode dump %08X: "
            "%08X %08X %08X %08X %08X %08X %08X %08X "
            "%08X %08X %08X %08X %08X %08X %08X %08X",
            node, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7],
            d[8], d[9], d[10], d[11], d[12], d[13], d[14], d[15]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

extern "C" __declspec(naked) void DrawStringProbeDetour() {
    __asm {
        mov dword ptr [g_drawStringEcx], ecx
        pushad
        mov eax, esp
        add eax, 32
        push eax
        call NoteDrawString
        add esp, 4
        popad
        cmp dword ptr [g_skipDrawString], 0
        jne skipOriginal
        jmp dword ptr [g_drawStringTrampoline]
    skipOriginal:
        ret 8
    }
}

bool InstallDrawStringProbe() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        return false;
    }
    static const unsigned char kHead[] = { 0x83, 0xEC, 0x3C, 0x57, 0x8B, 0xF9 };
    unsigned char* site = (unsigned char*)(mainModule + 0x811810);
    if (memcmp(site, kHead, sizeof(kHead)) != 0) {
        Log(EE_LEVEL_ERROR, "hudscale: %08X does not start like UCanvas::DrawString "
            "- the drawstring probe is off", (unsigned)(uintptr_t)site);
        return false;
    }
    void* trampoline = hook::InstallJmpHook(site, (void*)&DrawStringProbeDetour, 6);
    if (!trampoline) {
        Log(EE_LEVEL_ERROR, "hudscale: could not hook UCanvas::DrawString at %08X",
            (unsigned)(uintptr_t)site);
        return false;
    }
    g_drawStringTrampoline = trampoline;
    g_drawStringOriginal = (DrawStringFn)trampoline;
    Log(EE_LEVEL_INFO, "hudscale: UCanvas::DrawString probe at %08X (RVA %08X)",
        (unsigned)(uintptr_t)site, (unsigned)(site - mainModule));
    return true;
}

bool InstallHook() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        Log(EE_LEVEL_ERROR, "hudscale: no main module - nothing hooked");
        return false;
    }

    const size_t imageSize = ModuleImageSize(mainModule);
    if (imageSize == 0) {
        Log(EE_LEVEL_ERROR, "hudscale: the main module has no readable PE header");
        return false;
    }

    const uintptr_t name = FindWideString(mainModule, imageSize, kTransitionsExecName);
    if (!name) {
        Log(EE_LEVEL_ERROR, "hudscale: the exec table has no entry called "
            "\"intUMKHUDWidgetexecUpdateTransitions\" - this build is not one this "
            "was written for, so the HUD is left alone");
        return false;
    }

    uintptr_t entry = 0;
    uintptr_t thunk = 0;
    if (!FindExecThunk(mainModule, imageSize, name, &entry, &thunk)) {
        Log(EE_LEVEL_ERROR, "hudscale: found the name at %08X but no exec-table entry "
            "with a recognisable thunk - the HUD is left alone", (unsigned)name);
        return false;
    }

    unsigned char* target = (unsigned char*)BodyFromThunk(thunk, mainModule, imageSize);
    if (!target) {
        Log(EE_LEVEL_ERROR, "hudscale: the thunk at %08X does not call a body inside "
            "the game - the HUD is left alone", (unsigned)thunk);
        return false;
    }

    if (target[0] != 0x51 || target[1] != 0x56 || target[2] != 0x8B ||
        target[3] != 0xF1 || target[4] != 0x8B || target[5] != 0x0D) {
        Log(EE_LEVEL_ERROR, "hudscale: %08X does not start like UpdateTransitions - "
            "the HUD is left alone", (unsigned)(uintptr_t)target);
        return false;
    }

    void* trampoline = hook::InstallJmpHook(target, (void*)&UpdateTransitionsDetour,
                                            kHookBytes);
    if (!trampoline) {
        Log(EE_LEVEL_ERROR, "hudscale: could not install the jump at %08X",
            (unsigned)(uintptr_t)target);
        return false;
    }

    g_realUpdateTransitions = (UpdateTransitionsFn)trampoline;
    Log(EE_LEVEL_INFO, "hudscale: hooked UpdateTransitions body at %08X (RVA %08X), "
        "reference height %u", (unsigned)(uintptr_t)target,
        (unsigned)((uintptr_t)target - mainModule), g_settings.referenceHeight);
    return true;
}

} // namespace

/* Exported for menumouse: when the HUD last updated, in GetTickCount terms. */
extern "C" __declspec(dllexport) int __cdecl EEGetSubtitleFont(void) {
    return SubtitleFontChoice();
}

extern "C" __declspec(dllexport) int __cdecl EESetSubtitleFont(int which) {
    const char* text = which == 1 ? kSubtitleOriginalA : kSubtitleEurostileA;
    if (g_iniPath.empty()) {
        Log(EE_LEVEL_WARN, "hudscale: subtitle font not saved - the ini path is not ready");
        return 0;
    }
    const BOOL ok = WritePrivateProfileStringA(
        "HUD", "SubtitleFont", text, g_iniPath.c_str());
    Log(EE_LEVEL_INFO,
        "hudscale: subtitle font -> %s (%s; the loader applies it before the "
        "engine reads its config next launch)",
        text, ok ? "saved" : "write failed");
    return ok ? 1 : 0;
}

extern "C" __declspec(dllexport) unsigned __cdecl EELastHudUpdateTick(void) {
    return g_lastHudUpdateTick;
}

extern "C" __declspec(dllexport) int __cdecl EEGetHideUi(void) {
    return (int)g_hideUi;
}

extern "C" __declspec(dllexport) void __cdecl EESetHideUi(int enabled) {
    g_hideUi = enabled ? 1u : 0u;
    Log(EE_LEVEL_INFO, "hudscale: hide all UI %s", enabled ? "on" : "off");
}

/* ---- frontend capture aspect ----------------------------------------------
   The main-menu character is captured into a square 1024x1024 target and the UI
   then stretches it across 16:9, which widened the face by about 1.78x. The
   capture camera builds its projection at 0x596D20 with
       divss xmm1,[esp+14h]   ; xScale = yScale / width
       mulss xmm1,[esp+18h]   ;          * height
   Replacing the pair with a divide by g_menuCaptureDivider makes the horizontal
   scale 9/16 of the vertical one (a 16:9 projection), and the value is read
   from writable memory so the panel can tune it while the game runs. */
const char* kMenuCapturePattern = "F3 0F 5E 4C 24 14 F3 0F 59 4C 24 18";

bool InstallMenuCaptureAspect() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        return false;
    }
    uintptr_t hits[2] = { 0 };
    const unsigned count = g_api->ScanModule(mainModule, kMenuCapturePattern, hits, 2);
    if (count != 1) {
        Log(EE_LEVEL_ERROR, "hudscale: the menu capture pattern matched %u places "
            "(expected 1) - the menu character aspect fix is off", count);
        return false;
    }
    const uintptr_t divider = (uintptr_t)&g_menuCaptureDividerLive;
    unsigned char patch[12] = {
        0xF3, 0x0F, 0x5E, 0x0D,
        (unsigned char)(divider & 0xFF),
        (unsigned char)((divider >> 8) & 0xFF),
        (unsigned char)((divider >> 16) & 0xFF),
        (unsigned char)((divider >> 24) & 0xFF),
        0x90, 0x90, 0x90, 0x90,
    };
    if (!hook::WriteBytes((void*)hits[0], patch, sizeof(patch))) {
        Log(EE_LEVEL_ERROR, "hudscale: could not patch the menu capture projection at %08X",
            (unsigned)hits[0]);
        return false;
    }
    Log(EE_LEVEL_INFO, "hudscale: menu capture aspect patched at %08X (RVA %08X), divider %.6f",
        (unsigned)hits[0], (unsigned)(hits[0] - mainModule), g_menuCaptureDivider);
    return true;
}

/* ---- frontend capture FOV -------------------------------------------------
   The capture camera reads its FieldOfView (degrees) from this+0x80 each time it
   builds a projection at 0x596C40, so hooking the entry lets the panel override
   the horizontal FOV live instead of editing MainMenuLevel.umap. The value is
   restored straight after the call, so nothing is left modified. */
const char* kMenuProjectionPattern =
    "55 8B EC 83 E4 F0 83 EC 58 56 8B F1 F6 86 8C 00 00 00 01";

typedef void (__fastcall* MenuProjFn)(void*, void*);
typedef float (__fastcall* MenuViewportDimFn)(void*, void*);
MenuProjFn g_menuProjOriginal = NULL;
unsigned   g_menuHFovCalls = 0;
/* Last 1024x1024 capture object that built its projection (the main-menu
   reflection camera). Kept so the panel sliders can rebuild its cached
   projection matrix in place while the menu is already on screen. */
void* g_menuCaptureSelf = NULL;
void* g_menuCaptureVtable = NULL;
void* g_menuCaptureViewport = NULL;
void* g_menuCaptureViewportVtable = NULL;
bool  g_menuCaptureIsSquare1024 = false;

void RefreshMenuCaptureProjection();

void __fastcall MenuProjectionDetour(void* self, void* unused) {
    if (!g_settings.enabled) {
        g_menuProjOriginal(self, unused);   /* master switch off: stock FOV */
        return;
    }
    /* Remember the main-menu reflection capture (its viewport getters report
       1024x1024) so slider changes can rebuild the projection live. */
    __try {
        void* vp = *(void**)((unsigned char*)self + 0x7c);
        if (vp) {
            void** vpt = *(void***)vp;
            MenuViewportDimFn getW = (MenuViewportDimFn)vpt[0x128 / 4];
            MenuViewportDimFn getH = (MenuViewportDimFn)vpt[0x124 / 4];
            const float w = getW(vp, NULL);
            const float h = getH(vp, NULL);
            if (w > 1023.0f && w < 1025.0f && h > 1023.0f && h < 1025.0f) {
                g_menuCaptureSelf = self;
                g_menuCaptureVtable = *(void**)self;
                g_menuCaptureViewport = vp;
                g_menuCaptureViewportVtable = (void*)vpt;
                g_menuCaptureIsSquare1024 = true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    float* fov = (float*)((unsigned char*)self + 0x80);
    float saved = 0.0f;
    __try {
        saved = *fov;
        *fov = g_menuHFov;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_menuProjOriginal(self, unused);
        return;
    }
    g_menuProjOriginal(self, unused);
    __try {
        *fov = saved;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    if (g_menuFaceY != 0) {
        /* The capture projection is a row-vector UE3 FMatrix at self+0xd0.
           Matrix[2][1] is the z->y clip-space shear: adding NDC units here
           shifts the whole captured image vertically (positive = up on
           screen) without touching the camera or the UI layout. */
        __try {
            float* matrix = (float*)((unsigned char*)self + 0xd0);
            matrix[9] += (float)g_menuFaceY * 0.005f;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    ++g_menuHFovCalls;
}

bool InstallMenuProjectionHook() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    if (!mainModule) {
        return false;
    }
    uintptr_t hits[2] = { 0 };
    const unsigned count = g_api->ScanModule(mainModule, kMenuProjectionPattern, hits, 2);
    if (count != 1) {
        Log(EE_LEVEL_ERROR, "hudscale: the menu projection pattern matched %u places "
            "(expected 1) - the live FOV control is off", count);
        return false;
    }
    g_menuProjOriginal = (MenuProjFn)hook::InstallJmpHook(
        (void*)hits[0], (void*)&MenuProjectionDetour, 6);
    if (!g_menuProjOriginal) {
        Log(EE_LEVEL_ERROR, "hudscale: could not hook the menu projection at %08X",
            (unsigned)hits[0]);
        return false;
    }
    Log(EE_LEVEL_INFO, "hudscale: menu projection hooked at %08X (RVA %08X)",
        (unsigned)hits[0], (unsigned)(hits[0] - mainModule));
    return true;
}

void RefreshMenuCaptureProjection() {
    if (!g_settings.enabled || !g_menuProjOriginal || !g_menuCaptureSelf ||
        !g_menuCaptureIsSquare1024) {
        return;
    }
    __try {
        if (*(void**)g_menuCaptureSelf != g_menuCaptureVtable) {
            g_menuCaptureSelf = NULL;
            return;
        }
        void* vp = *(void**)((unsigned char*)g_menuCaptureSelf + 0x7c);
        if (vp != g_menuCaptureViewport || *(void**)vp != g_menuCaptureViewportVtable) {
            g_menuCaptureSelf = NULL;
            return;
        }
        /* Re-run the projection builder on the cached capture object with the
           live divider, hFOV and face-Y values. */
        MenuProjectionDetour(g_menuCaptureSelf, NULL);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_menuCaptureSelf = NULL;
    }
}

extern "C" __declspec(dllexport) float __cdecl EEMenuCaptureGetHFov(void) {
    return g_menuHFov;
}

extern "C" __declspec(dllexport) void __cdecl EEMenuCaptureSetHFov(float degrees) {
    if (degrees < 10.0f) degrees = 10.0f;
    if (degrees > 150.0f) degrees = 150.0f;
    g_menuHFov = degrees;
    if (!g_iniPath.empty()) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d", (int)(degrees + 0.5f));
        WritePrivateProfileStringA("HUD", "MenuHFov", text, g_iniPath.c_str());
        WritePrivateProfileStringA(NULL, NULL, NULL, g_iniPath.c_str());
    }
    Log(EE_LEVEL_INFO, "hudscale: menu capture hFOV set to %.2f deg", g_menuHFov);
    RefreshMenuCaptureProjection();
}

extern "C" __declspec(dllexport) int __cdecl EEMenuCapturePerMille(void) {
    return (int)(g_menuCaptureDivider * 1000.0f + 0.5f);
}

/* Called by hudgui's slider. Writes the live value the patched projection reads,
   so the change is immediate, and persists it for the next launch. */
extern "C" __declspec(dllexport) void __cdecl EEMenuCaptureSetPerMille(int perMille) {
    if (perMille < 400) perMille = 400;
    if (perMille > 1200) perMille = 1200;
    g_menuCaptureDivider = (float)perMille / 1000.0f;
    SyncMenuCaptureDivider();
    if (!g_iniPath.empty()) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d", perMille);
        WritePrivateProfileStringA("HUD", "MenuAspectPerMille", text, g_iniPath.c_str());
        /* Force the profile cache out to disk; the panel may change this and the
           game can be closed without a clean shutdown. */
        WritePrivateProfileStringA(NULL, NULL, NULL, g_iniPath.c_str());
    }
    Log(EE_LEVEL_INFO, "hudscale: menu capture divider set to %.6f", g_menuCaptureDivider);
    RefreshMenuCaptureProjection();
}

typedef void (__cdecl *MenuFrameSetOffsetFn)(int);
void PushMenuFrameOffset() {
    HMODULE display = GetModuleHandleA("display.asi");
    if (!display) {
        return;
    }
    MenuFrameSetOffsetFn setter = (MenuFrameSetOffsetFn)GetProcAddress(
        display, "EEMenuFrameSetOffset");
    if (setter) {
        setter(g_settings.enabled ? g_menuFrameY : 0);
    }
}

extern "C" __declspec(dllexport) int __cdecl EEMenuCaptureFrameY(void) {
    return g_menuFrameY;
}

extern "C" __declspec(dllexport) void __cdecl EEMenuCaptureSetFrameY(int frameY) {
    if (frameY < -100) frameY = -100;
    if (frameY > 100) frameY = 100;
    g_menuFrameY = frameY;
    if (!g_iniPath.empty()) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d", frameY);
        WritePrivateProfileStringA("HUD", "MenuFrameY", text, g_iniPath.c_str());
        WritePrivateProfileStringA(NULL, NULL, NULL, g_iniPath.c_str());
    }
    Log(EE_LEVEL_INFO, "hudscale: menu reflection frame Y offset set to %d", g_menuFrameY);
    PushMenuFrameOffset();
}

extern "C" __declspec(dllexport) int __cdecl EEMenuCaptureFaceY(void) {
    return g_menuFaceY;
}

extern "C" __declspec(dllexport) void __cdecl EEMenuCaptureSetFaceY(int faceY) {
    if (faceY < -100) faceY = -100;
    if (faceY > 100) faceY = 100;
    g_menuFaceY = faceY;
    if (!g_iniPath.empty()) {
        char text[16];
        _snprintf_s(text, sizeof(text), _TRUNCATE, "%d", faceY);
        WritePrivateProfileStringA("HUD", "MenuFaceY", text, g_iniPath.c_str());
        WritePrivateProfileStringA(NULL, NULL, NULL, g_iniPath.c_str());
    }
    Log(EE_LEVEL_INFO, "hudscale: menu face Y offset set to %d", g_menuFaceY);
    RefreshMenuCaptureProjection();
}

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    const std::string directory = ModuleDirectory();
    g_iniPath = directory.empty() ? std::string() : directory + "\\hudscale.ini";
    WriteDefaultIniIfMissing(g_iniPath);
    LoadSettings(g_iniPath);
    PushMenuFrameOffset();

    if (g_settings.referenceHeight == 0) {
        Log(EE_LEVEL_WARN, "hudscale: ReferenceHeight=0 has no meaning; using 720");
        g_settings.referenceHeight = 720;
    }

    if (g_captionScaled) {
        Log(EE_LEVEL_INFO, "hudscale: caption text scaled (SubtitleScale %u%%)",
            g_settings.subtitleScale);
    }

    if (!InstallHook()) {
        return 0;
    }

    /* The tile hook carries the icon placement in BOTH modes and the diagnostic
       log when asked for, so it is installed whenever the plugin is on. Gating
       it on a diagnostic flag is how the icon offset silently stopped working
       once the flags were turned off (F-067). */
    InstallTileProbe();
    InstallTextScale();
    /* The blitter probe reads the subtitle wrapper's bytes to find its
       callee, so it has to run before that wrapper is itself patched. */
    InstallBlitterProbe();
    InstallDrawStringProbe();
    InstallSubtitleScale();
    InstallUiTextScale();
    InstallUiTileTextScale();
    InstallUiFontProbe();
    InstallMenuCaptureAspect();
    InstallMenuProjectionHook();

    /* The hooks are installed even when the switch starts off, so the panel can
       turn scaling on without a restart - which matters because the panel is
       what writes `Enabled` in the first place. With the switch off every hook
       writes the authored value back rather than skipping, so the HUD is the
       game's own and nothing accumulates. */
    g_subScale = g_settings.enabled ? (float)g_settings.subtitleScale / 100.0f : 1.0f;
    g_subScaleMinusOne = g_subScale - 1.0f;

    if (!g_settings.enabled) {
        Log(EE_LEVEL_INFO, "hudscale: disabled in hudscale.ini; hooks installed but "
            "inert, so the HUD is the game's own");
    }
    return 1;
}

/* End of plugin. */
