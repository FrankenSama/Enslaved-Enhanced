# Enslaved: Odyssey to the West - Enhanced

Quality-of-life plugin for **Enslaved: Odyssey to the West**

## What it does

- **Proper Resolution Scaling**: the in-game menu is inert, but with the patch you can render at any 16:9, 16:10 (Steam Deck) or 21:9 resolutions
- **Borderless Window**: Lets you play at render resolutions above your supported monitor screen (and it's honestly the better option)
- **16:10 (Steam Deck) & Ultrawide 21:9 Support**: 16:10 keeps the original hor FOV and gains vert+ view; 21:9 uses a Hor+ field of view mapped from the game's original value.
- **Visual Stack**: GT7 tonemapper + dither, 16-sample bloom, high-quality motion-blur, rotated PCF shadows + denoise, reshaded material lighting, specular AA, SSAA, Texture LOD bias slider, 10-bit SDR output, higher quality water reflections, foliage/Massive-LOD distance fixes and a Model LOD bias slider
- **HUD Scaling fixes, Hide HUD, Text Scaling (including subtitles)**
- **VSync Toggle** 
- **Framerate Cap** (Automatically caps the frame rate around Chapter 13 where Pigsy can stall above 60 FPS)
- **RTSS-Style Front-Edge Sync Framerate Limiter** (flat frametimes at the cost of some minor latency; similar to console game's smoothness)
- **F10 / L3+R3 Settings panel**, localized in 11 languages: English, Espa?ol, Fran?ais, Deutsch,
  Italiano, Portugu?s (Brasil), ?e?tina, Magyar, Bahasa Indonesia, Polski and ??????? (automatic
  Windows language detection or a selector on the Panel tab; panel only - the game's text and
  subtitles are unchanged)
- **Check for updates** button on the Panel tab (queries the latest GitHub release and links to it)
- **Startup logos skip**
- **Optional debug menu**

## Screenshots

**Settings panel:**

![F10 settings panel](assets/panel-1080.jpg)

**HUD fixes**

![HUD fixes comparison](assets/hud-compare.gif)

**16:9 vs 21:9**

![Ultrawide comparison](assets/ultrawide-compare.gif)

## Install

1. Extract the release zip into `Enslaved\Binaries\Win32` - the folder containing `Enslaved.exe`.
2. Launch the game from Steam.

To uninstall, run `uninstall.bat` from that folder, or delete
`dinput8.dll` and the `EnslavedEnhanced` folder.

## Controls

- **F10** / **L3+R3** - settings panel (HUD, Display, Visuals, Panel). **Esc** closes it.
- Debug menu, if enabled - Backspace+Escape (or Back+Start / Select+Start).

## Configuration and logs

On first launch the loader and plugins create their own files:

```
EnslavedEnhanced\
├─ EnslavedEnhanced.ini
├─ plugins\
│  ├─ display.ini
│  ├─ framecap.ini
│  ├─ hudscale.ini
│  ├─ hudgui.ini
│  ├─ visuals.ini
│  └─ introskip.ini
└─ shaderinject\*.bin   (296 precompiled shader replacements)
```

An existing `.ini` is never overwritten by an update; delete one and the next launch recreates it
with the current defaults. The patch writes `EnslavedEnhanced\EnslavedEnhanced.log` and keeps the
previous run as `EnslavedEnhanced.log.previous.log`. For a support report, attach both logs and the
relevant `.ini`. The Panel page's **Open log folder** and **Copy log path** buttons get you there.
The panel language is stored in `hudgui.ini` as `[Panel] Language=auto|en|es|fr|de|it|pt-BR|cs|hu|id|pl|ru`
(`auto` follows the Windows display language).

## Notes and known limitations

- The game's own RESOLUTION row is inert while the patch is installed; use the F10 Display page or
  `display.ini` instead.
- The native Direct3D 10 renderer (`AllowD3D10=True` in your user `MonkeyEngine.ini`, or
  `-d3d10`) is allowed and its overbright HUD is fixed by default (GitHub issue #1): the patch
  composites the HUD/canvas pass and the depth-tested UI/hologram passes (Locator/command ring,
  Trip Shop / Level Up wheel, menu holo overlays) in LDR so they keep their normal colours and
  scene occlusion, while Chapter 3/5 scene smoke stays in the HDR target. Set
  `[Display] D3D10HudFix=0` in `display.ini` for the stock D3D10 HUD path. Native D3D10 MSAA is
  capped to 1x by default for smooth 4K performance (`[Display] D3D10MaxMsaa=1`; `2`/`4`/`8` =
  cap, `0` = engine stock MSAA). D3D9 runs never load D3D10/DXGI or install the D3D10 hooks. The
  D3D9-only display, panel and frame-cap features still apply only to the D3D9 renderer.
- A live resolution change is not supported. Save the setting and restart: this engine build
  crashes inside its own live-resize path with a world loaded.
- At 21:9, Bink cutscenes remain pillarboxed (the game's own media) and full-screen menus stay
  stretched. At 16:10 the main-menu capture keeps the 16:9-tuned framing and can read slightly
  narrower.
- The Chapter 13 frame-cap guard is verified through the next two checkpoints.

## Credits and licence

- **FrankenSama** - project and tuning.
- **Dear ImGui 1.93.1** - MIT; bundled with its licence; see `THIRD-PARTY-NOTICES.md`.
- Everything else is original work, MIT licensed; see `LICENSE`.
- Not affiliated with or endorsed by Bandai Namco or Ninja Theory.

## Disclaimer

**AI disclosure**. Most source, including the hooks, scaling math, shader tooling and install
scripts, was generated from my directions. My role was to set the goals, supply reference captures
and targets, test every change in the game on real hardware and reject what didn't work, tune
values by eye against reference images, and to have the final say.
