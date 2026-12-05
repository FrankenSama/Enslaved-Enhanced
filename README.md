# Enslaved: Odyssey to the West - Enhanced

Drag-and-drop install, quality-of-life plugin for **Enslaved: Odyssey to the West**

## What it does

- **Resolution ownership.** The render size is set by `display.ini` / the F10 Display tab, not by
  the game's own RESOLUTION row, which is intentionally inert. Borderless rendering above the
  monitor's maximum resolution is supported.
- **Automatic resolution.** On first boot the patch reads the primary monitor's current 16:9 or
  21:9 mode and picks the matching preset: 720p, 1080p, 1440p or 4K, plus the 21:9 row
  (1680x720, 2560x1080, 3440x1440, 3840x1600).
- **Borderless window.** A monitor-sized window while the render resolution changes
  independently.
- **Ultrawide (21:9).** renders the world with a Hor+ field of view
- **HUD scaling.** Health/shield bars and glyphs, Trip's Status and the locator ring keep their
  proportion at 720p/1080p/1440p/4K, with an optional gameplay HUD hide toggle.
- **Text and subtitles.** Frontend, EXTRAS and HUD text stay legible at high resolution. Subtitles
  are larger, exactly centred, and can use the game's original font or Eurostile.
- **Frame cap and Chapter 13 softlock guard.** Caps the frame rate only around the Chapter 13 where Pigsy can stall above 60 FPS.
- **Startup logo skip.** Skips the startup logo movies.
- **Optional debug menu.** Set `DebugMenu=1` in `EnslavedEnhanced.ini`.

## Screenshots

**F10 settings panel:**

![F10 settings panel](assets/panel-1080.jpg)

**HUD fixes**

![HUD fixes comparison](assets/hud-compare.gif)

**16:9 vs 21:9**

![Ultrawide comparison](assets/ultrawide-compare.gif)


## Install
1. Extract the release zip into `Enslaved\Binaries\Win32` - the folder containing `Enslaved.exe`.
2. Launch the game from Steam.

To uninstall, run `uninstall.bat` from that folder, or delete `dinput8.dll` and the five `.asi`
files under `EnslavedEnhanced\plugins\`.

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
An existing `.ini` is never overwritten by an update; delete one and the next launch recreates it with the current defaults.

The patch writes `EnslavedEnhanced\EnslavedEnhanced.log` and keeps the previous run as `EnslavedEnhanced.log.previous.log`. For a support report, attach both logs and the relevant `.ini`. The Panel tab's **Open log folder** and **Copy log path** buttons get you there.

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

## Credits and licence

- **FrankenSama** - project and tuning.
- **Dear ImGui 1.93.1** - MIT; bundled with its licence; see `THIRD-PARTY-NOTICES.md`.
- Everything else is original work, MIT licensed; see `LICENSE`.

## Disclaimer

**AI disclosure**. All source, including the hooks, scaling math and install scripts, was generated from my directions. My role was to set the goals, supply reference captures and targets, test every change in the game on real hardware and reject what didn't work, tune values by eye against reference images, and to have the final say.