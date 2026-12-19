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
        D3D10ShaderContains(bytecode, length, "GammaColorScaleAndInverse")) {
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
   Every replacement SM4 pixel shader declares the same 6-float4 EEParams
   cbuffer on register b3 and reads the live Visuals-tab values from it. The
   engine's own constant buffers (b0 $Globals, b2 PSOffsetConstants) keep the
   exact layouts the cooked shaders expect. The buffer is bound whenever a
   replaced pixel shader is bound or a draw is about to run under one. */

ID3D10PixelShader* g_d3d10EEPixelShaders[64];
unsigned g_d3d10EEPixelShaderCount = 0;
bool g_d3d10LoggedEEParams = false;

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

void RegisterD3D10EEPixelShader(ID3D10PixelShader* shader, unsigned hash) {
    if (!shader || IsEED3D10ReplacementShader(shader)) {
        return;
    }
    if (g_d3d10EEPixelShaderCount <
        sizeof(g_d3d10EEPixelShaders) / sizeof(g_d3d10EEPixelShaders[0])) {
        g_d3d10EEPixelShaders[g_d3d10EEPixelShaderCount++] = shader;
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
    float params[8][4];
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
    params[5][3] = 0.0f;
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
    desc.ByteWidth = sizeof(float) * 4u * 8u;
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
        !IsEED3D10ReplacementShader(entry->currentPixelShader)) {
        return;
    }
    ID3D10Buffer* buffer = (ID3D10Buffer*)entry->eeParamsBuffer;
    device->PSSetConstantBuffers(3, 1, &buffer);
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
    if (IsEED3D10ReplacementShader(shader)) {
        ID3D10Buffer* buffer = EnsureD3D10EEParamsBuffer(device, entry);
        if (buffer) {
            device->PSSetConstantBuffers(3, 1, &buffer);
        }
    }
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
    const bool hasReplacement =
        bytecode && length && FindD3D10ShaderReplacement("vs", hash,
                                                         &replacement);
    const HRESULT hr = hasReplacement
        ? real(device, replacement.data(), replacement.size(), shader)
        : real(device, bytecode, length, shader);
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
    const bool hasReplacement =
        bytecode && length && FindD3D10ShaderReplacement("gs", hash,
                                                         &replacement);
    const HRESULT hr = hasReplacement
        ? real(device, replacement.data(), replacement.size(), shader)
        : real(device, bytecode, length, shader);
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
    const HRESULT hr = hasReplacement
        ? real(device, replacement.data(), replacement.size(), shader)
        : real(device, bytecode, length, shader);
    if (SUCCEEDED(hr)) {
        if (hasReplacement && familyName) {
            Log(EE_LEVEL_INFO, "display: D3D10 shader family %s matches %08X "
                "(%u bytes)", familyName, hash, (unsigned)length);
        } else if (!hasReplacement) {
            LogD3D10UnreplacedShaderFamily("ps", hash, bytecode, length);
        }
        LogD3D10ShaderCreated("ps", hash, bytecode, length,
                              shader ? (void*)*shader : NULL, hasReplacement);
        if (hasReplacement && shader && *shader) {
            RegisterD3D10EEPixelShader(*shader, hash);
        }
    }
    return hr;
}
