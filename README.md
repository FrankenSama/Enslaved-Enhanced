# Enslaved: Odyssey to the West - Enhanced

Drag-and-drop install, quality-of-life and visual plugin for **Enslaved: Odyssey to the West**

## What it does

- **Proper Resolution Scaling:** the in-game menu is inert, but with the patch you can render at any 16:9, 16:10 (Steam Deck) or 21:9 resolution
- **Borderless Window:** lets you play at render resolutions above your monitor's native screen
- **16:10 & Ultrawide 21:9 Support:** 16:10 keeps the authored horizontal FOV and gains vertical view; 21:9 uses a Hor+ field of view mapped from the game's live value. HUD/ring/icon scaling adapts, with 16:10 presets including 1280x800 for Steam Deck
- **Visual Stack (native DX9 shaders):** GT7 tonemapper + dither, 16-sample bloom, high-quality motion-blur replacement, rotated PCF shadows + denoise, reshaded material lighting, specular AA, SSAA, Texture LOD bias slider (default 0)
- **Motion blur controlled in-game:** the game's DISPLAY OPTIONS > MOTION BLUR row drives the 15-tap replacement; the choice persists across launches
- **HUD Scaling fixes**, **Hide HUD**, **Text Scaling (including subtitles)**, **Level Up screen scaling**
- **VSync toggle**
- **Front-edge Framerate Cap** (RTSS-style sleep+spin limiter, with the automatic Chapter 13 softlock guard)
- **F10 Settings panel:** sidebar layout (HUD / Display / Visuals / Panel), opacity slider, top-right stats box, resolution-independent scaling
- **16x anisotropic filtering**
- **Startup logos skip**
- **Optional debug menu**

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

No DXVK or ReShade is required. To uninstall, run `uninstall.bat` from that folder, or delete
`dinput8.dll` and the `EnslavedEnhanced` folder.

## Controls

- **F10** - settings panel (HUD, Display, Visuals, Panel). **Esc** closes it.
- Debug menu, if enabled - Backspace+Escape (or Back+Start / Select+Start).

## Configuration and logs

On first launch the loader and plugins create their own files:

```
EnslavedEnhanced\EnslavedEnhanced.ini
EnslavedEnhanced\plugins\display.ini
EnslavedEnhanced\plugins\framecap.ini
EnslavedEnhanced\plugins\hudscale.ini
EnslavedEnhanced\plugins\hudgui.ini
EnslavedEnhanced\plugins\visuals.ini
EnslavedEnhanced\plugins\introskip.ini
EnslavedEnhanced\shaderinject\*.bin      precompiled shader replacements (296)
```

An existing `.ini` is never overwritten by an update; delete one and the next launch recreates it
with the current defaults. The patch writes `EnslavedEnhanced\EnslavedEnhanced.log` and keeps the
previous run as `EnslavedEnhanced.log.previous.log`. For a support report, attach both logs and the
relevant `.ini`. The Panel page's **Open log folder** and **Copy log path** buttons get you there.

## Notes and known limitations

- The game's own RESOLUTION row is inert while the patch is installed; use the F10 Display page or
  `display.ini` instead.
- A live resolution change is not supported. Save the setting and restart: this engine build
  crashes inside its own live-resize path with a world loaded.
- Motion blur uses the game's own DISPLAY OPTIONS > MOTION BLUR option (accept the screen to apply).
- At 21:9, Bink cutscenes remain pillarboxed (the game's own media) and full-screen menus stay
  stretched. At 16:10 the main-menu capture keeps the 16:9-tuned framing and can read slightly
  narrower.
- The Chapter 13 frame-cap guard is verified through the next two checkpoints.

## Credits and licence

- **FrankenSama** - project and tuning.
- **Dear ImGui 1.93.1** - MIT; bundled with its licence; see `THIRD-PARTY-NOTICES.md`.
- Everything else is original work, MIT licensed; see `LICENSE`.

## Disclaimer

**AI disclosure**. Most source, including the hooks, scaling math, shader tooling and install
scripts, was generated from my directions. My role was to set the goals, supply reference captures
and targets, test every change in the game on real hardware and reject what didn't work, tune
values by eye against reference images, and to have the final say.
