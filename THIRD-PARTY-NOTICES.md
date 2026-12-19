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

## Intel CMAA2 (research source only - not bundled)

- **Status:** the in-engine CMAA was removed. CMAA2 now runs through ReShade
  (Tier 3), which brings its own copy and licence; nothing from this section is
  compiled into Enslaved Enhanced or shipped in a release.
- **Location:** the archived port remains at
  `research/experiments/exp-030-shader-injection/shaders/EECMAA.usf`; licence
  text in `src/third_party/cmaa2/LICENSE.txt`.
- **Licence:** Apache-2.0. Copyright (c) 2018, Intel Corporation; CMAA2 by
  Filip Strugar / GameTechDev (https://github.com/GameTechDev/CMAA2).
- **Modifications:** the archived port took CMAA2's edge-detection and local
  shape-blend code into standalone `ps_3_0` passes; the long-edge linelist pass
  and compute paths were removed. This archive is a Derivative Work and the
  changes are stated here and in the shader header.

Apache-2.0 requires a copy of the licence and prominent notices on modified
files; `src/third_party/cmaa2/LICENSE.txt` remains for the archived research
source. It is not referenced by any shipped binary.

## DXVK 3.2 (DXVK edition only)

- **Used by:** `d3d9.dll` and `dxgi.dll` in the DXVK edition, the optional
  Vulkan translation layer for the D3D9 renderer.
- **Location:** package root, next to `dinput8.dll`.
- **Licence:** zlib/libpng. Full text below.
- **Modifications:** none. The DLLs are the official 3.2 x32 release.
- **Why this version:** 3.2 is the pinned release validated with the game
  (F-183); the HUD is drawn after tonemap on this path.

```
                  Copyright (c) 2017 Philip Rebohle
                  Copyright (c) 2019 Joshua Ashton
                  Copyright (c) 2019 Robin Kertels
                  Copyright (c) 2023 Jeffrey Ellison

                          zlib/libpng license

This software is provided 'as-is', without any express or implied
warranty. In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

- The origin of this software must not be misrepresented; you must not
  claim that you wrote the original software. If you use this software
  in a product, an acknowledgment in the product documentation would be
  appreciated but is not required.

- Altered source versions must be plainly marked as such, and must not
  be misrepresented as being the original software.

- This notice may not be removed or altered from any source distribution.
```

The DXVK edition carries this notice as `THIRD-PARTY-NOTICES.txt` and as
`DXVK-LICENSE.txt` beside the DLLs. The standard edition does not include DXVK.

## Not bundled

- **ReShade** - linked, never bundled.
- **DXVK** - not included in the standard (main) release; the DXVK edition
  bundles the unmodified official 3.2 x32 DLLs with the notice above.
- **dgVoodoo2** - not used. Its redistribution terms are restrictive.
