# Enslaved: Odyssey to the West - Enhanced

Drag-and-drop install, quality-of-life plugin for **Enslaved: Odyssey to the West**

## What it does

- **Proper Resolution Scaling:** the in-game menu is inert, but with the patch, you can scale the game at any 16:9 or 21:9 resolution
- **Borderless Window:** Lets you play at render resolutions above your supported monitor screen (and it's honestly the better option)
- **Ultrawide 21:9 Support:** It now scales properly with a Hor+ field of view, showing more on the sides instead of cropping top and bottom
- **HUD Scaling fixes**
- **Hide HUD**
- **Text Scaling (including subtitles)**
- **VSync toggle**
- **Framerate Cap** (Automatically caps the frame rate around Chapter 13 where Pigsy can stall above 60 FPS)
- **F10 Settings panel**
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

## Credits and licence

- **FrankenSama** - project and tuning.
- **Dear ImGui 1.93.1** - MIT; bundled with its licence; see `THIRD-PARTY-NOTICES.md`.
- Everything else is original work, MIT licensed; see `LICENSE`.

## Disclaimer

**AI disclosure**. Most source, including the hooks, scaling math and install scripts, was generated from my directions. My role was to set the goals, supply reference captures and targets, test every change in the game on real hardware and reject what didn't work, tune values by eye against reference images, and to have the final say.