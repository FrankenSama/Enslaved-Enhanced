# Enslaved: Odyssey to the West - Enhanced

Unofficial quality-of-life patch for the Steam PC release of **Enslaved: Odyssey to the West**
(app ID 245280), by FrankenSama.

Drag-and-drop install. No game files are redistributed. `Enslaved.exe` is never modified on disk;
the loader patches memory at runtime.

Current release: **0.3.0**. MIT licensed. Not affiliated with or endorsed by Bandai Namco or
Ninja Theory.

## What it does

- **Resolution ownership.** The render size is set by `display.ini` / the F10 Display tab, not by
  the game's own RESOLUTION row, which is intentionally inert. Borderless rendering above the
  monitor's own mode is supported.
- **Automatic resolution.** On first boot the patch reads the primary monitor's current 16:9 or
  21:9 mode and picks the matching preset: 720p, 1080p, 1440p or 4K, plus the 21:9 row
  (1680x720, 2560x1080, 3440x1440, 3840x1600).
- **Borderless window.** A monitor-sized, chrome-free window while the render resolution changes
  independently. Fullscreen falls back safely when the display lacks the requested mode.
- **Ultrawide (21:9).** Hor+ field of view mapped from the game's own live value, so cutscene zooms
  keep their framing. A 90 degree ceiling tames the speed effect; the locator ring is round and the
  command icons are sized for wide screens. At 16:9 this changes nothing. Pre-rendered cutscenes
  stay pillarboxed.
- **HUD scaling.** Health/shield bars, bar glyphs, Trip's Status and the locator ring keep their
  proportion at 720p/1080p/1440p/4K, with an optional gameplay HUD hide.
- **Text and subtitles.** Frontend, EXTRAS and HUD text stay legible at high resolution. Subtitles
  are larger, exactly centred, and can use the game's original font or Eurostile.
- **F10 settings panel.** HUD, Display and Panel tabs. HUD edits and the frame-rate lock/slider
  apply live; resolution, Window Mode and VSync apply on the next launch. The Panel tab has
  **Open log folder** and **Copy log path** for support.
- **Frame cap and Chapter 13 softlock guard.** The Display tab locks a manual cap and sets the
  target. A guard caps only the Fore Chamber bomb window and releases at the next cutscene, so
  Pigsy's third bomb is not lost to the high-FPS stall.
- **16x anisotropic filtering.** Raised through the Direct3D sampler state, with no game ini edit.
- **Startup logo skip.** Reproduces the game's own `-nostartupmovies` behaviour without a launch
  option.
- **Optional debug menu.** Set `DebugMenu=1` in `EnslavedEnhanced.ini` (testing aid).

## Install

1. Close the game completely.
2. Extract the release zip into `Enslaved\Binaries\Win32` - the folder containing `Enslaved.exe`.
3. Launch the game from Steam.

The zip root is the payload, so there is no separate installer.

To uninstall, run `uninstall.bat` from that folder, or delete `dinput8.dll` and the five `.asi`
files under `EnslavedEnhanced\plugins\`.

**Requirements:** the Steam PC build with SHA-256 prefix `F0C4BEBE` (the loader verifies it),
Windows, and no ReShade/RenoDX.

## Controls

- **F10** - settings panel (HUD, Display and Panel tabs).
- Debug menu, if enabled - Backspace+Escape (or Back+Start / Select+Start).

## Configuration and logs

On first launch the loader and plugins create their own files:

```
EnslavedEnhanced\EnslavedEnhanced.ini
EnslavedEnhanced\plugins\display.ini
EnslavedEnhanced\plugins\framecap.ini
EnslavedEnhanced\plugins\hudscale.ini
EnslavedEnhanced\plugins\hudgui.ini
EnslavedEnhanced\plugins\introskip.ini
```

The files are grouped from the most-used to the least-used keys and every key has a one-sentence
explanation. Edit them directly or use the F10 panel. An existing `.ini` is never overwritten by an
update; delete one and the next launch recreates it with the current defaults.

The patch writes `EnslavedEnhanced\EnslavedEnhanced.log` and keeps the previous run as
`EnslavedEnhanced.log.previous.log`. For a support report, attach both logs and the relevant
`.ini`. The Panel tab's **Open log folder** and **Copy log path** buttons get you there.

## Notes and known limitations

- The game's own RESOLUTION row is inert while the patch is installed; use the F10 Display tab or
  `display.ini` instead.
- A live resolution change is not supported. Save the setting and restart: this engine build
  crashes inside its own live-resize path with a world loaded.
- At 21:9, Bink cutscenes remain pillarboxed (the game's own media) and full-screen menus stay
  stretched.
- The Chapter 13 frame-cap guard is verified through the next two checkpoints; the tram puzzle at
  uncapped rates remains a separate known issue.
- Shadow-edge polish and motion blur are planned for a later phase; character shadow acne has an
  optional `ShadowDepthBias=0.036` config fix.

## Source

The patch source is in `src/`, with the vendored Dear ImGui under `src/third_party/`. It builds as a
32-bit Windows DLL set with MSVC; the release payload is `dinput8.dll` plus the five `.asi`
plugins.

## Credits and licence

- **FrankenSama** - project and tuning.
- **Dear ImGui 1.93.1** - MIT; bundled with its licence; see `THIRD-PARTY-NOTICES.md`.
- Everything else is original work, MIT licensed; see `LICENSE`.

Unofficial fan work. No game files are included or redistributed.
