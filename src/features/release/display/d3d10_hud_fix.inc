/* ---- D3D10 HUD fix (GitHub issue #1) --------------------------------------
   The game's native D3D10 renderer draws the in-game HUD/canvas pass into the
   HDR scene target (R16G16B16A16_FLOAT, depth unbound) after the scene and
   most post-processing but before the final HDR -> LDR tonemap/copy. The
   tonemap then clips and blooms the HUD bars/menus, which is the overbright
   HUD from issue #1 (F-179..F-182).

   The same renderer also draws the depth-tested 3D/hologram UI layers (the
   locator/command ring, the Trip Shop / Level Up wheel and the menu holo
   decorations) into the HDR scene target with the scene depth bound, using
   the same UI blend states. Those passes are caught by their render state
   (depth test on, depth write off, no stencil, UI alpha/additive blends) and
   redirected into an LDR overlay so they also bypass the HDR tonemap.
   The late gameplay UI pass also mixes in scene haze/smoke/particle draws
   (including the engine's 96-index smoke mesh): those stay in the HDR target
   so they keep their tonemap/bloom look. Redirecting starts on the final
   5434+5774 holo pair, or on a SRC_ALPHA blend following a ONE/ONE additive
   segment; a 96-index scene smoke draw in that mixed pass is skipped at draw
   time and rendered into the engine HDR target.

   This layer hooks the native D3D10 device's DrawIndexed, Draw,
   OMSetRenderTargets, OMSetBlendState, OMSetDepthStencilState and
   CheckMultisampleQualityLevels. The stock D3D10 renderer picks up to 8x
   MSAA at 4K (huge bandwidth cost); reporting zero quality levels above
   D3D10MaxMsaa (display.ini, default 1 = no MSAA, 0 = engine stock) makes the
   engine create 1x HDR/DSV targets. There are two transparent
   R8G8B8A8_UNORM overlays:
   - a 1x canvas overlay for the depthless HUD/canvas pass (ordinary HUD
     bars, text and menus need neither MSAA nor depth; drawn and composited
     directly without a resolve);
   - a holo overlay matching the engine target's sample count for the
     depth-tested 3D/hologram UI passes, with the engine's scene
     depth-stencil view bound (keeping scene occlusion) and, when the engine
     target is MSAA, a 1x resolve target. D3D10 requires matching RTV/DSV
     sample counts, so with D3D10MaxMsaa=0 the depth-tested overlay keeps the
     engine's MSAA count; with the default 1x cap both are single-sample.
   The overlays are alpha-composited over the swap-chain backbuffer at
   Present (holo first, then canvas), after the engine's tonemap and final
   copy, so the HUD/UI is displayed in LDR with the same colours as the D3D9
   path. The overlay shaders are precompiled SM4 bytecode below (no runtime
   shader compilation).

   D3D10 is only hooked when the game is actually going to use it (the
   -d3d10 command-line flag or AllowD3D10=True in the user MonkeyEngine.ini),
   so the D3D9 path never loads D3D10/DXGI or installs these hooks.          */

static const unsigned char kD3D10OverlayVS[660] = {
    0x44, 0x58, 0x42, 0x43, 0x52, 0x61, 0x64, 0x2B, 0xBE, 0x41, 0x34, 0xBC,
    0xAF, 0x81, 0xE2, 0x12, 0xE2, 0x34, 0x09, 0xBC, 0x01, 0x00, 0x00, 0x00,
    0x94, 0x02, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x34, 0x00, 0x00, 0x00,
    0x80, 0x00, 0x00, 0x00, 0xB4, 0x00, 0x00, 0x00, 0x0C, 0x01, 0x00, 0x00,
    0x18, 0x02, 0x00, 0x00, 0x52, 0x44, 0x45, 0x46, 0x44, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x1C, 0x00, 0x00, 0x00, 0x00, 0x04, 0xFE, 0xFF, 0x00, 0x81, 0x00, 0x00,
    0x1C, 0x00, 0x00, 0x00, 0x4D, 0x69, 0x63, 0x72, 0x6F, 0x73, 0x6F, 0x66,
    0x74, 0x20, 0x28, 0x52, 0x29, 0x20, 0x48, 0x4C, 0x53, 0x4C, 0x20, 0x53,
    0x68, 0x61, 0x64, 0x65, 0x72, 0x20, 0x43, 0x6F, 0x6D, 0x70, 0x69, 0x6C,
    0x65, 0x72, 0x20, 0x31, 0x30, 0x2E, 0x31, 0x00, 0x49, 0x53, 0x47, 0x4E,
    0x2C, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
    0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00,
    0x53, 0x56, 0x5F, 0x56, 0x65, 0x72, 0x74, 0x65, 0x78, 0x49, 0x44, 0x00,
    0x4F, 0x53, 0x47, 0x4E, 0x50, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x08, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0F, 0x00, 0x00, 0x00, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x03, 0x0C, 0x00, 0x00, 0x53, 0x56, 0x5F, 0x50, 0x4F, 0x53, 0x49, 0x54,
    0x49, 0x4F, 0x4E, 0x00, 0x54, 0x45, 0x58, 0x43, 0x4F, 0x4F, 0x52, 0x44,
    0x00, 0xAB, 0xAB, 0xAB, 0x53, 0x48, 0x44, 0x52, 0x04, 0x01, 0x00, 0x00,
    0x40, 0x00, 0x01, 0x00, 0x41, 0x00, 0x00, 0x00, 0x60, 0x00, 0x00, 0x04,
    0x12, 0x10, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
    0x67, 0x00, 0x00, 0x04, 0xF2, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00, 0x03, 0x32, 0x20, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x68, 0x00, 0x00, 0x02, 0x01, 0x00, 0x00, 0x00,
    0x36, 0x00, 0x00, 0x08, 0xC2, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x02, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3F, 0x20, 0x00, 0x00, 0x0A,
    0x32, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x10, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x02, 0x40, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x37, 0x00, 0x00, 0x0F, 0x32, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x46, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x40, 0x00, 0x00,
    0x00, 0x00, 0x40, 0x40, 0x00, 0x00, 0x40, 0x40, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x02, 0x40, 0x00, 0x00, 0x00, 0x00, 0x80, 0xBF,
    0x00, 0x00, 0x80, 0xBF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x07, 0x12, 0x20, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x0A, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x40, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x40, 0x37, 0x00, 0x00, 0x09, 0x22, 0x20, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x1A, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x40, 0x00, 0x00, 0x00, 0x00, 0x80, 0xBF, 0x01, 0x40, 0x00, 0x00,
    0x00, 0x00, 0x80, 0x3F, 0x3E, 0x00, 0x00, 0x01, 0x53, 0x54, 0x41, 0x54,
    0x74, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const unsigned char kD3D10OverlayPS[592] = {
    0x44, 0x58, 0x42, 0x43, 0x7C, 0x27, 0xB1, 0x94, 0x0F, 0x00, 0x3E, 0xF9,
    0xC4, 0xBA, 0x3E, 0x05, 0x68, 0x60, 0xF5, 0xB9, 0x01, 0x00, 0x00, 0x00,
    0x50, 0x02, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x34, 0x00, 0x00, 0x00,
    0xDC, 0x00, 0x00, 0x00, 0x34, 0x01, 0x00, 0x00, 0x68, 0x01, 0x00, 0x00,
    0xD4, 0x01, 0x00, 0x00, 0x52, 0x44, 0x45, 0x46, 0xA0, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x1C, 0x00, 0x00, 0x00, 0x00, 0x04, 0xFF, 0xFF, 0x00, 0x81, 0x00, 0x00,
    0x76, 0x00, 0x00, 0x00, 0x5C, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x6B, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
    0x04, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x00, 0x6F, 0x76, 0x65, 0x72,
    0x6C, 0x61, 0x79, 0x53, 0x61, 0x6D, 0x70, 0x6C, 0x65, 0x72, 0x00, 0x6F,
    0x76, 0x65, 0x72, 0x6C, 0x61, 0x79, 0x54, 0x65, 0x78, 0x00, 0x4D, 0x69,
    0x63, 0x72, 0x6F, 0x73, 0x6F, 0x66, 0x74, 0x20, 0x28, 0x52, 0x29, 0x20,
    0x48, 0x4C, 0x53, 0x4C, 0x20, 0x53, 0x68, 0x61, 0x64, 0x65, 0x72, 0x20,
    0x43, 0x6F, 0x6D, 0x70, 0x69, 0x6C, 0x65, 0x72, 0x20, 0x31, 0x30, 0x2E,
    0x31, 0x00, 0xAB, 0xAB, 0x49, 0x53, 0x47, 0x4E, 0x50, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x0F, 0x00, 0x00, 0x00, 0x44, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x03, 0x03, 0x00, 0x00, 0x53, 0x56, 0x5F, 0x50,
    0x4F, 0x53, 0x49, 0x54, 0x49, 0x4F, 0x4E, 0x00, 0x54, 0x45, 0x58, 0x43,
    0x4F, 0x4F, 0x52, 0x44, 0x00, 0xAB, 0xAB, 0xAB, 0x4F, 0x53, 0x47, 0x4E,
    0x2C, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
    0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x00, 0x00, 0x00,
    0x53, 0x56, 0x5F, 0x54, 0x41, 0x52, 0x47, 0x45, 0x54, 0x00, 0xAB, 0xAB,
    0x53, 0x48, 0x44, 0x52, 0x64, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
    0x19, 0x00, 0x00, 0x00, 0x5A, 0x00, 0x00, 0x03, 0x00, 0x60, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x58, 0x18, 0x00, 0x04, 0x00, 0x70, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x55, 0x55, 0x00, 0x00, 0x62, 0x10, 0x00, 0x03,
    0x32, 0x10, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00, 0x03,
    0xF2, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x45, 0x00, 0x00, 0x09,
    0xF2, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46, 0x10, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x46, 0x7E, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x60, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3E, 0x00, 0x00, 0x01,
    0x53, 0x54, 0x41, 0x54, 0x74, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
};

typedef HRESULT (WINAPI *D3D10CreateDeviceFn)(IDXGIAdapter*, D3D10_DRIVER_TYPE,
                                              HMODULE, UINT, UINT,
                                              ID3D10Device**);
typedef HRESULT (WINAPI *CreateDXGIFactoryFn)(REFIID, void**);
typedef HRESULT (STDMETHODCALLTYPE *CreateSwapChain10Fn)(
    IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
typedef HRESULT (STDMETHODCALLTYPE *Present10Fn)(IDXGISwapChain*, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE *ResizeBuffers10Fn)(
    IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
typedef HRESULT (STDMETHODCALLTYPE *SetFullscreenState10Fn)(
    IDXGISwapChain*, BOOL, IDXGIOutput*);
typedef void (STDMETHODCALLTYPE *OMSetRenderTargets10Fn)(
    ID3D10Device*, UINT, ID3D10RenderTargetView* const*,
    ID3D10DepthStencilView*);
typedef void (STDMETHODCALLTYPE *OMSetBlendState10Fn)(
    ID3D10Device*, ID3D10BlendState*, const FLOAT[4], UINT);
typedef void (STDMETHODCALLTYPE *OMSetDepthStencilState10Fn)(
    ID3D10Device*, ID3D10DepthStencilState*, UINT);
typedef void (STDMETHODCALLTYPE *DrawIndexed10Fn)(ID3D10Device*, UINT, UINT, INT);
typedef void (STDMETHODCALLTYPE *Draw10Fn)(ID3D10Device*, UINT, UINT);
typedef void (STDMETHODCALLTYPE *DrawIndexedInstanced10Fn)(
    ID3D10Device*, UINT, UINT, UINT, INT, UINT);
typedef void (STDMETHODCALLTYPE *DrawInstanced10Fn)(
    ID3D10Device*, UINT, UINT, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE *CheckMultisampleQualityLevels10Fn)(
    ID3D10Device*, DXGI_FORMAT, UINT, UINT*);
typedef void (STDMETHODCALLTYPE *PSSetSamplers10Fn)(
    ID3D10Device*, UINT, UINT, ID3D10SamplerState* const*);
typedef void (STDMETHODCALLTYPE *VSSetSamplers10Fn)(
    ID3D10Device*, UINT, UINT, ID3D10SamplerState* const*);
typedef void (STDMETHODCALLTYPE *GSSetSamplers10Fn)(
    ID3D10Device*, UINT, UINT, ID3D10SamplerState* const*);
typedef HRESULT (STDMETHODCALLTYPE *CreateSamplerState10Fn)(
    ID3D10Device*, const D3D10_SAMPLER_DESC*, ID3D10SamplerState**);
typedef HRESULT (STDMETHODCALLTYPE *CreateRenderTargetView10Fn)(
    ID3D10Device*, ID3D10Resource*, const D3D10_RENDER_TARGET_VIEW_DESC*,
    ID3D10RenderTargetView**);
typedef HRESULT (STDMETHODCALLTYPE *CreateVertexShader10Fn)(
    ID3D10Device*, const void*, SIZE_T, ID3D10VertexShader**);
typedef HRESULT (STDMETHODCALLTYPE *CreateGeometryShader10Fn)(
    ID3D10Device*, const void*, SIZE_T, ID3D10GeometryShader**);
typedef HRESULT (STDMETHODCALLTYPE *CreatePixelShader10Fn)(
    ID3D10Device*, const void*, SIZE_T, ID3D10PixelShader**);
typedef void (STDMETHODCALLTYPE *PSSetShader10Fn)(ID3D10Device*,
                                                  ID3D10PixelShader*);
typedef void (STDMETHODCALLTYPE *UpdateSubresource10Fn)(
    ID3D10Device*, ID3D10Resource*, UINT, const D3D10_BOX*, const void*, UINT,
    UINT);
typedef void (__cdecl *HudGuiRender10Fn)(IDXGISwapChain*);

const int kVtable10DrawIndexed            = 8;
const int kVtable10Draw                   = 9;
const int kVtable10DrawIndexedInstanced   = 14;
const int kVtable10DrawInstanced          = 15;
const int kVtable10CreateSwapChain        = 10;
const int kVtable10Present                = 8;
const int kVtable10SetFullscreenState     = 10;
const int kVtable10ResizeBuffers          = 13;
const int kVtable10OMSetRenderTargets     = 24;
const int kVtable10OMSetBlendState        = 25;
const int kVtable10OMSetDepthStencilState = 26;
const int kVtable10UpdateSubresource         = 34;
const int kVtable10CheckMultisampleQualityLevels = 91;
const int kVtable10CreateSamplerState        = 86;
const int kVtable10CreateRenderTargetView    = 76;
const int kVtable10CreateVertexShader        = 79;
const int kVtable10CreateGeometryShader      = 80;
const int kVtable10CreatePixelShader         = 82;
const int kVtable10PSSetShader              = 5;
const int kVtable10PSSetSamplers             = 6;
const int kVtable10VSSetSamplers             = 20;
const int kVtable10GSSetSamplers             = 23;

D3D10CreateDeviceFn g_realD3D10CreateDevice = NULL;
CreateDXGIFactoryFn g_realD3D10CreateFactory = NULL;
CreateSwapChain10Fn g_realD3D10CreateSwapChain = NULL;
Present10Fn g_realD3D10Present = NULL;
ResizeBuffers10Fn g_realD3D10ResizeBuffers = NULL;
SetFullscreenState10Fn g_realD3D10SetFullscreenState = NULL;
bool g_loggedD3D10ResizeHook = false;
bool g_loggedD3D10FullscreenHook = false;
bool g_loggedD3D10BlockedFullscreen = false;
OMSetRenderTargets10Fn g_realD3D10OMSetRenderTargets = NULL;
OMSetBlendState10Fn g_realD3D10OMSetBlendState = NULL;
OMSetDepthStencilState10Fn g_realD3D10OMSetDepthStencilState = NULL;
DrawIndexed10Fn g_realD3D10DrawIndexed = NULL;
Draw10Fn g_realD3D10Draw = NULL;
DrawIndexedInstanced10Fn g_realD3D10DrawIndexedInstanced = NULL;
DrawInstanced10Fn g_realD3D10DrawInstanced = NULL;
CheckMultisampleQualityLevels10Fn g_realD3D10CheckMsaa = NULL;
CreateSamplerState10Fn g_realD3D10CreateSamplerState = NULL;
CreateRenderTargetView10Fn g_realD3D10CreateRenderTargetView = NULL;
CreateVertexShader10Fn g_realD3D10CreateVertexShader = NULL;
CreateGeometryShader10Fn g_realD3D10CreateGeometryShader = NULL;
CreatePixelShader10Fn g_realD3D10CreatePixelShader = NULL;
PSSetShader10Fn g_realD3D10PSSetShader = NULL;
PSSetSamplers10Fn g_realD3D10PSSetSamplers = NULL;
VSSetSamplers10Fn g_realD3D10VSSetSamplers = NULL;
GSSetSamplers10Fn g_realD3D10GSSetSamplers = NULL;
UpdateSubresource10Fn g_realD3D10UpdateSubresource = NULL;
/* Main-menu reflection material pixel shader (hash 92CC63D1) and its live
   frame offset, driven by hudscale's F10 "Frame up / down" slider. */
ID3D10PixelShader* g_menuReflectPS = NULL;
float g_menuFrameWorldOffset = 0.0f;
bool g_inD3D10InternalCall = false;
bool g_loggedD3D10OverlayComposite = false;
HWND g_d3d10SwapWindow = NULL;
unsigned g_d3d10SwapWidth = 0;
unsigned g_d3d10SwapHeight = 0;
unsigned g_d3d10SwapCount = 0;

struct D3D10Overlay {
    ID3D10Texture2D* texture;         /* overlay RTV texture (1x or MSAA) */
    ID3D10Texture2D* resolveTexture;  /* 1x resolve target when MSAA */
    ID3D10RenderTargetView* rtv;
    ID3D10ShaderResourceView* srv;
    DXGI_SAMPLE_DESC sampleDesc;
    UINT width;
    UINT height;
    bool createFailed;
    UINT failedWidth;
    UINT failedHeight;
    DXGI_SAMPLE_DESC failedSampleDesc;
    ID3D10VertexShader* vs;
    ID3D10PixelShader* ps;
    ID3D10BlendState* blend;
    ID3D10BlendState* hudAlphaBlend;
    ID3D10BlendState* hudPremulBlend;
    ID3D10BlendState* hudOpaqueBlend;
    ID3D10DepthStencilState* depth;
    ID3D10RasterizerState* raster;
    ID3D10SamplerState* sampler;
    bool usedThisFrame;
};

struct D3D10DeviceEntry {
    ID3D10Device* device;
    OMSetRenderTargets10Fn omSetRenderTargets;
    OMSetBlendState10Fn omSetBlendState;
    OMSetDepthStencilState10Fn omSetDepthStencilState;
    DrawIndexed10Fn drawIndexed;
    Draw10Fn draw;
    DrawIndexedInstanced10Fn drawIndexedInstanced;
    DrawInstanced10Fn drawInstanced;
    CheckMultisampleQualityLevels10Fn checkMsaa;
    CreateSamplerState10Fn createSamplerState;
    CreateRenderTargetView10Fn createRenderTargetView;
    CreateVertexShader10Fn createVertexShader;
    CreateGeometryShader10Fn createGeometryShader;
    CreatePixelShader10Fn createPixelShader;
    PSSetShader10Fn psSetShader;
    PSSetSamplers10Fn psSetSamplers;
    UpdateSubresource10Fn updateSubresource;
    VSSetSamplers10Fn vsSetSamplers;
    GSSetSamplers10Fn gsSetSamplers;
    ID3D10PixelShader* currentPixelShader;
    ID3D10SamplerState* shadowCmpSampler; /* comparison sampler for SM4 PCF (s1) */
    ID3D10SamplerState* psEngineSamplers[D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT];
    bool psShadowSamplerBound;    /* s1 currently overridden with shadowCmpSampler */
    bool currentPSUsesEEParams;   /* current PS is in the EEParams registry */
    UINT currentPSEEParamsSlot;   /* 3 for post/shadow blobs, 4 for Specular AA material blobs */
    void* eeParamsBuffer;         /* ID3D10Buffer* for EEParams (b3) */
    D3D10Overlay overlay;         /* depth-tested holo/UI overlay (engine MSAA) */
    D3D10Overlay canvasOverlay;   /* depthless HUD/canvas overlay (1x) */
    bool loggedRedirect;
    /* Original blend state saved while the HUD pass is redirected, so the
       engine's alpha-write-disabled state can be swapped for a coverage-
       accumulating twin and restored when the pass ends. */
    ID3D10BlendState* hudSavedBlend;
    FLOAT hudSavedBlendFactor[4];
    UINT hudSavedSampleMask;
    bool inHudBlendRedirect;
    bool hudBlendSubstituted;
    /* Engine render target / state tracking used to recognise the
       depth-tested 3D/hologram UI passes (locator ring, command ring, Trip
       Shop / Level Up wheel and menu holo decorations). The engine's target
       is remembered so the real target can be restored as soon as the state
       stops matching a UI/hologram draw. */
    ID3D10RenderTargetView* engineRtv;
    ID3D10DepthStencilView* engineDsv;
    bool engineTargetValid;
    bool engineTargetIsHdrFull;
    UINT engineTargetWidth;
    UINT engineTargetHeight;
    DXGI_SAMPLE_DESC engineTargetSampleDesc;
    bool trackedBlendValid;
    D3D10_BLEND_DESC trackedBlendDesc;
    bool trackedDepthValid;
    D3D10_DEPTH_STENCIL_DESC trackedDepthDesc;
    bool passBlendSet;
    bool passDepthSet;
    bool passSawC7b4;
    bool passSawSrcAlpha;
    /* Alpha-over (5434) after a ONE/ONE additive segment no longer starts the
       holo redirect on the state change itself: in mixed gameplay passes a
       96-index scene smoke mesh can sit right there, so DrawIndexed/Draw
       decide at draw time whether the draw is holo UI or scene smoke. */
    bool pendingC7b4Redirect;
    bool passRedirectFromC7b4;
    int redirectMode; /* 0 = none, 1 = canvas (no depth), 2 = holo/UI (depth) */
    bool loggedHoloRedirect;
};
bool g_d3d10InHudRedirect = false;
int g_d3d10BlendLogs = 0;

void EndD3D10HudBlendRedirect(D3D10DeviceEntry* entry);
void UpdateD3D10HoloRedirect(D3D10DeviceEntry* entry);
void ApplyD3D10DeviceVtableHooks(D3D10DeviceEntry* entry);
void D3D10BindEEParamsIfNeeded(ID3D10Device* device, D3D10DeviceEntry* entry);
void UpdateD3D10EEParamsAll();
void STDMETHODCALLTYPE D3D10PSSetShaderDetour(ID3D10Device* device,
                                              ID3D10PixelShader* shader);
void UpdateD3D10LiveMipBias();
void RunD3D10ShadowBlur(D3D10DeviceEntry* entry);
bool IsD3D10WorldShadowShader(ID3D10PixelShader* shader);

const int kMaxD3D10Devices = 8;
D3D10DeviceEntry g_d3d10Devices[kMaxD3D10Devices];
int g_d3d10DeviceCount = 0;

D3D10DeviceEntry* FindD3D10Device(ID3D10Device* device) {
    for (int i = 0; i < g_d3d10DeviceCount; ++i) {
        if (g_d3d10Devices[i].device == device) {
            return &g_d3d10Devices[i];
        }
    }
    return NULL;
}

D3D10DeviceEntry* AddD3D10Device(ID3D10Device* device) {
    D3D10DeviceEntry* existing = FindD3D10Device(device);
    if (existing) {
        return existing;
    }
    if (g_d3d10DeviceCount >= kMaxD3D10Devices) {
        return NULL;
    }
    D3D10DeviceEntry& entry = g_d3d10Devices[g_d3d10DeviceCount++];
    ZeroMemory(&entry, sizeof(entry));
    entry.device = device;
    return &entry;
}

bool DescribeD3D10RTV(ID3D10RenderTargetView* view, UINT* width, UINT* height,
                      DXGI_FORMAT* format, DXGI_SAMPLE_DESC* sampleDesc) {
    *width = 0;
    *height = 0;
    *format = DXGI_FORMAT_UNKNOWN;
    if (sampleDesc) {
        sampleDesc->Count = 1;
        sampleDesc->Quality = 0;
    }
    if (!view) {
        return false;
    }
    ID3D10Resource* resource = NULL;
    view->GetResource(&resource);
    if (!resource) {
        return false;
    }
    ID3D10Texture2D* texture = NULL;
    if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D10Texture2D),
                                           (void**)&texture)) && texture) {
        D3D10_TEXTURE2D_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        texture->GetDesc(&desc);
        *width = desc.Width;
        *height = desc.Height;
        *format = desc.Format;
        if (sampleDesc) {
            *sampleDesc = desc.SampleDesc;
        }
        texture->Release();
    }
    resource->Release();
    return *width != 0 && *height != 0;
}

bool DescribeD3D10DSV(ID3D10DepthStencilView* view, UINT* width, UINT* height,
                      DXGI_SAMPLE_DESC* sampleDesc) {
    *width = 0;
    *height = 0;
    if (sampleDesc) {
        sampleDesc->Count = 1;
        sampleDesc->Quality = 0;
    }
    if (!view) {
        return false;
    }
    ID3D10Resource* resource = NULL;
    view->GetResource(&resource);
    if (!resource) {
        return false;
    }
    ID3D10Texture2D* texture = NULL;
    if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D10Texture2D),
                                           (void**)&texture)) && texture) {
        D3D10_TEXTURE2D_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        texture->GetDesc(&desc);
        *width = desc.Width;
        *height = desc.Height;
        if (sampleDesc) {
            *sampleDesc = desc.SampleDesc;
        }
        texture->Release();
    }
    resource->Release();
    return *width != 0 && *height != 0;
}

void FillDefaultD3D10BlendDesc(D3D10_BLEND_DESC* desc) {
    ZeroMemory(desc, sizeof(*desc));
    desc->SrcBlend = D3D10_BLEND_ONE;
    desc->DestBlend = D3D10_BLEND_ZERO;
    desc->BlendOp = D3D10_BLEND_OP_ADD;
    desc->SrcBlendAlpha = D3D10_BLEND_ONE;
    desc->DestBlendAlpha = D3D10_BLEND_ZERO;
    desc->BlendOpAlpha = D3D10_BLEND_OP_ADD;
    for (int i = 0; i < 8; ++i) {
        desc->RenderTargetWriteMask[i] = D3D10_COLOR_WRITE_ENABLE_ALL;
    }
}

void FillDefaultD3D10DepthDesc(D3D10_DEPTH_STENCIL_DESC* desc) {
    ZeroMemory(desc, sizeof(*desc));
    desc->DepthEnable = TRUE;
    desc->DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ALL;
    desc->DepthFunc = D3D10_COMPARISON_LESS;
    desc->StencilEnable = FALSE;
    desc->StencilReadMask = 0xFF;
    desc->StencilWriteMask = 0xFF;
    desc->FrontFace.StencilFailOp = D3D10_STENCIL_OP_KEEP;
    desc->FrontFace.StencilDepthFailOp = D3D10_STENCIL_OP_KEEP;
    desc->FrontFace.StencilPassOp = D3D10_STENCIL_OP_KEEP;
    desc->FrontFace.StencilFunc = D3D10_COMPARISON_ALWAYS;
    desc->BackFace = desc->FrontFace;
}

/* The engine's 3D/hologram UI passes draw with depth test on, depth write
   off, LESS_EQUAL depth and no stencil, using the HUD's alpha/additive blend
   styles (alpha is ignored by the engine: ZERO / ONE). Scene passes use
   depth writes or stencil and are never matched. */
bool D3D10BlendIsUiProps(const D3D10_BLEND_DESC& desc) {
    return desc.BlendEnable[0] &&
           desc.RenderTargetWriteMask[0] == D3D10_COLOR_WRITE_ENABLE_ALL &&
           desc.BlendOp == D3D10_BLEND_OP_ADD &&
           desc.BlendOpAlpha == D3D10_BLEND_OP_ADD &&
           desc.SrcBlendAlpha == D3D10_BLEND_ZERO &&
           desc.DestBlendAlpha == D3D10_BLEND_ONE;
}
bool D3D10BlendIsSrcAlphaOver(const D3D10_BLEND_DESC& desc) {
    return D3D10BlendIsUiProps(desc) &&
           desc.SrcBlend == D3D10_BLEND_SRC_ALPHA &&
           desc.DestBlend == D3D10_BLEND_INV_SRC_ALPHA;
}
bool D3D10BlendIsSrcAlphaOne(const D3D10_BLEND_DESC& desc) {
    return D3D10BlendIsUiProps(desc) &&
           desc.SrcBlend == D3D10_BLEND_SRC_ALPHA &&
           desc.DestBlend == D3D10_BLEND_ONE;
}
bool D3D10BlendIsOneOne(const D3D10_BLEND_DESC& desc) {
    return D3D10BlendIsUiProps(desc) &&
           desc.SrcBlend == D3D10_BLEND_ONE &&
           desc.DestBlend == D3D10_BLEND_ONE;
}

/* Full-screen UI/menu overlay quads (for example the Trip Shop backdrop tint)
   use SRC_ALPHA / INV_SRC_ALPHA with ZERO / ONE alpha and an RGB-only write
   mask, with depth testing off. The overlay twin accumulates coverage in the
   alpha channel so the quad composites correctly over the backbuffer. */
bool D3D10BlendLooksLikeUiFullscreenOverlay(const D3D10_BLEND_DESC& desc) {
    const UINT rgbMask = D3D10_COLOR_WRITE_ENABLE_RED |
                         D3D10_COLOR_WRITE_ENABLE_GREEN |
                         D3D10_COLOR_WRITE_ENABLE_BLUE;
    if (!desc.BlendEnable[0] || desc.RenderTargetWriteMask[0] != rgbMask) {
        return false;
    }
    if (desc.BlendOp != D3D10_BLEND_OP_ADD ||
        desc.BlendOpAlpha != D3D10_BLEND_OP_ADD) {
        return false;
    }
    if (desc.SrcBlendAlpha != D3D10_BLEND_ZERO ||
        desc.DestBlendAlpha != D3D10_BLEND_ONE) {
        return false;
    }
    return desc.SrcBlend == D3D10_BLEND_SRC_ALPHA &&
           desc.DestBlend == D3D10_BLEND_INV_SRC_ALPHA;
}

bool D3D10DepthLooksLikeUiGeometry(const D3D10_DEPTH_STENCIL_DESC& desc) {
    return desc.DepthEnable &&
           desc.DepthWriteMask == D3D10_DEPTH_WRITE_MASK_ZERO &&
           desc.DepthFunc == D3D10_COMPARISON_LESS_EQUAL &&
           !desc.StencilEnable;
}

/* Eligibility for redirecting the current pass into the LDR overlay:
   - Depth-tested UI/hologram geometry uses SRC_ALPHA blends (alpha over
     5434, or SRC_ALPHA/ONE additive 5774). A pass starts redirecting on a
     5774 draw, or on a 5434 draw once the pass has already used ONE/ONE
     additive (C7B4): the late UI/holo passes put scene haze/smoke/particle
     draws under 5434 and C7B4 before the final 5434+5774 holo pair, and
     those scene draws must stay in the HDR target. Passes that have started
     keep ONE/ONE additive layers on the overlay as well.
   - The RGB-only depth-off fullscreen menu overlay quad (7534-style) is
     always redirected. */
bool D3D10HoloPassStateEligible(const D3D10DeviceEntry* entry) {
    if (!entry->passBlendSet || !entry->passDepthSet ||
        !entry->trackedBlendValid || !entry->trackedDepthValid) {
        return false;
    }
    const D3D10_BLEND_DESC& blend = entry->trackedBlendDesc;
    const D3D10_DEPTH_STENCIL_DESC& depth = entry->trackedDepthDesc;
    if (D3D10DepthLooksLikeUiGeometry(depth)) {
        const bool srcOver = D3D10BlendIsSrcAlphaOver(blend);
        const bool srcOne = D3D10BlendIsSrcAlphaOne(blend);
        const bool oneOne = D3D10BlendIsOneOne(blend);
        if (entry->redirectMode == 2) {
            if (srcOver || srcOne) {
                return true;
            }
            return oneOne && entry->passSawSrcAlpha;
        }
        if (srcOne) {
            return true;
        }
        if (srcOver) {
            return entry->passSawC7b4;
        }
        return false;
    }
    if (!depth.DepthEnable && !depth.StencilEnable &&
        D3D10BlendLooksLikeUiFullscreenOverlay(blend)) {
        return true;
    }
    return false;
}

void ReleaseD3D10EngineTarget(D3D10DeviceEntry* entry) {
    if (entry->engineRtv) {
        entry->engineRtv->Release();
        entry->engineRtv = NULL;
    }
    if (entry->engineDsv) {
        entry->engineDsv->Release();
        entry->engineDsv = NULL;
    }
    entry->engineTargetValid = false;
    entry->engineTargetIsHdrFull = false;
    entry->engineTargetWidth = 0;
    entry->engineTargetHeight = 0;
    entry->engineTargetSampleDesc.Count = 1;
    entry->engineTargetSampleDesc.Quality = 0;
}

void RecordD3D10EngineTarget(D3D10DeviceEntry* entry, UINT numViews,
                             ID3D10RenderTargetView* const* renderTargets,
                             ID3D10DepthStencilView* depthStencil) {
    ReleaseD3D10EngineTarget(entry);
    entry->engineTargetValid = true;
    if (numViews >= 1 && renderTargets && renderTargets[0]) {
        entry->engineRtv = renderTargets[0];
        entry->engineRtv->AddRef();
    }
    if (depthStencil) {
        entry->engineDsv = depthStencil;
        entry->engineDsv->AddRef();
    }
    if (numViews == 1 && entry->engineRtv) {
        UINT width = 0;
        UINT height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        DXGI_SAMPLE_DESC sampleDesc = { 1, 0 };
        if (DescribeD3D10RTV(entry->engineRtv, &width, &height, &format,
                             &sampleDesc) &&
            format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
            width >= 640 && height >= 360) {
            entry->engineTargetIsHdrFull = true;
            entry->engineTargetWidth = width;
            entry->engineTargetHeight = height;
            entry->engineTargetSampleDesc = sampleDesc;
        }
    }
}

ID3D10DepthStencilView* D3D10CompatibleOverlayDsv(D3D10DeviceEntry* entry) {
    if (!entry->engineDsv) {
        return NULL;
    }
    UINT width = 0;
    UINT height = 0;
    DXGI_SAMPLE_DESC sampleDesc = { 1, 0 };
    if (DescribeD3D10DSV(entry->engineDsv, &width, &height, &sampleDesc) &&
        width == entry->overlay.width && height == entry->overlay.height &&
        sampleDesc.Count == entry->overlay.sampleDesc.Count &&
        sampleDesc.Quality == entry->overlay.sampleDesc.Quality) {
        return entry->engineDsv;
    }
    return NULL;
}

bool PrepareD3D10OverlayForFrame(D3D10DeviceEntry* entry, D3D10Overlay& overlay) {
    if (overlay.usedThisFrame) {
        return true;
    }
    const FLOAT clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    g_inD3D10InternalCall = true;
    entry->device->ClearRenderTargetView(overlay.rtv, clear);
    g_inD3D10InternalCall = false;
    overlay.usedThisFrame = true;
    return true;
}

void ReleaseD3D10OverlayTargets(D3D10Overlay& overlay) {
    if (overlay.srv) { overlay.srv->Release(); overlay.srv = NULL; }
    if (overlay.rtv) { overlay.rtv->Release(); overlay.rtv = NULL; }
    if (overlay.resolveTexture) { overlay.resolveTexture->Release(); overlay.resolveTexture = NULL; }
    if (overlay.texture) { overlay.texture->Release(); overlay.texture = NULL; }
    overlay.sampleDesc.Count = 1;
    overlay.sampleDesc.Quality = 0;
    overlay.width = 0;
    overlay.height = 0;
    overlay.usedThisFrame = false;
}
void ReleaseD3D10OverlayStates(D3D10Overlay& overlay) {
    ReleaseD3D10OverlayTargets(overlay);
    if (overlay.vs) { overlay.vs->Release(); overlay.vs = NULL; }
    if (overlay.ps) { overlay.ps->Release(); overlay.ps = NULL; }
    if (overlay.blend) { overlay.blend->Release(); overlay.blend = NULL; }
    if (overlay.hudAlphaBlend) { overlay.hudAlphaBlend->Release(); overlay.hudAlphaBlend = NULL; }
    if (overlay.hudPremulBlend) { overlay.hudPremulBlend->Release(); overlay.hudPremulBlend = NULL; }
    if (overlay.hudOpaqueBlend) { overlay.hudOpaqueBlend->Release(); overlay.hudOpaqueBlend = NULL; }
    if (overlay.depth) { overlay.depth->Release(); overlay.depth = NULL; }
    if (overlay.raster) { overlay.raster->Release(); overlay.raster = NULL; }
    if (overlay.sampler) { overlay.sampler->Release(); overlay.sampler = NULL; }
}

bool CreateD3D10OverlayStates(D3D10DeviceEntry* entry) {
    D3D10Overlay& overlay = entry->overlay;
    if (overlay.vs && overlay.ps && overlay.blend && overlay.hudAlphaBlend &&
        overlay.hudPremulBlend && overlay.hudOpaqueBlend && overlay.depth &&
        overlay.raster && overlay.sampler) {
        return true;
    }
    ID3D10Device* device = entry->device;
    if (!overlay.vs && FAILED(device->CreateVertexShader(
            kD3D10OverlayVS, sizeof(kD3D10OverlayVS), &overlay.vs))) {
        Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: overlay vertex shader creation failed");
        return false;
    }
    if (!overlay.ps && FAILED(device->CreatePixelShader(
            kD3D10OverlayPS, sizeof(kD3D10OverlayPS), &overlay.ps))) {
        Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: overlay pixel shader creation failed");
        return false;
    }
    if (!overlay.blend) {
        D3D10_BLEND_DESC blend;
        ZeroMemory(&blend, sizeof(blend));
        blend.BlendEnable[0] = TRUE;
        blend.SrcBlend = D3D10_BLEND_ONE;
        blend.DestBlend = D3D10_BLEND_INV_SRC_ALPHA;
        blend.BlendOp = D3D10_BLEND_OP_ADD;
        blend.SrcBlendAlpha = D3D10_BLEND_ONE;
        blend.DestBlendAlpha = D3D10_BLEND_INV_SRC_ALPHA;
        blend.BlendOpAlpha = D3D10_BLEND_OP_ADD;
        blend.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device->CreateBlendState(&blend, &overlay.blend))) {
            Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: overlay blend state creation failed");
            return false;
        }
    }
    if (!overlay.hudAlphaBlend) {
        /* The engine's HUD blend state uses SRC_ALPHA / INV_SRC_ALPHA for RGB
           but ZERO / ONE for alpha, so a transparent overlay would lose the
           coverage alpha. This twin keeps the same RGB blend and accumulates
           coverage in alpha (ONE / INV_SRC_ALPHA), which the final
           ONE / INV_SRC_ALPHA composite needs. */
        D3D10_BLEND_DESC hudBlend;
        ZeroMemory(&hudBlend, sizeof(hudBlend));
        hudBlend.BlendEnable[0] = TRUE;
        hudBlend.SrcBlend = D3D10_BLEND_SRC_ALPHA;
        hudBlend.DestBlend = D3D10_BLEND_INV_SRC_ALPHA;
        hudBlend.BlendOp = D3D10_BLEND_OP_ADD;
        hudBlend.SrcBlendAlpha = D3D10_BLEND_ONE;
        hudBlend.DestBlendAlpha = D3D10_BLEND_INV_SRC_ALPHA;
        hudBlend.BlendOpAlpha = D3D10_BLEND_OP_ADD;
        hudBlend.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device->CreateBlendState(&hudBlend, &overlay.hudAlphaBlend))) {
            Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: HUD alpha blend state creation failed");
            return false;
        }
    }
    if (!overlay.hudPremulBlend) {
        /* Premultiplied-alpha variant (ONE / INV_SRC_ALPHA for RGB) with the
           same coverage-accumulating alpha channel. */
        D3D10_BLEND_DESC hudBlend;
        ZeroMemory(&hudBlend, sizeof(hudBlend));
        hudBlend.BlendEnable[0] = TRUE;
        hudBlend.SrcBlend = D3D10_BLEND_ONE;
        hudBlend.DestBlend = D3D10_BLEND_INV_SRC_ALPHA;
        hudBlend.BlendOp = D3D10_BLEND_OP_ADD;
        hudBlend.SrcBlendAlpha = D3D10_BLEND_ONE;
        hudBlend.DestBlendAlpha = D3D10_BLEND_INV_SRC_ALPHA;
        hudBlend.BlendOpAlpha = D3D10_BLEND_OP_ADD;
        hudBlend.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device->CreateBlendState(&hudBlend, &overlay.hudPremulBlend))) {
            Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: HUD premultiplied blend state creation failed");
            return false;
        }
    }
    if (!overlay.hudOpaqueBlend) {
        /* The engine's HUD shaders do not write a usable alpha channel for
           unblended draws (alpha is ignored by its blend state). To keep
           opaque HUD elements opaque in the overlay, replace RGB and force
           alpha to 1 through the blend factor. */
        D3D10_BLEND_DESC hudBlend;
        ZeroMemory(&hudBlend, sizeof(hudBlend));
        hudBlend.BlendEnable[0] = TRUE;
        hudBlend.SrcBlend = D3D10_BLEND_ONE;
        hudBlend.DestBlend = D3D10_BLEND_ZERO;
        hudBlend.BlendOp = D3D10_BLEND_OP_ADD;
        hudBlend.SrcBlendAlpha = D3D10_BLEND_BLEND_FACTOR;
        hudBlend.DestBlendAlpha = D3D10_BLEND_ZERO;
        hudBlend.BlendOpAlpha = D3D10_BLEND_OP_ADD;
        hudBlend.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device->CreateBlendState(&hudBlend, &overlay.hudOpaqueBlend))) {
            Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: HUD opaque blend state creation failed");
            return false;
        }
    }
    if (!overlay.depth) {
        D3D10_DEPTH_STENCIL_DESC depth;
        ZeroMemory(&depth, sizeof(depth));
        depth.DepthEnable = FALSE;
        depth.StencilEnable = FALSE;
        if (FAILED(device->CreateDepthStencilState(&depth, &overlay.depth))) {
            Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: overlay depth state creation failed");
            return false;
        }
    }
    if (!overlay.raster) {
        D3D10_RASTERIZER_DESC raster;
        ZeroMemory(&raster, sizeof(raster));
        raster.FillMode = D3D10_FILL_SOLID;
        raster.CullMode = D3D10_CULL_NONE;
        raster.DepthClipEnable = FALSE;
        if (FAILED(device->CreateRasterizerState(&raster, &overlay.raster))) {
            Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: overlay raster state creation failed");
            return false;
        }
    }
    if (!overlay.sampler) {
        D3D10_SAMPLER_DESC sampler;
        ZeroMemory(&sampler, sizeof(sampler));
        sampler.Filter = D3D10_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D10_TEXTURE_ADDRESS_CLAMP;
        sampler.AddressV = D3D10_TEXTURE_ADDRESS_CLAMP;
        sampler.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
        sampler.ComparisonFunc = D3D10_COMPARISON_NEVER;
        sampler.MaxLOD = D3D10_FLOAT32_MAX;
        if (FAILED(device->CreateSamplerState(&sampler, &overlay.sampler))) {
            Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: overlay sampler creation failed");
            return false;
        }
    }
    return true;
}

bool EnsureD3D10Overlay(D3D10DeviceEntry* entry, D3D10Overlay& overlay,
                        UINT width, UINT height,
                        const DXGI_SAMPLE_DESC& requestedSamples) {
    const bool canvas = (&overlay == &entry->canvasOverlay);
    const char* layer = canvas ? "HUD canvas overlay" : "holo overlay";
    DXGI_SAMPLE_DESC sampleDesc = requestedSamples;
    if (sampleDesc.Count < 1) {
        sampleDesc.Count = 1;
    }
    if (sampleDesc.Count <= 1) {
        sampleDesc.Quality = 0;
    }
    if (overlay.texture && overlay.rtv && overlay.srv &&
        overlay.width == width && overlay.height == height &&
        overlay.sampleDesc.Count == sampleDesc.Count &&
        overlay.sampleDesc.Quality == sampleDesc.Quality) {
        return true;
    }
    if (overlay.createFailed &&
        overlay.failedWidth == width && overlay.failedHeight == height &&
        overlay.failedSampleDesc.Count == sampleDesc.Count &&
        overlay.failedSampleDesc.Quality == sampleDesc.Quality) {
        return false;
    }
    if (!CreateD3D10OverlayStates(entry)) {
        return false;
    }
    ID3D10Device* device = entry->device;
    ReleaseD3D10OverlayTargets(overlay);

    const bool multisampled = sampleDesc.Count > 1;
    D3D10_TEXTURE2D_DESC texture;
    ZeroMemory(&texture, sizeof(texture));
    texture.Width = width;
    texture.Height = height;
    texture.MipLevels = 1;
    texture.ArraySize = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.SampleDesc = sampleDesc;
    texture.Usage = D3D10_USAGE_DEFAULT;
    texture.BindFlags = D3D10_BIND_RENDER_TARGET |
                        (multisampled ? 0 : D3D10_BIND_SHADER_RESOURCE);
    HRESULT hr = device->CreateTexture2D(&texture, NULL, &overlay.texture);
    if (FAILED(hr)) {
        Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: %s texture creation failed (%ux%u, %ux MSAA, hr=%08X)",
            layer, width, height, sampleDesc.Count, (unsigned)hr);
        overlay.createFailed = true;
        overlay.failedWidth = width;
        overlay.failedHeight = height;
        overlay.failedSampleDesc = sampleDesc;
        ReleaseD3D10OverlayTargets(overlay);
        return false;
    }
    D3D10_RENDER_TARGET_VIEW_DESC rtv;
    ZeroMemory(&rtv, sizeof(rtv));
    rtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtv.ViewDimension = multisampled ? D3D10_RTV_DIMENSION_TEXTURE2DMS
                                     : D3D10_RTV_DIMENSION_TEXTURE2D;
    hr = device->CreateRenderTargetView(overlay.texture, &rtv, &overlay.rtv);
    if (FAILED(hr)) {
        Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: %s RTV creation failed (%ux%u, %ux MSAA, hr=%08X)",
            layer, width, height, sampleDesc.Count, (unsigned)hr);
        overlay.createFailed = true;
        overlay.failedWidth = width;
        overlay.failedHeight = height;
        overlay.failedSampleDesc = sampleDesc;
        ReleaseD3D10OverlayTargets(overlay);
        return false;
    }
    if (multisampled) {
        D3D10_TEXTURE2D_DESC resolveDesc;
        ZeroMemory(&resolveDesc, sizeof(resolveDesc));
        resolveDesc.Width = width;
        resolveDesc.Height = height;
        resolveDesc.MipLevels = 1;
        resolveDesc.ArraySize = 1;
        resolveDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        resolveDesc.SampleDesc.Count = 1;
        resolveDesc.Usage = D3D10_USAGE_DEFAULT;
        resolveDesc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
        hr = device->CreateTexture2D(&resolveDesc, NULL,
                                     &overlay.resolveTexture);
        if (FAILED(hr)) {
            Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: %s resolve texture creation failed (hr=%08X)",
                layer, (unsigned)hr);
            overlay.createFailed = true;
            overlay.failedWidth = width;
            overlay.failedHeight = height;
            overlay.failedSampleDesc = sampleDesc;
            ReleaseD3D10OverlayTargets(overlay);
            return false;
        }
    }
    ID3D10Texture2D* srvTexture = multisampled ? overlay.resolveTexture
                                               : overlay.texture;
    D3D10_SHADER_RESOURCE_VIEW_DESC srv;
    ZeroMemory(&srv, sizeof(srv));
    srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srv.ViewDimension = D3D10_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    hr = device->CreateShaderResourceView(srvTexture, &srv, &overlay.srv);
    if (FAILED(hr)) {
        Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: %s SRV creation failed (hr=%08X)",
            layer, (unsigned)hr);
        overlay.createFailed = true;
        overlay.failedWidth = width;
        overlay.failedHeight = height;
        overlay.failedSampleDesc = sampleDesc;
        ReleaseD3D10OverlayTargets(overlay);
        return false;
    }
    overlay.createFailed = false;
    overlay.sampleDesc = sampleDesc;
    overlay.width = width;
    overlay.height = height;
    overlay.usedThisFrame = false;
    const FLOAT clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    g_inD3D10InternalCall = true;
    device->ClearRenderTargetView(overlay.rtv, clear);
    g_inD3D10InternalCall = false;
    if (canvas) {
        Log(EE_LEVEL_INFO, "display: D3D10 HUD fix: LDR HUD canvas overlay ready %ux%u (1x)",
            width, height);
    } else if (sampleDesc.Count > 1) {
        Log(EE_LEVEL_INFO, "display: D3D10 HUD fix: LDR overlay ready %ux%u (%ux MSAA)",
            width, height, sampleDesc.Count);
    } else {
        Log(EE_LEVEL_INFO, "display: D3D10 HUD fix: LDR overlay ready %ux%u (1x)",
            width, height);
    }
    return true;
}

void CompositeD3D10Overlay(IDXGISwapChain* swapChain) {
    if (!swapChain || g_inD3D10InternalCall) {
        return;
    }
    /* ReShade's device wrapper and swap chain return different device
       pointers from GetDevice(), so find the device entry whose overlay was
       written this frame instead of matching GetDevice(). */
    D3D10DeviceEntry* entry = NULL;
    for (int i = 0; i < g_d3d10DeviceCount; ++i) {
        if (g_d3d10Devices[i].overlay.usedThisFrame ||
            g_d3d10Devices[i].canvasOverlay.usedThisFrame) {
            entry = &g_d3d10Devices[i];
            break;
        }
    }
    if (!entry || !entry->device) {
        return;
    }
    const bool holoUsed = entry->overlay.usedThisFrame &&
                          entry->overlay.rtv && entry->overlay.srv;
    const bool canvasUsed = entry->canvasOverlay.usedThisFrame &&
                            entry->canvasOverlay.rtv && entry->canvasOverlay.srv;
    if (!holoUsed && !canvasUsed) {
        return;
    }
    ID3D10Device* device = entry->device;
    device->AddRef();
    D3D10Overlay& overlay = entry->overlay;
    if (holoUsed && overlay.sampleDesc.Count > 1 &&
        overlay.resolveTexture) {
        device->ResolveSubresource(overlay.resolveTexture, 0, overlay.texture, 0,
                                   DXGI_FORMAT_R8G8B8A8_UNORM);
    }
    ID3D10Texture2D* backbuffer = NULL;
    if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D10Texture2D),
                                    (void**)&backbuffer)) || !backbuffer) {
        device->Release();
        return;
    }
    D3D10_TEXTURE2D_DESC backDesc;
    ZeroMemory(&backDesc, sizeof(backDesc));
    backbuffer->GetDesc(&backDesc);
    ID3D10RenderTargetView* backbufferRTV = NULL;
    const HRESULT rtvResult = device->CreateRenderTargetView(backbuffer, NULL,
                                                             &backbufferRTV);
    backbuffer->Release();
    if (FAILED(rtvResult) || !backbufferRTV) {
        device->Release();
        return;
    }

    ID3D10RenderTargetView* savedRTVs[D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT];
    ZeroMemory(savedRTVs, sizeof(savedRTVs));
    UINT savedRTVBoundCount = 0;
    ID3D10DepthStencilView* savedDSV = NULL;
    ID3D10VertexShader* savedVS = NULL;
    ID3D10PixelShader* savedPS = NULL;
    ID3D10GeometryShader* savedGS = NULL;
    ID3D10InputLayout* savedLayout = NULL;
    ID3D10BlendState* savedBlend = NULL;
    FLOAT savedBlendFactor[4] = { 1, 1, 1, 1 };
    UINT savedSampleMask = 0xFFFFFFFF;
    ID3D10DepthStencilState* savedDepth = NULL;
    UINT savedStencilRef = 0;
    ID3D10RasterizerState* savedRaster = NULL;
    ID3D10SamplerState* savedSampler = NULL;
    ID3D10ShaderResourceView* savedSRV = NULL;
    D3D10_PRIMITIVE_TOPOLOGY savedTopology = D3D10_PRIMITIVE_TOPOLOGY_UNDEFINED;
    UINT savedViewportCount = 16;
    D3D10_VIEWPORT savedViewports[16];
    ZeroMemory(savedViewports, sizeof(savedViewports));

    g_inD3D10InternalCall = true;
    device->OMGetRenderTargets(D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT,
                               savedRTVs, &savedDSV);
    for (UINT i = 0; i < D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
        if (savedRTVs[i]) {
            savedRTVBoundCount = i + 1;
        }
    }
    device->VSGetShader(&savedVS);
    device->PSGetShader(&savedPS);
    device->GSGetShader(&savedGS);
    device->IAGetInputLayout(&savedLayout);
    device->OMGetBlendState(&savedBlend, savedBlendFactor, &savedSampleMask);
    device->OMGetDepthStencilState(&savedDepth, &savedStencilRef);
    device->RSGetState(&savedRaster);
    device->PSGetSamplers(0, 1, &savedSampler);
    device->PSGetShaderResources(0, 1, &savedSRV);
    device->IAGetPrimitiveTopology(&savedTopology);
    device->RSGetViewports(&savedViewportCount, savedViewports);

    D3D10_VIEWPORT viewport;
    viewport.TopLeftX = 0;
    viewport.TopLeftY = 0;
    viewport.Width = backDesc.Width;
    viewport.Height = backDesc.Height;
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;

    device->OMSetRenderTargets(1, &backbufferRTV, NULL);
    device->RSSetViewports(1, &viewport);
    device->IASetInputLayout(NULL);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->GSSetShader(NULL);
    device->VSSetShader(overlay.vs);
    device->PSSetShader(overlay.ps);
    device->PSSetSamplers(0, 1, &overlay.sampler);
    device->OMSetBlendState(overlay.blend, NULL, 0xFFFFFFFF);
    device->OMSetDepthStencilState(overlay.depth, 0);
    device->RSSetState(overlay.raster);
    if (holoUsed) {
        device->PSSetShaderResources(0, 1, &entry->overlay.srv);
        device->Draw(3, 0);
    }
    if (canvasUsed) {
        device->PSSetShaderResources(0, 1, &entry->canvasOverlay.srv);
        device->Draw(3, 0);
    }

    if (savedRTVBoundCount > 0) {
        device->OMSetRenderTargets(savedRTVBoundCount, savedRTVs, savedDSV);
    } else {
        device->OMSetRenderTargets(0, NULL, savedDSV);
    }
    if (savedViewportCount > 0) {
        device->RSSetViewports(savedViewportCount, savedViewports);
    }
    device->IASetInputLayout(savedLayout);
    device->IASetPrimitiveTopology(savedTopology);
    device->GSSetShader(savedGS);
    device->VSSetShader(savedVS);
    device->PSSetShader(savedPS);
    device->PSSetShaderResources(0, 1, &savedSRV);
    device->PSSetSamplers(0, 1, &savedSampler);
    device->OMSetBlendState(savedBlend, savedBlendFactor, savedSampleMask);
    device->OMSetDepthStencilState(savedDepth, savedStencilRef);
    device->RSSetState(savedRaster);
    g_inD3D10InternalCall = false;
    if (entry->inHudBlendRedirect) {
        EndD3D10HudBlendRedirect(entry);
    }
    entry->redirectMode = 0;
    ReleaseD3D10EngineTarget(entry);
    g_d3d10InHudRedirect = false;

    if (!g_loggedD3D10OverlayComposite) {
        g_loggedD3D10OverlayComposite = true;
        Log(EE_LEVEL_INFO, "display: D3D10 HUD fix: LDR overlay composited "
            "over the %ux%u backbuffer", backDesc.Width, backDesc.Height);
    }

    for (UINT i = 0; i < D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
        if (savedRTVs[i]) {
            savedRTVs[i]->Release();
        }
    }
    if (savedDSV) savedDSV->Release();
    if (savedVS) savedVS->Release();
    if (savedPS) savedPS->Release();
    if (savedGS) savedGS->Release();
    if (savedLayout) savedLayout->Release();
    if (savedBlend) savedBlend->Release();
    if (savedDepth) savedDepth->Release();
    if (savedRaster) savedRaster->Release();
    if (savedSampler) savedSampler->Release();
    if (savedSRV) savedSRV->Release();
    backbufferRTV->Release();
    entry->overlay.usedThisFrame = false;
    entry->canvasOverlay.usedThisFrame = false;
    device->Release();
}

void ReleaseD3D10HudBlendSave(D3D10DeviceEntry* entry) {
    if (entry->hudSavedBlend) {
        entry->hudSavedBlend->Release();
        entry->hudSavedBlend = NULL;
    }
    entry->hudSavedBlendFactor[0] = 1.0f;
    entry->hudSavedBlendFactor[1] = 1.0f;
    entry->hudSavedBlendFactor[2] = 1.0f;
    entry->hudSavedBlendFactor[3] = 1.0f;
    entry->hudSavedSampleMask = 0xFFFFFFFFu;
}

/* Picks the overlay-side replacement for the engine's HUD blend state.
   Returns true and fills `chosen`/`chosenFactor` when the state must be
   swapped; returns false to pass the engine's state through unchanged. */
bool ChooseD3D10HudBlendState(D3D10DeviceEntry* entry, ID3D10BlendState* blendState,
                              const FLOAT inFactor[4], ID3D10BlendState** chosen,
                              FLOAT chosenFactor[4]) {
    D3D10Overlay& overlay = entry->overlay;
    *chosen = NULL;
    for (int i = 0; i < 4; ++i) {
        chosenFactor[i] = inFactor ? inFactor[i] : 1.0f;
    }
    if (!blendState) {
        *chosen = overlay.hudOpaqueBlend;
        chosenFactor[0] = chosenFactor[1] = chosenFactor[2] = chosenFactor[3] = 1.0f;
        return overlay.hudOpaqueBlend != NULL;
    }
    D3D10_BLEND_DESC desc;
    ZeroMemory(&desc, sizeof(desc));
    blendState->GetDesc(&desc);
    const bool add = desc.BlendOp == D3D10_BLEND_OP_ADD;
    if (!desc.BlendEnable[0]) {
        /* Unblended HUD draws ignore alpha; make them opaque in the overlay. */
        *chosen = overlay.hudOpaqueBlend;
        chosenFactor[0] = chosenFactor[1] = chosenFactor[2] = chosenFactor[3] = 1.0f;
        return overlay.hudOpaqueBlend != NULL;
    }
    if (add && desc.SrcBlend == D3D10_BLEND_SRC_ALPHA &&
        desc.DestBlend == D3D10_BLEND_INV_SRC_ALPHA) {
        *chosen = overlay.hudAlphaBlend;
        return overlay.hudAlphaBlend != NULL;
    }
    if (add && desc.SrcBlend == D3D10_BLEND_ONE &&
        desc.DestBlend == D3D10_BLEND_INV_SRC_ALPHA) {
        *chosen = overlay.hudPremulBlend;
        return overlay.hudPremulBlend != NULL;
    }
    if (add && desc.DestBlend == D3D10_BLEND_ONE &&
        desc.BlendOpAlpha == D3D10_BLEND_OP_ADD &&
        desc.SrcBlendAlpha == D3D10_BLEND_ZERO &&
        desc.DestBlendAlpha == D3D10_BLEND_ONE) {
        /* Additive HUD layer: RGB is added and the coverage alpha is left
           untouched, which is exactly what the final composite needs. */
        return false;
    }
    if (g_d3d10BlendLogs < 4) {
        ++g_d3d10BlendLogs;
        Log(EE_LEVEL_INFO,
            "display: D3D10 HUD fix: HUD pass keeps blend en=%d src=%d dst=%d op=%d "
            "srcA=%d dstA=%d opA=%d mask=%X",
            (int)desc.BlendEnable[0], (int)desc.SrcBlend,
            (int)desc.DestBlend, (int)desc.BlendOp,
            (int)desc.SrcBlendAlpha, (int)desc.DestBlendAlpha,
            (int)desc.BlendOpAlpha,
            (unsigned)desc.RenderTargetWriteMask[0]);
    }
    return false;
}

void BeginD3D10HudBlendRedirect(D3D10DeviceEntry* entry) {
    ReleaseD3D10HudBlendSave(entry);
    ID3D10Device* device = entry->device;
    FLOAT factor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    UINT mask = 0xFFFFFFFFu;
    device->OMGetBlendState(&entry->hudSavedBlend, factor, &mask);
    for (int i = 0; i < 4; ++i) {
        entry->hudSavedBlendFactor[i] = factor[i];
    }
    entry->hudSavedSampleMask = mask;
    entry->inHudBlendRedirect = true;
    entry->hudBlendSubstituted = false;
    ID3D10BlendState* chosen = NULL;
    FLOAT chosenFactor[4];
    if (ChooseD3D10HudBlendState(entry, entry->hudSavedBlend, factor, &chosen,
                                 chosenFactor) && chosen) {
        entry->hudBlendSubstituted = true;
        entry->omSetBlendState(device, chosen, chosenFactor, mask);
    }
}

void EndD3D10HudBlendRedirect(D3D10DeviceEntry* entry) {
    if (!entry->inHudBlendRedirect) {
        return;
    }
    if (entry->hudBlendSubstituted) {
        entry->omSetBlendState(entry->device, entry->hudSavedBlend,
                               entry->hudSavedBlendFactor,
                               entry->hudSavedSampleMask);
    }
    ReleaseD3D10HudBlendSave(entry);
    entry->inHudBlendRedirect = false;
    entry->hudBlendSubstituted = false;
}

void BeginD3D10HoloRedirect(D3D10DeviceEntry* entry) {
    D3D10Overlay& overlay = entry->overlay;
    ID3D10DepthStencilView* dsv = D3D10CompatibleOverlayDsv(entry);
    if (!entry->loggedHoloRedirect) {
        entry->loggedHoloRedirect = true;
        Log(EE_LEVEL_INFO, "display: D3D10 HUD fix: redirected the HDR "
            "depth-tested UI/hologram passes (%ux%u) to the LDR overlay",
            overlay.width, overlay.height);
    }
    if (!entry->inHudBlendRedirect) {
        BeginD3D10HudBlendRedirect(entry);
    }
    entry->redirectMode = 2;
    entry->omSetRenderTargets(entry->device, 1, &overlay.rtv, dsv);
}

void EndD3D10HoloRedirect(D3D10DeviceEntry* entry) {
    if (entry->inHudBlendRedirect) {
        EndD3D10HudBlendRedirect(entry);
    }
    entry->redirectMode = 0;
    entry->pendingC7b4Redirect = false;
    entry->passRedirectFromC7b4 = false;
    entry->omSetRenderTargets(entry->device, 1, &entry->engineRtv,
                              entry->engineDsv);
}

bool D3D10StateIsAlphaAfterAdditive(const D3D10DeviceEntry* entry) {
    return entry->passBlendSet && entry->passDepthSet &&
           entry->trackedBlendValid && entry->trackedDepthValid &&
           D3D10DepthLooksLikeUiGeometry(entry->trackedDepthDesc) &&
           D3D10BlendIsSrcAlphaOver(entry->trackedBlendDesc) &&
           entry->passSawC7b4;
}

bool D3D10StartHoloRedirectFromPending(D3D10DeviceEntry* entry) {
    entry->pendingC7b4Redirect = false;
    if (!entry->engineTargetValid || !entry->engineTargetIsHdrFull ||
        !entry->engineDsv) {
        return false;
    }
    if (!EnsureD3D10Overlay(entry, entry->overlay, entry->engineTargetWidth,
                            entry->engineTargetHeight,
                            entry->engineTargetSampleDesc)) {
        return false;
    }
    PrepareD3D10OverlayForFrame(entry, entry->overlay);
    BeginD3D10HoloRedirect(entry);
    entry->passRedirectFromC7b4 = true;
    return true;
}

void UpdateD3D10HoloRedirect(D3D10DeviceEntry* entry) {
    if (g_inD3D10InternalCall || entry->redirectMode == 1) {
        return;
    }
    const bool stateEligible = D3D10HoloPassStateEligible(entry);
    const bool eligible = entry->engineTargetValid &&
        entry->engineTargetIsHdrFull && entry->engineDsv != NULL &&
        stateEligible;
    if (entry->redirectMode == 2) {
        if (!eligible) {
            EndD3D10HoloRedirect(entry);
        }
        return;
    }
    if (!eligible) {
        entry->pendingC7b4Redirect = false;
        return;
    }
    /* In mixed gameplay passes a 96-index scene smoke draw can sit between
       the ONE/ONE additive segment and the holo UI pair under the same
       alpha-over state. Defer the redirect start to the draw hook so that
       draw can be recognised and kept in the HDR target. */
    if (D3D10StateIsAlphaAfterAdditive(entry)) {
        entry->pendingC7b4Redirect = true;
        return;
    }
    entry->pendingC7b4Redirect = false;
    if (EnsureD3D10Overlay(entry, entry->overlay, entry->engineTargetWidth,
                           entry->engineTargetHeight,
                           entry->engineTargetSampleDesc)) {
        PrepareD3D10OverlayForFrame(entry, entry->overlay);
        BeginD3D10HoloRedirect(entry);
    }
}

/* ---- main-menu reflection frame offset ------------------------------------
   The front-end reflection is a 2-triangle quad drawn with the
   m_frontendReflection material (pixel shader hash 92CC63D1). Its world
   transform comes from the LocalToWorld matrix in VS constant buffer b0
   (row 3 at +0x160, world Z at +0x168). Translating the quad in world space
   moves the frame edge while the reflection-vector UVs keep the face anchored,
   so moving the frame up reveals more forehead/hair instead of sliding the
   captured face inside a fixed frame. The value arrives live through
   EEMenuFrameSetOffset (hudscale.ini HUD\MenuFrameY, read at plugin startup). */
struct MenuCbShadow {
    ID3D10Buffer* buffer;
    UINT bytes;
    bool valid;
    unsigned char data[1536];
};
MenuCbShadow g_menuCbShadow = { NULL, 0, false, { 0 } };
ID3D10Buffer* g_menuCbCopy[8] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
UINT g_menuCbCopyBytes[8] = { 0 };
const float kMenuFrameWorldUnitsPerStep = 8.0f;
const int kMenuFrameDefaultStep = -7;

bool CaptureMenuCbShadow(ID3D10Device* device, ID3D10Buffer* buffer) {
    D3D10_BUFFER_DESC bd;
    ZeroMemory(&bd, sizeof(bd));
    buffer->GetDesc(&bd);
    if (bd.ByteWidth < 0x16C || bd.ByteWidth > sizeof(g_menuCbShadow.data)) {
        return false;
    }
    D3D10_BUFFER_DESC sd = bd;
    sd.Usage = D3D10_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ID3D10Buffer* staging = NULL;
    if (FAILED(device->CreateBuffer(&sd, NULL, &staging)) || !staging) {
        return false;
    }
    device->CopyResource(staging, buffer);
    void* p = NULL;
    bool ok = false;
    if (SUCCEEDED(staging->Map(D3D10_MAP_READ, 0, &p)) && p) {
        memcpy(g_menuCbShadow.data, p, bd.ByteWidth);
        staging->Unmap();
        g_menuCbShadow.buffer = buffer;
        g_menuCbShadow.bytes = bd.ByteWidth;
        g_menuCbShadow.valid = true;
        ok = true;
    }
    staging->Release();
    return ok;
}

bool DrawMenuReflectionWithFrameOffset(D3D10DeviceEntry* entry, UINT indexCount,
                                       UINT startIndex, INT baseVertex) {
    if (!entry || !entry->device || !g_menuReflectPS ||
        entry->currentPixelShader != g_menuReflectPS ||
        g_menuFrameWorldOffset == 0.0f) {
        return false;
    }
    ID3D10Device* device = entry->device;
    ID3D10Buffer* cb0 = NULL;
    device->VSGetConstantBuffers(0, 1, &cb0);
    if (!cb0) {
        return false;
    }
    if (!g_menuCbShadow.valid || g_menuCbShadow.buffer != cb0) {
        if (!CaptureMenuCbShadow(device, cb0)) {
            cb0->Release();
            return false;
        }
    }
    if (g_menuCbShadow.bytes < 0x16C) {
        cb0->Release();
        return false;
    }
    unsigned char patched[1536];
    memcpy(patched, g_menuCbShadow.data, g_menuCbShadow.bytes);
    float* translation = (float*)(patched + 0x160);
    translation[2] += g_menuFrameWorldOffset;
    int slot = (int)(entry - g_d3d10Devices);
    if (slot < 0 || slot >= kMaxD3D10Devices) {
        slot = 0;
    }
    if (g_menuCbCopy[slot] && g_menuCbCopyBytes[slot] != g_menuCbShadow.bytes) {
        g_menuCbCopy[slot]->Release();
        g_menuCbCopy[slot] = NULL;
        g_menuCbCopyBytes[slot] = 0;
    }
    if (!g_menuCbCopy[slot]) {
        D3D10_BUFFER_DESC od;
        ZeroMemory(&od, sizeof(od));
        od.ByteWidth = g_menuCbShadow.bytes;
        od.Usage = D3D10_USAGE_DEFAULT;
        od.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
        if (FAILED(device->CreateBuffer(&od, NULL, &g_menuCbCopy[slot])) ||
            !g_menuCbCopy[slot]) {
            cb0->Release();
            return false;
        }
        g_menuCbCopyBytes[slot] = g_menuCbShadow.bytes;
    }
    device->UpdateSubresource(g_menuCbCopy[slot], 0, NULL, patched, 0, 0);
    ID3D10Buffer* bind = g_menuCbCopy[slot];
    device->VSSetConstantBuffers(0, 1, &bind);
    entry->drawIndexed(device, indexCount, startIndex, baseVertex);
    device->VSSetConstantBuffers(0, 1, &cb0);
    cb0->Release();
    return true;
}

/* The engine's smoke/particle smoke mesh in the mixed gameplay UI pass is a
   96-index DrawIndexed under the same 5434 alpha-over depth-UI state as the
   holo UI draws. Redirecting it into the LDR overlay darkens the smoke and
   cuts hard silhouettes into it, so it must render into the engine's HDR
   scene target like the rest of the scene effects. */
const UINT kD3D10SceneSmokeIndexCount = 96;

void STDMETHODCALLTYPE D3D10DrawIndexedDetour(ID3D10Device* device,
                                              UINT indexCount,
                                              UINT startIndex,
                                              INT baseVertex) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    if (!entry || !entry->drawIndexed) {
        if (g_realD3D10DrawIndexed) {
            g_realD3D10DrawIndexed(device, indexCount, startIndex, baseVertex);
        }
        return;
    }
    D3D10BindEEParamsIfNeeded(device, entry);
    const bool sceneSmoke = indexCount == kD3D10SceneSmokeIndexCount;
    if (entry->pendingC7b4Redirect && !sceneSmoke) {
        D3D10StartHoloRedirectFromPending(entry);
    }
    if (sceneSmoke && entry->redirectMode == 2 &&
        entry->passRedirectFromC7b4 && entry->engineRtv) {
        ID3D10DepthStencilView* dsv = D3D10CompatibleOverlayDsv(entry);
        entry->omSetRenderTargets(device, 1, &entry->engineRtv,
                                  entry->engineDsv);
        entry->drawIndexed(device, indexCount, startIndex, baseVertex);
        entry->omSetRenderTargets(device, 1, &entry->overlay.rtv, dsv);
        return;
    }
    if (!DrawMenuReflectionWithFrameOffset(entry, indexCount, startIndex,
                                           baseVertex)) {
        entry->drawIndexed(device, indexCount, startIndex, baseVertex);
    }
    if (!g_inD3D10InternalCall && IsD3D10WorldShadowShader(entry->currentPixelShader)) {
        RunD3D10ShadowBlur(entry);
    }
}

void STDMETHODCALLTYPE D3D10DrawDetour(ID3D10Device* device,
                                       UINT vertexCount, UINT startVertex) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    if (!entry || !entry->draw) {
        if (g_realD3D10Draw) {
            g_realD3D10Draw(device, vertexCount, startVertex);
        }
        return;
    }
    D3D10BindEEParamsIfNeeded(device, entry);
    if (entry->pendingC7b4Redirect) {
        D3D10StartHoloRedirectFromPending(entry);
    }
    entry->draw(device, vertexCount, startVertex);
    if (!g_inD3D10InternalCall && IsD3D10WorldShadowShader(entry->currentPixelShader)) {
        RunD3D10ShadowBlur(entry);
    }
}

void STDMETHODCALLTYPE D3D10DrawIndexedInstancedDetour(
    ID3D10Device* device, UINT indexCountPerInstance, UINT instanceCount,
    UINT startIndex, INT baseVertex, UINT startInstance) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    if (!entry || !entry->drawIndexedInstanced) {
        if (g_realD3D10DrawIndexedInstanced) {
            g_realD3D10DrawIndexedInstanced(device, indexCountPerInstance,
                instanceCount, startIndex, baseVertex, startInstance);
        }
        return;
    }
    D3D10BindEEParamsIfNeeded(device, entry);
    entry->drawIndexedInstanced(device, indexCountPerInstance, instanceCount,
                                startIndex, baseVertex, startInstance);
    if (!g_inD3D10InternalCall &&
        IsD3D10WorldShadowShader(entry->currentPixelShader)) {
        RunD3D10ShadowBlur(entry);
    }
}

void STDMETHODCALLTYPE D3D10DrawInstancedDetour(
    ID3D10Device* device, UINT vertexCountPerInstance, UINT instanceCount,
    UINT startVertex, UINT startInstance) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    if (!entry || !entry->drawInstanced) {
        if (g_realD3D10DrawInstanced) {
            g_realD3D10DrawInstanced(device, vertexCountPerInstance,
                instanceCount, startVertex, startInstance);
        }
        return;
    }
    D3D10BindEEParamsIfNeeded(device, entry);
    entry->drawInstanced(device, vertexCountPerInstance, instanceCount,
                         startVertex, startInstance);
    if (!g_inD3D10InternalCall &&
        IsD3D10WorldShadowShader(entry->currentPixelShader)) {
        RunD3D10ShadowBlur(entry);
    }
}

void STDMETHODCALLTYPE D3D10OMSetRenderTargetsDetour(
    ID3D10Device* device, UINT numViews,
    ID3D10RenderTargetView* const* renderTargets,
    ID3D10DepthStencilView* depthStencil) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    if (!entry || !entry->omSetRenderTargets) {
        if (g_realD3D10OMSetRenderTargets) {
            g_realD3D10OMSetRenderTargets(device, numViews, renderTargets,
                                          depthStencil);
        }
        return;
    }
    if (g_inD3D10InternalCall) {
        entry->omSetRenderTargets(device, numViews, renderTargets, depthStencil);
        return;
    }
    entry->passBlendSet = false;
    entry->passDepthSet = false;
    entry->passSawC7b4 = false;
    entry->passSawSrcAlpha = false;
    entry->pendingC7b4Redirect = false;
    entry->passRedirectFromC7b4 = false;
    if (numViews == 1 && renderTargets && renderTargets[0] && !depthStencil) {
        UINT width = 0;
        UINT height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        DXGI_SAMPLE_DESC sampleDesc = { 1, 0 };
        if (DescribeD3D10RTV(renderTargets[0], &width, &height, &format,
                             &sampleDesc) &&
            format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
            width >= 640 && height >= 360) {
            /* The depthless HUD/canvas pass has no depth test and needs no
               MSAA: always render it into the 1x HUD canvas overlay. */
            const DXGI_SAMPLE_DESC canvasSamples = { 1, 0 };
            if (EnsureD3D10Overlay(entry, entry->canvasOverlay, width, height,
                                   canvasSamples)) {
                if (entry->redirectMode == 2) {
                    if (entry->inHudBlendRedirect) {
                        EndD3D10HudBlendRedirect(entry);
                    }
                    entry->redirectMode = 0;
                }
                if (!entry->inHudBlendRedirect) {
                    BeginD3D10HudBlendRedirect(entry);
                }
                g_d3d10InHudRedirect = true;
                entry->redirectMode = 1;
                ReleaseD3D10EngineTarget(entry);
                D3D10Overlay& overlay = entry->canvasOverlay;
                PrepareD3D10OverlayForFrame(entry, overlay);
                if (!entry->loggedRedirect) {
                    entry->loggedRedirect = true;
                    Log(EE_LEVEL_INFO, "display: D3D10 HUD fix: redirected the "
                        "HDR no-depth canvas pass (%ux%u) to the 1x LDR HUD overlay",
                        width, height);
                }
                entry->omSetRenderTargets(device, 1, &overlay.rtv, NULL);
                return;
            }
        }
    }
    if (entry->inHudBlendRedirect) {
        EndD3D10HudBlendRedirect(entry);
    }
    entry->redirectMode = 0;
    g_d3d10InHudRedirect = false;
    RecordD3D10EngineTarget(entry, numViews, renderTargets, depthStencil);
    entry->omSetRenderTargets(device, numViews, renderTargets, depthStencil);
}

void STDMETHODCALLTYPE D3D10OMSetBlendStateDetour(
    ID3D10Device* device, ID3D10BlendState* blendState,
    const FLOAT blendFactor[4], UINT sampleMask) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    if (!entry || !entry->omSetBlendState) {
        if (g_realD3D10OMSetBlendState) {
            g_realD3D10OMSetBlendState(device, blendState, blendFactor, sampleMask);
        }
        return;
    }
    if (!g_inD3D10InternalCall) {
        if (blendState) {
            ZeroMemory(&entry->trackedBlendDesc, sizeof(entry->trackedBlendDesc));
            blendState->GetDesc(&entry->trackedBlendDesc);
        } else {
            FillDefaultD3D10BlendDesc(&entry->trackedBlendDesc);
        }
        entry->trackedBlendValid = true;
        entry->passBlendSet = true;
        if (D3D10BlendIsOneOne(entry->trackedBlendDesc)) {
            entry->passSawC7b4 = true;
        }
        if (D3D10BlendIsSrcAlphaOver(entry->trackedBlendDesc) ||
            D3D10BlendIsSrcAlphaOne(entry->trackedBlendDesc)) {
            entry->passSawSrcAlpha = true;
        }
    }
    if (entry->inHudBlendRedirect && !g_inD3D10InternalCall) {
        if (entry->hudSavedBlend) {
            entry->hudSavedBlend->Release();
        }
        entry->hudSavedBlend = blendState;
        if (entry->hudSavedBlend) {
            entry->hudSavedBlend->AddRef();
        }
        for (int i = 0; i < 4; ++i) {
            entry->hudSavedBlendFactor[i] = blendFactor ? blendFactor[i] : 1.0f;
        }
        entry->hudSavedSampleMask = sampleMask;
        ID3D10BlendState* chosen = NULL;
        FLOAT chosenFactor[4];
        if (ChooseD3D10HudBlendState(entry, blendState, blendFactor, &chosen,
                                     chosenFactor) && chosen) {
            entry->hudBlendSubstituted = true;
            entry->omSetBlendState(device, chosen, chosenFactor, sampleMask);
        } else {
            entry->hudBlendSubstituted = false;
            entry->omSetBlendState(device, blendState, blendFactor, sampleMask);
        }
        UpdateD3D10HoloRedirect(entry);
        return;
    }
    entry->omSetBlendState(device, blendState, blendFactor, sampleMask);
    if (!g_inD3D10InternalCall) {
        UpdateD3D10HoloRedirect(entry);
    }
}

void STDMETHODCALLTYPE D3D10OMSetDepthStencilStateDetour(
    ID3D10Device* device, ID3D10DepthStencilState* depthState, UINT stencilRef) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    if (!entry || !entry->omSetDepthStencilState) {
        if (g_realD3D10OMSetDepthStencilState) {
            g_realD3D10OMSetDepthStencilState(device, depthState, stencilRef);
        }
        return;
    }
    if (!g_inD3D10InternalCall) {
        if (depthState) {
            ZeroMemory(&entry->trackedDepthDesc, sizeof(entry->trackedDepthDesc));
            depthState->GetDesc(&entry->trackedDepthDesc);
        } else {
            FillDefaultD3D10DepthDesc(&entry->trackedDepthDesc);
        }
        entry->trackedDepthValid = true;
        entry->passDepthSet = true;
    }
    entry->omSetDepthStencilState(device, depthState, stencilRef);
    if (!g_inD3D10InternalCall) {
        UpdateD3D10HoloRedirect(entry);
    }
}

void MaintainD3D10WindowStyle() {
    HWND window = g_d3d10SwapWindow;
    if (!g_settings.enabled || !window || !g_activeWidth || !g_activeHeight ||
        IsIconic(window)) {
        return;
    }
    if (WantsBorderless() && g_activeWindowed) {
        RECT target;
        RECT current;
        const LONG style = GetWindowLongA(window, GWL_STYLE);
        const bool styleWrong = (style & WS_POPUP) == 0 ||
                                (style & WS_CAPTION) != 0 ||
                                (style & WS_THICKFRAME) != 0;
        const bool rectWrong = !MonitorRect(window, &target) ||
            !GetWindowRect(window, &current) ||
            current.left != target.left || current.top != target.top ||
            (current.right - current.left) != (target.right - target.left) ||
            (current.bottom - current.top) != (target.bottom - target.top);
        if (styleWrong || rectWrong) {
            ApplyBorderlessStyle(window, WindowOutputWidth(), WindowOutputHeight());
        }
    } else if (g_settings.fullscreen == 0 && g_activeWindowed) {
        static DWORD lastWindowCheck = 0;
        const DWORD now = GetTickCount();
        if (now - lastWindowCheck > 1000) {
            lastWindowCheck = now;
            RECT client;
            const LONG style = GetWindowLongA(window, GWL_STYLE);
            const bool frameWrong = (style & WS_POPUP) != 0 ||
                                    (style & WS_CAPTION) == 0;
            const bool sizeWrong = !GetClientRect(window, &client) ||
                (unsigned)(client.right - client.left) != WindowOutputWidth() ||
                (unsigned)(client.bottom - client.top) != WindowOutputHeight();
            if (frameWrong || sizeWrong) {
                ApplyWindowedStyle(window, WindowOutputWidth(), WindowOutputHeight());
            }
        }
    }
}

UINT D3D10ModeRefreshHz(const DXGI_MODE_DESC& mode) {
    if (mode.RefreshRate.Denominator == 0) {
        return 0;
    }
    return (mode.RefreshRate.Numerator +
            mode.RefreshRate.Denominator / 2) / mode.RefreshRate.Denominator;
}

bool D3D10GetOutputModes(IDXGIFactory* factory,
                         std::vector<DXGI_MODE_DESC>* modes) {
    modes->clear();
    if (!factory) {
        return false;
    }
    IDXGIAdapter* adapter = NULL;
    if (FAILED(factory->EnumAdapters(0, &adapter)) || !adapter) {
        return false;
    }
    /* Prefer the output on the primary monitor (the game's fullscreen target),
       falling back to output 0. */
    IDXGIOutput* output = NULL;
    for (UINT index = 0; index < 8; ++index) {
        IDXGIOutput* candidate = NULL;
        if (FAILED(adapter->EnumOutputs(index, &candidate)) || !candidate) {
            break;
        }
        DXGI_OUTPUT_DESC outputDesc;
        MONITORINFO info;
        ZeroMemory(&info, sizeof(info));
        info.cbSize = sizeof(info);
        if (SUCCEEDED(candidate->GetDesc(&outputDesc)) &&
            GetMonitorInfoA(outputDesc.Monitor, &info) &&
            (info.dwFlags & MONITORINFOF_PRIMARY)) {
            output = candidate;
            break;
        }
        candidate->Release();
    }
    if (!output) {
        adapter->EnumOutputs(0, &output);
    }
    adapter->Release();
    if (!output) {
        return false;
    }
    /* DXGI_ENUM_MODES_SCALING (2) also lists the stretched modes the display
       can scale to, which the default list leaves out. (1 is
       DXGI_ENUM_MODES_INTERLACED, not scaling.) */
    const UINT modeFlags = DXGI_ENUM_MODES_SCALING;
    UINT count = 0;
    HRESULT hr = output->GetDisplayModeList(DXGI_FORMAT_R8G8B8A8_UNORM,
                                            modeFlags, &count, NULL);
    if (FAILED(hr) || count == 0) {
        output->Release();
        return false;
    }
    modes->resize(count);
    hr = output->GetDisplayModeList(DXGI_FORMAT_R8G8B8A8_UNORM, modeFlags,
                                    &count, modes->data());
    output->Release();
    if (FAILED(hr) || count == 0) {
        modes->clear();
        return false;
    }
    modes->resize(count);
    return true;
}

bool D3D10ModeExists(const std::vector<DXGI_MODE_DESC>& modes, UINT width,
                     UINT height, UINT refreshHz) {
    for (size_t i = 0; i < modes.size(); ++i) {
        if (modes[i].Width != width || modes[i].Height != height) {
            continue;
        }
        if (refreshHz == 0 || D3D10ModeRefreshHz(modes[i]) == refreshHz) {
            return true;
        }
    }
    return false;
}

bool D3D10PickFallbackMode(const std::vector<DXGI_MODE_DESC>& modes,
                           UINT width, UINT height, UINT* outWidth,
                           UINT* outHeight) {
    if (!outWidth || !outHeight || modes.empty()) {
        return false;
    }
    DEVMODEA desktop;
    ZeroMemory(&desktop, sizeof(desktop));
    desktop.dmSize = sizeof(desktop);
    if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &desktop) &&
        desktop.dmPelsWidth > 0 && desktop.dmPelsHeight > 0 &&
        D3D10ModeExists(modes, desktop.dmPelsWidth, desktop.dmPelsHeight, 0)) {
        *outWidth = desktop.dmPelsWidth;
        *outHeight = desktop.dmPelsHeight;
        return true;
    }
    const unsigned long long requestedArea =
        (unsigned long long)width * (unsigned long long)height;
    UINT bestWidth = 0, bestHeight = 0, largestWidth = 0, largestHeight = 0;
    unsigned long long bestArea = 0, largestArea = 0;
    for (size_t i = 0; i < modes.size(); ++i) {
        if (modes[i].Width == 0 || modes[i].Height == 0) {
            continue;
        }
        const unsigned long long area =
            (unsigned long long)modes[i].Width * (unsigned long long)modes[i].Height;
        if (area > largestArea) {
            largestArea = area;
            largestWidth = modes[i].Width;
            largestHeight = modes[i].Height;
        }
        if (area <= requestedArea && area > bestArea) {
            bestArea = area;
            bestWidth = modes[i].Width;
            bestHeight = modes[i].Height;
        }
    }
    if (bestArea) {
        *outWidth = bestWidth;
        *outHeight = bestHeight;
        return true;
    }
    if (largestArea) {
        *outWidth = largestWidth;
        *outHeight = largestHeight;
        return true;
    }
    return false;
}

/* D3D10 counterpart of ValidateConfiguredFullscreenMode(): run as soon as the
   game creates its DXGI factory, before the engine's first viewport resize. */
void ValidateD3D10FullscreenMode(IDXGIFactory* factory) {
    if (g_fullscreenSizeChecked || !factory) {
        return;
    }
    if (!g_settings.enabled || g_settings.fullscreen != 1 ||
        g_settings.width == 0 || g_settings.height == 0) {
        return;
    }
    std::vector<DXGI_MODE_DESC> modes;
    if (!D3D10GetOutputModes(factory, &modes)) {
        static bool loggedNoModes = false;
        if (!loggedNoModes) {
            loggedNoModes = true;
            Log(EE_LEVEL_WARN, "display: D3D10 could not read the output mode "
                "list; keeping the configured fullscreen mode %ux%u",
                g_settings.width, g_settings.height);
        }
        return; /* fail open; another factory may expose the modes */
    }
    g_fullscreenSizeChecked = true;
    g_effectiveWidth = g_settings.width;
    g_effectiveHeight = g_settings.height;
    if (!D3D10ModeExists(modes, g_effectiveWidth, g_effectiveHeight, 0)) {
        if (g_settings.borderlessFallback) {
            g_autoBorderless = true;
            Log(EE_LEVEL_WARN, "display: D3D10: this display has no %ux%u "
                "fullscreen mode - using a borderless window at that size instead, "
                "stretched to the monitor. Set BorderlessFallback=0 in display.ini "
                "to use the desktop mode in fullscreen instead.",
                g_effectiveWidth, g_effectiveHeight);
        } else {
            UINT fallbackWidth = 0, fallbackHeight = 0;
            if (D3D10PickFallbackMode(modes, g_effectiveWidth, g_effectiveHeight,
                                      &fallbackWidth, &fallbackHeight)) {
                Log(EE_LEVEL_WARN, "display: D3D10: this display has no %ux%u "
                    "fullscreen mode - using %ux%u instead. Width/Height in "
                    "display.ini are left as written; set them to a mode the "
                    "display offers to use the larger size.",
                    g_effectiveWidth, g_effectiveHeight, fallbackWidth,
                    fallbackHeight);
                g_effectiveWidth = fallbackWidth;
                g_effectiveHeight = fallbackHeight;
            } else {
                Log(EE_LEVEL_WARN, "display: D3D10: this display has no %ux%u "
                    "fullscreen mode and no safe fallback was found - the game's "
                    "own resolution will be used instead.",
                    g_effectiveWidth, g_effectiveHeight);
                g_effectiveWidth = 0;
                g_effectiveHeight = 0;
            }
        }
    }
    if (g_effectiveWidth && g_effectiveHeight) {
        g_outputWidth = g_effectiveWidth;
        g_outputHeight = g_effectiveHeight;
        if (g_autoBorderless) {
            g_activeWidth = ScaledRenderWidth(g_effectiveWidth);
            g_activeHeight = ScaledRenderHeight(g_effectiveHeight);
        } else {
            g_activeWidth = g_effectiveWidth;
            g_activeHeight = g_effectiveHeight;
        }
    }
}

bool AdjustD3D10SwapChainDesc(IDXGIFactory* factory,
                              DXGI_SWAP_CHAIN_DESC* desc, const char* where) {
    if (!desc || !g_settings.enabled) {
        return false;
    }
    const DXGI_SWAP_CHAIN_DESC original = *desc;
    bool changed = false;
    if (g_autoBorderless) {
        if (!desc->Windowed) {
            desc->Windowed = TRUE;
            changed = true;
        }
    } else if (g_settings.fullscreen >= 0) {
        const BOOL want = g_settings.fullscreen ? FALSE : TRUE;
        if (desc->Windowed != want) {
            desc->Windowed = want;
            changed = true;
        }
    }
    bool fullscreen = desc->Windowed == FALSE;
    const unsigned wantWidth = fullscreen ? g_effectiveWidth : g_settings.width;
    const unsigned wantHeight = fullscreen ? g_effectiveHeight : g_settings.height;
    if (wantWidth > 0 && wantHeight > 0) {
        if (desc->BufferDesc.Width != wantWidth ||
            desc->BufferDesc.Height != wantHeight) {
            desc->BufferDesc.Width = wantWidth;
            desc->BufferDesc.Height = wantHeight;
            changed = true;
        }
    }
    /* Validate a fullscreen request against the DXGI output's real mode list
       (same policy as the D3D9 path): prefer borderless at the requested render
       size, else the desktop / nearest offered mode. */
    if (fullscreen) {
        std::vector<DXGI_MODE_DESC> modes;
        const bool haveModes = D3D10GetOutputModes(factory, &modes);
        if (haveModes &&
            !D3D10ModeExists(modes, desc->BufferDesc.Width,
                             desc->BufferDesc.Height, 0)) {
            if (g_settings.borderlessFallback) {
                g_autoBorderless = true;
                desc->Windowed = TRUE;
                fullscreen = false;
                changed = true;
                Log(EE_LEVEL_WARN, "display: D3D10 %s: this display has no %ux%u "
                    "fullscreen mode - using a borderless window at that size "
                    "instead, stretched to the monitor.",
                    where, desc->BufferDesc.Width, desc->BufferDesc.Height);
            } else {
                UINT fallbackWidth = 0, fallbackHeight = 0;
                if (D3D10PickFallbackMode(modes, desc->BufferDesc.Width,
                                          desc->BufferDesc.Height, &fallbackWidth,
                                          &fallbackHeight)) {
                    Log(EE_LEVEL_WARN, "display: D3D10 %s: the game asked for a "
                        "%ux%u fullscreen mode this display does not have - using "
                        "%ux%u instead.", where, desc->BufferDesc.Width,
                        desc->BufferDesc.Height, fallbackWidth, fallbackHeight);
                    desc->BufferDesc.Width = fallbackWidth;
                    desc->BufferDesc.Height = fallbackHeight;
                    g_effectiveWidth = fallbackWidth;
                    g_effectiveHeight = fallbackHeight;
                    changed = true;
                } else {
                    Log(EE_LEVEL_WARN, "display: D3D10 %s: no fullscreen mode found "
                        "and no safe fallback; keeping the game's %ux%u.",
                        where, desc->BufferDesc.Width, desc->BufferDesc.Height);
                }
            }
        }
        if (fullscreen && haveModes && g_settings.refreshHz > 0 &&
            !D3D10ModeExists(modes, desc->BufferDesc.Width,
                             desc->BufferDesc.Height, g_settings.refreshHz)) {
            Log(EE_LEVEL_WARN, "display: D3D10 %s: %ux%u is not offered at %uHz "
                "- keeping the game's refresh %u/%u.", where,
                desc->BufferDesc.Width, desc->BufferDesc.Height,
                g_settings.refreshHz, original.BufferDesc.RefreshRate.Numerator,
                original.BufferDesc.RefreshRate.Denominator);
        }
    }
    if (!fullscreen) {
        if (desc->BufferDesc.RefreshRate.Numerator != 0 ||
            desc->BufferDesc.RefreshRate.Denominator != 0) {
            desc->BufferDesc.RefreshRate.Numerator = 0;
            desc->BufferDesc.RefreshRate.Denominator = 0;
            changed = true;
        }
    } else if (g_settings.refreshHz > 0 &&
               desc->BufferDesc.RefreshRate.Numerator != g_settings.refreshHz) {
        std::vector<DXGI_MODE_DESC> modes;
        const bool haveModes = D3D10GetOutputModes(factory, &modes);
        if (!haveModes ||
            D3D10ModeExists(modes, desc->BufferDesc.Width,
                            desc->BufferDesc.Height, g_settings.refreshHz)) {
            desc->BufferDesc.RefreshRate.Numerator = g_settings.refreshHz;
            desc->BufferDesc.RefreshRate.Denominator = 1;
            changed = true;
        }
    }

    /* Output (window) size: the size the player asked for. SSAA enlarges the
       backbuffer only; the window and borderless styling stay at this size. */
    const unsigned outputWidth = desc->BufferDesc.Width;
    const unsigned outputHeight = desc->BufferDesc.Height;

    /* 10-bit SDR backbuffer (DXGI_FORMAT_R10G10B10A2_UNORM), windowed only like
       the D3D9 path - an exclusive fullscreen mode keeps the game's format. A
       driver that refuses the format makes CreateSwapChain fail and the caller
       retries with the game's own descriptor. */
    if (g_settings.tenBitOutput) {
        static bool loggedTenBitFullscreen = false;
        if (!desc->Windowed) {
            if (!loggedTenBitFullscreen) {
                loggedTenBitFullscreen = true;
                Log(EE_LEVEL_WARN, "display: TenBitOutput=1 is only wired for "
                    "windowed/borderless mode - keeping the game's 8-bit "
                    "backbuffer in exclusive fullscreen");
            }
        } else if (desc->BufferDesc.Format != DXGI_FORMAT_R10G10B10A2_UNORM) {
            Log(EE_LEVEL_INFO, "display: TenBitOutput: D3D10 backbuffer format "
                "%u -> %u (DXGI_FORMAT_R10G10B10A2_UNORM)",
                (unsigned)desc->BufferDesc.Format,
                (unsigned)DXGI_FORMAT_R10G10B10A2_UNORM);
            desc->BufferDesc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
            changed = true;
        }
    }

    /* Supersampling: keep the window at the output size and render the
       backbuffer larger; DXGI stretches the backbuffer into the window client
       area at Present, which downsamples it. */
    if (desc->Windowed && g_visuals.renderScale > 100) {
        const unsigned renderWidth = ScaledRenderWidth(outputWidth);
        const unsigned renderHeight = ScaledRenderHeight(outputHeight);
        if (renderWidth != desc->BufferDesc.Width ||
            renderHeight != desc->BufferDesc.Height) {
            Log(EE_LEVEL_INFO,
                "display: D3D10 %s: supersampling %u%% pixels: backbuffer "
                "%ux%u -> %ux%u (window stays %ux%u)", where,
                g_visuals.renderScale, desc->BufferDesc.Width,
                desc->BufferDesc.Height, renderWidth, renderHeight,
                outputWidth, outputHeight);
            desc->BufferDesc.Width = renderWidth;
            desc->BufferDesc.Height = renderHeight;
            changed = true;
        }
    }

    g_activeWindowed = desc->Windowed != FALSE;
    g_outputWidth = outputWidth;
    g_outputHeight = outputHeight;
    g_activeWidth = desc->BufferDesc.Width;
    g_activeHeight = desc->BufferDesc.Height;
    g_d3d10SwapWindow = desc->OutputWindow;
    g_d3d10SwapWidth = desc->BufferDesc.Width;
    g_d3d10SwapHeight = desc->BufferDesc.Height;
    g_d3d10SwapCount = desc->BufferCount;
    Log(EE_LEVEL_INFO,
        "display: D3D10 %s: %ux%u fmt=%u %s refresh=%u/%u count=%u "
        "sample=%ux%u swap=%u flags=%08X window=%04X -> %ux%u "
        "(window %ux%u) fmt=%u %s refresh=%u/%u",
        where, original.BufferDesc.Width, original.BufferDesc.Height,
        (unsigned)original.BufferDesc.Format,
        original.Windowed ? "windowed" : "fullscreen",
        original.BufferDesc.RefreshRate.Numerator,
        original.BufferDesc.RefreshRate.Denominator, original.BufferCount,
        original.SampleDesc.Count, original.SampleDesc.Quality,
        (unsigned)original.SwapEffect, (unsigned)original.Flags,
        (unsigned)(uintptr_t)original.OutputWindow,
        desc->BufferDesc.Width, desc->BufferDesc.Height, outputWidth,
        outputHeight, (unsigned)desc->BufferDesc.Format,
        desc->Windowed ? "windowed" : "fullscreen",
        desc->BufferDesc.RefreshRate.Numerator,
        desc->BufferDesc.RefreshRate.Denominator);
    return changed;
}

void UpdateD3D10TenBitState(IDXGISwapChain* swapChain, const char* where) {
    if (!swapChain) {
        return;
    }
    DXGI_SWAP_CHAIN_DESC desc;
    ZeroMemory(&desc, sizeof(desc));
    if (FAILED(swapChain->GetDesc(&desc))) {
        return;
    }
    const bool active =
        desc.BufferDesc.Format == DXGI_FORMAT_R10G10B10A2_UNORM;
    g_tenBitActive = active;
    if (g_settings.enabled && g_settings.tenBitOutput) {
        Log(active ? EE_LEVEL_INFO : EE_LEVEL_WARN,
            "display: D3D10 %s: backbuffer format=%u (24 = "
            "DXGI_FORMAT_R10G10B10A2_UNORM), 10-bit SDR output %s",
            where, (unsigned)desc.BufferDesc.Format,
            active ? "active" : "unavailable (8-bit fallback)");
    }
}

/* Per-frame work shared with the D3D9 Present path: the user engine ini
   overrides, in-game motion blur persistence, live visuals.ini polling, the
   skeletal model LOD bias and the Hor+ FOV refresh whenever the render size
   changes. Without this the D3D10 path would never pick up Visuals-tab edits
   or apply the model LOD bias. */
void D3D10PerFrameWork() {
    if (g_settings.enabled) {
        ApplyUserEngineIniOverrides();
    }
    PollInGameMotionBlur();

    const DWORD visualsNow = GetTickCount();
    if (visualsNow - g_lastVisualsRead > 250) {
        g_lastVisualsRead = visualsNow;
        ReadVisualsIni();
        UpdateD3D10LiveMipBias();
    }
    if (g_mainBase && (!g_skeletalLodBiasCaptured ||
                       g_skeletalLodBiasApplied != g_visuals.modelLodBias)) {
        ApplySkeletalModelLodBias(g_visuals.modelLodBias);
    }
    static unsigned fovWidth = 0, fovHeight = 0;
    if (g_activeWidth != fovWidth || g_activeHeight != fovHeight) {
        fovWidth = g_activeWidth;
        fovHeight = g_activeHeight;
        UpdateFovState();
    }
    UpdateD3D10EEParamsAll();
}

/* hudgui.asi exports EEHudGuiRender10 when its D3D10 panel backend is armed.
   It is called here, after the HUD overlay composite and before the real
   Present, so the F10 panel always draws over the finished frame. */
HudGuiRender10Fn ResolveHudGuiRender10() {
    static HudGuiRender10Fn cached = NULL;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        HMODULE hudgui = GetModuleHandleA("hudgui.asi");
        if (hudgui) {
            cached = (HudGuiRender10Fn)GetProcAddress(hudgui,
                                                      "EEHudGuiRender10");
        }
    }
    return cached;
}

HRESULT STDMETHODCALLTYPE D3D10PresentDetour(IDXGISwapChain* swapChain,
                                              UINT syncInterval, UINT flags) {
    if (!g_inD3D10InternalCall) {
        CompositeD3D10Overlay(swapChain);
        HudGuiRender10Fn hudGuiRender = ResolveHudGuiRender10();
        if (hudGuiRender) {
            hudGuiRender(swapChain);
        }
        MaintainD3D10WindowStyle();
        D3D10PerFrameWork();
    }
    if (!g_realD3D10Present) {
        return DXGI_ERROR_INVALID_CALL;
    }
    UINT interval = syncInterval;
    if (g_settings.enabled && g_settings.vsync >= 0) {
        interval = g_settings.vsync ? 1u : 0u;
    }
    static bool loggedInterval = false;
    if (!loggedInterval) {
        loggedInterval = true;
        Log(EE_LEVEL_INFO, "display: D3D10 Present: sync interval %u -> %u "
            "(VSync=%d)", syncInterval, interval, g_settings.vsync);
    }
    return g_realD3D10Present(swapChain, interval, flags);
}

void ReleaseD3D10SwapChainReferences() {
    for (int i = 0; i < g_d3d10DeviceCount; ++i) {
        D3D10DeviceEntry* entry = &g_d3d10Devices[i];
        if (!entry->device) {
            continue;
        }
        if (entry->inHudBlendRedirect) {
            EndD3D10HudBlendRedirect(entry);
        }
        entry->redirectMode = 0;
        entry->pendingC7b4Redirect = false;
        entry->passRedirectFromC7b4 = false;
        entry->passBlendSet = false;
        entry->passDepthSet = false;
        entry->passSawC7b4 = false;
        entry->passSawSrcAlpha = false;
        ReleaseD3D10EngineTarget(entry);
        entry->overlay.usedThisFrame = false;
        entry->canvasOverlay.usedThisFrame = false;
        if (entry->omSetRenderTargets) {
            entry->omSetRenderTargets(entry->device, 0, NULL, NULL);
        }
    }
    g_d3d10InHudRedirect = false;
}

HRESULT STDMETHODCALLTYPE D3D10ResizeBuffersDetour(
    IDXGISwapChain* swapChain, UINT bufferCount, UINT width, UINT height,
    DXGI_FORMAT format, UINT flags) {
    if (!g_realD3D10ResizeBuffers) {
        return DXGI_ERROR_INVALID_CALL;
    }
    DXGI_SWAP_CHAIN_DESC current;
    ZeroMemory(&current, sizeof(current));
    if (FAILED(swapChain->GetDesc(&current))) {
        return g_realD3D10ResizeBuffers(swapChain, bufferCount, width, height,
                                        format, flags);
    }
    const UINT currentWidth = current.BufferDesc.Width;
    const UINT currentHeight = current.BufferDesc.Height;
    const DXGI_FORMAT currentFormat = current.BufferDesc.Format;
    const DXGI_FORMAT wantedFormat =
        format == DXGI_FORMAT_UNKNOWN ? currentFormat : format;
    UINT newCount = bufferCount ? bufferCount : current.BufferCount;
    UINT newWidth = width ? width : currentWidth;
    UINT newHeight = height ? height : currentHeight;
    DXGI_FORMAT newFormat = wantedFormat;
    bool adjusted = false;
    bool pinned = false;

    if (g_settings.enabled && g_settings.keepResolutionOnReset &&
        (width != 0 || height != 0) &&
        (newWidth != currentWidth || newHeight != currentHeight)) {
        Log(EE_LEVEL_WARN, "display: D3D10 ResizeBuffers asked for %ux%u while "
            "the game is running at %ux%u - keeping %ux%u "
            "(KeepResolutionOnReset=1).", newWidth, newHeight, currentWidth,
            currentHeight, currentWidth, currentHeight);
        newWidth = currentWidth;
        newHeight = currentHeight;
        pinned = true;
        adjusted = true;
    }
    if (g_settings.enabled && current.Windowed) {
        if (g_settings.tenBitOutput &&
            (wantedFormat == DXGI_FORMAT_R8G8B8A8_UNORM ||
             wantedFormat == DXGI_FORMAT_R10G10B10A2_UNORM) &&
            newFormat != DXGI_FORMAT_R10G10B10A2_UNORM) {
            newFormat = DXGI_FORMAT_R10G10B10A2_UNORM;
            adjusted = true;
        } else if (!g_settings.tenBitOutput &&
                   newFormat == DXGI_FORMAT_R10G10B10A2_UNORM) {
            newFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
            adjusted = true;
        }
    } else if (g_settings.enabled && !current.Windowed &&
               newFormat == DXGI_FORMAT_R10G10B10A2_UNORM) {
        newFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        adjusted = true;
    }

    ReleaseD3D10SwapChainReferences();
    g_inD3D10InternalCall = true;
    HRESULT hr = g_realD3D10ResizeBuffers(swapChain, newCount, newWidth,
                                          newHeight, newFormat, flags);
    if (FAILED(hr) && adjusted) {
        Log(EE_LEVEL_WARN, "display: D3D10 ResizeBuffers failed with the "
            "adjusted settings (hr=0x%08X) - retrying with the game's format "
            "and dimensions", (unsigned)hr);
        DXGI_FORMAT retryFormat = wantedFormat;
        UINT retryWidth = width ? width : currentWidth;
        UINT retryHeight = height ? height : currentHeight;
        if (pinned) {
            retryWidth = currentWidth;
            retryHeight = currentHeight;
        }
        hr = g_realD3D10ResizeBuffers(swapChain, newCount, retryWidth,
                                      retryHeight, retryFormat, flags);
        if (SUCCEEDED(hr)) {
            newWidth = retryWidth;
            newHeight = retryHeight;
            newFormat = retryFormat;
        }
    }
    g_inD3D10InternalCall = false;
    if (SUCCEEDED(hr)) {
        if (!pinned) {
            g_d3d10SwapWidth = newWidth;
            g_d3d10SwapHeight = newHeight;
            g_outputWidth = newWidth;
            g_outputHeight = newHeight;
            g_activeWidth = newWidth;
            g_activeHeight = newHeight;
        }
        UpdateD3D10TenBitState(swapChain, "ResizeBuffers");
        MaintainD3D10WindowStyle();
        Log(EE_LEVEL_INFO, "display: D3D10 ResizeBuffers: request %ux%u "
            "fmt=%u count=%u -> %ux%u fmt=%u count=%u%s", width, height,
            (unsigned)format, bufferCount, newWidth, newHeight,
            (unsigned)newFormat, newCount, pinned ? " (pinned)" : "");
    } else {
        Log(EE_LEVEL_WARN, "display: D3D10 ResizeBuffers failed "
            "(hr=0x%08X, request %ux%u fmt=%u count=%u)", (unsigned)hr,
            width, height, (unsigned)format, bufferCount);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D10SetFullscreenStateDetour(
    IDXGISwapChain* swapChain, BOOL fullscreen, IDXGIOutput* target) {
    if (!g_realD3D10SetFullscreenState) {
        return DXGI_ERROR_INVALID_CALL;
    }
    BOOL want = fullscreen ? TRUE : FALSE;
    if (g_settings.enabled) {
        const bool blockFullscreen =
            g_autoBorderless || g_settings.fullscreen == 0;
        if (blockFullscreen && want) {
            if (!g_loggedD3D10BlockedFullscreen) {
                g_loggedD3D10BlockedFullscreen = true;
                Log(EE_LEVEL_INFO, "display: D3D10 SetFullscreenState(TRUE) "
                    "blocked - display.ini asks for a windowed/borderless chain");
            }
            want = FALSE;
            target = NULL;
        }
    }
    const HRESULT hr = g_realD3D10SetFullscreenState(swapChain, want, target);
    if (SUCCEEDED(hr)) {
        g_activeWindowed = want == FALSE;
        DXGI_SWAP_CHAIN_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        if (SUCCEEDED(swapChain->GetDesc(&desc))) {
            if (desc.BufferDesc.Width && desc.BufferDesc.Height &&
                (desc.Windowed != FALSE)) {
                g_d3d10SwapWidth = desc.BufferDesc.Width;
                g_d3d10SwapHeight = desc.BufferDesc.Height;
            }
        }
        if (g_d3d10SwapWindow && want == FALSE) {
            if (WantsBorderless()) {
                ApplyBorderlessStyle(g_d3d10SwapWindow, WindowOutputWidth(),
                                     WindowOutputHeight());
            } else {
                ApplyWindowedStyle(g_d3d10SwapWindow, WindowOutputWidth(),
                                   WindowOutputHeight());
            }
        }
        UpdateD3D10TenBitState(swapChain, "SetFullscreenState");
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D10CreateSwapChainDetour(
    IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc,
    IDXGISwapChain** swapChain) {
    DXGI_SWAP_CHAIN_DESC requested;
    ZeroMemory(&requested, sizeof(requested));
    if (desc) {
        requested = *desc;
    }
    const bool adjusted = AdjustD3D10SwapChainDesc(factory, desc,
                                                  "swap chain creation");
    HRESULT result = g_realD3D10CreateSwapChain(factory, device, desc,
                                                 swapChain);
    if (FAILED(result) && adjusted && desc) {
        Log(EE_LEVEL_WARN, "display: D3D10 swap chain creation failed "
            "(0x%08X) with the display.ini settings - retrying with the "
            "game's own descriptor", (unsigned)result);
        *desc = requested;
        if (swapChain) {
            *swapChain = NULL;
        }
        result = g_realD3D10CreateSwapChain(factory, device, desc, swapChain);
        if (SUCCEEDED(result)) {
            g_activeWindowed = requested.Windowed != FALSE;
            g_activeWidth = requested.BufferDesc.Width;
            g_activeHeight = requested.BufferDesc.Height;
            g_outputWidth = requested.BufferDesc.Width;
            g_outputHeight = requested.BufferDesc.Height;
            g_d3d10SwapWindow = requested.OutputWindow;
            g_d3d10SwapWidth = requested.BufferDesc.Width;
            g_d3d10SwapHeight = requested.BufferDesc.Height;
            g_d3d10SwapCount = requested.BufferCount;
            g_tenBitActive = false;
        }
    }
    if (SUCCEEDED(result) && swapChain && *swapChain) {
        UpdateD3D10TenBitState(*swapChain, "swap chain creation");
        void** vtable = *(void***)*swapChain;
        if (vtable[kVtable10Present] != (void*)&D3D10PresentDetour) {
            void* previous = hook::PatchVtable(vtable, kVtable10Present,
                                               (void*)&D3D10PresentDetour);
            if (previous) {
                g_realD3D10Present = (Present10Fn)previous;
                Log(EE_LEVEL_INFO, "display: D3D10 HUD fix: swap-chain Present hooked");
            }
        }
        if (vtable[kVtable10ResizeBuffers] !=
            (void*)&D3D10ResizeBuffersDetour) {
            void* previous = hook::PatchVtable(
                vtable, kVtable10ResizeBuffers,
                (void*)&D3D10ResizeBuffersDetour);
            if (previous) {
                g_realD3D10ResizeBuffers = (ResizeBuffers10Fn)previous;
                if (!g_loggedD3D10ResizeHook) {
                    g_loggedD3D10ResizeHook = true;
                    Log(EE_LEVEL_INFO, "display: D3D10 swap-chain ResizeBuffers hooked");
                }
            }
        }
        if (vtable[kVtable10SetFullscreenState] !=
            (void*)&D3D10SetFullscreenStateDetour) {
            void* previous = hook::PatchVtable(
                vtable, kVtable10SetFullscreenState,
                (void*)&D3D10SetFullscreenStateDetour);
            if (previous) {
                g_realD3D10SetFullscreenState = (SetFullscreenState10Fn)previous;
                if (!g_loggedD3D10FullscreenHook) {
                    g_loggedD3D10FullscreenHook = true;
                    Log(EE_LEVEL_INFO, "display: D3D10 swap-chain SetFullscreenState hooked");
                }
            }
        }
        if (g_d3d10SwapWindow && g_activeWindowed) {
            if (WantsBorderless()) {
                ApplyBorderlessStyle(g_d3d10SwapWindow, WindowOutputWidth(),
                                     WindowOutputHeight());
            } else {
                ApplyWindowedStyle(g_d3d10SwapWindow, WindowOutputWidth(),
                                   WindowOutputHeight());
            }
        }
    }
    return result;
}

HRESULT STDMETHODCALLTYPE D3D10CheckMultisampleQualityLevelsDetour(
    ID3D10Device* device, DXGI_FORMAT format, UINT sampleCount,
    UINT* qualityLevels) {
    HRESULT hr = g_realD3D10CheckMsaa
        ? g_realD3D10CheckMsaa(device, format, sampleCount, qualityLevels)
        : E_FAIL;
    /* The engine picks its D3D10 scene-target sample count from the highest
       quality-reporting sample count up to MonkeyEngine.ini MaxMultisamples.
       Reporting zero quality levels above the cap (default 1 = no MSAA) makes
       the native D3D10 renderer create 1x targets, so the overlay, the scene
       and the DSV all stay 1x and the 4K 8x MSAA bandwidth cost is gone.
       D3D10MaxMsaa=0 leaves the engine's stock choice alone. */
    const int cap = g_settings.d3d10MaxMsaa;
    if (cap > 0 && SUCCEEDED(hr) && qualityLevels &&
        sampleCount > (UINT)cap) {
        *qualityLevels = 0;
    }
    return hr;
}

void LogD3D10MsaaCapOnce() {
    static bool logged = false;
    if (logged) {
        return;
    }
    logged = true;
    const int cap = g_settings.d3d10MaxMsaa;
    if (cap > 0) {
        Log(EE_LEVEL_INFO, "display: D3D10 HUD fix: D3D10 MSAA capped to %d sample%s "
            "(D3D10MaxMsaa=%d; 0 = engine stock)", cap, cap == 1 ? "" : "s", cap);
    } else {
        Log(EE_LEVEL_INFO, "display: D3D10 HUD fix: D3D10 MSAA left at the "
            "engine's stock choice (D3D10MaxMsaa=0)");
    }
}

/* SM4 comparison-sampler PCF. Replacement shadow-projection pixel shaders
   declare Texture2D ShadowDepthTexture + SamplerComparisonState at s1 and use
   SampleCmpLevelZero (hardware 2x2 bilinear comparison per tap). The engine
   binds an ordinary sampler at s1, so while one of those pixel shaders is
   current we substitute a comparison sampler at s1 and restore the engine
   sampler when the shader changes. */
ID3D10PixelShader* g_d3d10ShadowCmpShaders[64];
unsigned g_d3d10ShadowCmpShaderCount = 0;

bool IsD3D10ShadowCmpShader(ID3D10PixelShader* shader) {
    if (!shader) {
        return false;
    }
    for (unsigned i = 0; i < g_d3d10ShadowCmpShaderCount; ++i) {
        if (g_d3d10ShadowCmpShaders[i] == shader) {
            return true;
        }
    }
    return false;
}

void RegisterD3D10ShadowCmpShader(ID3D10PixelShader* shader) {
    if (!shader || IsD3D10ShadowCmpShader(shader)) {
        return;
    }
    if (g_d3d10ShadowCmpShaderCount <
        sizeof(g_d3d10ShadowCmpShaders) / sizeof(g_d3d10ShadowCmpShaders[0])) {
        g_d3d10ShadowCmpShaders[g_d3d10ShadowCmpShaderCount++] = shader;
    }
}

ID3D10SamplerState* ResolveD3D10Sampler(ID3D10Device* device,
                                        D3D10DeviceEntry* devEntry,
                                        ID3D10SamplerState* sampler,
                                        bool* rebuilt);

/* The remembered engine sampler is held with a reference so the later restore
   can never rebind a sampler the engine has since released. */
void SetD3D10EngineSampler(D3D10DeviceEntry* entry, UINT slot,
                           ID3D10SamplerState* sampler) {
    if (!entry || slot >= D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT) {
        return;
    }
    ID3D10SamplerState* old = entry->psEngineSamplers[slot];
    if (old == sampler) {
        return;
    }
    if (sampler) {
        sampler->AddRef();
    }
    entry->psEngineSamplers[slot] = sampler;
    if (old) {
        old->Release();
    }
}

ID3D10SamplerState* EnsureD3D10ShadowCmpSampler(D3D10DeviceEntry* entry) {
    if (!entry || !entry->device) {
        return NULL;
    }
    if (entry->shadowCmpSampler) {
        return entry->shadowCmpSampler;
    }
    CreateSamplerState10Fn real = entry->createSamplerState
        ? entry->createSamplerState : g_realD3D10CreateSamplerState;
    if (!real) {
        return NULL;
    }
    D3D10_SAMPLER_DESC desc;
    ZeroMemory(&desc, sizeof(desc));
    desc.Filter = D3D10_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    desc.AddressU = D3D10_TEXTURE_ADDRESS_CLAMP;
    desc.AddressV = D3D10_TEXTURE_ADDRESS_CLAMP;
    desc.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
    desc.MipLODBias = 0.0f;
    desc.MaxAnisotropy = 1;
    /* Manual PCF treats texel > reference as lit; D3D compares
       reference <ComparisonFunc> texel, so LESS matches it exactly. */
    desc.ComparisonFunc = D3D10_COMPARISON_LESS;
    desc.BorderColor[0] = 1.0f;
    desc.BorderColor[1] = 1.0f;
    desc.BorderColor[2] = 1.0f;
    desc.BorderColor[3] = 1.0f;
    desc.MinLOD = 0.0f;
    desc.MaxLOD = D3D10_FLOAT32_MAX;
    ID3D10SamplerState* sampler = NULL;
    if (FAILED(real(entry->device, &desc, &sampler)) || !sampler) {
        Log(EE_LEVEL_WARN, "display: D3D10 shadow PCF comparison sampler "
            "creation failed; shadow blobs expect SampleCmpLevelZero");
        return NULL;
    }
    entry->shadowCmpSampler = sampler;
    Log(EE_LEVEL_INFO, "display: D3D10 shadow PCF comparison sampler active "
        "(SM4 SampleCmpLevelZero at s1)");
    return sampler;
}

void D3D10UpdateShadowCmpSamplerBinding(D3D10DeviceEntry* entry,
                                        bool useShadowCmp) {
    if (!entry || !entry->device) {
        return;
    }
    PSSetSamplers10Fn real = entry->psSetSamplers
        ? entry->psSetSamplers : g_realD3D10PSSetSamplers;
    if (!real) {
        return;
    }
    if (useShadowCmp) {
        ID3D10SamplerState* cmp = EnsureD3D10ShadowCmpSampler(entry);
        if (cmp) {
            real(entry->device, 1, 1, &cmp);
            entry->psShadowSamplerBound = true;
        }
    } else if (entry->psShadowSamplerBound) {
        ID3D10SamplerState* engine = ResolveD3D10Sampler(
            entry->device, entry, entry->psEngineSamplers[1], NULL);
        SetD3D10EngineSampler(entry, 1, engine);
        real(entry->device, 1, 1, &engine);
        entry->psShadowSamplerBound = false;
    }
}

/* Live sampler state tracking. D3D10 sampler objects are immutable, so a live
   Visuals-tab MipBias change cannot edit an existing sampler. We remember each
   sampler's original descriptor and, when the bias changes, create a replacement
   and substitute it at every PSSetSamplers/VSSetSamplers/GSSetSamplers bind (and
   rebind the already-bound slots once). */
struct D3D10TrackedSampler {
    ID3D10Device* device;
    ID3D10SamplerState* original;
    ID3D10SamplerState* current;
    D3D10_SAMPLER_DESC baseDesc;
    float appliedBias;
    bool hasSeparateCurrent;
};
const unsigned kMaxD3D10TrackedSamplers = 1024;
D3D10TrackedSampler g_d3d10TrackedSamplers[kMaxD3D10TrackedSamplers];
unsigned g_d3d10TrackedSamplerCount = 0;
bool g_loggedD3D10SamplerRegistryFull = false;

/* Pointer -> registry index lookup (open addressing, 0 = empty, -1 = removed),
   so the per-bind sampler detours do not scan the whole registry. Holds the
   original and any rebuilt sampler of each tracked entry. */
const unsigned kD3D10SamplerHashSize = 4096;
int g_d3d10SamplerHash[kD3D10SamplerHashSize];

unsigned D3D10SamplerHashSlot(const void* p) {
    return (unsigned)((((size_t)p >> 4) * 2654435761u) >> 8) &
           (kD3D10SamplerHashSize - 1);
}

D3D10TrackedSampler* FindD3D10TrackedSampler(ID3D10Device* device,
                                             const void* sampler) {
    unsigned slot = D3D10SamplerHashSlot(sampler);
    for (unsigned probe = 0; probe < kD3D10SamplerHashSize; ++probe) {
        const int value = g_d3d10SamplerHash[slot];
        if (value == 0) {
            return NULL;
        }
        if (value > 0) {
            D3D10TrackedSampler& candidate =
                g_d3d10TrackedSamplers[value - 1];
            if (candidate.device == device &&
                ((const void*)candidate.original == sampler ||
                 (const void*)candidate.current == sampler)) {
                return &candidate;
            }
        }
        slot = (slot + 1) & (kD3D10SamplerHashSize - 1);
    }
    return NULL;
}

void InsertD3D10SamplerHash(const void* sampler, unsigned index) {
    unsigned slot = D3D10SamplerHashSlot(sampler);
    for (unsigned probe = 0; probe < kD3D10SamplerHashSize; ++probe) {
        if (g_d3d10SamplerHash[slot] <= 0) {
            g_d3d10SamplerHash[slot] = (int)index + 1;
            return;
        }
        slot = (slot + 1) & (kD3D10SamplerHashSize - 1);
    }
}

void RemoveD3D10SamplerHash(const void* sampler, unsigned index) {
    unsigned slot = D3D10SamplerHashSlot(sampler);
    for (unsigned probe = 0; probe < kD3D10SamplerHashSize; ++probe) {
        const int value = g_d3d10SamplerHash[slot];
        if (value == 0) {
            return;
        }
        if (value == (int)index + 1) {
            const D3D10TrackedSampler& t = g_d3d10TrackedSamplers[index];
            if ((const void*)t.original == sampler ||
                (const void*)t.current == sampler) {
                g_d3d10SamplerHash[slot] = -1;
                return;
            }
        }
        slot = (slot + 1) & (kD3D10SamplerHashSize - 1);
    }
}

float D3D10TargetSamplerBias(float baseBias, float visualBias) {
    float bias = baseBias + visualBias;
    if (bias < -4.0f) {
        bias = -4.0f;
    }
    if (bias > 4.0f) {
        bias = 4.0f;
    }
    return bias;
}

void BuildD3D10SamplerDesc(const D3D10_SAMPLER_DESC* base,
                           float visualBias,
                           D3D10_SAMPLER_DESC* out) {
    *out = *base;
    /* Anisotropic ceiling: only raise the game's MaxAnisotropy on samplers
       that already ask for anisotropic filtering; point/linear samplers and
       comparison samplers are left exactly as the game asked. This matches
       the D3D9 SetSamplerState behaviour. */
    const bool anisotropic =
        base->Filter == D3D10_FILTER_ANISOTROPIC ||
        base->Filter == D3D10_FILTER_COMPARISON_ANISOTROPIC;
    if (g_settings.enabled && g_settings.maxAnisotropy > 1 && anisotropic &&
        out->MaxAnisotropy < g_settings.maxAnisotropy) {
        static bool reportedAniso = false;
        static unsigned raisedAniso = 0;
        if (!reportedAniso) {
            reportedAniso = true;
            Log(EE_LEVEL_INFO, "display: D3D10 first anisotropic sampler: the "
                "game requested %ux, the ceiling is %ux",
                base->MaxAnisotropy, g_settings.maxAnisotropy);
        }
        if (raisedAniso < 6) {
            ++raisedAniso;
            Log(EE_LEVEL_INFO, "display: D3D10 MaxAnisotropy %u -> %u",
                base->MaxAnisotropy, g_settings.maxAnisotropy);
        }
        out->MaxAnisotropy = g_settings.maxAnisotropy;
    }
    /* Global texture LOD bias from the Visuals tab (negative = sharper). */
    const float bias = D3D10TargetSamplerBias(base->MipLODBias, visualBias);
    if (bias != out->MipLODBias) {
        static bool loggedBias = false;
        if (!loggedBias) {
            loggedBias = true;
            Log(EE_LEVEL_INFO, "display: D3D10 scene LOD bias %.2f "
                "applied (sampler MipLODBias %.2f -> %.2f)",
                visualBias, base->MipLODBias, bias);
        }
        out->MipLODBias = bias;
    }
}

void RegisterD3D10Sampler(ID3D10Device* device, ID3D10SamplerState* sampler,
                          const D3D10_SAMPLER_DESC* baseDesc,
                          float appliedBias) {
    if (!device || !sampler || !baseDesc) {
        return;
    }
    if (FindD3D10TrackedSampler(device, sampler)) {
        return;
    }
    if (g_d3d10TrackedSamplerCount >= kMaxD3D10TrackedSamplers) {
        if (!g_loggedD3D10SamplerRegistryFull) {
            g_loggedD3D10SamplerRegistryFull = true;
            Log(EE_LEVEL_WARN, "display: D3D10 sampler registry full (%u); "
                "later live MipBias changes will not reach new samplers",
                kMaxD3D10TrackedSamplers);
        }
        return;
    }
    const unsigned newIndex = g_d3d10TrackedSamplerCount;
    D3D10TrackedSampler& entry =
        g_d3d10TrackedSamplers[g_d3d10TrackedSamplerCount++];
    ZeroMemory(&entry, sizeof(entry));
    entry.device = device;
    entry.original = sampler;
    entry.current = sampler;
    entry.baseDesc = *baseDesc;
    entry.appliedBias = appliedBias;
    entry.hasSeparateCurrent = false;
    sampler->AddRef(); /* registry keeps the original valid for later rebuilds */
    InsertD3D10SamplerHash(sampler, newIndex);
}

ID3D10SamplerState* ResolveD3D10Sampler(ID3D10Device* device,
                                        D3D10DeviceEntry* devEntry,
                                        ID3D10SamplerState* sampler,
                                        bool* rebuilt) {
    if (rebuilt) {
        *rebuilt = false;
    }
    if (!device || !sampler) {
        return sampler;
    }
    D3D10TrackedSampler* tracked = FindD3D10TrackedSampler(device, sampler);
    if (!tracked) {
        return sampler;
    }
    const float desiredBias = g_visuals.mipBias;
    if (fabsf(tracked->appliedBias - desiredBias) < 0.0001f) {
        return tracked->current ? tracked->current : sampler;
    }
    CreateSamplerState10Fn real = (devEntry && devEntry->createSamplerState)
        ? devEntry->createSamplerState : g_realD3D10CreateSamplerState;
    if (!real) {
        return tracked->current ? tracked->current : sampler;
    }
    D3D10_SAMPLER_DESC desc;
    BuildD3D10SamplerDesc(&tracked->baseDesc, desiredBias, &desc);
    ID3D10SamplerState* fresh = NULL;
    if (FAILED(real(device, &desc, &fresh)) || !fresh) {
        return tracked->current ? tracked->current : sampler;
    }
    const unsigned trackedIndex = (unsigned)(tracked - g_d3d10TrackedSamplers);
    if (tracked->hasSeparateCurrent && tracked->current) {
        RemoveD3D10SamplerHash(tracked->current, trackedIndex);
        tracked->current->Release();
    }
    tracked->current = fresh;
    InsertD3D10SamplerHash(fresh, trackedIndex);
    tracked->hasSeparateCurrent = true;
    tracked->appliedBias = desiredBias;
    if (rebuilt) {
        *rebuilt = true;
    }
    return fresh;
}

void STDMETHODCALLTYPE D3D10PSSetSamplersDetour(
    ID3D10Device* device, UINT startSlot, UINT numSamplers,
    ID3D10SamplerState* const* samplers) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    PSSetSamplers10Fn real = (entry && entry->psSetSamplers)
        ? entry->psSetSamplers : g_realD3D10PSSetSamplers;
    if (!real) {
        return;
    }
    if (!samplers || numSamplers == 0 ||
        numSamplers > D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT ||
        startSlot >= D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT ||
        startSlot + numSamplers > D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT) {
        real(device, startSlot, numSamplers, samplers);
        return;
    }
    ID3D10SamplerState* local[D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT];
    bool changed = false;
    for (UINT i = 0; i < numSamplers; ++i) {
        local[i] = ResolveD3D10Sampler(device, entry, samplers[i], NULL);
        if (local[i] != samplers[i]) {
            changed = true;
        }
    }
    if (entry) {
        for (UINT i = 0; i < numSamplers; ++i) {
            SetD3D10EngineSampler(entry, startSlot + i, local[i]);
        }
        if (IsD3D10ShadowCmpShader(entry->currentPixelShader) &&
            startSlot <= 1 && startSlot + numSamplers > 1) {
            ID3D10SamplerState* cmp = EnsureD3D10ShadowCmpSampler(entry);
            if (cmp) {
                local[1 - startSlot] = cmp;
                changed = true;
                entry->psShadowSamplerBound = true;
            }
        }
    }
    real(device, startSlot, numSamplers, changed ? local : samplers);
}

void STDMETHODCALLTYPE D3D10VSSetSamplersDetour(
    ID3D10Device* device, UINT startSlot, UINT numSamplers,
    ID3D10SamplerState* const* samplers) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    VSSetSamplers10Fn real = (entry && entry->vsSetSamplers)
        ? entry->vsSetSamplers : g_realD3D10VSSetSamplers;
    if (!real) {
        return;
    }
    if (!samplers || numSamplers == 0 ||
        numSamplers > D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT) {
        real(device, startSlot, numSamplers, samplers);
        return;
    }
    ID3D10SamplerState* local[D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT];
    bool changed = false;
    for (UINT i = 0; i < numSamplers; ++i) {
        local[i] = ResolveD3D10Sampler(device, entry, samplers[i], NULL);
        if (local[i] != samplers[i]) {
            changed = true;
        }
    }
    real(device, startSlot, numSamplers, changed ? local : samplers);
}

void STDMETHODCALLTYPE D3D10GSSetSamplersDetour(
    ID3D10Device* device, UINT startSlot, UINT numSamplers,
    ID3D10SamplerState* const* samplers) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    GSSetSamplers10Fn real = (entry && entry->gsSetSamplers)
        ? entry->gsSetSamplers : g_realD3D10GSSetSamplers;
    if (!real) {
        return;
    }
    if (!samplers || numSamplers == 0 ||
        numSamplers > D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT) {
        real(device, startSlot, numSamplers, samplers);
        return;
    }
    ID3D10SamplerState* local[D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT];
    bool changed = false;
    for (UINT i = 0; i < numSamplers; ++i) {
        local[i] = ResolveD3D10Sampler(device, entry, samplers[i], NULL);
        if (local[i] != samplers[i]) {
            changed = true;
        }
    }
    real(device, startSlot, numSamplers, changed ? local : samplers);
}

void RebindD3D10SamplerStage(D3D10DeviceEntry* entry, bool pixelStage,
                             bool vertexStage, bool geometryStage) {
    if (!entry || !entry->device) {
        return;
    }
    ID3D10Device* device = entry->device;
    ID3D10SamplerState* bound[D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT];
    if (pixelStage) {
        ZeroMemory(bound, sizeof(bound));
        device->PSGetSamplers(0, D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT, bound);
        ID3D10SamplerState* gotPS[D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT];
        memcpy(gotPS, bound, sizeof(gotPS));
        for (UINT i = 0; i < D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT; ++i) {
            if (bound[i]) {
                bound[i] = ResolveD3D10Sampler(device, entry, bound[i], NULL);
            }
        }
        PSSetSamplers10Fn real = entry->psSetSamplers
            ? entry->psSetSamplers : g_realD3D10PSSetSamplers;
        if (real) {
            real(device, 0, D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT, bound);
        }
        for (UINT i = 0; i < D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT; ++i) {
            if (gotPS[i]) gotPS[i]->Release();   /* Get*Samplers added a ref */
        }
    }
    if (vertexStage) {
        ZeroMemory(bound, sizeof(bound));
        device->VSGetSamplers(0, D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT, bound);
        ID3D10SamplerState* gotVS[D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT];
        memcpy(gotVS, bound, sizeof(gotVS));
        for (UINT i = 0; i < D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT; ++i) {
            if (bound[i]) {
                bound[i] = ResolveD3D10Sampler(device, entry, bound[i], NULL);
            }
        }
        VSSetSamplers10Fn real = entry->vsSetSamplers
            ? entry->vsSetSamplers : g_realD3D10VSSetSamplers;
        if (real) {
            real(device, 0, D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT, bound);
        }
        for (UINT i = 0; i < D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT; ++i) {
            if (gotVS[i]) gotVS[i]->Release();
        }
    }
    if (geometryStage) {
        ZeroMemory(bound, sizeof(bound));
        device->GSGetSamplers(0, D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT, bound);
        ID3D10SamplerState* gotGS[D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT];
        memcpy(gotGS, bound, sizeof(gotGS));
        for (UINT i = 0; i < D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT; ++i) {
            if (bound[i]) {
                bound[i] = ResolveD3D10Sampler(device, entry, bound[i], NULL);
            }
        }
        GSSetSamplers10Fn real = entry->gsSetSamplers
            ? entry->gsSetSamplers : g_realD3D10GSSetSamplers;
        if (real) {
            real(device, 0, D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT, bound);
        }
        for (UINT i = 0; i < D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT; ++i) {
            if (gotGS[i]) gotGS[i]->Release();
        }
    }
}

void UpdateD3D10LiveMipBias() {
    unsigned rebuilt = 0;
    bool anyDevice = false;
    for (int d = 0; d < g_d3d10DeviceCount; ++d) {
        D3D10DeviceEntry* devEntry = &g_d3d10Devices[d];
        if (!devEntry->device) {
            continue;
        }
        unsigned deviceRebuilt = 0;
        for (unsigned i = 0; i < g_d3d10TrackedSamplerCount; ++i) {
            D3D10TrackedSampler& tracked = g_d3d10TrackedSamplers[i];
            if (tracked.device != devEntry->device) {
                continue;
            }
            bool made = false;
            ResolveD3D10Sampler(devEntry->device, devEntry, tracked.original,
                                &made);
            if (made) {
                ++deviceRebuilt;
            }
        }
        if (deviceRebuilt > 0) {
            anyDevice = true;
            rebuilt += deviceRebuilt;
            RebindD3D10SamplerStage(devEntry, true, false, false);
            RebindD3D10SamplerStage(devEntry, false, true, false);
            RebindD3D10SamplerStage(devEntry, false, false, true);
        }
    }
    if (anyDevice && rebuilt > 0) {
        Log(EE_LEVEL_INFO, "display: D3D10 live MipBias %.2f applied to %u "
            "sampler%s (no restart needed)", g_visuals.mipBias, rebuilt,
            rebuilt == 1 ? "" : "s");
    }
}

HRESULT STDMETHODCALLTYPE D3D10CreateSamplerStateDetour(
    ID3D10Device* device, const D3D10_SAMPLER_DESC* desc,
    ID3D10SamplerState** samplerState) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    CreateSamplerState10Fn real = (entry && entry->createSamplerState)
        ? entry->createSamplerState : g_realD3D10CreateSamplerState;
    if (!real || !desc) {
        return real ? real(device, desc, samplerState) : E_FAIL;
    }
    D3D10_SAMPLER_DESC adjusted;
    BuildD3D10SamplerDesc(desc, g_visuals.mipBias, &adjusted);
    const bool changed =
        adjusted.MaxAnisotropy != desc->MaxAnisotropy ||
        adjusted.MipLODBias != desc->MipLODBias;
    const HRESULT hr = real(device, changed ? &adjusted : desc, samplerState);
    if (SUCCEEDED(hr) && samplerState && *samplerState) {
        RegisterD3D10Sampler(device, *samplerState, desc, g_visuals.mipBias);
    }
    return hr;
}

/* The stock D3D10 renderer creates its backbuffer render-target view with a
   hardcoded R8G8B8A8_UNORM descriptor. With a 10-bit swap chain
   (TenBitOutput=1, R10G10B10A2_UNORM) D3D10 requires the view format to match
   the resource, so rewrite just that view to the backbuffer's own format. */
HRESULT STDMETHODCALLTYPE D3D10CreateRenderTargetViewDetour(
    ID3D10Device* device, ID3D10Resource* resource,
    const D3D10_RENDER_TARGET_VIEW_DESC* desc,
    ID3D10RenderTargetView** view) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    CreateRenderTargetView10Fn real = (entry && entry->createRenderTargetView)
        ? entry->createRenderTargetView : g_realD3D10CreateRenderTargetView;
    if (!real) {
        return E_FAIL;
    }
    D3D10_RENDER_TARGET_VIEW_DESC adjusted;
    const D3D10_RENDER_TARGET_VIEW_DESC* use = desc;
    if (g_tenBitActive && resource && desc &&
        desc->Format == DXGI_FORMAT_R8G8B8A8_UNORM) {
        ID3D10Texture2D* texture = NULL;
        if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D10Texture2D),
                                               (void**)&texture)) && texture) {
            D3D10_TEXTURE2D_DESC textureDesc;
            texture->GetDesc(&textureDesc);
            texture->Release();
            if (textureDesc.Format == DXGI_FORMAT_R10G10B10A2_UNORM) {
                adjusted = *desc;
                adjusted.Format = textureDesc.Format;
                use = &adjusted;
                static bool logged = false;
                if (!logged) {
                    logged = true;
                    Log(EE_LEVEL_INFO, "display: TenBitOutput: D3D10 backbuffer "
                        "RTV view format 28 -> %u (matches the 10-bit "
                        "backbuffer resource)", (unsigned)textureDesc.Format);
                }
            }
        }
    }
    return real(device, resource, use, view);
}

void STDMETHODCALLTYPE D3D10UpdateSubresourceDetour(
    ID3D10Device* device, ID3D10Resource* dst, UINT dstSubresource,
    const D3D10_BOX* box, const void* srcData, UINT srcRowPitch,
    UINT srcDepthPitch) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    UpdateSubresource10Fn real = (entry && entry->updateSubresource)
        ? entry->updateSubresource : g_realD3D10UpdateSubresource;
    if (real) {
        real(device, dst, dstSubresource, box, srcData, srcRowPitch,
             srcDepthPitch);
    }
    if (dst && srcData && g_menuCbShadow.valid &&
        (const void*)dst == (const void*)g_menuCbShadow.buffer) {
        memcpy(g_menuCbShadow.data, srcData, g_menuCbShadow.bytes);
    }
}

#include "d3d10_visuals.inc"

/* The D3D10 device vtable is hooked instead of the method code: under DXVK
   + ReShade the device object is ReShade's wrapper, whose vtable entries are
   ReShade's thunks in ReShade32.dll. The slots are written directly so the
   hook chains in front of the wrapper (or the native D3D10 runtime) and calls
   the previous entry as the real method. The game also creates and releases a
   probe device first, so only the vtable of each valid device is patched. */
void* g_d3d10PrevOMSetRenderTargets = NULL;
void* g_d3d10PrevOMSetBlendState = NULL;
void* g_d3d10PrevOMSetDepthStencilState = NULL;
void* g_d3d10PrevUpdateSubresource = NULL;
void* g_d3d10PrevDrawIndexed = NULL;
void* g_d3d10PrevDraw = NULL;
void* g_d3d10PrevDrawIndexedInstanced = NULL;
void* g_d3d10PrevDrawInstanced = NULL;
void* g_d3d10PrevCheckMsaa = NULL;
void* g_d3d10PrevCreateSamplerState = NULL;
void* g_d3d10PrevCreateRenderTargetView = NULL;
void* g_d3d10PrevCreateVertexShader = NULL;
void* g_d3d10PrevCreateGeometryShader = NULL;
void* g_d3d10PrevCreatePixelShader = NULL;
void* g_d3d10PrevPSSetShader = NULL;
void* g_d3d10PrevPSSetSamplers = NULL;
void* g_d3d10PrevVSSetSamplers = NULL;
void* g_d3d10PrevGSSetSamplers = NULL;

void ApplyD3D10DeviceVtableHooks(D3D10DeviceEntry* entry) {
    if (!entry || !entry->device) {
        return;
    }
    void** vtable = *(void***)entry->device;
    if (!vtable) {
        return;
    }
    struct SlotHook {
        int slot;
        void* detour;
        void** previous;
        void** stored;
    };
    SlotHook hooks[] = {
        { kVtable10OMSetRenderTargets, (void*)&D3D10OMSetRenderTargetsDetour,
          &g_d3d10PrevOMSetRenderTargets,
          (void**)&entry->omSetRenderTargets },
        { kVtable10OMSetBlendState, (void*)&D3D10OMSetBlendStateDetour,
          &g_d3d10PrevOMSetBlendState,
          (void**)&entry->omSetBlendState },
        { kVtable10OMSetDepthStencilState,
          (void*)&D3D10OMSetDepthStencilStateDetour,
          &g_d3d10PrevOMSetDepthStencilState,
          (void**)&entry->omSetDepthStencilState },
        { kVtable10UpdateSubresource,
          (void*)&D3D10UpdateSubresourceDetour,
          &g_d3d10PrevUpdateSubresource,
          (void**)&entry->updateSubresource },
        { kVtable10DrawIndexed, (void*)&D3D10DrawIndexedDetour,
          &g_d3d10PrevDrawIndexed, (void**)&entry->drawIndexed },
        { kVtable10Draw, (void*)&D3D10DrawDetour,
          &g_d3d10PrevDraw, (void**)&entry->draw },
        { kVtable10DrawIndexedInstanced,
          (void*)&D3D10DrawIndexedInstancedDetour,
          &g_d3d10PrevDrawIndexedInstanced,
          (void**)&entry->drawIndexedInstanced },
        { kVtable10DrawInstanced, (void*)&D3D10DrawInstancedDetour,
          &g_d3d10PrevDrawInstanced, (void**)&entry->drawInstanced },
        { kVtable10CheckMultisampleQualityLevels,
          (void*)&D3D10CheckMultisampleQualityLevelsDetour,
          &g_d3d10PrevCheckMsaa, (void**)&entry->checkMsaa },
        { kVtable10CreateSamplerState,
          (void*)&D3D10CreateSamplerStateDetour,
          &g_d3d10PrevCreateSamplerState,
          (void**)&entry->createSamplerState },
        { kVtable10CreateRenderTargetView,
          (void*)&D3D10CreateRenderTargetViewDetour,
          &g_d3d10PrevCreateRenderTargetView,
          (void**)&entry->createRenderTargetView },
        { kVtable10CreateVertexShader,
          (void*)&D3D10CreateVertexShaderDetour,
          &g_d3d10PrevCreateVertexShader,
          (void**)&entry->createVertexShader },
        { kVtable10CreateGeometryShader,
          (void*)&D3D10CreateGeometryShaderDetour,
          &g_d3d10PrevCreateGeometryShader,
          (void**)&entry->createGeometryShader },
        { kVtable10CreatePixelShader,
          (void*)&D3D10CreatePixelShaderDetour,
          &g_d3d10PrevCreatePixelShader,
          (void**)&entry->createPixelShader },
        { kVtable10PSSetShader,
          (void*)&D3D10PSSetShaderDetour,
          &g_d3d10PrevPSSetShader,
          (void**)&entry->psSetShader },
        { kVtable10PSSetSamplers,
          (void*)&D3D10PSSetSamplersDetour,
          &g_d3d10PrevPSSetSamplers,
          (void**)&entry->psSetSamplers },
        { kVtable10VSSetSamplers,
          (void*)&D3D10VSSetSamplersDetour,
          &g_d3d10PrevVSSetSamplers,
          (void**)&entry->vsSetSamplers },
        { kVtable10GSSetSamplers,
          (void*)&D3D10GSSetSamplersDetour,
          &g_d3d10PrevGSSetSamplers,
          (void**)&entry->gsSetSamplers },
    };
    for (unsigned i = 0; i < sizeof(hooks) / sizeof(hooks[0]); ++i) {
        void* current = vtable[hooks[i].slot];
        if (current != hooks[i].detour) {
            *hooks[i].previous = current;
            hook::Write<uintptr_t>((uintptr_t)&vtable[hooks[i].slot],
                                   (uintptr_t)hooks[i].detour);
        }
        *hooks[i].stored = *hooks[i].previous;
    }
    if (g_d3d10PrevOMSetRenderTargets) {
        g_realD3D10OMSetRenderTargets = entry->omSetRenderTargets;
    }
    if (g_d3d10PrevOMSetBlendState) {
        g_realD3D10OMSetBlendState = entry->omSetBlendState;
    }
    if (g_d3d10PrevOMSetDepthStencilState) {
        g_realD3D10OMSetDepthStencilState = entry->omSetDepthStencilState;
    }
    if (g_d3d10PrevUpdateSubresource) {
        g_realD3D10UpdateSubresource = entry->updateSubresource;
    }
    if (g_d3d10PrevDrawIndexed) {
        g_realD3D10DrawIndexed = entry->drawIndexed;
    }
    if (g_d3d10PrevDraw) {
        g_realD3D10Draw = entry->draw;
    }
    if (g_d3d10PrevDrawIndexedInstanced) {
        g_realD3D10DrawIndexedInstanced = entry->drawIndexedInstanced;
    }
    if (g_d3d10PrevDrawInstanced) {
        g_realD3D10DrawInstanced = entry->drawInstanced;
    }
    if (g_d3d10PrevCheckMsaa) {
        g_realD3D10CheckMsaa = entry->checkMsaa;
    }
    if (g_d3d10PrevCreateSamplerState) {
        g_realD3D10CreateSamplerState = entry->createSamplerState;
    }
    if (g_d3d10PrevCreateRenderTargetView) {
        g_realD3D10CreateRenderTargetView = entry->createRenderTargetView;
    }
    if (g_d3d10PrevCreateVertexShader) {
        g_realD3D10CreateVertexShader = entry->createVertexShader;
    }
    if (g_d3d10PrevCreateGeometryShader) {
        g_realD3D10CreateGeometryShader = entry->createGeometryShader;
    }
    if (g_d3d10PrevCreatePixelShader) {
        g_realD3D10CreatePixelShader = entry->createPixelShader;
    }
    if (g_d3d10PrevPSSetShader) {
        g_realD3D10PSSetShader = entry->psSetShader;
    }
    if (g_d3d10PrevPSSetSamplers) {
        g_realD3D10PSSetSamplers = entry->psSetSamplers;
    }
    if (g_d3d10PrevVSSetSamplers) {
        g_realD3D10VSSetSamplers = entry->vsSetSamplers;
    }
    if (g_d3d10PrevGSSetSamplers) {
        g_realD3D10GSSetSamplers = entry->gsSetSamplers;
    }
}

void HookD3D10Device(ID3D10Device* device) {
    if (!device) {
        return;
    }
    D3D10DeviceEntry* entry = AddD3D10Device(device);
    if (!entry) {
        return;
    }
    ApplyD3D10DeviceVtableHooks(entry);
}

HRESULT WINAPI D3D10CreateDeviceDetour(IDXGIAdapter* adapter,
                                       D3D10_DRIVER_TYPE driverType,
                                       HMODULE software, UINT flags,
                                       UINT sdkVersion, ID3D10Device** device) {
    const HRESULT result = g_realD3D10CreateDevice(adapter, driverType, software,
                                                    flags, sdkVersion, device);
    if (SUCCEEDED(result) && device && *device) {
        HookD3D10Device(*device);
    }
    return result;
}

HRESULT WINAPI CreateDXGIFactory10Detour(REFIID riid, void** factory) {
    const HRESULT result = g_realD3D10CreateFactory(riid, factory);
    if (SUCCEEDED(result) && factory && *factory) {
        IDXGIFactory* dxgiFactory = (IDXGIFactory*)*factory;
        void** vtable = *(void***)dxgiFactory;
        if (vtable[kVtable10CreateSwapChain] !=
            (void*)&D3D10CreateSwapChainDetour) {
            void* previous = hook::PatchVtable(
                vtable, kVtable10CreateSwapChain,
                (void*)&D3D10CreateSwapChainDetour);
            if (previous) {
                g_realD3D10CreateSwapChain = (CreateSwapChain10Fn)previous;
            }
        }
        ValidateD3D10FullscreenMode(dxgiFactory);
    }
    return result;
}

bool CommandLineMentionsD3D10() {
    const char* commandLine = GetCommandLineA();
    if (!commandLine) {
        return false;
    }
    for (const char* p = commandLine; *p; ++p) {
        if (_strnicmp(p, "d3d10", 5) == 0) {
            return true;
        }
    }
    return false;
}

bool WantsD3D10Renderer() {
    if (CommandLineMentionsD3D10()) {
        return true;
    }
    char path[MAX_PATH];
    std::vector<char> data;
    if (UserEngineIniPath(path, sizeof(path)) && ReadWholeFile(path, data) &&
        IsD3D10EnabledInText(data)) {
        return true;
    }
    return false;
}

void InstallD3D10HudFix() {
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    hook::PatchDelayIat(mainModule, "d3d10.dll", "D3D10CreateDevice",
                        (void*)&D3D10CreateDeviceDetour);
    HMODULE d3d10 = GetModuleHandleA("d3d10.dll");
    if (!d3d10) {
        d3d10 = LoadLibraryA("d3d10.dll");
    }
    g_realD3D10CreateDevice = (D3D10CreateDeviceFn)(d3d10
        ? GetProcAddress(d3d10, "D3D10CreateDevice") : NULL);
    hook::PatchDelayIat(mainModule, "dxgi.dll", "CreateDXGIFactory",
                        (void*)&CreateDXGIFactory10Detour);
    HMODULE dxgi = GetModuleHandleA("dxgi.dll");
    if (!dxgi) {
        dxgi = LoadLibraryA("dxgi.dll");
    }
    g_realD3D10CreateFactory = (CreateDXGIFactoryFn)(dxgi
        ? GetProcAddress(dxgi, "CreateDXGIFactory") : NULL);
    if (!g_realD3D10CreateDevice || !g_realD3D10CreateFactory) {
        Log(EE_LEVEL_WARN, "display: D3D10 HUD fix: could not resolve the D3D10 "
            "or DXGI entry points - the stock D3D10 HUD path is left untouched");
        return;
    }
    Log(EE_LEVEL_INFO, "display: D3D10 HUD fix armed (AllowD3D10 / -d3d10): "
        "HDR canvas and depth-tested UI/hologram passes redirected to an LDR "
        "overlay and composited after tonemap");
    LogD3D10MsaaCapOnce();
}
