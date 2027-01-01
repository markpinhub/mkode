// tests/graphics/solid.hlsl - a custom shader for the std.gfx3d shader-pack test.
//
// It is the default shader (tools/shader/scene.hlsl) with one change: the
// surface colour is blue instead of the tint, so a test can tell a loaded pack
// from the built-in shader by the pixel it produces. The resource layout (two
// constant buffers, a texture and a sampler) and the vertex layout are the same,
// because tools\shader\translate_shaders.ps1 -Pack builds the pack from HLSL and
// checks that layout against the runtime's expectations.

cbuffer Frame : register(b0)
{
    row_major float4x4 uModel;
    row_major float4x4 uViewProj;
    float4 uLightDir;
    float4 uLightColor;
};

cbuffer Object : register(b1)
{
    float4 uTint;
};

Texture2D uTexture : register(t0);
SamplerState uSampler : register(s0);

struct VSInput
{
    float3 position : POSITION;
    float3 normal   : NORMAL;
    float2 uv       : TEXCOORD0;
};

struct PSInput
{
    float4 position : SV_POSITION;
    float3 normal   : NORMAL;
    float2 uv       : TEXCOORD0;
};

PSInput VSMain(VSInput input)
{
    PSInput output;
    float4 world = mul(float4(input.position, 1.0), uModel);
    output.position = mul(world, uViewProj);
    output.normal = normalize(mul(float4(input.normal, 0.0), uModel).xyz);
    output.uv = input.uv;
    return output;
}

float4 PSMain(PSInput input) : SV_TARGET
{
    float3 normal = normalize(input.normal);
    float lambert = saturate(dot(normal, -normalize(uLightDir.xyz)));
    float3 base = float3(0.0, 0.0, 1.0);
    if (uTint.a > 0.5)
    {
        base = uTexture.Sample(uSampler, input.uv).rgb * float3(0.0, 0.0, 1.0);
    }
    float3 light = uLightDir.w + uLightColor.rgb * (lambert * uLightColor.w);
    return float4(base * light, 1.0);
}


