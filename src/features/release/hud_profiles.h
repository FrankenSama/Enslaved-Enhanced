/* ---------------------------------------------------------------------------
   Enslaved Enhanced - locked HUD value profiles (per render resolution)
   ---------------------------------------------------------------------------
   The F10 HUD sliders tune a single hudscale.ini, but the correct locator-ring
   and HUD values can differ between render resolutions/aspect ratios. A locked
   profile pins the complete set of HUD-tab values for one render canvas size
   (width x height, portrait of the actual backbuffer/canvas).

   When the active canvas matches a profile:
     - hudscale.asi applies the profile's values on top of hudscale.ini (so the
       locked resolution always renders with these values, whatever another
       resolution last wrote to the shared ini);
     - hudgui.asi shows the profile's values in the HUD tab and disables its
       controls (the lock notice names the resolution).
   Resolutions without a profile stay editable through the F10 HUD tab exactly
   as before, so more profiles can be added here as they are tuned.

   Shared by hudscale.cpp and hudgui.cpp. Keep values in sync with the owner's
   hudscale.ini snapshot in research/artifacts/hudscale-locks-20261223/.
   --------------------------------------------------------------------------- */
#ifndef EE_HUD_PROFILES_H
#define EE_HUD_PROFILES_H

struct LockedHudProfile {
    unsigned width;
    unsigned height;
    /* HUD tab / hudscale.ini [HUD] values */
    int enabled;
    int hideHud;
    int scalePercent;
    int materialBrightness;
    int textScale;
    int subtitleScale;
    int captionDX;
    const char* subtitleFont;
    int barIconScale;
    int barIconOffsetX;
    int barIconOffsetY;
    int tripsStatusScale;
    int overlayScale;
    int overlayOffsetX;
    int overlayOffsetY;
    int overlayIconScale;
    int commandOffsetX;
    int commandOffsetY;
    int reticleScale;
    int orbTextDX;
    int orbTextDY;
    int debugOrb;
    int debugOrbValue;
    int uiTextScale;
    int uiTextReferenceHeight;
    int frontendTextScale;
    int frontendTextReferenceHeight;
    int infoTextScale;
    int infoTextReferenceHeight;
    int referenceHeight;
    int menuAspectPerMille;
    int menuHFov;
    int logFirst;
    int logTiles;
    int logTextures;
    int logTextCallers;
    int logScale;
};

static const LockedHudProfile kLockedHudProfiles[] = {
    /* 16:9 4K (3840x2160) - owner-locked 2026-12-23 from the live 4K
       hudscale.ini (SHA-256 F67F07FFC589203C...):
       HUD 92, bars 68/-3/-7, status 81, ring 70 at -12/-19, icons 300,
       wheel 0/0, orb text 50/39, subtitles 130, UI 100, menu 750/45. */
    { 3840, 2160,
      1, 0,                         /* Enabled, HideHud */
      92, 100, 100, 130, 0,         /* ScalePercent, MaterialBrightness, TextScale, SubtitleScale, CaptionDX */
      "MonkeyFonts.BasicFont",
      68, -3, -7, 81,               /* BarIconScale, BarIconOffsetX/Y, TripsStatusScale */
      70, -12, -19, 300,            /* OverlayScale, OverlayOffsetX/Y, OverlayIconScale */
      0, 0, 100,                    /* CommandOffsetX/Y, ReticleScale */
      50, 39, 0, 1291,              /* OrbTextDX/Y, DebugOrb, DebugOrbValue */
      100, 720,                     /* UiTextScale, UiTextReferenceHeight */
      100, 1440,                    /* FrontendTextScale, FrontendTextReferenceHeight */
      100, 720,                     /* InfoTextScale, InfoTextReferenceHeight */
      720, 750, 45,                 /* ReferenceHeight, MenuAspectPerMille, MenuHFov */
      0, 0, 0, 0, 0 },              /* LogFirst, LogTiles, LogTextures, LogTextCallers, LogScale */
};

static const int kLockedHudProfileCount =
    (int)(sizeof(kLockedHudProfiles) / sizeof(kLockedHudProfiles[0]));

inline const LockedHudProfile* FindLockedHudProfile(unsigned width,
                                                    unsigned height) {
    for (int i = 0; i < kLockedHudProfileCount; ++i) {
        if (kLockedHudProfiles[i].width == width &&
            kLockedHudProfiles[i].height == height) {
            return &kLockedHudProfiles[i];
        }
    }
    return NULL;
}

#endif /* EE_HUD_PROFILES_H */
