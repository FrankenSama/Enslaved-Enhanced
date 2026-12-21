/* ---- D3D10 shader creation hooks -------------------------------------------
   The native D3D10 renderer creates its shaders through
   ID3D10Device::CreateVertexShader / CreateGeometryShader / CreatePixelShader
   with precompiled SM4 DXBC containers (cooked SM4 shader cache). Hooking the
   device vtable slots lets the D3D10 visual stack replace selected shaders
   with precompiled SM4 blobs shipped in
   EnslavedEnhanced\shaderinject10\<kind>\<hash>.bin, exactly like the D3D9
   layer replaces SM3 token streams from EnslavedEnhanced\shaderinject.
   Nothing is compiled at runtime: the blobs are fxc output.

   Every unique shader is logged once with its FNV-1a hash of the original
   bytecode and its creation size. Setting EE_SM4_DUMP to a folder path dumps
   the original DXBC containers there for offline analysis (a development aid;
   it writes nothing unless the environment variable is set). */

unsigned HashD3D10Shader(const void* data, SIZE_T length) {
    const unsigned char* bytes = (const unsigned char*)data;
    unsigned hash = 2166136261u;
    for (SIZE_T i = 0; i < length; ++i) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

bool ReadD3D10ShaderReplacementFile(const char* path,
                                    std::vector<char>* out) {
    out->clear();
    if (!ReadWholeFile(path, *out)) {
        return false;
    }
    if (out->size() < 16 || (out->size() & 3) != 0 ||
        memcmp(out->data(), "DXBC", 4) != 0) {
        out->clear();
        return false;
    }
    return true;
}

bool FindD3D10ShaderReplacement(const char* kind, unsigned hash,
                                std::vector<char>* out) {
    out->clear();
    static char dir[MAX_PATH] = { 0 };
    static bool dirReady = false;
    if (!dirReady) {
        dirReady = true;
        char modulePath[MAX_PATH] = { 0 };
        if (GetModuleFileNameA(NULL, modulePath, MAX_PATH)) {
            char* slash = strrchr(modulePath, '\\');
            if (slash) {
                *slash = '\0';
                sprintf_s(dir, sizeof(dir),
                          "%s\\EnslavedEnhanced\\shaderinject10", modulePath);
            }
        }
    }
    if (!dir[0]) {
        return false;
    }
    char path[MAX_PATH];
    sprintf_s(path, sizeof(path), "%s\\%s\\%08X.bin", dir, kind, hash);
    return ReadD3D10ShaderReplacementFile(path, out);
}

bool D3D10ShaderContains(const void* bytecode, SIZE_T length,
                         const char* needle) {
    if (!bytecode || !length || !needle) {
        return false;
    }
    const size_t needleLen = strlen(needle);
    if (needleLen == 0 || needleLen > length) {
        return false;
    }
    const char* bytes = (const char*)bytecode;
    for (SIZE_T i = 0; i + needleLen <= length; ++i) {
        if (bytes[i] == needle[0] &&
            memcmp(bytes + i, needle, needleLen) == 0) {
            return true;
        }
    }
    return false;
}

/* The uber post-process shader only exists in a handful of permutations
   (USING_DOF x LENS_GHOSTING). If the engine creates a permutation whose
   original bytecode hash does not match a shipped blob, identify it by its
   constant-buffer member names and use the matching precompiled variant. */
bool FindD3D10ShaderFamilyReplacement(const char* kind, const void* bytecode,
                                      SIZE_T length, std::vector<char>* out,
                                      const char** familyName) {
    out->clear();
    if (!kind || kind[0] != 'p' || !bytecode || !length) {
        return false;
    }
    static char dir[MAX_PATH] = { 0 };
    static bool dirReady = false;
    if (!dirReady) {
        dirReady = true;
        char modulePath[MAX_PATH] = { 0 };
        if (GetModuleFileNameA(NULL, modulePath, MAX_PATH)) {
            char* slash = strrchr(modulePath, '\\');
            if (slash) {
                *slash = '\0';
                sprintf_s(dir, sizeof(dir),
                          "%s\\EnslavedEnhanced\\shaderinject10\\families",
                          modulePath);
            }
        }
    }
    if (!dir[0]) {
        return false;
    }
    if (D3D10ShaderContains(bytecode, length, "SceneInverseHighLights") &&
        D3D10ShaderContains(bytecode, length, "GammaColorScaleAndInverse") &&
        /* Only NTUberPost permutations match the family blobs: they sample one
           BlurredImage. Legacy UberPostProcessBlend permutations use
           BlurredImageSeperateBloom and/or drop BlurredImage entirely; they
           have explicit hash blobs and must not be routed to an NTUberPost
           layout. */
        D3D10ShaderContains(bytecode, length, "BlurredImage") &&
        !D3D10ShaderContains(bytecode, length, "BlurredImageSeperateBloom")) {
        const bool ghosts =
            D3D10ShaderContains(bytecode, length, "LensGhostVignette");
        const bool dof = D3D10ShaderContains(bytecode, length, "MinZ_MaxZRatio");
        char path[MAX_PATH];
        sprintf_s(path, sizeof(path), "%s\\uberpost_dof%d_ghost%d.bin", dir,
                  dof ? 1 : 0, ghosts ? 1 : 0);
        if (ReadD3D10ShaderReplacementFile(path, out)) {
            *familyName = dof ? (ghosts ? "uberpost_dof1_ghost1"
                                        : "uberpost_dof1_ghost0")
                              : (ghosts ? "uberpost_dof0_ghost1"
                                        : "uberpost_dof0_ghost0");
            return true;
        }
    }
    return false;
}

void LogD3D10UnreplacedShaderFamily(const char* kind, unsigned hash,
                                    const void* bytecode, SIZE_T length) {
    if (!kind || kind[0] != 'p' || !bytecode || !length) {
        return;
    }
    if (D3D10ShaderContains(bytecode, length, "SceneInverseHighLights") &&
        D3D10ShaderContains(bytecode, length, "GammaColorScaleAndInverse")) {
        Log(EE_LEVEL_WARN, "display: D3D10 unreplaced uber-post variant %08X "
            "(no hash blob or family variant)", hash);
    } else if (D3D10ShaderContains(bytecode, length, "BloomScale") &&
               D3D10ShaderContains(bytecode, length, "MinMaxBlurClamp") &&
               D3D10ShaderContains(bytecode, length, "SceneColorTexture") &&
               !D3D10ShaderContains(bytecode, length,
                                    "InvViewProjectionMatrix")) {
        Log(EE_LEVEL_WARN, "display: D3D10 unreplaced bloom-gather variant "
            "%08X (engine's stock gather is used)", hash);
    } else if (D3D10ShaderContains(bytecode, length, "ScreenToShadowMatrix") &&
               D3D10ShaderContains(bytecode, length, "ShadowBufferSize") &&
               D3D10ShaderContains(bytecode, length, "SceneColorTexture")) {
        Log(EE_LEVEL_WARN, "display: D3D10 unreplaced shadow-projection "
            "variant %08X (engine's stock PCF is used)", hash);
    } else if (D3D10ShaderContains(bytecode, length, "PrevViewProjMatrix") &&
               D3D10ShaderContains(bytecode, length, "VelocityBuffer") &&
               D3D10ShaderContains(bytecode, length, "SceneColorTexture")) {
        Log(EE_LEVEL_WARN, "display: D3D10 unreplaced motion-blur variant "
            "%08X (engine's stock blur is used)", hash);
    }
}

struct D3D10LoggedShader {
    unsigned hash;
    char kind;
    bool replaced;
};

D3D10LoggedShader g_d3d10LoggedShaders[4096];
unsigned g_d3d10LoggedShaderCount = 0;

bool DumpD3D10ShaderOnce(const char* kind, unsigned hash, const void* data,
                         SIZE_T length, const void* shaderPtr) {
    char dumpDir[MAX_PATH] = { 0 };
    const DWORD got = GetEnvironmentVariableA("EE_SM4_DUMP", dumpDir,
                                              sizeof(dumpDir));
    if (got == 0 || got >= sizeof(dumpDir)) {
        return false;
    }
    EnsureParentDirectories(dumpDir);
    char path[MAX_PATH];
    sprintf_s(path, sizeof(path), "%s\\%s_%08X.bin", dumpDir, kind, hash);
    HANDLE file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const bool ok = WriteFile(file, data, (DWORD)length, &written, NULL) != 0 &&
                    written == (DWORD)length;
    CloseHandle(file);
    if (!ok) {
        return false;
    }
    char index[MAX_PATH];
    sprintf_s(index, sizeof(index), "%s\\shaders.txt", dumpDir);
    HANDLE list = CreateFileA(index, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (list != INVALID_HANDLE_VALUE) {
        char line[160];
        const int n = sprintf_s(line, sizeof(line), "%s %08X %u %p\n", kind,
                                hash, (unsigned)length, shaderPtr);
        if (n > 0) {
            DWORD ignored = 0;
            WriteFile(list, line, (DWORD)n, &ignored, NULL);
        }
        CloseHandle(list);
    }
    return true;
}

void LogD3D10ShaderCreated(const char* kind, unsigned hash,
                           const void* bytecode, SIZE_T length,
                           const void* shaderPtr, bool replaced) {
    const char kindChar = kind[0];
    for (unsigned i = 0; i < g_d3d10LoggedShaderCount; ++i) {
        if (g_d3d10LoggedShaders[i].hash == hash &&
            g_d3d10LoggedShaders[i].kind == kindChar) {
            return;
        }
    }
    if (g_d3d10LoggedShaderCount <
        sizeof(g_d3d10LoggedShaders) / sizeof(g_d3d10LoggedShaders[0])) {
        D3D10LoggedShader& slot =
            g_d3d10LoggedShaders[g_d3d10LoggedShaderCount++];
        slot.hash = hash;
        slot.kind = kindChar;
        slot.replaced = replaced;
    }
    Log(EE_LEVEL_INFO, "display: D3D10 shader: %s %08X %u bytes%s -> %p",
        kind, hash, (unsigned)length,
        replaced ? " (replaced)" : "", shaderPtr);
    if (!replaced && bytecode && length > 0) {
        DumpD3D10ShaderOnce(kind, hash, bytecode, length, shaderPtr);
    }
}

/* ---- live visual constant buffer (EEParams, pixel cbuffer b3) --------------
   The visual-stack replacement SM4 pixel shaders declare the same 6-float4
   EEParams cbuffer on register b3 and read the live Visuals-tab values from
   it. The Specular AA material blobs declare the same cbuffer plus a 7th
   float4 EE_SpecAAParams (offset 96; the 128-byte buffer already had two
   spare float4 slots) for live strength/variance without recompiling the 887
   material blobs. The engine's own constant buffers (b0 $Globals, b2
   PSOffsetConstants) keep the exact layouts the cooked shaders expect. The
   buffer is bound whenever a tracked EEParams pixel shader is bound or a draw
   is about to run under one (tracked per device via currentPSUsesEEParams so
   the 887 material shaders do not need a linear search per draw). */

ID3D10PixelShader* g_d3d10EEPixelShaders[1024];
unsigned g_d3d10EEPixelShaderCount = 0;
ID3D10PixelShader* g_d3d10SpecAAShaders[1024];
unsigned g_d3d10SpecAAShaderCount = 0;
bool g_d3d10LoggedEEParams = false;
bool g_d3d10LoggedSpecAAShader = false;

bool IsEED3D10ReplacementShader(ID3D10PixelShader* shader) {
    if (!shader) {
        return false;
    }
    for (unsigned i = 0; i < g_d3d10EEPixelShaderCount; ++i) {
        if (g_d3d10EEPixelShaders[i] == shader) {
            return true;
        }
    }
    return false;
}

ID3D10PixelShader* g_d3d10WorldShadowShaders[8] = { NULL };
unsigned g_d3d10WorldShadowShaderCount = 0;

void RegisterD3D10WorldShadowShader(ID3D10PixelShader* shader) {
    if (!shader) {
        return;
    }
    for (unsigned i = 0; i < g_d3d10WorldShadowShaderCount; ++i) {
        if (g_d3d10WorldShadowShaders[i] == shader) {
            return;
        }
    }
    if (g_d3d10WorldShadowShaderCount <
        sizeof(g_d3d10WorldShadowShaders) / sizeof(g_d3d10WorldShadowShaders[0])) {
        g_d3d10WorldShadowShaders[g_d3d10WorldShadowShaderCount++] = shader;
    }
}

bool IsD3D10WorldShadowShader(ID3D10PixelShader* shader) {
    if (!shader) {
        return false;
    }
    for (unsigned i = 0; i < g_d3d10WorldShadowShaderCount; ++i) {
        if (g_d3d10WorldShadowShaders[i] == shader) {
            return true;
        }
    }
    return false;
}

bool IsD3D10SpecAAShader(ID3D10PixelShader* shader) {
    if (!shader) {
        return false;
    }
    for (unsigned i = 0; i < g_d3d10SpecAAShaderCount; ++i) {
        if (g_d3d10SpecAAShaders[i] == shader) {
            return true;
        }
    }
    return false;
}

void RegisterD3D10EEPixelShader(ID3D10PixelShader* shader, unsigned hash,
                                bool specAA) {
    if (!shader || IsEED3D10ReplacementShader(shader)) {
        return;
    }
    if (g_d3d10EEPixelShaderCount <
        sizeof(g_d3d10EEPixelShaders) / sizeof(g_d3d10EEPixelShaders[0])) {
        g_d3d10EEPixelShaders[g_d3d10EEPixelShaderCount++] = shader;
    }
    if (specAA) {
        if (g_d3d10SpecAAShaderCount <
            sizeof(g_d3d10SpecAAShaders) / sizeof(g_d3d10SpecAAShaders[0])) {
            g_d3d10SpecAAShaders[g_d3d10SpecAAShaderCount++] = shader;
        }
        if (!g_d3d10LoggedSpecAAShader) {
            g_d3d10LoggedSpecAAShader = true;
            Log(EE_LEVEL_INFO, "display: D3D10 Specular AA material shaders "
                "active (hash %08X); live strength/variance on EEParams b4",
                hash);
        }
        return;
    }
    Log(EE_LEVEL_INFO, "display: D3D10 visual shader active (hash %08X); "
        "live EEParams bound on b3", hash);
}

void UpdateD3D10EEParamsEntry(D3D10DeviceEntry* entry) {
    if (!entry || !entry->device || !entry->eeParamsBuffer) {
        return;
    }
    float width = (float)(g_activeWidth ? g_activeWidth : 3840u);
    float height = (float)(g_activeHeight ? g_activeHeight : 2160u);
    float params[9][4];
    ZeroMemory(params, sizeof(params));
    /* [0] EE_VisualParams0 */
    params[0][0] = g_visuals.tonemapEnabled ? 1.0f : 0.0f;
    params[0][1] = g_visuals.tonemapStrength;
    params[0][2] = g_visuals.saturation;
    params[0][3] = g_visuals.sharpen;
    /* [1] EE_VisualParams1 */
    params[1][0] = g_tenBitActive ? (1.0f / 1023.0f) : (1.0f / 255.0f);
    params[1][1] = width;
    params[1][2] = height;
    params[1][3] = 1.0f / (width > 0.0f ? width : 1.0f);
    /* [2] EE_BloomParams */
    params[2][0] = g_visuals.bloomThreshold;
    params[2][1] = g_visuals.bloomKnee;
    params[2][2] = g_visuals.bloomKaris;
    params[2][3] = g_visuals.bloomEnabled ? g_visuals.bloomStrength : 0.0f;
    /* [3] EE_MotionParams0 */
    params[3][0] = g_visuals.motionStrength;
    params[3][1] = g_visuals.motionDepth;
    params[3][2] = g_visuals.motionForceStatic ? 1.0f : 0.0f;
    params[3][3] = g_visuals.motionDebug ? 1.0f : 0.0f;
    /* [4] EE_MotionParams1 */
    params[4][0] = g_visuals.motionShutterAngle / 360.0f;
    params[4][1] = 1.0f / (height > 0.0f ? height : 1.0f);
    params[4][2] = g_visuals.motionJitter;
    params[4][3] = g_visuals.motionMaxBlur;
    /* [5] EE_ShadowParams */
    params[5][0] = g_visuals.shadowBias;
    params[5][1] = g_visuals.shadowSlopeBias;
    params[5][2] = 0.0f;
    params[5][3] = g_visuals.shadowRadius; /* PCF disk radius, shadow-map texels */
    /* [6] EE_SpecAAParams (material blobs): x strength, y variance scale */
    params[6][0] = g_visuals.specularAAStrength;
    params[6][1] = g_visuals.specularAAVariance;
    params[6][2] = 0.0f;
    params[6][3] = 0.0f;
    /* [7] EE_ShadowPCSSParams (shadow blobs): x enable, y scale, z minR, w maxR */
    params[7][0] = g_visuals.shadowPCSS ? 1.0f : 0.0f;
    params[7][1] = g_visuals.shadowPCSSScale;
    params[7][2] = g_visuals.shadowPCSSMinRadius;
    params[7][3] = g_visuals.shadowPCSSMaxRadius;
    /* [8] EE_ShadowPCSSParams1 (shadow blobs): x search radius */
    params[8][0] = g_visuals.shadowPCSSSearchRadius;
    entry->device->UpdateSubresource((ID3D10Resource*)entry->eeParamsBuffer,
                                     0, NULL, params, 0, 0);
}

void UpdateD3D10EEParamsAll() {
    for (int i = 0; i < g_d3d10DeviceCount; ++i) {
        UpdateD3D10EEParamsEntry(&g_d3d10Devices[i]);
    }
}

ID3D10Buffer* EnsureD3D10EEParamsBuffer(ID3D10Device* device,
                                        D3D10DeviceEntry* entry) {
    if (!device || !entry) {
        return NULL;
    }
    if (entry->eeParamsBuffer) {
        return (ID3D10Buffer*)entry->eeParamsBuffer;
    }
    D3D10_BUFFER_DESC desc;
    ZeroMemory(&desc, sizeof(desc));
    desc.ByteWidth = sizeof(float) * 4u * 9u;
    desc.Usage = D3D10_USAGE_DEFAULT;
    desc.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
    ID3D10Buffer* buffer = NULL;
    if (FAILED(device->CreateBuffer(&desc, NULL, &buffer)) || !buffer) {
        return NULL;
    }
    entry->eeParamsBuffer = buffer;
    UpdateD3D10EEParamsEntry(entry);
    if (!g_d3d10LoggedEEParams) {
        g_d3d10LoggedEEParams = true;
        Log(EE_LEVEL_INFO, "display: D3D10 visual constant buffer ready "
            "(EEParams b3)");
    }
    return buffer;
}

void D3D10BindEEParamsIfNeeded(ID3D10Device* device, D3D10DeviceEntry* entry) {
    if (!device || !entry || !entry->eeParamsBuffer ||
        !entry->currentPSUsesEEParams) {
        return;
    }
    ID3D10Buffer* buffer = (ID3D10Buffer*)entry->eeParamsBuffer;
    device->PSSetConstantBuffers(entry->currentPSEEParamsSlot, 1, &buffer);
}

void STDMETHODCALLTYPE D3D10PSSetShaderDetour(ID3D10Device* device,
                                              ID3D10PixelShader* shader) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    PSSetShader10Fn real = (entry && entry->psSetShader)
        ? entry->psSetShader : g_realD3D10PSSetShader;
    if (!real) {
        return;
    }
    real(device, shader);
    if (!entry) {
        return;
    }
    entry->currentPixelShader = shader;
    /* SM4 comparison-sampler PCF: shadow replacement blobs read the depth
       texture through SampleCmpLevelZero at s1; substitute our comparison
       sampler while they are current and restore the engine sampler after. */
    D3D10UpdateShadowCmpSamplerBinding(entry, IsD3D10ShadowCmpShader(shader));
    const bool eeShader = IsEED3D10ReplacementShader(shader);
    entry->currentPSUsesEEParams = eeShader;
    /* Material blobs declare EEParams on b4 (b3 is VSBoneConstants in shared
       VertexFactory compiles); post/shadow blobs keep it on b3. */
    entry->currentPSEEParamsSlot = IsD3D10SpecAAShader(shader) ? 4u : 3u;
    if (eeShader) {
        ID3D10Buffer* buffer = EnsureD3D10EEParamsBuffer(device, entry);
        if (buffer) {
            device->PSSetConstantBuffers(entry->currentPSEEParamsSlot, 1,
                                         &buffer);
        }
    }
}

/* Log a driver-rejected replacement once per (kind, hash): the same cooked
   shader can be created more than once, and the fallback below is expected to
   succeed with the original bytecode. */
void LogD3D10RejectedReplacementOnce(const char* kind, unsigned hash,
                                     HRESULT hr) {
    static unsigned loggedHashes[192];
    static char loggedKinds[192];
    static unsigned loggedCount = 0;
    const char kindChar = (kind && kind[0]) ? kind[0] : '?';
    for (unsigned i = 0; i < loggedCount; ++i) {
        if (loggedHashes[i] == hash && loggedKinds[i] == kindChar) {
            return;
        }
    }
    if (loggedCount < sizeof(loggedHashes) / sizeof(loggedHashes[0])) {
        loggedHashes[loggedCount] = hash;
        loggedKinds[loggedCount] = kindChar;
        ++loggedCount;
    }
    Log(EE_LEVEL_WARN, "display: D3D10 %s replacement %08X rejected "
        "(hr=0x%08X); using the original shader", kind, hash, (unsigned)hr);
}

HRESULT STDMETHODCALLTYPE D3D10CreateVertexShaderDetour(
    ID3D10Device* device, const void* bytecode, SIZE_T length,
    ID3D10VertexShader** shader) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    CreateVertexShader10Fn real = (entry && entry->createVertexShader)
        ? entry->createVertexShader : g_realD3D10CreateVertexShader;
    if (!real) {
        return E_FAIL;
    }
    const unsigned hash = HashD3D10Shader(bytecode, length);
    std::vector<char> replacement;
    bool hasReplacement =
        bytecode && length && FindD3D10ShaderReplacement("vs", hash,
                                                         &replacement);
    HRESULT hr = hasReplacement
        ? real(device, replacement.data(), replacement.size(), shader)
        : real(device, bytecode, length, shader);
    if (FAILED(hr) && hasReplacement) {
        LogD3D10RejectedReplacementOnce("vs", hash, hr);
        hasReplacement = false;
        hr = real(device, bytecode, length, shader);
    }
    if (SUCCEEDED(hr)) {
        LogD3D10ShaderCreated("vs", hash, bytecode, length,
                              shader ? (void*)*shader : NULL, hasReplacement);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D10CreateGeometryShaderDetour(
    ID3D10Device* device, const void* bytecode, SIZE_T length,
    ID3D10GeometryShader** shader) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    CreateGeometryShader10Fn real = (entry && entry->createGeometryShader)
        ? entry->createGeometryShader : g_realD3D10CreateGeometryShader;
    if (!real) {
        return E_FAIL;
    }
    const unsigned hash = HashD3D10Shader(bytecode, length);
    std::vector<char> replacement;
    bool hasReplacement =
        bytecode && length && FindD3D10ShaderReplacement("gs", hash,
                                                         &replacement);
    HRESULT hr = hasReplacement
        ? real(device, replacement.data(), replacement.size(), shader)
        : real(device, bytecode, length, shader);
    if (FAILED(hr) && hasReplacement) {
        LogD3D10RejectedReplacementOnce("gs", hash, hr);
        hasReplacement = false;
        hr = real(device, bytecode, length, shader);
    }
    if (SUCCEEDED(hr)) {
        LogD3D10ShaderCreated("gs", hash, bytecode, length,
                              shader ? (void*)*shader : NULL, hasReplacement);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE D3D10CreatePixelShaderDetour(
    ID3D10Device* device, const void* bytecode, SIZE_T length,
    ID3D10PixelShader** shader) {
    D3D10DeviceEntry* entry = FindD3D10Device(device);
    CreatePixelShader10Fn real = (entry && entry->createPixelShader)
        ? entry->createPixelShader : g_realD3D10CreatePixelShader;
    if (!real) {
        return E_FAIL;
    }
    const unsigned hash = HashD3D10Shader(bytecode, length);
    std::vector<char> replacement;
    bool hasReplacement =
        bytecode && length && FindD3D10ShaderReplacement("ps", hash,
                                                         &replacement);
    const char* familyName = NULL;
    if (!hasReplacement && bytecode && length) {
        hasReplacement = FindD3D10ShaderFamilyReplacement(
            "ps", bytecode, length, &replacement, &familyName);
    }
    HRESULT hr = hasReplacement
        ? real(device, replacement.data(), replacement.size(), shader)
        : real(device, bytecode, length, shader);
    bool replacementRejected = false;
    if (FAILED(hr) && hasReplacement) {
        LogD3D10RejectedReplacementOnce("ps", hash, hr);
        hasReplacement = false;
        familyName = NULL;
        replacementRejected = true;
        hr = real(device, bytecode, length, shader);
    }
    if (SUCCEEDED(hr)) {
        if (hasReplacement && familyName) {
            Log(EE_LEVEL_INFO, "display: D3D10 shader family %s matches %08X "
                "(%u bytes)", familyName, hash, (unsigned)length);
        } else if (!hasReplacement && !replacementRejected) {
            LogD3D10UnreplacedShaderFamily("ps", hash, bytecode, length);
        }
        LogD3D10ShaderCreated("ps", hash, bytecode, length,
                              shader ? (void*)*shader : NULL, hasReplacement);
        if (hash == 0x92CC63D1u && shader && *shader) {
            g_menuReflectPS = *shader;
        }
        if (hasReplacement && shader && *shader) {
            /* Track only replacements that declare EEParams on b3. Specular AA
               material blobs keep the stock b0/b2 layouts only, so binding a
               live b3 to them would be pointless and would fill the registry. */
            if (D3D10ShaderContains(replacement.data(), replacement.size(),
                                    "EE_VisualParams0")) {
                RegisterD3D10EEPixelShader(
                    *shader, hash,
                    D3D10ShaderContains(replacement.data(), replacement.size(),
                                        "EE_SpecAAParams"));
            }
            if (D3D10ShaderContains(replacement.data(), replacement.size(),
                                    "ShadowDepthSampler")) {
                RegisterD3D10ShadowCmpShader(*shader);
            }
            if (D3D10ShaderContains(bytecode, length, "ScreenToShadowMatrix") &&
                D3D10ShaderContains(bytecode, length, "ShadowBufferSize") &&
                !D3D10ShaderContains(bytecode, length, "ShadowModulateColor")) {
                RegisterD3D10WorldShadowShader(*shader);
            }
        }
    }
    return hr;
}


/* ---- D3D10 shadow-mask 3x3 denoise ----------------------------------------
   D3D9 runs a 3x3 Gaussian over the float attenuation target after the world
   shadow projection draws, writing back the channels the engine's blend state
   allowed. The same pass is inserted after the D3D10 world shadow projection
   draw (shader 0xBA08E0D2 / any replacement whose RDEF carries
   ScreenToShadowMatrix + ShadowBufferSize without ShadowModulateColor). It uses
   the precompiled SM4 pixel shader below and the overlay's full-screen vertex
   shader; nothing is compiled at runtime. The pixel shader MUST declare an
   SV_Position input even though it is unused: that puts TEXCOORD0 in input
   register v1, matching the overlay VS TEXCOORD0 output in o1. Without it the
   blur reads UV (0,0) and overwrites the shadow mask with one corner texel. */
static const unsigned char kD3D10ShadowBlurPS[1164] = {
    0x44, 0x58, 0x42, 0x43, 0x92, 0x91, 0x7B, 0x50, 0xFF, 0x52, 0x16, 0x32,
    0x7F, 0x91, 0xA8, 0xFD, 0xA3, 0x71, 0x31, 0xD7, 0x01, 0x00, 0x00, 0x00,
    0x8C, 0x04, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x34, 0x00, 0x00, 0x00,
    0x58, 0x01, 0x00, 0x00, 0xB0, 0x01, 0x00, 0x00, 0xE4, 0x01, 0x00, 0x00,
    0x10, 0x04, 0x00, 0x00, 0x52, 0x44, 0x45, 0x46, 0x1C, 0x01, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0xA4, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x1C, 0x00, 0x00, 0x00, 0x00, 0x04, 0xFF, 0xFF, 0x00, 0x13, 0x00, 0x00,
    0xF4, 0x00, 0x00, 0x00, 0x7C, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x88, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
    0x04, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x00, 0x94, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x4D, 0x61, 0x73, 0x6B, 0x53, 0x61, 0x6D, 0x70,
    0x6C, 0x65, 0x72, 0x00, 0x4D, 0x61, 0x73, 0x6B, 0x54, 0x65, 0x78, 0x74,
    0x75, 0x72, 0x65, 0x00, 0x45, 0x45, 0x42, 0x6C, 0x75, 0x72, 0x50, 0x61,
    0x72, 0x61, 0x6D, 0x73, 0x00, 0xAB, 0xAB, 0xAB, 0x94, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0xBC, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xD4, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    0xE4, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x45, 0x45, 0x5F, 0x42,
    0x6C, 0x75, 0x72, 0x50, 0x61, 0x72, 0x61, 0x6D, 0x73, 0x00, 0xAB, 0xAB,
    0x01, 0x00, 0x03, 0x00, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x4D, 0x69, 0x63, 0x72, 0x6F, 0x73, 0x6F, 0x66,
    0x74, 0x20, 0x28, 0x52, 0x29, 0x20, 0x48, 0x4C, 0x53, 0x4C, 0x20, 0x53,
    0x68, 0x61, 0x64, 0x65, 0x72, 0x20, 0x43, 0x6F, 0x6D, 0x70, 0x69, 0x6C,
    0x65, 0x72, 0x20, 0x31, 0x30, 0x2E, 0x31, 0x00, 0x49, 0x53, 0x47, 0x4E,
    0x50, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
    0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x00, 0x00, 0x00,
    0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x03, 0x00, 0x00,
    0x53, 0x56, 0x5F, 0x50, 0x6F, 0x73, 0x69, 0x74, 0x69, 0x6F, 0x6E, 0x00,
    0x54, 0x45, 0x58, 0x43, 0x4F, 0x4F, 0x52, 0x44, 0x00, 0xAB, 0xAB, 0xAB,
    0x4F, 0x53, 0x47, 0x4E, 0x2C, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x08, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0F, 0x00, 0x00, 0x00, 0x53, 0x56, 0x5F, 0x54, 0x61, 0x72, 0x67, 0x65,
    0x74, 0x00, 0xAB, 0xAB, 0x53, 0x48, 0x44, 0x52, 0x24, 0x02, 0x00, 0x00,
    0x40, 0x00, 0x00, 0x00, 0x89, 0x00, 0x00, 0x00, 0x59, 0x00, 0x00, 0x04,
    0x46, 0x8E, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x5A, 0x00, 0x00, 0x03, 0x00, 0x60, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x58, 0x18, 0x00, 0x04, 0x00, 0x70, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x55, 0x55, 0x00, 0x00, 0x62, 0x10, 0x00, 0x03, 0x32, 0x10, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00, 0x03, 0xF2, 0x20, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x68, 0x00, 0x00, 0x02, 0x03, 0x00, 0x00, 0x00,
    0x32, 0x00, 0x00, 0x0A, 0x42, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0A, 0x80, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x0A, 0x10, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x32, 0x00, 0x00, 0x0E, 0xB2, 0x00, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x46, 0x84, 0x20, 0x80, 0x41, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x40, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x3F, 0x00, 0x00, 0x00, 0x3F, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x3F, 0x46, 0x14, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x45, 0x00, 0x00, 0x09, 0xF2, 0x00, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00,
    0xE6, 0x0A, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46, 0x7E, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x45, 0x00, 0x00, 0x09, 0xF2, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x46, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46, 0x7E, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x07, 0xF2, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x46, 0x0E, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x46, 0x0E, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x32, 0x00, 0x00, 0x0B, 0x12, 0x00, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x0A, 0x80, 0x20, 0x80, 0x41, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x40, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x3F, 0x0A, 0x10, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x32, 0x00, 0x00, 0x0D, 0xE2, 0x00, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x56, 0x84, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x02, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F,
    0x00, 0x00, 0x00, 0x3F, 0x00, 0x00, 0x00, 0x3F, 0x56, 0x14, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x45, 0x00, 0x00, 0x09, 0xF2, 0x00, 0x10, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x46, 0x00, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x46, 0x7E, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x45, 0x00, 0x00, 0x09, 0xF2, 0x00, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0xE6, 0x0A, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x46, 0x7E, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0xF2, 0x00, 0x10, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x46, 0x0E, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x46, 0x0E, 0x10, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07,
    0xF2, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46, 0x0E, 0x10, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x46, 0x0E, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x38, 0x00, 0x00, 0x0A, 0xF2, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x46, 0x0E, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x40, 0x00, 0x00,
    0x00, 0x00, 0x80, 0x3E, 0x00, 0x00, 0x80, 0x3E, 0x00, 0x00, 0x80, 0x3E,
    0x00, 0x00, 0x80, 0x3E, 0x3E, 0x00, 0x00, 0x01, 0x53, 0x54, 0x41, 0x54,
    0x74, 0x00, 0x00, 0x00, 0x0D, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

struct D3D10ShadowBlurState {
    ID3D10Device* ownerDevice;
    ID3D10Texture2D* copyTexture;
    ID3D10ShaderResourceView* copySrv;
    UINT width;
    UINT height;
    DXGI_FORMAT format;
    UINT sourceSamples;
    ID3D10VertexShader* vs;
    ID3D10PixelShader* ps;
    ID3D10SamplerState* sampler;
    ID3D10RasterizerState* raster;
    ID3D10DepthStencilState* depth;
    ID3D10Buffer* params;
    ID3D10BlendState* blendByMask[16];
    bool failed;
};
D3D10ShadowBlurState g_d3d10ShadowBlur;
bool g_inD3D10ShadowBlur = false;

void ReleaseD3D10ShadowBlurTargets() {
    D3D10ShadowBlurState& s = g_d3d10ShadowBlur;
    if (s.copySrv) { s.copySrv->Release(); s.copySrv = NULL; }
    if (s.copyTexture) { s.copyTexture->Release(); s.copyTexture = NULL; }
    s.width = 0;
    s.height = 0;
    s.format = DXGI_FORMAT_UNKNOWN;
    s.sourceSamples = 0;
}

void ReleaseD3D10ShadowBlurAll() {
    D3D10ShadowBlurState& s = g_d3d10ShadowBlur;
    ReleaseD3D10ShadowBlurTargets();
    if (s.vs) { s.vs->Release(); s.vs = NULL; }
    if (s.ps) { s.ps->Release(); s.ps = NULL; }
    if (s.sampler) { s.sampler->Release(); s.sampler = NULL; }
    if (s.raster) { s.raster->Release(); s.raster = NULL; }
    if (s.depth) { s.depth->Release(); s.depth = NULL; }
    if (s.params) { s.params->Release(); s.params = NULL; }
    for (int i = 0; i < 16; ++i) {
        if (s.blendByMask[i]) { s.blendByMask[i]->Release(); s.blendByMask[i] = NULL; }
    }
    s.ownerDevice = NULL;
    s.failed = false;
}

bool CreateD3D10ShadowBlurStates(D3D10DeviceEntry* entry) {
    D3D10ShadowBlurState& s = g_d3d10ShadowBlur;
    ID3D10Device* device = entry->device;
    if (s.ownerDevice && s.ownerDevice != device) {
        ReleaseD3D10ShadowBlurAll();
    }
    s.ownerDevice = device;
    if (!s.vs) {
        if (FAILED(device->CreateVertexShader(kD3D10OverlayVS,
                                              sizeof(kD3D10OverlayVS), &s.vs))) {
            return false;
        }
    }
    if (!s.ps) {
        /* Create through the device's real entry, not the hook, so the blur
           shader never enters the replacement log. */
        CreatePixelShader10Fn real = entry->createPixelShader
            ? entry->createPixelShader : g_realD3D10CreatePixelShader;
        if (!real || FAILED(real(device, kD3D10ShadowBlurPS,
                                 sizeof(kD3D10ShadowBlurPS), &s.ps))) {
            return false;
        }
    }
    if (!s.sampler) {
        D3D10_SAMPLER_DESC sampler;
        ZeroMemory(&sampler, sizeof(sampler));
        sampler.Filter = D3D10_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D10_TEXTURE_ADDRESS_CLAMP;
        sampler.AddressV = D3D10_TEXTURE_ADDRESS_CLAMP;
        sampler.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
        sampler.ComparisonFunc = D3D10_COMPARISON_NEVER;
        sampler.MaxLOD = D3D10_FLOAT32_MAX;
        if (FAILED(device->CreateSamplerState(&sampler, &s.sampler))) {
            return false;
        }
    }
    if (!s.raster) {
        D3D10_RASTERIZER_DESC raster;
        ZeroMemory(&raster, sizeof(raster));
        raster.FillMode = D3D10_FILL_SOLID;
        raster.CullMode = D3D10_CULL_NONE;
        raster.DepthClipEnable = FALSE;
        if (FAILED(device->CreateRasterizerState(&raster, &s.raster))) {
            return false;
        }
    }
    if (!s.depth) {
        D3D10_DEPTH_STENCIL_DESC depth;
        ZeroMemory(&depth, sizeof(depth));
        depth.DepthEnable = FALSE;
        depth.StencilEnable = FALSE;
        if (FAILED(device->CreateDepthStencilState(&depth, &s.depth))) {
            return false;
        }
    }
    if (!s.params) {
        D3D10_BUFFER_DESC buffer;
        ZeroMemory(&buffer, sizeof(buffer));
        buffer.ByteWidth = sizeof(float) * 4;
        buffer.Usage = D3D10_USAGE_DEFAULT;
        buffer.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
        if (FAILED(device->CreateBuffer(&buffer, NULL, &s.params))) {
            return false;
        }
    }
    return true;
}

ID3D10BlendState* GetD3D10ShadowBlurBlend(D3D10DeviceEntry* entry, UINT mask) {
    D3D10ShadowBlurState& s = g_d3d10ShadowBlur;
    mask &= D3D10_COLOR_WRITE_ENABLE_ALL;
    if (s.blendByMask[mask]) {
        return s.blendByMask[mask];
    }
    D3D10_BLEND_DESC blend;
    ZeroMemory(&blend, sizeof(blend));
    for (int i = 0; i < 8; ++i) {
        blend.RenderTargetWriteMask[i] = (i == 0) ? (UINT8)mask : 0;
    }
    blend.SrcBlend = D3D10_BLEND_ONE;
    blend.DestBlend = D3D10_BLEND_ZERO;
    blend.BlendOp = D3D10_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D10_BLEND_ONE;
    blend.DestBlendAlpha = D3D10_BLEND_ZERO;
    blend.BlendOpAlpha = D3D10_BLEND_OP_ADD;
    ID3D10BlendState* state = NULL;
    if (FAILED(entry->device->CreateBlendState(&blend, &state))) {
        return NULL;
    }
    s.blendByMask[mask] = state;
    return state;
}

bool EnsureD3D10ShadowBlurTarget(D3D10DeviceEntry* entry, UINT width,
                                UINT height, DXGI_FORMAT format,
                                UINT sourceSamples) {
    D3D10ShadowBlurState& s = g_d3d10ShadowBlur;
    if (s.copyTexture && s.copySrv && s.width == width && s.height == height &&
        s.format == format && s.sourceSamples == sourceSamples) {
        return true;
    }
    ReleaseD3D10ShadowBlurTargets();
    D3D10_TEXTURE2D_DESC desc;
    ZeroMemory(&desc, sizeof(desc));
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.Usage = D3D10_USAGE_DEFAULT;
    desc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
    if (FAILED(entry->device->CreateTexture2D(&desc, NULL, &s.copyTexture)) ||
        !s.copyTexture) {
        ReleaseD3D10ShadowBlurTargets();
        return false;
    }
    if (FAILED(entry->device->CreateShaderResourceView(s.copyTexture, NULL,
                                                       &s.copySrv)) ||
        !s.copySrv) {
        ReleaseD3D10ShadowBlurTargets();
        return false;
    }
    s.width = width;
    s.height = height;
    s.format = format;
    s.sourceSamples = sourceSamples;
    return true;
}

void RunD3D10ShadowBlur(D3D10DeviceEntry* entry) {
    /* Dev/benchmark switch: lets an A/B launch isolate the cost of the
       shadow-mask denoise pass without rebuilding or moving shader blobs. */
    static int disabledByEnv = -1;
    if (disabledByEnv < 0) {
        char value[8] = { 0 };
        disabledByEnv = GetEnvironmentVariableA("EE_SM4_NO_SHADOW_BLUR",
                                                value, sizeof(value)) > 0;
        if (disabledByEnv) {
            Log(EE_LEVEL_INFO, "display: D3D10 shadow-mask denoise disabled "
                "by EE_SM4_NO_SHADOW_BLUR");
        }
    }
    if (disabledByEnv || !g_visuals.shadowDenoise) {
        return;
    }
    if (!entry || !entry->device || g_inD3D10ShadowBlur ||
        !(entry->draw || g_realD3D10Draw)) {
        return;
    }
    if (g_d3d10ShadowBlur.failed &&
        g_d3d10ShadowBlur.ownerDevice == entry->device) {
        return;   /* state creation failed once; do not retry every draw */
    }
    ID3D10RenderTargetView* actualRtv = NULL;
    ID3D10DepthStencilView* actualDsv = NULL;
    entry->device->OMGetRenderTargets(1, &actualRtv, &actualDsv);
    if (actualDsv) actualDsv->Release();
    if (!actualRtv) {
        return;
    }
    UINT width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    DXGI_SAMPLE_DESC sampleDesc = { 1, 0 };
    const bool described = DescribeD3D10RTV(actualRtv, &width, &height,
                                            &format, &sampleDesc);
    if (!described ||
        (format != DXGI_FORMAT_R8G8B8A8_UNORM &&
         format != DXGI_FORMAT_R16G16B16A16_FLOAT &&
         format != DXGI_FORMAT_R32G32B32A32_FLOAT) ||
        width == 0 || height == 0) {
        actualRtv->Release();
        return;
    }
    /* The 4-tap bilinear blur needs a filterable format; a 32-bit float
       target is not guaranteed to be on older GPUs. */
    {
        static DXGI_FORMAT checkedFormat = DXGI_FORMAT_UNKNOWN;
        static bool checkedFilterable = false;
        if (checkedFormat != format) {
            UINT support = 0;
            checkedFormat = format;
            checkedFilterable =
                SUCCEEDED(entry->device->CheckFormatSupport(format, &support)) &&
                (support & D3D10_FORMAT_SUPPORT_SHADER_SAMPLE) &&
                (support & D3D10_FORMAT_SUPPORT_RENDER_TARGET);
            if (!checkedFilterable) {
                Log(EE_LEVEL_WARN, "display: D3D10 shadow-mask denoise skipped "
                    "for format %u (not sampleable/renderable)",
                    (unsigned)format);
            }
        }
        if (!checkedFilterable) {
            actualRtv->Release();
            return;
        }
    }
    if (!CreateD3D10ShadowBlurStates(entry)) {
        Log(EE_LEVEL_WARN, "display: D3D10 shadow-mask denoise: state "
            "creation failed; the pass is disabled for this device");
        g_d3d10ShadowBlur.failed = true;
        actualRtv->Release();
        return;
    }
    D3D10ShadowBlurState& s = g_d3d10ShadowBlur;
    if (!EnsureD3D10ShadowBlurTarget(entry, width, height, format,
                                     sampleDesc.Count)) {
        actualRtv->Release();
        return;
    }
    ID3D10Resource* targetResource = NULL;
    actualRtv->GetResource(&targetResource);
    if (!targetResource) {
        actualRtv->Release();
        return;
    }
    ID3D10Texture2D* targetTexture = NULL;
    if (FAILED(targetResource->QueryInterface(__uuidof(ID3D10Texture2D),
                                              (void**)&targetTexture)) ||
        !targetTexture) {
        targetResource->Release();
        actualRtv->Release();
        return;
    }
    g_inD3D10ShadowBlur = true;
    g_inD3D10InternalCall = true;
    ID3D10Device* device = entry->device;

    if (sampleDesc.Count > 1) {
        device->ResolveSubresource(s.copyTexture, 0, targetTexture, 0, format);
    } else {
        device->CopyResource(s.copyTexture, targetTexture);
    }
    const float params[4] = { 1.0f / (float)width, 1.0f / (float)height,
                              0.0f, 0.0f };
    device->UpdateSubresource(s.params, 0, NULL, params, 0, 0);

    /* Save every piece of state this full-screen pass changes. */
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
    ID3D10Buffer* savedCB = NULL;
    D3D10_PRIMITIVE_TOPOLOGY savedTopology = D3D10_PRIMITIVE_TOPOLOGY_UNDEFINED;
    UINT savedViewportCount = 16;
    D3D10_VIEWPORT savedViewports[16];
    ZeroMemory(savedViewports, sizeof(savedViewports));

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
    device->PSGetConstantBuffers(0, 1, &savedCB);
    device->IAGetPrimitiveTopology(&savedTopology);
    device->RSGetViewports(&savedViewportCount, savedViewports);

    /* Preserve the channel mask the engine's mask pass was using. */
    UINT writeMask = D3D10_COLOR_WRITE_ENABLE_ALL;
    if (savedBlend) {
        D3D10_BLEND_DESC desc;
        ZeroMemory(&desc, sizeof(desc));
        savedBlend->GetDesc(&desc);
        writeMask = desc.RenderTargetWriteMask[0];
    }
    ID3D10BlendState* blurBlend = GetD3D10ShadowBlurBlend(entry, writeMask);
    D3D10_VIEWPORT viewport;
    viewport.TopLeftX = 0;
    viewport.TopLeftY = 0;
    viewport.Width = width;
    viewport.Height = height;
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    if (blurBlend) {
        static bool loggedShadowBlur = false;
        if (!loggedShadowBlur) {
            loggedShadowBlur = true;
            Log(EE_LEVEL_INFO, "display: D3D10 shadow-mask denoise active "
                "(%ux%u fmt=%u writeMask=0x%X)", width, height,
                (unsigned)format, writeMask);
        }
        device->OMSetRenderTargets(1, &actualRtv, NULL);
        device->RSSetViewports(1, &viewport);
        device->IASetInputLayout(NULL);
        device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        device->GSSetShader(NULL);
        device->VSSetShader(s.vs);
        device->PSSetShader(s.ps);
        device->PSSetConstantBuffers(0, 1, &s.params);
        device->PSSetSamplers(0, 1, &s.sampler);
        device->PSSetShaderResources(0, 1, &s.copySrv);
        device->OMSetBlendState(blurBlend, NULL, 0xFFFFFFFF);
        device->OMSetDepthStencilState(s.depth, 0);
        device->RSSetState(s.raster);
        (entry->draw ? entry->draw : g_realD3D10Draw)(device, 3, 0);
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
    device->PSSetConstantBuffers(0, 1, &savedCB);
    device->PSSetShaderResources(0, 1, &savedSRV);
    device->PSSetSamplers(0, 1, &savedSampler);
    device->OMSetBlendState(savedBlend, savedBlendFactor, savedSampleMask);
    device->OMSetDepthStencilState(savedDepth, savedStencilRef);
    device->RSSetState(savedRaster);

    g_inD3D10InternalCall = false;
    g_inD3D10ShadowBlur = false;

    for (UINT i = 0; i < D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
        if (savedRTVs[i]) savedRTVs[i]->Release();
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
    if (savedCB) savedCB->Release();
    targetTexture->Release();
    targetResource->Release();
    actualRtv->Release();
}
