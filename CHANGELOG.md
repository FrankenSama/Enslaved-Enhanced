# Changelog

All notable changes to this project. The format follows Keep a Changelog; version numbers follow
`VERSIONING.md`.

## [Unreleased - DXVK edition] - 2026-12-20

Unreleased **DXVK edition** line. Since 2026-12-19 it is intentionally based on the game's native **D3D10** renderer (`AllowD3D10=True` / `-d3d10`) running through **DXVK 3.2 x32** (`dxgi.dll`, `d3d10core.dll`, `d3d11.dll`) to Vulkan, with the DX9-edition feature set ported to D3D10. It is not a public release; the shipped main build is 0.5.1 (D3D9/D3D10 native).

### D3D10 renderer base and shell port (2026-12-19/20)

- **Main-menu Trip face/hair lighting fixed (2026-12-20):** the D3D10 shadow-projection replacements (`BA08E0D2`, `5C31AD5C`) relied on the engine's `SampleOffsets` table, which the D3D10 renderer never fills because its stock shader leaves it unused; all 32 PCF taps collapsed onto one point, losing self-shadowing and over-lighting Trip's hair/face in the main-menu capture. Rebuilt both blobs with a procedural 32-tap per-pixel rotated PCF footprint derived from `ShadowBufferSize` (radius 2 shadow texels, `EE_ShadowParams.w` overridable) plus the receiver bias/slope; the main menu matches the stock look again and gameplay shadows stay soft.

- **DXVK edition default renderer on normal launches:** the loader rewrites `[SystemSettings] AllowD3D10=True` in the user `MonkeyEngine.ini` before the engine reads it (preserving the ReadOnly attribute), so launching Enslaved from Steam with no launch options always starts on the native D3D10 renderer through DXVK 3.2. Verified with a no-argument launch: loader log `d3d10: AllowD3D10=True applied before the engine started`, display/hudgui/framecap D3D10 paths armed, DXVK logs written, SM4 shaders replaced, main menu rendered. The owner `MonkeyEngine.ini` now carries `AllowD3D10=True` (41,553 B, SHA-256 `274DD159E9FCF032...`, ReadOnly).
- **D3D10 HUD fix under DXVK and ReShade (`137b19b`):** `d3d10_hud_fix.inc` hooks the D3D10 device **vtable slots** directly (`ApplyD3D10DeviceVtableHooks`) so the LDR HUD/hologram overlay chain sits in front of ReShade's D3D10 wrapper as well as native D3D10; the overlay composite finds the device by `usedThisFrame` instead of `swapChain->GetDevice()` (ReShade returns a different inner pointer). Verified at 4K with and without ReShade.
- **D3D10 swap-chain, window and display controls (`004f749`, `6e94c38`):** DXGI swap-chain detour applies `display.ini` resolution, windowed/borderless/fullscreen, refresh and VSync; borderless/windowed styling is maintained per frame on the D3D10 window; shared per-frame work (visuals.ini polling, model LOD bias, Hor+ FOV refresh, engine motion-blur sync) now runs from the D3D10 Present path.
- **D3D10 10-bit SDR and SSAA (`6e94c38`):** `TenBitOutput=1` switches the windowed swap chain to `DXGI_FORMAT_R10G10B10A2_UNORM` (with automatic fallback to the game's descriptor on failure) and rewrites the engine's hard-coded `R8G8B8A8_UNORM` backbuffer RTV to the 10-bit resource format; `Supersampling` enlarges the backbuffer while the window stays at the output size; `MaxAnisotropy` raises anisotropic samplers via `CreateSamplerState`; `MipBias` is added to sampler `MipLODBias`.
- **D3D10 frame cap (`2a02a7f`):** `framecap.asi` hooks `IDXGIFactory::CreateSwapChain` and swap-chain `Present` on D3D10 and runs the same front-edge frame limiter/telemetry; verified 72 FPS target at 4K under DXVK+ReShade. The DXGI hook is installed only when the D3D10 renderer is selected (`d3f2ef1`), so D3D9 runs load no D3D10/DXGI hooks.
- **F10 panel D3D10 backend (`cbbaa5f`):** `hudgui.asi` gained a D3D10 ImGui renderer with embedded precompiled SM4 shaders (`hudgui_d3d10_shaders.inc`, built from `hudgui_d3d10.hlsl`; no runtime compilation), dynamic font/texture updates, scissor rects and full device-state save/restore. `display.asi` calls the exported `EEHudGuiRender10` from its D3D10 Present detour after the HUD overlay composite and before the real Present. The D3D10 path renders the same panel/cursor/stats and edits the same inis live.
- **D3D10 visual shader stack (`f3b12b9`, `029d233`, `d3f2ef1`):** `CreateVertexShader`/`CreateGeometryShader`/`CreatePixelShader` vtable hooks replace cooked SM4 shaders from `EnslavedEnhanced\shaderinject10\ps\<hash>.bin` and expose live Visuals-tab values through a shared `EEParams` constant buffer on pixel `b3` (bound by the `PSSetShader`/draw hooks; the engine's own `b0`/`b2` layouts are unchanged). Shipped SM4 replacements: NTUberPostProcessBlend variants with GT7/Uchimura tonemap, saturation, unsharp and IGN dither (8-bit 1/255 or 10-bit 1/1023 scale) plus a family fallback for unseen DOF/lens-ghost permutations; DOFAndBloomGather with threshold/knee/Karis weighting/strength; ShadowProjection and ModShadowProjection with 32-tap rotated PCF, receiver-side slope bias and full-precision depth; 15-tap HQ motion blur with depth guard, shutter, per-pixel jitter, max UV clamp and force-static. Unreplaced post/bloom/shadow/motion variants are logged as warnings.
- **D3D10 parity follow-ups (2026-12-20):** live `MipBias` edits now rebuild and rebind existing D3D10 samplers without a restart (tracked sampler descriptors + `PSSetSamplers`/`VSSetSamplers`/`GSSetSamplers` hooks); the D3D9 3x3 shadow-mask denoise is ported as a precompiled SM4 full-screen pass inserted after the world shadow-mask draw (preserving the engine write mask); all 12 non-branching SM4 shadow-projection permutations in the cooked global cache (world + modulative directional/point/spot, ManualPCF 1/4 chunks and HardwarePCF 1 chunk) are mapped with RDEF-compatible procedural 32-tap PCF blobs; `MotionDebug` is wired in the D3D10 motion-blur blob (depth debug view); D3D10 fullscreen validates modes through the DXGI output list (borderless/desktop fallback), gates `SetFullscreenState`, and `ResizeBuffers` honours `KeepResolutionOnReset` and reapplies the 10-bit windowed format. Optional branching-PCF shadow permutations remain stock and log an `unreplaced ... variant` warning if enabled.
- **Main-menu face sliders + face up/down (2026-12-20, F-259):** the F10 HUD tab has a "Main menu face" section again with **Face aspect** (`MenuAspectPerMille`), **Face zoom (hFOV)** (`MenuHFov`) and a new **Face up / down** slider (`MenuFaceY`, -100..100, positive moves the face up, negative down). All three call live `hudscale.asi` exports, so the main menu updates immediately and the values persist in `hudscale.ini`. The new control adds `g_menuFaceY * 0.005` to the capture projection shear (`FMatrix[2][1]` at `self+0xf4`). **Live update fix (F-260):** the cached 1024x1024 menu-reflection capture object is remembered and its projection rebuilt on slider changes, so all three sliders update the reflection immediately without restarting. **Reflection frame control (F-261):** the new **Frame up / down** slider (`MenuFrameY`, -100..100) moves the reflection frame (`m_frontendReflection` quad) itself live: `display.asi` shifts the quad's VS LocalToWorld Z by `MenuFrameY * 8.0` world units for that draw only (shadowed cb0 -> owned cb0, restored after), so the top edge moves up to reveal forehead/hair while the reflection-vector face stays anchored; `hudscale` persists/forwards the value and `hudgui` shows the slider on F10 -> HUD -> Main menu face. **Owner-tuned face locked in (F-262):** the tuned numbers `MenuAspectPerMille=750`, `MenuHFov=45`, `MenuFaceY=0`, `MenuFrameY=-7` are now hardcoded defaults in `hudscale.cpp`/`display.asi`, and the F10 "Main menu face" sliders were removed from the panel (backend exports/ini keys remain for hand-editing).
- **D3D10 shadow-mask denoise fix + 4-tap blur (2026-12-20, F-257/F-258):** the 3x3 shadow-mask Gaussian is now 4 bilinear taps at +/-0.5 texel (same `[1 2 1]/4 x [1 2 1]/4` kernel; embedded SM4 PS 1,668 -> 1,164 bytes) and its pixel shader now declares the unused `SV_Position` input so `TEXCOORD0` maps to `v1` like the overlay full-screen VS. Without that input, DXVK fed UV (0,0) to the blur and it overwrote the 3840x2160 shadow mask with one corner texel, so shadows disappeared (same too-lit symptom as the F-255 main-menu hair issue); shadows are restored. Dev-only `EE_SM4_NO_SHADOW_BLUR=1` skips the denoise pass for A/B. The F-257 4K A/B numbers (32-tap PCF ~2 FPS, Specular AA ~1.4 FPS, bloom ~0, denoise delta provisional) were taken with the broken UV sampling and the denoise cost is being re-measured with the fixed PS. See F-257/F-258.
- **D3D10 Specular AA material map:** the 0.5.0 baked Specular AA material shaders (289 D3D9 blobs) are now ported to D3D10 SM4 as 887 precompiled DXBC blobs in `EnslavedEnhanced\shaderinject10\ps\` (4,576,940 bytes total). Generated with the same cache-removed full source rebuild (original vs baked `Material.usf`/`MaterialTemplate.usf`, ~8 min per pass) and joined by compile order; every blob keeps its original `$Globals`/`PSOffsetConstants`/resource/input/output layout byte-for-byte, so engine constant binding is unchanged. Replaced at `CreatePixelShader` by original-bytecode FNV-1a hash; nothing compiles at runtime. Reshaded lighting / wrapped skin / foliage backlighting remain unshipped material-shader work on both editions.
- **SM4-native shader upgrades (2026-12-20, F-264+):** applying the `ps_4_0` capabilities the SM3 shaders could not use. **Motion blur (F-264):** both variants (`55D5A193`, `6B854481`) use an SM4 integer pixel hash for tap jitter instead of the float IGN hash and a `[branch]` dynamic early-out for sub-texel velocity (returns the center sample; `tex2Dlod`/`sample_l` inside the branch so the 15 fetches are genuinely skipped on static pixels). Layouts unchanged; verified live with `MotionBlur=True`. **Shadow PCF (F-265):** all 48 shadow-projection blobs now derive the per-pixel rotation from an SM4 integer hash of the shadow-position bits instead of `frac(sin(...))`, and use precomputed rotation constants for the second golden-angle rotation (one `sincos` left). Layouts unchanged; verified live on the main menu. **Hardware comparison-sampler PCF (F-266):** all 48 shadow-projection blobs now declare `Texture2D ShadowDepthTexture` + `SamplerComparisonState ShadowDepthSampler : register(s1)` and run 8 golden-spiral taps x 2 rotations of `SampleCmpLevelZero` (16 `sample_c_lz` fetches, each a hardware-bilinear 2x2 comparison = 32 texel comparisons) instead of 32 manual fetches + compares (`BA08E0D2` 5,224 B / 122 instructions, was 8,800 B / 239). `display.asi` registers the shadow replacement PSs, creates a comparison sampler (`COMPARISON_MIN_MAG_LINEAR_MIP_POINT`, clamp, `COMPARISON_LESS`) per device and injects it at s1 while a shadow PS is bound (restoring the engine sampler otherwise); only the s1 RDEF sampler entry differs (`sampler_c`). Verified live on the main menu/gameplay with matching shadows. **Uber post / bloom (F-267):** all 7 uber-post blobs use an SM4 integer-hash IGN dither and uniform `[branch]` guards around the tonemap work (disabled/strength 0 skip it; sharpen already branched); the bloom-gather's per-sample bloom/Karis ALU sits behind a uniform bloom-strength branch so Bloom=off skips it. The 4 NTU family blobs stay (different RDEFs per permutation; mirrored with the rebuild); the gather has no chunk-weight table to move to a cbuffer. Verified live; layouts unchanged. **Specular AA live parameters (F-268):** the 893-blob material map (re-baked from the engine's own material compile; 870 blobs with live `EEParams` b4 + 23 `SV_IsFrontFace`-class diffs; 0 layout mismatches) now reads `EE_SpecAAParams.x/.y` from `EEParams` at **bank 4** (not b3: `Material.usf` is shared with `VelocityShader`/`BasePassPixelShader`/`ModShadowMeshAttenuationPS`, which include `GpuSkinVertexFactory.usf` with `VSBoneConstants : register(b3)` — bank-3 collision fails with X4578 during the engine bake). `display.asi` binds EEParams at PS slot 4 for material blobs (slot 3 for post/shadow) and exposes hidden `visuals.ini` keys `SpecularAAStrength` (0.5) / `SpecularAAVariance` (64.0), defaults matching the previous baked constants. `shaderinject10\ps` now holds 956 blobs.
- **D3D10 cutscene shadow harshness fixed (2026-12-21, F-269):** owner screenshots of the Chapter 2 Pigpot cutscene close-ups showed harsh sawtooth/comb shadow edges on Pigpot's torso and face. The D3D10 procedural PCF used a 2.0-texel default radius while the owner-tuned D3D9 pipeline rotates a 10-texel (`ShadowFilterRadius=10`, F-195) footprint; F-266's 16 comparison taps at radius 2 render the same harsh edge as the pre-F-266 32 manual taps at radius 2, so the comparison sampler was not the cause. All 48 shadow-projection blobs now use 16 golden-spiral iterations x 2 rotations = 32 `SampleCmpLevelZero` taps over a 10-texel disk (each tap a hardware-bilinear 2x2 comparison; `BA08E0D2` 5,224 -> 7,592 B, `5C31AD5C` 6,240 -> 8,608 B, branching blobs 8,052-9,280 B; cbuffer/resource/IO layouts unchanged, validation 63/63). A hidden live `visuals.ini` key `ShadowRadius` (default 10.0 shadow-map texels, 0 = shader default 10, clamped 0..20) is passed in `EEParams[5].w` (`ShadowRadius=2.0` live re-created the harsh edge in the A/B) so shadow softness can be tuned without rebuilding. 4K cutscene A/B sweep r2/r5/r8/r10/r12: r10 is smooth and matches the D3D9 10-texel look (angle-averaged 10-90% penumbra 2.82 -> 13.44 texels; edge noise std 0.028 at 32 comparison taps vs 0.035 for D3D9 32-point at r10); final 4K menu and cutscene runs clean, owner configs/caches restored.
- **Opt-in PCSS shadows (2026-12-21, F-271):** added a Percentage-Closer Soft Shadows path to all 48 D3D10 shadow-projection blobs, off by default and live-tunable through hidden `visuals.ini` keys so the owner-tuned F-269 look is unchanged unless enabled. When `ShadowPCSS=1`, `ManualPCF` runs a 16-tap blocker search with raw depth `Texture2D.Load` on the existing shadow SRV (no extra sampler or RDEF resource slot; wrapped in `[branch]` so the default-off DXBC skips the 16 `ld` fetches via `if_nz ... else ... endif`), averages blockers below `receiverZ - 0.0005`, returns lit when none are found, and sets the 32-tap `SampleCmpLevelZero` PCF radius from `clamp(scale * (receiverZ - avgBlocker), minRadius, maxRadius)` for contact-hardening penumbrae. Tuned defaults: `ShadowPCSSScale=1600`, `ShadowPCSSMinRadius=6`, `ShadowPCSSMaxRadius=18`, `ShadowPCSSSearchRadius=18` (hidden read-only keys; `ShadowPCSS=0` default). `EEParams` grows to 9 float4s for shadow blobs (buffer 128 -> 144 bytes); all 48 shadow blobs rebuilt (`BA08E0D2` 7,592 -> 13,892 B, `5C31AD5C` 8,608 -> 14,908 B, branching 14,408-15,608 B; 16 `ld` + 32 `sample_c_lz` when enabled; layouts 63/63 OK). Explored and rejected: 8 blocker taps (noisy), non-rotated blocker search (jagged edges), max radius 28-32 (sparse-tap stipple with 32 PCF taps). Verified with 4K cutscene A/B and menu smokes (default-off and PCSS-on, 0 warnings/errors; owner configs restored).
- **PCSS default on + F10 Visuals controls (2026-12-22, F-272):** PCSS is now enabled by default (hidden keys default `ShadowPCSS=1`, `ShadowPCSSScale=1600`, `ShadowPCSSMinRadius=6`, `ShadowPCSSMaxRadius=18`, `ShadowPCSSSearchRadius=18`; the first-run `visuals.ini` template writes them) and can be tuned in-game from the F10 Visuals tab under a new **Shadows (PCSS)** section: an "Enable PCSS soft shadows" checkbox and live sliders for PCSS scale, min radius, max radius and search radius, plus Reset-category support. Edits write `visuals.ini` and `display.asi` applies them within ~250 ms; disabling (checkbox off / `ShadowPCSS=0`) restores the fixed 10-texel F-269 PCF, and the blocker-search branch is skipped when off. No shader blobs changed (F-271 blobs unchanged). Verified: default-on 4K cutscene with baseline 434 B `visuals.ini` (no key) logs `pcss=1 ...` with 0 warnings/errors; F10 toggle wrote `ShadowPCSS=0`/`1` and the min-radius slider wrote `ShadowPCSSMinRadius=9.000` live; owner `visuals.ini` restored byte-identical.
- **D3D10 host robustness pass (2026-12-21, F-270):** review-driven hardening of the D3D10 host code (no shader blobs or RDEF layouts changed). `CreateVertexShader`/`CreateGeometryShader`/`CreatePixelShader` detours now fall back to the engine's original bytecode if a replacement fails to create, logs a deduped warning once per (kind, hash) and skip the misleading "unreplaced variant" warning after a rejection (the stock fallback is not registered in the EEParams/shadow-comparison registries). New hidden read-only `visuals.ini` key `ShadowDenoise` (default 1, 0 skips the shadow-mask 3x3 denoise pass for A/B). `RunD3D10ShadowBlur` latches a failed state creation once per device and skips the pass with a warning if the bound target format lacks shader-sample/render-target support. `D3D10GetOutputModes` prefers the primary-monitor output and requests `DXGI_ENUM_MODES_SCALING` (2) modes (review fixed the incoming `modeFlags = 1`, which is `DXGI_ENUM_MODES_INTERLACED`, to the named scaling constant). Sampler handling: `psEngineSamplers[]` now holds references (`SetD3D10EngineSampler`) so restoring the shadow comparison sampler at s1 cannot rebind a released engine sampler; tracked-sampler lookups use a 4096-slot pointer hash instead of a per-bind linear scan; `RebindD3D10SamplerStage` releases the `Get*Samplers` references (previously leaked on each live MipBias rebuild). Verified: `ShadowDenoise=0` 4K cutscene run (pass skipped, 0 warnings/errors), 4K fullscreen smoke (`Fullscreen=1 Borderless=0`, swap chain fullscreen 3840x2160, no fallback warning), restored borderless menu smoke (sampler + denoise active, 0 warnings/errors); owner configs/caches restored.

- **D3D10 SM4 variant coverage complete (2026-12-20, F-263):** every post/bloom/shadow/motion hash in the cooked `GlobalShaderCache-PC-D3D-SM4.bin` now has a precompiled EE replacement (63 post/shadow/motion blobs + 887 Specular AA material blobs = 950 in `shaderinject10\ps`). Added all 36 branching-PCF shadow-projection permutations (`bEnableBranchingPCFShadows=True`; procedural 32-tap rotated PCF identical to the non-branching blobs, RDEF layouts preserved incl. the `RandomAngleTexture` slot), the 5 missing bloom-gather permutations (16/4 samples x DOFOnly/BloomOnly/DOFAndBloom), the swapped-binding motion-blur variant `6B854481` (`MainPixelShaderDynamicVelocitiesOnly`: t0 VelocityBuffer / t1 SceneColorTexture, no cb2; 15-tap dynamic-velocity EE blur with strength/shutter/jitter/maxBlur/MotionDebug) and explicit blobs for all 7 uber-post permutations (the 4th NTU `2DC720C1` plus the 3 legacy `UberPostProcessBlendPixelShader` variants `2456F5EC`/`132865AA`/`52B3CDEE` with the same EE tonemap/sharpen/dither). The uber-post family fallback is now guarded (`BlurredImage` required, `BlurredImageSeperateBloom` rejected) so legacy Blend layouts can never be misrouted to an NTUberPost blob. All 63 blobs validated against the cooked originals (RDEF cbuffer/resource/input/output match; only `EEParams` b3 added); live 4K runs verified default menu/gameplay, `bEnableBranchingPCFShadows=True` (creates/replaces `98E900DB` world + `C6FC0E73` point, same look) and `MotionBlur=True` (`55D5A193`); owner configs restored byte-identical.

### Changed

- Backported all main DX9 work through **0.5.0** (`7dc09e1`): GT7 tonemap/bloom/motion-blur replacement/PCF shadows/reshaded lighting/SSAA, 16:10 and Steam Deck support, the redesigned F10 panel with gamepad control, front-edge frame limiter, every-frame 1024x1024 water reflections, 10-bit SDR output, foliage uncull, Massive-LOD high-detail buildings, Model LOD bias slider, 800p fixes, debug console, frame-rate unlock seeding and the native **D3D10 HUD fix** (`AllowD3D10` left to the player, `D3D10HudFix=1`).
- Kept the DXVK-only paths on top of main: offscreen world **MSAA** (2x/4x/8x via D3D9 render-target substitution, DXVK Vulkan interop colour/depth resolve and the Visuals-tab MSAA setting; F-206/F-218 - experimental, not shippable as the general AA path, SSAA remains the chosen path), `Display MSAA` swap-chain knob, and the DXVK windowed presentation fix (`SWAPEFFECT_COPY -> DISCARD`; F-207).
- Removed the diagnostic `Clear` hook from `display.asi` (investigation-only logging).
- **v0.5.1 main features and hardening ported to the DXVK edition (2026-12-24):** brought over
  the F-273..F-285 line: panel UI localization in 11 languages (including the DXVK-only MSAA/
  PCSS Visuals strings), Panel-tab Check for updates, 16:9/16:10/21:9 command-icon height
  formulas with the 4K default/editable icons, recorded 4K HUD reference defaults, the
  reorganised commented default INI templates (the visuals.ini template includes the DXVK keys),
  version 0.5.1, and the plain-text README-only release policy for main packaging.

### Kept/Removed from the DXVK line

- Shadow tuning stays locked at `ShadowFilterRadius=10`, `ShadowDepthBias=0.1`, `ShadowFilterQualityBias=8`, `MaxShadowResolution=2048`, `ShadowTexelsPerPixel=2.0` (F-195, owner-approved).
- The upscaler / DLAA / TAA track, contact shadows, in-mod AO and in-mod CMAA remain removed; ReShade CMAA2/MXAO are the AA/AO paths. DXVK interop types live in `src/core/dxvk_interop.h`.
- Known DXVK-line parked items: `TEXTUREGROUP_World/WorldNormalMap LODBias=0` crashes the build; keep the stock values.
## [0.5.1] - 2026-12-24

### Added

- **Panel localization (i18n) - 11 languages: English, Español, Français, Deutsch, Italiano,
  Português (Brasil), Čeština, Magyar, Bahasa Indonesia, Polski, Русский.** The F10 panel UI
  ships with eleven languages. English source strings are the lookup keys with per-language
  tables (`src/features/release/hudgui/hudgui_i18n.inl`); a missing or empty entry falls back to
  English. The Panel tab gains **Language > Panel language** with "Automatic (Windows display
  language)" or an explicit choice; the selection is saved immediately as
  `[Panel] Language=auto|en|es|fr|de|it|pt-BR|cs|hu|id|pl|ru` in `hudgui.ini`. All panel tabs,
  hints, toolbar, sidebar, statistics box and status messages are translated. The feature is
  **panel-only**: the game's own text, menus and subtitles are not changed. The embedded vector
  font is merged with the Windows UI font for accented/Cyrillic glyphs, and the toolbar Close
  button auto-sizes so longer translated labels (for example German "Schließen") are not
  clipped.
- **Check for updates (Panel tab).** A new **Updates** section shows the installed version and a
  **Check for updates** button. It queries the latest GitHub release
  (`FrankenSama/EnslavedEnhanced/releases/latest`) on a short-lived worker thread with WinHTTP so
  the render loop never blocks, then reports "No newer release found (latest on GitHub: ...)" or
  "Update available: ... (you have v...)" with an **Open release page** button; network, HTTP and
  parse failures show a localized error. Nothing is requested unless the button is pressed; each
  result is written to `EnslavedEnhanced.log`.
- Version bumped to **0.5.1** (`src/loader/version.h`; loader log and panel show 0.5.1).

- **Recorded 4K HUD reference values (F-276/F-281).** The owner's tuned 4K `hudscale.ini` values
  are kept as the HUD reference baseline (HUD 92%, bars 68/-3/-7, status 81, ring 70 at -12/-19,
  icons 300, orb text 50/39, subtitles 130, UI 100, menu 750/45; snapshot in
  `research/artifacts/hudscale-locks-20261223/hudscale_16x9_4k.ini`). They are the visual
  reference for the command-icon height formulas and the defaults written to a fresh `hudscale.ini`;
  every resolution, including 3840x2160, stays editable in the F10 HUD tab and `hudscale.ini`.
  (An earlier F-276 iteration locked the 4K HUD tab read-only; removed in F-281 because locking
  4K is an accessibility regression.)

### Changed

- **16:9 locator ring / command icon consistency (F-277).** `hudscale.asi` now scales the
  command-icon percentage by `canvasH / 2160` on 16:9 canvases (`canvasW * 9 == canvasH * 16`),
  so the recorded 4K value `OverlayIconScale=300` becomes 200 at 1440p, 150 at 1080p and 100 at
  720p. Command icons arrive as a fixed ~153.5 px engine tile, so before this they were 64% of
  screen height at 720p vs 21% at 4K; now all four 16:9 resolutions keep the same 21.32% ratio.
  The locator ring already scaled with canvas height and used normalized placement; the live
  `OverlayScale` was aligned to the recorded 16:9 4K value 70. Verified full-zoom at
  720p/1080p/1440p/4K: ring 87.4% of height and same normalized position, icons 21.3% of height,
  0 errors.
- **16:10 locator ring / command icon consistency (F-278).** The same `canvasH / 2160` height
  formula now also applies to exact 16:10 canvases (`canvasW * 10 == canvasH * 16`), so the
  recorded 4K `OverlayIconScale=300` becomes 111% at 800p, 167% at 1200p, 222% at 1600p and 333%
  at 2400p, keeping the same 21.32% icon-to-height ratio as 16:9 at every 16:10 resolution. The
  locator ring was already height-proportional and normalized on 16:10 at `OverlayScale=70`, so
  no ring change was needed. The old 800p 138% special case (F-235) is superseded: AutoResolution,
  the F10 Display 800p (16:10) preset, Reset HUD to established defaults and the localized hint
  now use the shared 16:9/16:10 value 300 (the 21:9 per-resolution table follows in F-279 below). Verified
  full-zoom at 800p/1200p/1600p: command icons 9.6% of height (same as 16:9 9.5-9.7%), ring
  visible band 64.4-65.1% of height and same normalized position, 0 errors; 16:9 1080p regression
  check unchanged.
- **21:9 locator ring / command icon consistency (F-279).** The height formula now also covers
  21:9 ultrawide canvases (aspect >= 2.1), anchored on the recorded 3840x1600 reference:
  effective icon scale = configured `OverlayIconScale` x `canvasH / 1600`, so the stored 300
  becomes 135% at 1680x720, 202.5% at 2560x1080, 270% at 3440x1440 and 300% at 3840x1600,
  keeping the 3840x1600 icon-to-height ratio (28.78% tile, ~12.8% visible circle) identical at
  every 21:9 resolution. The old F-168 measured per-resolution table (136/215/290/300) is
  superseded: AutoResolution and the F10 Display 21:9 preset buttons now write 300 for every
  preset, and the locator ring was already height-proportional and normalized at
  `OverlayScale=70`. Verified full-zoom at 1680x720/2560x1080/3440x1440 windowed and 3840x1600 on
  the native 3840x1600 desktop mode: icons 12.78/12.96/12.93/12.82% of height, ring visible band
  63.9-65.2% of height and same normalized placement as 16:9/16:10, 0 errors; 16:9 1080p
  regression unchanged (9.61%H, 150% effective). 21:9 initially kept its own 3840x1600-confirmed
  look; superseded the same day by F-280 below.
- **21:9 locator ring / command icon consistency (F-280, owner-approved default).** Owner asked
  to try matching the smaller 4K 16:9 look on 21:9 and approved it as the new default. The 21:9
  branch uses `canvasH / 2160` like 16:9/16:10 (stored 300 becomes 100% at 1680x720, 150% at
  2560x1080, 200% at 3440x1440, 222.2% at 3840x1600), so 21:9 command icons are 21.32% of screen
  height (visible circle 9.49-9.61%H) and visually match 16:9/16:10. Verified full-zoom at all
  four 21:9 sizes including native 3840x1600: icons 9.61/9.58/9.56/9.49%H, ring unchanged (visible
  band 63.6-65.3%H, same normalized placement), 0 errors; 16:9 1080p regression unchanged. The
  F-279 3840x1600 reference (`canvasH / 1600`) remains documented as the historical alternative.
- **4K command-icon default 300%, fully editable (F-283).** 300% remains the default
  command-icon size at 4K and on every preset (`hudscale.ini` template, fallback defaults, F10
  Display presets and Reset HUD defaults all use 300), and the F10 `Command icon %` slider stays
  enabled at 4K so custom values are honoured: at 3840x2160 the height formula (`canvasH / 2160`)
  leaves the stored value unchanged, so stored 200% renders at 200% (visible wrench icon 136.7 px
  / 6.33%H) and stored 300% renders at 300% (205.1 px / 9.49%H). (An interim F-282 iteration
  pinned 4K icons to 300% and disabled the slider; removed after owner clarified 300% should be
  the default, not a lock.) Verified at 4K with F10 slider edit 200% -> 159% written live and
  reloaded (`command icons 159%`), 0 errors.
- **Shipped INI templates reorganised and commented (F-284).** The default `.ini` files written on
  a fresh install were reviewed for layout and one-sentence comments: `EnslavedEnhanced.ini`,
  `display.ini`, `framecap.ini`, `hudgui.ini` and `hudscale.ini` are grouped logically with every
  setting commented (existing comments kept where already accurate; new comments for
  `CommandOffsetX/Y`, `OrbTextDX/Y` and `Width`/`Height`; hudscale's `OverlayIconScale` comment
  updated for the 0-300 4K reference), and `introskip.ini` stays as-is. `visuals.ini` now gets a
  full commented first-run template (21 settings in six groups) instead of uncommented key
  writes; it also includes the hidden `ShadowBias`/`ShadowSlopeBias` keys at their existing 0.0
  defaults. No default values changed.
- **Release packaging: single plain-text README (F-285).** From 0.5.1 onward the release folder and
  zip ship documentation as a single Notepad-friendly plain-text `README.txt`
  (`docs/RELEASE_README.txt`, ASCII with CRLF line endings, no Markdown). `INSTALL.txt`,
  `LICENSE.txt`, `THIRD-PARTY-NOTICES.txt` and `VERSION.txt` are no longer included;
  `tools\build\package.ps1` enforces their absence and the payload is only `dinput8.dll`, the five
  plugins, the shader blobs, `uninstall.bat` and `README.txt`. Install/uninstall instructions now
  live in the README. Release package: `release\EnslavedEnhanced-0.5.1.zip` 1,197,826 B
  `097908C2F6AF771EB7DC742E3712028CC1C8958F054198CCBDC844799F95679E`.
- **Resolution / aspect-ratio hardening pass.** Checked title/menu text, the full gameplay HUD
  (health/shield bars and glyphs, Trip's Status/locator ring, orb counter and HUD text),
  subtitles and the F10 panel across the 16:9 (720p, 1080p, 1440p, 4K), 16:10 (800p, 1200p,
  1600p; the 2400p preset stays for 2400p monitors) and 21:9 (720p, 1080p, 1440p, 1600p - the
  3840x1600 preset verified on a native 3840x1600 desktop mode) presets. Height-based UI/HUD
  scaling, frontend centering and subtitle centering held at every tested size/aspect; no
  scaling-formula or shader regression was found. Evidence: `docs/4K_VERIFICATION.md` and
  `research/artifacts/v051-hardening-20261222/`.
- Build script passes `/utf-8` to MSVC so the UTF-8 translation table compiles cleanly.

### Fixed

- **4K HUD customisation unlocked (F-281).** Removed the F-276 3840x2160 locked-profile override
  and the read-only HUD tab at 4K: `hudscale.asi` no longer applies a hard-coded profile on top
  of `hudscale.ini`, `hudgui.asi` enables the HUD tab at every resolution, and
  `hud_profiles.h` is removed. All resolutions including 4K are editable again (300% is the
  default command-icon size at 4K, and the slider remains editable there); the recorded 4K
  values remain the reference defaults/formula baseline. Verified at 3840x2160 with a modified
  `hudscale.ini` (HUD 80%, glyph 50%, ring 99%, icon 200%): custom values shown and editable in
  F10, a slider edit 80 -> 154 written live (`settings reloaded ... HUD 154%, icons 50%,
  ring 99%, command icons 200%`), custom icon 200% rendering 136.6 px visible (2/3 of the 300%
  reference), 0 errors; 1080p regression unchanged (150% effective).
- **Toolbar Close button clipping in longer translations.** The fixed-width Close button now
  widens to fit the translated label plus padding (fixes the clipped "Schließen" in German).
- **Language dropdown popup height.** Combo popups now size to their item count, so the
  12-entry panel language list (Automatic + 11 languages) is visible at once without scrolling.
## [0.5.0] - 2026-12-19

### Added

- **Model LOD bias slider (F-245).** The F10 **Visuals** page gains **Models > Model LOD bias**
  (`-3` highest detail .. `0` stock .. `+3` lowest, live), saved as `ModelLodBias` in
  `EnslavedEnhanced\plugins\visuals.ini` (default 0; Reset category resets it). `display.asi`
  hooks the static-mesh LOD setup routine (`FPrimitiveSceneInfo` vtable slot 2, RVA `0x685B40`)
  to scale static-mesh LOD distance ranges by `2^-bias` for new/streamed proxies, and scales the
  squared distance thresholds on live proxies immediately when the slider changes. The same
  slider adds its bias to `FSystemSettings::SkeletalMeshLODBias` for skeletal/character LODs.
  Only models authored with multiple LODs change; most Enslaved static meshes are single-LOD,
  and Massive-LOD buildings remain governed by `MassiveLodHighDetail`.
- **Massive-LOD buildings always high-detail (F-244).** The static-mesh proxy constructor hook
  now detects every Massive-LOD parent generically by `MassiveLODDistance > 0` (children are
  linked through `ReplacementPrimitive`) and raises the switch distance to `FLT_MAX` before the
  renderer builds its visibility cache. The low-detail placeholder parent is never drawn while
  its high-detail child set exists, so buildings keep their full-detail pieces at every distance
  across all chapters, streamed `*_LOD` sublevels and DLC; ordinary LOD-named meshes with
  `MassiveLODDistance=0` are untouched. Enabled by default for existing configs; ini-only
  off-switch `MassiveLodHighDetail=0` under `[Display]` in `EnslavedEnhanced\plugins\display.ini`
  (restart required, no F10 panel entry). The Chapter 3 view draws up to 544 child components
  instead of 9 placeholders, measured about 4-6% lower FPS at 4K in that view; the toggle is
  intended for lower-end machines.
- **Every-frame water reflections at 1024x1024 (F-240, F-241).** `display.asi` hooks the game's
  `SceneCaptureReflectComponent` probe factory, raises the water reflection capture's `FrameRate`
  before its render probe is built (so the target updates every frame instead of landing on
  every 4th frame, ~30 Hz at 120 FPS, under the stock cached 40 Hz interval), and rebuilds the
  reflection target at 1024x1024 instead of the stock 256x256. Both are enabled by default,
  including for existing `display.ini` files without the new keys. Ini-only switches under
  `[Display]` in `EnslavedEnhanced\plugins\display.ini` (restart required, no F10 panel entries):
  `WaterReflectionUnlock=0` restores the stock cadence and
  `WaterReflectionResolution=256|512|1024|2048` picks the square target size (default 1024; 256
  is stock, invalid values fall back to 1024).
- **10-bit SDR output by default (F-242).** In windowed/borderless mode `display.asi` requests a
  `D3DFMT_A2R10G10B10` (10 bits per channel) backbuffer with a 10-bit-dither variant of the GT7
  post shaders (`1/1023` IGN dither, shipped in `EnslavedEnhanced\shaderinject\10bit\`). Verified
  active in the log at 3840x2160 @144 Hz; the format falls back to 8-bit with the original
  shaders if the driver refuses it. Ini-only off-switch: `TenBitOutput=0` under `[Display]` in
  `EnslavedEnhanced\plugins\display.ini`, then restart (no F10 panel entry). Exclusive fullscreen
  keeps the 8-bit backbuffer for now. Note: Steam overlay F12 screenshots fail on the 10-bit
  backbuffer (`unknown texture format`); set `TenBitOutput=0` and restart if you need Steam
  screenshots.
- **Engine console unlocked by `DebugMenu=1`** (loader change, F-239).
- **800p fixes** (F-237 Difficulty Select label, F-238 tutorial prompt LB glyph).

### Fixed

- **Level Up wheel label centring.** The selected category label inside the Level Up / Trip Shop
  wheel (`SHIELD`, `ATTACK`, ...) is raw 1.3 text that the scene centres using its unscaled
  advance width. `hudscale.asi` scaled the glyphs by the canvas factor `k` from the top-left
  origin without moving the layout box, so at 4K the label drifted right (and slightly down)
  inside the circle. Centred raw labels are now re-anchored around the screen centre with the
  same `k`-scaled offset and half-height lift used for other centred frontend lines; left-aligned
  0.7 node labels are unchanged.
- **D3D10 hologram UI follow-up (issue #1, F-252).** The native D3D10 HUD fix now also redirects
  the depth-tested 3D/hologram UI passes into the LDR overlay, so the Locator/command ring, the
  Trip Shop / Level Up wheel and the menu holo overlays no longer go through the HDR tonemap.
  `display.asi` tracks the engine's render target and depth/blend state (`OMSetDepthStencilState`
  is hooked in addition to `OMSetRenderTargets`/`OMSetBlendState`) and keeps the engine's scene
  depth-stencil view bound so water/oil layers and holo geometry stay correctly occluded.
  The mixed gameplay UI pass also draws the engine's 96-index smoke mesh under the same
  alpha-over state; `DrawIndexed`/`Draw` hooks keep that scene smoke draw in the HDR target in
  both Chapter 5 and Chapter 3, while the holo UI pair still redirects. The overlays are split
  into a 1x LDR overlay for the depthless HUD/canvas pass (no MSAA or resolve) and a sample-matched
  depth-tested holo overlay (8x only while the engine target is 8x). A new
  `[Display] D3D10MaxMsaa` setting (default `1` = no MSAA; `2`/`4`/`8` = cap; `0` = engine stock)
  caps the native D3D10 renderer's MSAA by reporting no quality levels above the cap, removing
  the stock 4K 8x MSAA bandwidth cost; at the default cap the scene, DSV and both overlays are
  1x. Still controlled by the existing `[Display] D3D10HudFix` switch (default 1) and armed only
  for D3D10 runs.
- **Overbright HUD with `AllowD3D10=True` fixed on the native D3D10 renderer (GitHub issue #1,
  F-251).** The engine's D3D10 renderer draws the HUD/canvas pass into the FP16 HDR scene target
  (no depth bound) before the HDR-to-LDR copy, so tonemap clips health/shield bars and menus to
  white. `display.asi` now hooks the D3D10 device (only when D3D10 is selected via
  `AllowD3D10=True` or `-d3d10`), redirects that HDR no-depth canvas pass to an LDR
  `R8G8B8A8_UNORM` overlay target with coverage-correct blend states, and composites the overlay
  over the final backbuffer at swap-chain `Present` with a precompiled SM4 full-screen shader,
  saving and restoring the engine's D3D10 state. HUD bars, pause and Options menus keep their
  normal D3D9 colours. `AllowD3D10` is left to the player (no longer forced to `False`); the
  D3D9 path never loads D3D10/DXGI or installs these hooks. Default-on ini off-switch:
  `[Display] D3D10HudFix=0` in `display.ini` restores the stock D3D10 HUD path.
- **Foliage distance pop fixed (F-243).** Foliage-family `StaticMeshComponent` meshes
  (`s_gen_foliage*`, `s_largeFoliageCover`, `ch11_thickVines*`, tree/vine sheets, ...) no longer
  disappear with distance. `display.asi` hooks the static-mesh scene-proxy constructor before the
  engine copies the cooked draw distance into the proxy and renderer visibility caches and zeros
  it for foliage-family mesh names, covering every chapter and streamed level. Enabled by default
  for existing configs; ini-only off-switch `FoliageUncull=0` under `[Display]` in
  `EnslavedEnhanced\plugins\display.ini` (restart required, no F10 panel entry).

## [0.4.0] - 2026-12-15

### Added

- **Visual stack (native Direct3D 9 shaders, precompiled `ps_3_0` blobs in `EnslavedEnhanced\shaderinject`):**
  - GT7 tonemapper with strength/saturation controls and 1-LSB output dither.
  - 16-sample soft-knee/Karis bloom.
  - 15-tap high-quality motion-blur replacement with depth guard and jitter, driven by the
    game's own DISPLAY OPTIONS > MOTION BLUR switch (ON = replacement, OFF = none). The switch is
    mirrored into the user `MonkeyEngine.ini` even when read-only, and aligned to the in-game OFF
    default on first launch (F-226/F-228/F-229).
  - 32-tap rotated PCF shadow projection and 3x3 shadow-mask denoise.
  - Reshaded material lighting and specular anti-aliasing via hash-keyed shader replacements.
  - Supersampling (SSAA, 100-400% pixels) rendered above the window and downsampled on Present.
  - Texture LOD bias slider in the F10 Visuals page (-3.00 to 1.00, default 0.00 = game default).
- **16:10 aspect ratio support (Steam Deck):** Display presets for 1280x800 (800p), 1920x1200,
  2560x1600 and 3840x2400; AutoResolution detects 16:10 desktop modes and picks the nearest
  preset; 16:10 keeps the authored horizontal FOV with extra vertical view (F-230).
- **F10 panel redesign:** dark-blue sidebar panel with HUD / Display / Visuals / Panel pages,
  custom title bar and close box, opacity slider, top-right stats box (FPS/frametime, 32-bit
  address space, largest free block, free VRAM; optional while panel is closed), Esc close, and
  automatic size scaling with render height so the overall panel keeps the same size at every
  resolution and SSAA scale (F-227).
- **Front-edge active-wait frame limiter:** sleep-then-spin QPC grid placed immediately before
  the real Present, with front-edge/back-edge/late/overshoot/work telemetry (F-229).
- **Level Up screen scaling and wrapping** at non-1440p resolutions; orb counter centring in the
  menu chip; generalised to 16:10/21:9 using the width-based UI layout (F-223/F-231).

### Fixed

- **Frametime bumps at high refresh/caps:** eliminated Present-thread stalls from per-poll
  `.ini` profile reads (`display.asi` visuals.ini polling, `framecap.asi` framecap.ini polling),
  removed the once-per-second hudgui mouse log and per-frame VRAM query while the panel is open,
  and turned off leftover HUD diagnostic logging (F-229).
- **Level Up screen on 16:10:** description text wraps to the orange box and the orb counter sits
  in the menu chip at 3840x2400 and other 16:10 sizes.
- **Motion blur / ReadOnly user ini:** the in-game DISPLAY OPTIONS choice now persists across
  launches without making `MonkeyEngine.ini` writable; fixed the ini line-ending writer bug that
  could glue/eat following lines (F-228/F-230).
- **Front-edge limiter edge cases:** no one-interval delay on the first frame after enabling a cap
  or arming the guard; 1 ms timer only started when a cap is actually active.
- **Shared hardening:** loader/hook range checks, delay-IAT chaining, read-only config handling,
  HUD panel flush/cursor fixes.

### Changed

- **F10 Visuals page** now exposes only GT7 tonemap (enable/strength/saturation), Supersampling,
  Bloom and Texture LOD bias. Removed the motion-blur toggle (now native to DISPLAY OPTIONS),
  scene sharpen and shadow-bias sliders, Specular AA/AA notes and the parked photo-mode control.
- **Shadow defaults:** `ShadowBias=0.0`, `ShadowSlopeBias=0.0` (matching the tuned configuration).
- **Texture LOD bias default:** `0.0` (player choice via the Visuals page).
- **Loader defaults:** `DebugMenu=0`, `Diagnostics=0`.
- **Release payload:** now includes `EnslavedEnhanced\shaderinject\*.bin` (296 files),
  `INSTALL.txt`, `LICENSE.txt`, `THIRD-PARTY-NOTICES.txt` and `VERSION.txt`.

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
