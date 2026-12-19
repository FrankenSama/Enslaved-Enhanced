// Dear ImGui overlay shaders for the native D3D10 panel renderer (SM4).
// Compiled offline with fxc; the bytecode is embedded in hudgui.asi so the
// plugin never compiles shaders at runtime.
cbuffer ImGuiConstants : register(b0)
{
    row_major float4x4 ProjectionMatrix;
};

struct VS_INPUT
{
    float2 pos : POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
};

struct PS_INPUT
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
};

PS_INPUT VSMain(VS_INPUT input)
{
    PS_INPUT output;
    output.pos = mul(float4(input.pos, 0.0f, 1.0f), ProjectionMatrix);
    output.uv = input.uv;
    output.col = input.col;
    return output;
}

Texture2D<float4> FontTexture : register(t0);
SamplerState FontSampler : register(s0);

float4 PSMain(PS_INPUT input) : SV_TARGET
{
    return input.col * FontTexture.Sample(FontSampler, input.uv);
}
