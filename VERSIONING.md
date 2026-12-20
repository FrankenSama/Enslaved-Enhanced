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

- **One source of truth:** `src/loader/version.h` (`EE_VERSION`). The release script reads it;
  the git tag is `vX.Y.Z`; `VERSION.txt` is generated from the same string.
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
  deferred to the Vulkan/DXVK edition. **This is the latest public release** (`main` at
  `6cd420f`, tag `v0.5.0`; repackaged zip 1,169,941 B SHA-256 `4FB2AE2D...`).
- **DXVK edition (unreleased, `dxvk-edition` branch; version number not yet assigned)** - built
  on 0.5.0's feature set with the native **D3D10** renderer -> **DXVK 3.2 x32** -> Vulkan as the
  new base (no longer the D3D9 renderer through DXVK). The D3D10 port covers the HUD/hologram
  overlay, display/swapchain/window/borderless/VSync, 10-bit SDR swap chain, SSAA, live sampler
  AF/MipBias, DXGI fullscreen validation + `SetFullscreenState`/`ResizeBuffers` handling, frame
  cap, F10 panel (embedded SM4 ImGui backend), and the post/bloom/shadow/motion-blur shader stack
  via `shaderinject10` (32-tap procedural PCF across all 12 non-branching shadow permutations +
  4-tap bilinear 3x3-equivalent shadow-mask denoise (SV_Position-aligned PS, F-258), 887-blob
  Specular AA material map); the
  loader selects D3D10 on every launch. Branch pushed to `origin/dxvk-edition`; not tagged or
  released; the parity pass (`07464c7`) and 4K performance/shadow-blur follow-ups (including the F-258
  denoise UV fix) are local, unpushed commits. See `docs/project/DXVK_RELEASE_READINESS.md` for the remaining gaps
  (optional branching-PCF permutations, packaging/QA).
