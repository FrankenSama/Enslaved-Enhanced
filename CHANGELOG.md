# Changelog

All notable changes to this project. The format follows Keep a Changelog; version numbers follow
`VERSIONING.md`.

## [Unreleased - local DXVK edition] - 2026-12-11

This is the local, unreleased **DXVK edition** branch (DXVK v3.2 wrapping the game's D3D9). The native 0.3.0 release below is unchanged and is not affected by these notes.

### Added

- Reshaded UE3 lighting: GT7 tonemap, bloom gather, motion-blur replacement, Specular AA, SSAA slider, and shadow refinement (32-tap rotated PCF, 3x3 mask denoise, 1-LSB dither).
- Live shadow tuning locked at `ShadowFilterRadius=10`, `ShadowDepthBias=0.1`, `ShadowFilterQualityBias=8`, `MaxShadowResolution=2048`, `ShadowTexelsPerPixel=2.0` (F-195, owner-approved).
- UE3 object layer (`GNames`/`GObjObjects`/property resolver) and a live LOD/cull audit; see `research/artifacts/ue3-object-layer.md`.
- LOD profiles: `safe-hq` (streaming pool 512 MB, skeletal LOD -1, scene-capture 2x) and `geom1` (foliage radius 1.5x), both owner-approved.

### Removed

- The entire upscaler / DLAA / TAA track (client, protocol, helper probes, `tools/upscaler`, TAA block, native velocity capture, F10 toggles, `Visuals` keys `Upscaler*`/`Taa*`/`DlssPreset`/`Dlaa*`) and the dead contact-shadow config. The DXVK interop types the MSAA path needs now live in `src/core/dxvk_interop.h`. See F-222.
- In-mod ambient occlusion and CMAA. ReShade MXAO + UI mask is the AO path; ReShade CMAA2 is the AA path.

### Fixed (cleanup pass)

- `display`: initialized the injected `c100.w` (was an uninitialized stack read); removed the per-call `SetPixelShaderConstantF` passthrough and the render-target/shader-dump probes; reset all cached shader handles on device Reset.
- `loader`: `Diagnostics` now defaults to 0 (matching the shipped ini); the subtitle-font rewrite handles the read-only `MonkeyEngine.ini` and preserves its attributes; auto-resolution checks its ini writes; refused/export-less plugins are unloaded; `ApiScanModule` only scans known modules and caps `maxHits`.
- `hook`: delay-IAT hooks now chain to the previous detour; jump displacements are range-checked; import descriptors are walked with a size bound.
- `hudscale`: the duplicate menu-capture path was removed in the first cleanup pass and then **deliberately restored** after owner feedback ??? its `0.750` divider + `50 deg` FOV is the approved framing; the loader's `MenuAspect` stays `0`. `hudgui`: removed the unguarded GEngine probe, flushes visual edits on close, restores the cursor on the title-bar X, and guards a failed window subclass.
- `framecap`: the limiter is now a **front-edge active-wait** limiter (RTSS "front edge sync" placement): the delay is applied immediately before the real Present, on a QPC grid, sleeping the bulk and spinning the last slice (capped at 3 ms). It also raises the 1 ms timer when the lock is enabled at runtime and logs front-edge/back-edge jitter every five seconds. Measured at 60 FPS: front-edge sd 0.01-0.03 ms, max 16.8 ms; back-edge sd ~0.6 ms. The camera hook is gated on the guard, the first armed tick cannot false-release, and the dead `BinkClose` hook is gone.
- Build: `/WX` on, per-binary export verification, stale plugin outputs pruned, and a complete diagnostic-forbidden list in `package.ps1`.

### Parked

- Water (per-frame planar reflection; no global cadence gate).
- `TEXTUREGROUP_World`/`WorldNormalMap` `LODBias=0` (crashes the build).
- Green-foliage `MaxDrawDistance` pop (needs a spawn-time hook, not a live write).

## [0.3.0] - 2026-12-04

### Added

- **Frame cap (`framecap.asi`).** A Present-based limiter with an F10 Display tab (lock checkbox and
  target slider; `framecap.ini`: `LockFps`, `MaxFps`).
- **Chapter 13 softlock guard.** The cap arms when `ReleaseClamp1.bik` opens, holds `GuardFps`
  (60 by default) through Pigsy's bomb window, and releases when the next cutscene starts (a
  relative FOV jump plus a camera teleport, so it is aspect-ratio independent), when another movie
  opens, when the camera object changes, or after `TimeoutSeconds`. While armed it overrides the
  manual lock; the lock (or no cap) resumes on release.
- **16x anisotropic filtering.** `display.asi` raises the D3D9 anisotropic ceiling to
  `MaxAnisotropy` (default 16) without overriding the game's per-texture filter choices;
  `MaxAnisotropy=0` turns it off. No hand-edited `MonkeyEngine.ini` is needed.
- **Display presets.** The F10 Display tab has 16:9 (720p/1080p/1440p/4K) and 21:9
  (720p/1080p/1440p/1600p) resolution rows. The 21:9 buttons also set the measured
  `OverlayIconScale` values (136/215/290/300, F-168/F-169). **Save display settings** writes
  `display.ini`; the setting applies on the next launch.
- **Automatic resolution.** `display.ini` gains `AutoResolution=1` (default). On every boot the
  loader reads the primary monitor's current mode, picks the matching 16:9 or 21:9 preset, writes it
  to `display.ini`, and sets the measured command-icon scale (136/215/290/300). The F10 Display tab
  has the matching **Match my monitor on startup** checkbox.
- **Subtitle font choice.** The F10 HUD tab switches between the game's original
  `MonkeyFonts.BasicFont` and the Eurostile30 captions; the choice is saved to the engine config and
  applies on the next launch. Game default is the new default.
- **HUD hide.** The F10 HUD tab hides the gameplay HUD (health/shield bars, ring, orb, prompts,
  reticle); menus, the F10 panel and dialogue/cutscene subtitles stay. It is a draw-time skip and does
  not touch widget state, so checkpoint loads are unaffected.

### Fixed

- **KI-001 / F-162:** the Chapter 13 Fore Chamber progression softlock above 60 FPS. Owner-confirmed
  through the next two checkpoints, uncapped, with no recurrence.

### Changed

- **Guard release test:** the Chapter 13 guard now releases on a relative FOV jump plus a camera
  teleport, so it works at 21:9 and does not mistake a speed/boost FOV change for the cutscene.
  While armed it overrides the manual lock; the lock (or no cap) resumes on release.
- **Resolution remains a next-launch setting.** A live Direct3D reset from the panel crashes this
  engine build inside its own resize path (`0xC0000005` at `0x14BDF3`); the panel therefore offers
  **Save display settings**, not Apply. `AutoResolution` handles the common case at boot.
- **F10 panel cleanup.** The HUD tab no longer shows internal class names. The Display tab now has
  **Window Mode** (including Borderless), a VSync toggle, and the frame-cap lock/slider; the separate
  Frame tab is gone. `KeepResolutionOnReset`, `KeepEngineSize` and `BorderlessFallback` remain
  ini-only. Dividers separate the option groups.
- **Support logs from the panel.** The Panel tab has **Open log folder** and **Copy log path**. The
  patch already writes a synchronous `EnslavedEnhanced.log` and keeps the previous run as
  `EnslavedEnhanced.log.previous.log`; players can attach both.
- **Shadow guidance:** `ShadowDepthBias=0.036` removes character self-shadow acne; the verified crisp
  preset is `MaxShadowResolution=4096`, `ShadowTexelsPerPixel=4.0` and
  `bEnableBranchingPCFShadows=False`. The patch does not edit the game's config. Edge pixelation and
  motion blur are deferred to Phase 2.

## [0.2.0] - 2026-12-03

### Added

- **Ultrawide (21:9) Hor+ field of view.** The game's live FOV is mapped per frame, so gameplay,
  cutscene zooms and the speed effect keep their authored framing while the world widens. New
  `display.ini` keys: `FovMode`, `BaseFov`, `FovStrength`, `FovFixed`, `FovMax`.
- **Speed-effect ceiling.** `FovMax` (default 90 degrees) stops the boost/speed ramp from reaching
  the fisheye region.
- **Command icon sizing.** `OverlayIconScale` now applies to the real icon tiles; default 300% for
  wide screens, adjustable in the F10 panel.

### Fixed

- **Locator ring shape.** The ring is drawn as a circle at non-16:9 aspects instead of a wide
  ellipse; the command icons sit on that circle.
- **Multi-fragment frontend prompts.** Lines such as "Press B to carry her" render on one straight
  baseline with natural spacing at 720p/1080p/1440p/2160p; the inter-fragment step scales with the
  font plus a 12% ink margin, capped so 1440p and 2160p are unchanged.

### Changed

- 16:9 and narrower are unchanged: the FOV map is the identity, so existing users see no difference.
- Bink cutscenes remain pillarboxed at 21:9 (KI-009 closed; FMV quirk, no code needed).

### Known issues

- KI-001/002 high-FPS progression reports are not yet reproduced; the community workarounds remain
  valid.
- The full-screen SHIELD/command menu is a 16:9 composition and stretches at 21:9; accepted as a
  quirk for now.

## [0.1.0] - 2026-12-01

### Added

- `dinput8.dll` loader plus `display`, `hudscale`, `hudgui` and `introskip` plugins.
- Resolution ownership and borderless mode; HUD, UI, frontend and subtitle scaling; locator-ring
  padding; orb-counter alignment; F10 settings panel; startup logo skip.
- Packaged installer, uninstaller, MIT licence and third-party notices.
