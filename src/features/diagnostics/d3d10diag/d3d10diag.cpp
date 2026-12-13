/* ---------------------------------------------------------------------------
   Enslaved Enhanced - Direct3D 10 diagnostic plugin
   ---------------------------------------------------------------------------
   The game ships a native D3D10 renderer (the exe imports D3D10CreateDevice and
   CreateDXGIFactory). This probe answers the same questions the D3D9 probe
   answered, but on the D3D10 path:

     - Was a D3D10 device created, with which adapter and flags?
     - What does the swap chain look like (size, format, windowed, sample count)?
     - Which depth-stencil views exist, what are their sizes and formats, and
       which one is bound while the frame is drawn?
     - Is a depth-stencil view still bound at Present?

   It changes no return value, no parameter and no device state. Every resource
   pointer is borrowed, never AddRef'd, and GetDesc is only called on a live
   resource the game has just created or bound.

   This is a development tool. It ships disabled (as `d3d10diag.asi.off`).
   --------------------------------------------------------------------------- */
#include <windows.h>
#include <d3d10.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <stdarg.h>
#include <stdio.h>

#include "core/hook.h"
#include "include/eeloader_api.h"

namespace {

const EELoaderApi* g_api = NULL;

/* ---- vtable slots ---------------------------------------------------------
   Counted from the Windows SDK headers (10.0.26100.0), including the three
   IUnknown methods that a hand count usually loses:

   IDXGIFactory: IUnknown 0-2, SetPrivateData 3, SetPrivateDataInterface 4,
                 GetPrivateData 5, GetParent 6, EnumAdapters 7,
                 MakeWindowAssociation 8, GetWindowAssociation 9,
                 **CreateSwapChain 10**, CreateSoftwareAdapter 11
   IDXGISwapChain: IUnknown 0-2, SetPrivateData 3, SetPrivateDataInterface 4,
                 GetPrivateData 5, GetParent 6, GetDevice 7, **Present 8**,
                 GetBuffer 9, SetFullscreenState 10, ...
   ID3D10Device: IUnknown 0-2, ... **OMSetRenderTargets 24**, ...
                 **OMGetRenderTargets 56**, ...
                 **CreateDepthStencilView 77** ...                            */
const int kVtableCreateSwapChain        = 10;
const int kVtablePresent                = 8;
const int kVtableOMSetRenderTargets     = 24;
const int kVtableCreateDepthStencilView = 77;
const int kVtableDraw                   = 9;
const int kVtableDrawIndexed            = 8;
const int kVtableDrawIndexedInstanced   = 14;
const int kVtableDrawInstanced          = 15;
const int kVtableClearRenderTargetView  = 35;
const int kVtableClearDepthStencilView  = 36;

typedef HRESULT (WINAPI *D3D10CreateDeviceFn)(IDXGIAdapter*, D3D10_DRIVER_TYPE,
                                              HMODULE, UINT, UINT,
                                              ID3D10Device**);
typedef HRESULT (WINAPI *CreateDXGIFactoryFn)(REFIID, void**);
typedef HRESULT (STDMETHODCALLTYPE *CreateSwapChainFn)(IDXGIFactory*, IUnknown*,
                                                        DXGI_SWAP_CHAIN_DESC*,
                                                        IDXGISwapChain**);
typedef HRESULT (STDMETHODCALLTYPE *PresentFn)(IDXGISwapChain*, UINT, UINT);
typedef void (STDMETHODCALLTYPE *OMSetRenderTargetsFn)(
    ID3D10Device*, UINT, ID3D10RenderTargetView* const*,
    ID3D10DepthStencilView*);
typedef HRESULT (STDMETHODCALLTYPE *CreateDepthStencilViewFn)(
    ID3D10Device*, ID3D10Resource*, const D3D10_DEPTH_STENCIL_VIEW_DESC*,
    ID3D10DepthStencilView**);
typedef void (STDMETHODCALLTYPE *DrawFn)(ID3D10Device*, UINT, UINT);
typedef void (STDMETHODCALLTYPE *DrawIndexedFn)(ID3D10Device*, UINT, UINT, INT);
typedef void (STDMETHODCALLTYPE *ClearRenderTargetViewFn)(
    ID3D10Device*, ID3D10RenderTargetView*, const FLOAT[4]);
typedef void (STDMETHODCALLTYPE *ClearDepthStencilViewFn)(
    ID3D10Device*, ID3D10DepthStencilView*, UINT, FLOAT, UINT8);

D3D10CreateDeviceFn      g_realCreateDevice = NULL;
CreateDXGIFactoryFn      g_realCreateFactory = NULL;
CreateSwapChainFn        g_realCreateSwapChain = NULL;
PresentFn                g_realPresent = NULL;
CreateDepthStencilViewFn g_realCreateDepthStencilView = NULL;

ID3D10Device*   g_device = NULL;
IDXGISwapChain* g_swapChain = NULL;
ID3D10DepthStencilView* g_boundDepth = NULL;

/* ---- LDR HUD overlay ------------------------------------------------------
   The game draws its Canvas/HUD tiles into the HDR scene target before tonemap,
   so bright HUD pixels clip to white. Canvas tiles are redirected into this
   LDR target and composited over the finished frame at Present. This is the
   first piece of the shared post-process layer. */
ID3D10Texture2D*         g_overlayTexture = NULL;
ID3D10RenderTargetView*  g_overlayRTV = NULL;
ID3D10ShaderResourceView* g_overlaySRV = NULL;
UINT g_overlayWidth = 0;
UINT g_overlayHeight = 0;

ID3D10RenderTargetView*  g_backbufferRTV = NULL;
UINT g_backbufferWidth = 0;
UINT g_backbufferHeight = 0;

ID3D10VertexShader*      g_copyVS = NULL;
ID3D10PixelShader*       g_copyPS = NULL;
ID3D10BlendState*        g_overlayBlend = NULL;
ID3D10DepthStencilState* g_overlayDepth = NULL;
ID3D10RasterizerState*   g_overlayRaster = NULL;
ID3D10SamplerState*      g_overlaySampler = NULL;

bool g_hudOverlayActive = false;
bool g_overlayUsed = false;
bool g_overlayReady = false;
bool g_overlayRedirectEnabled = true;
unsigned g_hudProbeDraws = 0;
void* g_activeCanvas = NULL;
void* g_activeFCanvas = NULL;
void* g_probeFCanvas = NULL;
void* g_canvasIl = NULL;
void* g_canvasVs = NULL;
bool g_canvasLearned = false;
bool g_hwBpInstalled = false;
bool g_hwBpArmed = false;
unsigned g_hwBpHits = 0;
struct CanvasIlCount { void* il; void* vs; int count; };
CanvasIlCount g_canvasIlCounts[8];
int g_canvasIlCountCount = 0;
int g_canvasLearnSamples = 0;
unsigned g_canvasProbeLogs = 0;

typedef unsigned short (WINAPI *CaptureStackBackTraceFn)(
    unsigned long, unsigned long, void**, unsigned long*);
CaptureStackBackTraceFn g_captureStack = NULL;
bool g_captureStackResolved = false;
bool g_captureStackWarned = false;
unsigned g_stackSignatures[24];
int g_stackSignatureCount = 0;
bool g_inOverlayInternalCall = false;
unsigned long long g_hudRedirectLogs = 0;

bool g_reportedFactory = false;
bool g_reportedAdapter = false;

/* ---- depth-stencil view records ------------------------------------------- */
const int kMaxTrackedViews = 32;

struct TrackedView {
    ID3D10DepthStencilView* view;
    UINT width;
    UINT height;
    DXGI_FORMAT format;
    unsigned long long binds;
    unsigned long long clears;
};

TrackedView g_views[kMaxTrackedViews];
int g_viewCount = 0;
unsigned long long g_depthBinds = 0;
unsigned long long g_depthBindLogs = 0;

unsigned long long g_draws = 0;
unsigned long long g_drawIndexedCalls = 0;
unsigned long long g_rtvClears = 0;
unsigned long long g_dsvClears = 0;
unsigned long long g_clearLogs = 0;
unsigned long long g_smallDrawLogs = 0;
unsigned long long g_smallHdr = 0;
unsigned long long g_smallLdr = 0;

bool g_haveLastClearRTV = false;
bool g_haveLastClearDSV = false;
ID3D10RenderTargetView* g_lastOMRTV = NULL;
unsigned long long g_omRTVLogs = 0;
UINT g_lastClearRTVWidth = 0;
UINT g_lastClearRTVHeight = 0;
DXGI_FORMAT g_lastClearRTVFormat = DXGI_FORMAT_UNKNOWN;
UINT g_lastClearDSVWidth = 0;
UINT g_lastClearDSVHeight = 0;
DXGI_FORMAT g_lastClearDSVFormat = DXGI_FORMAT_UNKNOWN;

/* ---- frame timing --------------------------------------------------------- */
struct FrameStats {
    LARGE_INTEGER frequency;
    LARGE_INTEGER firstPresent;
    LARGE_INTEGER lastPresent;
    LARGE_INTEGER windowStart;
    unsigned long long framesThisWindow;
    unsigned long long framesTotal;
    double minimumMs;
    double maximumMs;
    double totalMs;
};

FrameStats g_frames = {};
LARGE_INTEGER g_lastSummary = {};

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

double MillisecondsSince(const LARGE_INTEGER& since, const LARGE_INTEGER& now) {
    if (g_frames.frequency.QuadPart == 0) {
        return 0.0;
    }
    const double ticks = (double)(now.QuadPart - since.QuadPart);
    return ticks * 1000.0 / (double)g_frames.frequency.QuadPart;
}

const char* FormatName(DXGI_FORMAT format) {
    switch (format) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:         return "R8G8B8A8_UNORM";
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:    return "R8G8B8A8_UNORM_SRGB";
        case DXGI_FORMAT_B8G8R8A8_UNORM:         return "B8G8R8A8_UNORM";
        case DXGI_FORMAT_R10G10B10A2_UNORM:      return "R10G10B10A2_UNORM";
        case DXGI_FORMAT_R16G16B16A16_FLOAT:     return "R16G16B16A16_FLOAT";
        case DXGI_FORMAT_R11G11B10_FLOAT:        return "R11G11B10_FLOAT";
        case DXGI_FORMAT_R32_FLOAT:              return "R32_FLOAT";
        case DXGI_FORMAT_R16_FLOAT:              return "R16_FLOAT";
        case DXGI_FORMAT_R8_UNORM:               return "R8_UNORM";
        case DXGI_FORMAT_D32_FLOAT:              return "D32_FLOAT";
        case DXGI_FORMAT_D24_UNORM_S8_UINT:      return "D24_UNORM_S8_UINT";
        case DXGI_FORMAT_D16_UNORM:              return "D16_UNORM";
        case DXGI_FORMAT_R32_TYPELESS:           return "R32_TYPELESS";
        case DXGI_FORMAT_R24G8_TYPELESS:         return "R24G8_TYPELESS";
        case DXGI_FORMAT_R16_TYPELESS:           return "R16_TYPELESS";
        case DXGI_FORMAT_UNKNOWN:                return "UNKNOWN";
        default:                                 return "other";
    }
}

const char* DriverTypeName(D3D10_DRIVER_TYPE type) {
    switch (type) {
        case D3D10_DRIVER_TYPE_HARDWARE: return "HARDWARE";
        case D3D10_DRIVER_TYPE_REFERENCE: return "REFERENCE";
        case D3D10_DRIVER_TYPE_NULL: return "NULL";
        case D3D10_DRIVER_TYPE_SOFTWARE: return "SOFTWARE";
        case D3D10_DRIVER_TYPE_WARP: return "WARP";
        default: return "?";
    }
}

const char* SwapEffectName(DXGI_SWAP_EFFECT effect) {
    switch (effect) {
        case DXGI_SWAP_EFFECT_DISCARD: return "DISCARD";
        case DXGI_SWAP_EFFECT_SEQUENTIAL: return "SEQUENTIAL";
        default: return "?";
    }
}

/* ---- depth-stencil view tracking ------------------------------------------ */
void DescribeResource(ID3D10Resource* resource, UINT* width, UINT* height,
                      DXGI_FORMAT* format) {
    *width = 0;
    *height = 0;
    *format = DXGI_FORMAT_UNKNOWN;
    if (!resource) {
        return;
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
        texture->Release();
    }
}

void TrackView(ID3D10DepthStencilView* view) {
    if (!view) {
        return;
    }
    for (int i = 0; i < g_viewCount; ++i) {
        if (g_views[i].view == view) {
            return;
        }
    }
    if (g_viewCount >= kMaxTrackedViews) {
        return;
    }

    D3D10_DEPTH_STENCIL_VIEW_DESC viewDesc;
    ZeroMemory(&viewDesc, sizeof(viewDesc));
    view->GetDesc(&viewDesc);

    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ID3D10Resource* resource = NULL;
    view->GetResource(&resource);
    if (resource) {
        DescribeResource(resource, &width, &height, &format);
        resource->Release();
    }

    TrackedView& entry = g_views[g_viewCount++];
    entry.view = view;
    entry.width = width;
    entry.height = height;
    entry.format = format != DXGI_FORMAT_UNKNOWN ? format : viewDesc.Format;
    entry.binds = 0;
    entry.clears = 0;
}

/* The vtable slot gives the real function address. Before overwriting its first
   bytes, print them so the hook length can be chosen from real instructions
   rather than from a guess. */
void LogPrologue(const char* name, const void* function) {
    if (!function) {
        Log(EE_LEVEL_INFO, "prologue %s: none", name);
        return;
    }
    const unsigned char* bytes = (const unsigned char*)function;
    char hex[3 * 16 + 1];
    for (int i = 0; i < 16; ++i) {
        static const char kDigits[] = "0123456789ABCDEF";
        hex[i * 3 + 0] = kDigits[bytes[i] >> 4];
        hex[i * 3 + 1] = kDigits[bytes[i] & 0xF];
        hex[i * 3 + 2] = (i == 15) ? 0 : ' ';
    }
    Log(EE_LEVEL_INFO, "prologue %s @ %p: %s", name, function, hex);
}

/* ---- device hook entries --------------------------------------------------
   The game creates more than one D3D10 device, and the renderer's functions can
   live at different addresses from the shader-compiler devices. Each device
   keeps its own trampolines so a call through any vtable or cached pointer goes
   back to the right original. */
const int kMaxDeviceEntries = 4;

struct DeviceEntry {
    ID3D10Device* device;
    OMSetRenderTargetsFn omSetRenderTargets;
    DrawFn draw;
    DrawIndexedFn drawIndexed;
    ClearRenderTargetViewFn clearRenderTargetView;
    ClearDepthStencilViewFn clearDepthStencilView;
};

DeviceEntry g_deviceEntries[kMaxDeviceEntries];
int g_deviceEntryCount = 0;

const int kMaxInlineHooks = 16;

struct InlineHookEntry {
    void* target;
    void* trampoline;
};

InlineHookEntry g_inlineHooks[kMaxInlineHooks];
int g_inlineHookCount = 0;

DeviceEntry* FindDeviceEntry(ID3D10Device* device) {
    for (int i = 0; i < g_deviceEntryCount; ++i) {
        if (g_deviceEntries[i].device == device) {
            return &g_deviceEntries[i];
        }
    }
    return NULL;
}

DeviceEntry* AddDeviceEntry(ID3D10Device* device) {
    DeviceEntry* existing = FindDeviceEntry(device);
    if (existing) {
        return existing;
    }
    if (g_deviceEntryCount >= kMaxDeviceEntries) {
        return NULL;
    }
    DeviceEntry& entry = g_deviceEntries[g_deviceEntryCount++];
    ZeroMemory(&entry, sizeof(entry));
    entry.device = device;
    return &entry;
}

/* The D3D10 device functions in this build start with the standard hotpatch
   prologue `8B FF 55 8B EC` (mov edi,edi; push ebp; mov ebp,esp), which is
   five whole, position-independent bytes. Refuse anything else rather than
   overwrite an instruction boundary. */
void* InstallInlineHook(void* target, void* detour, const char* name) {
    if (!target || !detour) {
        return NULL;
    }

    for (int i = 0; i < g_inlineHookCount; ++i) {
        if (g_inlineHooks[i].target == target) {
            return g_inlineHooks[i].trampoline;
        }
    }
    if (g_inlineHookCount >= kMaxInlineHooks) {
        Log(EE_LEVEL_WARN, "inline hook %s: table full", name);
        return NULL;
    }

    const unsigned char* bytes = (const unsigned char*)target;
    if (!(bytes[0] == 0x8B && bytes[1] == 0xFF && bytes[2] == 0x55 &&
          bytes[3] == 0x8B && bytes[4] == 0xEC)) {
        LogPrologue(name, target);
        Log(EE_LEVEL_WARN, "inline hook %s: unexpected prologue, falling back to vtable",
            name);
        return NULL;
    }

    void* trampoline = hook::InstallJmpHook(target, detour, 5);
    if (!trampoline) {
        Log(EE_LEVEL_WARN, "inline hook %s: InstallJmpHook failed", name);
        return NULL;
    }

    g_inlineHooks[g_inlineHookCount].target = target;
    g_inlineHooks[g_inlineHookCount].trampoline = trampoline;
    ++g_inlineHookCount;
    Log(EE_LEVEL_INFO, "inline hook %s @ %p -> trampoline %p", name, target,
        trampoline);
    return trampoline;
}

/* ---- frame timing and summary --------------------------------------------- */
void ResetFrameWindow() {
    g_frames.framesThisWindow = 0;
    g_frames.totalMs = 0.0;
    g_frames.minimumMs = 1.0e30;
    g_frames.maximumMs = 0.0;
}

void LogView(const char* label, ID3D10DepthStencilView* view) {
    if (!view) {
        Log(EE_LEVEL_INFO, "%s: none", label);
        return;
    }
    D3D10_DEPTH_STENCIL_VIEW_DESC viewDesc;
    ZeroMemory(&viewDesc, sizeof(viewDesc));
    view->GetDesc(&viewDesc);

    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ID3D10Resource* resource = NULL;
    view->GetResource(&resource);
    if (resource) {
        DescribeResource(resource, &width, &height, &format);
        resource->Release();
    }

    unsigned long long binds = 0;
    unsigned long long clears = 0;
    for (int i = 0; i < g_viewCount; ++i) {
        if (g_views[i].view == view) {
            binds = g_views[i].binds;
            clears = g_views[i].clears;
            break;
        }
    }

    Log(EE_LEVEL_INFO, "%s: %p %ux%u %s (view %s), binds=%llu, clears=%llu",
        label, (void*)view, width, height,
        FormatName(format != DXGI_FORMAT_UNKNOWN ? format : viewDesc.Format),
        FormatName(viewDesc.Format), binds, clears);
}

void LogRenderTarget(ID3D10RenderTargetView* view) {
    if (!view) {
        Log(EE_LEVEL_INFO, "    rt0@present: none");
        return;
    }
    D3D10_RENDER_TARGET_VIEW_DESC viewDesc;
    ZeroMemory(&viewDesc, sizeof(viewDesc));
    view->GetDesc(&viewDesc);

    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ID3D10Resource* resource = NULL;
    view->GetResource(&resource);
    if (resource) {
        DescribeResource(resource, &width, &height, &format);
        resource->Release();
    }
    Log(EE_LEVEL_INFO, "    rt0@present: %p %ux%u %s",
        (void*)view, width, height,
        FormatName(format != DXGI_FORMAT_UNKNOWN ? format : viewDesc.Format));
}

void DescribeRTV(ID3D10RenderTargetView* view, UINT* width, UINT* height,
                 DXGI_FORMAT* format) {
    *width = 0;
    *height = 0;
    *format = DXGI_FORMAT_UNKNOWN;
    if (!view) {
        return;
    }
    D3D10_RENDER_TARGET_VIEW_DESC viewDesc;
    ZeroMemory(&viewDesc, sizeof(viewDesc));
    view->GetDesc(&viewDesc);

    ID3D10Resource* resource = NULL;
    view->GetResource(&resource);
    if (resource) {
        DescribeResource(resource, width, height, format);
        resource->Release();
    }
    if (*format == DXGI_FORMAT_UNKNOWN) {
        *format = viewDesc.Format;
    }
}

void DescribeDSV(ID3D10DepthStencilView* view, UINT* width, UINT* height,
                 DXGI_FORMAT* format) {
    *width = 0;
    *height = 0;
    *format = DXGI_FORMAT_UNKNOWN;
    if (!view) {
        return;
    }
    D3D10_DEPTH_STENCIL_VIEW_DESC viewDesc;
    ZeroMemory(&viewDesc, sizeof(viewDesc));
    view->GetDesc(&viewDesc);

    ID3D10Resource* resource = NULL;
    view->GetResource(&resource);
    if (resource) {
        DescribeResource(resource, width, height, format);
        resource->Release();
    }
    if (*format == DXGI_FORMAT_UNKNOWN) {
        *format = viewDesc.Format;
    }
}

const char kOverlayShader[] =
    "struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
    "VSOut VSMain(uint id : SV_VertexID) {\n"
    "  VSOut o;\n"
    "  float2 p = float2((id == 2) ? 3.0 : -1.0, (id == 1) ? 3.0 : -1.0);\n"
    "  o.pos = float4(p, 0.0, 1.0);\n"
    "  o.uv = float2((p.x + 1.0) * 0.5, 1.0 - (p.y + 1.0) * 0.5);\n"
    "  return o;\n"
    "}\n"
    "Texture2D overlayTex : register(t0);\n"
    "SamplerState overlaySampler : register(s0);\n"
    "float4 PSMain(VSOut i) : SV_TARGET {\n"
    "  return overlayTex.Sample(overlaySampler, i.uv);\n"
    "}\n";

void ReleaseOverlay() {
    if (g_overlaySRV) { g_overlaySRV->Release(); g_overlaySRV = NULL; }
    if (g_overlayRTV) { g_overlayRTV->Release(); g_overlayRTV = NULL; }
    if (g_overlayTexture) { g_overlayTexture->Release(); g_overlayTexture = NULL; }
    g_overlayWidth = 0;
    g_overlayHeight = 0;
    g_overlayReady = false;
}

void ReleaseBackbuffer() {
    if (g_backbufferRTV) { g_backbufferRTV->Release(); g_backbufferRTV = NULL; }
    g_backbufferWidth = 0;
    g_backbufferHeight = 0;
}

bool CreateOverlayShadersAndStates(ID3D10Device* device) {
    if (g_copyVS && g_copyPS && g_overlayBlend && g_overlayDepth &&
        g_overlayRaster && g_overlaySampler) {
        return true;
    }

    ID3DBlob* vsBlob = NULL;
    ID3DBlob* psBlob = NULL;
    ID3DBlob* errors = NULL;

    HRESULT result = D3DCompile(kOverlayShader, sizeof(kOverlayShader) - 1, NULL,
                                NULL, NULL, "VSMain", "vs_4_0", 0, 0, &vsBlob,
                                &errors);
    if (FAILED(result) || !vsBlob) {
        Log(EE_LEVEL_ERROR, "hud overlay: vertex shader compile failed 0x%08X%s%s",
            (unsigned)result, errors ? ": " : "",
            errors ? (const char*)errors->GetBufferPointer() : "");
        if (errors) errors->Release();
        if (vsBlob) vsBlob->Release();
        return false;
    }
    if (errors) { errors->Release(); errors = NULL; }

    result = D3DCompile(kOverlayShader, sizeof(kOverlayShader) - 1, NULL, NULL,
                        NULL, "PSMain", "ps_4_0", 0, 0, &psBlob, &errors);
    if (FAILED(result) || !psBlob) {
        Log(EE_LEVEL_ERROR, "hud overlay: pixel shader compile failed 0x%08X%s%s",
            (unsigned)result, errors ? ": " : "",
            errors ? (const char*)errors->GetBufferPointer() : "");
        if (errors) errors->Release();
        vsBlob->Release();
        return false;
    }
    if (errors) { errors->Release(); errors = NULL; }

    if (FAILED(device->CreateVertexShader(vsBlob->GetBufferPointer(),
                                          vsBlob->GetBufferSize(), &g_copyVS)) ||
        FAILED(device->CreatePixelShader(psBlob->GetBufferPointer(),
                                         psBlob->GetBufferSize(), &g_copyPS))) {
        Log(EE_LEVEL_ERROR, "hud overlay: shader creation failed");
        vsBlob->Release();
        psBlob->Release();
        return false;
    }
    vsBlob->Release();
    psBlob->Release();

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
    if (FAILED(device->CreateBlendState(&blend, &g_overlayBlend))) {
        Log(EE_LEVEL_ERROR, "hud overlay: blend state creation failed");
        return false;
    }

    D3D10_DEPTH_STENCIL_DESC depth;
    ZeroMemory(&depth, sizeof(depth));
    depth.DepthEnable = FALSE;
    depth.StencilEnable = FALSE;
    if (FAILED(device->CreateDepthStencilState(&depth, &g_overlayDepth))) {
        Log(EE_LEVEL_ERROR, "hud overlay: depth state creation failed");
        return false;
    }

    D3D10_RASTERIZER_DESC raster;
    ZeroMemory(&raster, sizeof(raster));
    raster.FillMode = D3D10_FILL_SOLID;
    raster.CullMode = D3D10_CULL_NONE;
    raster.DepthClipEnable = FALSE;
    if (FAILED(device->CreateRasterizerState(&raster, &g_overlayRaster))) {
        Log(EE_LEVEL_ERROR, "hud overlay: rasterizer state creation failed");
        return false;
    }

    D3D10_SAMPLER_DESC sampler;
    ZeroMemory(&sampler, sizeof(sampler));
    sampler.Filter = D3D10_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D10_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressV = D3D10_TEXTURE_ADDRESS_CLAMP;
    sampler.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D10_COMPARISON_NEVER;
    sampler.MaxLOD = D3D10_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sampler, &g_overlaySampler))) {
        Log(EE_LEVEL_ERROR, "hud overlay: sampler state creation failed");
        return false;
    }

    return true;
}

bool EnsureOverlay(ID3D10Device* device, UINT width, UINT height) {
    if (!device || width == 0 || height == 0) {
        return false;
    }
    if (g_overlayTexture && g_overlayRTV && g_overlaySRV &&
        g_overlayWidth == width && g_overlayHeight == height) {
        return g_overlayReady;
    }

    ReleaseOverlay();
    if (!CreateOverlayShadersAndStates(device)) {
        return false;
    }

    D3D10_TEXTURE2D_DESC texture;
    ZeroMemory(&texture, sizeof(texture));
    texture.Width = width;
    texture.Height = height;
    texture.MipLevels = 1;
    texture.ArraySize = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.SampleDesc.Count = 1;
    texture.Usage = D3D10_USAGE_DEFAULT;
    texture.BindFlags = D3D10_BIND_RENDER_TARGET | D3D10_BIND_SHADER_RESOURCE;

    if (FAILED(device->CreateTexture2D(&texture, NULL, &g_overlayTexture))) {
        Log(EE_LEVEL_ERROR, "hud overlay: texture creation failed (%ux%u)",
            width, height);
        return false;
    }

    D3D10_RENDER_TARGET_VIEW_DESC rtv;
    ZeroMemory(&rtv, sizeof(rtv));
    rtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtv.ViewDimension = D3D10_RTV_DIMENSION_TEXTURE2D;
    if (FAILED(device->CreateRenderTargetView(g_overlayTexture, &rtv,
                                              &g_overlayRTV))) {
        Log(EE_LEVEL_ERROR, "hud overlay: RTV creation failed");
        return false;
    }

    D3D10_SHADER_RESOURCE_VIEW_DESC srv;
    ZeroMemory(&srv, sizeof(srv));
    srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srv.ViewDimension = D3D10_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    if (FAILED(device->CreateShaderResourceView(g_overlayTexture, &srv,
                                                &g_overlaySRV))) {
        Log(EE_LEVEL_ERROR, "hud overlay: SRV creation failed");
        return false;
    }

    const FLOAT clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    device->ClearRenderTargetView(g_overlayRTV, clear);

    g_overlayWidth = width;
    g_overlayHeight = height;
    g_overlayReady = true;
    Log(EE_LEVEL_INFO, "hud overlay: LDR target ready %ux%u", width, height);
    return true;
}

bool EnsureBackbufferRTV(ID3D10Device* device, UINT width, UINT height) {
    if (!device || !g_swapChain || width == 0 || height == 0) {
        return false;
    }
    if (g_backbufferRTV && g_backbufferWidth == width &&
        g_backbufferHeight == height) {
        return true;
    }

    ReleaseBackbuffer();
    ID3D10Texture2D* backbuffer = NULL;
    if (FAILED(g_swapChain->GetBuffer(0, __uuidof(ID3D10Texture2D),
                                      (void**)&backbuffer)) || !backbuffer) {
        Log(EE_LEVEL_ERROR, "hud overlay: could not get swap-chain buffer 0");
        return false;
    }
    const HRESULT result = device->CreateRenderTargetView(backbuffer, NULL,
                                                          &g_backbufferRTV);
    backbuffer->Release();
    if (FAILED(result) || !g_backbufferRTV) {
        Log(EE_LEVEL_ERROR, "hud overlay: backbuffer RTV creation failed");
        return false;
    }

    g_backbufferWidth = width;
    g_backbufferHeight = height;
    return true;
}

void CompositeOverlay(ID3D10Device* device, IDXGISwapChain* swapChain) {
    if (!device || !swapChain || !g_overlayUsed || !g_overlayRTV ||
        !g_overlaySRV) {
        return;
    }

    ID3D10Texture2D* backbuffer = NULL;
    if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D10Texture2D),
                                    (void**)&backbuffer)) || !backbuffer) {
        return;
    }
    ID3D10RenderTargetView* backbufferRTV = NULL;
    if (FAILED(device->CreateRenderTargetView(backbuffer, NULL,
                                              &backbufferRTV)) ||
        !backbufferRTV) {
        backbuffer->Release();
        return;
    }
    backbuffer->Release();

    ID3D10RenderTargetView* savedRTV = NULL;
    ID3D10DepthStencilView* savedDSV = NULL;
    ID3D10VertexShader* savedVS = NULL;
    ID3D10PixelShader* savedPS = NULL;
    ID3D10InputLayout* savedLayout = NULL;
    ID3D10BlendState* savedBlend = NULL;
    ID3D10DepthStencilState* savedDepth = NULL;
    ID3D10RasterizerState* savedRaster = NULL;
    ID3D10SamplerState* savedSampler = NULL;
    ID3D10ShaderResourceView* savedSRV = NULL;
    FLOAT savedBlendFactor[4] = { 1, 1, 1, 1 };
    UINT savedSampleMask = 0xFFFFFFFF;
    UINT savedStencilRef = 0;
    D3D10_PRIMITIVE_TOPOLOGY savedTopology = D3D10_PRIMITIVE_TOPOLOGY_UNDEFINED;
    D3D10_VIEWPORT savedViewport;
    UINT savedViewportCount = 1;
    ZeroMemory(&savedViewport, sizeof(savedViewport));

    device->OMGetRenderTargets(1, &savedRTV, &savedDSV);
    device->VSGetShader(&savedVS);
    device->PSGetShader(&savedPS);
    device->IAGetInputLayout(&savedLayout);
    device->OMGetBlendState(&savedBlend, savedBlendFactor, &savedSampleMask);
    device->OMGetDepthStencilState(&savedDepth, &savedStencilRef);
    device->RSGetState(&savedRaster);
    device->PSGetSamplers(0, 1, &savedSampler);
    device->PSGetShaderResources(0, 1, &savedSRV);
    device->IAGetPrimitiveTopology(&savedTopology);
    device->RSGetViewports(&savedViewportCount, &savedViewport);

    D3D10_VIEWPORT viewport;
    viewport.TopLeftX = 0;
    viewport.TopLeftY = 0;
    viewport.Width = g_overlayWidth;
    viewport.Height = g_overlayHeight;
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;

    g_inOverlayInternalCall = true;
    device->OMSetRenderTargets(1, &backbufferRTV, NULL);
    device->RSSetViewports(1, &viewport);
    device->IASetInputLayout(NULL);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(g_copyVS);
    device->PSSetShader(g_copyPS);
    device->PSSetShaderResources(0, 1, &g_overlaySRV);
    device->PSSetSamplers(0, 1, &g_overlaySampler);
    device->OMSetBlendState(g_overlayBlend, NULL, 0xFFFFFFFF);
    device->OMSetDepthStencilState(g_overlayDepth, 0);
    device->RSSetState(g_overlayRaster);
    device->Draw(3, 0);

    device->OMSetRenderTargets(1, &savedRTV, savedDSV);
    if (savedViewportCount > 0) {
        device->RSSetViewports(savedViewportCount, &savedViewport);
    }
    device->IASetInputLayout(savedLayout);
    device->IASetPrimitiveTopology(savedTopology);
    device->VSSetShader(savedVS);
    device->PSSetShader(savedPS);
    device->PSSetShaderResources(0, 1, &savedSRV);
    device->PSSetSamplers(0, 1, &savedSampler);
    device->OMSetBlendState(savedBlend, savedBlendFactor, savedSampleMask);
    device->OMSetDepthStencilState(savedDepth, savedStencilRef);
    device->RSSetState(savedRaster);
    g_inOverlayInternalCall = false;

    if (savedRTV) savedRTV->Release();
    if (savedDSV) savedDSV->Release();
    if (savedVS) savedVS->Release();
    if (savedPS) savedPS->Release();
    if (savedLayout) savedLayout->Release();
    if (savedBlend) savedBlend->Release();
    if (savedDepth) savedDepth->Release();
    if (savedRaster) savedRaster->Release();
    if (savedSampler) savedSampler->Release();
    if (savedSRV) savedSRV->Release();
    if (backbufferRTV) backbufferRTV->Release();

    const FLOAT clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    device->ClearRenderTargetView(g_overlayRTV, clear);
    g_overlayUsed = false;
}

bool CanvasFlushSane() {
    if (!g_activeFCanvas) {
        return false;
    }
    int n18 = -1;
    int n24 = -1;
    __try {
        n18 = *(const int*)((const unsigned char*)g_activeFCanvas + 0x1C);
        n24 = *(const int*)((const unsigned char*)g_activeFCanvas + 0x28);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (n18 < 0 || n18 > 4096 || n24 < 0 || n24 > 4096) {
        return false;
    }
    return (n18 + n24) > 0;
}

/* The menu UI and the HUD are both FCanvas tile batches. Learn the input
   layout/vertex shader shared by the UI tile flush (LDR target) as a fallback
   pipeline signature. */
void LearnCanvasState(ID3D10Device* device, UINT count) {
    if (g_canvasLearned || g_canvasLearnSamples >= 64 || !device ||
        count > 2048) {
        return;
    }
    ID3D10RenderTargetView* rtv = NULL;
    device->OMGetRenderTargets(1, &rtv, NULL);
    if (!rtv) {
        return;
    }
    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    DescribeRTV(rtv, &width, &height, &format);
    rtv->Release();
    const bool hdr = (format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                      format == DXGI_FORMAT_R32_FLOAT ||
                      format == DXGI_FORMAT_R11G11B10_FLOAT);
    if (hdr) {
        return;
    }

    ID3D10InputLayout* il = NULL;
    ID3D10VertexShader* vs = NULL;
    device->IAGetInputLayout(&il);
    device->VSGetShader(&vs);
    void* ilv = (void*)il;
    void* vsv = (void*)vs;
    if (il) il->Release();
    if (vs) vs->Release();
    if (!ilv) {
        return;
    }

    int i = 0;
    for (; i < g_canvasIlCountCount; ++i) {
        if (g_canvasIlCounts[i].il == ilv) {
            ++g_canvasIlCounts[i].count;
            break;
        }
    }
    if (i == g_canvasIlCountCount && g_canvasIlCountCount < 8) {
        g_canvasIlCounts[i].il = ilv;
        g_canvasIlCounts[i].vs = vsv;
        g_canvasIlCounts[i].count = 1;
        ++g_canvasIlCountCount;
    }
    ++g_canvasLearnSamples;
    if (g_canvasLearnSamples >= 32 && g_canvasIlCountCount > 0) {
        int best = 0;
        for (i = 1; i < g_canvasIlCountCount; ++i) {
            if (g_canvasIlCounts[i].count > g_canvasIlCounts[best].count) {
                best = i;
            }
        }
        g_canvasIl = g_canvasIlCounts[best].il;
        g_canvasVs = g_canvasIlCounts[best].vs;
        g_canvasLearned = true;
        Log(EE_LEVEL_INFO,
            "canvas learn: il=%08X vs=%08X samples=%d hits=%d",
            (unsigned)(uintptr_t)g_canvasIl,
            (unsigned)(uintptr_t)g_canvasVs, g_canvasLearnSamples,
            g_canvasIlCounts[best].count);
    }
}

LONG CALLBACK EeHwBpHandler(PEXCEPTION_POINTERS info) {
    if (!info || !info->ExceptionRecord ||
        info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    CONTEXT* ctx = info->ContextRecord;
    const uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
    const uintptr_t eip = (uintptr_t)ctx->Eip;
    const unsigned rva = (eip >= base && eip < base + 0x2400000)
                             ? (unsigned)(eip - base)
                             : 0;
    if (g_hwBpHits < 64) {
        Log(EE_LEVEL_INFO, "hwbp hit %u eip=%08X rva=%08X dr6=%08X",
            g_hwBpHits, (unsigned)eip, rva, (unsigned)ctx->Dr6);
        char text[384];
        text[0] = 0;
        int used = 0;
        const unsigned* sp = (const unsigned*)(uintptr_t)ctx->Esp;
        for (int i = 0; i < 12 && used < 360; ++i) {
            unsigned v = 0;
            __try {
                v = sp[i];
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                break;
            }
            int w;
            if (v >= base && v < base + 0x2400000) {
                w = _snprintf_s(text + used, sizeof(text) - used, _TRUNCATE,
                                "%s%X", i ? " " : "", (unsigned)(v - base));
            } else {
                w = _snprintf_s(text + used, sizeof(text) - used, _TRUNCATE,
                                "%s----", i ? " " : "");
            }
            if (w <= 0) {
                break;
            }
            used += w;
        }
        Log(EE_LEVEL_INFO, "hwbp stack: %s", text);
        ++g_hwBpHits;
    }
    if (g_hwBpHits >= 48) {
        ctx->Dr0 = 0;
        ctx->Dr7 = 0;
        g_hwBpArmed = false;
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

void ArmFCanvasWatch(void* fcanvas) {
    if (!fcanvas || g_hwBpArmed || g_hwBpHits > 0) {
        return;
    }
    HANDLE thread = GetCurrentThread();
    CONTEXT ctx;
    ZeroMemory(&ctx, sizeof(ctx));
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(thread, &ctx)) {
        Log(EE_LEVEL_WARN, "hwbp: GetThreadContext failed %u", GetLastError());
        return;
    }
    ctx.Dr0 = (DWORD)(uintptr_t)fcanvas + 0x1C;
    ctx.Dr7 = 0x000D0001;
    if (!SetThreadContext(thread, &ctx)) {
        Log(EE_LEVEL_WARN, "hwbp: SetThreadContext failed %u", GetLastError());
        return;
    }
    g_hwBpArmed = true;
    Log(EE_LEVEL_INFO, "hwbp: armed write watch at %08X",
        (unsigned)((uintptr_t)fcanvas + 0x1C));
}

bool ShouldRedirectHud(ID3D10Device* device, ID3D10RenderTargetView** currentRTV,
                       ID3D10DepthStencilView** currentDSV) {
    *currentRTV = NULL;
    *currentDSV = NULL;
    if (!device || !g_overlayReady || !g_overlayRTV) {
        return false;
    }
    if (!g_overlayRedirectEnabled) {
        return false;
    }
    if (!g_canvasLearned || !g_canvasIl) {
        return false;
    }
    ID3D10InputLayout* il = NULL;
    device->IAGetInputLayout(&il);
    const bool match = ((void*)il == g_canvasIl);
    if (il) {
        il->Release();
    }
    if (!match) {
        return false;
    }

    device->OMGetRenderTargets(1, currentRTV, currentDSV);
    if (!*currentRTV) {
        return false;
    }

    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    DescribeRTV(*currentRTV, &width, &height, &format);
    const bool hdr = (format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                      format == DXGI_FORMAT_R32_FLOAT ||
                      format == DXGI_FORMAT_R11G11B10_FLOAT);
    return hdr && width == g_overlayWidth && height == g_overlayHeight;
}

void BeginHudRedirect(ID3D10Device* device,
                      ID3D10DepthStencilState** savedDepth, UINT* savedStencil,
                      D3D10_VIEWPORT* savedViewport, UINT* savedViewportCount) {
    *savedDepth = NULL;
    *savedStencil = 0;
    *savedViewportCount = 1;
    ZeroMemory(savedViewport, sizeof(*savedViewport));

    device->RSGetViewports(savedViewportCount, savedViewport);
    device->OMGetDepthStencilState(savedDepth, savedStencil);
    g_inOverlayInternalCall = true;
    device->OMSetRenderTargets(1, &g_overlayRTV, NULL);

    D3D10_VIEWPORT viewport;
    viewport.TopLeftX = 0;
    viewport.TopLeftY = 0;
    viewport.Width = g_overlayWidth;
    viewport.Height = g_overlayHeight;
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    device->RSSetViewports(1, &viewport);
    device->OMSetDepthStencilState(g_overlayDepth, 0);
    g_inOverlayInternalCall = false;
    g_overlayUsed = true;
}

void EndHudRedirect(ID3D10Device* device, ID3D10RenderTargetView* rtv,
                    ID3D10DepthStencilView* dsv,
                    ID3D10DepthStencilState* savedDepth, UINT savedStencil,
                    const D3D10_VIEWPORT* savedViewport,
                    UINT savedViewportCount) {
    g_inOverlayInternalCall = true;
    device->OMSetRenderTargets(1, &rtv, dsv);
    device->OMSetDepthStencilState(savedDepth, savedStencil);
    if (savedViewportCount > 0) {
        device->RSSetViewports(savedViewportCount, savedViewport);
    }
    g_inOverlayInternalCall = false;
    if (savedDepth) {
        savedDepth->Release();
    }
}

void LogHudProbe(const char* kind, ID3D10Device* device, UINT count) {
    if (!g_hudOverlayActive || g_hudProbeDraws >= 64 || !device) {
        return;
    }
    ID3D10RenderTargetView* rtv = NULL;
    ID3D10DepthStencilView* dsv = NULL;
    device->OMGetRenderTargets(1, &rtv, &dsv);
    UINT rw = 0, rh = 0, dw = 0, dh = 0;
    DXGI_FORMAT rf = DXGI_FORMAT_UNKNOWN, df = DXGI_FORMAT_UNKNOWN;
    if (rtv) DescribeRTV(rtv, &rw, &rh, &rf);
    if (dsv) DescribeDSV(dsv, &dw, &dh, &df);
    const bool hdr = (rf == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                      rf == DXGI_FORMAT_R32_FLOAT ||
                      rf == DXGI_FORMAT_R11G11B10_FLOAT);
    if (hdr && rw == g_overlayWidth && rh == g_overlayHeight) {
        ID3D10PixelShader* ps = NULL;
        ID3D10VertexShader* vs = NULL;
        ID3D10InputLayout* il = NULL;
        device->PSGetShader(&ps);
        device->VSGetShader(&vs);
        device->IAGetInputLayout(&il);
        Log(EE_LEVEL_INFO,
            "hud probe[%u] %s count=%u rt=%ux%u %s ps=%08X vs=%08X il=%08X",
            g_hudProbeDraws, kind, count, rw, rh, FormatName(rf),
            (unsigned)(uintptr_t)ps, (unsigned)(uintptr_t)vs,
            (unsigned)(uintptr_t)il);
        if (ps) ps->Release();
        if (vs) vs->Release();
        if (il) il->Release();
        ++g_hudProbeDraws;
    }
    if (rtv) rtv->Release();
    if (dsv) dsv->Release();
}

void LogCanvasProbe(const char* kind, ID3D10Device* device, UINT count) {
    void* fcanvas = g_probeFCanvas ? g_probeFCanvas : g_activeFCanvas;
    if (!fcanvas || g_canvasProbeLogs >= 400 || !device) {
        return;
    }
    int n18 = -1;
    int n24 = -1;
    __try {
        n18 = *(const int*)((const unsigned char*)fcanvas + 0x1C);
        n24 = *(const int*)((const unsigned char*)fcanvas + 0x28);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    ID3D10RenderTargetView* rtv = NULL;
    device->OMGetRenderTargets(1, &rtv, NULL);
    UINT rw = 0, rh = 0;
    DXGI_FORMAT rf = DXGI_FORMAT_UNKNOWN;
    if (rtv) DescribeRTV(rtv, &rw, &rh, &rf);
    ID3D10PixelShader* ps = NULL;
    ID3D10VertexShader* vs = NULL;
    ID3D10InputLayout* il = NULL;
    device->PSGetShader(&ps);
    device->VSGetShader(&vs);
    device->IAGetInputLayout(&il);
    Log(EE_LEVEL_INFO,
        "canvas probe[%u] %s count=%u n18=%d n24=%d rt=%ux%u %s ps=%08X vs=%08X il=%08X",
        g_canvasProbeLogs, kind, count, n18, n24, rw, rh, FormatName(rf),
        (unsigned)(uintptr_t)ps, (unsigned)(uintptr_t)vs,
        (unsigned)(uintptr_t)il);
    if (ps) ps->Release();
    if (vs) vs->Release();
    if (il) il->Release();
    if (rtv) rtv->Release();
    ++g_canvasProbeLogs;
}

void LogDrawStack(const char* kind, ID3D10Device* device, UINT count) {
    (void)device;   /* part of the hook signature; not needed here */
    void* fcanvas = g_probeFCanvas ? g_probeFCanvas : g_activeFCanvas;
    if (!fcanvas || count > 512) {
        return;
    }
    if (!g_captureStackResolved) {
        g_captureStackResolved = true;
        HMODULE ntdll = GetModuleHandleA("ntdll.dll");
        HMODULE k32 = GetModuleHandleA("kernel32.dll");
        void* rtl = ntdll ? GetProcAddress(ntdll, "RtlCaptureStackBackTrace")
                          : NULL;
        void* cap = k32 ? GetProcAddress(k32, "CaptureStackBackTrace") : NULL;
        g_captureStack = (CaptureStackBackTraceFn)(rtl ? rtl : cap);
        if (!g_captureStackWarned) {
            g_captureStackWarned = true;
            Log(EE_LEVEL_INFO, "draw stack: capture rtl=%p cap=%p",
                rtl, cap);
        }
    }
    if (!g_captureStack) {
        return;
    }

    void* frames[20];
    ZeroMemory(frames, sizeof(frames));
    const unsigned short n = g_captureStack(0, 20, frames, NULL);
    static bool loggedFirstCapture = false;
    if (!loggedFirstCapture) {
        loggedFirstCapture = true;
        Log(EE_LEVEL_INFO, "draw stack: first capture n=%u", (unsigned)n);
    }
    if (n < 2) {
        return;
    }
    const uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
    unsigned sig = 2166136261u;
    for (unsigned i = 0; i < n; ++i) {
        const uintptr_t f = (uintptr_t)frames[i];
        const unsigned v = (f >= base && f < base + 0x2400000)
                               ? (unsigned)(f - base)
                               : 0xFFFFFFFFu;
        sig = (sig ^ v) * 16777619u;
    }
    for (int i = 0; i < g_stackSignatureCount; ++i) {
        if (g_stackSignatures[i] == sig) {
            return;
        }
    }
    if (g_stackSignatureCount >= 24) {
        return;
    }
    g_stackSignatures[g_stackSignatureCount++] = sig;

    char text[512];
    text[0] = 0;
    int used = 0;
    for (unsigned i = 0; i < n && used < 480; ++i) {
        const uintptr_t f = (uintptr_t)frames[i];
        const char* sep = i ? " " : "";
        int w;
        if (f >= base && f < base + 0x2400000) {
            w = _snprintf_s(text + used, sizeof(text) - used, _TRUNCATE, "%s%X",
                            sep, (unsigned)(f - base));
        } else {
            w = _snprintf_s(text + used, sizeof(text) - used, _TRUNCATE, "%s----",
                            sep);
        }
        if (w <= 0) {
            break;
        }
        used += w;
    }
    Log(EE_LEVEL_INFO, "draw stack[%d] %s count=%u: %s",
        g_stackSignatureCount - 1, kind, count, text);
}

void LogDrawTarget(const char* kind, ID3D10Device* device, UINT count) {
    if (!device) {
        return;
    }

    ID3D10RenderTargetView* rtv = NULL;
    ID3D10DepthStencilView* dsv = NULL;
    device->OMGetRenderTargets(1, &rtv, &dsv);

    UINT rw = 0;
    UINT rh = 0;
    UINT dw = 0;
    UINT dh = 0;
    DXGI_FORMAT rf = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT df = DXGI_FORMAT_UNKNOWN;
    if (rtv) {
        DescribeRTV(rtv, &rw, &rh, &rf);
    }
    if (dsv) {
        DescribeDSV(dsv, &dw, &dh, &df);
    }

    if (rf == DXGI_FORMAT_R16G16B16A16_FLOAT ||
        rf == DXGI_FORMAT_R32_FLOAT ||
        rf == DXGI_FORMAT_R11G11B10_FLOAT) {
        ++g_smallHdr;
    } else {
        ++g_smallLdr;
    }

    if (g_smallDrawLogs < 300) {
        ++g_smallDrawLogs;
        ID3D10PixelShader* ps = NULL;
        ID3D10VertexShader* vs = NULL;
        ID3D10InputLayout* il = NULL;
        device->PSGetShader(&ps);
        device->VSGetShader(&vs);
        device->IAGetInputLayout(&il);
        Log(EE_LEVEL_INFO, "small %s count=%u rt0=%ux%u %s dsv=%ux%u %s "
            "ps=%08X vs=%08X il=%08X tid=%u",
            kind, count, rw, rh, FormatName(rf), dw, dh, FormatName(df),
            (unsigned)(uintptr_t)ps, (unsigned)(uintptr_t)vs,
            (unsigned)(uintptr_t)il, (unsigned)GetCurrentThreadId());
        if (ps) ps->Release();
        if (vs) vs->Release();
        if (il) il->Release();
    }

    if (rtv) {
        rtv->Release();
    }
    if (dsv) {
        dsv->Release();
    }
}

void LogSummary(ID3D10Device* device) {
    if (g_swapChain) {
        DXGI_SWAP_CHAIN_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        if (SUCCEEDED(g_swapChain->GetDesc(&desc))) {
            Log(EE_LEVEL_INFO,
                "    swap chain %ux%u %s, count=%u, windowed=%u, swapEffect=%s, samples=%u/%u",
                desc.BufferDesc.Width, desc.BufferDesc.Height,
                FormatName(desc.BufferDesc.Format), desc.BufferCount,
                desc.Windowed, SwapEffectName(desc.SwapEffect),
                desc.SampleDesc.Count, desc.SampleDesc.Quality);
        }
    }

    if (device) {
        D3D10_VIEWPORT viewport;
        UINT viewportCount = 1;
        ZeroMemory(&viewport, sizeof(viewport));
        device->RSGetViewports(&viewportCount, &viewport);
        if (viewportCount > 0) {
            Log(EE_LEVEL_INFO, "    viewport %ux%u at (%d,%d)",
                viewport.Width, viewport.Height, viewport.TopLeftX,
                viewport.TopLeftY);
        }

        ID3D10RenderTargetView* rtv = NULL;
        ID3D10DepthStencilView* dsv = NULL;
        device->OMGetRenderTargets(1, &rtv, &dsv);
        LogRenderTarget(rtv);
        LogView("    depth@present", dsv);
        if (rtv) {
            rtv->Release();
        }
        if (dsv) {
            dsv->Release();
        }
    }

    Log(EE_LEVEL_INFO, "    depth binds since start: %llu", g_depthBinds);
    Log(EE_LEVEL_INFO, "    clears/draws since start: rtv %llu, dsv %llu, draw %llu, indexed %llu",
        g_rtvClears, g_dsvClears, g_draws, g_drawIndexedCalls);
    Log(EE_LEVEL_INFO, "    small draws since start: hdr %llu, ldr %llu",
        g_smallHdr, g_smallLdr);
    if (g_haveLastClearRTV) {
        Log(EE_LEVEL_INFO, "    last cleared rt: %ux%u %s",
            g_lastClearRTVWidth, g_lastClearRTVHeight,
            FormatName(g_lastClearRTVFormat));
    }
    if (g_haveLastClearDSV) {
        Log(EE_LEVEL_INFO, "    last cleared depth: %ux%u %s",
            g_lastClearDSVWidth, g_lastClearDSVHeight,
            FormatName(g_lastClearDSVFormat));
    }

    int listed = 0;
    for (int i = 0; i < g_viewCount; ++i) {
        if (g_views[i].binds == 0 && g_views[i].clears == 0) {
            continue;
        }
        Log(EE_LEVEL_INFO, "    depth used: %p %ux%u %s, binds=%llu, clears=%llu",
            (void*)g_views[i].view, g_views[i].width, g_views[i].height,
            FormatName(g_views[i].format), g_views[i].binds, g_views[i].clears);
        if (++listed >= 20) {
            Log(EE_LEVEL_INFO, "    (further depth views omitted)");
            break;
        }
    }
    if (listed == 0) {
        Log(EE_LEVEL_INFO, "    depth used: none");
    }
}

void MaybeLogSummary() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (g_lastSummary.QuadPart != 0 &&
        MillisecondsSince(g_lastSummary, now) < 10000.0) {
        return;
    }
    g_lastSummary = now;

    /* The game creates more than one D3D10 device (adapter checks, shader
       compilation, the renderer). The device that matters is the one the swap
       chain presents with, so ask the swap chain rather than using the last
       device we happened to see created. */
    ID3D10Device* device = NULL;
    if (g_swapChain) {
        g_swapChain->GetDevice(__uuidof(ID3D10Device), (void**)&device);
    }
    LogSummary(device);
    if (device) {
        device->Release();
    }
}

/* ---- detours -------------------------------------------------------------- */
void STDMETHODCALLTYPE OMSetRenderTargetsDetour(
    ID3D10Device* device, UINT numViews,
    ID3D10RenderTargetView* const* renderTargets,
    ID3D10DepthStencilView* depthStencil) {
    DeviceEntry* entry = FindDeviceEntry(device);
    if (entry && entry->omSetRenderTargets) {
        entry->omSetRenderTargets(device, numViews, renderTargets, depthStencil);
    } else {
        Log(EE_LEVEL_ERROR, "OMSetRenderTargets: no entry for device %p", (void*)device);
        return;
    }

    if (g_inOverlayInternalCall) {
        return;
    }

    if (numViews > 0 && renderTargets && renderTargets[0]) {
        if (renderTargets[0] != g_lastOMRTV) {
            if (g_omRTVLogs < 120) {
                UINT width = 0;
                UINT height = 0;
                DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
                DescribeRTV(renderTargets[0], &width, &height, &format);
                Log(EE_LEVEL_INFO, "om rt0: %p %ux%u %s",
                    (void*)renderTargets[0], width, height, FormatName(format));
                ++g_omRTVLogs;
            }
            g_lastOMRTV = renderTargets[0];
        }
    } else if (g_lastOMRTV) {
        Log(EE_LEVEL_INFO, "om rt0: none");
        g_lastOMRTV = NULL;
    }

    if (g_hudOverlayActive) {
        bool hdr = false;
        if (numViews > 0 && renderTargets && renderTargets[0]) {
            UINT width = 0;
            UINT height = 0;
            DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
            DescribeRTV(renderTargets[0], &width, &height, &format);
            hdr = (format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                   format == DXGI_FORMAT_R32_FLOAT ||
                   format == DXGI_FORMAT_R11G11B10_FLOAT);
        }
        if (!hdr) {
            if (g_hudProbeDraws > 0) {
                Log(EE_LEVEL_INFO, "hud probe: window end after %u draws",
                    g_hudProbeDraws);
            }
            g_hudOverlayActive = false;
        }
    }

    if (depthStencil) {
        ++g_depthBinds;
        TrackView(depthStencil);
        for (int i = 0; i < g_viewCount; ++i) {
            if (g_views[i].view == depthStencil) {
                ++g_views[i].binds;
                break;
            }
        }
        if (depthStencil != g_boundDepth) {
            if (g_depthBindLogs < 40) {
                LogView("depth bind", depthStencil);
                ++g_depthBindLogs;
            }
            g_boundDepth = depthStencil;
        }
    } else if (g_boundDepth != NULL) {
        if (g_depthBindLogs < 40) {
            Log(EE_LEVEL_INFO, "depth unbind");
            ++g_depthBindLogs;
        }
        g_boundDepth = NULL;
    }
}

void STDMETHODCALLTYPE DrawDetour(ID3D10Device* device, UINT vertexCount,
                                   UINT startVertex) {
    DeviceEntry* entry = FindDeviceEntry(device);
    if (!entry || !entry->draw) {
        Log(EE_LEVEL_ERROR, "Draw: no entry for device %p", (void*)device);
        return;
    }
    ++g_draws;

    static bool loggedDrawThread = false;
    if (!loggedDrawThread) {
        loggedDrawThread = true;
        Log(EE_LEVEL_INFO, "draw thread id %u", (unsigned)GetCurrentThreadId());
    }

    if (g_inOverlayInternalCall) {
        entry->draw(device, vertexCount, startVertex);
        return;
    }

    LogHudProbe("draw", device, vertexCount);
    LogCanvasProbe("draw", device, vertexCount);
    LogDrawStack("draw", device, vertexCount);
    LearnCanvasState(device, vertexCount);

    ID3D10RenderTargetView* currentRTV = NULL;
    ID3D10DepthStencilView* currentDSV = NULL;
    const bool redirect = ShouldRedirectHud(device, &currentRTV, &currentDSV);
    if (redirect) {
        ID3D10DepthStencilState* savedDepth = NULL;
        UINT savedStencil = 0;
        D3D10_VIEWPORT savedViewport;
        UINT savedViewportCount = 1;
        BeginHudRedirect(device, &savedDepth, &savedStencil, &savedViewport,
                         &savedViewportCount);
        entry->draw(device, vertexCount, startVertex);
        EndHudRedirect(device, currentRTV, currentDSV, savedDepth, savedStencil,
                       &savedViewport, savedViewportCount);
        if (g_hudRedirectLogs < 20) {
            Log(EE_LEVEL_INFO, "hud redirect: draw count=%u", vertexCount);
            ++g_hudRedirectLogs;
        }
    } else {
        entry->draw(device, vertexCount, startVertex);
    }
    if (currentRTV) currentRTV->Release();
    if (currentDSV) currentDSV->Release();

    if (vertexCount <= 8) {
        LogDrawTarget("draw", device, vertexCount);
    }
}

void STDMETHODCALLTYPE DrawIndexedDetour(ID3D10Device* device, UINT indexCount,
                                          UINT startIndex, INT baseVertex) {
    DeviceEntry* entry = FindDeviceEntry(device);
    if (!entry || !entry->drawIndexed) {
        Log(EE_LEVEL_ERROR, "DrawIndexed: no entry for device %p", (void*)device);
        return;
    }
    ++g_drawIndexedCalls;

    if (g_inOverlayInternalCall) {
        entry->drawIndexed(device, indexCount, startIndex, baseVertex);
        return;
    }

    LogHudProbe("indexed", device, indexCount);
    LogCanvasProbe("indexed", device, indexCount);
    LogDrawStack("indexed", device, indexCount);
    LearnCanvasState(device, indexCount);

    ID3D10RenderTargetView* currentRTV = NULL;
    ID3D10DepthStencilView* currentDSV = NULL;
    const bool redirect = ShouldRedirectHud(device, &currentRTV, &currentDSV);
    if (redirect) {
        ID3D10DepthStencilState* savedDepth = NULL;
        UINT savedStencil = 0;
        D3D10_VIEWPORT savedViewport;
        UINT savedViewportCount = 1;
        BeginHudRedirect(device, &savedDepth, &savedStencil, &savedViewport,
                         &savedViewportCount);
        entry->drawIndexed(device, indexCount, startIndex, baseVertex);
        EndHudRedirect(device, currentRTV, currentDSV, savedDepth, savedStencil,
                       &savedViewport, savedViewportCount);
        if (g_hudRedirectLogs < 20) {
            Log(EE_LEVEL_INFO, "hud redirect: indexed count=%u", indexCount);
            ++g_hudRedirectLogs;
        }
    } else {
        entry->drawIndexed(device, indexCount, startIndex, baseVertex);
    }
    if (currentRTV) currentRTV->Release();
    if (currentDSV) currentDSV->Release();

    if (indexCount <= 12) {
        LogDrawTarget("indexed", device, indexCount);
    }
}

void STDMETHODCALLTYPE ClearRenderTargetViewDetour(
    ID3D10Device* device, ID3D10RenderTargetView* view,
    const FLOAT color[4]) {
    DeviceEntry* entry = FindDeviceEntry(device);
    if (!entry || !entry->clearRenderTargetView) {
        Log(EE_LEVEL_ERROR, "ClearRenderTargetView: no entry for device %p",
            (void*)device);
        return;
    }
    entry->clearRenderTargetView(device, view, color);
    if (g_inOverlayInternalCall) {
        return;
    }
    if (!view) {
        return;
    }

    ++g_rtvClears;
    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    DescribeRTV(view, &width, &height, &format);
    g_lastClearRTVWidth = width;
    g_lastClearRTVHeight = height;
    g_lastClearRTVFormat = format;
    g_haveLastClearRTV = true;

    if (g_clearLogs < 40) {
        Log(EE_LEVEL_INFO, "clear rt: %p %ux%u %s", (void*)view, width, height,
            FormatName(format));
        ++g_clearLogs;
    }
}

void STDMETHODCALLTYPE ClearDepthStencilViewDetour(
    ID3D10Device* device, ID3D10DepthStencilView* view, UINT flags,
    FLOAT depth, UINT8 stencil) {
    DeviceEntry* entry = FindDeviceEntry(device);
    if (!entry || !entry->clearDepthStencilView) {
        Log(EE_LEVEL_ERROR, "ClearDepthStencilView: no entry for device %p",
            (void*)device);
        return;
    }
    entry->clearDepthStencilView(device, view, flags, depth, stencil);
    if (g_inOverlayInternalCall) {
        return;
    }
    if (!view) {
        return;
    }

    ++g_dsvClears;
    TrackView(view);
    for (int i = 0; i < g_viewCount; ++i) {
        if (g_views[i].view == view) {
            ++g_views[i].clears;
            break;
        }
    }

    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    DescribeDSV(view, &width, &height, &format);
    g_lastClearDSVWidth = width;
    g_lastClearDSVHeight = height;
    g_lastClearDSVFormat = format;
    g_haveLastClearDSV = true;

    if (g_clearLogs < 40) {
        Log(EE_LEVEL_INFO, "clear depth: %p %ux%u %s flags=0x%X",
            (void*)view, width, height, FormatName(format), flags);
        ++g_clearLogs;
    }
}

HRESULT STDMETHODCALLTYPE CreateDepthStencilViewDetour(
    ID3D10Device* device, ID3D10Resource* resource,
    const D3D10_DEPTH_STENCIL_VIEW_DESC* desc,
    ID3D10DepthStencilView** view) {
    const HRESULT result =
        g_realCreateDepthStencilView(device, resource, desc, view);
    if (SUCCEEDED(result) && view && *view) {
        TrackView(*view);
        D3D10_DEPTH_STENCIL_VIEW_DESC viewDesc;
        ZeroMemory(&viewDesc, sizeof(viewDesc));
        (*view)->GetDesc(&viewDesc);

        UINT width = 0;
        UINT height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        DescribeResource(resource, &width, &height, &format);

        Log(EE_LEVEL_INFO, "depth-stencil view created: %p %ux%u %s (view %s)",
            (void*)*view, width, height, FormatName(format),
            FormatName(viewDesc.Format));
    }
    return result;
}

HRESULT STDMETHODCALLTYPE PresentDetour(IDXGISwapChain* swapChain, UINT syncInterval,
                                         UINT flags) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    if (g_frames.firstPresent.QuadPart == 0) {
        g_frames.firstPresent = now;
        g_frames.windowStart = now;
        ResetFrameWindow();
        Log(EE_LEVEL_INFO, "first D3D10 Present arrived");
    }

    if (g_frames.lastPresent.QuadPart != 0) {
        const double interval = MillisecondsSince(g_frames.lastPresent, now);
        if (interval < g_frames.minimumMs) g_frames.minimumMs = interval;
        if (interval > g_frames.maximumMs) g_frames.maximumMs = interval;
        g_frames.totalMs += interval;
    }
    g_frames.lastPresent = now;
    ++g_frames.framesThisWindow;
    ++g_frames.framesTotal;

    const double windowMs = MillisecondsSince(g_frames.windowStart, now);
    if (g_frames.framesThisWindow >= 600 || windowMs >= 10000.0) {
        const unsigned long long frames = g_frames.framesThisWindow;
        const double seconds = windowMs / 1000.0;
        if (frames > 1) {
            Log(EE_LEVEL_INFO,
                "d3d10 frames: %llu in %.2fs = %.1f fps | interval avg %.2f ms, min %.2f, max %.2f",
                frames, seconds, (double)frames / seconds,
                g_frames.totalMs / (double)(frames - 1),
                g_frames.minimumMs, g_frames.maximumMs);
        } else {
            Log(EE_LEVEL_INFO, "d3d10 frames: %llu in %.2fs", frames, seconds);
        }
        ResetFrameWindow();
        g_frames.windowStart = now;
    }

    MaybeLogSummary();

    if (g_swapChain) {
        ID3D10Device* device = NULL;
        if (SUCCEEDED(g_swapChain->GetDevice(__uuidof(ID3D10Device),
                                             (void**)&device)) && device) {
            DXGI_SWAP_CHAIN_DESC desc;
            ZeroMemory(&desc, sizeof(desc));
            if (SUCCEEDED(g_swapChain->GetDesc(&desc))) {
                EnsureOverlay(device, desc.BufferDesc.Width,
                              desc.BufferDesc.Height);
                CompositeOverlay(device, swapChain);
            }
            device->Release();
        }
    }
    g_hudOverlayActive = false;
    g_activeFCanvas = NULL;
    g_probeFCanvas = NULL;

    return g_realPresent(swapChain, syncInterval, flags);
}

HRESULT STDMETHODCALLTYPE CreateSwapChainDetour(IDXGIFactory* factory,
                                                 IUnknown* device,
                                                 DXGI_SWAP_CHAIN_DESC* desc,
                                                 IDXGISwapChain** swapChain) {
    const HRESULT result =
        g_realCreateSwapChain(factory, device, desc, swapChain);

    Log(EE_LEVEL_INFO, "--- CreateSwapChain ---");
    if (desc) {
        Log(EE_LEVEL_INFO, "request: %ux%u %s, count=%u, windowed=%u, swapEffect=%s, samples=%u/%u",
            desc->BufferDesc.Width, desc->BufferDesc.Height,
            FormatName(desc->BufferDesc.Format), desc->BufferCount,
            desc->Windowed, SwapEffectName(desc->SwapEffect),
            desc->SampleDesc.Count, desc->SampleDesc.Quality);
    }
    Log(EE_LEVEL_INFO, "CreateSwapChain -> 0x%08X, swap chain %p", (unsigned)result,
        swapChain ? (void*)*swapChain : NULL);

    if (SUCCEEDED(result) && swapChain && *swapChain) {
        g_swapChain = *swapChain;
        void** vtable = *(void***)*swapChain;
        if (vtable[kVtablePresent] != (void*)&PresentDetour) {
            g_realPresent = (PresentFn)hook::PatchVtable(
                vtable, kVtablePresent, (void*)&PresentDetour);
            Log(EE_LEVEL_INFO, "swap chain: Present hooked (real %p)",
                (void*)g_realPresent);
        }
        if (g_device && desc) {
            EnsureOverlay(g_device, desc->BufferDesc.Width,
                          desc->BufferDesc.Height);
        }
    }
    return result;
}

void HookDevice(ID3D10Device* device) {
    if (!device) {
        return;
    }
    g_device = device;
    DeviceEntry* entry = AddDeviceEntry(device);
    if (!entry) {
        Log(EE_LEVEL_WARN, "device: hook table is full; device left unhooked");
        return;
    }
    void** vtable = *(void***)device;

    LogPrologue("OMSetRenderTargets", vtable[kVtableOMSetRenderTargets]);
    LogPrologue("Draw", vtable[kVtableDraw]);
    LogPrologue("DrawIndexed", vtable[kVtableDrawIndexed]);
    LogPrologue("ClearRenderTargetView", vtable[kVtableClearRenderTargetView]);
    LogPrologue("ClearDepthStencilView", vtable[kVtableClearDepthStencilView]);
    LogPrologue("CreateDepthStencilView", vtable[kVtableCreateDepthStencilView]);

    /* The hot functions are hooked at the real function address, not in the
       vtable: the game keeps calling through cached pointers, and those still
       point at the original code. The trampoline is stored per device because
       the renderer's device uses different function addresses from the
       shader-compiler devices. */
    entry->omSetRenderTargets = (OMSetRenderTargetsFn)InstallInlineHook(
        vtable[kVtableOMSetRenderTargets], (void*)&OMSetRenderTargetsDetour,
        "OMSetRenderTargets");
    if (!entry->omSetRenderTargets) {
        entry->omSetRenderTargets = (OMSetRenderTargetsFn)hook::PatchVtable(
            vtable, kVtableOMSetRenderTargets, (void*)&OMSetRenderTargetsDetour);
    }

    entry->draw = (DrawFn)InstallInlineHook(
        vtable[kVtableDraw], (void*)&DrawDetour, "Draw");
    if (!entry->draw) {
        entry->draw = (DrawFn)hook::PatchVtable(
            vtable, kVtableDraw, (void*)&DrawDetour);
    }

    entry->drawIndexed = (DrawIndexedFn)InstallInlineHook(
        vtable[kVtableDrawIndexed], (void*)&DrawIndexedDetour, "DrawIndexed");
    if (!entry->drawIndexed) {
        entry->drawIndexed = (DrawIndexedFn)hook::PatchVtable(
            vtable, kVtableDrawIndexed, (void*)&DrawIndexedDetour);
    }

    entry->clearRenderTargetView = (ClearRenderTargetViewFn)InstallInlineHook(
        vtable[kVtableClearRenderTargetView],
        (void*)&ClearRenderTargetViewDetour, "ClearRenderTargetView");
    if (!entry->clearRenderTargetView) {
        entry->clearRenderTargetView = (ClearRenderTargetViewFn)hook::PatchVtable(
            vtable, kVtableClearRenderTargetView,
            (void*)&ClearRenderTargetViewDetour);
    }

    entry->clearDepthStencilView = (ClearDepthStencilViewFn)InstallInlineHook(
        vtable[kVtableClearDepthStencilView],
        (void*)&ClearDepthStencilViewDetour, "ClearDepthStencilView");
    if (!entry->clearDepthStencilView) {
        entry->clearDepthStencilView = (ClearDepthStencilViewFn)hook::PatchVtable(
            vtable, kVtableClearDepthStencilView,
            (void*)&ClearDepthStencilViewDetour);
    }

    /* This one is not on the per-frame path, so the vtable hook is enough. */
    if (vtable[kVtableCreateDepthStencilView] !=
        (void*)&CreateDepthStencilViewDetour) {
        g_realCreateDepthStencilView = (CreateDepthStencilViewFn)hook::PatchVtable(
            vtable, kVtableCreateDepthStencilView,
            (void*)&CreateDepthStencilViewDetour);
        Log(EE_LEVEL_INFO, "device: CreateDepthStencilView hooked (real %p)",
            (void*)g_realCreateDepthStencilView);
    }

    Log(EE_LEVEL_INFO,
        "device: hooks ready (omSet=%p draw=%p indexed=%p clearRtv=%p clearDsv=%p)",
        (void*)entry->omSetRenderTargets, (void*)entry->draw,
        (void*)entry->drawIndexed, (void*)entry->clearRenderTargetView,
        (void*)entry->clearDepthStencilView);
}

void HookFactory(IDXGIFactory* factory) {
    if (!factory) {
        return;
    }
    void** vtable = *(void***)factory;
    if (vtable[kVtableCreateSwapChain] != (void*)&CreateSwapChainDetour) {
        g_realCreateSwapChain = (CreateSwapChainFn)hook::PatchVtable(
            vtable, kVtableCreateSwapChain, (void*)&CreateSwapChainDetour);
        Log(EE_LEVEL_INFO, "factory: CreateSwapChain hooked (real %p)",
            (void*)g_realCreateSwapChain);
    }
}

HRESULT WINAPI CreateDXGIFactoryDetour(REFIID riid, void** factory) {
    const HRESULT result = g_realCreateFactory(riid, factory);
    if (!g_reportedFactory) {
        g_reportedFactory = true;
        Log(EE_LEVEL_INFO, "=== CreateDXGIFactory ===");
        Log(EE_LEVEL_INFO, "CreateDXGIFactory -> 0x%08X, factory %p",
            (unsigned)result, factory ? *factory : NULL);
    }
    if (SUCCEEDED(result) && factory && *factory) {
        HookFactory((IDXGIFactory*)*factory);
    }
    return result;
}

HRESULT WINAPI D3D10CreateDeviceDetour(IDXGIAdapter* adapter,
                                       D3D10_DRIVER_TYPE driverType,
                                       HMODULE software, UINT flags,
                                       UINT sdkVersion,
                                       ID3D10Device** device) {
    Log(EE_LEVEL_INFO, "=== D3D10CreateDevice ===");
    Log(EE_LEVEL_INFO, "request: driver=%s, flags=0x%08X, sdk=0x%X",
        DriverTypeName(driverType), flags, sdkVersion);

    if (adapter && !g_reportedAdapter) {
        g_reportedAdapter = true;
        DXGI_ADAPTER_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        if (SUCCEEDED(adapter->GetDesc(&desc))) {
            Log(EE_LEVEL_INFO, "adapter: %ls (vendor %04X, device %04X)",
                desc.Description, desc.VendorId, desc.DeviceId);
        }
    }

    const HRESULT result = g_realCreateDevice(adapter, driverType, software,
                                              flags, sdkVersion, device);
    Log(EE_LEVEL_INFO, "D3D10CreateDevice -> 0x%08X, device %p",
        (unsigned)result, device ? (void*)*device : NULL);

    if (SUCCEEDED(result) && device && *device) {
        HookDevice(*device);
    }
    return result;
}

} // namespace

/* Called by hudscale when the engine draws a Canvas/HUD tile. The next draws on
   the HDR scene target are redirected into the LDR overlay and composited after
   tonemap. This export is optional; a build without the overlay simply ignores
   it. */
extern "C" __declspec(dllexport) void __cdecl EED3D10MarkHud(float width,
                                                             float height) {
    const float limitWidth = (float)g_overlayWidth * 0.9f;
    const float limitHeight = (float)g_overlayHeight * 0.9f;
    g_hudOverlayActive = g_overlayReady && width > 0.0f && height > 0.0f &&
                         width < limitWidth && height < limitHeight;
    if (g_hudOverlayActive) {
        g_hudProbeDraws = 0;
    }
}

/* Called by hudscale with the UCanvas of the tile being queued. UCanvas+0x68 is
   the FCanvas; its item count is a draw-level bracket for the canvas flush. */
extern "C" __declspec(dllexport) void __cdecl EED3D10SetActiveCanvas(void* canvas) {
    g_activeCanvas = canvas;
    g_activeFCanvas = NULL;
    if (canvas) {
        __try {
            g_activeFCanvas = *(void**)((unsigned char*)canvas + 0x68);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_activeFCanvas = NULL;
        }
    }
    ArmFCanvasWatch(g_activeFCanvas);
}

/* The UI tile path passes the FCanvas pointer directly (diagnostic only). */
extern "C" __declspec(dllexport) void __cdecl EED3D10SetActiveFCanvas(void* fcanvas) {
    g_probeFCanvas = fcanvas;
    static bool logged = false;
    if (!logged) {
        logged = true;
        Log(EE_LEVEL_INFO, "d3d10diag: SetActiveFCanvas %08X",
            (unsigned)(uintptr_t)fcanvas);
    }
}

extern "C" __declspec(dllexport) int __cdecl EEPluginInitialize(const EELoaderApi* api) {
    if (!api || api->version < EE_LOADER_API_VERSION) {
        return 0;
    }
    g_api = api;

    QueryPerformanceFrequency(&g_frames.frequency);
    ResetFrameWindow();

    const uintptr_t mainModule = (uintptr_t)GetModuleHandleA(NULL);

    void* real = hook::PatchDelayIat(mainModule, "d3d10.dll", "D3D10CreateDevice",
                                     (void*)&D3D10CreateDeviceDetour);
    if (real) {
        g_realCreateDevice = (D3D10CreateDeviceFn)real;
        Log(EE_LEVEL_INFO, "d3d10diag: D3D10CreateDevice hooked (real %p)", real);
    } else {
        Log(EE_LEVEL_WARN, "d3d10diag: D3D10CreateDevice delay import not found");
    }

    real = hook::PatchDelayIat(mainModule, "dxgi.dll", "CreateDXGIFactory",
                               (void*)&CreateDXGIFactoryDetour);
    if (real) {
        g_realCreateFactory = (CreateDXGIFactoryFn)real;
        Log(EE_LEVEL_INFO, "d3d10diag: CreateDXGIFactory hooked (real %p)", real);
    } else {
        Log(EE_LEVEL_WARN, "d3d10diag: CreateDXGIFactory delay import not found");
    }

    if (!g_hwBpInstalled) {
        g_hwBpInstalled = true;
        AddVectoredExceptionHandler(1, EeHwBpHandler);
        Log(EE_LEVEL_INFO, "d3d10diag: hardware breakpoint handler installed");
    }

    return 1;
}
