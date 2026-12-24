/* ---------------------------------------------------------------------------
   Enslaved Enhanced - display
   ---------------------------------------------------------------------------
   Applies the resolution, the refresh rate and the swap interval the player
   asked for, once, before the game has a world to break.

   Why it is built this way
     - The game's own Display Options menu resizes the game *while a world is
       loaded*, which stops the terrain being drawn (F-026) and leaves the frame
       rate pinned to 144 fps (F-027...F-029). It is a game bug with no
       workaround inside the menu, and F-032 showed the damage comes from the
       game's own render targets, not from the Direct3D reset.
     - The menu's choice never survives a restart either, because the game does
       not read the resolution back out of its ini at startup (F-024).

   So the resolution is applied at CreateDevice instead: that call happens once,
   at startup, when there is no world to damage, and it is the same path the
   game itself uses when it starts at the desktop resolution.

   What the pin is actually for (F-032 - measured, and not what it was built for)
     Refusing a size change does not protect the world. The game resizes its own
     render targets on the menu's path whether or not Direct3D follows, so the
     picture becomes a shrunken view in the corner of an unchanged backbuffer
     while the terrain is lost anyway. What the pin does do is keep the
     resolution the player chose: the game asks for the desktop mode again on
     every level load, which would otherwise undo the setting one screen after
     startup. That is why it stays, and it must not be described as a fix for
     the menu in the ini or anywhere else.

   What the pin alone could not do (F-044)
     Pinning the swap chain is not the same as pinning the picture. The game
     draws through its own viewport objects, and its reset helper resizes those
     before it asks Direct3D, so the swap chain came back at the player's size
     while the viewport stayed at the size the menu picked: a small picture in
     the corner of a full-size backbuffer. The viewports are now moved back to
     the pinned size as well - at Reset when a request was overridden, and over
     the first frames after startup, which has no Reset at all.

   Where the settings live
     display.ini, next to this plugin (EnslavedEnhanced\plugins\display.ini).
     It is written with the defaults the first time the plugin runs.

   What it hooks
     - Direct3DCreate9 in the main module's import table, exactly like the
       diagnostic plugin, so no instruction of the game is ever touched.
     - IDirect3D9::CreateDevice (vtable slot 16) to set the mode at startup.
     - IDirect3DDevice9::Reset (vtable slot 16) to keep the mode.
     - IDirect3DDevice9::Present (vtable slot 17) to watch the first frames
       after startup, where there is no Reset to correct.

   Everything fails open. If a mode is not one the driver offers, or the ini
   cannot be read, the game's own value is used and the log says so. There is
   no code path in here that can leave the game unable to start.
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <shlobj.h>
#include <d3d9.h>
#include <d3d10.h>
#include <dxgi.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#include "core/hook.h"
#include "core/dxvk_interop.h"
#include "core/msaa_resolve.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;

/* ---- vtable slots ---------------------------------------------------------
   Counted from the Windows SDK's shared\d3d9.h. In IDirect3D9 the non-obvious
   one is CheckDeviceFormatConversion, which puts CreateDevice at 16.
   IDirect3DDevice9 : CreateAdditionalSwapChain 13, GetSwapChain 14,
                      GetNumberOfSwapChains 15, **Reset 16**, **Present 17**,
                      GetSamplerState 68, **SetSamplerState 69** */
const int kVtableCreateDevice    = 16;
const int kVtableReset           = 16;
const int kVtablePresent         = 17;
const int kVtableSetSamplerState = 69;
/* Verified against Windows Kits 10.0.26100.0 shared\d3d9.h: SetFVF 89,
   GetFVF 90, SetIndices 104, GetIndices 105, CreatePixelShader 106.
   (90/105 hooked GetFVF/GetIndices - the original reason the shader probe
   never logged anything.) */
const int kVtableCreatePixelShader = 106;
const int kVtableSetPixelShader = 107;
const int kVtableSetPixelShaderConstantF = 109;
const int kVtableSetRenderTarget      = 37;
const int kVtableGetRenderTarget      = 38;
const int kVtableSetDepthStencil      = 39;
const int kVtableGetDepthStencil      = 40;
const int kVtableSetTexture           = 65;

typedef IDirect3D9* (WINAPI *Direct3DCreate9Fn)(UINT sdkVersion);
typedef HRESULT (STDMETHODCALLTYPE *CreateDeviceFn)(IDirect3D9*, UINT, D3DDEVTYPE,
                                                     HWND, DWORD,
                                                     D3DPRESENT_PARAMETERS*,
                                                     IDirect3DDevice9**);
typedef HRESULT (STDMETHODCALLTYPE *ResetFn)(IDirect3DDevice9*,
                                             D3DPRESENT_PARAMETERS*);
typedef HRESULT (STDMETHODCALLTYPE *PresentFn)(IDirect3DDevice9*, const RECT*,
                                               const RECT*, HWND,
                                               const RGNDATA*);
typedef HRESULT (STDMETHODCALLTYPE *SetSamplerStateFn)(
    IDirect3DDevice9*, DWORD, D3DSAMPLERSTATETYPE, DWORD);
typedef HRESULT (STDMETHODCALLTYPE *CreatePixelShaderFn)(
    IDirect3DDevice9*, const DWORD*, IDirect3DPixelShader9**);
typedef HRESULT (STDMETHODCALLTYPE *SetRenderTargetFn)(
    IDirect3DDevice9*, DWORD, IDirect3DSurface9*);
typedef HRESULT (STDMETHODCALLTYPE *GetRenderTargetFn)(
    IDirect3DDevice9*, DWORD, IDirect3DSurface9**);
typedef HRESULT (STDMETHODCALLTYPE *SetDepthStencilFn)(
    IDirect3DDevice9*, IDirect3DSurface9*);
typedef HRESULT (STDMETHODCALLTYPE *GetDepthStencilFn)(
    IDirect3DDevice9*, IDirect3DSurface9**);
typedef HRESULT (STDMETHODCALLTYPE *SetTextureFn)(
    IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9*);
Direct3DCreate9Fn g_realDirect3DCreate9 = NULL;
CreateDeviceFn    g_realCreateDevice = NULL;
ResetFn           g_realReset = NULL;
PresentFn         g_realPresent = NULL;
SetSamplerStateFn g_realSetSamplerState = NULL;
CreatePixelShaderFn  g_realCreatePixelShader = NULL;
SetRenderTargetFn     g_realSetRenderTarget = NULL;
GetRenderTargetFn     g_realGetRenderTarget = NULL;
SetDepthStencilFn     g_realSetDepthStencil = NULL;
GetDepthStencilFn     g_realGetDepthStencil = NULL;
SetTextureFn          g_realSetTexture = NULL;


typedef HRESULT (STDMETHODCALLTYPE *SetPixelShaderFn)(
    IDirect3DDevice9*, IDirect3DPixelShader9*);
typedef HRESULT (STDMETHODCALLTYPE *SetPixelShaderConstantFFn)(
    IDirect3DDevice9*, UINT, const float*, UINT);
SetPixelShaderFn          g_realSetPixelShader = NULL;
SetPixelShaderConstantFFn g_realSetPixelShaderConstantF = NULL;

typedef HRESULT (STDMETHODCALLTYPE *DrawPrimitiveFn)(
    IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE *DrawIndexedPrimitiveFn)(
    IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE *DrawPrimitiveUPFn)(
    IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
typedef HRESULT (STDMETHODCALLTYPE *DrawIndexedPrimitiveUPFn)(
    IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void*,
    D3DFORMAT, const void*, UINT);
DrawPrimitiveFn           g_realDrawPrimitive = NULL;
DrawIndexedPrimitiveFn    g_realDrawIndexedPrimitive = NULL;
DrawPrimitiveUPFn         g_realDrawPrimitiveUP = NULL;
DrawIndexedPrimitiveUPFn  g_realDrawIndexedPrimitiveUP = NULL;

struct Settings {
    bool     enabled;
    bool     autoResolution;         /* loader picks the monitor mode at boot */
    unsigned width;
    unsigned height;
    unsigned refreshHz;
    int      fullscreen;             /* -1 leave, 0 windowed, 1 fullscreen */
    bool     borderless;             /* windowed, no frame, monitor-sized */
    int      vsync;                  /* -1 leave, 0 immediate,    1 one      */
    bool     keepResolutionOnReset;
    bool     keepEngineSize;
    bool     borderlessFallback;     /* a fullscreen mode the display lacks
                                        becomes borderless at the render size */
    int      fovMode;                /* 0 leave alone, 1 Hor+ wider than 16:9 */
    float    baseFov;                /* the game's own horizontal FOV */
    int      fovStrength;            /* percent of the calculated widening */
    float    fovFixed;               /* > 0 forces this FOV in degrees */
    float    fovMax;                 /* ceiling for the Hor+ mapping */
    unsigned maxAnisotropy;          /* raise D3DSAMP_MAXANISOTROPY to this; 0/1 off */
    bool     waterReflectionUnlock;  /* raise the water reflection capture to every frame */
    unsigned waterReflectionResolution; /* square size of the reflection target; 256 = stock */
    bool     tenBitOutput;           /* request a 10-bit SDR backbuffer (A2R10G10B10) */
    bool     foliageUncull;          /* keep foliage-family static meshes at all distances */
    bool     massiveLodHighDetail;   /* keep Massive-LOD buildings in high detail at all distances */
    bool     d3d10HudFix;            /* redirect the D3D10 HDR canvas pass to an LDR overlay */
    unsigned msaa;                   /* force this many samples on the swap chain; 0 = game's choice */
    int      d3d10MaxMsaa;           /* cap D3D10 MSAA samples; 1 = off (default), 0 = engine stock */
};

/* The display defaults change nothing; the quality defaults are 16x
   anisotropic filtering, the every-frame water reflection, a 1024x1024 water
   reflection target, 10-bit SDR output, uncapped foliage draw distances and
   high-detail Massive-LOD buildings (MaxAnisotropy=0, WaterReflectionUnlock=0,
   WaterReflectionResolution=256, TenBitOutput=0, FoliageUncull=0 and
   MassiveLodHighDetail=0 turn them off / restore stock). */
Settings g_settings = { true, true, 0, 0, 0, -1, false, 0, true, true, true,
                        1, 65.0f, 100, 0.0f, 90.0f, 16, true, 1024, true, true,
                        true, true, 0, 1 };
bool g_tenBitActive = false; /* true only when the live backbuffer really is 10-bit */

/* ---- live visual settings (written by hudgui's Visuals tab) ---------------- */
struct VisualSettings {
    int tonemapEnabled;
    float tonemapStrength;
    float saturation;
    unsigned msaa;          /* offscreen world MSAA: 0 off, 2/4/8 samples */
    unsigned renderScale;   /* percent of total pixels; >100 = SSAA */
    int bloomEnabled;
    float bloomThreshold;
    float bloomKnee;
    float bloomKaris;
    float bloomStrength;
    float motionStrength;
    float motionDepth;
    int motionForceStatic;
    int motionDebug;
    float motionShutterAngle;
    float motionJitter;
    float motionMaxBlur;
    float shadowBias;       /* receiver-side constant shadow depth bias */
    float shadowSlopeBias;  /* receiver-side slope-scaled shadow bias */
    float shadowRadius;     /* D3D10 PCF disk radius in shadow-map texels */
    float mipBias;          /* negative texture LOD bias */
    float sharpen;          /* post-tonemap unsharp mask strength, 0..1 */
    int   modelLodBias;     /* -3 highest detail .. +3 lowest detail; 0 = stock */
    float specularAAStrength; /* D3D10 material Specular AA strength, 0..1 */
    float specularAAVariance; /* D3D10 material Specular AA variance scale */
    int   shadowDenoise;    /* D3D10 shadow-mask 3x3 denoise pass on/off */
    int   shadowPCSS;       /* D3D10 opt-in PCSS blocker search + adaptive PCF */
    float shadowPCSSScale;  /* penumbra texels per unit depth difference */
    float shadowPCSSMinRadius; /* minimum PCF disk radius (shadow-map texels) */
    float shadowPCSSMaxRadius; /* maximum PCF disk radius (shadow-map texels) */
    float shadowPCSSSearchRadius; /* blocker search radius (shadow-map texels) */
};
VisualSettings g_visuals = { 1, 0.5f, 1.05f, 0, 100, 1, 1.15f, 0.8f, 1.0f, 1.0f,
                             1.0f, 60.0f, 0, 0, 180.0f, 1.0f, 0.02f,
                             0.0f, 0.0f, 10.0f, 0.0f, 0.0f, 0, 0.5f, 64.0f, 1,
                             1, 1600.0f, 6.0f, 18.0f, 18.0f };
std::string g_visualsIniPath;
DWORD g_lastVisualsRead = 0;

/* Recorded by EEPluginInitialize; the RVAs below are relative to it. */
uintptr_t g_mainBase = 0;

/* Post-process shader handles whose constant c10 is ours. Declared here
   because ResetDetour clears the list; the helpers live with the replacement
   code further down. */
IDirect3DPixelShader9* g_postShaders[8] = { NULL };
unsigned g_postShaderCount = 0;
/* The DOF-off gameplay uber post (D468B043); the frontend/menu uses 76621975. */
IDirect3DPixelShader9* g_gameplayPostShader = NULL;
IDirect3DPixelShader9* g_menuPostShader = NULL;
IDirect3DPixelShader9* g_currentPixelShader = NULL;
void Log(int level, const char* format, ...);
/* Shadow-projection shaders that carry EE_ShadowParams (c200). */
IDirect3DPixelShader9* g_shadowShaders[32] = { NULL };
unsigned g_shadowShaderCount = 0;


/* Shadow mask denoise: after the sun projection pass draws, its target is
   copied, 3x3 blurred and written back into the same channels the pass wrote.
   This is the denoiser for the rotated PCF, exactly like the AO bilateral. */
IDirect3DPixelShader9* g_shadowBlurShader = NULL;
IDirect3DTexture9* g_shadowBlurSource = NULL;
IDirect3DSurface9* g_shadowBlurSourceSurface = NULL;
unsigned g_shadowBlurWidth = 0;
unsigned g_shadowBlurHeight = 0;
D3DFORMAT g_shadowBlurFormat = D3DFMT_UNKNOWN;
bool g_shadowBlurArmed = false;
bool g_inShadowBlur = false;
IDirect3DPixelShader9* g_worldShadowShader = NULL;
/* Bloom gather shaders that carry EE_BloomParams (c200). */
IDirect3DPixelShader9* g_bloomShaders[8] = { NULL };
unsigned g_bloomShaderCount = 0;
/* Motion-blur shaders that carry EE_MotionParams (c200). */
IDirect3DPixelShader9* g_motionShaders[8] = { NULL };
unsigned g_motionShaderCount = 0;

void ReleaseShadowBlurTextures();
void UpdateStaticModelLodBias(int oldBias, int newBias);

void ReadVisualsIni(bool force = false) {
    if (g_visualsIniPath.empty()) {
        return;
    }
    /* The 20 profile calls below open and parse the file each time; doing
       that four times a second inside Present was ~4 ms of frame-time spike
       per poll. Only re-read when the file actually changed. */
    static FILETIME cachedWrite = { 0, 0 };
    static DWORD cachedSize = 0;
    if (!force) {
        WIN32_FILE_ATTRIBUTE_DATA info;
        if (GetFileAttributesExA(g_visualsIniPath.c_str(),
                                 GetFileExInfoStandard, &info)) {
            if (cachedWrite.dwLowDateTime ==
                    info.ftLastWriteTime.dwLowDateTime &&
                cachedWrite.dwHighDateTime ==
                    info.ftLastWriteTime.dwHighDateTime &&
                cachedSize == info.nFileSizeLow) {
                return;
            }
            cachedWrite = info.ftLastWriteTime;
            cachedSize = info.nFileSizeLow;
        }
    }
    char buffer[64];
    g_visuals.tonemapEnabled =
        GetPrivateProfileIntA("Visuals", "TonemapEnabled", 1,
                              g_visualsIniPath.c_str());
    GetPrivateProfileStringA("Visuals", "TonemapStrength", "0.5", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.tonemapStrength = (float)atof(buffer);
    if (g_visuals.tonemapStrength < 0.0f) {
        g_visuals.tonemapStrength = 0.0f;
    }
    if (g_visuals.tonemapStrength > 1.0f) {
        g_visuals.tonemapStrength = 1.0f;
    }
    GetPrivateProfileStringA("Visuals", "Saturation", "1.05", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.saturation = (float)atof(buffer);
    if (g_visuals.saturation < 0.5f) {
        g_visuals.saturation = 0.5f;
    }
    if (g_visuals.saturation > 2.0f) {
        g_visuals.saturation = 2.0f;
    }
    g_visuals.msaa = (unsigned)GetPrivateProfileIntA(
        "Visuals", "MSAA", 0, g_visualsIniPath.c_str());
    if (g_visuals.msaa != 0 && g_visuals.msaa != 2 &&
        g_visuals.msaa != 4 && g_visuals.msaa != 8) {
        g_visuals.msaa = 0;
    }
    g_visuals.renderScale = (unsigned)GetPrivateProfileIntA(
        "Visuals", "Supersampling", 100, g_visualsIniPath.c_str());
    if (g_visuals.renderScale < 100) {
        g_visuals.renderScale = 100;
    }
    if (g_visuals.renderScale > 400) {
        g_visuals.renderScale = 400;
    }

    g_visuals.bloomEnabled =
        GetPrivateProfileIntA("Visuals", "Bloom", 1, g_visualsIniPath.c_str());
    GetPrivateProfileStringA("Visuals", "BloomThreshold", "1.15", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.bloomThreshold = (float)atof(buffer);
    if (g_visuals.bloomThreshold < 0.5f) {
        g_visuals.bloomThreshold = 0.5f;
    }
    if (g_visuals.bloomThreshold > 4.0f) {
        g_visuals.bloomThreshold = 4.0f;
    }
    GetPrivateProfileStringA("Visuals", "BloomKnee", "0.8", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.bloomKnee = (float)atof(buffer);
    if (g_visuals.bloomKnee < 0.05f) {
        g_visuals.bloomKnee = 0.05f;
    }
    if (g_visuals.bloomKnee > 3.0f) {
        g_visuals.bloomKnee = 3.0f;
    }
    GetPrivateProfileStringA("Visuals", "BloomKaris", "1.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.bloomKaris = (float)atof(buffer);
    if (g_visuals.bloomKaris < 0.0f) {
        g_visuals.bloomKaris = 0.0f;
    }
    if (g_visuals.bloomKaris > 1.0f) {
        g_visuals.bloomKaris = 1.0f;
    }
    GetPrivateProfileStringA("Visuals", "BloomStrength", "1.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.bloomStrength = (float)atof(buffer);
    if (g_visuals.bloomStrength < 0.0f) {
        g_visuals.bloomStrength = 0.0f;
    }
    if (g_visuals.bloomStrength > 2.0f) {
        g_visuals.bloomStrength = 2.0f;
    }

    GetPrivateProfileStringA("Visuals", "MotionBlurStrength", "1.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.motionStrength = (float)atof(buffer);
    if (g_visuals.motionStrength < 0.0f) {
        g_visuals.motionStrength = 0.0f;
    }
    if (g_visuals.motionStrength > 2.0f) {
        g_visuals.motionStrength = 2.0f;
    }
    GetPrivateProfileStringA("Visuals", "MotionBlurDepth", "60", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.motionDepth = (float)atof(buffer);
    if (g_visuals.motionDepth < 1.0f) {
        g_visuals.motionDepth = 1.0f;
    }
    if (g_visuals.motionDepth > 1000.0f) {
        g_visuals.motionDepth = 1000.0f;
    }
    g_visuals.motionForceStatic = GetPrivateProfileIntA(
        "Visuals", "MotionForceCamera", 0, g_visualsIniPath.c_str());
    g_visuals.motionDebug = GetPrivateProfileIntA(
        "Visuals", "MotionDebug", 0, g_visualsIniPath.c_str());
    GetPrivateProfileStringA("Visuals", "MotionShutterAngle", "180", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.motionShutterAngle = (float)atof(buffer);
    if (g_visuals.motionShutterAngle < 0.0f) {
        g_visuals.motionShutterAngle = 0.0f;
    }
    if (g_visuals.motionShutterAngle > 360.0f) {
        g_visuals.motionShutterAngle = 360.0f;
    }
    GetPrivateProfileStringA("Visuals", "MotionBlurJitter", "1.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.motionJitter = (float)atof(buffer);
    if (g_visuals.motionJitter < 0.0f) {
        g_visuals.motionJitter = 0.0f;
    }
    if (g_visuals.motionJitter > 1.0f) {
        g_visuals.motionJitter = 1.0f;
    }
    GetPrivateProfileStringA("Visuals", "MotionBlurMaxUV", "0.02", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.motionMaxBlur = (float)atof(buffer);
    if (g_visuals.motionMaxBlur < 0.001f) {
        g_visuals.motionMaxBlur = 0.001f;
    }
    if (g_visuals.motionMaxBlur > 0.1f) {
        g_visuals.motionMaxBlur = 0.1f;
    }
    GetPrivateProfileStringA("Visuals", "ShadowBias", "0.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.shadowBias = (float)atof(buffer);
    if (g_visuals.shadowBias < 0.0f) {
        g_visuals.shadowBias = 0.0f;
    }
    if (g_visuals.shadowBias > 0.2f) {
        g_visuals.shadowBias = 0.2f;
    }
    GetPrivateProfileStringA("Visuals", "ShadowSlopeBias", "0.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.shadowSlopeBias = (float)atof(buffer);
    if (g_visuals.shadowSlopeBias < 0.0f) {
        g_visuals.shadowSlopeBias = 0.0f;
    }
    if (g_visuals.shadowSlopeBias > 8.0f) {
        g_visuals.shadowSlopeBias = 8.0f;
    }
    /* D3D10 shadow PCF disk radius (hidden key, default 10.0 shadow-map texels).
       Matches the locked MonkeyEngine.ini ShadowFilterRadius=10 / the owner-
       approved D3D9 32-tap rotated PCF look. 0 falls back to the shader default. */
    GetPrivateProfileStringA("Visuals", "ShadowRadius", "10.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.shadowRadius = (float)atof(buffer);
    if (g_visuals.shadowRadius < 0.0f) {
        g_visuals.shadowRadius = 0.0f;
    }
    if (g_visuals.shadowRadius > 20.0f) {
        g_visuals.shadowRadius = 20.0f;
    }

    GetPrivateProfileStringA("Visuals", "MipBias", "0.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.mipBias = (float)atof(buffer);
    if (g_visuals.mipBias < -3.0f) {
        g_visuals.mipBias = -3.0f;
    }
    if (g_visuals.mipBias > 1.0f) {
        g_visuals.mipBias = 1.0f;
    }
    int newModelLodBias = GetPrivateProfileIntA(
        "Visuals", "ModelLodBias", 0, g_visualsIniPath.c_str());
    if (newModelLodBias < -3) {
        newModelLodBias = -3;
    }
    if (newModelLodBias > 3) {
        newModelLodBias = 3;
    }
    if (newModelLodBias != g_visuals.modelLodBias) {
        UpdateStaticModelLodBias(g_visuals.modelLodBias, newModelLodBias);
        g_visuals.modelLodBias = newModelLodBias;
    }
    GetPrivateProfileStringA("Visuals", "Sharpen", "0.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.sharpen = (float)atof(buffer);
    if (g_visuals.sharpen < 0.0f) {
        g_visuals.sharpen = 0.0f;
    }
    if (g_visuals.sharpen > 1.0f) {
        g_visuals.sharpen = 1.0f;
    }
    /* D3D10 Specular AA live material parameters (hidden keys, default 0.5/64). */
    GetPrivateProfileStringA("Visuals", "SpecularAAStrength", "0.5", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.specularAAStrength = (float)atof(buffer);
    if (g_visuals.specularAAStrength < 0.0f) {
        g_visuals.specularAAStrength = 0.0f;
    }
    if (g_visuals.specularAAStrength > 1.0f) {
        g_visuals.specularAAStrength = 1.0f;
    }
    GetPrivateProfileStringA("Visuals", "SpecularAAVariance", "64.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.specularAAVariance = (float)atof(buffer);
    if (g_visuals.specularAAVariance < 0.0f) {
        g_visuals.specularAAVariance = 0.0f;
    }
    if (g_visuals.specularAAVariance > 512.0f) {
        g_visuals.specularAAVariance = 512.0f;
    }
    /* Hidden A/B key: 0 turns the D3D10 shadow-mask denoise pass off. Read
       only; never written back. */
    g_visuals.shadowDenoise =
        GetPrivateProfileIntA("Visuals", "ShadowDenoise", 1,
                              g_visualsIniPath.c_str()) != 0;
    /* D3D10 PCSS (default on since F-272; defaults tuned on the Chapter 2
       Pigpot cutscene close-ups; F10 Visuals panel edits these keys live). */
    g_visuals.shadowPCSS =
        GetPrivateProfileIntA("Visuals", "ShadowPCSS", 1,
                              g_visualsIniPath.c_str()) != 0;
    GetPrivateProfileStringA("Visuals", "ShadowPCSSScale", "1600.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.shadowPCSSScale = (float)atof(buffer);
    if (g_visuals.shadowPCSSScale < 0.0f) {
        g_visuals.shadowPCSSScale = 0.0f;
    }
    if (g_visuals.shadowPCSSScale > 20000.0f) {
        g_visuals.shadowPCSSScale = 20000.0f;
    }
    GetPrivateProfileStringA("Visuals", "ShadowPCSSMinRadius", "6.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.shadowPCSSMinRadius = (float)atof(buffer);
    if (g_visuals.shadowPCSSMinRadius < 0.0f) {
        g_visuals.shadowPCSSMinRadius = 0.0f;
    }
    if (g_visuals.shadowPCSSMinRadius > 64.0f) {
        g_visuals.shadowPCSSMinRadius = 64.0f;
    }
    GetPrivateProfileStringA("Visuals", "ShadowPCSSMaxRadius", "18.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.shadowPCSSMaxRadius = (float)atof(buffer);
    if (g_visuals.shadowPCSSMaxRadius < 0.0f) {
        g_visuals.shadowPCSSMaxRadius = 0.0f;
    }
    if (g_visuals.shadowPCSSMaxRadius > 64.0f) {
        g_visuals.shadowPCSSMaxRadius = 64.0f;
    }
    GetPrivateProfileStringA("Visuals", "ShadowPCSSSearchRadius", "18.0",
                             buffer, sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.shadowPCSSSearchRadius = (float)atof(buffer);
    if (g_visuals.shadowPCSSSearchRadius < 1.0f) {
        g_visuals.shadowPCSSSearchRadius = 1.0f;
    }
    if (g_visuals.shadowPCSSSearchRadius > 64.0f) {
        g_visuals.shadowPCSSSearchRadius = 64.0f;
    }
}

/* Supersampled backbuffer size: window stays at the output size, the backbuffer
   is larger and Present downsamples it. renderScale is a percentage of total
   pixels, so the linear dimension scale is sqrt(renderScale / 100).
   Rounded to a multiple of 4. */
unsigned ScaledRenderWidth(unsigned width) {
    if (g_visuals.renderScale <= 100) {
        return width;
    }
    const float scale = sqrtf((float)g_visuals.renderScale / 100.0f);
    const unsigned scaled = (unsigned)((float)width * scale + 0.5f);
    return (scaled + 3) & ~3u;
}

unsigned ScaledRenderHeight(unsigned height) {
    if (g_visuals.renderScale <= 100) {
        return height;
    }
    const float scale = sqrtf((float)g_visuals.renderScale / 100.0f);
    const unsigned scaled = (unsigned)((float)height * scale + 0.5f);
    return (scaled + 3) & ~3u;
}

std::string g_iniPath;

/* The configured size after the adapter has been asked whether a fullscreen
   mode of that size exists. It is the same as Width/Height unless the request
   is above what the display offers, in which case it becomes a mode the driver
   really has (normally the desktop mode). A windowed chain is never clamped:
   rendering above the monitor size is a legitimate borderless choice, because
   Direct3D stretches the backbuffer to the window. */
unsigned g_effectiveWidth = 0;
unsigned g_effectiveHeight = 0;
bool g_fullscreenSizeChecked = false;

/* Set when the configured fullscreen size is not a mode the display has and
   BorderlessFallback is on: the chain is created windowed at the requested
   render size and the window covers the monitor, so a 4K render runs on a
   1080p/1440p panel with Direct3D stretching it. */
bool g_autoBorderless = false;

/* A windowed chain we own - either by request (Fullscreen=0) or because the
   fullscreen mode fell back to borderless. */
bool OwnsWindowedChain() {
    return g_settings.enabled &&
           (g_settings.fullscreen == 0 || g_autoBorderless);
}

/* Borderless styling applies to an explicit borderless request as well as the
   automatic fallback. */
bool WantsBorderless() {
    return g_settings.enabled &&
           (g_settings.borderless || g_autoBorderless);
}

/* The size the patch has decided the screen is. Recorded every time the game's
   display parameters are accepted; 0 means nothing has been decided yet and the
   detours change nothing. It is declared here because the fullscreen check
   corrects it before the first engine resize. */
unsigned g_activeWidth = 0;
unsigned g_activeHeight = 0;
/* The window/output size. When supersampling is on, g_activeWidth/Height is the
   larger backbuffer and these stay at the monitor size. */
unsigned g_outputWidth = 0;
unsigned g_outputHeight = 0;

unsigned WindowOutputWidth() {
    return g_outputWidth ? g_outputWidth : g_activeWidth;
}

unsigned WindowOutputHeight() {
    return g_outputHeight ? g_outputHeight : g_activeHeight;
}
/* Whether the swap chain the game last asked for is windowed. Borderless only
   applies to a windowed chain; the mode can change on Reset. */
bool g_activeWindowed = false;

/* The IDirect3D9 the game created. It is the only reliable way to ask the
   adapter which modes it offers, and it exists before the engine's first
   viewport resize (see Direct3DCreate9Detour). */
IDirect3D9* g_d3d9 = NULL;

/* ---- logging -------------------------------------------------------------- */
void Log(int level, const char* format, ...) {
    char buffer[1200];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, format, args);
    va_end(args);
    if (g_api && g_api->Log) {
        g_api->Log(level, buffer);
    }
}

const char* IntervalName(DWORD interval) {
    switch (interval) {
        case D3DPRESENT_INTERVAL_DEFAULT:   return "default";
        case D3DPRESENT_INTERVAL_ONE:       return "one (vsync)";
        case D3DPRESENT_INTERVAL_TWO:       return "two";
        case D3DPRESENT_INTERVAL_THREE:     return "three";
        case D3DPRESENT_INTERVAL_FOUR:      return "four";
        case D3DPRESENT_INTERVAL_IMMEDIATE: return "immediate (no vsync)";
        default:                            return "?";
    }
}

/* ---- Hor+ field of view ---------------------------------------------------
   The gameplay FOV is the float at [this+0x58], read through the property
   getter at RVA 0xA61550 (entry). The getter runs every frame.

   The game animates that field: gameplay sits around 65 degrees and cutscenes
   push it in and out for the cinematic framing. Pinning one value therefore
   kills the authored zooms (F-155). Instead every call does a live Hor+ map:

       fov(base) = 2 * atan( tan(base / 2) * aspect / (16/9) )

   `base` is whatever the game wrote for that moment, so a cutscene zoom of
   65 -> 30 becomes 81.4 -> 39.7 and keeps its relative framing. The value we
   return is written back for the camera's direct read; the last authored value
   is remembered so a repeat read (the field still holds our output) is not
   transformed a second time. At 16:9 and narrower (including 16:10) the map is
   the identity: the authored horizontal FOV is kept and the taller 16:10 frame
   simply gains vertical view.
   --------------------------------------------------------------------------- */
typedef void (__fastcall *FovGetterFn)(void*, void*, void*, void*);

FovGetterFn g_realFovGetter = NULL;
float g_fovAspect = 0.0f;        /* 0 = leave the field alone */
float g_lastWrittenFov = 0.0f;   /* our previous output */
float g_lastAuthoredFov = 0.0f;  /* the game's value that produced it */

float HorPlusFov(float base, float aspect) {
    const float pi = 3.14159265358979f;
    const float sixteenNine = 16.0f / 9.0f;
    const float half = base * pi / 360.0f;   /* degrees -> half radians */
    return 2.0f * atanf(tanf(half) * aspect / sixteenNine) * 180.0f / pi;
}

void __fastcall FovGetterDetour(void* self, void* edx, void* arg1, void* arg2) {
    if (g_settings.enabled && g_settings.fovMode == 1 && self) {
        __try {
            float* field = (float*)((unsigned char*)self + 0x58);
            if (g_settings.fovFixed > 0.0f) {
                *field = g_settings.fovFixed;
            } else if (g_fovAspect > 0.0f) {
                const float current = *field;
                /* If the field still holds our own output the game has not
                   written a new value yet: reuse the authored one it came from
                   instead of transforming the output again. */
                const float base =
                    (g_lastAuthoredFov > 0.0f &&
                     fabsf(current - g_lastWrittenFov) < 0.01f)
                        ? g_lastAuthoredFov
                        : current;
                if (base > 0.5f) {
                    const float horPlus = HorPlusFov(base, g_fovAspect);
                    const float strength =
                        (float)g_settings.fovStrength / 100.0f;
                    float target = base + (horPlus - base) * strength;
                    if (target < 10.0f) {
                        target = 10.0f;
                    }
                    if (target > 170.0f) {
                        target = 170.0f;
                    }
                    /* The speed/boost effect pushes the authored FOV to about
                       90; a full Hor+ map there reaches ~107 and reads as a
                       fisheye. The ceiling keeps the authored 16:9 upper bound
                       as the widest the 21:9 view may get. */
                    if (target > g_settings.fovMax) {
                        target = g_settings.fovMax;
                    }
                    *field = target;
                    g_lastWrittenFov = target;
                    g_lastAuthoredFov = base;

                    static float loggedBase = -1.0f;
                    if (fabsf(base - loggedBase) > 2.0f) {
                        loggedBase = base;
                        Log(EE_LEVEL_INFO, "display: FOV base %.1f -> %.1f "
                            "(Hor+, aspect %.3f, %d%%)", base, target,
                            g_fovAspect, g_settings.fovStrength);
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    if (g_realFovGetter) {
        g_realFovGetter(self, edx, arg1, arg2);
    }
}

void UpdateFovState() {
    g_fovAspect = 0.0f;
    g_lastWrittenFov = 0.0f;
    g_lastAuthoredFov = 0.0f;
    if (!g_settings.enabled || g_settings.fovMode != 1) {
        return;
    }
    const unsigned w = g_activeWidth ? g_activeWidth : g_settings.width;
    const unsigned h = g_activeHeight ? g_activeHeight : g_settings.height;
    if (w == 0 || h == 0) {
        return;
    }
    const float aspect = (float)w / (float)h;
    /* 16:9 and narrower (16:10 included) is the authored presentation:
       identity map, so the authored horizontal FOV is kept and the taller
       frame gains vertical view. */
    if (aspect <= (16.0f / 9.0f) + 0.001f) {
        Log(EE_LEVEL_INFO, "display: field of view %ux%u (aspect %.4f) is 16:9 "
            "or narrower; the game's own FOV and cutscene zooms are untouched",
            w, h, aspect);
        return;
    }
    g_fovAspect = aspect;
    Log(EE_LEVEL_INFO, "display: field of view %ux%u (aspect %.4f): live Hor+ "
        "map, base %.1f -> %.2f, %d%%, ceiling %.1f", w, h, aspect,
        g_settings.baseFov, HorPlusFov(g_settings.baseFov, aspect),
        g_settings.fovStrength, g_settings.fovMax);
}

bool InstallFovHook(uintptr_t base) {
    if (!g_settings.enabled || g_settings.fovMode != 1) {
        Log(EE_LEVEL_INFO, "display: FovMode=0 - the game's own field of view is "
            "left alone");
        return true;
    }

    unsigned char* target = (unsigned char*)(base + 0x00A61550u);
    /* mov eax,[esp+4]; inc dword [eax+0x18] (7 bytes). */
    static const unsigned char expected[7] = {
        0x8B, 0x44, 0x24, 0x04, 0xFF, 0x40, 0x18
    };
    for (int i = 0; i < 7; ++i) {
        if (target[i] != expected[i]) {
            Log(EE_LEVEL_WARN, "display: %08X does not start like the FOV getter "
                "this was written against - the field of view is left alone",
                (unsigned)(uintptr_t)target);
            return false;
        }
    }

    void* trampoline = hook::InstallJmpHook(target, (void*)&FovGetterDetour, 7);
    if (!trampoline) {
        Log(EE_LEVEL_WARN, "display: could not hook the FOV getter - the field "
            "of view is left alone");
        return false;
    }
    g_realFovGetter = (FovGetterFn)trampoline;
    Log(EE_LEVEL_INFO, "display: FOV getter at %08X hooked (real %p); Hor+ on "
        "screens wider than 16:9, base %.1f", (unsigned)(uintptr_t)target,
        trampoline, g_settings.baseFov);
    return true;
}

/* ---- water reflection cadence and resolution (F-240, F-241) ----------------
   The planar water reflection is rendered by the game's SceneCaptureReflectActor
   into the rt_waterRef2 target (stock 256x256). USceneCaptureComponent::FrameRate
   (+0x64) is cached by the render-thread probe as TimeBetweenCaptures =
   1/FrameRate (+0x3C), built in USceneCaptureReflectComponent::
   CreateSceneCaptureProbe (RVA 0x005A11F0, vtable slot +0x160). The stock
   FrameRate is 40, so the 0.025 s gate quantises to every 4th frame (~30 Hz) at
   120 fps. Raising the component's FrameRate just before the probe is built
   makes the probe update every frame without touching the render-thread object.
   For resolution (F-241) the component's TextureTarget (+0x7c) is a
   UTextureRenderTarget2D (vtable RVA 0x01789640). Writing its SizeX/SizeY
   (+0xE8/+0xEC) and calling UTexture::UpdateResource (vtable slot 75, RVA
   0x00322840) rebuilds its render target resource at the new size on the game
   thread; the probe and materials keep pointing at the same UTexture object.
   The entry bytes are `push ebp; mov ebp,esp; and esp,-16` (6 position-
   independent bytes), so they can be moved into the trampoline. */
const uintptr_t kRvaCreateReflectProbe = 0x005A11F0;
const size_t    kCreateReflectProbeBytes = 6;
const uintptr_t kRvaTextureRenderTarget2dVtable = 0x01789640;
const uintptr_t kRvaTextureUpdateResource = 0x00322840;
const float     kWaterReflectionFrameRate = 1000.0f;

typedef void* (__fastcall *CreateReflectProbeFn)(void* self, void* unused);
typedef void (__fastcall *UpdateTextureResourceFn)(void* self, void* unused);
CreateReflectProbeFn g_realCreateReflectProbe = NULL;
void* g_textureRenderTarget2dVtable = NULL;
void* g_textureUpdateResource = NULL;

void* __fastcall CreateReflectProbeDetour(void* self, void* unused) {
    if (g_settings.enabled && self) {
        __try {
            if (g_settings.waterReflectionUnlock) {
                *(float*)((unsigned char*)self + 0x64) =
                    kWaterReflectionFrameRate;
            }
            if (g_settings.waterReflectionResolution != 256) {
                unsigned char* target =
                    *(unsigned char**)((unsigned char*)self + 0x7c);
                if (target && *(void**)target == g_textureRenderTarget2dVtable) {
                    unsigned char* vt = *(unsigned char**)target;
                    void* update = *(void**)(vt + 75 * 4);
                    if (update && update == g_textureUpdateResource) {
                        unsigned* sizeX = (unsigned*)(target + 0xe8);
                        unsigned* sizeY = (unsigned*)(target + 0xec);
                        const unsigned wanted =
                            g_settings.waterReflectionResolution;
                        if (*sizeX != wanted || *sizeY != wanted) {
                            const unsigned oldX = *sizeX;
                            const unsigned oldY = *sizeY;
                            *sizeX = wanted;
                            *sizeY = wanted;
                            ((UpdateTextureResourceFn)update)(target, NULL);
                            static unsigned loggedResizes = 0;
                            if (loggedResizes < 4) {
                                ++loggedResizes;
                                Log(EE_LEVEL_INFO, "display: water reflection "
                                    "target %ux%u -> %ux%u", oldX, oldY,
                                    wanted, wanted);
                            }
                        }
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    if (g_realCreateReflectProbe) {
        return g_realCreateReflectProbe(self, unused);
    }
    return NULL;
}

bool InstallWaterReflectionHook(uintptr_t base) {
    const bool wantCadence = g_settings.waterReflectionUnlock;
    const bool wantResolution = g_settings.waterReflectionResolution != 256;
    if (!g_settings.enabled || (!wantCadence && !wantResolution)) {
        Log(EE_LEVEL_INFO, "display: water reflection hook off "
            "(WaterReflectionUnlock=%d, WaterReflectionResolution=%u) - the "
            "game's stock reflection cadence and target size are left alone",
            g_settings.waterReflectionUnlock ? 1 : 0,
            g_settings.waterReflectionResolution);
        return true;
    }
    if (!base) {
        return false;
    }

    unsigned char* target = (unsigned char*)(base + kRvaCreateReflectProbe);
    static const unsigned char expected[6] = {
        0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0
    };
    for (int i = 0; i < 6; ++i) {
        if (target[i] != expected[i]) {
            Log(EE_LEVEL_WARN, "display: %08X does not start like the reflection "
                "probe factory this was written against - water reflections are "
                "left untouched", (unsigned)(uintptr_t)target);
            return false;
        }
    }

    void* trampoline = hook::InstallJmpHook(target,
                                            (void*)&CreateReflectProbeDetour,
                                            kCreateReflectProbeBytes);
    if (!trampoline) {
        Log(EE_LEVEL_WARN, "display: could not hook the reflection probe "
            "factory - water reflections are left untouched");
        return false;
    }
    g_realCreateReflectProbe = (CreateReflectProbeFn)trampoline;
    g_textureRenderTarget2dVtable =
        (void*)(base + kRvaTextureRenderTarget2dVtable);
    g_textureUpdateResource = (void*)(base + kRvaTextureUpdateResource);
    Log(EE_LEVEL_INFO, "display: water reflection hook on: probe factory at "
        "%08X hooked (original %p), cadence=%s, target=%ux%u", 
        (unsigned)(uintptr_t)target, trampoline,
        wantCadence ? "every frame" : "stock 40 Hz",
        g_settings.waterReflectionResolution,
        g_settings.waterReflectionResolution);
    return true;
}

void DescribeParameters(const char* where, const D3DPRESENT_PARAMETERS* p) {
    if (!p) {
        return;
    }
    Log(EE_LEVEL_INFO, "display: %s: %ux%u, %u backbuffer(s), %s, interval %s, "
        "refresh %uHz, multisample %u quality %u",
        where, p->BackBufferWidth, p->BackBufferHeight, p->BackBufferCount,
        p->Windowed ? "windowed" : "fullscreen",
        IntervalName(p->PresentationInterval), p->FullScreen_RefreshRateInHz,
        (unsigned)p->MultiSampleType, (unsigned)p->MultiSampleQuality);
}

/* ---- what the driver really offers ----------------------------------------
   The game's own menu list is 15 entries compiled into the executable, so it
   is not evidence that a mode exists. The adapter's mode list is. */
D3DFORMAT PickModeFormat(IDirect3D9* d3d, unsigned adapter) {
    if (d3d->GetAdapterModeCount(adapter, D3DFMT_X8R8G8B8) > 0) {
        return D3DFMT_X8R8G8B8;
    }
    return D3DFMT_A8R8G8B8;
}

bool ModeExists(IDirect3D9* d3d, unsigned adapter, unsigned width,
                unsigned height, unsigned refreshHz) {
    if (!d3d) {
        return false;
    }
    const D3DFORMAT format = PickModeFormat(d3d, adapter);
    const UINT count = d3d->GetAdapterModeCount(adapter, format);
    for (UINT index = 0; index < count; ++index) {
        D3DDISPLAYMODE mode;
        ZeroMemory(&mode, sizeof(mode));
        if (FAILED(d3d->EnumAdapterModes(adapter, format, index, &mode))) {
            continue;
        }
        if (mode.Width != width || mode.Height != height) {
            continue;
        }
        if (refreshHz == 0 || mode.RefreshRate == refreshHz) {
            return true;
        }
    }
    return false;
}

/* Written next to the warning, so the log answers "then what *can* I ask for?"
   without a second run. Empty when the size itself is not offered. */
std::string OfferedRefreshes(IDirect3D9* d3d, unsigned adapter, unsigned width,
                             unsigned height) {
    std::string result;
    if (!d3d) {
        return result;
    }
    const D3DFORMAT format = PickModeFormat(d3d, adapter);
    const UINT count = d3d->GetAdapterModeCount(adapter, format);
    for (UINT index = 0; index < count; ++index) {
        D3DDISPLAYMODE mode;
        ZeroMemory(&mode, sizeof(mode));
        if (FAILED(d3d->EnumAdapterModes(adapter, format, index, &mode))) {
            continue;
        }
        if (mode.Width != width || mode.Height != height) {
            continue;
        }
        char refresh[16];
        _snprintf_s(refresh, sizeof(refresh), _TRUNCATE, "%s%u", result.empty() ? "" : "/",
                    mode.RefreshRate);
        result += refresh;
    }
    return result;
}

/* The mode a fullscreen request falls back to when the display does not offer
   the requested size. The desktop mode is already in use, so it is always a
   real mode; if that cannot be read, the largest offered mode no bigger than
   the request is used, so an over-monitor size comes down rather than up.
   Without a fallback the caller must leave the game's own size alone. */
bool PickFallbackMode(IDirect3D9* d3d, unsigned adapter, unsigned width,
                      unsigned height, unsigned* outWidth, unsigned* outHeight) {
    if (!d3d || !outWidth || !outHeight) {
        return false;
    }

    D3DDISPLAYMODE desktop;
    ZeroMemory(&desktop, sizeof(desktop));
    if (SUCCEEDED(d3d->GetAdapterDisplayMode(adapter, &desktop)) &&
        desktop.Width > 0 && desktop.Height > 0 &&
        ModeExists(d3d, adapter, desktop.Width, desktop.Height, 0)) {
        *outWidth = desktop.Width;
        *outHeight = desktop.Height;
        return true;
    }

    const D3DFORMAT format = PickModeFormat(d3d, adapter);
    const UINT count = d3d->GetAdapterModeCount(adapter, format);
    const unsigned long long requestedArea =
        (unsigned long long)width * (unsigned long long)height;
    unsigned bestWidth = 0, bestHeight = 0;
    unsigned long long bestArea = 0;
    unsigned largestWidth = 0, largestHeight = 0;
    unsigned long long largestArea = 0;
    for (UINT index = 0; index < count; ++index) {
        D3DDISPLAYMODE mode;
        ZeroMemory(&mode, sizeof(mode));
        if (FAILED(d3d->EnumAdapterModes(adapter, format, index, &mode))) {
            continue;
        }
        if (mode.Width == 0 || mode.Height == 0) {
            continue;
        }
        const unsigned long long area =
            (unsigned long long)mode.Width * (unsigned long long)mode.Height;
        if (area > largestArea) {
            largestArea = area;
            largestWidth = mode.Width;
            largestHeight = mode.Height;
        }
        if (area <= requestedArea && area > bestArea) {
            bestArea = area;
            bestWidth = mode.Width;
            bestHeight = mode.Height;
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

/* Decide the size the engine is allowed to believe before it performs its first
   resize. The engine's viewport resize is what rebuilds the projection and the
   HUD canvas, so handing it a fullscreen size the display does not have leaves
   every later CreateDevice attempt impossible and the game never starts. The
   check is done once, as soon as the game has an IDirect3D9. Windowed requests
   are never clamped. */
void ValidateConfiguredFullscreenMode(IDirect3D9* d3d, bool fullscreen) {
    if (g_fullscreenSizeChecked || !d3d || !fullscreen) {
        return;
    }
    if (!g_settings.enabled || g_settings.width == 0 || g_settings.height == 0) {
        return;
    }

    g_fullscreenSizeChecked = true;
    g_effectiveWidth = g_settings.width;
    g_effectiveHeight = g_settings.height;

    if (!ModeExists(d3d, 0, g_effectiveWidth, g_effectiveHeight, 0)) {
        if (g_settings.borderlessFallback) {
            /* Preferred fallback: keep the requested render size and present it
               in a monitor-sized window. This is how a 4K render runs on a
               1080p or 1440p panel; a fullscreen fallback would have to drop to
               the panel's own mode and lose the higher resolution entirely. */
            g_autoBorderless = true;
            Log(EE_LEVEL_WARN, "display: this display has no %ux%u fullscreen "
                "mode - using a borderless window at that size instead, "
                "stretched to the monitor. Set BorderlessFallback=0 in "
                "display.ini to use the desktop mode in fullscreen instead.",
                g_effectiveWidth, g_effectiveHeight);
        } else {
            unsigned fallbackWidth = 0, fallbackHeight = 0;
            if (PickFallbackMode(d3d, 0, g_effectiveWidth, g_effectiveHeight,
                                 &fallbackWidth, &fallbackHeight)) {
                Log(EE_LEVEL_WARN, "display: this display has no %ux%u fullscreen "
                    "mode - using %ux%u instead. Width/Height in display.ini are "
                    "left as written; set them to a mode the display offers to use "
                    "the larger size.",
                    g_effectiveWidth, g_effectiveHeight, fallbackWidth, fallbackHeight);
                g_effectiveWidth = fallbackWidth;
                g_effectiveHeight = fallbackHeight;
            } else {
                Log(EE_LEVEL_WARN, "display: this display has no %ux%u fullscreen "
                    "mode and no safe fallback was found - the game's own resolution "
                    "will be used instead.",
                    g_effectiveWidth, g_effectiveHeight);
                g_effectiveWidth = 0;
                g_effectiveHeight = 0;
            }
        }
    }

    g_activeWidth = g_effectiveWidth;
    g_activeHeight = g_effectiveHeight;
}

/* ---- applying the settings ------------------------------------------------ */
bool ApplyDisplaySettings(IDirect3D9* d3d, unsigned adapter,
                          D3DPRESENT_PARAMETERS* p, const char* where) {
    if (!p) {
        return false;
    }
    bool changed = false;

    if (g_autoBorderless) {
        if (p->Windowed != TRUE) {
            Log(EE_LEVEL_INFO, "display: %s: %s -> windowed (borderless fallback "
                "for a fullscreen mode this display does not have)", where,
                p->Windowed ? "windowed" : "fullscreen");
            p->Windowed = TRUE;
            changed = true;
        }
    } else if (g_settings.fullscreen >= 0) {
        const BOOL want = g_settings.fullscreen ? FALSE : TRUE;
        if (p->Windowed != want) {
            Log(EE_LEVEL_INFO, "display: %s: %s -> %s", where,
                p->Windowed ? "windowed" : "fullscreen",
                want ? "windowed" : "fullscreen");
            p->Windowed = want;
            changed = true;
        }
    }

    const bool fullscreen = (p->Windowed == FALSE);

    /* A windowed chain uses the configured size as written (above-monitor
       rendering is the point of borderless); a fullscreen chain uses the size
       the adapter was proven to have. */
    const unsigned wantWidth = fullscreen ? g_effectiveWidth : g_settings.width;
    const unsigned wantHeight = fullscreen ? g_effectiveHeight : g_settings.height;

    if (wantWidth > 0 && wantHeight > 0) {
        if (p->BackBufferWidth == wantWidth &&
            p->BackBufferHeight == wantHeight) {
            Log(EE_LEVEL_INFO, "display: %s: resolution is already %ux%u", where,
                wantWidth, wantHeight);
        } else if (!fullscreen) {
            /* A window may be any size it likes; there is nothing to check. */
            Log(EE_LEVEL_INFO, "display: %s: resolution %ux%u -> %ux%u (windowed)",
                where, p->BackBufferWidth, p->BackBufferHeight,
                wantWidth, wantHeight);
            p->BackBufferWidth = wantWidth;
            p->BackBufferHeight = wantHeight;
            changed = true;
        } else if (ModeExists(d3d, adapter, wantWidth, wantHeight,
                              g_settings.refreshHz)) {
            Log(EE_LEVEL_INFO, "display: %s: resolution %ux%u -> %ux%u", where,
                p->BackBufferWidth, p->BackBufferHeight,
                wantWidth, wantHeight);
            p->BackBufferWidth = wantWidth;
            p->BackBufferHeight = wantHeight;
            changed = true;
        } else {
            const std::string refreshes = OfferedRefreshes(
                d3d, adapter, wantWidth, wantHeight);
            if (refreshes.empty()) {
                Log(EE_LEVEL_WARN, "display: %s: adapter %u does not offer %ux%u at "
                    "all - keeping the game's %ux%u. Check Width/Height in display.ini.",
                    where, adapter, wantWidth, wantHeight,
                    p->BackBufferWidth, p->BackBufferHeight);
            } else {
                Log(EE_LEVEL_WARN, "display: %s: adapter %u offers %ux%u at %sHz, not "
                    "at %uHz - keeping the game's %ux%u.",
                    where, adapter, wantWidth, wantHeight,
                    refreshes.c_str(), g_settings.refreshHz,
                    p->BackBufferWidth, p->BackBufferHeight);
            }
        }
    }

    /* The incoming size can itself be impossible when the game's own menu (or a
       stale ini value) asks for a fullscreen mode above the panel. Creating the
       device with it fails and the game never appears, so a fullscreen request
       whose size the adapter does not have is moved to a real mode. The engine
       has already been handed g_activeWidth/Height by then, so this is the last
       line of defence rather than the normal path. */
    if (fullscreen &&
        !ModeExists(d3d, adapter, p->BackBufferWidth, p->BackBufferHeight, 0)) {
        unsigned fallbackWidth = 0, fallbackHeight = 0;
        if (PickFallbackMode(d3d, adapter, p->BackBufferWidth,
                             p->BackBufferHeight, &fallbackWidth,
                             &fallbackHeight)) {
            Log(EE_LEVEL_WARN, "display: %s: the game asked for a %ux%u fullscreen "
                "mode this display does not have - using %ux%u instead.",
                where, p->BackBufferWidth, p->BackBufferHeight,
                fallbackWidth, fallbackHeight);
            p->BackBufferWidth = fallbackWidth;
            p->BackBufferHeight = fallbackHeight;
            changed = true;
        }
    }

    if (!fullscreen) {
        if (p->FullScreen_RefreshRateInHz != 0) {
            Log(EE_LEVEL_INFO, "display: %s: refresh %uHz -> 0 (windowed)", where,
                p->FullScreen_RefreshRateInHz);
            p->FullScreen_RefreshRateInHz = 0;
            changed = true;
        }
    } else if (g_settings.refreshHz > 0 &&
               p->FullScreen_RefreshRateInHz != g_settings.refreshHz) {
        if (ModeExists(d3d, adapter, p->BackBufferWidth, p->BackBufferHeight,
                       g_settings.refreshHz)) {
            Log(EE_LEVEL_INFO, "display: %s: refresh %uHz -> %uHz", where,
                p->FullScreen_RefreshRateInHz, g_settings.refreshHz);
            p->FullScreen_RefreshRateInHz = g_settings.refreshHz;
            changed = true;
        } else {
            const std::string refreshes = OfferedRefreshes(
                d3d, adapter, p->BackBufferWidth, p->BackBufferHeight);
            Log(EE_LEVEL_WARN, "display: %s: %ux%u is not offered at %uHz (offered: "
                "%sHz) - keeping the game's %uHz.",
                where, p->BackBufferWidth, p->BackBufferHeight, g_settings.refreshHz,
                refreshes.c_str(), p->FullScreen_RefreshRateInHz);
        }
    }

    if (g_settings.vsync >= 0) {
        const DWORD want = g_settings.vsync ? D3DPRESENT_INTERVAL_ONE
                                           : D3DPRESENT_INTERVAL_IMMEDIATE;
        if (p->PresentationInterval != want) {
            Log(EE_LEVEL_INFO, "display: %s: swap interval %s -> %s", where,
                IntervalName(p->PresentationInterval), IntervalName(want));
            p->PresentationInterval = want;
            changed = true;
        }
    }

    /* Supersampling: keep the window at the output size and render the
       backbuffer larger. Present downsamples it, which is true SSAA. */
    g_outputWidth = p->BackBufferWidth;
    g_outputHeight = p->BackBufferHeight;
    if (p->Windowed && g_visuals.renderScale > 100) {
        const unsigned renderWidth = ScaledRenderWidth(g_outputWidth);
        const unsigned renderHeight = ScaledRenderHeight(g_outputHeight);
        if (renderWidth != p->BackBufferWidth ||
            renderHeight != p->BackBufferHeight) {
            Log(EE_LEVEL_INFO,
                "display: %s: supersampling %u%% pixels: backbuffer %ux%u -> %ux%u "
                "(window stays %ux%u)", where, g_visuals.renderScale,
                p->BackBufferWidth, p->BackBufferHeight, renderWidth,
                renderHeight, g_outputWidth, g_outputHeight);
            p->BackBufferWidth = renderWidth;
            p->BackBufferHeight = renderHeight;
            changed = true;
        }
    }

    /* Optional forced MSAA on the swap chain. This is display.ini's own knob,
       kept for compatibility: the game asks for 0 even with its ini set to 4.
       The world does not render here anyway (it uses a full-size offscreen
       target), so the panel's MSAA setting drives the render-target
       substitution instead - see the offscreen multisampling block below. */
    const unsigned wantMsaa = g_settings.msaa;
    if (wantMsaa > 0) {
        const D3DMULTISAMPLE_TYPE type = (D3DMULTISAMPLE_TYPE)wantMsaa;
        DWORD qualityLevels = 0;
        const HRESULT msaaResult = d3d->CheckDeviceMultiSampleType(
            adapter, D3DDEVTYPE_HAL, p->BackBufferFormat, p->Windowed, type,
            &qualityLevels);
        if (SUCCEEDED(msaaResult) && qualityLevels > 0) {
            if (p->MultiSampleType != type || p->MultiSampleQuality != 0) {
                Log(EE_LEVEL_INFO,
                    "display: %s: multisample %u quality %u -> %u quality 0",
                    where, (unsigned)p->MultiSampleType,
                    (unsigned)p->MultiSampleQuality, (unsigned)type);
                p->MultiSampleType = type;
                p->MultiSampleQuality = 0;
                changed = true;
            }
        } else {
            Log(EE_LEVEL_WARN,
                "display: %s: %ux MSAA is not offered for format %u; keeping "
                "multisample %u", where, wantMsaa,
                (unsigned)p->BackBufferFormat, (unsigned)p->MultiSampleType);
        }
    }

    /* DXVK has no fast windowed path for SWAPEFFECT_COPY: it stretches the
       backbuffer with GDI ("Using GDI for swapchain presentation. This will
       impact performance"), which is CPU-bound and only paid while the window
       is active. DISCARD selects the flip-model swapchain; the game does not
       read the preserved backbuffer. */
    if (p->SwapEffect == D3DSWAPEFFECT_COPY) {
        Log(EE_LEVEL_INFO, "display: %s: swap effect COPY -> DISCARD (DXVK's "
            "windowed copy path falls back to GDI)", where);
        p->SwapEffect = D3DSWAPEFFECT_DISCARD;
        changed = true;
    }

    return changed;
}

void ApplyResetSettings(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* p,
                        const char* where) {
    if (!p) {
        return;
    }

    /* The size is pinned, but not because that protects the world - F-032
       measured the opposite. The game resizes its own render targets on the
       menu path no matter what Direct3D does, so refusing the size change
       leaves an unchanged backbuffer showing a shrunken picture in the corner,
       and the terrain is lost regardless.

       The pin earns its place a different way: the game asks for the *desktop*
       mode again on every level load (F-032), which would undo the player's
       choice a screen after startup. Refusing that is exactly right, because on
       that path the game's own render targets do not change - only Direct3D
       was about to. */
    if (g_settings.keepResolutionOnReset) {
        D3DPRESENT_PARAMETERS current;
        ZeroMemory(&current, sizeof(current));
        bool haveCurrent = false;

        IDirect3DSwapChain9* chain = NULL;
        if (SUCCEEDED(device->GetSwapChain(0, &chain)) && chain) {
            haveCurrent = SUCCEEDED(chain->GetPresentParameters(&current));
            chain->Release();
        }

        if (haveCurrent &&
            (p->BackBufferWidth != current.BackBufferWidth ||
             p->BackBufferHeight != current.BackBufferHeight)) {
            Log(EE_LEVEL_WARN, "display: %s asked for %ux%u while the game is "
                "running at %ux%u - keeping %ux%u.",
                where, p->BackBufferWidth, p->BackBufferHeight,
                current.BackBufferWidth, current.BackBufferHeight,
                current.BackBufferWidth, current.BackBufferHeight);
            Log(EE_LEVEL_WARN, "display: the engine resized its own viewport before "
                "asking Direct3D; the renderer is being moved back to %ux%u (F-044). "
                "If the world loses its ground, that is the engine's own damage "
                "(KI-014) and a checkpoint reload repairs it. If the game asked for "
                "the desktop mode by itself, there is nothing to move and this is "
                "routine.",
                current.BackBufferWidth, current.BackBufferHeight);
            p->BackBufferWidth = current.BackBufferWidth;
            p->BackBufferHeight = current.BackBufferHeight;
        }
    }

    if (g_settings.vsync >= 0) {
        const DWORD want = g_settings.vsync ? D3DPRESENT_INTERVAL_ONE
                                           : D3DPRESENT_INTERVAL_IMMEDIATE;
        if (p->PresentationInterval != want) {
            Log(EE_LEVEL_INFO, "display: %s: swap interval %s -> %s", where,
                IntervalName(p->PresentationInterval), IntervalName(want));
            p->PresentationInterval = want;
        }
    }

    /* Same windowed-copy problem as at device creation; a Reset can be asked
       for the game's COPY parameters again. */
    if (p->SwapEffect == D3DSWAPEFFECT_COPY) {
        Log(EE_LEVEL_INFO, "display: %s: swap effect COPY -> DISCARD (DXVK's "
            "windowed copy path falls back to GDI)", where);
        p->SwapEffect = D3DSWAPEFFECT_DISCARD;
    }

    if (p->Windowed) {
        if (p->FullScreen_RefreshRateInHz != 0) {
            p->FullScreen_RefreshRateInHz = 0;
        }
    } else if (g_settings.refreshHz > 0 &&
               p->FullScreen_RefreshRateInHz != g_settings.refreshHz) {
        Log(EE_LEVEL_INFO, "display: %s: refresh %uHz -> %uHz", where,
            p->FullScreen_RefreshRateInHz, g_settings.refreshHz);
        p->FullScreen_RefreshRateInHz = g_settings.refreshHz;
    }

    ReadVisualsIni(true);
    /* display.ini's MSAA forces the swap chain only; the panel's MSAA value is
       consumed by the offscreen render-target substitution. */
    const unsigned wantMsaa = g_settings.msaa;
    if (wantMsaa > 0) {
        IDirect3D9* d3d = NULL;
        if (SUCCEEDED(device->GetDirect3D(&d3d)) && d3d) {
            D3DDEVICE_CREATION_PARAMETERS caps;
            ZeroMemory(&caps, sizeof(caps));
            if (SUCCEEDED(device->GetCreationParameters(&caps))) {
                DWORD qualityLevels = 0;
                const D3DMULTISAMPLE_TYPE type =
                    (D3DMULTISAMPLE_TYPE)wantMsaa;
                if (SUCCEEDED(d3d->CheckDeviceMultiSampleType(
                        caps.AdapterOrdinal, caps.DeviceType,
                        p->BackBufferFormat, p->Windowed, type,
                        &qualityLevels)) && qualityLevels > 0) {
                    p->MultiSampleType = type;
                    p->MultiSampleQuality = 0;
                }
            }
            d3d->Release();
        }
    }

    if (p->Windowed && g_visuals.renderScale > 100) {
        unsigned outputWidth =
            g_settings.width > 0 ? g_settings.width
                                : (g_outputWidth ? g_outputWidth
                                                 : p->BackBufferWidth);
        unsigned outputHeight =
            g_settings.height > 0 ? g_settings.height
                                 : (g_outputHeight ? g_outputHeight
                                                   : p->BackBufferHeight);
        const unsigned renderWidth = ScaledRenderWidth(outputWidth);
        const unsigned renderHeight = ScaledRenderHeight(outputHeight);
        if (renderWidth != p->BackBufferWidth ||
            renderHeight != p->BackBufferHeight) {
            Log(EE_LEVEL_INFO,
                "display: %s: supersampling %u%% pixels: backbuffer %ux%u -> %ux%u "
                "(window stays %ux%u)", where, g_visuals.renderScale,
                p->BackBufferWidth, p->BackBufferHeight, renderWidth,
                renderHeight, outputWidth, outputHeight);
            p->BackBufferWidth = renderWidth;
            p->BackBufferHeight = renderHeight;
        }
    }
}

/* The FD3D9Device vtable is the class check HookDevice uses. The old renderer
   viewport reconciliation (F-044/F-045) was retired once the engine's own resize
   request was rewritten (F-046/F-049): the engine never asks for the wrong size
   any more, so there is nothing to correct afterwards. */
const uintptr_t kRvaDeviceVtable = 0x01CA7298;

/* ---- the size the engine itself believes (F-046) ---------------------------
   F-045 proved where the fault is. Moving FD3D9Viewport (the renderer's own
   view; SizeX at +0x10) makes the 3D scene cover the backbuffer, but the engine
   keeps its own idea of the screen somewhere else - the object that owns that
   renderer view, whose SizeX is at +0x50 and SizeY at +0x54. The projection and
   the HUD canvas are both rebuilt from *that* number, which is why they stayed
   at 800x600 while the world stretched over 2560x1440.

   So the size has to be corrected before the engine writes it down, not after.
   Two entries carry the game's decision:

     - the engine's viewport resize entry, RVA 0x003C4640,
       `SetSize(INT bDestroy, INT Width, INT Height, INT bFullscreen)`,
       which stores Width/Height into +0x50/+0x54 and then drives the renderer;
     - the renderer's ResizeViewport, slot 54 (+0xD8) of the FD3D9Device
       vtable, RVA 0x0117E890, which writes the renderer view and starts the
       device reset.

   Both are wrapped: whatever size the game asks for, the engine is handed the
   size this patch has already decided on. The engine then performs its whole
   resize with one number, so the projection, the HUD canvas and the swap chain
   cannot disagree.

   Only fullscreen requests are rewritten. A windowed request is the size of the
   window, and forcing a larger viewport into a smaller window would crop the
   picture rather than fix it; the game passes the new fullscreen state as its
   last argument, so that is what decides.

   The viewport entry is not virtual and has no callers outside the renderer, so
   it can only be reached with a jump at its first instruction. Its first seven
   bytes are `push -1` and `push <scope table>` - two immediates, no branch and
   nothing that depends on where it sits - so they are safe to move verbatim
   into a trampoline. Both installations are done at plugin start, before the
   game has created a device or another thread that could be inside them. */
const uintptr_t kRvaFrameSetSize = 0x003C4640;
const size_t    kFrameSetSizeBytes = 7;
const int       kVtableDeviceResizeViewport = 54;

typedef void (__fastcall *FrameSetSizeFn)(void* self, void* unused, int destroy,
                                          int width, int height, int fullscreen);
typedef void (__fastcall *ResizeViewportFn)(void* self, void* unused,
                                            void* viewport, int width, int height,
                                            int fullscreen);

FrameSetSizeFn   g_realFrameSetSize = NULL;
ResizeViewportFn g_realResizeViewport = NULL;

bool SameSize(int width, int height) {
    return (unsigned)width == g_activeWidth && (unsigned)height == g_activeHeight;
}

/* Both of these are __thiscall in the game: `this` arrives in ecx and the rest
   on the stack. A free function cannot be declared __thiscall, so they are
   declared __fastcall and given a second argument for edx that both the
   wrappers and the originals simply overwrite. The stack and the callee's
   `ret 0x10` are identical either way. */
void __fastcall FrameSetSizeDetour(void* self, void* unused, int destroy,
                                   int width, int height, int fullscreen) {
    static bool firstCallLogged = false;
    if (!firstCallLogged) {
        firstCallLogged = true;
        Log(EE_LEVEL_INFO, "display: the engine resized its viewport for the "
            "first time: object %08X, %dx%d, %s, destroy=%d",
            (unsigned)(uintptr_t)self, width, height,
            fullscreen ? "fullscreen" : "windowed", destroy);
    }

    const bool windowedOwned = OwnsWindowedChain();
    const bool rewriteSize = windowedOwned || fullscreen != 0;
    if (windowedOwned) {
        fullscreen = 0;
    }
    if (g_settings.enabled && fullscreen != 0) {
        ValidateConfiguredFullscreenMode(g_d3d9, true);
    }
    if (g_settings.enabled && g_settings.keepEngineSize && destroy == 0 &&
        rewriteSize && g_activeWidth && g_activeHeight && width > 0 &&
        height > 0 && !SameSize(width, height)) {
        Log(EE_LEVEL_WARN, "display: the engine asked its viewport for %dx%d; "
            "giving it %ux%u instead (F-046)", width, height, g_activeWidth,
            g_activeHeight);
        width = (int)g_activeWidth;
        height = (int)g_activeHeight;
    }
    if (g_realFrameSetSize) {
        g_realFrameSetSize(self, unused, destroy, width, height, fullscreen);
    }
}

void __fastcall ResizeViewportDetour(void* self, void* unused, void* viewport,
                                     int width, int height, int fullscreen) {
    static bool firstCallLogged = false;
    if (!firstCallLogged) {
        firstCallLogged = true;
        Log(EE_LEVEL_INFO, "display: the engine resized its Direct3D viewport for "
            "the first time: viewport %08X, %dx%d, %s",
            (unsigned)(uintptr_t)viewport, width, height,
            fullscreen ? "fullscreen" : "windowed");
    }

    const bool windowedOwned = OwnsWindowedChain();
    const bool rewriteSize = windowedOwned || fullscreen != 0;
    if (windowedOwned) {
        fullscreen = 0;
    }
    if (g_settings.enabled && fullscreen != 0) {
        ValidateConfiguredFullscreenMode(g_d3d9, true);
    }
    if (g_settings.enabled && g_settings.keepEngineSize && rewriteSize &&
        g_activeWidth && g_activeHeight && width > 0 && height > 0 &&
        !SameSize(width, height)) {
        Log(EE_LEVEL_WARN, "display: the engine asked the renderer for a %dx%d "
            "viewport; using %ux%u instead (F-046)", width, height,
            g_activeWidth, g_activeHeight);
        width = (int)g_activeWidth;
        height = (int)g_activeHeight;
    }
    if (g_realResizeViewport) {
        g_realResizeViewport(self, unused, viewport, width, height, fullscreen);
    }
}

bool InstallFrameSetSizeHook() {
    if (!g_mainBase) {
        Log(EE_LEVEL_WARN, "display: no main module base - not hooking the "
            "engine's viewport resize entry");
        return false;
    }

    unsigned char* target = (unsigned char*)(g_mainBase + kRvaFrameSetSize);

    /* 6A FF              push -1
       68 xx xx xx xx     push <scope table>
       64 A1 00 00 00 00  mov  eax, fs:[0]      <- the byte after the jump */
    if (target[0] != 0x6A || target[1] != 0xFF || target[2] != 0x68 ||
        target[7] != 0x64 || target[8] != 0xA1) {
        Log(EE_LEVEL_ERROR, "display: %08X does not start like the viewport "
            "resize entry this was written against - not hooking it. The "
            "game's own resolution choice will win.",
            (unsigned)(uintptr_t)target);
        return false;
    }

    void* trampoline = hook::InstallJmpHook(target, (void*)&FrameSetSizeDetour,
                                            kFrameSetSizeBytes);
    if (!trampoline) {
        Log(EE_LEVEL_ERROR, "display: could not hook the engine's viewport "
            "resize entry. The game's own resolution choice will win.");
        return false;
    }

    g_realFrameSetSize = (FrameSetSizeFn)trampoline;
    Log(EE_LEVEL_INFO, "display: the engine's viewport resize entry at %08X is "
        "hooked (original %p)", (unsigned)(uintptr_t)target, trampoline);
    return true;
}

bool InstallResizeViewportHook() {
    if (!g_mainBase) {
        return false;
    }

    void** vtable = (void**)(g_mainBase + kRvaDeviceVtable);
    void* previous = hook::PatchVtable(vtable, kVtableDeviceResizeViewport,
                                       (void*)&ResizeViewportDetour);
    if (!previous) {
        Log(EE_LEVEL_WARN, "display: could not hook the renderer's "
            "ResizeViewport - the picture may still jump to a corner");
        return false;
    }
    if (!g_realResizeViewport) {
        g_realResizeViewport = (ResizeViewportFn)previous;
    }
    Log(EE_LEVEL_INFO, "display: the renderer's ResizeViewport (slot %d of %p) "
        "is hooked (original %p)", kVtableDeviceResizeViewport, (void*)vtable,
        previous);
    return true;
}

/* ---- model LOD bias (F-245) -------------------------------------------------
   The Visuals-tab "Model LOD bias" slider moves model detail from -3 (highest)
   through 0 (stock) to +3 (lowest). It drives the two engine levers that exist
   in this build:

   - Static meshes: at scene-proxy creation, FStaticMeshSceneProxy's constructor
     calls FPrimitiveSceneInfo vtable slot 2 (RVA 0x00685B40) to build the LOD
     elements. That routine reads `sceneInfo+0xb0` (UStaticMesh) and either the
     1-based `sceneInfo+0xc8` ForcedLodModel or, for automatic selection, builds
     per-LOD distance ranges from `UStaticMesh::LODDistanceRatio` (+0x50) and
     the 2000-unit base (+0x54): range(i) = [i * 2000 * ratio / N,
     (i + 1) * 2000 * ratio / N], last upper bound +inf. The ranges are squared
     into each 0x100-byte LOD element stored on the proxy (`proxy+0x10` array,
     `proxy+0x14` count; element `+0xd4` lower squared distance, `+0xd8` upper
     squared distance, `+0xdc` proxy, `+0xe8` LOD index). Scaling the ratio by
     2^-bias shifts every LOD switch distance by that factor (bias -3 = 8x
     farther = higher detail; +3 = 1/8 = lower detail sooner).

     New/streamed proxies are handled by hooking RVA 0x00685B40 and scaling
     `mesh+0x50` only around the original call (restored afterwards, so the
     shared UStaticMesh asset is never left modified). Existing live proxies are
     updated immediately when the slider changes by multiplying every LOD
     element's `+0xd4`/`+0xd8` squared thresholds by (newScale/oldScale)^2,
     enumerated from the live StaticMeshComponents in GObjObjects (RVA
     0x0202B984) and validated against the FStaticMeshSceneProxy vtable (RVA
     0x01947CA4) and the element's back-pointer at `+0xdc`.

   - Skeletal meshes: `USkeletalMeshComponent::UpdateLODStatus` (RVA 0x00633BC0,
     absolute VA 0x00A33BC0)
     adds the global `FSystemSettings::SkeletalMeshLODBias` at RVA 0x02034448
     + 0x60 to the distance-derived LOD index (xref RVA 0x00633C23, absolute VA
     0x00A33C23). Its boot value (owner's
     MonkeyEngine.ini profile: -1) is captured once on the first Present and the
     slider adds its bias (clamped to -4..+4) live to that base. */

const uintptr_t kRvaStaticMeshDraw = 0x00685B40;
const size_t    kStaticMeshDrawBytes = 12;
const uintptr_t kRvaStaticMeshProxyVtable = 0x01947CA4;
const uintptr_t kRvaObjectArray = 0x0202B984;
const uintptr_t kRvaSystemSettings = 0x02034448;
const size_t    kSystemSettingsSkeletalMeshLodBias = 0x60;

bool ReadObjectName(const void* object, char* out, size_t outSize);

typedef void (__fastcall *StaticMeshDrawFn)(void* self, void* unused,
                                            void* drawList);
StaticMeshDrawFn g_realStaticMeshDraw = NULL;
bool g_skeletalLodBiasCaptured = false;
int  g_skeletalLodBiasBase = 0;
int  g_skeletalLodBiasApplied = 0x7fffffff;

float ModelLodDistanceScale(int bias) {
    if (bias < 0) {
        return (float)(1u << (-bias));          /* -3 -> 8x, -1 -> 2x */
    }
    if (bias > 0) {
        return 1.0f / (float)(1u << bias);      /* +3 -> 1/8, +1 -> 1/2 */
    }
    return 1.0f;
}

void __fastcall StaticMeshDrawDetour(void* self, void* unused, void* drawList) {
    if (!g_realStaticMeshDraw) {
        return;
    }
    void* mesh = NULL;
    float stockRatio = 0.0f;
    bool scaled = false;
    const int bias = g_visuals.modelLodBias;
    if (bias != 0 && self) {
        __try {
            mesh = *(void* const*)((const unsigned char*)self + 0xb0);
            if (mesh) {
                float* ratio = (float*)((unsigned char*)mesh + 0x50);
                stockRatio = *ratio;
                *ratio = stockRatio * ModelLodDistanceScale(bias);
                scaled = true;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            scaled = false;
        }
    }
    if (scaled) {
        __try {
            g_realStaticMeshDraw(self, unused, drawList);
        } __finally {
            *(float*)((unsigned char*)mesh + 0x50) = stockRatio;
        }
    } else {
        g_realStaticMeshDraw(self, unused, drawList);
    }
}

bool InstallModelLodBiasHook() {
    if (!g_mainBase) {
        return false;
    }
    unsigned char* target = (unsigned char*)(g_mainBase + kRvaStaticMeshDraw);
    static const unsigned char expected[12] = {
        0x55, 0x8b, 0xec, 0x83, 0xe4, 0xf0, 0x81, 0xec, 0x44, 0x01, 0x00, 0x00
    };
    for (int i = 0; i < 12; ++i) {
        if (target[i] != expected[i]) {
            Log(EE_LEVEL_WARN, "display: %08X does not start like the static-mesh "
                "LOD draw routine this was written against - the Model LOD bias "
                "slider will not affect new static mesh proxies",
                (unsigned)(uintptr_t)target);
            return false;
        }
    }
    void* trampoline = hook::InstallJmpHook(target,
                                            (void*)&StaticMeshDrawDetour,
                                            kStaticMeshDrawBytes);
    if (!trampoline) {
        Log(EE_LEVEL_WARN, "display: could not hook the static-mesh LOD draw "
            "routine - the Model LOD bias slider will not affect new static mesh "
            "proxies");
        return false;
    }
    g_realStaticMeshDraw = (StaticMeshDrawFn)trampoline;
    Log(EE_LEVEL_INFO, "display: model LOD bias hook on: static-mesh draw at "
        "%08X hooked (original %p)", (unsigned)(uintptr_t)target, trampoline);
    return true;
}

void* FindStaticMeshComponentClass() {
    static void* cached = NULL;
    if (cached) {
        return cached;
    }
    if (!g_mainBase) {
        return NULL;
    }
    __try {
        const unsigned char* table =
            (const unsigned char*)(g_mainBase + kRvaObjectArray);
        const unsigned char* const* objects =
            *(const unsigned char* const* const*)table;
        const unsigned count = *(const unsigned*)(table + 4);
        if (!objects || count > 2000000) {
            return NULL;
        }
        for (unsigned i = 0; i < count; ++i) {
            const unsigned char* obj = objects[i];
            if (!obj) {
                continue;
            }
            char name[64];
            if (!ReadObjectName(obj, name, sizeof(name)) ||
                strcmp(name, "StaticMeshComponent") != 0) {
                continue;
            }
            const unsigned char* cls =
                *(const unsigned char* const*)(obj + 0x30);
            char clsName[64];
            if (cls && ReadObjectName(cls, clsName, sizeof(clsName)) &&
                strcmp(clsName, "Class") == 0) {
                cached = (void*)obj;
                return cached;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return NULL;
}

struct SmcClassCacheEntry {
    void* cls;
    unsigned char isSmc;
};
SmcClassCacheEntry g_smcClassCache[2048];

bool IsStaticMeshComponentClass(void* cls) {
    if (!cls) {
        return false;
    }
    void* root = FindStaticMeshComponentClass();
    if (!root) {
        return false;
    }
    if (cls == root) {
        return true;
    }
    unsigned slot = ((unsigned)((uintptr_t)cls >> 4)) & 2047u;
    for (unsigned n = 0; n < 2048; ++n) {
        SmcClassCacheEntry* entry = &g_smcClassCache[slot];
        if (entry->cls == cls) {
            return entry->isSmc != 0;
        }
        if (!entry->cls) {
            bool isSmc = false;
            void* cur = cls;
            for (int depth = 0; depth < 32 && cur; ++depth) {
                if (cur == root) {
                    isSmc = true;
                    break;
                }
                void* super =
                    *(void* const*)((const unsigned char*)cur + 0x38);
                if (!super || super == cur) {
                    break;
                }
                cur = super;
            }
            entry->cls = cls;
            entry->isSmc = isSmc ? 1 : 0;
            return isSmc;
        }
        slot = (slot + 1) & 2047u;
    }
    return false;
}

unsigned ScaleLiveStaticMeshLodRanges(float factorSq) {
    if (!g_mainBase || factorSq == 1.0f) {
        return 0;
    }
    unsigned updated = 0;
    __try {
        const unsigned char* table =
            (const unsigned char*)(g_mainBase + kRvaObjectArray);
        const unsigned char* const* objects =
            *(const unsigned char* const* const*)table;
        const unsigned count = *(const unsigned*)(table + 4);
        if (!objects || count > 2000000 || !FindStaticMeshComponentClass()) {
            return 0;
        }
        const void* proxyVtable =
            (const void*)(g_mainBase + kRvaStaticMeshProxyVtable);
        for (unsigned i = 0; i < count; ++i) {
            const unsigned char* obj = objects[i];
            if (!obj) {
                continue;
            }
            void* cls = *(void* const*)(obj + 0x30);
            if (!IsStaticMeshComponentClass(cls)) {
                continue;
            }
            const unsigned char* proxy =
                *(const unsigned char* const*)(obj + 0x54);
            if (!proxy || *(const void* const*)proxy != proxyVtable) {
                continue;
            }
            const unsigned char* data =
                *(const unsigned char* const*)(proxy + 0x10);
            const unsigned elemCount = *(const unsigned*)(proxy + 0x14);
            if (!data || elemCount == 0 || elemCount > 64) {
                continue;
            }
            for (unsigned e = 0; e < elemCount; ++e) {
                const unsigned char* elem =
                    *(const unsigned char* const*)(data + e * 4);
                if (!elem ||
                    *(const unsigned char* const*)(elem + 0xdc) != proxy) {
                    continue;
                }
                float* lower = (float*)((unsigned char*)elem + 0xd4);
                float* upper = (float*)((unsigned char*)elem + 0xd8);
                if (*lower != 0.0f) {
                    *lower *= factorSq;
                }
                if (*upper != 0.0f) {
                    *upper *= factorSq;
                }
            }
            ++updated;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return updated;
}

void UpdateStaticModelLodBias(int oldBias, int newBias) {
    if (oldBias < -3) oldBias = -3;
    if (oldBias > 3) oldBias = 3;
    if (newBias < -3) newBias = -3;
    if (newBias > 3) newBias = 3;
    const float oldScale = ModelLodDistanceScale(oldBias);
    const float newScale = ModelLodDistanceScale(newBias);
    if (oldScale == newScale || !g_mainBase) {
        return;
    }
    const float ratio = newScale / oldScale;
    const unsigned updated = ScaleLiveStaticMeshLodRanges(ratio * ratio);
    Log(EE_LEVEL_INFO, "display: model LOD bias %d: static LOD ranges x%g "
        "(%u live proxies updated)", newBias, newScale, updated);
}

void ApplySkeletalModelLodBias(int bias) {
    if (!g_mainBase) {
        return;
    }
    if (bias < -3) bias = -3;
    if (bias > 3) bias = 3;
    int* skeletal = (int*)(g_mainBase + kRvaSystemSettings +
                           kSystemSettingsSkeletalMeshLodBias);
    if (!g_skeletalLodBiasCaptured) {
        g_skeletalLodBiasBase = *skeletal;
        g_skeletalLodBiasCaptured = true;
    }
    int target = g_skeletalLodBiasBase + bias;
    if (target < -4) target = -4;
    if (target > 4) target = 4;
    if (*skeletal != target) {
        *skeletal = target;
    }
    g_skeletalLodBiasApplied = bias;
    if (bias != 0 || target != g_skeletalLodBiasBase) {
        Log(EE_LEVEL_INFO, "display: model LOD bias %d: skeletal LOD bias "
            "%d -> %d", bias, g_skeletalLodBiasBase, target);
    }
}

/* ---- static-mesh proxy constructor hooks (F-243 foliage, F-244 Massive LOD) -
   FStaticMeshSceneProxy's constructor (RVA 0x00874BA0) copies four
   UPrimitiveComponent distance fields into the proxy, and the renderer's
   0x54-byte visibility entry squares them into cull cutoffs:
     - +0xF8 (LDMaxDrawDistance) / +0xFC (CachedMaxDrawDistance) -> proxy+0x4C
       (0 normalised to FLT_MAX) -> entry+0x30 (MaxDrawDistanceSquared);
     - +0xF4 (MassiveLODDistance) -> proxy+0x54 -> entry+0x3C
       (MassiveLODDistanceSquared).
   F-243 (foliage): the green foliage pieces (s_gen_foliage*, s_largeFoliageCover,
   ch11_thickVines*, s_gen_treeSheet*, ...) have cooked MaxDrawDistance
   2000-12000. Before the constructor reads +0xFC, matching foliage-family
   components get +0xF8/+0xFC zeroed (normalised to FLT_MAX) and the
   FPrimitiveSceneInfo mirror (+0x88) set to FLT_MAX; every visibility entry
   built afterwards squares FLT_MAX to +inf.
   F-244 (Massive LOD): a Massive-LOD parent is any component with
   MassiveLODDistance > 0; its high-detail child components carry
   ReplacementPrimitive (+0xC4) pointing at the parent. The renderer associates
   children with the parent's visibility entry (entry+0x44 array, entry+0x48
   count) and the cull loop at RVA 0x0088B655 does:
     if (MassiveLODDistanceSquared > boxDistanceSquared && childCount > 0)
         cull the parent placeholder and recurse into its children;
     else
         keep the parent (and do not recurse while Massive LOD is active).
   Forcing the parent's MassiveLODDistance to FLT_MAX before the constructor
   reads +0xF4 makes entry+0x3C square to +inf, so the camera is always inside
   the switch distance: the placeholder parent is culled and its high-detail
   children always draw, in every chapter and streamed level. The selector is
   field-based (no per-chapter name list).
   The constructor is __thiscall with three stack arguments (this=ecx,
   component, sceneInfo, arg3) and `ret 0xC`. Its first seven bytes are
   `push -1` and `push <scope table>` - two immediates, safe to move into a
   trampoline (same pattern as the viewport hook above). The F-243 sibling test
   uses the component's UStaticMesh object name through GNames
   (RVA 0x0202B954). */
const uintptr_t kRvaStaticMeshProxyCtor = 0x00874BA0;
const size_t    kStaticMeshProxyCtorBytes = 7;
const uintptr_t kRvaNameTable = 0x0202B954;
const float     kNoDistanceCull = 3.4028234663852886e+38f;

typedef void* (__fastcall *StaticMeshProxyCtorFn)(void* self, void* unused,
                                                   void* component,
                                                   void* sceneInfo, void* arg3);
StaticMeshProxyCtorFn g_realStaticMeshProxyCtor = NULL;

bool ReadObjectName(const void* object, char* out, size_t outSize) {
    if (!object || !g_mainBase || !out || outSize < 2) {
        return false;
    }
    const unsigned char* objectBytes = (const unsigned char*)object;
    const unsigned nameIndex = *(const unsigned*)(objectBytes + 0x28);
    const unsigned char* table = (const unsigned char*)(g_mainBase + kRvaNameTable);
    const unsigned char* entries = *(const unsigned char* const*)table;
    const unsigned count = *(const unsigned*)(table + 4);
    if (!entries || nameIndex >= count) {
        return false;
    }
    const unsigned char* entry =
        *(const unsigned char* const*)(entries + nameIndex * 4);
    if (!entry) {
        return false;
    }
    const char* text = (const char*)(entry + 0x10);
    size_t length = 0;
    while (length + 1 < outSize) {
        const char c = text[length];
        if (c == '\0') {
            break;
        }
        out[length++] = c;
    }
    out[length] = '\0';
    return length > 0;
}

bool ContainsNoCase(const char* text, const char* needle) {
    const size_t needleLength = strlen(needle);
    for (const char* p = text; *p; ++p) {
        size_t i = 0;
        while (i < needleLength && p[i]) {
            char a = p[i];
            char b = needle[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b) {
                break;
            }
            ++i;
        }
        if (i == needleLength) {
            return true;
        }
    }
    return false;
}

bool IsFoliageMeshName(const char* name) {
    static const char* const kKeywords[] = {
        "foliage", "weed", "palm", "cover", "vine", "plant", "bush", "grass",
        "ivy", "fern", "tree"
    };
    for (unsigned i = 0; i < sizeof(kKeywords) / sizeof(kKeywords[0]); ++i) {
        if (ContainsNoCase(name, kKeywords[i])) {
            return true;
        }
    }
    return false;
}

void* __fastcall StaticMeshProxyCtorDetour(void* self, void* unused,
                                           void* component, void* sceneInfo,
                                           void* arg3) {
    bool massiveParent = false;
    if (g_settings.enabled && component) {
        __try {
            const unsigned char* componentBytes = (const unsigned char*)component;
            const unsigned char* mesh =
                *(const unsigned char* const*)(componentBytes + 0x1f4);
            char meshName[64];
            const bool haveName =
                mesh && ReadObjectName(mesh, meshName, sizeof(meshName));
            if (g_settings.foliageUncull && haveName &&
                IsFoliageMeshName(meshName)) {
                *(float*)(componentBytes + 0xf8) = 0.0f;
                *(float*)(componentBytes + 0xfc) = 0.0f;
                if (sceneInfo) {
                    *(float*)((unsigned char*)sceneInfo + 0x88) = kNoDistanceCull;
                }
                static unsigned loggedFoliage = 0;
                if (loggedFoliage < 8) {
                    ++loggedFoliage;
                    Log(EE_LEVEL_INFO, "display: foliage uncull: %s "
                        "(component %08X) kept at all distances", meshName,
                        (unsigned)(uintptr_t)component);
                }
            }
            if (g_settings.massiveLodHighDetail) {
                const float massiveDistance =
                    *(const float*)(componentBytes + 0xf4);
                if (massiveDistance > 0.0f) {
                    massiveParent = true;
                    *(float*)(componentBytes + 0xf4) = kNoDistanceCull;
                    static unsigned loggedMassive = 0;
                    if (loggedMassive < 16) {
                        ++loggedMassive;
                        Log(EE_LEVEL_INFO, "display: Massive LOD high-detail: "
                            "%s (component %08X, stock switch %.0f) kept at "
                            "all distances",
                            haveName ? meshName : "(unnamed)",
                            (unsigned)(uintptr_t)component, massiveDistance);
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    if (g_realStaticMeshProxyCtor) {
        void* proxy = g_realStaticMeshProxyCtor(self, unused, component,
                                                sceneInfo, arg3);
        if (massiveParent && self) {
            __try {
                *(float*)((unsigned char*)self + 0x54) = kNoDistanceCull;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        return proxy;
    }
    return NULL;
}

bool InstallStaticMeshProxyHooks() {
    const bool foliage = g_settings.enabled && g_settings.foliageUncull;
    const bool massive = g_settings.enabled && g_settings.massiveLodHighDetail;
    if (!foliage && !massive) {
        Log(EE_LEVEL_INFO, "display: static-mesh proxy hooks off "
            "(FoliageUncull=0, MassiveLodHighDetail=0) - the game's stock "
            "foliage draw distances and Massive LOD swaps are left alone");
        return true;
    }
    if (!g_mainBase) {
        return false;
    }

    unsigned char* target = (unsigned char*)(g_mainBase + kRvaStaticMeshProxyCtor);
    static const unsigned char expected[7] = {
        0x6a, 0xff, 0x68, 0x76, 0x8f, 0x95, 0x01
    };
    for (int i = 0; i < 7; ++i) {
        if (target[i] != expected[i]) {
            Log(EE_LEVEL_WARN, "display: %08X does not start like the static-mesh "
                "proxy constructor this was written against - foliage draw "
                "distances and Massive LOD swaps are left untouched",
                (unsigned)(uintptr_t)target);
            return false;
        }
    }

    void* trampoline = hook::InstallJmpHook(target,
                                            (void*)&StaticMeshProxyCtorDetour,
                                            kStaticMeshProxyCtorBytes);
    if (!trampoline) {
        Log(EE_LEVEL_WARN, "display: could not hook the static-mesh proxy "
            "constructor - foliage draw distances and Massive LOD swaps are "
            "left untouched");
        return false;
    }
    g_realStaticMeshProxyCtor = (StaticMeshProxyCtorFn)trampoline;
    Log(EE_LEVEL_INFO, "display: static-mesh proxy ctor at %08X hooked "
        "(original %p); foliage uncull=%s; Massive LOD high-detail=%s",
        (unsigned)(uintptr_t)target, trampoline,
        foliage ? "on" : "off", massive ? "on" : "off");
    return true;
}

/* ---- hooks ---------------------------------------------------------------- */
bool g_insideCreateDevice = false;
bool g_insideReset = false;

/* A windowed swap chain presents into the window's client area. The game
   creates a fullscreen WS_POPUP window, so flipping Direct3D's Windowed flag
   alone leaves a fullscreen-looking window - which is why "windowed" appeared
   to do nothing. This gives it a normal frame and a client area exactly the
   backbuffer size. */
void ApplyWindowedStyle(HWND window, unsigned width, unsigned height) {
    if (!window || width == 0 || height == 0) {
        return;
    }
    const LONG style = GetWindowLongA(window, GWL_STYLE);
    const LONG wanted = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    const bool frameWrong = (style & WS_POPUP) != 0 || (style & WS_CAPTION) == 0;

    RECT client;
    const bool sizeWrong = !GetClientRect(window, &client) ||
        (unsigned)(client.right - client.left) != width ||
        (unsigned)(client.bottom - client.top) != height;
    if (!frameWrong && !sizeWrong) {
        return;
    }

    if (frameWrong) {
        SetWindowLongA(window, GWL_STYLE, wanted);
    }
    RECT frame = { 0, 0, (LONG)width, (LONG)height };
    AdjustWindowRect(&frame, wanted, FALSE);
    SetWindowPos(window, NULL, 0, 0, frame.right - frame.left,
                 frame.bottom - frame.top,
                 SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(window, SW_SHOW);
    ClipCursor(NULL);
    Log(EE_LEVEL_INFO, "display: window set to %ux%u with a normal frame", width,
        height);
}

/* The monitor the game window is on, in physical pixels. A borderless window
   uses the full monitor rect, not the work area, so the taskbar's strip is part
   of the picture and a resolution change never changes the window size. */
bool MonitorRect(HWND window, RECT* rect) {
    if (!window || !rect) {
        return false;
    }
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info;
    ZeroMemory(&info, sizeof(info));
    info.cbSize = sizeof(info);
    if (monitor && GetMonitorInfoA(monitor, &info)) {
        *rect = info.rcMonitor;
    } else {
        rect->left = 0;
        rect->top = 0;
        rect->right = GetSystemMetrics(SM_CXSCREEN);
        rect->bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    return rect->right > rect->left && rect->bottom > rect->top;
}

/* A windowed swap chain presents into the client area and Direct3D stretches
   the backbuffer to it. Keeping the client area at the full monitor while the
   backbuffer stays at the render resolution is therefore a borderless mode
   whose window size is independent of the resolution. */
HWND g_borderlessWindow = NULL;
WNDPROC g_borderlessOriginalProc = NULL;
void InstallBorderlessSubclass(HWND window);
LRESULT CALLBACK BorderlessWndProc(HWND window, UINT message, WPARAM wParam,
                                   LPARAM lParam);

void ApplyBorderlessStyle(HWND window, unsigned renderWidth,
                          unsigned renderHeight) {
    if (!window) {
        return;
    }
    InstallBorderlessSubclass(window);
    RECT target;
    if (!MonitorRect(window, &target)) {
        return;
    }

    const LONG wanted = WS_POPUP | WS_VISIBLE;
    const LONG style = GetWindowLongA(window, GWL_STYLE);
    const bool styleWrong = (style & WS_POPUP) == 0 ||
                            (style & WS_CAPTION) != 0 ||
                            (style & WS_THICKFRAME) != 0;

    RECT current;
    const bool rectWrong = !GetWindowRect(window, &current) ||
        current.left != target.left || current.top != target.top ||
        (current.right - current.left) != (target.right - target.left) ||
        (current.bottom - current.top) != (target.bottom - target.top);
    if (!styleWrong && !rectWrong) {
        return;
    }

    if (styleWrong) {
        SetWindowLongA(window, GWL_STYLE, wanted);
    }
    SetWindowPos(window, NULL, target.left, target.top,
                 target.right - target.left, target.bottom - target.top,
                 SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    ClipCursor(NULL);

    /* Correcting a fight every frame would fill the log; report it at most
       every five seconds, which is enough to see whether it is still happening. */
    static DWORD lastLog = 0;
    const DWORD now = GetTickCount();
    if (now - lastLog > 5000) {
        lastLog = now;
        Log(EE_LEVEL_INFO, "display: borderless window %ux%u at %ld,%ld "
            "(render %ux%u)", (unsigned)(target.right - target.left),
            (unsigned)(target.bottom - target.top), target.left, target.top,
            renderWidth, renderHeight);
    }
}

/* The game re-applies its own frame and size on level loads and focus changes;
   correcting it once a second leaves a title bar flashing in between. This
   subclass stops the changes before Windows applies them: the style is always
   a popup, the window position and size are always the monitor, and the window
   is topmost only while the game is the active application, so the taskbar is
   covered in play and available when the player alt-tabs away. */
LRESULT CALLBACK BorderlessWndProc(HWND window, UINT message, WPARAM wParam,
                                   LPARAM lParam) {
    switch (message) {
        case WM_STYLECHANGING:
            if (wParam == GWL_STYLE && lParam) {
                STYLESTRUCT* style = (STYLESTRUCT*)lParam;
                style->styleNew = WS_POPUP | WS_VISIBLE;
            }
            break;

        case WM_NCCALCSIZE:
            /* No non-client area, whatever style the game tried to apply. */
            if (wParam) {
                return 0;
            }
            break;

        case WM_WINDOWPOSCHANGING: {
            WINDOWPOS* position = (WINDOWPOS*)lParam;
            RECT target;
            if (position && !IsIconic(window) &&
                !(position->flags & SWP_HIDEWINDOW) &&
                MonitorRect(window, &target)) {
                if (!(position->flags & SWP_NOMOVE)) {
                    position->x = target.left;
                    position->y = target.top;
                }
                if (!(position->flags & SWP_NOSIZE)) {
                    position->cx = target.right - target.left;
                    position->cy = target.bottom - target.top;
                }
            }
            break;
        }

        case WM_ACTIVATEAPP:
            if (wParam) {
                SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            } else {
                SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            break;

        case WM_GETMINMAXINFO: {
            MINMAXINFO* info = (MINMAXINFO*)lParam;
            RECT target;
            if (info && MonitorRect(window, &target)) {
                info->ptMaxTrackSize.x = target.right - target.left;
                info->ptMaxTrackSize.y = target.bottom - target.top;
            }
            break;
        }

        case WM_NCDESTROY:
            if (g_borderlessOriginalProc) {
                SetWindowLongPtrA(window, GWLP_WNDPROC,
                                  (LONG_PTR)g_borderlessOriginalProc);
            }
            g_borderlessWindow = NULL;
            g_borderlessOriginalProc = NULL;
            break;
    }

    if (g_borderlessOriginalProc) {
        return CallWindowProcA(g_borderlessOriginalProc, window, message,
                               wParam, lParam);
    }
    return DefWindowProcA(window, message, wParam, lParam);
}

void InstallBorderlessSubclass(HWND window) {
    if (!window) {
        return;
    }
    WNDPROC current = (WNDPROC)GetWindowLongPtrA(window, GWLP_WNDPROC);
    if (current == BorderlessWndProc) {
        g_borderlessWindow = window;
        return;
    }
    /* Install once per window. Re-subclassing a procedure that may itself call
       the previous one would make the chain call back into this global original
       pointer and recurse. If the game ever replaces its procedure, the
       once-a-second Present check still restores the style and rect. */
    if (g_borderlessWindow == window) {
        return;
    }

    g_borderlessWindow = window;
    g_borderlessOriginalProc = current;
    SetWindowLongPtrA(window, GWLP_WNDPROC, (LONG_PTR)BorderlessWndProc);
    Log(EE_LEVEL_INFO, "display: borderless window subclass installed "
        "(previous procedure %p)", (void*)current);

    /* If the subclass was installed after the game was already active, no
       WM_ACTIVATEAPP will arrive, so cover the taskbar now. */
    if (GetForegroundWindow() == window) {
        SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

void HookDevice(IDirect3DDevice9* device);

/* Re-reads the real backbuffer format after CreateDevice/Reset. The 10-bit
   dither shader blobs are only selected while this reports A2R10G10B10, so a
   refused 10-bit request falls back cleanly to the 8-bit blobs. */
void UpdateTenBitState(IDirect3DDevice9* device, const char* where) {
    bool active = false;
    D3DFORMAT format = D3DFMT_UNKNOWN;
    IDirect3DSurface9* surface = NULL;
    if (device &&
        SUCCEEDED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &surface)) &&
        surface) {
        D3DSURFACE_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        if (SUCCEEDED(surface->GetDesc(&desc))) {
            format = desc.Format;
            active = format == D3DFMT_A2R10G10B10;
        }
        surface->Release();
    }
    if (g_settings.enabled && g_settings.tenBitOutput) {
        Log(active ? EE_LEVEL_INFO : EE_LEVEL_WARN,
            "display: %s: backbuffer format=%u (35 = A2R10G10B10), 10-bit SDR "
            "output %s", where, (unsigned)format,
            active ? "active" : "unavailable (8-bit fallback)");
    }
    g_tenBitActive = active;
}

HRESULT STDMETHODCALLTYPE CreateDeviceDetour(IDirect3D9* self, UINT adapter,
                                             D3DDEVTYPE type, HWND window,
                                             DWORD behaviorFlags,
                                             D3DPRESENT_PARAMETERS* parameters,
                                             IDirect3DDevice9** device) {
    if (g_insideCreateDevice) {
        Log(EE_LEVEL_ERROR, "display: CreateDevice re-entered - the recorded "
            "original is our own detour. Refusing to recurse.");
        return D3DERR_INVALIDCALL;
    }
    if (!g_realCreateDevice) {
        Log(EE_LEVEL_ERROR, "display: CreateDevice called but the real function "
            "was never recorded. Returning D3DERR_INVALIDCALL.");
        return D3DERR_INVALIDCALL;
    }

    g_insideCreateDevice = true;

    /* The game's own parameters, kept so that a refused setting can be undone
       without leaving the game unable to start. */
    D3DPRESENT_PARAMETERS requestedParameters;
    ZeroMemory(&requestedParameters, sizeof(requestedParameters));
    bool adjusted = false;

    if (g_settings.enabled && parameters) {
        requestedParameters = *parameters;

        DescribeParameters("device creation requested", parameters);
        adjusted = ApplyDisplaySettings(self, adapter, parameters, "device creation");
        if (g_settings.tenBitOutput) {
            D3DDISPLAYMODE desktop;
            ZeroMemory(&desktop, sizeof(desktop));
            if (!parameters->Windowed) {
                Log(EE_LEVEL_WARN, "display: TenBitOutput=1 is only wired for "
                    "windowed/borderless mode - keeping the game's 8-bit "
                    "backbuffer in exclusive fullscreen");
            } else if (FAILED(self->GetAdapterDisplayMode(adapter, &desktop))) {
                Log(EE_LEVEL_WARN, "display: TenBitOutput: could not read the "
                    "desktop mode - keeping the game's 8-bit backbuffer");
            } else if (FAILED(self->CheckDeviceType(
                           adapter, type, desktop.Format,
                           D3DFMT_A2R10G10B10, TRUE))) {
                Log(EE_LEVEL_WARN, "display: TenBitOutput: an A2R10G10B10 "
                    "windowed backbuffer is not supported over adapter format "
                    "%u - keeping the game's 8-bit backbuffer",
                    (unsigned)desktop.Format);
            } else if (parameters->BackBufferFormat != D3DFMT_A2R10G10B10) {
                Log(EE_LEVEL_INFO, "display: TenBitOutput: backbuffer format "
                    "%u -> D3DFMT_A2R10G10B10 (35)",
                    (unsigned)parameters->BackBufferFormat);
                parameters->BackBufferFormat = D3DFMT_A2R10G10B10;
                adjusted = true;
            }
        }
        if (adjusted) {
            Log(EE_LEVEL_INFO, "display: device creation adjusted");
        }
        DescribeParameters("device creation applied", parameters);

        g_activeWidth = parameters->BackBufferWidth;
        g_activeHeight = parameters->BackBufferHeight;
    }

    if (g_settings.enabled && parameters) {
        g_activeWindowed = parameters->Windowed != FALSE;
        HWND target = parameters->hDeviceWindow ? parameters->hDeviceWindow : window;
        if (g_activeWindowed) {
            if (WantsBorderless()) {
                ApplyBorderlessStyle(target, WindowOutputWidth(), WindowOutputHeight());
            } else if (g_settings.fullscreen == 0) {
                ApplyWindowedStyle(target, WindowOutputWidth(), WindowOutputHeight());
            }
        }
    }

    HRESULT result = g_realCreateDevice(self, adapter, type, window, behaviorFlags,
                                        parameters, device);

    /* A display setting the driver will not accept must not cost the player the
       game. Put the game's own parameters back and create the device with those,
       so the worst case is the setting being ignored and a loud line in the log. */
    if (FAILED(result) && adjusted) {
        Log(EE_LEVEL_WARN, "display: CreateDevice failed (0x%08X) with the settings "
            "from display.ini - retrying with the game's own.", (unsigned)result);

        *parameters = requestedParameters;
        g_activeWidth = requestedParameters.BackBufferWidth;
        g_activeHeight = requestedParameters.BackBufferHeight;
        g_activeWindowed = requestedParameters.Windowed != FALSE;
        if (device) {
            *device = NULL;
        }

        result = g_realCreateDevice(self, adapter, type, window, behaviorFlags,
                                    parameters, device);
        if (SUCCEEDED(result)) {
            Log(EE_LEVEL_WARN, "display: the game started with its own display "
                "settings. The values in display.ini were refused - check them.");
        } else {
            Log(EE_LEVEL_ERROR, "display: CreateDevice failed again (0x%08X) with the "
                "game's own settings too.", (unsigned)result);
        }
    }

    /* Last resort: even the game's own parameters can be an impossible
       fullscreen mode - a menu pick above the panel is written back to the ini
       and read again at the next boot. A windowed device at the desktop size is
       accepted by every driver, so the player still gets into the game instead
       of the process dying before a window appears. */
    if (FAILED(result) && g_d3d9) {
        D3DDISPLAYMODE desktop;
        ZeroMemory(&desktop, sizeof(desktop));
        if (SUCCEEDED(g_d3d9->GetAdapterDisplayMode(adapter, &desktop)) &&
            desktop.Width > 0 && desktop.Height > 0) {
            D3DPRESENT_PARAMETERS safe;
            ZeroMemory(&safe, sizeof(safe));
            if (parameters) {
                safe = *parameters;
            }
            safe.Windowed = TRUE;
            safe.BackBufferWidth = desktop.Width;
            safe.BackBufferHeight = desktop.Height;
            safe.BackBufferCount = 1;
            safe.FullScreen_RefreshRateInHz = 0;
            safe.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
            Log(EE_LEVEL_WARN, "display: no requested mode could be created - "
                "retrying as a %ux%u windowed device so the game can start.",
                desktop.Width, desktop.Height);
            if (device) {
                *device = NULL;
            }
            result = g_realCreateDevice(self, adapter, type, window,
                                        behaviorFlags, &safe, device);
            if (SUCCEEDED(result)) {
                if (parameters) {
                    *parameters = safe;
                }
                g_activeWidth = safe.BackBufferWidth;
                g_activeHeight = safe.BackBufferHeight;
                g_activeWindowed = true;
                HWND target = safe.hDeviceWindow ? safe.hDeviceWindow : window;
                if (g_settings.enabled) {
                    if (WantsBorderless()) {
                        ApplyBorderlessStyle(target, WindowOutputWidth(), WindowOutputHeight());
                    } else {
                        ApplyWindowedStyle(target, WindowOutputWidth(), WindowOutputHeight());
                    }
                }
                Log(EE_LEVEL_WARN, "display: started windowed at the desktop size "
                    "because no usable fullscreen mode was available.");
            }
        }
    }

    g_insideCreateDevice = false;

    if (FAILED(result)) {
        if (!adjusted) {
            Log(EE_LEVEL_WARN, "display: CreateDevice failed (0x%08X)", (unsigned)result);
        }
        return result;
    }

    if (device && *device) {
        D3DDISPLAYMODE mode;
        ZeroMemory(&mode, sizeof(mode));
        if (SUCCEEDED((*device)->GetDisplayMode(0, &mode))) {
            Log(EE_LEVEL_INFO, "display: device created, displaying %ux%u @%uHz",
                mode.Width, mode.Height, mode.RefreshRate);
        }
        UpdateTenBitState(*device, "device creation");

        HookDevice(*device);
    }
    return result;
}

void MsaaReleaseAll();
void MsaaFlushResolves(IDirect3DDevice9* device);
extern unsigned g_msaaColorResolveCount;

HRESULT STDMETHODCALLTYPE ResetDetour(IDirect3DDevice9* self,
                                      D3DPRESENT_PARAMETERS* parameters) {
    if (g_insideReset) {
        Log(EE_LEVEL_ERROR, "display: Reset re-entered - the recorded original is "
            "our own detour. Refusing to recurse.");
        return D3DERR_INVALIDCALL;
    }
    if (!g_realReset) {
        Log(EE_LEVEL_ERROR, "display: Reset called but the real function was "
            "never recorded. Returning D3DERR_INVALIDCALL.");
        return D3DERR_INVALIDCALL;
    }

    g_insideReset = true;

    if (g_settings.enabled && parameters) {
        DescribeParameters("reset requested", parameters);
        ApplyResetSettings(self, parameters, "the game");
        if (g_settings.tenBitOutput && g_tenBitActive && parameters->Windowed &&
            parameters->BackBufferFormat != D3DFMT_A2R10G10B10) {
            Log(EE_LEVEL_INFO, "display: TenBitOutput: reset backbuffer format "
                "%u -> D3DFMT_A2R10G10B10 (35)",
                (unsigned)parameters->BackBufferFormat);
            parameters->BackBufferFormat = D3DFMT_A2R10G10B10;
        }
        DescribeParameters("reset applied", parameters);

        g_activeWidth = parameters->BackBufferWidth;
        g_activeHeight = parameters->BackBufferHeight;
    }

    if (g_settings.enabled && parameters) {
        g_activeWindowed = parameters->Windowed != FALSE;
        HWND target = parameters->hDeviceWindow;
        if (g_activeWindowed) {
            if (WantsBorderless()) {
                ApplyBorderlessStyle(target, WindowOutputWidth(), WindowOutputHeight());
            } else if (g_settings.fullscreen == 0) {
                ApplyWindowedStyle(target, WindowOutputWidth(), WindowOutputHeight());
            }
        }
    }

    /* DEFAULT-pool shadow-blur targets must be gone before Reset. */
    ReleaseShadowBlurTextures();
    MsaaReleaseAll();

    const HRESULT result = g_realReset(self, parameters);
    g_insideReset = false;
    if (SUCCEEDED(result)) {
        UpdateTenBitState(self, "reset");
        /* D3D9 shader objects survive Reset (they are not default-pool
           resources). Keep the post-shader registry, otherwise the tonemap
           constant stops being injected after an alt-tab or resolution change.
           The other lists are re-registered as their objects are created. */
        g_shadowShaderCount = 0;
        g_bloomShaderCount = 0;
        g_motionShaderCount = 0;
        g_worldShadowShader = NULL;
        g_shadowBlurArmed = false;
    }

    Log(SUCCEEDED(result) ? EE_LEVEL_INFO : EE_LEVEL_WARN,
        "display: Reset -> 0x%08X", (unsigned)result);
    return result;
}

/* ---- in-game motion blur persistence -------------------------------------
   The in-game DISPLAY OPTIONS screen changes the engine's MotionBlur switch
   through `SCALE SET MotionBlur ...` (FSystemSettings::MotionBlur, globals +
   0x2034474). The user MonkeyEngine.ini is ReadOnly so the game cannot save
   that change; without persisting it the next launch seeds MotionBlur from the
   stale ini value and the blur returns behind the menu's back. */
const uintptr_t kRvaEngineMotionBlur = 0x2034474;

bool WriteWholeFile(const char* path, const std::vector<char>& data,
                    bool createNew);

bool WriteUserIniMotionBlur(bool enabled) {
    char documents[MAX_PATH] = {0};
    if (FAILED(SHGetFolderPathA(NULL, CSIDL_PERSONAL, NULL, 0, documents))) {
        return false;
    }
    char path[MAX_PATH];
    sprintf_s(path, sizeof(path),
              "%s\\My Games\\UnrealEngine3\\MonkeyGame\\Config\\MonkeyEngine.ini",
              documents);
    HANDLE h = CreateFileA(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 ||
        size.QuadPart > 2 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    std::vector<char> data((size_t)size.QuadPart);
    DWORD got = 0;
    const bool readOk =
        ReadFile(h, data.data(), (DWORD)data.size(), &got, NULL) != 0 &&
        got == (DWORD)data.size();
    CloseHandle(h);
    if (!readOk) {
        return false;
    }
    const char* desired = enabled ? "MotionBlur=True" : "MotionBlur=False";
    const size_t desiredLen = strlen(desired);
    std::vector<char> out;
    out.reserve(data.size() + 32);
    bool inSystemSettings = false;
    bool found = false;
    bool changed = false;
    /* Where to add the key if [SystemSettings] has none, and how. */
    bool sectionSeen = false;
    size_t insertAt = 0;
    bool insertNeedsLeadingNewline = false;
    const char* insertNewline = "\r\n";
    size_t pos = 0;
    while (pos < data.size()) {
        size_t eol = pos;
        while (eol < data.size() && data[eol] != '\n') {
            ++eol;
        }
        size_t contentEnd = eol;
        if (contentEnd > pos && data[contentEnd - 1] == '\r') {
            --contentEnd;
        }
        const size_t lineLen = contentEnd - pos;
        if (lineLen >= 1 && data[pos] == '[') {
            inSystemSettings =
                lineLen == strlen("[SystemSettings]") &&
                _strnicmp(data.data() + pos, "[SystemSettings]", lineLen) == 0;
            if (inSystemSettings && !sectionSeen) {
                sectionSeen = true;
                const size_t copyEnd = (eol < data.size()) ? eol + 1 : data.size();
                insertAt = out.size() + (copyEnd - pos);
                insertNeedsLeadingNewline = eol >= data.size();
                insertNewline = (contentEnd < eol && data[contentEnd] == '\r')
                                    ? "\r\n" : "\n";
            }
        } else if (inSystemSettings && lineLen >= 11 &&
                   _strnicmp(data.data() + pos, "MotionBlur=", 11) == 0) {
            found = true;
            const bool same = lineLen == desiredLen &&
                              strncmp(data.data() + pos, desired,
                                      desiredLen) == 0;
            if (!same) {
                out.insert(out.end(), desired, desired + desiredLen);
                if (eol < data.size()) {
                    /* Keep the line ending (including the LF) so the next
                       line does not get glued onto this one. */
                    out.insert(out.end(), data.begin() + contentEnd,
                               data.begin() + eol + 1);
                }
                changed = true;
                pos = (eol < data.size()) ? eol + 1 : data.size();
                continue;
            }
        }
        out.insert(out.end(), data.begin() + pos,
                   data.begin() + (eol < data.size() ? eol + 1 : data.size()));
        pos = (eol < data.size()) ? eol + 1 : data.size();
    }
    if (!found) {
        if (!sectionSeen) {
            /* Not guessing: without a [SystemSettings] section the file is not
               a MonkeyEngine.ini we understand. Report failure so the caller
               does not record the setting as synced. */
            Log(EE_LEVEL_WARN, "display: user MonkeyEngine.ini has no "
                "[SystemSettings] section; motion blur was not persisted");
            return false;
        }
        std::string line;
        if (insertNeedsLeadingNewline) {
            line += insertNewline;
        }
        line += desired;
        line += insertNewline;
        out.insert(out.begin() + insertAt, line.begin(), line.end());
        changed = true;
    }
    if (!changed) {
        return true;
    }
    const bool wrote = WriteWholeFile(path, out, false);
    if (wrote) {
        Log(EE_LEVEL_INFO,
            "display: in-game motion blur %s; persisted to the user "
            "MonkeyEngine.ini",
            enabled ? "ON (HQ replacement)" : "OFF");
    } else {
        Log(EE_LEVEL_WARN,
            "display: could not persist in-game motion blur to "
            "MonkeyEngine.ini");
    }
    return wrote;
}

/* ---- user MonkeyEngine.ini overrides -------------------------------------
   Applied before the game reads its config:
   - [Engine.Engine] bSmoothFrameRate=False / MaxSmoothedFrameRate=300: a stock
     user config has TRUE/62 and UE3 sleeps frames toward that ceiling. The
     patch owns the cap (framecap.ini, panel Display page), so disable the
     engine smoothing; a fresh install seeds the user config from the game's
     shipped MonkeyEngine.ini so the first session is already unlocked.
   - AllowD3D10 is left to the player. When D3D10 is enabled, the D3D10 HUD
     fix (d3d10_hud_fix.inc) keeps the HUD on an LDR overlay instead of
     letting the HDR tonemap blow it out (GitHub issue #1). */
bool g_engineIniOverridesApplied = false;

bool UserEngineIniPath(char* path, size_t pathSize) {
    char documents[MAX_PATH] = {0};
    if (FAILED(SHGetFolderPathA(NULL, CSIDL_PERSONAL, NULL, 0, documents))) {
        return false;
    }
    sprintf_s(path, pathSize,
              "%s\\My Games\\UnrealEngine3\\MonkeyGame\\Config\\MonkeyEngine.ini",
              documents);
    return true;
}

bool GameEngineIniPath(char* path, size_t pathSize) {
    char exe[MAX_PATH] = {0};
    if (!GetModuleFileNameA(NULL, exe, MAX_PATH)) {
        return false;
    }
    char* slash = strrchr(exe, '\\');
    if (!slash) {
        return false;
    }
    *slash = 0;
    sprintf_s(path, pathSize,
              "%s\\..\\..\\MonkeyGame\\Config\\MonkeyEngine.ini", exe);
    return true;
}

bool EnsureParentDirectories(const char* path) {
    char buffer[MAX_PATH];
    if (!path || strlen(path) >= sizeof(buffer)) {
        return false;
    }
    strcpy_s(buffer, sizeof(buffer), path);
    char* slash = strrchr(buffer, '\\');
    if (!slash) {
        return false;
    }
    *slash = 0;
    for (char* cursor = buffer; *cursor; ++cursor) {
        if (*cursor == '\\' && cursor != buffer && cursor[-1] != ':') {
            *cursor = 0;
            if (!CreateDirectoryA(buffer, NULL) &&
                GetLastError() != ERROR_ALREADY_EXISTS) {
                *cursor = '\\';
                return false;
            }
            *cursor = '\\';
        }
    }
    if (!CreateDirectoryA(buffer, NULL) &&
        GetLastError() != ERROR_ALREADY_EXISTS) {
        return false;
    }
    return true;
}

bool ReadWholeFile(const char* path, std::vector<char>& data) {
    HANDLE h = CreateFileA(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 ||
        size.QuadPart > 2 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    data.resize((size_t)size.QuadPart);
    DWORD got = 0;
    const bool ok = ReadFile(h, data.data(), (DWORD)data.size(), &got, NULL) != 0 &&
                    got == (DWORD)data.size();
    CloseHandle(h);
    return ok;
}

/* Writes `data` to a temporary file beside `path`, flushes it, then swaps it
   in, so a crash or a full disk cannot leave the user's config truncated: the
   original stays intact until the complete replacement exists. A ReadOnly
   attribute (the tuned user MonkeyEngine.ini is ReadOnly on purpose) is
   cleared for the swap and put back afterwards, including on failure.
   createNew refuses to touch a file that already exists. */
bool WriteWholeFile(const char* path, const std::vector<char>& data,
                    bool createNew) {
    const DWORD attrs = GetFileAttributesA(path);
    const bool existed = attrs != INVALID_FILE_ATTRIBUTES;
    if (createNew && existed) {
        return false;
    }

    char temp[MAX_PATH + 32];
    if (sprintf_s(temp, sizeof(temp), "%s.ee-%lu.tmp", path,
                  (unsigned long)GetCurrentProcessId()) < 0) {
        return false;
    }

    bool wrote = false;
    HANDLE w = CreateFileA(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (w != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        wrote = (data.empty() ||
                 WriteFile(w, data.data(), (DWORD)data.size(), &written, NULL)) &&
                written == (DWORD)data.size() && FlushFileBuffers(w);
        CloseHandle(w);
    }
    if (!wrote) {
        DeleteFileA(temp);
        return false;
    }

    bool replaced = false;
    if (!existed) {
        /* No original to protect; the move fails if the file appeared in the
           meantime, which is what createNew wants. */
        replaced = MoveFileExA(temp, path, MOVEFILE_WRITE_THROUGH) != FALSE;
    } else {
        const bool wasReadOnly = (attrs & FILE_ATTRIBUTE_READONLY) != 0;
        if (wasReadOnly) {
            SetFileAttributesA(path, attrs & ~FILE_ATTRIBUTE_READONLY);
        }
        replaced = ReplaceFileA(path, temp, NULL,
                                REPLACEFILE_IGNORE_MERGE_ERRORS, NULL, NULL) != FALSE;
        if (!replaced) {
            replaced = MoveFileExA(temp, path,
                                   MOVEFILE_REPLACE_EXISTING |
                                       MOVEFILE_WRITE_THROUGH) != FALSE;
        }
        if (wasReadOnly) {
            SetFileAttributesA(path, attrs);
        }
    }
    if (!replaced) {
        DeleteFileA(temp);
    }
    return replaced;
}

bool IsEngineSmoothingDisabled(const std::vector<char>& data) {
    const char* section = "[Engine.Engine]";
    const char* key = "bSmoothFrameRate";
    const size_t sectionLen = strlen(section);
    const size_t keyLen = strlen(key);
    bool inEngine = false;
    size_t pos = 0;
    while (pos < data.size()) {
        size_t eol = pos;
        while (eol < data.size() && data[eol] != '\n') {
            ++eol;
        }
        size_t contentEnd = eol;
        if (contentEnd > pos && data[contentEnd - 1] == '\r') {
            --contentEnd;
        }
        const size_t lineLen = contentEnd - pos;
        if (lineLen && data[pos] == '[') {
            inEngine = lineLen == sectionLen &&
                       _strnicmp(data.data() + pos, section, sectionLen) == 0;
        } else if (inEngine && lineLen > keyLen &&
                   _strnicmp(data.data() + pos, key, keyLen) == 0 &&
                   data[pos + keyLen] == '=') {
            size_t valueStart = pos + keyLen + 1;
            while (valueStart < contentEnd &&
                   (data[valueStart] == ' ' || data[valueStart] == '\t')) {
                ++valueStart;
            }
            size_t valueEnd = contentEnd;
            while (valueEnd > valueStart &&
                   (data[valueEnd - 1] == ' ' || data[valueEnd - 1] == '\t')) {
                --valueEnd;
            }
            const std::string value(data.data() + valueStart,
                                    valueEnd - valueStart);
            if (_stricmp(value.c_str(), "false") == 0 ||
                value == "0") {
                return true;
            }
            return false;
        }
        pos = (eol < data.size()) ? eol + 1 : data.size();
    }
    return false;
}

bool DisableEngineSmoothingInText(std::vector<char>& data) {
    const char* section = "[Engine.Engine]";
    const char* smoothKey = "bSmoothFrameRate";
    const char* maxKey = "MaxSmoothedFrameRate";
    const char* desiredSmooth = "bSmoothFrameRate=False";
    const char* desiredMax = "MaxSmoothedFrameRate=300";
    const size_t sectionLen = strlen(section);
    const size_t smoothKeyLen = strlen(smoothKey);
    const size_t maxKeyLen = strlen(maxKey);

    const char* newline = "\r\n";
    for (size_t i = 0; i < data.size(); ++i) {
        if (data[i] == '\n' && (i == 0 || data[i - 1] != '\r')) {
            newline = "\n";
            break;
        }
    }
    const size_t newlineLen = strlen(newline);

    std::vector<char> out;
    out.reserve(data.size() + 96);
    bool inEngine = false;
    bool engineSeen = false;
    bool sawSmooth = false;
    bool sawMax = false;
    bool changed = false;
    auto appendMissing = [&]() {
        if (!inEngine) {
            return;
        }
        if (!sawSmooth) {
            if (!out.empty() && out.back() != '\n') {
                out.push_back('\n');
            }
            out.insert(out.end(), desiredSmooth,
                       desiredSmooth + strlen(desiredSmooth));
            out.insert(out.end(), newline, newline + newlineLen);
            sawSmooth = true;
            changed = true;
        }
        if (!sawMax) {
            if (!out.empty() && out.back() != '\n') {
                out.push_back('\n');
            }
            out.insert(out.end(), desiredMax, desiredMax + strlen(desiredMax));
            out.insert(out.end(), newline, newline + newlineLen);
            sawMax = true;
            changed = true;
        }
    };

    size_t pos = 0;
    while (pos < data.size()) {
        size_t eol = pos;
        while (eol < data.size() && data[eol] != '\n') {
            ++eol;
        }
        size_t contentEnd = eol;
        if (contentEnd > pos && data[contentEnd - 1] == '\r') {
            --contentEnd;
        }
        const size_t lineLen = contentEnd - pos;
        const bool isSection = lineLen && data[pos] == '[';
        if (isSection) {
            if (inEngine) {
                appendMissing();
            }
            inEngine = lineLen == sectionLen &&
                       _strnicmp(data.data() + pos, section, sectionLen) == 0;
            if (inEngine) {
                engineSeen = true;
            }
            out.insert(out.end(), data.begin() + pos,
                       data.begin() + (eol < data.size() ? eol + 1
                                                         : data.size()));
        } else if (inEngine && lineLen > smoothKeyLen &&
                   _strnicmp(data.data() + pos, smoothKey, smoothKeyLen) == 0 &&
                   data[pos + smoothKeyLen] == '=') {
            out.insert(out.end(), desiredSmooth,
                       desiredSmooth + strlen(desiredSmooth));
            if (eol < data.size()) {
                out.insert(out.end(), data.begin() + contentEnd,
                           data.begin() + eol + 1);
            }
            sawSmooth = true;
            changed = true;
        } else if (inEngine && lineLen > maxKeyLen &&
                   _strnicmp(data.data() + pos, maxKey, maxKeyLen) == 0 &&
                   data[pos + maxKeyLen] == '=') {
            out.insert(out.end(), desiredMax, desiredMax + strlen(desiredMax));
            if (eol < data.size()) {
                out.insert(out.end(), data.begin() + contentEnd,
                           data.begin() + eol + 1);
            }
            sawMax = true;
            changed = true;
        } else {
            out.insert(out.end(), data.begin() + pos,
                       data.begin() + (eol < data.size() ? eol + 1
                                                         : data.size()));
        }
        pos = (eol < data.size()) ? eol + 1 : data.size();
    }
    if (inEngine) {
        appendMissing();
    }
    if (!engineSeen) {
        if (!out.empty() && out.back() != '\n') {
            out.push_back('\n');
        }
        const char* block = "[Engine.Engine]\r\nbSmoothFrameRate=False\r\n"
                            "MaxSmoothedFrameRate=300\r\n";
        out.insert(out.end(), block, block + strlen(block));
        changed = true;
    }
    if (changed) {
        data.swap(out);
    }
    return changed;
}

bool IsIniBoolOff(const char* data, size_t valueStart, size_t valueEnd) {
    while (valueStart < valueEnd &&
           (data[valueStart] == ' ' || data[valueStart] == '\t')) {
        ++valueStart;
    }
    while (valueEnd > valueStart &&
           (data[valueEnd - 1] == ' ' || data[valueEnd - 1] == '\t')) {
        --valueEnd;
    }
    const size_t len = valueEnd - valueStart;
    if (len == 5 && _strnicmp(data + valueStart, "false", 5) == 0) {
        return true;
    }
    return len == 1 && data[valueStart] == '0';
}

/* True when [SystemSettings] has an AllowD3D10 line whose value would enable
   the native D3D10 renderer (True/1 or anything other than False/0). A missing
   key leaves the game default (False). */
bool IsD3D10EnabledInText(const std::vector<char>& data) {
    const char* section = "[SystemSettings]";
    const char* key = "AllowD3D10";
    const size_t sectionLen = strlen(section);
    const size_t keyLen = strlen(key);
    bool inSystemSettings = false;
    size_t pos = 0;
    while (pos < data.size()) {
        size_t eol = pos;
        while (eol < data.size() && data[eol] != '\n') {
            ++eol;
        }
        size_t contentEnd = eol;
        if (contentEnd > pos && data[contentEnd - 1] == '\r') {
            --contentEnd;
        }
        const size_t lineLen = contentEnd - pos;
        if (lineLen && data[pos] == '[') {
            inSystemSettings =
                lineLen == sectionLen &&
                _strnicmp(data.data() + pos, section, sectionLen) == 0;
        } else if (inSystemSettings && lineLen > keyLen &&
                   _strnicmp(data.data() + pos, key, keyLen) == 0 &&
                   data[pos + keyLen] == '=') {
            return !IsIniBoolOff(data.data(), pos + keyLen + 1, contentEnd);
        }
        pos = (eol < data.size()) ? eol + 1 : data.size();
    }
    return false;
}

void ApplyUserEngineIniOverrides() {
    if (g_engineIniOverridesApplied) {
        return;
    }
    /* Called from every Present until it succeeds. Space failed attempts out
       and give up after a few, instead of re-reading and re-logging the file
       every frame when it is missing or locked. */
    static unsigned attempts = 0;
    static DWORD lastAttempt = 0;
    const unsigned kMaxAttempts = 10;
    if (attempts >= kMaxAttempts) {
        static bool loggedGaveUp = false;
        if (!loggedGaveUp) {
            loggedGaveUp = true;
            Log(EE_LEVEL_WARN, "display: user MonkeyEngine.ini: giving up "
                "after %u attempts; the engine frame-rate unlock was not "
                "applied", kMaxAttempts);
        }
        return;
    }
    const DWORD now = GetTickCount();
    if (attempts > 0 && now - lastAttempt < 5000) {
        return;
    }
    lastAttempt = now;
    ++attempts;
    char path[MAX_PATH];
    if (!UserEngineIniPath(path, sizeof(path))) {
        Log(EE_LEVEL_WARN, "display: user MonkeyEngine.ini: could not resolve "
            "the user Documents folder");
        return;
    }
    std::vector<char> data;
    if (!ReadWholeFile(path, data)) {
        char gamePath[MAX_PATH];
        if (!GameEngineIniPath(gamePath, sizeof(gamePath)) ||
            !ReadWholeFile(gamePath, data)) {
            Log(EE_LEVEL_WARN, "display: user MonkeyEngine.ini: not present yet "
                "and the game config could not be read; will retry");
            return;
        }
        DisableEngineSmoothingInText(data);
        if (!EnsureParentDirectories(path) ||
            !WriteWholeFile(path, data, true)) {
            Log(EE_LEVEL_WARN, "display: user MonkeyEngine.ini: could not seed "
                "the user config");
            return;
        }
        /* Freeze the seeded file like the tuned user configs: on a fresh
           first run the engine recreates a writable user config from its
           shipped defaults and would throw the overrides away. */
        const DWORD seededAttrs = GetFileAttributesA(path);
        if (seededAttrs != INVALID_FILE_ATTRIBUTES) {
            SetFileAttributesA(path, seededAttrs | FILE_ATTRIBUTE_READONLY);
        }
        g_engineIniOverridesApplied = true;
        Log(EE_LEVEL_INFO, "display: user MonkeyEngine.ini: seeded from the "
            "game default with bSmoothFrameRate=False, "
            "MaxSmoothedFrameRate=300 (read-only)");
        return;
    }
    if (IsEngineSmoothingDisabled(data)) {
        g_engineIniOverridesApplied = true;
        Log(EE_LEVEL_INFO, "display: user MonkeyEngine.ini already has "
            "bSmoothFrameRate=False");
        return;
    }
    if (!DisableEngineSmoothingInText(data) ||
        !WriteWholeFile(path, data, false)) {
        Log(EE_LEVEL_WARN, "display: user MonkeyEngine.ini: could not write "
            "bSmoothFrameRate=False to the user config");
        return;
    }
    g_engineIniOverridesApplied = true;
    Log(EE_LEVEL_INFO, "display: user MonkeyEngine.ini updated: "
        "bSmoothFrameRate=False, MaxSmoothedFrameRate=300");
}

void PollInGameMotionBlur();

#include "d3d10_hud_fix.inc"

void PollInGameMotionBlur() {
    static int lastValue = -1;
    if (!g_mainBase) {
        return;
    }
    int normalized = *(const int*)(g_mainBase + kRvaEngineMotionBlur) != 0
                         ? 1
                         : 0;
    if (lastValue < 0) {
        /* First launch of this version: a stock user MonkeyEngine.ini has
           MotionBlur=True while a fresh in-game profile has Motion Blur OFF, so
           the menu would read OFF while the game quietly ran the blur. Once
           synced (marker in display.ini) the in-game DISPLAY OPTIONS choice is
           authoritative and persisted back to the user ini on every change. */
        const bool synced =
            !g_iniPath.empty() &&
            GetPrivateProfileIntA("Display", "MotionBlurSynced", 0,
                                  g_iniPath.c_str()) != 0;
        if (!synced) {
            bool liveForced = false;
            if (normalized != 0) {
                *(int*)(g_mainBase + kRvaEngineMotionBlur) = 0;
                normalized = 0;
                liveForced = true;
            }
            if (WriteUserIniMotionBlur(false)) {
                if (!g_iniPath.empty()) {
                    WritePrivateProfileStringA("Display", "MotionBlurSynced",
                                               "1", g_iniPath.c_str());
                }
                Log(EE_LEVEL_INFO,
                    "display: first run - motion blur aligned to the in-game "
                    "OFF default%s",
                    liveForced ? " (live switch forced off)" : "");
            }
        }
        lastValue = normalized;
        return;
    }
    if (normalized != lastValue) {
        lastValue = normalized;
        WriteUserIniMotionBlur(normalized != 0);
    }
}

HRESULT STDMETHODCALLTYPE PresentDetour(IDirect3DDevice9* self, const RECT* source,
                                        const RECT* destination, HWND window,
                                        const RGNDATA* dirty) {
    if (!g_realPresent) {
        Log(EE_LEVEL_ERROR, "display: Present called but the real function was "
            "never recorded. Returning D3DERR_INVALIDCALL.");
        return D3DERR_INVALIDCALL;
    }

    if (g_settings.enabled) {
        ApplyUserEngineIniOverrides();
    }
    PollInGameMotionBlur();

    /* Pick up Visuals-tab changes without a restart. The file is tiny and
       checked four times a second. */
    const DWORD visualsNow = GetTickCount();
    if (visualsNow - g_lastVisualsRead > 250) {
        g_lastVisualsRead = visualsNow;
        ReadVisualsIni();
    }
    /* A frame whose world pass never unbound its depth would leave a pending
       resolve behind; flush it so the next frame starts clean. */
    MsaaFlushResolves(self);
    {
        static unsigned msaaPresentFrames = 0;
        static unsigned msaaResolveMark = 0;
        if (++msaaPresentFrames >= 600) {
            const unsigned resolves = g_msaaColorResolveCount - msaaResolveMark;
            if (resolves > 0) {
                Log(EE_LEVEL_INFO, "display: msaa: %u colour resolves / %u frames "
                    "(%.2f/frame)", resolves, msaaPresentFrames,
                    (double)resolves / (double)msaaPresentFrames);
            }
            msaaResolveMark = g_msaaColorResolveCount;
            msaaPresentFrames = 0;
        }
    }
    if (g_mainBase && (!g_skeletalLodBiasCaptured ||
                       g_skeletalLodBiasApplied != g_visuals.modelLodBias)) {
        ApplySkeletalModelLodBias(g_visuals.modelLodBias);
    }
    /* The Hor+ value depends on the render aspect. Recompute it whenever the
       size the patch decided changes; Present is the one place that sees every
       path (startup, Reset, level load). */
    static unsigned fovWidth = 0, fovHeight = 0;
    if (g_activeWidth != fovWidth || g_activeHeight != fovHeight) {
        fovWidth = g_activeWidth;
        fovHeight = g_activeHeight;
        UpdateFovState();
    }

    /* The game may re-apply its own frame and client size on a level load or
       focus change. Borderless is checked every frame so a caption cannot
       survive into the presented image; the normal windowed frame is checked
       once a second. A minimised window is left alone. */
    if (g_settings.enabled && window && g_activeWidth && g_activeHeight &&
        !IsIconic(window)) {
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
                (current.right - current.left) !=
                    (target.right - target.left) ||
                (current.bottom - current.top) !=
                    (target.bottom - target.top);
            if (styleWrong || rectWrong) {
                ApplyBorderlessStyle(window, WindowOutputWidth(), WindowOutputHeight());
            }
        } else if (g_settings.fullscreen == 0) {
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

    return g_realPresent(self, source, destination, window, dirty);
}

HRESULT STDMETHODCALLTYPE SetSamplerStateDetour(IDirect3DDevice9* self,
                                                DWORD sampler,
                                                D3DSAMPLERSTATETYPE type,
                                                DWORD value) {
    if (!g_realSetSamplerState) {
        return D3DERR_INVALIDCALL;
    }
    /* Only raise the ceiling. The game still decides which textures use
       anisotropic filtering through its own MinMagFilter settings; a texture
       that asks for point or linear filtering is left on it. */
    if (g_settings.enabled && g_settings.maxAnisotropy > 1 &&
        type == D3DSAMP_MAXANISOTROPY) {
        static bool reported = false;
        if (!reported) {
            reported = true;
            Log(EE_LEVEL_INFO, "display: first anisotropic sampler: the game "
                "requested %ux, the ceiling is %ux", value,
                g_settings.maxAnisotropy);
        }
        if (value < g_settings.maxAnisotropy) {
            static unsigned raised = 0;
            if (raised < 6) {
                Log(EE_LEVEL_INFO, "display: MaxAnisotropy %u -> %u "
                    "(sampler %u)", value, g_settings.maxAnisotropy, sampler);
                ++raised;
            }
            value = g_settings.maxAnisotropy;
        }
    }
    /* Negative texture LOD bias: sample the scene textures at display detail
       instead of their lower mips. The engine sets MIPFILTER for every sampler
       it binds; MIPMAPLODBIAS may or may not follow, so cover both. */
    if (g_visuals.mipBias != 0.0f) {
        if (type == D3DSAMP_MIPFILTER) {
            const HRESULT filtered =
                g_realSetSamplerState(self, sampler, type, value);
            float bias = g_visuals.mipBias;
            DWORD bits = 0;
            memcpy(&bits, &bias, sizeof(bits));
            g_realSetSamplerState(self, sampler, D3DSAMP_MIPMAPLODBIAS, bits);
            static bool loggedBias = false;
            if (!loggedBias) {
                loggedBias = true;
                Log(EE_LEVEL_INFO,
                    "display: scene LOD bias %.2f applied (sampler %u)",
                    g_visuals.mipBias, sampler);
            }
            return filtered;
        }
        if (type == D3DSAMP_MIPMAPLODBIAS) {
            float current = 0.0f;
            memcpy(&current, &value, sizeof(current));
            current += g_visuals.mipBias;
            if (current < -4.0f) {
                current = -4.0f;
            }
            DWORD bits = 0;
            memcpy(&bits, &current, sizeof(bits));
            value = bits;
        }
    }
    return g_realSetSamplerState(self, sampler, type, value);
}

typedef HRESULT (STDMETHODCALLTYPE *GetShaderFunctionFn)(void*, void*, UINT*);
typedef ULONG (STDMETHODCALLTYPE *ReleaseFn)(void*);

bool ReadWholeFile(const char* path, std::vector<unsigned char>* out) {
    out->clear();
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER length;
    if (!GetFileSizeEx(h, &length) || length.QuadPart <= 0 ||
        length.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out->resize((size_t)length.QuadPart);
    DWORD got = 0;
    bool ok = ReadFile(h, out->data(), (DWORD)out->size(), &got, NULL) != 0 &&
              got == out->size();
    CloseHandle(h);
    if (!ok) {
        out->clear();
    }
    return ok;
}

/* Replacement blobs are keyed by the FNV-1a hash of the original token stream
   and shipped as EnslavedEnhanced\shaderinject\<hash>.bin. Missing or malformed
   files fall back to the original shader. */
bool ReadShaderReplacementFile(const char* path, std::vector<unsigned char>* out) {
    if (!ReadWholeFile(path, out)) {
        return false;
    }
    if (out->size() < 16 || (out->size() & 3) != 0) {
        out->clear();
        return false;
    }
    unsigned first = (unsigned)(*out)[0] | ((unsigned)(*out)[1] << 8) |
                     ((unsigned)(*out)[2] << 16) | ((unsigned)(*out)[3] << 24);
    if (first != 0xFFFF0300u && first != 0xFFFE0300u) {
        out->clear();
        return false;
    }
    return true;
}

bool FindShaderReplacement(unsigned hash, std::vector<unsigned char>* out) {
    static char dir[MAX_PATH] = {0};
    static bool dirReady = false;
    if (!dirReady) {
        dirReady = true;
        char modulePath[MAX_PATH] = {0};
        if (GetModuleFileNameA(NULL, modulePath, MAX_PATH)) {
            char* slash = strrchr(modulePath, '\\');
            if (slash) {
                *slash = '\0';
                sprintf_s(dir, sizeof(dir),
                          "%s\\EnslavedEnhanced\\shaderinject", modulePath);
            }
        }
    }
    if (!dir[0]) {
        return false;
    }
    /* 10-bit SDR backbuffers need the post shaders' IGN dither at 1/1023
       instead of 1/255 (F-242). They live in shaderinject\10bit\; every other
       shader and an 8-bit fallback still reads the normal folder. */
    if (g_tenBitActive) {
        char tenFile[MAX_PATH];
        sprintf_s(tenFile, sizeof(tenFile), "%s\\10bit\\%08X.bin", dir, hash);
        if (ReadShaderReplacementFile(tenFile, out)) {
            static unsigned loggedTenBit = 0;
            if (loggedTenBit < 6) {
                ++loggedTenBit;
                Log(EE_LEVEL_INFO, "display: using 10-bit shader blob %08X "
                    "(%u bytes)", hash, (unsigned)out->size());
            }
            return true;
        }
        out->clear();
    }
    char file[MAX_PATH];
    sprintf_s(file, sizeof(file), "%s\\%08X.bin", dir, hash);
    return ReadShaderReplacementFile(file, out);
}

/* The Visuals tab in hudgui writes visual.ini; the display plugin injects
   EE_VisualParams0 (register c10 in the modified uber post) when the post shader
   is bound. */

/* Post-process shaders whose constant c10 is ours. */
const unsigned kPostShaderHashes[] = { 0xD468B043u, 0x76621975u, 0x25CB6DADu };

bool IsPostShaderHash(unsigned hash) {
    for (unsigned i = 0;
         i < sizeof(kPostShaderHashes) / sizeof(kPostShaderHashes[0]); ++i) {
        if (kPostShaderHashes[i] == hash) {
            return true;
        }
    }
    return false;
}

void RememberShaderPtr(IDirect3DPixelShader9** list, unsigned* count,
                       unsigned capacity, unsigned drop,
                       IDirect3DPixelShader9* shader) {
    if (!shader) {
        return;
    }
    for (unsigned i = 0; i < *count; ++i) {
        if (list[i] == shader) {
            return;
        }
    }
    if (*count >= capacity) {
        if (drop == 0 || drop > *count) {
            drop = 1;
        }
        memmove(list, list + drop, (*count - drop) * sizeof(list[0]));
        *count -= drop;
    }
    list[(*count)++] = shader;
}

void RememberPostShader(IDirect3DPixelShader9* shader) {
    RememberShaderPtr(g_postShaders, &g_postShaderCount,
                      sizeof(g_postShaders) / sizeof(g_postShaders[0]),
                      (sizeof(g_postShaders) / sizeof(g_postShaders[0])) / 2,
                      shader);
}

bool IsPostShader(IDirect3DPixelShader9* shader) {
    for (unsigned i = 0; i < g_postShaderCount; ++i) {
        if (g_postShaders[i] == shader) {
            return true;
        }
    }
    return false;
}

/* ---- offscreen multisampling (render-target substitution) -----------------
   The world is not rasterised into the backbuffer. The engine draws it into a
   full-size A16B16G16R16F texture with its own D24S8 depth surface and runs the
   whole post chain on that texture, so samples forced onto the swap chain only
   ever touch the HUD. This block substitutes the world pair instead: the
   engine's single-sample colour and depth surfaces remain the resolve
   destinations, a multisampled twin is bound in their place, and the resolve
   runs when the pass ends so every later pass samples the ordinary texture.

   The engine ping-pongs between two full-size HDR targets, so colour twins are
   kept per surface (a small fixed table) while a single depth twin serves both.
   The pair is discovered on the first depth bind that sees a full-size 16F
   colour target already bound; the engine then keeps rebinding those same
   surfaces, and every bind is translated. */

const unsigned kMsaaColorTargets = 4;

struct MsaaPair {
    IDirect3DSurface9* original = NULL;   /* the engine's single-sample surface */
    IDirect3DSurface9* samples = NULL;    /* ours, multisampled                */
    IDirect3DBaseTexture9* container = NULL; /* what post passes bind to sample it */
    unsigned width = 0;
    unsigned height = 0;
    D3DFORMAT format = D3DFMT_UNKNOWN;
    bool bound = false;
    bool needsResolve = false;
    bool resolveUnsupported = false;
};

MsaaPair g_msaaColors[kMsaaColorTargets];
MsaaPair g_msaaDepth;
unsigned g_msaaSamples = 0;
bool g_msaaSamplesRead = false;
bool g_msaaUnavailable = false;
bool g_msaaExtraTargetLogged = false;

/* Twins created by the D3D9 device. The resolve stages their four samples
   through an image the module owns and samples that (the render-target image
   carries TRANSFER_SRC but not SAMPLED). */
dxvk_interop::ID3D9VkInteropDevice* g_msaaInterop = NULL;
ee_msaa::Resolve g_msaaResolve;
ee_msaa::Resolve g_msaaDepthResolve;
bool g_msaaConventionLogged = false;
unsigned g_msaaColorResolveCount = 0;

bool MsaaIsWorldColor(const D3DSURFACE_DESC& desc) {
    return g_activeWidth != 0 && desc.Format == D3DFMT_A16B16G16R16F &&
           (desc.Usage & D3DUSAGE_RENDERTARGET) != 0 &&
           desc.MultiSampleType == D3DMULTISAMPLE_NONE &&
           desc.Width == g_activeWidth && desc.Height == g_activeHeight;
}

bool MsaaIsWorldDepth(const D3DSURFACE_DESC& desc) {
    return g_activeWidth != 0 && desc.Format == D3DFMT_D24S8 &&
           (desc.Usage & D3DUSAGE_DEPTHSTENCIL) != 0 &&
           desc.MultiSampleType == D3DMULTISAMPLE_NONE &&
           desc.Width == g_activeWidth && desc.Height == g_activeHeight;
}

/* 0 disables the whole path. The ini value is read once per session: swapping
   the pair under the engine would need a device reset. */
unsigned MsaaSamples() {
    if (!g_msaaSamplesRead) {
        g_msaaSamplesRead = true;
        unsigned want = g_visuals.msaa ? g_visuals.msaa : g_settings.msaa;
        if (want != 2 && want != 4 && want != 8) {
            want = 0;
        }
        g_msaaSamples = want;
        if (want) {
            Log(EE_LEVEL_INFO, "display: msaa: requested %ux offscreen samples "
                "(changing it needs a restart)", want);
        }
    }
    return g_msaaSamples;
}

/* The panel rewrites the ini while the game runs. Turning the value to 0 is a
   live off switch (handy for A/B tests); turning it back on needs a restart
   because the twins are created once. */
bool MsaaLiveEnabled() {
    if (g_msaaUnavailable) {
        return false;
    }
    const unsigned want = g_visuals.msaa ? g_visuals.msaa : g_settings.msaa;
    if (want == 0) {
        return false;
    }
    /* Initialises g_msaaSamples on the first call. */
    return MsaaSamples() != 0;
}

MsaaPair* MsaaFindColorOriginal(IDirect3DSurface9* original) {
    if (!original) {
        return NULL;
    }
    for (unsigned i = 0; i < kMsaaColorTargets; ++i) {
        if (g_msaaColors[i].original == original) {
            return &g_msaaColors[i];
        }
    }
    return NULL;
}

MsaaPair* MsaaFindColorSamples(IDirect3DSurface9* samples) {
    if (!samples) {
        return NULL;
    }
    for (unsigned i = 0; i < kMsaaColorTargets; ++i) {
        if (g_msaaColors[i].samples == samples) {
            return &g_msaaColors[i];
        }
    }
    return NULL;
}

MsaaPair* MsaaFreeColorSlot() {
    for (unsigned i = 0; i < kMsaaColorTargets; ++i) {
        if (!g_msaaColors[i].original && !g_msaaColors[i].samples) {
            return &g_msaaColors[i];
        }
    }
    return NULL;
}

void MsaaReleasePair(MsaaPair& pair) {
    if (pair.samples) {
        pair.samples->Release();
    }
    if (pair.original) {
        pair.original->Release();
    }
    if (pair.container) {
        pair.container->Release();
    }
    pair = MsaaPair();
}

void MsaaReleaseAll() {
    for (unsigned i = 0; i < kMsaaColorTargets; ++i) {
        MsaaReleasePair(g_msaaColors[i]);
    }
    MsaaReleasePair(g_msaaDepth);
    /* Cached views/framebuffers point at the twins and scene textures that the
       reset is about to destroy. */
    g_msaaResolve.Shutdown();
    g_msaaDepthResolve.Shutdown();
}

/* DXVK v3.2 cannot give us a sampleable MSAA twin through CreateImage:
   CreateImage rewrites D3DRTYPE_SURFACE as D3DRTYPE_TEXTURE before validating
   (src/d3d9/d3d9_interop.cpp), and NormalizeTextureProperties rejects any
   sample count > 1 for a non-SURFACE resource (D3DERR_INVALIDCALL). A
   multisampled twin therefore always comes from CreateRenderTarget, whose image
   has TRANSFER_SRC but no SAMPLED, and the resolve stages the four samples.
   Confirmed live: CreateImage -> 0x8876086C. The sampleable branch in
   msaa_resolve.h stays for a DXVK build that allows it. */

IDirect3DSurface9* MsaaCreateSurface(IDirect3DDevice9* device,
                                    const D3DSURFACE_DESC& desc, bool depth) {
    const unsigned samples = MsaaSamples();
    if (!device || samples == 0) {
        return NULL;
    }

    /* The interop device is needed later by the Vulkan resolve. */
    if (!g_msaaInterop) {
        if (FAILED(device->QueryInterface(
                dxvk_interop::kIID_ID3D9VkInteropDevice,
                (void**)&g_msaaInterop))) {
            g_msaaInterop = NULL;
        }
    }

    IDirect3DSurface9* surface = NULL;
    const HRESULT result = depth
        ? device->CreateDepthStencilSurface(
              desc.Width, desc.Height, desc.Format,
              (D3DMULTISAMPLE_TYPE)samples, 0, TRUE, &surface, NULL)
        : device->CreateRenderTarget(
              desc.Width, desc.Height, desc.Format,
              (D3DMULTISAMPLE_TYPE)samples, 0, FALSE, &surface, NULL);
    if (FAILED(result) || !surface) {
        Log(EE_LEVEL_WARN, "display: msaa: %ux %s companion for %ux%u was "
            "refused (0x%08X); staying single-sample", samples,
            depth ? "depth" : "colour", desc.Width, desc.Height,
            (unsigned)result);
        if (surface) {
            surface->Release();
        }
        g_msaaUnavailable = true;
        return NULL;
    }
    return surface;
}

void MsaaLogInterop(const char* label, IDirect3DSurface9* surface) {
    if (!surface) {
        return;
    }
    dxvk_interop::ID3D9VkInteropTexture* interop = NULL;
    if (FAILED(surface->QueryInterface(dxvk_interop::kIID_ID3D9VkInteropTexture,
                                       (void**)&interop)) || !interop) {
        Log(EE_LEVEL_INFO, "display: msaa: %s has no Vk interop", label);
        return;
    }
    dxvk_interop::VkImage image = 0;
    dxvk_interop::VkImageLayout layout = 0;
    dxvk_interop::VkImageCreateInfo info = {};
    info.sType = dxvk_interop::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    const HRESULT hr = interop->GetVulkanImageInfo(&image, &layout, &info);
    Log(EE_LEVEL_INFO,
        "display: msaa: %s interop hr=0x%08X image=0x%llX samples=%u format=%u layout=%u usage=0x%X",
        label, (unsigned)hr, (unsigned long long)image, (unsigned)info.samples,
        (unsigned)info.format, (unsigned)layout, (unsigned)info.usage);
    interop->Release();
}

void MsaaLogInteropTexture(const char* label, IDirect3DBaseTexture9* texture) {
    if (!texture) {
        Log(EE_LEVEL_INFO, "display: msaa: %s has no texture container", label);
        return;
    }
    dxvk_interop::ID3D9VkInteropTexture* interop = NULL;
    if (FAILED(texture->QueryInterface(dxvk_interop::kIID_ID3D9VkInteropTexture,
                                       (void**)&interop)) || !interop) {
        Log(EE_LEVEL_INFO, "display: msaa: %s container has no Vk interop", label);
        return;
    }
    dxvk_interop::VkImage image = 0;
    dxvk_interop::VkImageLayout layout = 0;
    dxvk_interop::VkImageCreateInfo info = {};
    info.sType = dxvk_interop::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    const HRESULT hr = interop->GetVulkanImageInfo(&image, &layout, &info);
    Log(EE_LEVEL_INFO,
        "display: msaa: %s interop hr=0x%08X image=0x%llX samples=%u format=%u layout=%u usage=0x%X",
        label, (unsigned)hr, (unsigned long long)image, (unsigned)info.samples,
        (unsigned)info.format, (unsigned)layout, (unsigned)info.usage);
    interop->Release();
}

void MsaaResolveLog(int level, const char* text) {
    Log(level == dxvk_interop::kLogError
            ? EE_LEVEL_ERROR
            : (level == dxvk_interop::kLogWarn ? EE_LEVEL_WARN : EE_LEVEL_INFO),
        "%s", text);
}

/* Resolve the colour twin into the engine's scene texture on DXVK's Vulkan
   queue. The destination is the texture the post chain actually samples. */
bool MsaaVulkanResolve(IDirect3DDevice9* device, MsaaPair& pair) {
    if (!device || !g_msaaInterop || !pair.samples || !pair.original) {
        return false;
    }
    if (!g_msaaResolve.Ready()) {
        char modulePath[MAX_PATH] = {0};
        if (!GetModuleFileNameA(NULL, modulePath, MAX_PATH)) {
            return false;
        }
        char* slash = strrchr(modulePath, '\\');
        if (!slash) {
            return false;
        }
        *slash = '\0';
        char vs[MAX_PATH];
        char ps[MAX_PATH];
        sprintf_s(vs, sizeof(vs),
                  "%s\\EnslavedEnhanced\\plugins\\msaa\\msaa_resolve_vs.spv",
                  modulePath);
        sprintf_s(ps, sizeof(ps),
                  "%s\\EnslavedEnhanced\\plugins\\msaa\\msaa_resolve_ps.spv",
                  modulePath);
        if (!g_msaaResolve.Init(g_msaaInterop, vs, ps, MsaaResolveLog)) {
            return false;
        }
    }

    /* DXVK records D3D9 work into its own command buffers; the interop image
       copy and resolve must be submitted after that work, and the layout
       queries below return the post-flush state. */
    g_msaaInterop->FlushRenderingCommands();

    dxvk_interop::ID3D9VkInteropTexture* sourceInterop = NULL;
    if (FAILED(pair.samples->QueryInterface(
            dxvk_interop::kIID_ID3D9VkInteropTexture,
            (void**)&sourceInterop)) || !sourceInterop) {
        return false;
    }
    dxvk_interop::VkImage sourceImage = 0;
    dxvk_interop::VkImageLayout sourceLayout = 0;
    dxvk_interop::VkImageCreateInfo sourceInfo = {};
    sourceInfo.sType = dxvk_interop::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    const HRESULT sourceHr = sourceInterop->GetVulkanImageInfo(
        &sourceImage, &sourceLayout, &sourceInfo);
    sourceInterop->Release();
    if (FAILED(sourceHr) || !sourceImage || sourceInfo.samples != 4 ||
        sourceInfo.format != dxvk_interop::VK_FORMAT_R16G16B16A16_SFLOAT) {
        return false;
    }

    IDirect3DBaseTexture9* container = NULL;
    if (FAILED(pair.original->GetContainer(__uuidof(IDirect3DBaseTexture9),
                                           (void**)&container)) ||
        !container) {
        return false;
    }
    dxvk_interop::ID3D9VkInteropTexture* targetInterop = NULL;
    if (FAILED(container->QueryInterface(
            dxvk_interop::kIID_ID3D9VkInteropTexture,
            (void**)&targetInterop)) || !targetInterop) {
        container->Release();
        return false;
    }
    container->Release();
    dxvk_interop::VkImage targetImage = 0;
    dxvk_interop::VkImageLayout targetLayout = 0;
    dxvk_interop::VkImageCreateInfo targetInfo = {};
    targetInfo.sType = dxvk_interop::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    const HRESULT targetHr = targetInterop->GetVulkanImageInfo(
        &targetImage, &targetLayout, &targetInfo);
    targetInterop->Release();
    if (FAILED(targetHr) || !targetImage || targetInfo.samples != 1 ||
        targetInfo.format != dxvk_interop::VK_FORMAT_R16G16B16A16_SFLOAT) {
        return false;
    }

    const bool sampleable =
        (sourceInfo.usage & dxvk_interop::VK_IMAGE_USAGE_SAMPLED_BIT) != 0;
    if (!g_msaaConventionLogged) {
        g_msaaConventionLogged = true;
        Log(EE_LEVEL_INFO, "display: msaa: reversed depth -> maximum alpha "
            "sample in the resolve");
    }
    return g_msaaResolve.ResolveFrame(sourceImage, sourceLayout, targetImage,
                                      targetLayout, pair.width, pair.height,
                                      sampleable);
}

/* Resolve the 4x depth twin into the engine's own single-sample D24S8 depth so
   depth-texture reads (PreviousDepth / soft self-shadow) see MSAA depth instead
   of the stale copy DXVK's StretchRect cannot produce. */
bool MsaaVulkanResolveDepth(IDirect3DDevice9* device, MsaaPair& pair) {
    if (!device || !g_msaaInterop || !pair.samples || !pair.original) {
        return false;
    }
    if (!g_msaaDepthResolve.Ready()) {
        char modulePath[MAX_PATH] = {0};
        if (!GetModuleFileNameA(NULL, modulePath, MAX_PATH)) {
            return false;
        }
        char* slash = strrchr(modulePath, '\\');
        if (!slash) {
            return false;
        }
        *slash = '\0';
        char vs[MAX_PATH];
        char ps[MAX_PATH];
        sprintf_s(vs, sizeof(vs),
                  "%s\\EnslavedEnhanced\\plugins\\msaa\\msaa_resolve_vs.spv",
                  modulePath);
        sprintf_s(ps, sizeof(ps),
                  "%s\\EnslavedEnhanced\\plugins\\msaa\\"
                  "msaa_depth_resolve_ps.spv",
                  modulePath);
        if (!g_msaaDepthResolve.Init(g_msaaInterop, vs, ps, MsaaResolveLog,
                                     true)) {
            return false;
        }
    }

    g_msaaInterop->FlushRenderingCommands();

    dxvk_interop::ID3D9VkInteropTexture* sourceInterop = NULL;
    if (FAILED(pair.samples->QueryInterface(
            dxvk_interop::kIID_ID3D9VkInteropTexture,
            (void**)&sourceInterop)) || !sourceInterop) {
        return false;
    }
    dxvk_interop::VkImage sourceImage = 0;
    dxvk_interop::VkImageLayout sourceLayout = 0;
    dxvk_interop::VkImageCreateInfo sourceInfo = {};
    sourceInfo.sType = dxvk_interop::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    const HRESULT sourceHr = sourceInterop->GetVulkanImageInfo(
        &sourceImage, &sourceLayout, &sourceInfo);
    sourceInterop->Release();
    if (FAILED(sourceHr) || !sourceImage || sourceInfo.samples != 4) {
        return false;
    }

    dxvk_interop::ID3D9VkInteropTexture* targetInterop = NULL;
    if (FAILED(pair.original->QueryInterface(
            dxvk_interop::kIID_ID3D9VkInteropTexture,
            (void**)&targetInterop)) || !targetInterop) {
        return false;
    }
    dxvk_interop::VkImage targetImage = 0;
    dxvk_interop::VkImageLayout targetLayout = 0;
    dxvk_interop::VkImageCreateInfo targetInfo = {};
    targetInfo.sType = dxvk_interop::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    const HRESULT targetHr = targetInterop->GetVulkanImageInfo(
        &targetImage, &targetLayout, &targetInfo);
    targetInterop->Release();
    if (FAILED(targetHr) || !targetImage || targetInfo.samples != 1) {
        return false;
    }

    static bool loggedDepth = false;
    if (!loggedDepth) {
        loggedDepth = true;
        Log(EE_LEVEL_INFO, "display: msaa: depth resolve -> best (max) sample "
            "into the engine depth");
    }
    return g_msaaDepthResolve.ResolveFrame(sourceImage, sourceLayout,
                                           targetImage, targetLayout,
                                           pair.width, pair.height, false);
}

bool MsaaAdoptColor(IDirect3DDevice9* device, IDirect3DSurface9* color,
                    const D3DSURFACE_DESC& desc) {
    if (!device || !color) {
        return false;
    }
    if (MsaaFindColorOriginal(color)) {
        return true;
    }
    if (MsaaSamples() == 0 || g_msaaUnavailable) {
        return false;
    }
    MsaaPair* slot = MsaaFreeColorSlot();
    if (!slot) {
        if (!g_msaaExtraTargetLogged) {
            g_msaaExtraTargetLogged = true;
            Log(EE_LEVEL_WARN, "display: msaa: more than %u world colour targets; "
                "extra ones stay single-sample", kMsaaColorTargets);
        }
        return false;
    }
    IDirect3DSurface9* surface = MsaaCreateSurface(device, desc, false);
    if (!surface) {
        return false;
    }
    MsaaLogInterop("colour twin", surface);
    color->AddRef();
    slot->original = color;
    slot->samples = surface;
    slot->width = desc.Width;
    slot->height = desc.Height;
    slot->format = desc.Format;
    IDirect3DBaseTexture9* container = NULL;
    if (SUCCEEDED(color->GetContainer(__uuidof(IDirect3DBaseTexture9),
                                      (void**)&container)) && container) {
        MsaaLogInteropTexture("colour original", container);
        /* Keep the reference: SetTexture matching it is the read point at
           which the twin must be resolved into this texture. */
        slot->container = container;
    } else {
        MsaaLogInteropTexture("colour original", NULL);
    }
    Log(EE_LEVEL_INFO, "display: msaa: world colour adopted - %p %ux%u format %u",
        (void*)color, desc.Width, desc.Height, (unsigned)desc.Format);
    return true;
}

bool MsaaAdoptDepth(IDirect3DDevice9* device, IDirect3DSurface9* depth,
                    const D3DSURFACE_DESC& desc) {
    if (!device || !depth) {
        return false;
    }
    if (g_msaaDepth.original == depth && g_msaaDepth.samples) {
        return true;
    }
    if (MsaaSamples() == 0 || g_msaaUnavailable) {
        return false;
    }
    IDirect3DSurface9* surface = MsaaCreateSurface(device, desc, true);
    if (!surface) {
        return false;
    }
    MsaaLogInterop("depth twin", surface);
    MsaaReleasePair(g_msaaDepth);
    depth->AddRef();
    g_msaaDepth.original = depth;
    g_msaaDepth.samples = surface;
    g_msaaDepth.width = desc.Width;
    g_msaaDepth.height = desc.Height;
    g_msaaDepth.format = desc.Format;
    /* The engine's colour target has no depth twin to sample: the depth is a
       standalone surface and the post shaders read depth from the scene alpha
       (Common.usf's CalcSceneDepth alpha path). This is why multisampling the
       world corrects RGB but changes depth-based fog/AO/shadow edges; recorded
       in FINDINGS F-206. The probe is one line in the log. */
    IDirect3DBaseTexture9* depthTexture = NULL;
    if (SUCCEEDED(depth->GetContainer(__uuidof(IDirect3DBaseTexture9),
                                      (void**)&depthTexture)) && depthTexture) {
        depthTexture->Release();
        Log(EE_LEVEL_INFO, "display: msaa: world depth is texture-backed");
    } else {
        Log(EE_LEVEL_INFO, "display: msaa: world depth is a standalone surface "
            "(post effects read the scene alpha)");
    }
    Log(EE_LEVEL_INFO, "display: msaa: world depth adopted - %p %ux%u",
        (void*)depth, desc.Width, desc.Height);
    return true;
}

/* Resolve a pair into the engine's own surface. Only call this once the
   multisampled twin is no longer bound. */
void MsaaResolveNow(IDirect3DDevice9* device, MsaaPair& pair, const char* label) {
    if (!pair.original || !pair.samples || !device) {
        return;
    }
    if (&pair != &g_msaaDepth) {
        ++g_msaaColorResolveCount;
    }
    pair.bound = false;
    pair.needsResolve = false;
    if (pair.resolveUnsupported) {
        return;
    }
    HRESULT hr = E_FAIL;
    bool usedVulkan = false;
    if (&pair != &g_msaaDepth) {
        usedVulkan = MsaaVulkanResolve(device, pair);
    } else {
        usedVulkan = MsaaVulkanResolveDepth(device, pair);
    }
    if (usedVulkan) {
        hr = S_OK;
    }
    if (!usedVulkan) {
        hr = device->StretchRect(pair.samples, NULL, pair.original, NULL,
                                 D3DTEXF_NONE);
        if (FAILED(hr) && &pair == &g_msaaDepth) {
            /* D3D9 depth resolves are allowed only with no filtering; a driver
               that rejects NONE may still accept POINT. */
            hr = device->StretchRect(pair.samples, NULL, pair.original, NULL,
                                     D3DTEXF_POINT);
        }
    }
    if (FAILED(hr)) {
        pair.resolveUnsupported = true;
        Log(EE_LEVEL_WARN, "display: msaa: %s resolve failed (0x%08X); the "
            "single-sample copy stays stale", label, (unsigned)hr);
        return;
    }
    static bool loggedColor = false;
    static bool loggedDepth = false;
    bool& logged = (&pair == &g_msaaDepth) ? loggedDepth : loggedColor;
    if (!logged) {
        logged = true;
        Log(EE_LEVEL_INFO, "display: msaa: %s resolve works (%s)", label,
            usedVulkan ? "vulkan" : "d3d9");
    }
}

/* The engine ping-pongs the world target many times inside one frame. Resolving
   on every switch would submit and flush dozens of times per frame, so an
   unbound pair is only marked; the flush at the end of the world pass (when the
   scene depth is unbound) resolves each target once. */
void MsaaDeferResolve(MsaaPair& pair) {
    if (!pair.bound) {
        return;
    }
    pair.bound = false;
    pair.needsResolve = true;
}

void MsaaFlushResolves(IDirect3DDevice9* device) {
    for (unsigned i = 0; i < kMsaaColorTargets; ++i) {
        if (g_msaaColors[i].needsResolve || g_msaaColors[i].bound) {
            MsaaResolveNow(device, g_msaaColors[i], "colour");
        }
    }
    if (g_msaaDepth.needsResolve) {
        MsaaResolveNow(device, g_msaaDepth, "depth");
    }
}

void MsaaResolve(IDirect3DDevice9* device, MsaaPair& pair, const char* label) {
    if (!pair.bound) {
        return;
    }
    MsaaResolveNow(device, pair, label);
}

/* Return the device to the engine's own single-sample surfaces. Used when the
   ini switches MSAA off while the game runs; the engine's cached state already
   names these surfaces, so rebinding them keeps its draw path consistent. */
void MsaaDropToPassthrough(IDirect3DDevice9* device) {
    if (!device) {
        return;
    }
    MsaaFlushResolves(device);
    MsaaPair* boundColor = NULL;
    for (unsigned i = 0; i < kMsaaColorTargets; ++i) {
        if (g_msaaColors[i].bound) {
            boundColor = &g_msaaColors[i];
            break;
        }
    }
    if (boundColor) {
        g_realSetRenderTarget(device, 0, NULL);
        MsaaResolve(device, *boundColor, "colour");
        g_realSetRenderTarget(device, 0, boundColor->original);
    }
    if (g_msaaDepth.bound) {
        g_realSetDepthStencil(device, NULL);
        MsaaResolve(device, g_msaaDepth, "depth");
        g_realSetDepthStencil(device, g_msaaDepth.original);
    }
}

HRESULT STDMETHODCALLTYPE SetTextureDetour(IDirect3DDevice9* device,
                                           DWORD stage,
                                           IDirect3DBaseTexture9* texture) {
    if (!g_realSetTexture) {
        return D3DERR_INVALIDCALL;
    }
    /* Resolve a world-colour twin right before the engine binds its texture for
       sampling. This is the exact read point: the pass that wrote the twin has
       finished, so the screen-space shadow/lighting pass (EE_ShadowProjection
       decodes SceneColorTexture.a as device z) reads the completed colour and
       depth instead of a partial intermediate resolve. This is what keeps
       lighting and shadows intact with MSAA on (F-218 follow-up). */
    if (texture && MsaaLiveEnabled()) {
        for (unsigned i = 0; i < kMsaaColorTargets; ++i) {
            if (g_msaaColors[i].bound && g_msaaColors[i].container == texture) {
                static bool loggedTextureResolve = false;
                if (!loggedTextureResolve) {
                    loggedTextureResolve = true;
                    Log(EE_LEVEL_INFO, "display: msaa: resolve on scene-colour "
                        "sample (SetTexture)");
                }
                MsaaResolve(device, g_msaaColors[i], "colour");
                /* Refresh the engine's single-sample depth at the same read
                   point so depth-texture reads see the MSAA depth. The first
                   resolve clears g_msaaDepth.bound, so this runs once. */
                if (g_msaaDepth.bound && g_msaaDepth.samples) {
                    MsaaResolve(device, g_msaaDepth, "depth");
                }
            }
        }
    }
    return g_realSetTexture(device, stage, texture);
}

HRESULT STDMETHODCALLTYPE SetRenderTargetDetour(IDirect3DDevice9* device,
                                               DWORD index,
                                               IDirect3DSurface9* target) {
    if (!g_realSetRenderTarget) {
        return D3DERR_INVALIDCALL;
    }
    if (index != 0) {
        if (!g_msaaExtraTargetLogged && target) {
            g_msaaExtraTargetLogged = true;
            Log(EE_LEVEL_INFO, "display: msaa: render target %u is used; only "
                "index 0 is substituted", (unsigned)index);
        }
        return g_realSetRenderTarget(device, index, target);
    }
    if (!MsaaLiveEnabled()) {
        MsaaDropToPassthrough(device);
        return g_realSetRenderTarget(device, index, target);
    }
    if (target) {
        MsaaPair* bound = MsaaFindColorSamples(target);
        if (bound) {
            bound->bound = true;
            return g_realSetRenderTarget(device, index, target);
        }
        MsaaPair* pair = MsaaFindColorOriginal(target);
        if (pair) {
            /* The engine wants its own scene texture; draw the world into the
               multisampled twin instead. If this is ever a colour-only pass,
               keep the depth twin in step. */
            if (!g_msaaDepth.bound) {
                IDirect3DSurface9* depth = NULL;
                if (SUCCEEDED(device->GetDepthStencilSurface(&depth)) && depth) {
                    if (depth == g_msaaDepth.original && g_msaaDepth.samples) {
                        g_realSetDepthStencil(device, g_msaaDepth.samples);
                        g_msaaDepth.bound = true;
                    }
                    depth->Release();
                }
            }
            pair->bound = true;
            return g_realSetRenderTarget(device, index, pair->samples);
        }
    }

    /* Discovery also happens here for a depth-before-colour order: when a
       full-size 16F target appears with the world depth already set, adopt the
       pair and switch both surfaces at once. */
    D3DSURFACE_DESC colorDesc;
    ZeroMemory(&colorDesc, sizeof(colorDesc));
    if (target && MsaaSamples() != 0 && !g_msaaUnavailable &&
        SUCCEEDED(target->GetDesc(&colorDesc)) && MsaaIsWorldColor(colorDesc)) {
        IDirect3DSurface9* depth = NULL;
        if (SUCCEEDED(device->GetDepthStencilSurface(&depth)) && depth) {
            D3DSURFACE_DESC depthDesc;
            ZeroMemory(&depthDesc, sizeof(depthDesc));
            if (SUCCEEDED(depth->GetDesc(&depthDesc)) &&
                MsaaIsWorldDepth(depthDesc) &&
                MsaaAdoptColor(device, target, colorDesc) &&
                MsaaAdoptDepth(device, depth, depthDesc)) {
                MsaaPair* pair = MsaaFindColorOriginal(target);
                if (pair) {
                    pair->bound = true;
                    g_msaaDepth.bound = true;
                    const HRESULT result =
                        g_realSetRenderTarget(device, index, pair->samples);
                    g_realSetDepthStencil(device, g_msaaDepth.samples);
                    depth->Release();
                    return result;
                }
            }
            depth->Release();
        }
    }

    const HRESULT result = g_realSetRenderTarget(device, index, target);
    /* No resolve here. `bound` stays set until the engine binds this texture
       for sampling (SetTextureDetour) or Present flushes it. Resolving on every
       world-colour unbind wrote partial depth between passes, and the
       screen-space shadow pass read it - that was the lighting/shadow
       breakage. The SetTexture read point has the completed pass content. */
    return result;
}

HRESULT STDMETHODCALLTYPE GetRenderTargetDetour(IDirect3DDevice9* device,
                                               DWORD index,
                                               IDirect3DSurface9** surface) {
    if (!g_realGetRenderTarget) {
        return D3DERR_INVALIDCALL;
    }
    const HRESULT result = g_realGetRenderTarget(device, index, surface);
    if (SUCCEEDED(result) && surface && *surface && index == 0) {
        MsaaPair* pair = MsaaFindColorSamples(*surface);
        if (pair && pair->original) {
            /* Hand back the engine's own surface so bookkeeping, readbacks and
               comparisons keep working; the next bind is translated again. */
            pair->original->AddRef();
            (*surface)->Release();
            *surface = pair->original;
        }
    }
    return result;
}

HRESULT STDMETHODCALLTYPE SetDepthStencilDetour(IDirect3DDevice9* device,
                                                IDirect3DSurface9* surface) {
    if (!g_realSetDepthStencil) {
        return D3DERR_INVALIDCALL;
    }
    if (!MsaaLiveEnabled()) {
        MsaaDropToPassthrough(device);
        return g_realSetDepthStencil(device, surface);
    }
    if (surface && g_msaaDepth.samples && surface == g_msaaDepth.samples) {
        g_msaaDepth.bound = true;
        return g_realSetDepthStencil(device, surface);
    }
    if (surface && g_msaaDepth.samples && surface == g_msaaDepth.original) {
        g_msaaDepth.bound = true;
        return g_realSetDepthStencil(device, g_msaaDepth.samples);
    }

    D3DSURFACE_DESC desc;
    ZeroMemory(&desc, sizeof(desc));
    const bool haveDesc = surface && SUCCEEDED(surface->GetDesc(&desc));

    /* Discovery: the colour target is already bound at this point, so the pair
       is only adopted when both halves match the full-size world signature. */
    if (haveDesc && MsaaIsWorldDepth(desc)) {
        IDirect3DSurface9* color = NULL;
        if (SUCCEEDED(device->GetRenderTarget(0, &color)) && color) {
            D3DSURFACE_DESC colorDesc;
            ZeroMemory(&colorDesc, sizeof(colorDesc));
            if (SUCCEEDED(color->GetDesc(&colorDesc)) &&
                MsaaIsWorldColor(colorDesc) &&
                MsaaAdoptColor(device, color, colorDesc) &&
                MsaaAdoptDepth(device, surface, desc)) {
                MsaaPair* pair = MsaaFindColorOriginal(color);
                if (pair) {
                    pair->bound = true;
                    g_msaaDepth.bound = true;
                    g_realSetRenderTarget(device, 0, pair->samples);
                    const HRESULT result =
                        g_realSetDepthStencil(device, g_msaaDepth.samples);
                    color->Release();
                    return result;
                }
            }
            color->Release();
        }
    }

    /* A non-world depth cannot be drawn into while a multisampled colour is
       bound; hand the colour target back first. */
    if (surface && g_msaaDepth.samples &&
        surface != g_msaaDepth.samples && surface != g_msaaDepth.original) {
        for (unsigned i = 0; i < kMsaaColorTargets; ++i) {
            if (g_msaaColors[i].bound) {
                /* Unbind, resolve, then restore: resolving into a destination
                   that is still bound as the render target is refused. */
                g_realSetRenderTarget(device, 0, NULL);
                MsaaResolve(device, g_msaaColors[i], "colour");
                g_realSetRenderTarget(device, 0, g_msaaColors[i].original);
            }
        }
    }

    const bool wasBound = g_msaaDepth.bound;
    const HRESULT result = g_realSetDepthStencil(device, surface);
    if (wasBound) {
        g_msaaDepth.bound = false;
        if (surface == NULL) {
            /* TEST: colour resolves are left to Present, not flushed at the
               depth unbind (which happens before the lit base pass). */
        } else {
            /* A mid-frame depth switch (e.g. the shadow pass). The scene depth
               is not sampled by the engine, so only the one-shot diagnostic
               attempt remains. */
            MsaaResolveNow(device, g_msaaDepth, "depth");
        }
    }
    return result;
}

HRESULT STDMETHODCALLTYPE GetDepthStencilDetour(IDirect3DDevice9* device,
                                               IDirect3DSurface9** surface) {
    if (!g_realGetDepthStencil) {
        return D3DERR_INVALIDCALL;
    }
    const HRESULT result = g_realGetDepthStencil(device, surface);
    if (SUCCEEDED(result) && surface && *surface && g_msaaDepth.samples &&
        *surface == g_msaaDepth.samples && g_msaaDepth.original) {
        g_msaaDepth.original->AddRef();
        (*surface)->Release();
        *surface = g_msaaDepth.original;
    }
    return result;
}

void HookMsaaHooks(IDirect3DDevice9* device) {
    if (!device) {
        return;
    }
    void** vtable = *(void***)device;
    if (!vtable) {
        return;
    }
    struct HookSpec {
        int slot;
        void* detour;
        void** real;
        const char* name;
    };
    const HookSpec specs[] = {
        { kVtableSetRenderTarget, (void*)&SetRenderTargetDetour,
          (void**)&g_realSetRenderTarget, "SetRenderTarget" },
        { kVtableGetRenderTarget, (void*)&GetRenderTargetDetour,
          (void**)&g_realGetRenderTarget, "GetRenderTarget" },
        { kVtableSetDepthStencil, (void*)&SetDepthStencilDetour,
          (void**)&g_realSetDepthStencil, "SetDepthStencilSurface" },
        { kVtableGetDepthStencil, (void*)&GetDepthStencilDetour,
          (void**)&g_realGetDepthStencil, "GetDepthStencilSurface" },
        { kVtableSetTexture, (void*)&SetTextureDetour,
          (void**)&g_realSetTexture, "SetTexture" },
    };
    for (unsigned i = 0; i < sizeof(specs) / sizeof(specs[0]); ++i) {
        if (vtable[specs[i].slot] == specs[i].detour) {
            continue;
        }
        void* previous = hook::PatchVtable(vtable, specs[i].slot, specs[i].detour);
        if (!previous) {
            Log(EE_LEVEL_ERROR, "display: could not hook %s", specs[i].name);
            continue;
        }
        if (!*specs[i].real) {
            *specs[i].real = previous;
        }
        Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::%s hooked (real %p)",
            specs[i].name, previous);
    }
}

void RememberShadowShader(IDirect3DPixelShader9* shader) {
    RememberShaderPtr(g_shadowShaders, &g_shadowShaderCount,
                      sizeof(g_shadowShaders) / sizeof(g_shadowShaders[0]),
                      (sizeof(g_shadowShaders) / sizeof(g_shadowShaders[0])) / 2,
                      shader);
}

bool IsShadowShader(IDirect3DPixelShader9* shader) {
    for (unsigned i = 0; i < g_shadowShaderCount; ++i) {
        if (g_shadowShaders[i] == shader) {
            return true;
        }
    }
    return false;
}

void RememberBloomShader(IDirect3DPixelShader9* shader) {
    RememberShaderPtr(g_bloomShaders, &g_bloomShaderCount,
                      sizeof(g_bloomShaders) / sizeof(g_bloomShaders[0]),
                      (sizeof(g_bloomShaders) / sizeof(g_bloomShaders[0])) / 2,
                      shader);
}

bool IsBloomShader(IDirect3DPixelShader9* shader) {
    for (unsigned i = 0; i < g_bloomShaderCount; ++i) {
        if (g_bloomShaders[i] == shader) {
            return true;
        }
    }
    return false;
}

void RememberMotionShader(IDirect3DPixelShader9* shader) {
    RememberShaderPtr(g_motionShaders, &g_motionShaderCount,
                      sizeof(g_motionShaders) / sizeof(g_motionShaders[0]),
                      (sizeof(g_motionShaders) / sizeof(g_motionShaders[0])) / 2,
                      shader);
}

bool IsMotionShader(IDirect3DPixelShader9* shader) {
    for (unsigned i = 0; i < g_motionShaderCount; ++i) {
        if (g_motionShaders[i] == shader) {
            return true;
        }
    }
    return false;
}

HRESULT STDMETHODCALLTYPE SetPixelShaderDetour(IDirect3DDevice9* self,
                                               IDirect3DPixelShader9* shader) {
    if (!g_realSetPixelShader) {
        return D3DERR_INVALIDCALL;
    }
    const HRESULT result = g_realSetPixelShader(self, shader);
    if (SUCCEEDED(result)) {
        g_currentPixelShader = shader;
    }
    if (SUCCEEDED(result) && shader && g_realSetPixelShaderConstantF &&
        IsPostShader(shader)) {
        /* c100 = EE_VisualParams0 (x enable, y GT7 strength, z saturation).
           c10 is the last register the engine itself touches; c100 is beyond
           its cooked parameter map and cannot be overwritten by the engine. */
        float params[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        params[0] = g_visuals.tonemapEnabled ? 1.0f : 0.0f;
        params[1] = g_visuals.tonemapStrength;
        params[2] = g_visuals.saturation;
        params[3] = g_visuals.sharpen; /* .w = uber-post unsharp amount */
        g_realSetPixelShaderConstantF(self, 100, params, 1);
        static bool loggedInjection = false;
        if (!loggedInjection) {
            loggedInjection = true;
            Log(EE_LEVEL_INFO,
                "display: visual constant c100 injected (enable=%d strength=%.2f "
                "saturation=%.2f)", g_visuals.tonemapEnabled,
                g_visuals.tonemapStrength, g_visuals.saturation);
        }
    }

    if (SUCCEEDED(result) && shader && g_realSetPixelShaderConstantF &&
        IsBloomShader(shader)) {
        float bloomParams[4] = {
            g_visuals.bloomThreshold, g_visuals.bloomKnee,
            g_visuals.bloomKaris,
            g_visuals.bloomEnabled ? g_visuals.bloomStrength : 0.0f};
        g_realSetPixelShaderConstantF(self, 200, bloomParams, 1);
    }

    if (SUCCEEDED(result) && shader && g_realSetPixelShaderConstantF &&
        IsMotionShader(shader)) {
        /* The engine only runs this pass while its own MotionBlur switch (the
           in-game DISPLAY OPTIONS > MOTION BLUR setting) is on, so the
           replacement always renders the high-quality 15-tap blur. */
        float motionParams[4] = {
            g_visuals.motionStrength,
            g_visuals.motionDepth,
            g_visuals.motionForceStatic ? 1.0f : 0.0f,
            g_visuals.motionDebug ? 1.0f : 0.0f};
        g_realSetPixelShaderConstantF(self, 200, motionParams, 1);
        float motionParams2[4] = {g_visuals.motionShutterAngle / 360.0f,
                                  1.0f,
                                  g_visuals.motionJitter,
                                  g_visuals.motionMaxBlur};
        g_realSetPixelShaderConstantF(self, 201, motionParams2, 1);
        static bool loggedMotion = false;
        if (!loggedMotion) {
            loggedMotion = true;
            Log(EE_LEVEL_INFO,
                "display: motion blur replacement active (15-tap HQ, "
                "strength=%.2f, depth=%.0f, shutter=%.0f)",
                g_visuals.motionStrength, g_visuals.motionDepth,
                g_visuals.motionShutterAngle);
        }
    }

    if (SUCCEEDED(result) && shader && IsShadowShader(shader)) {
        if (g_realSetPixelShaderConstantF) {
            float shadowParams[4] = {g_visuals.shadowBias,
                                     g_visuals.shadowSlopeBias, 0.0f, 0.0f};
            g_realSetPixelShaderConstantF(self, 200, shadowParams, 1);
        }
		/* After the sun's mask pass draws, denoise its target. */
		g_shadowBlurArmed = (shader == g_worldShadowShader &&
		                     g_shadowBlurShader != NULL);
    } else {
        g_shadowBlurArmed = false;
    }

    return result;
}

/* Shadow-projection shaders are the only pixel shaders whose constant table
   carries both the PCF sample offsets and the screen->shadow matrix. */
bool BytesContainShadowProjectionConstants(const unsigned char* data,
                                           unsigned total) {
    static const char offsetsNeedle[] = "SampleOffsets";
    static const char matrixNeedle[] = "ScreenToShadowMatrix";
    const size_t offsetsLen = sizeof(offsetsNeedle) - 1;
    const size_t matrixLen = sizeof(matrixNeedle) - 1;
    bool hasOffsets = false;
    bool hasMatrix = false;
    for (unsigned i = 0; i + offsetsLen <= total; ++i) {
        if (memcmp(data + i, offsetsNeedle, offsetsLen) == 0) {
            hasOffsets = true;
            break;
        }
    }
    for (unsigned i = 0; i + matrixLen <= total; ++i) {
        if (memcmp(data + i, matrixNeedle, matrixLen) == 0) {
            hasMatrix = true;
            break;
        }
    }
    return hasOffsets && hasMatrix;
}

/* Read the shader's bytecode, log it, then substitute the replacement blob if
   one exists. Returns S_OK when the final shader is usable. */
HRESULT ProcessCreatedShader(IDirect3DDevice9* self, void** shaderPtr,
                             const char* kind, bool pixel) {
    void* shader = shaderPtr ? *shaderPtr : NULL;
    if (!shader) {
        return E_FAIL;
    }
    void** vt = *(void***)shader;
    if (!vt) {
        return E_FAIL;
    }
    GetShaderFunctionFn getFunction = (GetShaderFunctionFn)vt[4];
    if (!getFunction) {
        return S_OK;
    }
    UINT size = 0;
    if (FAILED(getFunction(shader, NULL, &size)) || size == 0 ||
        size > 4u * 1024u * 1024u) {
        static bool loggedSizeFailure = false;
        if (!loggedSizeFailure) {
            loggedSizeFailure = true;
            Log(EE_LEVEL_INFO,
                "display: shader create %s: GetFunction size query failed",
                kind);
        }
        return S_OK;
    }
    std::vector<unsigned char> bytes(size);
    UINT got = size;
    if (FAILED(getFunction(shader, bytes.data(), &got)) || got == 0) {
        return S_OK;
    }
    unsigned total = got;
    unsigned hash = 2166136261u;
    for (unsigned i = 0; i < total; ++i) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }

    bool isBloomShader = false;
    {
        static const char bloomNeedle[] = "BloomScale";
        const size_t bloomLen = sizeof(bloomNeedle) - 1;
        for (unsigned i = 0; i + bloomLen <= total; ++i) {
            if (memcmp(bytes.data() + i, bloomNeedle, bloomLen) == 0) {
                isBloomShader = true;
                break;
            }
        }
    }

    bool isMotionShader = false;
    {
        static const char motionNeedle[] = "PrevViewProjMatrix";
        const size_t motionLen = sizeof(motionNeedle) - 1;
        for (unsigned i = 0; i + motionLen <= total; ++i) {
            if (memcmp(bytes.data() + i, motionNeedle, motionLen) == 0) {
                isMotionShader = true;
                break;
            }
        }
    }

    std::vector<unsigned char> replacement;
    if (!FindShaderReplacement(hash, &replacement)) {
        if (pixel && IsPostShaderHash(hash)) {
            RememberPostShader((IDirect3DPixelShader9*)*shaderPtr);
            if (hash == 0xD468B043u) {
                g_gameplayPostShader = (IDirect3DPixelShader9*)*shaderPtr;
            } else if (hash == 0x76621975u) {
                g_menuPostShader = (IDirect3DPixelShader9*)*shaderPtr;
            }
        }
        if (isBloomShader) {
            RememberBloomShader((IDirect3DPixelShader9*)*shaderPtr);
        }
        if (isMotionShader) {
            RememberMotionShader((IDirect3DPixelShader9*)*shaderPtr);
        }
        if (pixel && BytesContainShadowProjectionConstants(bytes.data(), total)) {
            RememberShadowShader((IDirect3DPixelShader9*)*shaderPtr);
            if (hash == 0xB4275F22u) {
                g_worldShadowShader = (IDirect3DPixelShader9*)*shaderPtr;
            }
        }
        return S_OK;
    }

    /* Drop the original object and create the replacement. If that fails,
       recreate the original so rendering is never left without a shader. */
    ReleaseFn release = (ReleaseFn)vt[2];
    if (release) {
        release(shader);
    }
    *shaderPtr = NULL;

    HRESULT replaced;
    replaced = g_realCreatePixelShader(
        self, (const DWORD*)replacement.data(),
        (IDirect3DPixelShader9**)shaderPtr);
    Log(EE_LEVEL_INFO,
        "display: shader replace %s hash=%08X original=%u replacement=%u "
        "result=%08X",
        kind, hash, total, (unsigned)replacement.size(), (unsigned)replaced);

    if (FAILED(replaced)) {
        replaced = g_realCreatePixelShader(
            self, (const DWORD*)bytes.data(),
            (IDirect3DPixelShader9**)shaderPtr);
        Log(EE_LEVEL_WARN,
            "display: shader replacement failed for %s %08X; restored the "
            "original (result=%08X)",
            kind, hash, (unsigned)replaced);
    }
    if (pixel && IsPostShaderHash(hash)) {
        RememberPostShader((IDirect3DPixelShader9*)*shaderPtr);
        /* Set the gate pointers for replacement blobs too. They were only set
           on the no-blob path, so the frontend fallback gate saw NULL whenever
           the injected uber post was in use. */
        if (hash == 0xD468B043u) {
            g_gameplayPostShader = (IDirect3DPixelShader9*)*shaderPtr;
        } else if (hash == 0x76621975u) {
            g_menuPostShader = (IDirect3DPixelShader9*)*shaderPtr;
        }
    }
    if (isBloomShader) {
        RememberBloomShader((IDirect3DPixelShader9*)*shaderPtr);
    }
    if (isMotionShader) {
        RememberMotionShader((IDirect3DPixelShader9*)*shaderPtr);
    }
    if (SUCCEEDED(replaced) && pixel &&
        BytesContainShadowProjectionConstants(bytes.data(), total)) {
        RememberShadowShader((IDirect3DPixelShader9*)*shaderPtr);
        if (hash == 0xB4275F22u) {
            g_worldShadowShader = (IDirect3DPixelShader9*)*shaderPtr;
        }
    }
    return SUCCEEDED(replaced) ? S_OK : replaced;
}

struct AOQuadVertex { float x, y, z, w, u, v; };

void DrawAOQuad(IDirect3DDevice9* device, unsigned width, unsigned height) {
    AOQuadVertex vertices[4] = {
        {-0.5f, -0.5f, 0.0f, 1.0f, 0.0f, 0.0f},
        {(float)width - 0.5f, -0.5f, 0.0f, 1.0f, 1.0f, 0.0f},
        {-0.5f, (float)height - 0.5f, 0.0f, 1.0f, 0.0f, 1.0f},
        {(float)width - 0.5f, (float)height - 0.5f, 0.0f, 1.0f, 1.0f, 1.0f},
    };
    device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices,
                            sizeof(AOQuadVertex));
}

/* ---- shadow mask denoise ------------------------------------------------- */
void ReleaseShadowBlurTextures() {
    if (g_shadowBlurSourceSurface) {
        g_shadowBlurSourceSurface->Release();
        g_shadowBlurSourceSurface = NULL;
    }
    if (g_shadowBlurSource) {
        g_shadowBlurSource->Release();
        g_shadowBlurSource = NULL;
    }
    g_shadowBlurWidth = 0;
    g_shadowBlurHeight = 0;
    g_shadowBlurFormat = D3DFMT_UNKNOWN;
}

void CreateShadowBlurShader(IDirect3DDevice9* device) {
    if (!device || !g_realCreatePixelShader || g_shadowBlurShader) {
        return;
    }
    char modulePath[MAX_PATH] = {0};
    if (!GetModuleFileNameA(NULL, modulePath, MAX_PATH)) {
        return;
    }
    char* slash = strrchr(modulePath, '\\');
    if (!slash) {
        return;
    }
    *slash = '\0';
    char file[MAX_PATH];
    sprintf_s(file, sizeof(file), "%s\\EnslavedEnhanced\\plugins\\shadow\\blur.bin",
              modulePath);
    std::vector<unsigned char> blob;
    if (!ReadWholeFile(file, &blob) || blob.size() < 64) {
        Log(EE_LEVEL_WARN, "display: shadow blur blob missing: %s", file);
        return;
    }
    IDirect3DPixelShader9* shader = NULL;
    if (FAILED(g_realCreatePixelShader(device, (const DWORD*)blob.data(),
                                       &shader)) ||
        !shader) {
        Log(EE_LEVEL_WARN, "display: could not create the shadow blur shader");
        return;
    }
    g_shadowBlurShader = shader;
    Log(EE_LEVEL_INFO, "display: shadow mask denoise ready");
}

bool EnsureShadowBlurSource(IDirect3DDevice9* device,
                            const D3DSURFACE_DESC& target) {
    if (g_shadowBlurSource && g_shadowBlurWidth == target.Width &&
        g_shadowBlurHeight == target.Height &&
        g_shadowBlurFormat == target.Format) {
        return true;
    }
    ReleaseShadowBlurTextures();
    if (FAILED(device->CreateTexture(target.Width, target.Height, 1,
                                     D3DUSAGE_RENDERTARGET, target.Format,
                                     D3DPOOL_DEFAULT, &g_shadowBlurSource,
                                     NULL)) ||
        !g_shadowBlurSource) {
        return false;
    }
    if (FAILED(g_shadowBlurSource->GetSurfaceLevel(0, &g_shadowBlurSourceSurface)) ||
        !g_shadowBlurSourceSurface) {
        ReleaseShadowBlurTextures();   /* do not keep a half-built pair */
        return false;
    }
    g_shadowBlurWidth = target.Width;
    g_shadowBlurHeight = target.Height;
    g_shadowBlurFormat = target.Format;
    return true;
}

/* Everything the denoise pass changes, saved before and put back after, so the
   engine continues with exactly the device state it had. A full state block
   (D3DSBT_ALL) used to do this, but it snapshots every state on every pass and
   never covered the depth surface, which is not part of a state block. Two
   side effects are easy to miss and are handled explicitly: SetRenderTarget
   resets the viewport and scissor rect, and DrawPrimitiveUP clears stream 0. */
const D3DRENDERSTATETYPE kBlurRenderStates[] = {
    D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_LIGHTING, D3DRS_CULLMODE,
    D3DRS_ALPHABLENDENABLE, D3DRS_SCISSORTESTENABLE, D3DRS_COLORWRITEENABLE};
const unsigned kBlurRenderStateCount =
    sizeof(kBlurRenderStates) / sizeof(kBlurRenderStates[0]);
const D3DSAMPLERSTATETYPE kBlurSamplerStates[] = {
    D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER};
const unsigned kBlurSamplerStateCount =
    sizeof(kBlurSamplerStates) / sizeof(kBlurSamplerStates[0]);

struct ShadowBlurSavedState {
    IDirect3DSurface9* depth;
    D3DVIEWPORT9 viewport;
    RECT scissor;
    IDirect3DVertexShader9* vertexShader;
    IDirect3DPixelShader9* pixelShader;
    IDirect3DVertexDeclaration9* declaration;
    DWORD fvf;
    IDirect3DBaseTexture9* texture0;
    IDirect3DVertexBuffer9* stream0;
    UINT streamOffset;
    UINT streamStride;
    float pixelConstant0[4];
    DWORD renderStates[kBlurRenderStateCount];
    DWORD samplerStates[kBlurSamplerStateCount];
};

/* Every Get* below that returns an object adds a reference; RestoreShadowBlurState
   releases them. A failed Get leaves the field NULL, which is also what "nothing
   bound" reads as, so restoring it is correct either way. */
void SaveShadowBlurState(IDirect3DDevice9* device, ShadowBlurSavedState* s) {
    memset(s, 0, sizeof(*s));
    device->GetDepthStencilSurface(&s->depth);
    device->GetViewport(&s->viewport);
    device->GetScissorRect(&s->scissor);
    device->GetVertexShader(&s->vertexShader);
    device->GetPixelShader(&s->pixelShader);
    device->GetVertexDeclaration(&s->declaration);
    device->GetFVF(&s->fvf);
    device->GetTexture(0, &s->texture0);
    device->GetStreamSource(0, &s->stream0, &s->streamOffset, &s->streamStride);
    device->GetPixelShaderConstantF(0, s->pixelConstant0, 1);
    for (unsigned i = 0; i < kBlurRenderStateCount; ++i) {
        device->GetRenderState(kBlurRenderStates[i], &s->renderStates[i]);
    }
    for (unsigned i = 0; i < kBlurSamplerStateCount; ++i) {
        device->GetSamplerState(0, kBlurSamplerStates[i], &s->samplerStates[i]);
    }
}

void RestoreShadowBlurState(IDirect3DDevice9* device, ShadowBlurSavedState* s) {
    device->SetTexture(0, s->texture0);
    device->SetPixelShader(s->pixelShader);
    device->SetPixelShaderConstantF(0, s->pixelConstant0, 1);
    device->SetVertexShader(s->vertexShader);
    if (s->declaration) {
        device->SetVertexDeclaration(s->declaration);
    } else if (s->fvf) {
        device->SetFVF(s->fvf);
    }
    device->SetStreamSource(0, s->stream0, s->streamOffset, s->streamStride);
    for (unsigned i = 0; i < kBlurRenderStateCount; ++i) {
        device->SetRenderState(kBlurRenderStates[i], s->renderStates[i]);
    }
    for (unsigned i = 0; i < kBlurSamplerStateCount; ++i) {
        device->SetSamplerState(0, kBlurSamplerStates[i], s->samplerStates[i]);
    }
    /* The depth surface first: binding a depth surface also resets the
       viewport and scissor, which are put back right after. */
    device->SetDepthStencilSurface(s->depth);
    device->SetViewport(&s->viewport);
    device->SetScissorRect(&s->scissor);

    if (s->depth) s->depth->Release();
    if (s->vertexShader) s->vertexShader->Release();
    if (s->pixelShader) s->pixelShader->Release();
    if (s->declaration) s->declaration->Release();
    if (s->texture0) s->texture0->Release();
    if (s->stream0) s->stream0->Release();
}

void RunShadowBlur(IDirect3DDevice9* device) {
    if (!device || !g_shadowBlurShader || g_inShadowBlur) {
        return;
    }
    IDirect3DSurface9* target = NULL;
    if (FAILED(device->GetRenderTarget(0, &target)) || !target) {
        return;
    }
    D3DSURFACE_DESC desc;
    if (FAILED(target->GetDesc(&desc)) ||
        (desc.Format != D3DFMT_A16B16G16R16F &&
         desc.Format != D3DFMT_A32B32G32R32F)) {
        /* Only the float attenuation target; never the LDR scene colour. */
        target->Release();
        return;
    }
    if (!EnsureShadowBlurSource(device, desc)) {
        target->Release();
        return;
    }

    g_inShadowBlur = true;
    /* The copy changes no device state, so a failure here leaves nothing to
       undo and the engine's mask is simply left un-denoised. */
    if (SUCCEEDED(device->StretchRect(target, NULL, g_shadowBlurSourceSurface,
                                      NULL, D3DTEXF_NONE))) {
        ShadowBlurSavedState saved;
        SaveShadowBlurState(device, &saved);
        const DWORD writeMask = saved.renderStates[kBlurRenderStateCount - 1];

        D3DVIEWPORT9 viewport = {0, 0, desc.Width, desc.Height, 0.0f, 1.0f};
        device->SetRenderTarget(0, target);
        device->SetDepthStencilSurface(NULL);
        device->SetViewport(&viewport);
        device->SetVertexShader(NULL);
        device->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        device->SetRenderState(D3DRS_LIGHTING, FALSE);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        device->SetRenderState(D3DRS_COLORWRITEENABLE, writeMask);
        device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        float params[4] = {1.0f / (float)desc.Width,
                           1.0f / (float)desc.Height, 0.0f, 0.0f};
        device->SetPixelShader(g_shadowBlurShader);
        device->SetTexture(0, g_shadowBlurSource);
        device->SetPixelShaderConstantF(0, params, 1);
        DrawAOQuad(device, desc.Width, desc.Height);

        RestoreShadowBlurState(device, &saved);
    }
    g_inShadowBlur = false;
    target->Release();
}

HRESULT STDMETHODCALLTYPE DrawPrimitiveDetour(IDirect3DDevice9* self,
                                              D3DPRIMITIVETYPE type,
                                              UINT start, UINT count) {
    if (!g_realDrawPrimitive) {
        return D3DERR_INVALIDCALL;
    }
    if (g_inShadowBlur) {
        return g_realDrawPrimitive(self, type, start, count);
    }
    HRESULT result = g_realDrawPrimitive(self, type, start, count);
    if (g_shadowBlurArmed && !g_inShadowBlur) {
        g_shadowBlurArmed = false;
        RunShadowBlur(self);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveDetour(
    IDirect3DDevice9* self, D3DPRIMITIVETYPE type, INT baseVertex,
    UINT minIndex, UINT numVertices, UINT startIndex, UINT primitiveCount) {
    if (!g_realDrawIndexedPrimitive) {
        return D3DERR_INVALIDCALL;
    }
    if (g_inShadowBlur) {
        return g_realDrawIndexedPrimitive(
            self, type, baseVertex, minIndex, numVertices, startIndex,
            primitiveCount);
    }
    HRESULT result = g_realDrawIndexedPrimitive(
        self, type, baseVertex, minIndex, numVertices, startIndex,
        primitiveCount);
    if (g_shadowBlurArmed && !g_inShadowBlur) {
        g_shadowBlurArmed = false;
        RunShadowBlur(self);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE DrawPrimitiveUPDetour(
    IDirect3DDevice9* self, D3DPRIMITIVETYPE type, UINT primitiveCount,
    const void* vertexData, UINT stride) {
    if (!g_realDrawPrimitiveUP) {
        return D3DERR_INVALIDCALL;
    }
    if (g_inShadowBlur) {
        return g_realDrawPrimitiveUP(self, type, primitiveCount, vertexData,
                                     stride);
    }
    HRESULT result =
        g_realDrawPrimitiveUP(self, type, primitiveCount, vertexData, stride);
    if (g_shadowBlurArmed && !g_inShadowBlur) {
        g_shadowBlurArmed = false;
        RunShadowBlur(self);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUPDetour(
    IDirect3DDevice9* self, D3DPRIMITIVETYPE type, UINT minVertexIndex,
    UINT numVertices, UINT primitiveCount, const void* indexData,
    D3DFORMAT indexFormat, const void* vertexData, UINT stride) {
    if (!g_realDrawIndexedPrimitiveUP) {
        return D3DERR_INVALIDCALL;
    }
    if (g_inShadowBlur) {
        return g_realDrawIndexedPrimitiveUP(
            self, type, minVertexIndex, numVertices, primitiveCount,
            indexData, indexFormat, vertexData, stride);
    }
    HRESULT result = g_realDrawIndexedPrimitiveUP(
        self, type, minVertexIndex, numVertices, primitiveCount, indexData,
        indexFormat, vertexData, stride);
    if (g_shadowBlurArmed && !g_inShadowBlur) {
        g_shadowBlurArmed = false;
        RunShadowBlur(self);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE CreatePixelShaderDetour(
    IDirect3DDevice9* self, const DWORD* function,
    IDirect3DPixelShader9** shader) {
    if (!g_realCreatePixelShader) {
        return D3DERR_INVALIDCALL;
    }
    HRESULT result = g_realCreatePixelShader(self, function, shader);
    if (SUCCEEDED(result) && shader && *shader) {
        HRESULT processed = ProcessCreatedShader(
            self, (void**)shader, "ps", true);
        if (FAILED(processed)) {
            return processed;
        }
    }
    return result;
}

void HookCreateDevice(void** vtable) {
    if (!vtable) {
        return;
    }
    if (vtable[kVtableCreateDevice] == (void*)&CreateDeviceDetour) {
        return;
    }
    void* previous = hook::PatchVtable(vtable, kVtableCreateDevice,
                                       (void*)&CreateDeviceDetour);
    if (!previous) {
        Log(EE_LEVEL_ERROR, "display: could not hook CreateDevice");
        return;
    }
    if (!g_realCreateDevice) {
        g_realCreateDevice = (CreateDeviceFn)previous;
    }
    Log(EE_LEVEL_INFO, "display: IDirect3D9::CreateDevice hooked (real %p)", previous);
}

void HookDevice(IDirect3DDevice9* device) {
    if (!device) {
        return;
    }
    void** vtable = *(void***)device;
    if (!vtable) {
        return;
    }

    HookMsaaHooks(device);

    if (g_settings.enabled && g_settings.maxAnisotropy > 1 &&
        vtable[kVtableSetSamplerState] != (void*)&SetSamplerStateDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableSetSamplerState,
                                           (void*)&SetSamplerStateDetour);
        if (!previous) {
            Log(EE_LEVEL_ERROR, "display: could not hook SetSamplerState");
        } else {
            if (!g_realSetSamplerState) {
                g_realSetSamplerState = (SetSamplerStateFn)previous;
            }
            Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::SetSamplerState "
                "hooked (real %p); anisotropy ceiling %ux", previous,
                g_settings.maxAnisotropy);
        }
    }

    if (vtable[kVtableCreatePixelShader] != (void*)&CreatePixelShaderDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableCreatePixelShader,
                                           (void*)&CreatePixelShaderDetour);
        if (!previous) {
            Log(EE_LEVEL_ERROR, "display: could not hook CreatePixelShader");
        } else {
            if (!g_realCreatePixelShader) {
                g_realCreatePixelShader = (CreatePixelShaderFn)previous;
            }
            Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::CreatePixelShader "
                "hooked (real %p)", previous);
        }
    }

    CreateShadowBlurShader(device);

    if (vtable[81] != (void*)&DrawPrimitiveDetour) {
        void* previous = hook::PatchVtable(vtable, 81, (void*)&DrawPrimitiveDetour);
        if (previous && !g_realDrawPrimitive) {
            g_realDrawPrimitive = (DrawPrimitiveFn)previous;
        }
    }
    if (vtable[82] != (void*)&DrawIndexedPrimitiveDetour) {
        void* previous = hook::PatchVtable(vtable, 82,
                                           (void*)&DrawIndexedPrimitiveDetour);
        if (previous && !g_realDrawIndexedPrimitive) {
            g_realDrawIndexedPrimitive = (DrawIndexedPrimitiveFn)previous;
        }
    }
    if (vtable[83] != (void*)&DrawPrimitiveUPDetour) {
        void* previous = hook::PatchVtable(vtable, 83,
                                           (void*)&DrawPrimitiveUPDetour);
        if (previous && !g_realDrawPrimitiveUP) {
            g_realDrawPrimitiveUP = (DrawPrimitiveUPFn)previous;
        }
    }
    if (vtable[84] != (void*)&DrawIndexedPrimitiveUPDetour) {
        void* previous = hook::PatchVtable(
            vtable, 84, (void*)&DrawIndexedPrimitiveUPDetour);
        if (previous && !g_realDrawIndexedPrimitiveUP) {
            g_realDrawIndexedPrimitiveUP = (DrawIndexedPrimitiveUPFn)previous;
        }
    }

    if (vtable[kVtableSetPixelShader] != (void*)&SetPixelShaderDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableSetPixelShader,
                                           (void*)&SetPixelShaderDetour);
        if (!previous) {
            Log(EE_LEVEL_ERROR, "display: could not hook SetPixelShader");
        } else {
            if (!g_realSetPixelShader) {
                g_realSetPixelShader = (SetPixelShaderFn)previous;
            }
            if (!g_realSetPixelShaderConstantF) {
                g_realSetPixelShaderConstantF =
                    (SetPixelShaderConstantFFn)vtable[kVtableSetPixelShaderConstantF];
            }
            Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::SetPixelShader hooked "
                "(real %p); post-process visual constant c100 is live", previous);
        }
    }

    if (vtable[kVtableReset] != (void*)&ResetDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableReset, (void*)&ResetDetour);
        if (!previous) {
            Log(EE_LEVEL_ERROR, "display: could not hook Reset");
        } else {
            if (!g_realReset) {
                g_realReset = (ResetFn)previous;
            }
            Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::Reset hooked (real %p)",
                previous);
        }
    }

    if (vtable[kVtablePresent] != (void*)&PresentDetour) {
        void* previous = hook::PatchVtable(vtable, kVtablePresent,
                                           (void*)&PresentDetour);
        if (!previous) {
            Log(EE_LEVEL_ERROR, "display: could not hook Present");
            return;
        }
        if (!g_realPresent) {
            g_realPresent = (PresentFn)previous;
        }
        Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::Present hooked (real %p)",
            previous);
    }
}

IDirect3D9* WINAPI Direct3DCreate9Detour(UINT sdkVersion) {
    IDirect3D9* direct3d = g_realDirect3DCreate9(sdkVersion);
    if (!direct3d) {
        Log(EE_LEVEL_ERROR, "display: Direct3DCreate9 returned null");
        return NULL;
    }
    g_d3d9 = direct3d;
    /* The device list is available now, before the engine performs its first
       viewport resize. Clamp an impossible fullscreen size here so the engine
       never rebuilds the projection and HUD from it. */
    ValidateConfiguredFullscreenMode(direct3d, g_settings.fullscreen == 1);
    HookCreateDevice(*(void***)direct3d);
    return direct3d;
}

/* ---- settings file -------------------------------------------------------- */
const char* kDefaultIni =
    "; Enslaved: Odyssey to the West - Enhanced by FrankenSama\r\n"
    "; Display settings. Edit, save, then restart the game.\r\n"
    ";\r\n"
    "; The game's own RESOLUTION row is inert while this is installed; change the values here instead.\r\n"
    "; Anything the driver does not offer falls back to the game's own value and is logged.\r\n"
    "\r\n"
    "[Display]\r\n"
    "; Master switch: 0 leaves the game's display settings untouched.\r\n"
    "Enabled=1\r\n"
    "; 1 = pick the monitor's current 16:9/16:10/21:9 mode at startup; 0 = use Width/Height below.\r\n"
    "AutoResolution=1\r\n"
    "\r\n"
    "; Render width in pixels; 0 = the game's choice and ignored when AutoResolution=1.\r\n"
    "Width=0\r\n"
    "; Render height in pixels; 0 = the game's choice and ignored when AutoResolution=1.\r\n"
    "Height=0\r\n"
    "; -1 = as the game asked, 0 = windowed, 1 = fullscreen.\r\n"
    "Fullscreen=-1\r\n"
    "; 1 = borderless window covering the monitor; only used when Fullscreen=0.\r\n"
    "Borderless=0\r\n"
    "; Fullscreen refresh rate in Hz; 0 = let Direct3D pick.\r\n"
    "RefreshHz=0\r\n"
    "; 1 = if the fullscreen size is unavailable, use a borderless window at that render size.\r\n"
    "BorderlessFallback=1\r\n"
    "; 1 = keep the chosen size when the game asks for the desktop mode on level loads.\r\n"
    "KeepResolutionOnReset=1\r\n"
    "; 1 = rewrite the engine's own resize request to the size above so world and HUD stay in sync.\r\n"
    "KeepEngineSize=1\r\n"
    "; 0 = no vertical sync, 1 = on; the game's own VSync row is ignored.\r\n"
    "VSync=0\r\n"
    "\r\n"
    "; Raise anisotropic filtering to this ceiling (16 = 16x); 0 or 1 leaves the game's value.\r\n"
    "MaxAnisotropy=16\r\n"
    "\r\n"
    "; Force MSAA on the swap chain: 0 = the game's choice (it asks for none), or 2/4/8 samples.\r\n"
    "; The world renders to an offscreen target, so this only affects the HUD path;\r\n"
    "; the Visuals tab's MSAA value is the one that anti-aliases the scene.\r\n"
    "MSAA=0\r\n"
    "\r\n"    "; 1 = update the water reflection every frame; 0 = the game's stock 40 Hz capture cadence.\r\n"
    "WaterReflectionUnlock=1\r\n"
    "; Square water reflection target resolution: 256 = stock, 512, 1024 or 2048.\r\n"
    "WaterReflectionResolution=1024\r\n"
    "; 1 = 10-bit SDR backbuffer (A2R10G10B10) in windowed/borderless mode (default); 0 = stock 8-bit.\r\n"
    "TenBitOutput=1\r\n"
    "; 1 = keep foliage-family meshes visible at all distances (default); 0 = stock per-mesh draw distances.\r\n"
    "FoliageUncull=1\r\n"
    "; 1 = keep Massive LOD buildings in their high-detail form at all distances (default); 0 = stock distance swaps.\r\n"
    "MassiveLodHighDetail=1\r\n"
    "; 1 = fix the overbright D3D10 HUD by compositing the canvas pass in LDR (default); 0 = stock D3D10 HUD path.\r\n"
    "D3D10HudFix=1\r\n"
    "; Cap the native D3D10 renderer's MSAA sample count: 1 = off/fastest (default), 2/4/8 = cap, 0 = engine stock.\r\n"
    "D3D10MaxMsaa=1\r\n"
    "\r\n"
    "; 1 = Hor+ field of view on screens wider than 16:9; 0 = the game's own FOV.\r\n"
    "FovMode=1\r\n"
    "; Percent of the calculated FOV widening (100 = full Hor+).\r\n"
    "FovStrength=100\r\n"
    "; Maximum mapped FOV in degrees; 90 keeps the speed effect out of the fisheye range.\r\n"
    "FovMax=90\r\n"
    "; Fixed FOV in degrees; 0 = use the live Hor+ map (positive is a diagnostic override).\r\n"
    "FovFixed=0\r\n"
    "; Nominal FOV for the log line; the live value is read from the game.\r\n"
    "BaseFov=65\r\n";

void WriteDefaultIniIfMissing(const std::string& path) {
    if (path.empty()) {
        return;
    }
    if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        Log(EE_LEVEL_WARN, "display: could not write %s", path.c_str());
        return;
    }
    DWORD written = 0;
    WriteFile(file, kDefaultIni, (DWORD)strlen(kDefaultIni), &written, NULL);
    CloseHandle(file);
    Log(EE_LEVEL_INFO, "display: wrote the default settings to %s", path.c_str());
}

const char* kDefaultVisualsIni =
    "; Enslaved Enhanced - visual effects\r\n"
    "; Edited by the F10 Visuals tab; delete this file to restore these defaults.\r\n"
    "\r\n"
    "[Visuals]\r\n"
    "; 1 = enable the GT7 tonemapper; 0 = use the game's own tonemap.\r\n"
    "TonemapEnabled=1\r\n"
    "; Strength of the GT7 tonemapper, 0.00-1.00.\r\n"
    "TonemapStrength=0.5\r\n"
    "; Colour saturation multiplier, 0.50-2.00.\r\n"
    "Saturation=1.05\r\n"
    "\r\n"
    "; Internal render resolution as a percent of output pixels, 100-400 (applies on the next launch).\r\n"
    "Supersampling=100\r\n"
    "; Offscreen world MSAA sample count: 0 = off, 2/4/8 = samples (experimental; enabling needs a restart).\r\n"
    "MSAA=0\r\n"
    "\r\n"
    "; 1 = enable the bloom pass; 0 = off.\r\n"
    "Bloom=1\r\n"
    "; Brightness threshold where bloom starts, 0.50-4.00.\r\n"
    "BloomThreshold=1.15\r\n"
    "; Soft-knee width of the bloom threshold, 0.05-3.00.\r\n"
    "BloomKnee=0.8\r\n"
    "; Karis-average weighting for bloom, 0.00-1.00.\r\n"
    "BloomKaris=1.0\r\n"
    "; Bloom brightness multiplier, 0.00-2.00.\r\n"
    "BloomStrength=1.0\r\n"
    "\r\n"
    "; Strength of the motion-blur replacement, 0.00-2.00 (active while the in-game MOTION BLUR option is on).\r\n"
    "MotionBlurStrength=1.0\r\n"
    "; Depth cutoff in world units for the motion-blur depth guard, 1-1000.\r\n"
    "MotionBlurDepth=60\r\n"
    "; 1 = force static/camera motion into the blur (hidden tuning); 0 = normal.\r\n"
    "MotionForceCamera=0\r\n"
    "; 1 = show the motion-blur debug depth view; 0 = off.\r\n"
    "MotionDebug=0\r\n"
    "; Shutter angle in degrees, 0-360, controlling motion-blur length.\r\n"
    "MotionShutterAngle=180\r\n"
    "; Motion-blur sample jitter amount, 0.00-1.00.\r\n"
    "MotionBlurJitter=1.0\r\n"
    "; Maximum motion-blur offset as a fraction of the screen, 0.001-0.100.\r\n"
    "MotionBlurMaxUV=0.02\r\n"
    "\r\n"
    "; Global texture LOD bias, -3.0-1.0 (negative is sharper).\r\n"
    "MipBias=0.0\r\n"
    "; Model LOD bias, -3 highest detail to +3 lowest (0 = stock).\r\n"
    "ModelLodBias=0\r\n"
    "\r\n"
    "; Hidden shadow depth bias at receiver lookups, 0.0-0.2.\r\n"
    "ShadowBias=0.0\r\n"
    "; Hidden shadow slope-scaled bias at receiver lookups, 0.0-8.0.\r\n"
    "ShadowSlopeBias=0.0\r\n"
    "; Hidden D3D10 shadow PCF disk radius in shadow-map texels, 0-20 (0 = shader default 10.0).\r\n"
    "ShadowRadius=10.0\r\n"
    "; 1 = D3D10 shadow-mask 3x3 denoise pass on; 0 = off (read-only hidden key).\r\n"
    "ShadowDenoise=1\r\n"
    "; Hidden post-tonemap unsharp-mask amount, 0.0-1.0.\r\n"
    "Sharpen=0.0\r\n"
    "\r\n"
    "; Hidden D3D10 Specular AA strength, 0.0-1.0.\r\n"
    "SpecularAAStrength=0.5\r\n"
    "; Hidden D3D10 Specular AA variance scale, 0.0-512.0.\r\n"
    "SpecularAAVariance=64.0\r\n"
    "\r\n"
    "; 1 = enable PCSS soft shadows on the D3D10 renderer; 0 = fixed-radius PCF.\r\n"
    "ShadowPCSS=1\r\n"
    "; PCSS penumbra width per unit of receiver-blocker depth difference, 200-4000.\r\n"
    "ShadowPCSSScale=1600.0\r\n"
    "; PCSS minimum filter radius in shadow-map texels, 1-16.\r\n"
    "ShadowPCSSMinRadius=6.0\r\n"
    "; PCSS maximum filter radius in shadow-map texels, 8-32 (keep near 18 with 32 taps).\r\n"
    "ShadowPCSSMaxRadius=18.0\r\n"
    "; PCSS blocker-search disk radius in shadow-map texels, 4-32.\r\n"
    "ShadowPCSSSearchRadius=18.0\r\n";

void WriteDefaultVisualsIniIfMissing(const std::string& path) {
    if (path.empty()) {
        return;
    }
    if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return;
    }
    HANDLE file = CreateFileA(path.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        Log(EE_LEVEL_WARN, "display: could not write %s", path.c_str());
        return;
    }
    DWORD written = 0;
    WriteFile(file, kDefaultVisualsIni,
              (DWORD)strlen(kDefaultVisualsIni), &written, NULL);
    CloseHandle(file);
    Log(EE_LEVEL_INFO, "display: wrote the default visual settings to %s",
        path.c_str());
}

void LoadSettings(const std::string& path) {
    const char* ini = path.empty() ? NULL : path.c_str();

    g_settings.enabled = GetPrivateProfileIntA("Display", "Enabled", 1, ini) != 0;
    g_settings.autoResolution = GetPrivateProfileIntA("Display", "AutoResolution", 1, ini) != 0;
    g_settings.width = (unsigned)GetPrivateProfileIntA("Display", "Width", 0, ini);
    g_settings.height = (unsigned)GetPrivateProfileIntA("Display", "Height", 0, ini);
    g_settings.refreshHz = (unsigned)GetPrivateProfileIntA("Display", "RefreshHz", 0, ini);
    g_settings.fullscreen = GetPrivateProfileIntA("Display", "Fullscreen", -1, ini);
    g_settings.borderless =
        GetPrivateProfileIntA("Display", "Borderless", 0, ini) != 0;
    g_settings.borderlessFallback =
        GetPrivateProfileIntA("Display", "BorderlessFallback", 1, ini) != 0;
    g_settings.vsync = GetPrivateProfileIntA("Display", "VSync", 0, ini);
    g_settings.keepResolutionOnReset =
        GetPrivateProfileIntA("Display", "KeepResolutionOnReset", 1, ini) != 0;
    g_settings.keepEngineSize =
        GetPrivateProfileIntA("Display", "KeepEngineSize", 1, ini) != 0;

    g_settings.fovMode = GetPrivateProfileIntA("Display", "FovMode", 1, ini);
    if (g_settings.fovMode != 0) {
        g_settings.fovMode = 1;
    }
    char fovBuffer[32];
    GetPrivateProfileStringA("Display", "BaseFov", "65", fovBuffer,
                             (DWORD)sizeof(fovBuffer), ini);
    g_settings.baseFov = (float)atof(fovBuffer);
    if (g_settings.baseFov < 10.0f || g_settings.baseFov > 170.0f) {
        g_settings.baseFov = 65.0f;
    }
    g_settings.fovStrength =
        GetPrivateProfileIntA("Display", "FovStrength", 100, ini);
    if (g_settings.fovStrength < 0) {
        g_settings.fovStrength = 0;
    }
    if (g_settings.fovStrength > 200) {
        g_settings.fovStrength = 200;
    }
    GetPrivateProfileStringA("Display", "FovFixed", "0", fovBuffer,
                             (DWORD)sizeof(fovBuffer), ini);
    g_settings.fovFixed = (float)atof(fovBuffer);
    if (g_settings.fovFixed < 0.0f) {
        g_settings.fovFixed = 0.0f;
    }
    GetPrivateProfileStringA("Display", "FovMax", "90", fovBuffer,
                             (DWORD)sizeof(fovBuffer), ini);
    g_settings.fovMax = (float)atof(fovBuffer);
    if (g_settings.fovMax < 30.0f) {
        g_settings.fovMax = 30.0f;
    }
    if (g_settings.fovMax > 170.0f) {
        g_settings.fovMax = 170.0f;
    }

    g_settings.maxAnisotropy =
        (unsigned)GetPrivateProfileIntA("Display", "MaxAnisotropy", 16, ini);
    if (g_settings.maxAnisotropy > 16) {
        g_settings.maxAnisotropy = 16;
    }

    g_settings.msaa = (unsigned)GetPrivateProfileIntA("Display", "MSAA", 0, ini);
    if (g_settings.msaa != 0 && g_settings.msaa != 2 &&
        g_settings.msaa != 4 && g_settings.msaa != 8) {
        Log(EE_LEVEL_WARN, "display: MSAA=%u is not one of 0/2/4/8; ignoring it",
            g_settings.msaa);
        g_settings.msaa = 0;
    }

    g_settings.waterReflectionUnlock =
        GetPrivateProfileIntA("Display", "WaterReflectionUnlock", 1, ini) != 0;
    g_settings.waterReflectionResolution = (unsigned)GetPrivateProfileIntA(
        "Display", "WaterReflectionResolution", 1024, ini);
    if (g_settings.waterReflectionResolution != 256 &&
        g_settings.waterReflectionResolution != 512 &&
        g_settings.waterReflectionResolution != 1024 &&
        g_settings.waterReflectionResolution != 2048) {
        Log(EE_LEVEL_WARN, "display: WaterReflectionResolution=%u is not 256, "
            "512, 1024 or 2048 - using 1024",
            g_settings.waterReflectionResolution);
        g_settings.waterReflectionResolution = 1024;
    }

    g_settings.tenBitOutput =
        GetPrivateProfileIntA("Display", "TenBitOutput", 1, ini) != 0;

    g_settings.foliageUncull =
        GetPrivateProfileIntA("Display", "FoliageUncull", 1, ini) != 0;

    g_settings.massiveLodHighDetail =
        GetPrivateProfileIntA("Display", "MassiveLodHighDetail", 1, ini) != 0;

    g_settings.d3d10HudFix =
        GetPrivateProfileIntA("Display", "D3D10HudFix", 1, ini) != 0;

    g_settings.d3d10MaxMsaa =
        (int)GetPrivateProfileIntA("Display", "D3D10MaxMsaa", 1, ini);
    if (g_settings.d3d10MaxMsaa < 0) {
        g_settings.d3d10MaxMsaa = 1;
    }

    if ((g_settings.width > 0) != (g_settings.height > 0)) {
        Log(EE_LEVEL_WARN, "display: Width and Height must be set together; "
            "ignoring the one that was given");
        g_settings.width = 0;
        g_settings.height = 0;
    }
}

void LogSettings() {
    char refresh[32];
    if (g_settings.refreshHz > 0) {
        _snprintf_s(refresh, sizeof(refresh), _TRUNCATE, "%uHz", g_settings.refreshHz);
    } else {
        _snprintf_s(refresh, sizeof(refresh), _TRUNCATE, "as the game asked");
    }

    char resolution[32];
    if (g_settings.width > 0) {
        _snprintf_s(resolution, sizeof(resolution), _TRUNCATE, "%ux%u",
                    g_settings.width, g_settings.height);
    } else {
        _snprintf_s(resolution, sizeof(resolution), _TRUNCATE, "as the game asked");
    }

    Log(EE_LEVEL_INFO, "display: settings: enabled=%d autoResolution=%d resolution=%s refresh=%s "
        "fullscreen=%d borderless=%d borderlessFallback=%d vsync=%d "
        "keepResolutionOnReset=%d keepEngineSize=%d",
        g_settings.enabled ? 1 : 0, g_settings.autoResolution ? 1 : 0,
        resolution, refresh, g_settings.fullscreen,
        g_settings.borderless ? 1 : 0, g_settings.borderlessFallback ? 1 : 0,
        g_settings.vsync,
        g_settings.keepResolutionOnReset ? 1 : 0,
        g_settings.keepEngineSize ? 1 : 0);

    Log(EE_LEVEL_INFO, "display: field of view: mode=%s base=%.1f strength=%d%% "
        "fixed=%.1f max=%.1f",
        g_settings.fovMode ? "Hor+ wider than 16:9" : "game's own",
        g_settings.baseFov, g_settings.fovStrength, g_settings.fovFixed,
        g_settings.fovMax);

    Log(EE_LEVEL_INFO, "display: anisotropic filtering: %s",
        g_settings.maxAnisotropy > 1 ? "raise every aniso sampler to the ceiling"
                                     : "leave the game's own value alone");

    if (g_settings.msaa > 0) {
        Log(EE_LEVEL_INFO, "display: multisample: force %ux if the driver offers it",
            g_settings.msaa);
    } else {
        Log(EE_LEVEL_INFO, "display: multisample: leave the game's own value alone");
    }

    Log(EE_LEVEL_INFO, "display: water reflection cadence: %s",
        g_settings.waterReflectionUnlock
            ? "every frame (WaterReflectionUnlock=1)"
            : "the game's stock 40 Hz capture cadence (WaterReflectionUnlock=0)");
    Log(EE_LEVEL_INFO, "display: water reflection target: %ux%u%s",
        g_settings.waterReflectionResolution,
        g_settings.waterReflectionResolution,
        g_settings.waterReflectionResolution == 256 ? " (stock)" : "");
    Log(EE_LEVEL_INFO, "display: 10-bit SDR output: %s",
        g_settings.tenBitOutput ? "enabled (TenBitOutput=1)"
                                : "disabled (TenBitOutput=0)");
    Log(EE_LEVEL_INFO, "display: foliage distance culling: %s",
        g_settings.foliageUncull
            ? "off - foliage stays visible at any distance (FoliageUncull=1)"
            : "stock per-mesh draw distances (FoliageUncull=0)");
    Log(EE_LEVEL_INFO, "display: Massive LOD buildings: %s",
        g_settings.massiveLodHighDetail
            ? "always high-detail at any distance (MassiveLodHighDetail=1)"
            : "stock distance swaps between placeholder and high-detail pieces "
              "(MassiveLodHighDetail=0)");
    Log(EE_LEVEL_INFO, "display: D3D10 HUD fix: %s",
        g_settings.d3d10HudFix
            ? "enabled (LDR overlay keeps the HUD out of the HDR tonemap; D3D10HudFix=1)"
            : "disabled (stock D3D10 HUD path; D3D10HudFix=0)");

    if (!g_settings.enabled) {
        Log(EE_LEVEL_INFO, "display: disabled in display.ini; nothing will be changed");
    }
}

std::string ModuleDirectory() {
    HMODULE self = NULL;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)&ModuleDirectory, &self) || !self) {
        return std::string();
    }
    char path[MAX_PATH];
    const DWORD length = GetModuleFileNameA(self, path, (DWORD)sizeof(path));
    if (length == 0 || length >= sizeof(path)) {
        return std::string();
    }
    const std::string full(path, length);
    const size_t slash = full.find_last_of("\\/");
    return (slash == std::string::npos) ? std::string() : full.substr(0, slash);
}

} // namespace

extern "C" __declspec(dllexport) void __cdecl EEMenuFrameSetOffset(int step) {
    if (step < -100) step = -100;
    if (step > 100) step = 100;
    g_menuFrameWorldOffset = (float)step * kMenuFrameWorldUnitsPerStep;
}

extern "C" __declspec(dllexport) int __cdecl EEMenuFrameGetOffset(void) {
    const float steps = g_menuFrameWorldOffset / kMenuFrameWorldUnitsPerStep;
    return (int)(steps >= 0.0f ? steps + 0.5f : steps - 0.5f);
}

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    const std::string directory = ModuleDirectory();
    g_iniPath = directory.empty() ? std::string() : directory + "\\display.ini";
    WriteDefaultIniIfMissing(g_iniPath);
    LoadSettings(g_iniPath);
    LogSettings();
    {
        /* Main-menu reflection frame offset is persisted alongside the other
           menu-face controls in hudscale.ini. hudscale pushes live changes
           through EEMenuFrameSetOffset; this picks up the saved value at
           launch (display.asi normally initializes before hudscale.asi). */
        const std::string hudIni = directory.empty() ? std::string()
            : directory + "\\hudscale.ini";
        int frameY = kMenuFrameDefaultStep;
        if (!hudIni.empty() &&
            GetFileAttributesA(hudIni.c_str()) != INVALID_FILE_ATTRIBUTES) {
            const int hudEnabled =
                GetPrivateProfileIntA("HUD", "Enabled", 1, hudIni.c_str());
            frameY = hudEnabled
                ? GetPrivateProfileIntA("HUD", "MenuFrameY",
                                        kMenuFrameDefaultStep, hudIni.c_str())
                : 0;
        }
        if (frameY < -100) frameY = -100;
        if (frameY > 100) frameY = 100;
        g_menuFrameWorldOffset =
            (float)frameY * kMenuFrameWorldUnitsPerStep;
    }
    if (g_settings.enabled) {
        ApplyUserEngineIniOverrides();
        if (g_settings.d3d10HudFix && WantsD3D10Renderer()) {
            InstallD3D10HudFix();
        }
    }

    g_visualsIniPath =
        directory.empty() ? std::string() : directory + "\\visuals.ini";
    WriteDefaultVisualsIniIfMissing(g_visualsIniPath);
    ReadVisualsIni();
    Log(EE_LEVEL_INFO,
        "display: visuals: tonemap=%d strength=%.2f saturation=%.2f msaa=%u "
        "shadowRadius=%.2f shadowDenoise=%d pcss=%d pcssScale=%.1f "
        "pcssMinR=%.2f pcssMaxR=%.2f pcssSearchR=%.1f",
        g_visuals.tonemapEnabled, g_visuals.tonemapStrength,
        g_visuals.saturation, g_visuals.msaa, g_visuals.shadowRadius,
        g_visuals.shadowDenoise, g_visuals.shadowPCSS,
        g_visuals.shadowPCSSScale, g_visuals.shadowPCSSMinRadius,
        g_visuals.shadowPCSSMaxRadius, g_visuals.shadowPCSSSearchRadius);

    /* The engine asks for its viewport size before it creates the device - the
       log shows the request about 28 ms earlier. Seed the decided size now so
       that first request is rewritten too; without it a non-native resolution
       leaves the engine at its ini size while the device gets the configured
       one, which crops the picture instead of scaling it. A fullscreen size the
       display does not offer is corrected later, as soon as Direct3DCreate9 has
       returned an adapter to ask (ValidateConfiguredFullscreenMode). */
    g_effectiveWidth = g_settings.width;
    g_effectiveHeight = g_settings.height;
    if (g_settings.enabled && g_settings.keepEngineSize &&
        g_settings.width > 0 && g_settings.height > 0) {
        g_outputWidth = g_effectiveWidth;
        g_outputHeight = g_effectiveHeight;
        g_activeWidth = ScaledRenderWidth(g_effectiveWidth);
        g_activeHeight = ScaledRenderHeight(g_effectiveHeight);
        Log(EE_LEVEL_INFO, "display: engine size seeded to %ux%u before the game "
            "starts (window %ux%u, supersampling %u%% pixels), so its first viewport "
            "request is rewritten too", g_activeWidth, g_activeHeight,
            g_outputWidth, g_outputHeight, g_visuals.renderScale);
    }

    /* Hooking the import table redirects the game's own call site without
       changing a single instruction of its code. */
    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);
    g_mainBase = mainModule;
    void* previous = hook::PatchIat(mainModule, "d3d9.dll", "Direct3DCreate9",
                                    (void*)&Direct3DCreate9Detour);
    if (!previous) {
        Log(EE_LEVEL_ERROR, "display: Direct3DCreate9 is not in the import table of "
            "%08X - nothing hooked", (unsigned)mainModule);
        return 0;
    }
    g_realDirect3DCreate9 = (Direct3DCreate9Fn)previous;
    Log(EE_LEVEL_INFO, "display: Direct3DCreate9 in %08X hooked (real %p)",
        (unsigned)mainModule, previous);

    /* The FOV getter is in the game's own code and can be hooked now, before
       any world exists. The target value is refreshed from the render aspect
       on the first Present and whenever the size changes. */
    InstallFovHook(mainModule);
    UpdateFovState();

    /* Hooked before any world or capture component exists. The detour raises
       the component's FrameRate whenever the engine builds its reflection
       probe (level load / capture refresh). */
    InstallWaterReflectionHook(mainModule);

    /* The static-mesh proxy constructor runs when a component's render state
       is created; adjusting the foliage and Massive-LOD distances before it
       copies them keeps every visibility entry in the wanted state from the
       first level onward. */
    InstallStaticMeshProxyHooks();

    /* Model LOD bias: static-mesh draw hook for live LOD distance scaling;
       the skeletal half of the slider writes FSystemSettings live. */
    InstallModelLodBiasHook();

    /* Both resize entries are patched here, at plugin start, while the process
       still has one thread and no device: nothing can be inside them yet. */
    if (g_settings.enabled && g_settings.keepEngineSize) {
        InstallFrameSetSizeHook();
        InstallResizeViewportHook();
    } else {
        Log(EE_LEVEL_INFO, "display: KeepEngineSize=0 - the game's own resolution "
            "choices will be passed through untouched");
    }
    return 1;
}
