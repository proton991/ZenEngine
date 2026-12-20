#include "NRD.hlsli"

cbuffer Frame : register(b0)
{
    float4 viewDepth;
    float3 hitParams;
    float metersPerUnit;
    float2 motionBias;
    float2 padding;
};
Texture2D<float4> position : register(t1);
Texture2D<float2> motion : register(t2);
Texture2D<float2> normal : register(t3);
Texture2D<float4> material : register(t4);
Texture2D<float4> sky : register(t5);
Texture2D<float4> bounce : register(t6);
#ifdef SPECULAR
Texture2D<float4> specular : register(t7);
[[vk::image_format("rgba16f")]] RWTexture2D<float4> outSpecular : register(u8);
[[vk::image_format("unknown")]] RWTexture2D<float> outSpecularConfidence : register(u15);
[[vk::image_format("unknown")]] RWTexture2D<float> outDiffuseConfidence : register(u16);
#endif
[[vk::image_format("rgba16f")]] RWTexture2D<float4> outDiffuse : register(u9);
RWTexture2D<float> outDepth : register(u10);
[[vk::image_format("unknown")]] RWTexture2D<float4> outNormal : register(u11);
RWTexture2D<float4> outMotion : register(u12);
#ifdef SEPARATE_SPECULAR_GUIDE
#define vec2 float2
#define vec4 float4
#include "gbuffer_coat.glsl"
#undef vec4
#undef vec2
Texture2D<float4> albedo : register(t13);
[[vk::image_format("unknown")]] RWTexture2D<float4> outSpecularNormal : register(u14);
#endif

float3 DecodeNormal(float2 encoded)
{
    float2 xy = encoded * 2 - 1;
    float3 n = float3(xy, 1 - abs(xy.x) - abs(xy.y));
    n.xy -= float2(n.x < 0 ? -1 : 1, n.y < 0 ? -1 : 1) * saturate(-n.z);
    return normalize(n);
}

float4 Pack(float3 value, float distance, float z, float roughness)
{
    float d = REBLUR_FrontEnd_GetNormHitDist(max(distance, 0.0) * metersPerUnit, z, hitParams, roughness);
    return REBLUR_FrontEnd_PackRadianceAndNormHitDist(value, d, true);
}

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
    uint width, height;
    sky.GetDimensions(width, height);
    if (p.x >= width || p.y >= height)
        return;

    float4 s = sky[p];
    float4 b = bounce[p];
    bool valid = s.a > 0;
#ifdef SPECULAR
    float4 r = specular[p];
    valid = valid || r.a >= 0;
#endif
    float4 pos = position[p];
    float z = valid ? abs(dot(viewDepth, float4(pos.xyz, 1))) : 1e6;
    float3 n = DecodeNormal(normal[p]);
    float4 surface = material[p];
    float roughness = surface.g;
    outNormal[p] = NRD_FrontEnd_PackNormalAndRoughness(n, roughness, float(s.a <= 0));
    outDepth[p] = z;
    // Do not expose the receiver's motion texture as NRD's read/write IN_MV.
    float2 uvMotion = pos.w > 0 ? motion[p] * 0.5 : float2(2, 2);
    outMotion[p] = float4(uvMotion, 0, 0);
    outDiffuse[p] = Pack(s.rgb + b.rgb, b.a, z, 1);
#ifdef SPECULAR
#ifdef SEPARATE_SPECULAR_GUIDE
    bool coated = GBufferHasCoat(surface);
    if (coated)
    {
        n = DecodeNormal(GBufferCoatOct(surface));
        roughness = DecodeGBufferCoatRoughness(albedo[p].a);
    }
    outSpecularNormal[p] = NRD_FrontEnd_PackNormalAndRoughness(n, roughness, float(coated));
#endif
    outSpecular[p] = Pack(r.rgb, r.a, z, roughness);
    if (all(p == 0))
        outDiffuseConfidence[uint2(0, 0)] = 1;

    // NRD samples confidence at previous-frame coordinates. Invert the
    // de-jittered surface flow locally to estimate the swept normal there.
    float confidence = 1;
    int2 offset = int2(round((uvMotion + motionBias) * float2(width, height)));
    int2 q = int2(p) - offset;
    if (r.w > 0 && r.w < 65504 && pos.w > 0 && any(offset != 0) && all(q >= 0) && all(q < int2(width, height)))
    {
        float3 other = DecodeNormal(normal[q]);
#ifdef SEPARATE_SPECULAR_GUIDE
        float4 adjacent = material[q];
        if (GBufferHasCoat(adjacent))
            other = DecodeNormal(GBufferCoatOct(adjacent));
#endif
        // The GGX slope scale is roughness squared. A sweep across many
        // lobe widths makes the previous reflected radiance unreliable.
        // Scale the sweep by the receiver's fraction of the full path so
        // distant reflections retain more of their history.
        float3 delta = (n - other) * (z / (z + r.w * metersPerUnit));
        float alpha = roughness * roughness;
        float width2 = max(alpha * alpha, 1e-12);
        confidence = width2 / (width2 + dot(delta, delta));
    }
    outSpecularConfidence[p] = confidence;
#endif
}
