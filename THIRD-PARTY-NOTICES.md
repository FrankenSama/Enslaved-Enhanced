# Third-party notices

Components bundled with or linked into Enslaved Enhanced, and the terms they
come under. Nothing here is modified; the licence text of each component is
kept beside its source.

## Dear ImGui 1.93.1

- **Used by:** `hudgui.asi`, the in-game settings panel.
- **Location:** `src/third_party/imgui/` (core, `backends/imgui_impl_dx9`,
  `backends/imgui_impl_win32`).
- **Licence:** MIT. Full text in `src/third_party/imgui/LICENSE.txt`.
- **Modifications:** none. The bundled files are byte-for-byte from the
  v1.93.1 release archive.
- **Why this version:** `master` was a work-in-progress build at the time of
  adoption (`1.93.2 WIP`); a tagged release is the right thing to vendor.

MIT requires the copyright notice and permission notice to be included in all
copies or substantial portions of the software. `src/third_party/imgui/LICENSE.txt`
is that notice, and it ships with this repository and with any build that links
the panel.

**Release 0.5.0** bundles only Dear ImGui (in `hudgui.asi`), plus this patch's own precompiled
`ps_3_0` shader replacement blobs under `EnslavedEnhanced\shaderinject` and the two small
precompiled SM4 overlay shaders embedded in `display.asi` for the D3D10 HUD fix (original work
compiled offline from the patch's own HLSL sources; no third-party code). The player release
carries this notice as `THIRD-PARTY-NOTICES.txt` and the project licence as `LICENSE.txt`. No game
files are bundled.

## Not bundled

- **ReShade** - linked, never bundled.
- **DXVK** - a candidate for the depth experiment (exp-018). zlib-licensed, so it
  can be bundled unmodified with a notice, but only if that route is taken.
- **dgVoodoo2** - not used. Its redistribution terms are restrictive.
