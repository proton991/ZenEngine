#include "NRD.hlsli"

cbuffer Frame : register(b0)
{
    float4 viewDepth;
    float3 hitParams;
    float metersPerUnit;
    float2 motionBias;
    uint edgeRings;
    float padding;
};
Texture2D<float4> position : register(t1);
Texture2D<float2> motion : register(t2);
Texture2D<float2> normal : register(t3);
Texture2D<uint2> receiver : register(t17);
[[vk::image_format("unknown")]] RWTexture2D<uint> outFootprint : register(u18);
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

float3 GeometricNormal(uint packed)
{
    return DecodeNormal(float2(packed & 65535, packed >> 16) / 65535.0);
}

// Test both the receiver (including facing) and the local plane. A
// single mesh can contain the two sides of a sharp crease.
bool SamePlane(int2 q, uint identity, float3 ng)
{
    uint2 tap = receiver[q];
    return tap.y == identity && dot(ng, GeometricNormal(tap.x)) >= 0.995;
}

uint ReceiverFootprint(int2 p, int2 last, uint identity, float3 ng)
{
    uint inner = 0;
    uint outer = 0;
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        int2 d = int2((i & 1) * 2 - 1, (i & 2) - 1);
        inner += uint(!SamePlane(clamp(p + d, 0, last), identity, ng));
        outer += uint(!SamePlane(clamp(p + 3 * d, 0, last), identity, ng));
    }
    // A crease in the bilinear footprint can invalidate the entire
    // reprojection. If only the wider history repair stencil crosses a
    // crease, the center is one grid step farther from the edge. Drop
    // one ring to limit how far contact shadows spread.
    uint rings = inner != 0 ? edgeRings : (outer != 0 && edgeRings > 0 ? edgeRings - 1 : 0);
    return (inner + outer) | (rings << 4u);
}

#if defined(SPECULAR) && !defined(SEPARATE_SPECULAR_GUIDE)
// A joint dispatch uses one guide for diffuse and glossy lighting. Estimate
// their relative peaks at normal incidence after factoring out base color.
// Multiplying both Lambert and GGX by 4 pi alpha^2 avoids a mirror singularity.
float DiffuseGuideShare(float metallic, float alpha)
{
    const float dielectricF0 = 0.04;
    float diffusePeak = 4 * alpha * alpha * (1 - dielectricF0) * (1 - metallic);
    float specularPeak = lerp(dielectricF0, 1.0, metallic);
    // A rough conductor has almost no diffuse response but still reflects
    // a broad cone. Use its RMS amplitude and reflected slope width to
    // fade to the plane guide on the same scale as the diffuse response.
    float broad = smoothstep(0.0, 1.0, 4 * alpha * sqrt(specularPeak));
    return max(diffusePeak / (diffusePeak + specularPeak), broad);
}
#endif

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
    uint2 surfaceId = receiver[p];
    float3 ng = GeometricNormal(surfaceId.x);
    uint footprint = 0;
    if (edgeRings != 0)
    {
        footprint = s.a > 0 ? ReceiverFootprint(p, int2(width, height) - 1, surfaceId.y, ng) : 128u;
    }
    outFootprint[p] = footprint;
    // The two material bits isolate opposite windings and separate
    // invalid diffuse samples (or the coat on the specular guide).
    uint facing = surfaceId.y & 1u;
    float3 guideNormal = ng;
    float guideRoughness = roughness;
#if defined(SPECULAR) && !defined(SEPARATE_SPECULAR_GUIDE)
    // A steep normal map can isolate a single texel on a continuous plane.
    // Blend toward the plane in proportion to the broad lobe weight and
    // mix the lobe widths in GGX slope space. Keep directional guides for
    // specular-only and anisotropic surfaces, and avoid opposing normals.
    float alpha = roughness * roughness;
    bool joint = s.a > 0 && surface.b == 0 && dot(n, ng) >= 0;
    float share = joint ? DiffuseGuideShare(surface.r, alpha) : 0;
    guideNormal = normalize(lerp(n, ng, sqrt(share)));
    guideRoughness = sqrt(lerp(alpha, 1, share));
#endif
    outNormal[p] = NRD_FrontEnd_PackNormalAndRoughness(guideNormal, guideRoughness, float(facing | (uint(s.a <= 0) << 1u)));
    outDepth[p] = z;
    // Do not expose the receiver's motion texture as NRD's read/write IN_MV.
    float2 uvMotion = pos.w > 0 ? motion[p] * 0.5 : float2(2, 2);
    outMotion[p] = float4(uvMotion, 0, 0);
    // The cosine integral over the visible geometric hemisphere is
    // pi * (1 + N.Ng) / 2. Factor out that response before sharing lighting
    // across normal-map texels. REBLURResolve restores the per-texel factor.
    float projected = saturate(0.5 + 0.5 * dot(n, ng));
    outDiffuse[p] = Pack(projected > 0 ? (s.rgb + b.rgb) / projected : 0, b.a, z, 1);
#ifdef SPECULAR
#ifdef SEPARATE_SPECULAR_GUIDE
    bool coated = GBufferHasCoat(surface);
    if (coated)
    {
        n = DecodeNormal(GBufferCoatOct(surface));
        roughness = DecodeGBufferCoatRoughness(albedo[p].a);
    }
    guideRoughness = roughness;
    outSpecularNormal[p] = NRD_FrontEnd_PackNormalAndRoughness(n, roughness, float(facing | (uint(coated) << 1u)));
#endif
    // Hit distance normalization must match the roughness packed for NRD.
    outSpecular[p] = Pack(r.rgb, r.a, z, guideRoughness);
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
        // A change of normal displaces the reflected hit in proportion
        // to the reflected segment. Project that displacement over the
        // full path so distant detail responds to motion on curved mirrors.
        float hitDistance = r.w * metersPerUnit;
        float3 delta = (n - other) * (hitDistance / (z + hitDistance));
        float alpha = roughness * roughness;
        float width2 = max(alpha * alpha, 1e-12);
        confidence = width2 / (width2 + dot(delta, delta));
    }
    outSpecularConfidence[p] = confidence;
#endif
}
