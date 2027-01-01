// tools/shader/scene.hlsl - the default MKOD 3D shader (MKOD 1.0.7).
//
// One HLSL source, translated at MKOD build time by tools\shader\translate_shaders.ps1
// into every backend's format:
//
//   d3dcompiler_47.dll  -> DXBC       Direct3D 11 and Direct3D 12
//   dxc  (SPIR-V mode)  -> SPIR-V     Vulkan
//   spirv-cross         -> GLSL 330   OpenGL
//
// The generated header is runtime/src/gfx3d_shaders.hpp; it is committed, so a
// user who builds a program needs none of the tools.
//
// Vertex layout: position (3 floats), normal (3 floats), uv (2 floats) = 32
// bytes, the layout of `std.gfx3d.Vertex`.
//
// Matrices are row-major and multiplied from the left (`mul(vector, matrix)`),
// the same convention `std.gfx3d` uses on the MKOD side.

cbuffer Frame : register(b0)
{
    row_major float4x4 uModel;      // model matrix (64 bytes)
    row_major float4x4 uViewProj;   // view * projection (64 bytes)
    float4 uLightDir;               // xyz = direction to the light, w = ambient
    float4 uLightColor;             // rgb = light colour, a = intensity
    // MKOD 1.0.7: everything below is appended - the first 160 bytes are the
    // 1.0.7 layout, so the classic lambert path is bit-for-bit what it was.
    float4 uMaterial;               // x = metallic, y = roughness, z = PBR on (1) / off (0)
    float4 uEmissive;               // rgb = emissive colour
    float4 uCameraPos;              // xyz = camera position (world space)
    float4 uPointPos[8];            // xyz = position, w = radius
    float4 uPointColor[8];          // rgb = colour, a = intensity
    float4 uPointCount;             // x = number of active point lights (0..8)
    // --- the graphics stage: shadows, skinning, skybox ----------------------
    // uShadowMat already carries the uv and depth remapping of the backend, so
    // a shadow coordinate is `mul(world, uShadowMat)` and nothing else.
    row_major float4x4 uShadowMat;  // world -> shadow texture coordinate + depth
    float4 uShadowParams;           // x = on, y = texel size, z = bias, w = strength
    float4 uFlip;                   // x = uv flip of the fullscreen passes (+1 / -1)
    row_major float4x4 uBones[64];  // skinning: one matrix per bone
    float4 uSkin;                   // x = skinning on
    float4 uCamFwd;                 // xyz = forward, w = tan(fovY / 2)
    float4 uCamRight;               // xyz = right,   w = tan(fovX / 2)
    float4 uCamUp;                  // xyz = up
    float4 uSkyParams;              // x = atlas inset (half texel), y = 3, z = 2
};

cbuffer Object : register(b1)
{
    float4 uTint;                   // rgb = tint, a = 1 when a texture is bound
    float4 uParams;                 // per-pass scalars of the effect shaders
};

Texture2D uTexture : register(t0);
SamplerState uSampler : register(s0);
// The second texture: the shadow map in the scene pass, the bloom in the
// composite pass. An entry point that does not read it never touches it.
Texture2D uExtra : register(t1);
SamplerState uExtraSampler : register(s1);

struct VSInput
{
    float3 position : POSITION;
    float3 normal   : NORMAL;
    float2 uv       : TEXCOORD0;
};

// The skinned vertex adds four bone indices and four weights.
struct VSInputSkin
{
    float3 position : POSITION;
    float3 normal   : NORMAL;
    float2 uv       : TEXCOORD0;
    uint4 bones     : BLENDINDICES0;
    float4 weights  : BLENDWEIGHT0;
};

struct PSInput
{
    float4 position : SV_POSITION;
    float3 normal   : NORMAL;
    float2 uv       : TEXCOORD0;
    float3 world    : TEXCOORD1;    // MKOD 1.0.7: world position, for the PBR path
};

PSInput transformVertex(float4 local, float3 localNormal, float2 uv)
{
    PSInput output;
    float4 world = mul(local, uModel);
    output.position = mul(world, uViewProj);
    output.normal = normalize(mul(float4(localNormal, 0.0), uModel).xyz);
    output.uv = uv;
    output.world = world.xyz;
    return output;
}

PSInput VSMain(VSInput input)
{
    return transformVertex(float4(input.position, 1.0), input.normal, input.uv);
}

// The skinned vertex: the four bone matrices are blended by the weights and the
// position, the normal and the world position go through the result, so the
// model matrix afterwards places the whole character in the scene.
PSInput VSSkin(VSInputSkin input)
{
    float4x4 skin = uBones[input.bones.x] * input.weights.x +
                    uBones[input.bones.y] * input.weights.y +
                    uBones[input.bones.z] * input.weights.z +
                    uBones[input.bones.w] * input.weights.w;
    float4 local = mul(float4(input.position, 1.0), skin);
    float3 localNormal = mul(float4(input.normal, 0.0), skin).xyz;
    return transformVertex(local, localNormal, input.uv);
}

// The depth-only pass that fills the shadow map: the vertex stage is VSMain (with
// uModel / uViewProj set to the light's matrices) and the pixel stage only has
// to exist - no colour target is bound and the shadow map keeps the depth.
float4 PSShadow(PSInput input) : SV_TARGET
{
    return float4(1.0, 1.0, 1.0, 1.0);
}

// How much of the directional light reaches this point: 1 in the light, 0 in
// the shadow. A 3x3 box of taps softens the edge, and a point outside the
// shadow volume is lit.
float shadowFactor(float3 world)
{
    if (uShadowParams.x < 0.5)
    {
        return 1.0;
    }
    float4 clip = mul(float4(world, 1.0), uShadowMat);
    float3 p = clip.xyz / clip.w;
    if (p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0 || p.z > 1.0)
    {
        return 1.0;
    }
    float texel = uShadowParams.y;
    float bias = uShadowParams.z;
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            float depth = uExtra.SampleLevel(uExtraSampler, p.xy + float2(x, y) * texel, 0).r;
            sum += (p.z - bias <= depth) ? 1.0 : 0.0;
        }
    }
    return sum / 9.0;
}

// MKOD 1.0.7: Cook-Torrance (GGX distribution, Schlick Fresnel, Smith
// visibility) for one light. `radiance` is colour * intensity * attenuation.
float3 pbrLight(float3 N, float3 V, float3 L, float3 radiance, float3 base, float metallic,
                float roughness)
{
    float3 H = normalize(L + V);
    float NdotL = saturate(dot(N, L));
    float NdotV = saturate(dot(N, V)) + 0.0001;
    float NdotH = saturate(dot(N, H));
    float VdotH = saturate(dot(V, H));
    float a = roughness * roughness;
    float a2 = a * a;
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    float D = a2 / (3.14159265 * d * d + 0.000001);
    float k = (roughness + 1.0);
    k = k * k / 8.0;
    float G = (NdotL / (NdotL * (1.0 - k) + k)) * (NdotV / (NdotV * (1.0 - k) + k));
    float3 F0 = lerp(float3(0.04, 0.04, 0.04), base, metallic);
    float3 F = F0 + (1.0 - F0) * pow(1.0 - VdotH, 5.0);
    float3 specular = (D * G * F) / (4.0 * NdotV * NdotL + 0.0001);
    float3 diffuse = (1.0 - F) * (1.0 - metallic) * base / 3.14159265;
    return (diffuse + specular) * radiance * NdotL;
}

float4 PSMain(PSInput input) : SV_TARGET
{
    float3 normal = normalize(input.normal);
    float3 base = uTint.rgb;
    if (uTint.a > 0.5)
    {
        base = uTexture.Sample(uSampler, input.uv).rgb * uTint.rgb;
    }
    float shadow = lerp(1.0, shadowFactor(input.world), uShadowParams.w);

    if (uMaterial.z > 0.5)
    {
        // --- PBR: one directional light, up to eight point lights ------------
        float3 N = normal;
        float3 V = normalize(uCameraPos.xyz - input.world);
        float metallic = saturate(uMaterial.x);
        float roughness = clamp(uMaterial.y, 0.04, 1.0);
        float3 color = uEmissive.rgb;
        // Ambient: the dielectric part of the surface picks up the ambient term.
        color += base * (1.0 - metallic) * uLightDir.w;
        float3 dirL = -normalize(uLightDir.xyz);  // uLightDir points away from the light
        color += pbrLight(N, V, dirL, uLightColor.rgb * uLightColor.a * shadow, base, metallic,
                          roughness);
        int count = (int)uPointCount.x;
        for (int i = 0; i < count && i < 8; ++i)
        {
            float3 toLight = uPointPos[i].xyz - input.world;
            float dist = length(toLight);
            float radius = max(uPointPos[i].w, 0.0001);
            float attenuation = saturate(1.0 - dist / radius);
            attenuation = attenuation * attenuation;
            float3 L = toLight / max(dist, 0.0001);
            color += pbrLight(N, V, L, uPointColor[i].rgb * uPointColor[i].a * attenuation, base,
                              metallic, roughness);
        }
        return float4(saturate(color), 1.0);
    }

    // --- the classic lambert path (unchanged since 1.0.7) --------------------
    float lambert = saturate(dot(normal, -normalize(uLightDir.xyz)));
    float3 light = uLightDir.w + uLightColor.rgb * (lambert * uLightColor.a * shadow);
    int count = (int)uPointCount.x;
    for (int i = 0; i < count && i < 8; ++i)
    {
        float3 toLight = uPointPos[i].xyz - input.world;
        float dist = length(toLight);
        float radius = max(uPointPos[i].w, 0.0001);
        float attenuation = saturate(1.0 - dist / radius);
        attenuation = attenuation * attenuation;
        float pointTerm = saturate(dot(normal, toLight / max(dist, 0.0001)));
        light += uPointColor[i].rgb * (pointTerm * attenuation * uPointColor[i].a);
    }
    return float4(saturate(base * light), 1.0);
}

// --- the skybox -------------------------------------------------------------
// A triangle that covers the screen; the pixel shader turns each pixel into a
// ray, finds the face of the cubemap it points at and samples the atlas.

struct SkyInput
{
    float4 position : SV_POSITION;
    float2 ndc      : TEXCOORD0;
};

SkyInput VSSky(uint id : SV_VertexID)
{
    float2 ndc = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? 3.0 : -1.0);
    SkyInput output;
    output.position = float4(ndc, 1.0, 1.0);
    output.ndc = ndc;
    return output;
}

float4 PSSky(SkyInput input) : SV_TARGET
{
    float3 dir = normalize(uCamFwd.xyz + uCamRight.xyz * (input.ndc.x * uCamRight.w) +
                           uCamUp.xyz * (input.ndc.y * uCamFwd.w));
    float3 a = abs(dir);
    float2 faceUv;
    int face;
    if (a.x >= a.y && a.x >= a.z)
    {
        if (dir.x > 0.0) { face = 0; faceUv = float2(-dir.z, -dir.y) / a.x; }
        else             { face = 1; faceUv = float2( dir.z, -dir.y) / a.x; }
    }
    else if (a.y >= a.z)
    {
        if (dir.y > 0.0) { face = 2; faceUv = float2(dir.x,  dir.z) / a.y; }
        else             { face = 3; faceUv = float2(dir.x, -dir.z) / a.y; }
    }
    else
    {
        if (dir.z > 0.0) { face = 4; faceUv = float2( dir.x, -dir.y) / a.z; }
        else             { face = 5; faceUv = float2(-dir.x, -dir.y) / a.z; }
    }
    faceUv = saturate(faceUv * 0.5 + 0.5);
    float inset = uSkyParams.x;
    faceUv = clamp(faceUv, inset, 1.0 - inset);
    float2 cell = float2(face % 3, face / 3);
    float2 uv = (cell + faceUv) * float2(1.0 / 3.0, 1.0 / 2.0);
    return float4(uTexture.SampleLevel(uSampler, uv, 0).rgb, 1.0);
}

// --- post-processing --------------------------------------------------------
// VSPost draws one triangle over the screen; uv is the coordinate in the source
// texture. `uFlip.x` is +1 on Direct3D and Vulkan and -1 on OpenGL, whose render
// targets keep their first row at the bottom.

struct PostInput
{
    float4 position : SV_POSITION;
    float2 uv       : TEXCOORD0;
};

PostInput VSPost(uint id : SV_VertexID)
{
    float2 ndc = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? 3.0 : -1.0);
    PostInput output;
    output.position = float4(ndc, 0.0, 1.0);
    output.uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5 * uFlip.x);
    return output;
}

// The bright pass: what is brighter than uTint.x, with a soft knee of uTint.y.
float4 PSBright(PostInput input) : SV_TARGET
{
    float3 color = uTexture.SampleLevel(uSampler, input.uv, 0).rgb;
    float luma = dot(color, float3(0.2126, 0.7152, 0.0722));
    float threshold = uTint.x;
    float knee = max(uTint.y, 0.0001);
    float soft = clamp(luma - threshold + knee, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee);
    float contribution = max(soft, luma - threshold) / max(luma, 0.0001);
    return float4(color * max(contribution, 0.0), 1.0);
}

// One direction of a separable gaussian blur; uTint.xy is the step.
float4 PSBlur(PostInput input) : SV_TARGET
{
    float2 step = uTint.xy;
    float3 sum = uTexture.SampleLevel(uSampler, input.uv, 0).rgb * 0.227027;
    sum += (uTexture.SampleLevel(uSampler, input.uv + step * 1.3846153846, 0).rgb +
            uTexture.SampleLevel(uSampler, input.uv - step * 1.3846153846, 0).rgb) * 0.3162162162;
    sum += (uTexture.SampleLevel(uSampler, input.uv + step * 3.2307692308, 0).rgb +
            uTexture.SampleLevel(uSampler, input.uv - step * 3.2307692308, 0).rgb) * 0.0702702703;
    return float4(sum, 1.0);
}

float3 compositeTonemap(float3 color, float exposure, float tonemap)
{
    color = max(color * exposure, 0.0);
    if (tonemap > 0.5)
    {
        // ACES filmic curve (Narkowicz): the highlights roll off instead of
        // clipping.
        float3 x = color;
        float3 a = x * (2.51 * x + 0.03);
        float3 b = x * (2.43 * x + 0.59) + 0.14;
        color = saturate(a / b);
    }
    return color;
}

// The final image: the HDR scene (uTexture) plus the bloom (uExtra), tonemapped
// and - when uTint.w is set - antialiased. uParams.xy is the size of one texel
// of the scene target.
float4 PSComposite(PostInput input) : SV_TARGET
{
    float exposure = uTint.x;
    float bloom = uTint.y;
    float tonemap = uTint.z;
    float fxaa = uTint.w;
    float2 texel = uParams.xy;
    float3 scene = uTexture.SampleLevel(uSampler, input.uv, 0).rgb;
    float3 glow = uExtra.SampleLevel(uExtraSampler, input.uv, 0).rgb;
    float3 color = compositeTonemap(scene + glow * bloom, exposure, tonemap);
    if (fxaa > 0.5)
    {
        float3 north = compositeTonemap(
            uTexture.SampleLevel(uSampler, input.uv + float2(0.0, -texel.y), 0).rgb + glow * bloom,
            exposure, tonemap);
        float3 south = compositeTonemap(
            uTexture.SampleLevel(uSampler, input.uv + float2(0.0, texel.y), 0).rgb + glow * bloom,
            exposure, tonemap);
        float3 east = compositeTonemap(
            uTexture.SampleLevel(uSampler, input.uv + float2(texel.x, 0.0), 0).rgb + glow * bloom,
            exposure, tonemap);
        float3 west = compositeTonemap(
            uTexture.SampleLevel(uSampler, input.uv + float2(-texel.x, 0.0), 0).rgb + glow * bloom,
            exposure, tonemap);
        float lumaM = dot(color, float3(0.299, 0.587, 0.114));
        float lumaN = dot(north, float3(0.299, 0.587, 0.114));
        float lumaS = dot(south, float3(0.299, 0.587, 0.114));
        float lumaE = dot(east, float3(0.299, 0.587, 0.114));
        float lumaW = dot(west, float3(0.299, 0.587, 0.114));
        float lumaMin = min(lumaM, min(min(lumaN, lumaS), min(lumaE, lumaW)));
        float lumaMax = max(lumaM, max(max(lumaN, lumaS), max(lumaE, lumaW)));
        if (lumaMax - lumaMin > max(0.0312, lumaMax * 0.125))
        {
            float3 average = (north + south + east + west) * 0.25;
            color = lerp(color, average, 0.5);
        }
    }
    return float4(saturate(color), 1.0);
}
