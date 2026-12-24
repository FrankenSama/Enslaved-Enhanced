# Versioning

This project follows Semantic Versioning 2.0.0 (`MAJOR.MINOR.PATCH`). It is a game patch, not a
library, so the "public API" is the **player-facing contract**: the installed file layout, the
loader/plugin API, the ini keys, and the supported game build.

## Rules

| Bump | When | Examples |
|---|---|---|
| **MAJOR** | The contract breaks, or the player must act | loader/plugin API change, ini key renamed or removed, install layout change, dropping the supported game build, a config migration |
| **MINOR** | New capability, backward compatible | ultrawide FOV, a new plugin, a new option or tab, a newly supported aspect ratio or resolution |
| **PATCH** | Fix or tuning only | prompt alignment, ring shape, FOV ceiling, docs, performance |

- **Phases are not versions.** "Phase 2" is a roadmap concept and may span several minors. Do not
  bump MAJOR because a phase ended.
- **`0.y.z` is pre-stable.** SemVer says anything may change before 1.0.0. `1.0.0` is the first
  release that promises compatibility across updates.
- **Pre-releases**, if ever needed, use `-rc.N` or `-beta.N` (for example `0.3.0-rc.1`).

## Mechanics

- **One source of truth:** `src/loader/version.h` (`EE_VERSION`). The release script reads it and
  the git tag is `vX.Y.Z`. From 0.5.1 onward the release payload ships documentation as a single
  plain-text `README.txt` only (no `INSTALL.txt`, `LICENSE.txt`, `THIRD-PARTY-NOTICES.txt` or
  `VERSION.txt`); `docs/RELEASE_README.txt` is its source.
- Every release updates `CHANGELOG.md`. Release notes state the supported build (`F0C4BEBE`) and any
  migration or breaking-change note.
- The zip is named `EnslavedEnhanced-X.Y.Z.zip`; the zip root is the payload.

## Current

- **0.1.0** - first packaged Phase 1 engine layer.
- **0.2.0** - ultrawide pass (Hor+ FOV with cutscene preservation, round locator ring, 300% icons,
  prompt-line fix, including the 720p/1080p prompt-spacing patch folded in before publication).
- **0.3.0** - Chapter 13 frame cap/softlock guard (`framecap.asi`), 16x anisotropic filtering, and
  the verified shadow tuning guidance. Motion blur and the shadow edge look are deferred to Phase 2.
- **0.4.0** - native DX9 visual stack (GT7 tonemap, bloom, motion-blur replacement,
  32-tap PCF shadows, reshaded lighting, SSAA, LOD bias), 16:10/Steam Deck support, redesigned
  F10 panel, front-edge frame limiter and frametime fixes, native DISPLAY OPTIONS motion-blur
  control, Level Up scaling fixes.
- **0.5.0** - native D3D10 HUD fixed on the game's D3D10 renderer (GitHub issue #1: LDR canvas
  and holo/UI overlays `D3D10HudFix`, `AllowD3D10` left to the player; Locator/command ring, Trip
  Shop / Level Up wheel, Chapter 3/5 smoke and Level Up wheel label centring follow-ups; native
  D3D10 MSAA cap `D3D10MaxMsaa=1` default), every-frame 1024x1024 water reflections, 10-bit SDR
  output, foliage uncull and Massive-LOD high-detail buildings, Model LOD bias slider, and
  evaluated LOD/streaming/foliage leads closed with no config changes. MSAA (issue #3) is
  deferred to the Vulkan/DXVK edition.
- **0.5.1** - panel localization (11 languages: English, Español, Français, Deutsch, Italiano,
  Português (Brasil), Čeština, Magyar, Bahasa Indonesia, Polski, Русский; `[Panel] Language` in
  `hudgui.ini`, panel-only), Panel-tab **Check for updates** button (GitHub latest release,
  async WinHTTP), localized Close-button sizing, a resolution/aspect-ratio text/HUD/subtitle
  verification pass across the 16:9, 16:10 and 21:9 presets, recorded 4K HUD reference values
  (from the owner's 4K `hudscale.ini`, kept as the visual reference/defaults; every resolution
  including 4K remains editable - the interim F-276 4K lock was removed in F-281), plus a height
  formula for command icons:
  the stored 0..300 reference is scaled by `canvasH / 2160` on 16:9, 16:10 and 21:9
  (owner-approved default, F-280), so every preset matches the recorded 4K look
  (720p/1080p/1440p, 800p/1200p/1600p/2400p, 1680x720/2560x1080/3440x1440/3840x1600). 300% is
  the default command-icon value at 4K and on every preset, and the F10 slider remains editable
  at 4K as everywhere else (F-283; the interim F-282 4K pin was removed after owner clarification). The earlier F-279 21:9 variant using `canvasH / 1600`
  for the recorded 3840x1600 look was superseded the same day and is kept in the docs as history.
  The old measured per-resolution tables (16:10 800p 138%, 21:9 136/215/290) are superseded and
  the locator ring is height-proportional on every aspect. The shipped default INI templates
  were reorganised with one-sentence comments for every setting (`visuals.ini` now gets a
  commented first-run template; F-284). No loader API, shader or ini-contract breaking changes. **This is the current public release**
  (`main` at `07d89b8`, tag `v0.5.1`; `release/EnslavedEnhanced-0.5.1.zip` 1,197,826 B
  SHA-256 `097908C2...`).
- **DXVK edition (unreleased, `dxvk-edition` branch; currently builds as 0.5.1)** - built on
  0.5.1's feature set (including panel localization in 11 languages, Check for updates, the
  command-icon height formulas, 4K-editable HUD and commented INI templates) with the native
  **D3D10** renderer -> **DXVK 3.2 x32** -> Vulkan as the new base (no longer the D3D9 renderer
  through DXVK). The D3D10 port covers the HUD/hologram overlay,
  display/swapchain/window/borderless/VSync, 10-bit SDR swap chain, SSAA, live sampler AF/MipBias,
  DXGI fullscreen validation + `SetFullscreenState`/`ResizeBuffers` handling, frame cap, F10 panel
  (embedded SM4 ImGui backend), and the post/bloom/shadow/motion-blur shader stack via
  `shaderinject10` (32-tap PCF across all 12 non-branching shadow permutations, 4-tap bilinear
  3x3-equivalent shadow-mask denoise, 956-blob SM4 set including the Specular AA material map,
  and the live PCSS shadow path); the loader selects D3D10 on every launch. Not tagged or
  released; see `docs/project/DXVK_RELEASE_READINESS.md` for the remaining gaps (packaging/QA).
