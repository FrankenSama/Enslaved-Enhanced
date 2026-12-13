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
#include <d3d9.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#include "core/hook.h"
#include "core/upscaler_client.h"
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
const int kVtableClear            = 43;
/* Verified against Windows Kits 10.0.26100.0 shared\d3d9.h: SetFVF 89,
   GetFVF 90, CreateVertexShader 91; SetIndices 104, GetIndices 105,
   CreatePixelShader 106. (90/105 hooked GetFVF/GetIndices - the original
   reason the shader probe never logged anything.) */
const int kVtableCreateVertexShader = 91;
const int kVtableCreatePixelShader = 106;
const int kVtableSetPixelShader = 107;
const int kVtableSetPixelShaderConstantF = 109;
/* SetVertexShader 92, SetVertexShaderConstantF 94. The vertex-constant hook is
   what applies the TAA projection jitter; it is installed only when TAA is
   enabled, so the normal path keeps its original cost. */
const int kVtableSetVertexShader = 92;
const int kVtableSetVertexShaderConstantF = 94;
const int kVtableSetRenderTarget  = 37;
const int kVtableGetRenderTarget  = 38;
const int kVtableSetDepthStencil  = 39;
const int kVtableGetDepthStencil  = 40;
const int kVtableSetRenderState   = 57;
const int kVtableSetTexture       = 65;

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
typedef HRESULT (STDMETHODCALLTYPE *CreateVertexShaderFn)(
    IDirect3DDevice9*, const DWORD*, IDirect3DVertexShader9**);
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
typedef HRESULT (STDMETHODCALLTYPE *ClearFn)(
    IDirect3DDevice9*, DWORD, const D3DRECT*, DWORD, D3DCOLOR, float, DWORD);

Direct3DCreate9Fn g_realDirect3DCreate9 = NULL;
CreateDeviceFn    g_realCreateDevice = NULL;
ResetFn           g_realReset = NULL;
PresentFn         g_realPresent = NULL;
SetSamplerStateFn g_realSetSamplerState = NULL;
CreateVertexShaderFn g_realCreateVertexShader = NULL;
CreatePixelShaderFn  g_realCreatePixelShader = NULL;
SetRenderTargetFn    g_realSetRenderTarget = NULL;
GetRenderTargetFn    g_realGetRenderTarget = NULL;
SetDepthStencilFn    g_realSetDepthStencil = NULL;
GetDepthStencilFn    g_realGetDepthStencil = NULL;
SetTextureFn         g_realSetTexture = NULL;
ClearFn              g_realClear = NULL;

/* Clears the negative scene LOD bias from every sampler stage. The engine's
   sampler-state cache still believes the stage holds its own value, so writing
   zero back here keeps post-process and HUD textures on their normal mips. */
void ResetSceneMipBias(IDirect3DDevice9* device) {
    if (!g_realSetSamplerState || !device) {
        return;
    }
    for (DWORD stage = 0; stage < 16; ++stage) {
        g_realSetSamplerState(device, stage, D3DSAMP_MIPMAPLODBIAS, 0);
    }
}

typedef HRESULT (STDMETHODCALLTYPE *SetPixelShaderFn)(
    IDirect3DDevice9*, IDirect3DPixelShader9*);
typedef HRESULT (STDMETHODCALLTYPE *SetPixelShaderConstantFFn)(
    IDirect3DDevice9*, UINT, const float*, UINT);
SetPixelShaderFn          g_realSetPixelShader = NULL;
SetPixelShaderConstantFFn g_realSetPixelShaderConstantF = NULL;

typedef HRESULT (STDMETHODCALLTYPE *SetVertexShaderFn)(
    IDirect3DDevice9*, IDirect3DVertexShader9*);
typedef HRESULT (STDMETHODCALLTYPE *SetVertexShaderConstantFFn)(
    IDirect3DDevice9*, UINT, const float*, UINT);
SetVertexShaderFn          g_realSetVertexShader = NULL;
SetVertexShaderConstantFFn g_realSetVertexShaderConstantF = NULL;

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
    unsigned msaa;                   /* force this many samples; 0 = game's choice */
};

/* The display defaults change nothing; the one quality default is 16x
   anisotropic filtering, and MaxAnisotropy=0 turns it off. */
Settings g_settings = { true, true, 0, 0, 0, -1, false, 0, true, true, true,
                        1, 65.0f, 100, 0.0f, 90.0f, 16, 0 };

/* ---- live visual settings (written by hudgui's Visuals tab) ---------------- */
struct VisualSettings {
    int tonemapEnabled;
    float tonemapStrength;
    float saturation;
    unsigned msaa;
    unsigned renderScale;   /* percent of total pixels; >100 = SSAA */
    int contactEnabled;     /* 1 = contact shadows in the shadow pass */
    float contactStrength;
    float contactBias;
    float contactThickness;
    int contactDebug;
    int bloomEnabled;
    float bloomThreshold;
    float bloomKnee;
    float bloomKaris;
    float bloomStrength;
    int motionEnabled;
    float motionStrength;
    float motionDepth;
    int motionForceStatic;
    int motionDebug;
    float motionShutterAngle;
    int motionHighQuality;
    float motionJitter;
    float motionMaxBlur;
    float shadowBias;       /* receiver-side constant shadow depth bias */
    float shadowSlopeBias;  /* receiver-side slope-scaled shadow bias */
    int taaEnabled;         /* experimental: temporal accumulation in the uber post */
    float taaWeight;        /* history weight, 0..0.5 */
    int taaDebug;           /* 1 = output the reprojection error instead of the blend */
    int taaJitter;          /* 1 = Halton jitter the main view-projection */
    int upscalerProbe;      /* 1 = one-shot 4K scene round trip through the helper */
    int upscalerProbeFrame; /* post draws to wait before the probe runs */
    int upscalerEnabled;    /* 1 = per-frame scene -> helper -> scene pipeline */
    int upscalerMotion;     /* 1 = add the native velocity buffer to the motion field */
    float mipBias;          /* negative texture LOD bias for the scene pass */
    float sharpen;          /* post-tonemap unsharp mask strength, 0..1 */
};
VisualSettings g_visuals = { 1, 0.5f, 1.05f, 0, 100, 1, 0.35f, 3.0f, 60.0f, 0, 1, 1.15f,
                             0.8f, 1.0f, 1.0f, 1, 1.0f, 60.0f, 0, 0, 1.0f, 1,
                             1.0f, 0.02f, 0.0005f, 2.0f, 0, 0.10f, 0, 1, 0, 240, 0, 1,
                             -1.0f, 0.15f };
std::string g_visualsIniPath;
DWORD g_lastVisualsRead = 0;

/* Post-process shader handles whose constant c10 is ours. Declared here
   because ResetDetour clears the list; the helpers live with the replacement
   code further down. */
IDirect3DPixelShader9* g_postShaders[8] = { NULL };
unsigned g_postShaderCount = 0;
/* The DOF-off gameplay uber post (D468B043). The frontend/menu uses
   76621975; the upscaler skips it so the menu keeps its own look. */
IDirect3DPixelShader9* g_gameplayPostShader = NULL;
IDirect3DPixelShader9* g_menuPostShader = NULL;
IDirect3DPixelShader9* g_currentPixelShader = NULL;
/* UE3's MotionVelocityShader pixel shader. It writes the per-object velocity
   buffer the motion-blur pass consumes; the TAA path can reuse that buffer for
   dynamic objects once its render target is known. The engine creates more
   than one instance, so keep a small list. */
void Log(int level, const char* format, ...);
IDirect3DPixelShader9* g_velocityShaders[4] = { NULL };
unsigned g_velocityShaderCount = 0;

/* The velocity pass writes A8R8G8B8 3840x2160 (format 21) and its own D24S8
   depth. The plugin keeps one copy of that buffer for the TAA pass. */
IDirect3DTexture9* g_velocityTexture = NULL;
IDirect3DSurface9* g_velocitySurface = NULL;
IDirect3DSurface9* g_velocityTarget = NULL;
/* True when the world's velocity pass ran this presented frame. It is the
   authoritative "we are in gameplay" signal: the menu/pause does not run it,
   while HUD text does run every frame in play. */
bool g_velocityCapturedThisFrame = false;
unsigned g_velocityWidth = 0;
unsigned g_velocityHeight = 0;
D3DFORMAT g_velocityFormat = D3DFMT_UNKNOWN;

void ReleaseVelocityTarget() {
    if (g_velocityTarget) {
        g_velocityTarget->Release();
        g_velocityTarget = NULL;
    }
}

void ReleaseVelocityTexture() {
    ReleaseVelocityTarget();
    if (g_velocitySurface) {
        g_velocitySurface->Release();
        g_velocitySurface = NULL;
    }
    if (g_velocityTexture) {
        g_velocityTexture->Release();
        g_velocityTexture = NULL;
    }
    g_velocityWidth = 0;
    g_velocityHeight = 0;
    g_velocityFormat = D3DFMT_UNKNOWN;
}

bool EnsureVelocityTexture(IDirect3DDevice9* device,
                           const D3DSURFACE_DESC& desc) {
    if (g_velocityTexture && g_velocitySurface &&
        g_velocityWidth == desc.Width && g_velocityHeight == desc.Height &&
        g_velocityFormat == desc.Format) {
        return true;
    }
    ReleaseVelocityTexture();
    if (FAILED(device->CreateTexture(desc.Width, desc.Height, 1,
                                     D3DUSAGE_RENDERTARGET, desc.Format,
                                     D3DPOOL_DEFAULT, &g_velocityTexture,
                                     NULL)) ||
        !g_velocityTexture) {
        return false;
    }
    if (FAILED(g_velocityTexture->GetSurfaceLevel(0, &g_velocitySurface)) ||
        !g_velocitySurface) {
        ReleaseVelocityTexture();
        return false;
    }
    g_velocityWidth = desc.Width;
    g_velocityHeight = desc.Height;
    g_velocityFormat = desc.Format;
    return true;
}

void CaptureVelocityBuffer(IDirect3DDevice9* device) {
    if (!g_velocityTarget || !g_velocitySurface) {
        return;
    }
    const HRESULT result = device->StretchRect(
        g_velocityTarget, NULL, g_velocitySurface, NULL, D3DTEXF_NONE);
    if (result == D3D_OK) {
        g_velocityCapturedThisFrame = true;
    }
    static bool logged = false;
    if (!logged) {
        logged = true;
        Log(result == D3D_OK ? EE_LEVEL_INFO : EE_LEVEL_WARN,
            "display: velocity buffer capture %s (0x%08X, %ux%u format %u)",
            result == D3D_OK ? "OK" : "failed", (unsigned)result,
            g_velocityWidth, g_velocityHeight, (unsigned)g_velocityFormat);
    }
    ReleaseVelocityTarget();
}

bool IsVelocityShader(IDirect3DPixelShader9* shader) {
    if (!shader) {
        return false;
    }
    for (unsigned i = 0; i < g_velocityShaderCount; ++i) {
        if (g_velocityShaders[i] == shader) {
            return true;
        }
    }
    return false;
}

void RememberVelocityTarget(IDirect3DDevice9* device) {
    if (g_velocityTarget) {
        return;
    }
    IDirect3DSurface9* target = NULL;
    if (FAILED(device->GetRenderTarget(0, &target)) || !target) {
        return;
    }
    D3DSURFACE_DESC desc;
    ZeroMemory(&desc, sizeof(desc));
    if (SUCCEEDED(target->GetDesc(&desc)) &&
        EnsureVelocityTexture(device, desc)) {
        g_velocityTarget = target;   /* keep the AddRef */
        return;
    }
    target->Release();
}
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

void ReadVisualsIni() {
    if (g_visualsIniPath.empty()) {
        return;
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


    g_visuals.contactEnabled =
        GetPrivateProfileIntA("Visuals", "ContactShadows", 1,
                              g_visualsIniPath.c_str());
    GetPrivateProfileStringA("Visuals", "ContactStrength", "0.35", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.contactStrength = (float)atof(buffer);
    if (g_visuals.contactStrength < 0.0f) {
        g_visuals.contactStrength = 0.0f;
    }
    if (g_visuals.contactStrength > 1.0f) {
        g_visuals.contactStrength = 1.0f;
    }
    GetPrivateProfileStringA("Visuals", "ContactBias", "3", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.contactBias = (float)atof(buffer);
    if (g_visuals.contactBias < 0.0f) {
        g_visuals.contactBias = 0.0f;
    }
    if (g_visuals.contactBias > 40.0f) {
        g_visuals.contactBias = 40.0f;
    }
    GetPrivateProfileStringA("Visuals", "ContactThickness", "60", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.contactThickness = (float)atof(buffer);
    if (g_visuals.contactThickness < 5.0f) {
        g_visuals.contactThickness = 5.0f;
    }
    if (g_visuals.contactThickness > 300.0f) {
        g_visuals.contactThickness = 300.0f;
    }
    g_visuals.contactDebug =
        GetPrivateProfileIntA("Visuals", "ContactDebug", 0,
                              g_visualsIniPath.c_str());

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

    g_visuals.motionEnabled = GetPrivateProfileIntA(
        "Visuals", "MotionBlurQuality", 1, g_visualsIniPath.c_str());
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
    g_visuals.motionHighQuality = GetPrivateProfileIntA(
        "Visuals", "MotionHighQuality", 1, g_visualsIniPath.c_str());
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
    GetPrivateProfileStringA("Visuals", "ShadowBias", "0.0005", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.shadowBias = (float)atof(buffer);
    if (g_visuals.shadowBias < 0.0f) {
        g_visuals.shadowBias = 0.0f;
    }
    if (g_visuals.shadowBias > 0.2f) {
        g_visuals.shadowBias = 0.2f;
    }
    GetPrivateProfileStringA("Visuals", "ShadowSlopeBias", "2.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.shadowSlopeBias = (float)atof(buffer);
    if (g_visuals.shadowSlopeBias < 0.0f) {
        g_visuals.shadowSlopeBias = 0.0f;
    }
    if (g_visuals.shadowSlopeBias > 8.0f) {
        g_visuals.shadowSlopeBias = 8.0f;
    }

    /* Experimental temporal AA. Off by default; the shader blobs are local
       experiment files, not part of the normal install. */
    g_visuals.taaEnabled = GetPrivateProfileIntA(
        "Visuals", "Taa", 0, g_visualsIniPath.c_str());
    GetPrivateProfileStringA("Visuals", "TaaWeight", "0.10", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.taaWeight = (float)atof(buffer);
    if (g_visuals.taaWeight < 0.0f) {
        g_visuals.taaWeight = 0.0f;
    }
    if (g_visuals.taaWeight > 0.5f) {
        g_visuals.taaWeight = 0.5f;
    }
    g_visuals.taaDebug = GetPrivateProfileIntA(
        "Visuals", "TaaDebug", 0, g_visualsIniPath.c_str());
    g_visuals.taaJitter = GetPrivateProfileIntA(
        "Visuals", "TaaJitter", 1, g_visualsIniPath.c_str()) != 0 ? 1 : 0;

    /* One-shot 4K scene-colour round trip through the 64-bit helper. Off by
       default; it is a transport probe, not a shipping effect. */
    g_visuals.upscalerProbe = GetPrivateProfileIntA(
        "Visuals", "UpscalerProbe", 0, g_visualsIniPath.c_str()) != 0 ? 1 : 0;
    g_visuals.upscalerProbeFrame = (int)GetPrivateProfileIntA(
        "Visuals", "UpscalerProbeFrame", 240, g_visualsIniPath.c_str());
    if (g_visuals.upscalerProbeFrame < 1) {
        g_visuals.upscalerProbeFrame = 1;
    }
    g_visuals.upscalerEnabled = GetPrivateProfileIntA(
        "Visuals", "Upscaler", 0, g_visualsIniPath.c_str()) != 0 ? 1 : 0;
    g_visuals.upscalerMotion = GetPrivateProfileIntA(
        "Visuals", "UpscalerMotion", 1, g_visualsIniPath.c_str()) != 0 ? 1 : 0;
    GetPrivateProfileStringA("Visuals", "MipBias", "-1.0", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.mipBias = (float)atof(buffer);
    if (g_visuals.mipBias < -3.0f) {
        g_visuals.mipBias = -3.0f;
    }
    if (g_visuals.mipBias > 1.0f) {
        g_visuals.mipBias = 1.0f;
    }
    GetPrivateProfileStringA("Visuals", "Sharpen", "0.15", buffer,
                             sizeof(buffer), g_visualsIniPath.c_str());
    g_visuals.sharpen = (float)atof(buffer);
    if (g_visuals.sharpen < 0.0f) {
        g_visuals.sharpen = 0.0f;
    }
    if (g_visuals.sharpen > 1.0f) {
        g_visuals.sharpen = 1.0f;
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

/* ---------------------------------------------------------------------------
   Experimental temporal AA
   ---------------------------------------------------------------------------
   The upscaler work needs a proven jitter + reprojection path before a 64-bit
   DLAA/FSR/XeSS helper is worth building. This block is that proof, kept in the
   release plugin only so the DXVK build can test it locally:

     - The main view-projection upload is detected by the *shader's own CTAB*
       (`ViewProjectionMatrix` at a float4 register), not by the register number
       alone. The shadow-depth pass uses a different uniform (`ProjectionMatrix`),
       so it is not jittered.
     - A Halton (2,3) sub-pixel offset is added to the projection's x/y offset
       term before the real `SetVertexShaderConstantF`.
     - The uber post reprojects the previous frame through the depth it already
       carries and the previous view-projection, then blends with a clamped
       history texture. The display plugin copies the post target into that
       texture immediately after the post draw, before the HUD is drawn.

   Everything is off unless `Visuals\Taa=1` in visuals.ini. The shader blobs are
   `shaderinject\76621975.bin` and `shaderinject\25CB6DAD.bin`.
   --------------------------------------------------------------------------- */
struct TaaState {
    bool enabled;
    IDirect3DTexture9* history;
    IDirect3DSurface9* historySurface;
    IDirect3DTexture9* sceneCopy;
    IDirect3DSurface9* sceneCopySurface;
    unsigned width;
    unsigned height;
    D3DFORMAT format;
    bool historyValid;
    bool armed;
    bool inCopy;
    bool sceneCopiedThisFrame;
    bool debug;
    bool currentValid;
    bool capturedThisFrame;
    bool capturedCameraThisFrame;
    bool prevValid;
    bool resetNextFrame;
    bool haveCamera;
    bool prevCameraValid;
    float cameraPos[3];
    float prevCameraPos[3];
    float screenScaleBias[4];
    float minMaxZ[4];
    bool havePostConstants;
    float currentVP[4][4];
    float prevVP[4][4];
    /* Unjittered camera matrices for the upscaler motion field. DLAA takes
       jitter separately, so its motion vectors must exclude the subpixel
       offset. inverseCurrentVP is the row-vector inverse of currentVP. */
    float currentVPUnjittered[4][4];
    float prevVPUnjittered[4][4];
    float inverseCurrentVPUnjittered[4][4];
    bool currentUnjitteredValid;
    bool prevUnjitteredValid;
    bool inverseUnjitteredValid;
    /* Per-frame jitter and the last main view-projection register, so the
       display can re-upload a jittered matrix when the engine reuses its own. */
    float frameJitterX;
    float frameJitterY;
    bool frameJitterValid;
    unsigned lastVpIndex;
    unsigned lastVpCount;
    /* Latest ambiguous (camera-less) view-projection upload. If the matching
       CameraPosition arrives at c4, it is re-uploaded jittered and becomes the
       main view, replacing a shadow pass captured earlier in the frame. */
    float pendingVP[4][4];
    unsigned pendingVpIndex;
    unsigned pendingVpCount;
    bool pendingValid;
    IDirect3DVertexShader9* pendingShader;
    float vpScore;
    unsigned frameIndex;
};

TaaState g_taa = {};
bool g_taaInitialised = false;

/* The projection jitter applied this frame, in input pixels. The upscaler
   sends the same values to DLAA; 0 when jitter is off. */
float g_upscalerJitterX = 0.0f;
float g_upscalerJitterY = 0.0f;
/* True only after a gameplay-post frame has run. The menu/frontend must not
   be jittered: the upscaler is gated off there, so an uncompensated jitter
   makes the 3D frontend hologram flicker. */
bool g_upscalerGameplayFrame = false;
/* True once the upscaler has run for the current presented frame. The engine
   can draw the uber post more than once per frame; without this, DLAA ran on
   the same frame two or three times, halving the frame rate and causing the
   4-5 s hitches. */
bool g_upscalerProcessedThisFrame = false;
/* True from the main camera view-projection upload until the uber post. The
   scene pass samples its textures through this window so the negative LOD
   bias never touches post-process or HUD samplers. */
bool g_sceneActive = false;
/* MinZ_MaxZRatio.z/w from the uber post's c2; the helper's depth pass needs
   them to turn the scene alpha (linear W) into device depth. */
float g_upscalerMinZ = 0.1f;
float g_upscalerMaxZ = 0.0001f;

typedef void* (WINAPI *D3DXMatrixInverseFn)(void*, float*, const void*);
D3DXMatrixInverseFn g_d3dxMatrixInverse = NULL;

/* Vertex shaders that declare ViewProjectionMatrix. The lookup is a linear
   scan: there are a few hundred shaders and the list is only read when a main
   view-projection upload arrives. */
struct TaaShaderInfo {
    IDirect3DVertexShader9* shader;
    unsigned registerIndex;
    unsigned registerCount;
    bool worldShader;
};
const int kMaxTaaShaders = 256;
TaaShaderInfo g_taaShaders[kMaxTaaShaders];
unsigned g_taaShaderCount = 0;
IDirect3DVertexShader9* g_currentVertexShader = NULL;

void ReleaseTaaHistory() {
    if (g_taa.historySurface) {
        g_taa.historySurface->Release();
        g_taa.historySurface = NULL;
    }
    if (g_taa.history) {
        g_taa.history->Release();
        g_taa.history = NULL;
    }
    if (g_taa.sceneCopySurface) {
        g_taa.sceneCopySurface->Release();
        g_taa.sceneCopySurface = NULL;
    }
    if (g_taa.sceneCopy) {
        g_taa.sceneCopy->Release();
        g_taa.sceneCopy = NULL;
    }
    g_taa.width = 0;
    g_taa.height = 0;
    g_taa.format = D3DFMT_UNKNOWN;
    g_taa.historyValid = false;
    g_taa.sceneCopiedThisFrame = false;
}

void TaaReset() {
    ReleaseTaaHistory();
    g_taa.armed = false;
    g_taa.inCopy = false;
    g_taa.sceneCopiedThisFrame = false;
    g_taa.currentValid = false;
    g_taa.capturedThisFrame = false;
    g_taa.capturedCameraThisFrame = false;
    g_taa.pendingValid = false;
    g_taa.prevValid = false;
    g_taa.resetNextFrame = true;
    g_taa.haveCamera = false;
    g_taa.prevCameraValid = false;
    g_taa.currentUnjitteredValid = false;
    g_taa.prevUnjitteredValid = false;
    g_taa.inverseUnjitteredValid = false;
    g_taa.frameJitterValid = false;
    g_taa.lastVpIndex = 0;
    g_taa.lastVpCount = 0;
    g_taa.vpScore = 0.0f;
    g_taa.frameIndex = 0;
}

/* Reads the D3D9 CTAB comment in a token stream and returns the register the
   shader gave `ViewProjectionMatrix`. The register is not assumed to be c0:
   Enslaved's material shaders put it at c6, because the material system owns
   the first six float4 slots. This is why the hook must ask the shader. */
bool TaaFindViewProjection(const unsigned char* data, unsigned size,
                           unsigned* index, unsigned* count,
                           bool* worldShader) {
    if (!data || size < 8) {
        return false;
    }
    *worldShader = false;
    const unsigned wordCount = size / 4;
    const uint32_t* words = (const uint32_t*)data;
    for (unsigned i = 0; i < wordCount; ) {
        const uint32_t token = words[i];
        if ((token & 0xFFFFu) == 0xFFFEu) {
            const unsigned length = token >> 16;
            if (i + 1u + length > wordCount) {
                break;
            }
            const unsigned char* blob =
                (const unsigned char*)(words + i + 1u);
            const unsigned blobSize = length * 4u;
            if (blobSize >= 28u && memcmp(blob, "CTAB", 4u) == 0) {
                const uint32_t* header = (const uint32_t*)(blob + 4u);
                const unsigned constants = header[3];
                const unsigned constantInfo = header[4];
                bool found = false;
                bool hasCamera = false;
                bool hasLocalToWorld = false;
                for (unsigned c = 0; c < constants; ++c) {
                    const unsigned char* entry =
                        blob + 4u + constantInfo + c * 20u;
                    if (entry + 20u > blob + blobSize) {
                        break;
                    }
                    const uint32_t nameOffset =
                        *(const uint32_t*)entry;
                    const unsigned short registerSet =
                        *(const unsigned short*)(entry + 4u);
                    const unsigned short registerIndex =
                        *(const unsigned short*)(entry + 6u);
                    const unsigned short registerCount =
                        *(const unsigned short*)(entry + 8u);
                    const char* name =
                        (const char*)(blob + 4u + nameOffset);
                    if (name < (const char*)blob ||
                        name >= (const char*)blob + blobSize) {
                        continue;
                    }
                    if (strcmp(name, "CameraPosition") == 0) {
                        hasCamera = true;
                    }
                    if (strcmp(name, "LocalToWorld") == 0) {
                        hasLocalToWorld = true;
                    }
                    /* FLOAT4 = 2 in D3DXREGISTER_SET. */
                    if (registerSet == 2u && registerCount == 4u &&
                        strcmp(name, "ViewProjectionMatrix") == 0) {
                        *index = registerIndex;
                        *count = registerCount;
                        found = true;
                    }
                }
                /* The material base-pass family also binds CameraPosition and
                   LocalToWorld; the UI/frontend shaders that reuse the name
                   ViewProjectionMatrix do not. */
                *worldShader = hasCamera || hasLocalToWorld;
                return found;
            }
            i += 1u + length;
        } else {
            ++i;
        }
    }
    return false;
}

void RememberTaaShader(IDirect3DVertexShader9* shader, unsigned index,
                       unsigned count, bool worldShader) {
    if (!shader || g_taaShaderCount >= (unsigned)kMaxTaaShaders) {
        return;
    }
    g_taaShaders[g_taaShaderCount].shader = shader;
    g_taaShaders[g_taaShaderCount].registerIndex = index;
    g_taaShaders[g_taaShaderCount].registerCount = count;
    g_taaShaders[g_taaShaderCount].worldShader = worldShader;
    ++g_taaShaderCount;
}

bool GetTaaViewProjectionShader(IDirect3DVertexShader9* shader,
                                unsigned* index, unsigned* count) {
    if (!shader) {
        return false;
    }
    for (unsigned i = 0; i < g_taaShaderCount; ++i) {
        if (g_taaShaders[i].shader == shader) {
            if (g_taaShaders[i].registerCount == 0 ||
                !g_taaShaders[i].worldShader) {
                return false;
            }
            *index = g_taaShaders[i].registerIndex;
            *count = g_taaShaders[i].registerCount;
            return true;
        }
    }
    return false;
}

/* D3DX matrix inverse returns a pointer (NULL on a singular matrix). The
   game's own d3dx9_41.dll is already loaded, so no SDK headers are needed. */
bool TaaInvertMatrix(const float matrix[4][4], float inverse[4][4]) {
    if (!g_d3dxMatrixInverse) {
        return false;
    }
    return g_d3dxMatrixInverse(&inverse[0][0], NULL, &matrix[0][0]) != NULL;
}

float TaaHalton(unsigned index, unsigned base) {
    float result = 0.0f;
    float fraction = 1.0f;
    while (index > 0) {
        fraction /= (float)base;
        result += fraction * (float)(index % base);
        index /= base;
    }
    return result;
}

/* Reject the degenerate 2D matrices the engine uploads before the world is
   ready (all rotation/projection terms zero, only the 0.5/1 screen transform
   set). They are not a camera view-projection and must not seed TAA history. */
bool TaaMatrixIsUsable(const float* data) {
    if (!data) {
        return false;
    }
    const float magnitude =
        fabsf(data[0]) + fabsf(data[1]) + fabsf(data[2]) +
        fabsf(data[4]) + fabsf(data[5]) + fabsf(data[6]);
    return magnitude > 1e-3f;
}

void TaaStoreCurrent(const float* data) {
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned col = 0; col < 4; ++col) {
            g_taa.currentVP[row][col] = data[row * 4 + col];
        }
    }
    g_taa.currentValid = true;
}

/* The DLAA motion field needs the camera pose without the Halton subpixel
   offset: the helper unprojects the depth with this inverse and reprojects it
   with the previous frame's matrix, and the jitter goes to DLSS separately. */
void TaaStoreCurrentUnjittered(const float* data) {
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned col = 0; col < 4; ++col) {
            g_taa.currentVPUnjittered[row][col] = data[row * 4 + col];
        }
    }
    g_taa.currentUnjitteredValid = true;
    g_taa.inverseUnjitteredValid =
        TaaInvertMatrix(g_taa.currentVPUnjittered,
                        g_taa.inverseCurrentVPUnjittered);
}

/* Applies the Halton offset to a stored row-major view-projection using the
   same orientation tests as TaaCaptureAndJitter. */
void TaaJitterMatrix(float matrix[4][4], float haltonX, float haltonY,
                     unsigned width, unsigned height) {
    if (!width || !height) {
        return;
    }
    const float jitterX = haltonX * 2.0f / (float)width;
    const float jitterY = haltonY * 2.0f / (float)height;
    const bool rowVector =
        fabsf(matrix[0][3]) < 1e-4f && fabsf(matrix[1][3]) < 1e-4f &&
        fabsf(matrix[3][3] - 1.0f) < 1e-3f;
    const bool rowMajor =
        fabsf(matrix[0][3]) < 1e-4f && fabsf(matrix[1][3]) < 1e-4f &&
        fabsf(matrix[3][3]) < 1e-2f &&
        fabsf(fabsf(matrix[2][3]) - 1.0f) < 1e-3f;
    const bool columnMajor =
        fabsf(matrix[3][0]) < 1e-2f && fabsf(matrix[3][1]) < 1e-2f &&
        fabsf(matrix[3][3]) < 1e-2f &&
        fabsf(fabsf(matrix[3][2]) - 1.0f) < 1e-3f;
    if (rowVector || rowMajor) {
        matrix[2][0] += jitterX;
        matrix[2][1] += jitterY;
    } else if (columnMajor) {
        matrix[0][2] += jitterX;
        matrix[1][2] += jitterY;
    }
}

/* The matrix is stored the way UE3's FMatrix is: row-major, and the shader
   multiplies a row vector by it (`MulMatrix(Mtx,Vect) = mul(Vect,Mtx)`). The
   translation therefore lives in the last row. For the projection jitter the
   x/y offset term is M20/M21 (data[8]/data[9]); the older column-major case is
   kept for completeness. */
void TaaCaptureAndJitter(IDirect3DDevice9* device, float* data,
                         bool includesCamera) {
    if (!TaaMatrixIsUsable(data)) {
        return;
    }
    /* Reject the two other matrices the engine also uploads to c0:
       - the 2D/orthographic screen transform has m33 = viewport height and
         screen-sized translation;
       - the projection-only matrix has no camera rotation (m00 = m11 = 0). */
    if (fabsf(data[15]) > 100.0f) {
        return;
    }
    if (fabsf(data[0]) < 1e-3f && fabsf(data[5]) < 1e-3f) {
        return;
    }
    /* Store this upload as the pending main-view candidate. The real camera
       matrix is the one paired with CameraPosition at c4; the first world
       upload of a frame is a static light/shadow matrix, and capturing that
       made the current/previous camera pair identical every frame, zeroing
       the motion field (the smear). */
    for (unsigned r = 0; r < 4; ++r) {
        for (unsigned c = 0; c < 4; ++c) {
            g_taa.pendingVP[r][c] = data[r * 4 + c];
        }
    }
    g_taa.pendingVpIndex = g_taa.lastVpIndex;
    g_taa.pendingVpCount = g_taa.lastVpCount;
    g_taa.pendingShader = g_currentVertexShader;
    g_taa.pendingValid = true;
    if (g_taa.capturedThisFrame) {
        return;
    }
    if (!includesCamera) {
        return;  /* commit when the c4 CameraPosition confirms this is the view */
    }

    const bool rowVector =
        fabsf(data[3]) < 1e-4f && fabsf(data[7]) < 1e-4f &&
        fabsf(data[15] - 1.0f) < 1e-3f;
    const bool rowMajor =
        fabsf(data[3]) < 1e-4f && fabsf(data[7]) < 1e-4f &&
        fabsf(data[15]) < 1e-2f && fabsf(fabsf(data[11]) - 1.0f) < 1e-3f;
    const bool columnMajor =
        fabsf(data[12]) < 1e-2f && fabsf(data[13]) < 1e-2f &&
        fabsf(data[15]) < 1e-2f && fabsf(fabsf(data[14]) - 1.0f) < 1e-3f;
    /* Only claim the frame slot for a matrix that is actually a camera
       view-projection. Before this, a bad first upload claimed the whole frame
       and every later (correct) upload was ignored, so DLAA used the wrong
       camera exactly on the frames where the camera moved. */
    if (!rowVector && !rowMajor && !columnMajor) {
        return;
    }

    unsigned width = g_activeWidth ? g_activeWidth : g_settings.width;
    unsigned height = g_activeHeight ? g_activeHeight : g_settings.height;
    D3DVIEWPORT9 viewport;
    ZeroMemory(&viewport, sizeof(viewport));
    if (device && SUCCEEDED(device->GetViewport(&viewport)) &&
        viewport.Width && viewport.Height) {
        width = viewport.Width;
        height = viewport.Height;
    }
    if (!width || !height) {
        return;
    }

    /* Capture the pose once per frame, but apply the subpixel jitter to EVERY
       scene view-projection upload. The engine can bind the matrix per draw;
       if only the first draw is jittered, DLAA is told about an offset the rest
       of the frame never received, which is exactly what fails in motion while
       a still camera stays perfect. */
    if (!g_taa.capturedThisFrame) {
        g_taa.capturedThisFrame = true;
        TaaStoreCurrentUnjittered(data);
        g_sceneActive = true;

        static bool loggedMatrix = false;
        if (!loggedMatrix) {
            loggedMatrix = true;
            Log(EE_LEVEL_INFO,
                "display: TAA camera matrix "
                "v0=%.4f v1=%.4f v2=%.4f v3=%.4f "
                "v4=%.4f v5=%.4f v6=%.4f v7=%.4f "
                "v8=%.4f v9=%.4f v10=%.4f v11=%.4f "
                "v12=%.4f v13=%.4f v14=%.4f v15=%.4f",
                data[0], data[1], data[2], data[3],
                data[4], data[5], data[6], data[7],
                data[8], data[9], data[10], data[11],
                data[12], data[13], data[14], data[15]);
        }
    }

    if (!g_visuals.taaJitter) {
        /* Jitter off: the pose/MVs above stay live; only the subpixel offset
           is skipped and reported as zero. */
        g_upscalerJitterX = 0.0f;
        g_upscalerJitterY = 0.0f;
        TaaStoreCurrent(data);
        return;
    }

    float haltonX;
    float haltonY;
    if (g_taa.frameJitterValid) {
        haltonX = g_taa.frameJitterX;
        haltonY = g_taa.frameJitterY;
    } else {
        haltonX = TaaHalton(g_taa.frameIndex + 1u, 2u) - 0.5f;
        haltonY = TaaHalton(g_taa.frameIndex + 1u, 3u) - 0.5f;
    }
    const float jitterX = haltonX * 2.0f / (float)width;
    const float jitterY = haltonY * 2.0f / (float)height;
    g_upscalerJitterX = haltonX;
    g_upscalerJitterY = haltonY;
    static bool loggedJitter = false;
    if (!loggedJitter) {
        loggedJitter = true;
        Log(EE_LEVEL_INFO, "display: upscaler jitter %.4f %.4f (frame %u)",
            haltonX, haltonY, g_taa.frameIndex);
    }

    if (rowVector || rowMajor) {
        data[8] += jitterX;
        data[9] += jitterY;
    } else {
        data[2] += jitterX;
        data[6] += jitterY;
    }

    /* Store the matrix that was actually uploaded: the TAA reprojection must
       use the jittered current and previous matrices, not the unjittered pose,
       or the history lands a fraction of a pixel off every frame. */
    TaaStoreCurrent(data);
}

/* Commits a pending camera-less view-projection once CameraPosition arrives at
   c4 on the same shader, and re-uploads it with this frame's jitter. This is the
   main view: the earlier ambiguous capture in the frame was a shadow pass. */
void TaaCommitPendingCamera(IDirect3DDevice9* device) {
    if (!g_taa.pendingValid || !g_taa.pendingVpCount) {
        return;
    }
    if (g_taa.pendingShader != g_currentVertexShader) {
        return;
    }
    g_taa.pendingValid = false;
    if (g_taa.capturedCameraThisFrame) {
        return;
    }

    unsigned width = g_activeWidth ? g_activeWidth : g_settings.width;
    unsigned height = g_activeHeight ? g_activeHeight : g_settings.height;
    D3DVIEWPORT9 viewport;
    ZeroMemory(&viewport, sizeof(viewport));
    if (device && SUCCEEDED(device->GetViewport(&viewport)) &&
        viewport.Width && viewport.Height) {
        width = viewport.Width;
        height = viewport.Height;
    }

    float haltonX;
    float haltonY;
    if (g_taa.frameJitterValid) {
        haltonX = g_taa.frameJitterX;
        haltonY = g_taa.frameJitterY;
    } else {
        haltonX = TaaHalton(g_taa.frameIndex + 1u, 2u) - 0.5f;
        haltonY = TaaHalton(g_taa.frameIndex + 1u, 3u) - 0.5f;
    }
    g_taa.capturedThisFrame = true;
    g_taa.capturedCameraThisFrame = true;
    g_taa.lastVpIndex = g_taa.pendingVpIndex;
    g_taa.lastVpCount = g_taa.pendingVpCount;
    TaaStoreCurrentUnjittered((const float*)g_taa.pendingVP);
    g_sceneActive = true;
    if (!g_visuals.taaJitter) {
        g_upscalerJitterX = 0.0f;
        g_upscalerJitterY = 0.0f;
        TaaStoreCurrent((const float*)g_taa.pendingVP);
        return;
    }
    g_upscalerJitterX = haltonX;
    g_upscalerJitterY = haltonY;

    float jittered[4][4];
    memcpy(jittered, g_taa.pendingVP, sizeof(jittered));
    if (width && height) {
        TaaJitterMatrix(jittered, haltonX, haltonY, width, height);
    }
    if (device && g_realSetVertexShaderConstantF) {
        g_realSetVertexShaderConstantF(device, g_taa.pendingVpIndex,
                                       &jittered[0][0], g_taa.pendingVpCount);
    }
    TaaStoreCurrent(&jittered[0][0]);

    static bool loggedC4 = false;
    if (!loggedC4) {
        loggedC4 = true;
        Log(EE_LEVEL_INFO,
            "display: upscaler main view-projection selected (c4 camera) "
            "m22=%.4f m32=%.4f m33=%.4f",
            g_taa.pendingVP[2][2], g_taa.pendingVP[3][2],
            g_taa.pendingVP[3][3]);
    }
}

HRESULT STDMETHODCALLTYPE SetVertexShaderDetour(IDirect3DDevice9* self,
                                                IDirect3DVertexShader9* shader) {
    if (!g_realSetVertexShader) {
        return D3DERR_INVALIDCALL;
    }
    const HRESULT result = g_realSetVertexShader(self, shader);
    if (SUCCEEDED(result)) {
        g_currentVertexShader = shader;
    }
    return result;
}

HRESULT STDMETHODCALLTYPE SetVertexShaderConstantFDetour(
    IDirect3DDevice9* self, UINT startRegister, const float* data,
    UINT vector4fCount) {
    if (!g_realSetVertexShaderConstantF) {
        return D3DERR_INVALIDCALL;
    }
    if (!data || vector4fCount == 0) {
        return g_realSetVertexShaderConstantF(self, startRegister, data,
                                              vector4fCount);
    }

    unsigned vpIndex = 0;
    unsigned vpCount = 0;
    const bool hasViewProjection =
        (g_taa.enabled ||
         (g_visuals.upscalerEnabled && g_upscalerGameplayFrame)) &&
        GetTaaViewProjectionShader(g_currentVertexShader, &vpIndex, &vpCount) &&
        vpCount >= 4;
    if (hasViewProjection && startRegister == vpIndex &&
        vector4fCount >= vpCount && TaaMatrixIsUsable(data)) {
        g_taa.lastVpIndex = vpIndex;
        g_taa.lastVpCount = vpCount;
        std::vector<float> copy((size_t)vector4fCount * 4u);
        memcpy(copy.data(), data, copy.size() * sizeof(float));
        if (vector4fCount >= 5) {
            g_taa.cameraPos[0] = copy[16];
            g_taa.cameraPos[1] = copy[17];
            g_taa.cameraPos[2] = copy[18];
            g_taa.haveCamera = true;
        }
        TaaCaptureAndJitter(self, copy.data(), vector4fCount >= 5);
        return g_realSetVertexShaderConstantF(self, startRegister, copy.data(),
                                              vector4fCount);
    }

    if (hasViewProjection && startRegister == 4 && vector4fCount >= 1) {
        g_taa.cameraPos[0] = data[0];
        g_taa.cameraPos[1] = data[1];
        g_taa.cameraPos[2] = data[2];
        g_taa.haveCamera = true;
        /* The CameraPosition upload pairs with the immediately preceding
           view-projection: that is the real camera view. Commit it now so the
           motion field uses the moving camera, not a static shadow matrix. */
        TaaCommitPendingCamera(self);
    }

    return g_realSetVertexShaderConstantF(self, startRegister, data,
                                          vector4fCount);
}

bool CreateTaaTexture(IDirect3DDevice9* device, const D3DSURFACE_DESC& desc,
                      IDirect3DTexture9** texture,
                      IDirect3DSurface9** surface) {
    if (FAILED(device->CreateTexture(desc.Width, desc.Height, 1,
                                     D3DUSAGE_RENDERTARGET, desc.Format,
                                     D3DPOOL_DEFAULT, texture, NULL)) ||
        !*texture) {
        return false;
    }
    if (FAILED((*texture)->GetSurfaceLevel(0, surface)) || !*surface) {
        (*texture)->Release();
        *texture = NULL;
        return false;
    }
    return true;
}

bool TaaEnsureHistory(IDirect3DDevice9* device, const D3DSURFACE_DESC& desc) {
    if (g_taa.history && g_taa.historySurface &&
        g_taa.sceneCopy && g_taa.sceneCopySurface &&
        g_taa.width == desc.Width && g_taa.height == desc.Height &&
        g_taa.format == desc.Format) {
        return true;
    }
    ReleaseTaaHistory();
    if (!CreateTaaTexture(device, desc, &g_taa.history,
                          &g_taa.historySurface) ||
        !CreateTaaTexture(device, desc, &g_taa.sceneCopy,
                          &g_taa.sceneCopySurface)) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            Log(EE_LEVEL_WARN,
                "display: TAA could not create the %ux%u history textures "
                "(format %u)", desc.Width, desc.Height, (unsigned)desc.Format);
        }
        ReleaseTaaHistory();
        return false;
    }
    g_taa.width = desc.Width;
    g_taa.height = desc.Height;
    g_taa.format = desc.Format;
    Log(EE_LEVEL_INFO, "display: TAA scene-history textures %ux%u format %u",
        desc.Width, desc.Height, (unsigned)desc.Format);
    return true;
}

/* Called when the uber post shader is bound. It binds the previous final image
   to s15 and publishes the current/previous matrices to c101..c109. */
void TaaPreparePost(IDirect3DDevice9* device) {
    if (!g_taa.enabled) {
        if (g_realSetPixelShaderConstantF) {
            const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            g_realSetPixelShaderConstantF(device, 101, zero, 1);
        }
        device->SetTexture(15, NULL);
        device->SetTexture(14, NULL);
        device->SetTexture(13, NULL);
        return;
    }

    /* The DOF-off uber post (D468B043) does not declare c1/c2, so the engine
       does not bind the screen scale-bias or the depth ratio for it. They are
       the same values the DOF post uses; read them when they are present and
       inject them for the variant that needs them. */
    if (g_realSetPixelShaderConstantF) {
        float scaleBias[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        float minMax[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        device->GetPixelShaderConstantF(1, scaleBias, 1);
        device->GetPixelShaderConstantF(2, minMax, 1);
        if (fabsf(minMax[2]) > 1e-6f) {
            memcpy(g_taa.screenScaleBias, scaleBias,
                   sizeof(g_taa.screenScaleBias));
            memcpy(g_taa.minMaxZ, minMax, sizeof(g_taa.minMaxZ));
            g_taa.havePostConstants = true;
        }
        if (g_taa.havePostConstants) {
            g_realSetPixelShaderConstantF(device, 1, g_taa.screenScaleBias, 1);
            g_realSetPixelShaderConstantF(device, 2, g_taa.minMaxZ, 1);
        }
    }

    /* The uber post reads SceneColorTexture from sampler 0. Copy that
       texture, not the current render target: the post target is the
       backbuffer, while the scene colour is the pre-tonemap surface the TAA
       history must match. */
    bool copied = false;
    IDirect3DBaseTexture9* baseTexture = NULL;
    if (SUCCEEDED(device->GetTexture(0, &baseTexture)) && baseTexture) {
        IDirect3DTexture9* sceneTexture = NULL;
        if (SUCCEEDED(baseTexture->QueryInterface(
                __uuidof(IDirect3DTexture9), (void**)&sceneTexture)) &&
            sceneTexture) {
            IDirect3DSurface9* sceneSurface = NULL;
            if (SUCCEEDED(sceneTexture->GetSurfaceLevel(0, &sceneSurface)) &&
                sceneSurface) {
                D3DSURFACE_DESC desc;
                ZeroMemory(&desc, sizeof(desc));
                if (SUCCEEDED(sceneSurface->GetDesc(&desc)) &&
                    TaaEnsureHistory(device, desc) &&
                    !g_taa.sceneCopiedThisFrame && g_taa.sceneCopySurface) {
                    g_taa.inCopy = true;
                    const HRESULT copyResult = device->StretchRect(
                        sceneSurface, NULL, g_taa.sceneCopySurface, NULL,
                        D3DTEXF_NONE);
                    g_taa.inCopy = false;
                    if (SUCCEEDED(copyResult)) {
                        g_taa.sceneCopiedThisFrame = true;
                        copied = true;
                    }
                }
                sceneSurface->Release();
            }
            sceneTexture->Release();
        }
        baseTexture->Release();
    }

    if (!copied && !g_taa.sceneCopiedThisFrame) {
        IDirect3DSurface9* target = NULL;
        if (SUCCEEDED(device->GetRenderTarget(0, &target)) && target) {
            D3DSURFACE_DESC desc;
            ZeroMemory(&desc, sizeof(desc));
            if (SUCCEEDED(target->GetDesc(&desc)) &&
                TaaEnsureHistory(device, desc) &&
                g_taa.sceneCopySurface) {
                g_taa.inCopy = true;
                const HRESULT copyResult = device->StretchRect(
                    target, NULL, g_taa.sceneCopySurface, NULL,
                    D3DTEXF_NONE);
                g_taa.inCopy = false;
                if (SUCCEEDED(copyResult)) {
                    g_taa.sceneCopiedThisFrame = true;
                }
            }
            target->Release();
        }
    }

    if (g_taa.history && g_taa.historyValid) {
        device->SetTexture(15, g_taa.history);
        device->SetSamplerState(15, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        device->SetSamplerState(15, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        device->SetSamplerState(15, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        device->SetSamplerState(15, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    } else {
        device->SetTexture(15, NULL);
    }

    if (g_taa.sceneCopy && g_taa.sceneCopiedThisFrame) {
        device->SetTexture(14, g_taa.sceneCopy);
        device->SetSamplerState(14, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        device->SetSamplerState(14, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        device->SetSamplerState(14, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        device->SetSamplerState(14, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    } else {
        device->SetTexture(14, NULL);
    }

    if (g_velocityTexture) {
        device->SetTexture(13, g_velocityTexture);
        device->SetSamplerState(13, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        device->SetSamplerState(13, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        device->SetSamplerState(13, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        device->SetSamplerState(13, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    } else {
        device->SetTexture(13, NULL);
    }

    float params[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    if (g_taa.currentValid && g_taa.historyValid && g_realSetPixelShaderConstantF) {
        float inverse[4][4];
        if (TaaInvertMatrix(g_taa.currentVP, inverse)) {
            static bool loggedPixelConstants = false;
            if (!loggedPixelConstants) {
                loggedPixelConstants = true;
                float scaleBias[4] = {0, 0, 0, 0};
                float minMax[4] = {0, 0, 0, 0};
                device->GetPixelShaderConstantF(1, scaleBias, 1);
                device->GetPixelShaderConstantF(2, minMax, 1);
                Log(EE_LEVEL_INFO,
                    "display: TAA pixel constants c1=%.4f %.4f %.4f %.4f "
                    "c2=%.4f %.4f %.4f %.4f",
                    scaleBias[0], scaleBias[1], scaleBias[2], scaleBias[3],
                    minMax[0], minMax[1], minMax[2], minMax[3]);
            }
            g_taa.debug = g_visuals.taaDebug != 0;
            params[0] = g_visuals.taaDebug >= 2 ? 3.0f :
                        (g_visuals.taaDebug == 1 ? 2.0f : 1.0f);
            params[1] = g_visuals.taaWeight;
            params[2] = 1.0f;
            params[3] = g_taa.resetNextFrame ? 1.0f : 0.0f;
            if (params[3] > 0.5f) {
                static int loggedResets = 0;
                if (loggedResets < 5) {
                    ++loggedResets;
                    Log(EE_LEVEL_INFO, "display: TAA reset injected");
                }
            }
            g_realSetPixelShaderConstantF(device, 101, params, 1);
            g_realSetPixelShaderConstantF(device, 102, &inverse[0][0], 4);
            const float (*previous)[4] =
                g_taa.prevValid ? g_taa.prevVP : g_taa.currentVP;
            g_realSetPixelShaderConstantF(device, 106, &previous[0][0], 4);
            float texel[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            if (g_taa.width && g_taa.height) {
                texel[2] = 1.0f / (float)g_taa.width;
                texel[3] = 1.0f / (float)g_taa.height;
            }
            g_realSetPixelShaderConstantF(device, 110, texel, 1);
            static bool loggedInjection = false;
            if (!loggedInjection) {
                loggedInjection = true;
                Log(EE_LEVEL_INFO,
                    "display: TAA post injected (weight %.2f, reset %u)",
                    g_visuals.taaWeight, g_taa.resetNextFrame ? 1u : 0u);
            }
        } else if (g_realSetPixelShaderConstantF) {
            g_realSetPixelShaderConstantF(device, 101, params, 1);
        }
    } else if (g_realSetPixelShaderConstantF) {
        g_realSetPixelShaderConstantF(device, 101, params, 1);
    }

    g_taa.armed = true;
}

/* Runs immediately after the uber-post draw. The pre-post scene colour was
   copied into `sceneCopy` before the draw; swap it into `history` so the next
   frame reprojects against this frame's scene. The debug overlay uses the same
   pre-tonemap copy, so it does not need to freeze history. */
void TaaCopyHistory(IDirect3DDevice9* device) {
    if (!g_taa.enabled || !g_taa.armed || g_taa.inCopy) {
        return;
    }
    g_taa.armed = false;

    if (g_taa.debug) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            Log(EE_LEVEL_INFO,
                "display: TAA debug overlay on (pre-tonemap history)");
        }
    }

    if (g_taa.sceneCopiedThisFrame && g_taa.sceneCopy &&
        g_taa.sceneCopySurface) {
        IDirect3DTexture9* texture = g_taa.history;
        g_taa.history = g_taa.sceneCopy;
        g_taa.sceneCopy = texture;
        IDirect3DSurface9* surface = g_taa.historySurface;
        g_taa.historySurface = g_taa.sceneCopySurface;
        g_taa.sceneCopySurface = surface;
        g_taa.sceneCopiedThisFrame = false;
        g_taa.historyValid = true;
        static bool loggedCopy = false;
        if (!loggedCopy) {
            loggedCopy = true;
            Log(EE_LEVEL_INFO, "display: TAA scene history swap OK (%ux%u)",
                g_taa.width, g_taa.height);
        }
    }

    device->SetTexture(15, NULL);
    device->SetTexture(14, NULL);
    device->SetTexture(13, NULL);
    g_taa.resetNextFrame = false;
}

void TaaEndFrame(IDirect3DDevice9* device) {
    /* A new presented frame begins: allow the upscaler to run again. */
    g_upscalerProcessedThisFrame = false;
    g_velocityCapturedThisFrame = false;
    if (g_taaInitialised) {
        g_taa.enabled = g_visuals.taaEnabled != 0 &&
                        g_d3dxMatrixInverse != NULL;
        g_taa.debug = g_visuals.taaDebug != 0;
    }
    if (!g_taa.enabled && !g_visuals.upscalerEnabled) {
        return;
    }
    if (g_taa.currentValid) {
        /* Never reset on a raw matrix difference. Summing all 16 elements of
           the view-projection changes by several units on an ordinary step or
           pan, so this reset fired on every moving frame and left DLAA with a
           single-frame image (static stayed clean only because the engine does
           not re-upload the matrix when the camera is still). Camera cuts are
           detected from the camera position below. */
        memcpy(g_taa.prevVP, g_taa.currentVP, sizeof(g_taa.prevVP));
        g_taa.prevValid = true;
        g_taa.currentValid = false;
    }
    if (g_taa.currentUnjitteredValid) {
        memcpy(g_taa.prevVPUnjittered, g_taa.currentVPUnjittered,
               sizeof(g_taa.prevVPUnjittered));
        g_taa.prevUnjitteredValid = g_taa.inverseUnjitteredValid;
        if (g_visuals.upscalerEnabled && g_upscalerGameplayFrame &&
            !g_taa.enabled) {
            /* Keep the pose for the next frame: the engine may reuse its
               projection matrix, and the upscaler still needs a fresh jitter
               and a valid camera pair every frame. */
            memcpy(g_taa.currentVPUnjittered, g_taa.prevVPUnjittered,
                   sizeof(g_taa.currentVPUnjittered));
            g_taa.currentUnjitteredValid = true;
            g_taa.inverseUnjitteredValid =
                TaaInvertMatrix(g_taa.currentVPUnjittered,
                                g_taa.inverseCurrentVPUnjittered);
        } else {
            g_taa.currentUnjitteredValid = false;
            g_taa.inverseUnjitteredValid = false;
        }
    }
    if (g_taa.haveCamera) {
        if (g_taa.prevCameraValid) {
            const float dx = g_taa.cameraPos[0] - g_taa.prevCameraPos[0];
            const float dy = g_taa.cameraPos[1] - g_taa.prevCameraPos[1];
            const float dz = g_taa.cameraPos[2] - g_taa.prevCameraPos[2];
            const float distance = sqrtf(dx * dx + dy * dy + dz * dz);
            if (distance > 50.0f) {
                g_taa.resetNextFrame = true;
                Log(EE_LEVEL_INFO, "display: TAA reset on camera jump %.1f",
                    distance);
            }
        }
        memcpy(g_taa.prevCameraPos, g_taa.cameraPos,
               sizeof(g_taa.prevCameraPos));
        g_taa.prevCameraValid = true;
        g_taa.haveCamera = false;
    }
    g_taa.vpScore = 0.0f;
    g_taa.capturedThisFrame = false;
    g_taa.capturedCameraThisFrame = false;
    g_taa.pendingValid = false;
    /* Keep the negative LOD bias armed for the whole next scene pass, not only
       the frames where the engine uploaded a view-projection. UpscalerPreDraw
       clears it at the uber post, which bounds it to the scene. */
    g_sceneActive = (g_visuals.upscalerEnabled != 0);
    ++g_taa.frameIndex;

    /* The engine only uploads the view-projection when the camera changes.
       For DLAA we still need a new Halton sample every frame, so push the
       next jittered pose into the main register now. If the engine uploads
       its own pose next frame, the constant detour re-applies the same
       stored jitter to that pose. */
    if (device && g_realSetVertexShaderConstantF &&
        g_visuals.upscalerEnabled && g_visuals.taaJitter &&
        g_upscalerGameplayFrame &&
        !g_taa.enabled && g_taa.currentUnjitteredValid &&
        g_taa.lastVpCount >= 4) {
        unsigned width = g_activeWidth ? g_activeWidth : g_settings.width;
        unsigned height = g_activeHeight ? g_activeHeight : g_settings.height;
        if (width && height) {
            const float nextX =
                TaaHalton(g_taa.frameIndex + 1u, 2u) - 0.5f;
            const float nextY =
                TaaHalton(g_taa.frameIndex + 1u, 3u) - 0.5f;
            g_taa.frameJitterX = nextX;
            g_taa.frameJitterY = nextY;
            g_taa.frameJitterValid = true;
            g_upscalerJitterX = nextX;
            g_upscalerJitterY = nextY;
            float jittered[4][4];
            memcpy(jittered, g_taa.currentVPUnjittered, sizeof(jittered));
            TaaJitterMatrix(jittered, nextX, nextY, width, height);
            g_realSetVertexShaderConstantF(device, g_taa.lastVpIndex,
                                           &jittered[0][0], 4);
        }
    }
}

bool TaaInit() {
    if (g_taaInitialised) {
        return g_taa.enabled;
    }
    g_taaInitialised = true;
    HMODULE d3dx = LoadLibraryA("d3dx9_41.dll");
    if (d3dx) {
        g_d3dxMatrixInverse =
            (D3DXMatrixInverseFn)GetProcAddress(d3dx, "D3DXMatrixInverse");
    }
    g_taa.enabled = g_visuals.taaEnabled != 0 && g_d3dxMatrixInverse != NULL;
    g_taa.screenScaleBias[0] = 0.5f;
    g_taa.screenScaleBias[1] = -0.5f;
    g_taa.screenScaleBias[2] = 0.5f;
    g_taa.screenScaleBias[3] = 0.5f;
    g_taa.minMaxZ[0] = 9.99f;
    g_taa.minMaxZ[1] = 0.001f;
    g_taa.minMaxZ[2] = 0.1001f;
    g_taa.minMaxZ[3] = 0.0001f;
    g_taa.havePostConstants = true;
    if (g_visuals.taaEnabled && !g_d3dxMatrixInverse) {
        Log(EE_LEVEL_WARN, "display: TAA requested but D3DXMatrixInverse is "
                           "unavailable; TAA stays off");
    }
    if (g_taa.enabled) {
        Log(EE_LEVEL_INFO, "display: TAA enabled (history weight %.2f)",
            g_visuals.taaWeight);
    }
    return g_taa.enabled;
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
   transformed a second time. At 16:9 and narrower the map is the identity and
   nothing is touched.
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
    /* 16:9 and narrower is the authored presentation: identity map. */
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
       substitution instead - see the msaa block further down. */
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

    ReadVisualsIni();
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

/* Recorded by EEPluginInitialize; the RVAs above are relative to it. */
uintptr_t g_mainBase = 0;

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

        HookDevice(*device);
    }
    return result;
}

void UpscalerStop();
void MsaaReleaseAll();
void MsaaFlushResolves(IDirect3DDevice9* device);
void ReleaseSceneDepthInterop();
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

    /* DEFAULT-pool shadow-blur and TAA history targets must be gone before Reset. */
    ReleaseShadowBlurTextures();
    TaaReset();
    ReleaseVelocityTexture();
    MsaaReleaseAll();
    ReleaseSceneDepthInterop();
    /* The upscaler's imported images point at the old scene textures. */
    UpscalerStop();

    const HRESULT result = g_realReset(self, parameters);
    g_insideReset = false;
    if (SUCCEEDED(result)) {
        /* D3D9 shader objects survive Reset (they are not default-pool
           resources). Keep the post-shader registry, otherwise the tonemap
           constant stops being injected after an alt-tab or resolution change.
           The other lists are re-registered as their objects are created. */
        g_shadowShaderCount = 0;
        g_bloomShaderCount = 0;
        g_motionShaderCount = 0;
        g_worldShadowShader = NULL;
        g_velocityShaderCount = 0;
        g_shadowBlurArmed = false;
        g_taaShaderCount = 0;
        g_currentVertexShader = NULL;
    }

    Log(SUCCEEDED(result) ? EE_LEVEL_INFO : EE_LEVEL_WARN,
        "display: Reset -> 0x%08X", (unsigned)result);
    return result;
}

HRESULT STDMETHODCALLTYPE PresentDetour(IDirect3DDevice9* self, const RECT* source,
                                        const RECT* destination, HWND window,
                                        const RGNDATA* dirty) {
    if (!g_realPresent) {
        Log(EE_LEVEL_ERROR, "display: Present called but the real function was "
            "never recorded. Returning D3DERR_INVALIDCALL.");
        return D3DERR_INVALIDCALL;
    }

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
            Log(EE_LEVEL_INFO, "display: msaa: %u colour resolves / %u frames "
                "(%.2f/frame)", resolves, msaaPresentFrames,
                (double)resolves / (double)msaaPresentFrames);
            msaaResolveMark = g_msaaColorResolveCount;
            msaaPresentFrames = 0;
        }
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

    if (g_velocityTarget) {
        CaptureVelocityBuffer(self);
    }

    const HRESULT presentResult =
        g_realPresent(self, source, destination, window, dirty);
    TaaEndFrame(self);
    return presentResult;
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
    /* Negative texture LOD bias for the scene pass only. DLSS/DLAA reconstructs
       at the render resolution, and NVIDIA's guide requires a -1.0 bias at 1:1
       so textures are sampled at display detail instead of their lower mips.
       The engine sets MIPFILTER for every sampler it binds; MIPMAPLODBIAS may
       or may not follow, so cover both. */
    if (g_sceneActive && g_visuals.mipBias < 0.0f) {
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
    char file[MAX_PATH];
    sprintf_s(file, sizeof(file), "%s\\%08X.bin", dir, hash);
    if (!ReadWholeFile(file, out)) {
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

void RememberVelocityShader(IDirect3DPixelShader9* shader) {
    if (!shader) {
        return;
    }
    for (unsigned i = 0; i < g_velocityShaderCount; ++i) {
        if (g_velocityShaders[i] == shader) {
            return;
        }
    }
    if (g_velocityShaderCount >=
        sizeof(g_velocityShaders) / sizeof(g_velocityShaders[0])) {
        return;
    }
    g_velocityShaders[g_velocityShaderCount++] = shader;
    Log(EE_LEVEL_INFO, "display: velocity shader registered (%p)",
        (void*)shader);
}

bool IsPostShader(IDirect3DPixelShader9* shader) {
    for (unsigned i = 0; i < g_postShaderCount; ++i) {
        if (g_postShaders[i] == shader) {
            return true;
        }
    }
    return false;
}

/* ---- 4K scene-colour transport -------------------------------------------
   `UpscalerProbe=1` runs the one-shot readback check; `Upscaler=1` runs the
   streaming pipeline every post draw (scene -> input, helper copy, output ->
   scene in place). Both are off by default; the game keeps its normal path
   when they are. */
struct SceneColorInfo {
    ee_upscaler::VkImage image;
    ee_upscaler::VkImageLayout layout;
    ee_upscaler::VkFormat format;
    uint32_t width;
    uint32_t height;
    ee_upscaler::ID3D9VkInteropDevice* interopDevice;
};

void ReleaseSceneColorInfo(SceneColorInfo* info) {
    if (info->interopDevice) {
        info->interopDevice->Release();
        info->interopDevice = NULL;
    }
}

/* The native velocity buffer is an ordinary D3D9 texture, so it exposes the
   same interop interface. It is A8R8G8B8 (DXVK: B8G8R8A8_UNORM) and is black
   where only the camera moves. */
struct VelocityInfo {
    ee_upscaler::VkImage image;
    ee_upscaler::VkImageLayout layout;
    ee_upscaler::VkFormat format;
    uint32_t width;
    uint32_t height;
};

bool GetVelocityInfo(VelocityInfo* out) {
    ZeroMemory(out, sizeof(*out));
    if (!g_velocityTexture) {
        return false;
    }
    ee_upscaler::ID3D9VkInteropTexture* interopTexture = NULL;
    if (FAILED(g_velocityTexture->QueryInterface(
            ee_upscaler::kIID_ID3D9VkInteropTexture,
            (void**)&interopTexture)) ||
        !interopTexture) {
        return false;
    }
    bool ok = false;
    ee_upscaler::VkImageCreateInfo info = {};
    info.sType = ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    if (SUCCEEDED(interopTexture->GetVulkanImageInfo(
            &out->image, &out->layout, &info)) &&
        out->image && info.extent.width && info.extent.height) {
        out->format = info.format;
        out->width = info.extent.width;
        out->height = info.extent.height;
        ok = true;
    }
    interopTexture->Release();
    return ok;
}

bool GetSceneColorInfo(IDirect3DDevice9* device, SceneColorInfo* out) {
    ZeroMemory(out, sizeof(*out));
    IDirect3DBaseTexture9* base = NULL;
    if (FAILED(device->GetTexture(0, &base)) || !base) {
        return false;
    }
    IDirect3DTexture9* scene = NULL;
    ee_upscaler::ID3D9VkInteropTexture* interopTexture = NULL;
    bool ok = false;
    if (SUCCEEDED(base->QueryInterface(__uuidof(IDirect3DTexture9),
                                       (void**)&scene)) &&
        scene &&
        SUCCEEDED(scene->QueryInterface(ee_upscaler::kIID_ID3D9VkInteropTexture,
                                        (void**)&interopTexture)) &&
        interopTexture) {
        ee_upscaler::VkImageCreateInfo info = {};
        info.sType = ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        if (SUCCEEDED(interopTexture->GetVulkanImageInfo(
                &out->image, &out->layout, &info)) &&
            out->image && info.extent.width && info.extent.height) {
            out->format = info.format;
            out->width = info.extent.width;
            out->height = info.extent.height;
            if (SUCCEEDED(device->QueryInterface(
                    ee_upscaler::kIID_ID3D9VkInteropDevice,
                    (void**)&out->interopDevice)) &&
                out->interopDevice) {
                ok = true;
            }
        }
    }
    if (interopTexture) interopTexture->Release();
    if (scene) scene->Release();
    base->Release();
    return ok;
}

void UpscalerProbeLog(int level, const char* message) {
    Log(level, "%s", message);
}

void BuildHelperPath(char* out, size_t outSize) {
    char exePath[MAX_PATH] = {0};
    GetModuleFileNameA(NULL, exePath, MAX_PATH);
    char* slash = strrchr(exePath, '\\');
    if (slash) {
        *slash = '\0';
    }
    _snprintf_s(out, outSize, _TRUNCATE,
                "%s\\EnslavedEnhanced\\upscaler\\helper.exe", exePath);
}

ee_upscaler::Client g_upscalerClient;
bool g_upscalerProbeDone = false;
int g_upscalerProbeFrames = 0;

void UpscalerProbePreDraw(IDirect3DDevice9* device) {
    if (!g_visuals.upscalerProbe || g_upscalerProbeDone || !device) {
        return;
    }
    if (!g_currentPixelShader || !IsPostShader(g_currentPixelShader)) {
        return;
    }
    if (++g_upscalerProbeFrames < g_visuals.upscalerProbeFrame) {
        return;
    }
    g_upscalerProbeDone = true;

    SceneColorInfo info;
    if (!GetSceneColorInfo(device, &info)) {
        Log(EE_LEVEL_ERROR, "display: upscaler probe: no scene colour at sampler 0");
        return;
    }
    Log(EE_LEVEL_INFO,
        "display: upscaler probe scene image=%llu %ux%u fmt=%u layout=%u",
        (unsigned long long)info.image, info.width, info.height,
        (unsigned)info.format, (unsigned)info.layout);

    char helperPath[MAX_PATH];
    BuildHelperPath(helperPath, sizeof(helperPath));
    if (GetFileAttributesA(helperPath) == INVALID_FILE_ATTRIBUTES) {
        Log(EE_LEVEL_ERROR, "display: upscaler probe: helper missing at %s",
            helperPath);
    } else if (g_upscalerClient.Start(helperPath, info.width, info.height,
                                      info.width, info.height,
                                      ee_upscaler::VK_FORMAT_B8G8R8A8_UNORM,
                                      info.interopDevice, UpscalerProbeLog)) {
        g_upscalerClient.RoundTrip(info.image, info.layout, info.format,
                                   "4K scene");
        g_upscalerClient.Stop();
    } else {
        Log(EE_LEVEL_ERROR, "display: upscaler probe: client start failed");
    }
    ReleaseSceneColorInfo(&info);
}

ee_upscaler::Client g_upscalerSwapClient;
bool g_upscalerSwapStarted = false;
bool g_upscalerSwapFailed = false;
bool g_upscalerSwapReset = false;
DWORD g_upscalerSwapRetryTick = 0;
uint32_t g_upscalerSwapWidth = 0;
uint32_t g_upscalerSwapHeight = 0;

/* Motion startup gate. The helper faults if the native velocity buffer is used
   from the first frames after the client starts (`frame wait ~303 ->
   VK_ERROR_DEVICE_LOST`), but enabling motion live, once the client has been
   streaming, is stable. Withhold hasMotion for a grace window after every
   client start so the ini can keep UpscalerMotion=1 and a device reset (for
   example, toggling the debug camera) cannot drop into the fault loop. */
constexpr uint32_t kMotionStartupGateFrames = 600;
uint32_t g_upscalerClientFrames = 0;

/* hudscale sees the frontend ring every menu frame and exports this probe.
   Resolve it lazily: display loads before hudscale. */
typedef int (*FrontendProbeFn)();
FrontendProbeFn g_frontendProbe = NULL;
bool g_frontendProbeResolved = false;
bool GameIsFrontend() {
    if (!g_frontendProbeResolved) {
        g_frontendProbeResolved = true;
        HMODULE hudscale = GetModuleHandleA("hudscale.asi");
        if (hudscale) {
            g_frontendProbe = (FrontendProbeFn)GetProcAddress(
                hudscale, "EEGameIsFrontend");
        }
    }
    const bool frontend = g_frontendProbe && g_frontendProbe() != 0;
    static bool loggedProbe = false;
    if (!loggedProbe) {
        loggedProbe = true;
        Log(EE_LEVEL_INFO, "display: frontend probe %s -> %d",
            g_frontendProbe ? "loaded" : "missing", frontend ? 1 : 0);
    }
    return frontend;
}

/* One-shot: can the GPU multisample the scene colour and depth formats? MSAA
   injection is only viable when both accept the same sample count. */
void ProbeMsaaSupport(IDirect3DDevice9* device) {
    static bool done = false;
    if (done || !device) {
        return;
    }
    done = true;
    D3DFORMAT colourFormat = D3DFMT_UNKNOWN;
    IDirect3DBaseTexture9* base = NULL;
    if (SUCCEEDED(device->GetTexture(0, &base)) && base) {
        IDirect3DTexture9* tex = NULL;
        if (SUCCEEDED(base->QueryInterface(__uuidof(IDirect3DTexture9),
                                           (void**)&tex)) && tex) {
            D3DSURFACE_DESC desc = {};
            if (SUCCEEDED(tex->GetLevelDesc(0, &desc))) {
                colourFormat = desc.Format;
            }
            tex->Release();
        }
        base->Release();
    }
    IDirect3D9* d3d = NULL;
    if (FAILED(device->GetDirect3D(&d3d)) || !d3d) {
        return;
    }
    D3DDEVICE_CREATION_PARAMETERS cp = {};
    device->GetCreationParameters(&cp);
    const D3DFORMAT fmts[3] = { colourFormat, D3DFMT_D24S8, D3DFMT_D24X8 };
    for (int f = 0; f < 3; ++f) {
        if (fmts[f] == D3DFMT_UNKNOWN) {
            continue;
        }
        for (unsigned samples = 2; samples <= 8; samples *= 2) {
            DWORD quality = 0;
            const HRESULT hr = d3d->CheckDeviceMultiSampleType(
                cp.AdapterOrdinal, cp.DeviceType, fmts[f], TRUE,
                (D3DMULTISAMPLE_TYPE)samples, &quality);
            Log(EE_LEVEL_INFO,
                "display: MSAA probe format %u x%u -> 0x%08X quality %u",
                (unsigned)fmts[f], samples, (unsigned)hr, quality);
        }
    }
    d3d->Release();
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
bool g_depthInteropProbed = false;
/* The engine's true scene depth surface and its Vk interop handle; the frozen
   VkImage is passed to the upscaler so the helper can use 24-bit depth. */
IDirect3DSurface9* g_sceneDepthSurface = NULL;
ee_upscaler::ID3D9VkInteropTexture* g_sceneDepthInterop = NULL;

void ReleaseSceneDepthInterop() {
    if (g_sceneDepthInterop) {
        g_sceneDepthInterop->Release();
        g_sceneDepthInterop = NULL;
    }
    if (g_sceneDepthSurface) {
        g_sceneDepthSurface->Release();
        g_sceneDepthSurface = NULL;
    }
}

/* Twins created by the D3D9 device. The resolve stages their four samples
   through an image the module owns and samples that (the render-target image
   carries TRANSFER_SRC but not SAMPLED). */
ee_upscaler::ID3D9VkInteropDevice* g_msaaInterop = NULL;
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
                ee_upscaler::kIID_ID3D9VkInteropDevice,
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
    ee_upscaler::ID3D9VkInteropTexture* interop = NULL;
    if (FAILED(surface->QueryInterface(ee_upscaler::kIID_ID3D9VkInteropTexture,
                                       (void**)&interop)) || !interop) {
        Log(EE_LEVEL_INFO, "display: msaa: %s has no Vk interop", label);
        return;
    }
    ee_upscaler::VkImage image = 0;
    ee_upscaler::VkImageLayout layout = 0;
    ee_upscaler::VkImageCreateInfo info = {};
    info.sType = ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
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
    ee_upscaler::ID3D9VkInteropTexture* interop = NULL;
    if (FAILED(texture->QueryInterface(ee_upscaler::kIID_ID3D9VkInteropTexture,
                                       (void**)&interop)) || !interop) {
        Log(EE_LEVEL_INFO, "display: msaa: %s container has no Vk interop", label);
        return;
    }
    ee_upscaler::VkImage image = 0;
    ee_upscaler::VkImageLayout layout = 0;
    ee_upscaler::VkImageCreateInfo info = {};
    info.sType = ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    const HRESULT hr = interop->GetVulkanImageInfo(&image, &layout, &info);
    Log(EE_LEVEL_INFO,
        "display: msaa: %s interop hr=0x%08X image=0x%llX samples=%u format=%u layout=%u usage=0x%X",
        label, (unsigned)hr, (unsigned long long)image, (unsigned)info.samples,
        (unsigned)info.format, (unsigned)layout, (unsigned)info.usage);
    interop->Release();
}

void MsaaResolveLog(int level, const char* text) {
    Log(level == ee_upscaler::kLogError
            ? EE_LEVEL_ERROR
            : (level == ee_upscaler::kLogWarn ? EE_LEVEL_WARN : EE_LEVEL_INFO),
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

    ee_upscaler::ID3D9VkInteropTexture* sourceInterop = NULL;
    if (FAILED(pair.samples->QueryInterface(
            ee_upscaler::kIID_ID3D9VkInteropTexture,
            (void**)&sourceInterop)) || !sourceInterop) {
        return false;
    }
    ee_upscaler::VkImage sourceImage = 0;
    ee_upscaler::VkImageLayout sourceLayout = 0;
    ee_upscaler::VkImageCreateInfo sourceInfo = {};
    sourceInfo.sType = ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    const HRESULT sourceHr = sourceInterop->GetVulkanImageInfo(
        &sourceImage, &sourceLayout, &sourceInfo);
    sourceInterop->Release();
    if (FAILED(sourceHr) || !sourceImage || sourceInfo.samples != 4 ||
        sourceInfo.format != ee_upscaler::VK_FORMAT_R16G16B16A16_SFLOAT) {
        return false;
    }

    IDirect3DBaseTexture9* container = NULL;
    if (FAILED(pair.original->GetContainer(__uuidof(IDirect3DBaseTexture9),
                                           (void**)&container)) ||
        !container) {
        return false;
    }
    ee_upscaler::ID3D9VkInteropTexture* targetInterop = NULL;
    if (FAILED(container->QueryInterface(
            ee_upscaler::kIID_ID3D9VkInteropTexture,
            (void**)&targetInterop)) || !targetInterop) {
        container->Release();
        return false;
    }
    container->Release();
    ee_upscaler::VkImage targetImage = 0;
    ee_upscaler::VkImageLayout targetLayout = 0;
    ee_upscaler::VkImageCreateInfo targetInfo = {};
    targetInfo.sType = ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    const HRESULT targetHr = targetInterop->GetVulkanImageInfo(
        &targetImage, &targetLayout, &targetInfo);
    targetInterop->Release();
    if (FAILED(targetHr) || !targetImage || targetInfo.samples != 1 ||
        targetInfo.format != ee_upscaler::VK_FORMAT_R16G16B16A16_SFLOAT) {
        return false;
    }

    const bool sampleable =
        (sourceInfo.usage & ee_upscaler::VK_IMAGE_USAGE_SAMPLED_BIT) != 0;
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

    ee_upscaler::ID3D9VkInteropTexture* sourceInterop = NULL;
    if (FAILED(pair.samples->QueryInterface(
            ee_upscaler::kIID_ID3D9VkInteropTexture,
            (void**)&sourceInterop)) || !sourceInterop) {
        return false;
    }
    ee_upscaler::VkImage sourceImage = 0;
    ee_upscaler::VkImageLayout sourceLayout = 0;
    ee_upscaler::VkImageCreateInfo sourceInfo = {};
    sourceInfo.sType = ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    const HRESULT sourceHr = sourceInterop->GetVulkanImageInfo(
        &sourceImage, &sourceLayout, &sourceInfo);
    sourceInterop->Release();
    if (FAILED(sourceHr) || !sourceImage || sourceInfo.samples != 4) {
        return false;
    }

    ee_upscaler::ID3D9VkInteropTexture* targetInterop = NULL;
    if (FAILED(pair.original->QueryInterface(
            ee_upscaler::kIID_ID3D9VkInteropTexture,
            (void**)&targetInterop)) || !targetInterop) {
        return false;
    }
    ee_upscaler::VkImage targetImage = 0;
    ee_upscaler::VkImageLayout targetLayout = 0;
    ee_upscaler::VkImageCreateInfo targetInfo = {};
    targetInfo.sType = ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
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

HRESULT STDMETHODCALLTYPE ClearDetour(IDirect3DDevice9* device, DWORD count,
                                      const D3DRECT* rects, DWORD flags,
                                      D3DCOLOR color, float z, DWORD stencil) {
    if (!g_realClear) {
        return D3DERR_INVALIDCALL;
    }
    static unsigned loggedClears = 0;
    if ((flags & D3DCLEAR_ZBUFFER) && loggedClears < 60) {
        ++loggedClears;
        IDirect3DSurface9* depth = NULL;
        device->GetDepthStencilSurface(&depth);
        D3DSURFACE_DESC dd = {};
        if (depth) {
            depth->GetDesc(&dd);
            depth->Release();
        }
        Log(EE_LEVEL_INFO, "display: clear flags=0x%X z=%.3f color=0x%08X "
            "depth=%p %ux%u fmt=%u", (unsigned)flags, z, (unsigned)color,
            (void*)depth, dd.Width, dd.Height, (unsigned)dd.Format);
    }
    return g_realClear(device, count, rects, flags, color, z, stencil);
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
    /* One-shot probe plus per-surface capture: the engine's real scene depth
       (D24S8) is reachable as a VkImage, so the upscaler can use 24-bit depth
       instead of deriving it from the scene alpha. */
    if (surface) {
        D3DSURFACE_DESC probeDesc;
        ZeroMemory(&probeDesc, sizeof(probeDesc));
        if (SUCCEEDED(surface->GetDesc(&probeDesc)) &&
            MsaaIsWorldDepth(probeDesc)) {
            if (g_sceneDepthSurface != surface) {
                ee_upscaler::VkImage previousImage = 0;
                ee_upscaler::VkImageLayout previousLayout = 0;
                ee_upscaler::VkImageCreateInfo previousInfo = {};
                previousInfo.sType =
                    ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
                if (g_sceneDepthInterop) {
                    g_sceneDepthInterop->GetVulkanImageInfo(
                        &previousImage, &previousLayout, &previousInfo);
                }
                ReleaseSceneDepthInterop();
                surface->AddRef();
                g_sceneDepthSurface = surface;
                if (FAILED(surface->QueryInterface(
                        ee_upscaler::kIID_ID3D9VkInteropTexture,
                        (void**)&g_sceneDepthInterop))) {
                    g_sceneDepthInterop = NULL;
                }
                ee_upscaler::VkImage image = 0;
                ee_upscaler::VkImageLayout layout = 0;
                ee_upscaler::VkImageCreateInfo info = {};
                info.sType = ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
                const HRESULT hr = g_sceneDepthInterop
                    ? g_sceneDepthInterop->GetVulkanImageInfo(&image, &layout,
                                                              &info)
                    : E_FAIL;
                static DWORD lastDepthLog = 0;
                const DWORD depthNow = GetTickCount();
                if (depthNow - lastDepthLog > 1000) {
                    lastDepthLog = depthNow;
                    Log(EE_LEVEL_INFO,
                        "display: depth surface %p %ux%u fmt=%u -> image=0x%llX "
                        "layout=%u hr=0x%08X (was image=0x%llX layout=%u)",
                        surface, probeDesc.Width, probeDesc.Height,
                        (unsigned)probeDesc.Format, (unsigned long long)image,
                        (unsigned)layout, (unsigned)hr,
                        (unsigned long long)previousImage,
                        (unsigned)previousLayout);
                }
            }
            if (!g_depthInteropProbed) {
                g_depthInteropProbed = true;
                if (g_sceneDepthInterop) {
                    ee_upscaler::VkImage image = 0;
                    ee_upscaler::VkImageLayout layout = 0;
                    ee_upscaler::VkImageCreateInfo info = {};
                    info.sType =
                        ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
                    const HRESULT hr = g_sceneDepthInterop->GetVulkanImageInfo(
                        &image, &layout, &info);
                    Log(EE_LEVEL_INFO,
                        "display: depth probe: interop hr=0x%08X image=0x%llX "
                        "format=%u samples=%u layout=%u usage=0x%X",
                        (unsigned)hr, (unsigned long long)image,
                        (unsigned)info.format, (unsigned)info.samples,
                        (unsigned)layout, (unsigned)info.usage);
                } else {
                    Log(EE_LEVEL_INFO, "display: depth probe: no Vk interop");
                }
            }
        }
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
            /* A mid-frame depth switch (shadow/velocity pass). The scene depth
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
        { kVtableClear, (void*)&ClearDetour,
          (void**)&g_realClear, "Clear" },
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

void UpscalerSwapPreDraw(IDirect3DDevice9* device) {
    if (g_upscalerSwapFailed) {
        if (GetTickCount() < g_upscalerSwapRetryTick) {
            return;
        }
        g_upscalerSwapFailed = false;
        Log(EE_LEVEL_INFO, "display: upscaler retrying after a failed frame");
    }
    if (!g_visuals.upscalerEnabled || !device) {
        return;
    }
    /* The uber post can be drawn several times per presented frame. Run DLAA
       once; later draws in the same frame already sample the resolved output. */
    if (g_upscalerProcessedThisFrame) {
        return;
    }
    const bool frontend = GameIsFrontend();
    if (g_frontendProbe) {
        /* Trust the world's velocity pass over the text-based probe. HUD text
           stamps the menu tick every frame during play, which flipped DLAA off
           for 500 ms and made the image pulse. */
        if (frontend && !g_velocityCapturedThisFrame) {
            return;
        }
    } else if (!g_currentPixelShader ||
               g_currentPixelShader != g_gameplayPostShader) {
        return;
    }

    SceneColorInfo info;
    if (!GetSceneColorInfo(device, &info)) {
        static bool saidNoScene = false;
        if (!saidNoScene) {
            saidNoScene = true;
            Log(EE_LEVEL_ERROR, "display: upscaler: no scene colour at sampler 0");
        }
        return;
    }

    VelocityInfo velocity;
    const bool haveVelocity = GetVelocityInfo(&velocity);
    static bool loggedVelocity = false;
    if (haveVelocity && !loggedVelocity) {
        loggedVelocity = true;
        Log(EE_LEVEL_INFO,
            "display: upscaler velocity %ux%u fmt=%u layout=%u",
            velocity.width, velocity.height, (unsigned)velocity.format,
            (unsigned)velocity.layout);
    }

    float minMax[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    device->GetPixelShaderConstantF(2, minMax, 1);
    if (fabsf(minMax[2]) > 1e-6f && fabsf(minMax[3]) > 1e-9f) {
        g_upscalerMinZ = minMax[2];
        g_upscalerMaxZ = minMax[3];
    }

    static bool loggedConstants = false;
    if (!loggedConstants) {
        loggedConstants = true;
        float scaleBias[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        device->GetPixelShaderConstantF(1, scaleBias, 1);
        Log(EE_LEVEL_INFO,
            "display: upscaler post c1=%.4f %.4f %.4f %.4f "
            "c2=%.4f %.4f %.4f %.4f",
            scaleBias[0], scaleBias[1], scaleBias[2], scaleBias[3],
            minMax[0], minMax[1], minMax[2], minMax[3]);
    }

    if (g_upscalerSwapStarted &&
        (info.width != g_upscalerSwapWidth ||
         info.height != g_upscalerSwapHeight)) {
        Log(EE_LEVEL_INFO,
            "display: upscaler: scene resized %ux%u -> %ux%u, restarting",
            g_upscalerSwapWidth, g_upscalerSwapHeight, info.width, info.height);
        g_upscalerSwapClient.Stop();
        g_upscalerSwapStarted = false;
    }

    if (!g_upscalerSwapStarted) {
        char helperPath[MAX_PATH];
        BuildHelperPath(helperPath, sizeof(helperPath));
        if (GetFileAttributesA(helperPath) == INVALID_FILE_ATTRIBUTES) {
            static DWORD lastMissing = 0;
            if (GetTickCount() - lastMissing > 5000) {
                lastMissing = GetTickCount();
                Log(EE_LEVEL_ERROR, "display: upscaler: helper missing at %s",
                    helperPath);
            }
            g_upscalerSwapFailed = true;
            g_upscalerSwapRetryTick = GetTickCount() + 3000;
            ReleaseSceneColorInfo(&info);
            return;
        }
        if (!g_upscalerSwapClient.Start(helperPath, info.width, info.height,
                                        haveVelocity ? velocity.width : info.width,
                                        haveVelocity ? velocity.height : info.height,
                                        haveVelocity ? velocity.format
                                                     : ee_upscaler::VK_FORMAT_B8G8R8A8_UNORM,
                                        info.interopDevice, UpscalerProbeLog)) {
            Log(EE_LEVEL_ERROR, "display: upscaler: client start failed");
            g_upscalerSwapFailed = true;
            g_upscalerSwapRetryTick = GetTickCount() + 3000;
            ReleaseSceneColorInfo(&info);
            return;
        }
        g_upscalerSwapWidth = info.width;
        g_upscalerSwapHeight = info.height;
        g_upscalerSwapStarted = true;
        g_upscalerSwapReset = true;
        g_upscalerClientFrames = 0;
        Log(EE_LEVEL_INFO, "display: upscaler: streaming %ux%u started",
            info.width, info.height);
    }

    if (g_taa.resetNextFrame) {
        g_upscalerSwapReset = true;
        g_taa.resetNextFrame = false;
    }
    const int reset = g_upscalerSwapReset ? 1 : 0;
    /* The grace window counts frames since this client start, so a restart
       (level change, device reset, debug-camera toggle) re-arms it. */
    ++g_upscalerClientFrames;
    const bool motionGateOpen =
        g_upscalerClientFrames > kMotionStartupGateFrames;
    if (motionGateOpen && g_visuals.upscalerMotion &&
        g_upscalerClientFrames == kMotionStartupGateFrames + 1) {
        Log(EE_LEVEL_INFO,
            "display: upscaler: motion startup gate open after %u frames",
            kMotionStartupGateFrames);
    }
    const bool motionSourceReady =
        g_visuals.upscalerMotion && motionGateOpen && haveVelocity &&
        velocity.image &&
        velocity.width == g_upscalerSwapWidth &&
        velocity.height == g_upscalerSwapHeight &&
        (velocity.format == ee_upscaler::VK_FORMAT_B8G8R8A8_UNORM ||
         velocity.format == ee_upscaler::VK_FORMAT_R8G8B8A8_UNORM);
    const float* inverseVP =
        (g_taa.currentUnjitteredValid && g_taa.inverseUnjitteredValid)
            ? &g_taa.inverseCurrentVPUnjittered[0][0] : NULL;
    const float* previousVP =
        (g_taa.currentUnjitteredValid && g_taa.prevUnjitteredValid)
            ? &g_taa.prevVPUnjittered[0][0] : NULL;
    const int hasCamera = (inverseVP && previousVP) ? 1 : 0;
    {
        /* Diagnostic: if current and previous are bit-identical, the camera
           motion field is zero and DLAA cannot reproject in motion. */
        static unsigned matrixLog = 0;
        if ((++matrixLog % 120u) == 0u) {
            const bool same = memcmp(g_taa.currentVPUnjittered,
                                     g_taa.prevVPUnjittered,
                                     sizeof(g_taa.currentVPUnjittered)) == 0;
            Log(EE_LEVEL_INFO,
                "display: motion matrices same=%d camera=%d frame=%u",
                same ? 1 : 0, hasCamera, g_taa.frameIndex);
        }
    }
    g_upscalerProcessedThisFrame = true;
    ee_upscaler::VkImage depthImage = 0;
    ee_upscaler::VkImageLayout depthLayout =
        ee_upscaler::VK_IMAGE_LAYOUT_UNDEFINED;
    ee_upscaler::VkFormat depthFormat = 0;
    if (g_sceneDepthInterop) {
        ee_upscaler::VkImageCreateInfo depthInfo = {};
        depthInfo.sType = ee_upscaler::VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        if (SUCCEEDED(g_sceneDepthInterop->GetVulkanImageInfo(
                &depthImage, &depthLayout, &depthInfo))) {
            depthFormat = depthInfo.format;
        } else {
            depthImage = 0;
        }
    }
    const bool frameOk = g_upscalerSwapClient.ProcessFrame(
        info.image, info.layout, info.format,
        motionSourceReady ? velocity.image : 0,
        motionSourceReady ? velocity.layout
                          : ee_upscaler::VK_IMAGE_LAYOUT_UNDEFINED,
        motionSourceReady ? velocity.format
                          : ee_upscaler::VK_FORMAT_B8G8R8A8_UNORM,
        depthImage, depthLayout, depthFormat,
        inverseVP, previousVP, hasCamera, motionSourceReady ? 1 : 0,
        g_upscalerJitterX, g_upscalerJitterY,
        reset, g_upscalerMinZ, g_upscalerMaxZ, "4K scene");
    g_upscalerSwapReset = false;
    if (frameOk) {
        /* Jitter only after a successful helper frame, so a failed DLAA
           handoff can never leave the projection jitter running alone. */
        g_upscalerGameplayFrame = true;
    } else {
        g_upscalerSwapClient.Stop();
        g_upscalerSwapStarted = false;
        g_upscalerSwapRetryTick = GetTickCount() + 1500;
        static DWORD lastFailLog = 0;
        const DWORD now = GetTickCount();
        if (now - lastFailLog > 5000) {
            lastFailLog = now;
            Log(EE_LEVEL_ERROR,
                "display: upscaler frame failed; retrying automatically");
        }
    }
    ReleaseSceneColorInfo(&info);
}

/* Call from Reset: the imported images point at the old scene texture. */
void UpscalerStop() {
    if (g_upscalerSwapStarted) {
        g_upscalerSwapClient.Stop();
        g_upscalerSwapStarted = false;
    }
    g_upscalerSwapWidth = 0;
    g_upscalerSwapHeight = 0;
    g_upscalerSwapFailed = false;
    g_upscalerProbeDone = false;
    g_upscalerProbeFrames = 0;
}

void UpscalerPreDraw(IDirect3DDevice9* device) {
    g_upscalerGameplayFrame = false;
    g_sceneActive = false;
    ProbeMsaaSupport(device);
    if (g_visuals.mipBias < 0.0f) {
        ResetSceneMipBias(device);
    }
    /* The panel toggles Upscaler live. Never tear the helper down here: a
       restart mid-session can race into a failed frame and leave DLAA off.
       Just refresh the history when the feature returns after a real gap. */
    static bool upscalerWasEnabled = false;
    static DWORD upscalerDisabledTick = 0;
    const bool upscalerEnabled = g_visuals.upscalerEnabled != 0;
    if (!upscalerEnabled) {
        if (upscalerWasEnabled) {
            upscalerDisabledTick = GetTickCount();
            Log(EE_LEVEL_INFO, "display: upscaler off (panel)");
        }
    } else if (!upscalerWasEnabled) {
        if (upscalerDisabledTick) {
            g_upscalerSwapFailed = false;
            g_upscalerSwapReset = true;
        }
        Log(EE_LEVEL_INFO, "display: upscaler on (panel)");
    }
    upscalerWasEnabled = upscalerEnabled;
    if (g_visuals.upscalerEnabled) {
        UpscalerSwapPreDraw(device);
    }
    if (g_visuals.upscalerProbe) {
        UpscalerProbePreDraw(device);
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
    IDirect3DPixelShader9* previous = g_currentPixelShader;
    const bool wasVelocity = IsVelocityShader(previous);
    const bool isVelocityShader = IsVelocityShader(shader);
    if (SUCCEEDED(result)) {
        if (wasVelocity && !isVelocityShader) {
            CaptureVelocityBuffer(self);
        }
        if (isVelocityShader) {
            RememberVelocityTarget(self);
        }
        g_currentPixelShader = shader;
    }
    if (SUCCEEDED(result) && shader && isVelocityShader) {
        static bool loggedVelocity = false;
        if (!loggedVelocity) {
            loggedVelocity = true;
            IDirect3DSurface9* rt = NULL;
            IDirect3DSurface9* depth = NULL;
            D3DVIEWPORT9 viewport;
            ZeroMemory(&viewport, sizeof(viewport));
            self->GetViewport(&viewport);
            if (SUCCEEDED(self->GetRenderTarget(0, &rt)) && rt) {
                D3DSURFACE_DESC desc;
                ZeroMemory(&desc, sizeof(desc));
                rt->GetDesc(&desc);
                Log(EE_LEVEL_INFO,
                    "display: velocity pass rt0 %ux%u format %u, viewport %ux%u",
                    desc.Width, desc.Height, (unsigned)desc.Format,
                    viewport.Width, viewport.Height);
                rt->Release();
            } else {
                Log(EE_LEVEL_INFO, "display: velocity pass has no rt0");
            }
            if (SUCCEEDED(self->GetDepthStencilSurface(&depth)) && depth) {
                D3DSURFACE_DESC desc;
                ZeroMemory(&desc, sizeof(desc));
                depth->GetDesc(&desc);
                Log(EE_LEVEL_INFO,
                    "display: velocity pass depth %ux%u format %u",
                    desc.Width, desc.Height, (unsigned)desc.Format);
                depth->Release();
            }
        }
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

        /* TAA constants and the history sampler live beside the visual
           constant; both are scoped to the post shader. */
        TaaPreparePost(self);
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
        float motionParams[4] = {
            g_visuals.motionEnabled ? g_visuals.motionStrength : 0.0f,
            g_visuals.motionDepth,
            g_visuals.motionForceStatic ? 1.0f : 0.0f,
            g_visuals.motionDebug ? 1.0f : 0.0f};
        g_realSetPixelShaderConstantF(self, 200, motionParams, 1);
        float motionParams2[4] = {g_visuals.motionShutterAngle / 360.0f,
                                  g_visuals.motionHighQuality ? 1.0f : 0.0f,
                                  g_visuals.motionJitter,
                                  g_visuals.motionMaxBlur};
        g_realSetPixelShaderConstantF(self, 201, motionParams2, 1);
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

    bool isVelocityShader = false;
    {
        static const char velocityNeedle[] = "IndividualVelocityScale";
        const size_t velocityLen = sizeof(velocityNeedle) - 1;
        for (unsigned i = 0; i + velocityLen <= total; ++i) {
            if (memcmp(bytes.data() + i, velocityNeedle, velocityLen) == 0) {
                isVelocityShader = true;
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
        if (pixel && isVelocityShader) {
            RememberVelocityShader((IDirect3DPixelShader9*)*shaderPtr);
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
        if (!pixel) {
            unsigned vpIndex = 0;
            unsigned vpCount = 0;
            bool worldShader = false;
            TaaFindViewProjection(bytes.data(), total, &vpIndex, &vpCount,
                                  &worldShader);
            RememberTaaShader((IDirect3DVertexShader9*)*shaderPtr, vpIndex,
                              vpCount, worldShader);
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
    if (pixel) {
        replaced = g_realCreatePixelShader(
            self, (const DWORD*)replacement.data(),
            (IDirect3DPixelShader9**)shaderPtr);
    } else {
        replaced = g_realCreateVertexShader(
            self, (const DWORD*)replacement.data(),
            (IDirect3DVertexShader9**)shaderPtr);
    }
    Log(EE_LEVEL_INFO,
        "display: shader replace %s hash=%08X original=%u replacement=%u "
        "result=%08X",
        kind, hash, total, (unsigned)replacement.size(), (unsigned)replaced);

    if (FAILED(replaced)) {
        if (pixel) {
            replaced = g_realCreatePixelShader(
                self, (const DWORD*)bytes.data(),
                (IDirect3DPixelShader9**)shaderPtr);
        } else {
            replaced = g_realCreateVertexShader(
                self, (const DWORD*)bytes.data(),
                (IDirect3DVertexShader9**)shaderPtr);
        }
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
    if (pixel && isVelocityShader) {
        RememberVelocityShader((IDirect3DPixelShader9*)*shaderPtr);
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
    if (!pixel) {
        const unsigned char* finalBytes =
            SUCCEEDED(replaced) ? replacement.data() : bytes.data();
        const unsigned finalSize =
            SUCCEEDED(replaced) ? (unsigned)replacement.size() : total;
        unsigned vpIndex = 0;
        unsigned vpCount = 0;
        bool worldShader = false;
        TaaFindViewProjection(finalBytes, finalSize, &vpIndex, &vpCount,
                              &worldShader);
        RememberTaaShader((IDirect3DVertexShader9*)*shaderPtr, vpIndex,
                          vpCount, worldShader);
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
        return false;
    }
    g_shadowBlurWidth = target.Width;
    g_shadowBlurHeight = target.Height;
    g_shadowBlurFormat = target.Format;
    return true;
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

    IDirect3DStateBlock9* block = NULL;
    if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &block)) || !block) {
        target->Release();
        return;
    }
    DWORD writeMask = 0;
    device->GetRenderState(D3DRS_COLORWRITEENABLE, &writeMask);
    D3DVIEWPORT9 oldViewport;
    device->GetViewport(&oldViewport);
    IDirect3DSurface9* oldDepth = NULL;
    device->GetDepthStencilSurface(&oldDepth);

    g_inShadowBlur = true;
    if (SUCCEEDED(device->StretchRect(target, NULL, g_shadowBlurSourceSurface,
                                      NULL, D3DTEXF_NONE))) {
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
        device->SetTexture(0, NULL);
    }
    block->Apply();
    block->Release();
    if (oldDepth) {
        oldDepth->Release();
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
    if (g_currentPixelShader && IsPostShader(g_currentPixelShader)) {
        UpscalerPreDraw(self);
        if (g_taa.enabled) {
            TaaPreparePost(self);
        }
    }
    HRESULT result = g_realDrawPrimitive(self, type, start, count);
    if (g_shadowBlurArmed && !g_inShadowBlur) {
        g_shadowBlurArmed = false;
        RunShadowBlur(self);
    }
    TaaCopyHistory(self);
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
    if (g_currentPixelShader && IsPostShader(g_currentPixelShader)) {
        UpscalerPreDraw(self);
        if (g_taa.enabled) {
            TaaPreparePost(self);
        }
    }
    HRESULT result = g_realDrawIndexedPrimitive(
        self, type, baseVertex, minIndex, numVertices, startIndex,
        primitiveCount);
    if (g_shadowBlurArmed && !g_inShadowBlur) {
        g_shadowBlurArmed = false;
        RunShadowBlur(self);
    }
    TaaCopyHistory(self);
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
    if (g_currentPixelShader && IsPostShader(g_currentPixelShader)) {
        UpscalerPreDraw(self);
        if (g_taa.enabled) {
            TaaPreparePost(self);
        }
    }
    HRESULT result =
        g_realDrawPrimitiveUP(self, type, primitiveCount, vertexData, stride);
    if (g_shadowBlurArmed && !g_inShadowBlur) {
        g_shadowBlurArmed = false;
        RunShadowBlur(self);
    }
    TaaCopyHistory(self);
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
    if (g_currentPixelShader && IsPostShader(g_currentPixelShader)) {
        UpscalerPreDraw(self);
        if (g_taa.enabled) {
            TaaPreparePost(self);
        }
    }
    HRESULT result = g_realDrawIndexedPrimitiveUP(
        self, type, minVertexIndex, numVertices, primitiveCount, indexData,
        indexFormat, vertexData, stride);
    if (g_shadowBlurArmed && !g_inShadowBlur) {
        g_shadowBlurArmed = false;
        RunShadowBlur(self);
    }
    TaaCopyHistory(self);
    return result;
}

HRESULT STDMETHODCALLTYPE CreateVertexShaderDetour(
    IDirect3DDevice9* self, const DWORD* function,
    IDirect3DVertexShader9** shader) {
    if (!g_realCreateVertexShader) {
        return D3DERR_INVALIDCALL;
    }
    HRESULT result = g_realCreateVertexShader(self, function, shader);
    if (SUCCEEDED(result) && shader && *shader) {
        HRESULT processed = ProcessCreatedShader(
            self, (void**)shader, "vs", false);
        if (FAILED(processed)) {
            return processed;
        }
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

    TaaInit();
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

    if (vtable[kVtableCreateVertexShader] != (void*)&CreateVertexShaderDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableCreateVertexShader,
                                           (void*)&CreateVertexShaderDetour);
        if (!previous) {
            Log(EE_LEVEL_ERROR, "display: could not hook CreateVertexShader");
        } else {
            if (!g_realCreateVertexShader) {
                g_realCreateVertexShader = (CreateVertexShaderFn)previous;
            }
            Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::CreateVertexShader "
                "hooked (real %p)", previous);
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

    if (vtable[kVtableSetVertexShader] != (void*)&SetVertexShaderDetour) {
        void* previous = hook::PatchVtable(vtable, kVtableSetVertexShader,
                                           (void*)&SetVertexShaderDetour);
        if (!previous) {
            Log(EE_LEVEL_ERROR, "display: could not hook SetVertexShader");
        } else {
            if (!g_realSetVertexShader) {
                g_realSetVertexShader = (SetVertexShaderFn)previous;
            }
            Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::SetVertexShader "
                "hooked (real %p)", previous);
        }
    }

    if (vtable[kVtableSetVertexShaderConstantF] !=
        (void*)&SetVertexShaderConstantFDetour) {
        void* previous = hook::PatchVtable(
            vtable, kVtableSetVertexShaderConstantF,
            (void*)&SetVertexShaderConstantFDetour);
        if (!previous) {
            Log(EE_LEVEL_ERROR,
                "display: could not hook SetVertexShaderConstantF");
        } else {
            if (!g_realSetVertexShaderConstantF) {
                g_realSetVertexShaderConstantF =
                    (SetVertexShaderConstantFFn)previous;
            }
            Log(EE_LEVEL_INFO, "display: IDirect3DDevice9::"
                "SetVertexShaderConstantF hooked (real %p)", previous);
        }
    }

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
    "\r\n"
    "; 1 = pick the monitor's current 16:9/21:9 mode at startup; 0 = use Width/Height below.\r\n"
    "AutoResolution=1\r\n"
    "\r\n"
    "; Render size in pixels; 0 = the game's choice, and ignored when AutoResolution=1.\r\n"
    "Width=0\r\n"
    "Height=0\r\n"
    "\r\n"
    "; -1 = as the game asked, 0 = windowed, 1 = fullscreen.\r\n"
    "Fullscreen=-1\r\n"
    "\r\n"
    "; 1 = borderless window covering the monitor; only used when Fullscreen=0.\r\n"
    "Borderless=0\r\n"
    "\r\n"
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
    "\r\n"
    "; 1 = Hor+ field of view on screens wider than 16:9; 0 = the game's own FOV.\r\n"
    "FovMode=1\r\n"
    "\r\n"
    "; Percent of the calculated FOV widening (100 = full Hor+).\r\n"
    "FovStrength=100\r\n"
    "\r\n"
    "; Maximum mapped FOV in degrees; 90 keeps the speed effect out of the fisheye range.\r\n"
    "FovMax=90\r\n"
    "\r\n"
    "; Fixed FOV in degrees; 0 = use the live Hor+ map (positive is a diagnostic override).\r\n"
    "FovFixed=0\r\n"
    "\r\n"
    "; Nominal FOV for the log line; the live value is read from the game.\r\n"
    "BaseFov=65\r\n"
    "\r\n"
    "; Fullscreen refresh rate in Hz; 0 = let Direct3D pick.\r\n"
    "RefreshHz=0\r\n"
    "\r\n"
    "; 1 = if the fullscreen size is unavailable, use a borderless window at that render size.\r\n"
    "BorderlessFallback=1\r\n"
    "\r\n"
    "; 1 = keep the chosen size when the game asks for the desktop mode on level loads.\r\n"
    "KeepResolutionOnReset=1\r\n"
    "\r\n"
    "; 1 = rewrite the engine's own resize request to the size above so world and HUD stay in sync.\r\n"
    "KeepEngineSize=1\r\n";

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

    g_visualsIniPath =
        directory.empty() ? std::string() : directory + "\\visuals.ini";
    if (!g_visualsIniPath.empty() &&
        GetFileAttributesA(g_visualsIniPath.c_str()) ==
            INVALID_FILE_ATTRIBUTES) {
        WritePrivateProfileStringA("Visuals", "TonemapEnabled", "1",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "TonemapStrength", "0.5",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "Saturation", "1.05",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "MSAA", "0",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "Supersampling", "100",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "ContactShadows", "1",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "ContactStrength", "0.35",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "ContactBias", "3",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "ContactThickness", "60",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "ContactDebug", "0",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "Bloom", "1",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "BloomThreshold", "1.15",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "BloomKnee", "0.8",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "BloomKaris", "1.0",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "BloomStrength", "1.0",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "MotionBlurQuality", "1",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "MotionBlurStrength", "1.0",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "MotionBlurDepth", "60",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "MotionForceCamera", "0",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "MotionDebug", "0",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "MotionShutterAngle", "180",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "MotionHighQuality", "1",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "MotionBlurJitter", "1.0",
                                   g_visualsIniPath.c_str());
        WritePrivateProfileStringA("Visuals", "MotionBlurMaxUV", "0.02",
                                   g_visualsIniPath.c_str());
    }
    ReadVisualsIni();
    Log(EE_LEVEL_INFO,
        "display: visuals: tonemap=%d strength=%.2f saturation=%.2f msaa=%u",
        g_visuals.tonemapEnabled, g_visuals.tonemapStrength,
        g_visuals.saturation, g_visuals.msaa);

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
