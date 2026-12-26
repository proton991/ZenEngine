#include "NRD.hlsli"
#include "PerPixelGI.h"

cbuffer Frame : register(b0)
{
    float4 viewDepth;
    float3 hitParams;
    float metersPerUnit;
    float2 motionBias;
    uint edgeRings;
    float meanHistoryAge;
    float4 viewOrigin;
    float4 previousViewOrigin;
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
RWTexture2D<float2> outMotion : register(u12);
#ifdef SEPARATE_SPECULAR_GUIDE
#define vec2 float2
#define vec4 float4
#include "gbuffer_coat.glsl"
#undef vec4
#undef vec2
Texture2D<float4> albedo : register(t13);
RWTexture2D<float2> outSpecularMotion : register(u19);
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

// Blend from directional response to the surface guide in GGX slope space.
float BroadLobeShare(float slope)
{
    return smoothstep(0.0, 1.0, 4 * slope);
}

#if defined(SPECULAR) && !defined(SEPARATE_SPECULAR_GUIDE)
// Compare Lambert and GGX at the reflected direction. Multiplying both
// by 4 pi alpha^2 (N.V)^2 avoids singularities at grazing and on mirrors.
float DiffuseGuideShare(float metallic, float alpha, float nv)
{
    const float dielectricF0 = 0.04;
    float dielectric = lerp(dielectricF0, 1.0, pow(1 - nv, 5));
    float diffusePeak = 4 * alpha * alpha * nv * nv * (1 - dielectric) * (1 - metallic);
    float specularPeak = lerp(dielectric, 1.0, metallic);
    // A rough conductor has almost no diffuse response but still reflects
    // a broad cone. Use its RMS amplitude and reflected slope width to
    // fade to the plane guide on the same scale as the diffuse response.
    float broad = BroadLobeShare(alpha * sqrt(specularPeak));
    return max(diffusePeak / (diffusePeak + specularPeak), broad);
}
#endif

float4 Pack(float3 value, float distance, float z, float roughness)
{
    float d = REBLUR_FrontEnd_GetNormHitDist(max(distance, 0.0) * metersPerUnit, z, hitParams, roughness);
    return REBLUR_FrontEnd_PackRadianceAndNormHitDist(value, d, true);
}

#ifdef SPECULAR
bool IsMirrorHit(float roughness, float hitDistance)
{
    return roughness < ZEN_GLOSSY_MIRROR_LIMIT && hitDistance > 0 && hitDistance < ZEN_GI_SKY_DISTANCE;
}

static const float kMirrorWidth2 = ZEN_GLOSSY_MIRROR_LIMIT * ZEN_GLOSSY_MIRROR_LIMIT;

// Limit reuse to nearby directions and similar relative hit depths.
float MirrorWeight(float3 dn, float hitDistance, float tapDistance, float sweep2 = 0)
{
    float dd = (tapDistance - hitDistance) / max(tapDistance, hitDistance);
    return max(0, kMirrorWidth2 - dot(dn, dn)) / (kMirrorWidth2 + dd * dd + sweep2);
}

// Only a mirror has a deterministic first hit. Share its noisy secondary
// lighting across a pixel footprint while preserving the center distance
// for REBLUR's virtual motion. A glossy ray's hit varies with its random
// direction, so distance-weighting those samples would bias the integral.
float3 FilterMirror(int2 p, int2 extent, uint identity, float3 n, float4 center)
{
    float4 sum = float4(center.rgb, 1);
    [unroll]
    for (int i = 0; i < 9; ++i)
    {
        int2 t = p + int2(i % 3 - 1, i / 3 - 1);
        if (i == 4 || any(t < 0) || any(t >= extent))
            continue;
        float4 tap = specular[t];
        float4 mr = material[t];
        if (receiver[t].y != identity || mr.b != 0 || !IsMirrorHit(mr.g, tap.w))
            continue;
        float3 dn = DecodeNormal(normal[t]) - n;
        sum += float4(tap.rgb, 1) * MirrorWeight(dn, center.w, tap.w);
    }
    return sum.rgb / sum.w;
}

float ReflectionConfidence(int2 p, int2 extent, float4 pos, float2 uvMotion, float3 n, uint identity,
                           float3 ng, float planeBlend, float roughness, float hitDistance, float z, bool mirrorHit,
                           bool coated, out bool validReflection)
{
    float confidence = 1;
    validReflection = true;
    int2 offset = int2(round((uvMotion + motionBias) * extent));
    bool eyeMoved = any(viewOrigin != previousViewOrigin);
    if (hitDistance >= 0 && pos.w > 0 && (eyeMoved || any(offset != 0)))
    {
        // REBLUR reads confidence at previous-frame coordinates. Invert
        // the surface flow locally and project the swept normal over the
        // reflected segment of the path.
        float alpha = roughness * roughness;
        float width2 = max(alpha * alpha, 1e-12);
        int2 q = p - offset;
        if (hitDistance > 0 && hitDistance < ZEN_GI_SKY_DISTANCE && any(offset != 0) && all(q >= 0) && all(q < extent))
        {
            float3 other = DecodeNormal(normal[q]);
            float4 adjacent = material[q];
#ifdef SEPARATE_SPECULAR_GUIDE
            if (GBufferHasCoat(adjacent))
                other = DecodeNormal(GBufferCoatOct(adjacent));
#endif
            float distance = hitDistance * metersPerUnit;
            float3 dn = n - other;
            // The joint guide already removes part of a broad lobe's normal-map
            // variation. On one plane, only the remaining slope sweeps the guide.
            if (planeBlend > 0 && !mirrorHit && adjacent.b == 0 && adjacent.g >= ZEN_GLOSSY_MIRROR_LIMIT
                && dot(other, ng) >= 0 && SamePlane(q, identity, ng))
            {
                dn *= 1 - planeBlend;
            }
            float3 delta = dn * (distance / (z + distance));
            confidence = width2 / (width2 + dot(delta, delta));

            // Nearby mirror hits can remain coherent across many GGX slope
            // widths. A normal rotation turns the ray by twice the angle.
            // Project its sweep back to receiver depth so distant details
            // lose support as their displacement grows.
            if (mirrorHit && !coated && confidence < 1 && adjacent.b == 0 && receiver[q].y == identity)
            {
                float tapDistance = specular[q].w;
                if (IsMirrorHit(adjacent.g, tapDistance))
                {
                    float3 sweep = dn * (2 * distance / max(z, 1e-6));
                    confidence = max(confidence, MirrorWeight(dn, hitDistance, tapDistance, dot(sweep, sweep)));
                }

                // At a receding silhouette REBLUR can read confidence from
                // another receiver. Reject motion here if the swept normals
                // have no mirror support, even when the adjacent ray hit sky.
                int2 previous = p + offset;
                if (eyeMoved && dot(dn, dn) >= kMirrorWidth2 && all(previous >= 0) && all(previous < extent))
                {
                    validReflection = receiver[previous].y == identity;
                }
            }
        }

        // A view change alone does not invalidate a deterministic hit.
        if (!mirrorHit)
        {
            // A change in view rotates the reflection by twice the
            // corresponding half-vector change, even at zero screen motion.
            float3 V = normalize(viewOrigin.xyz - viewOrigin.w * pos.xyz);
            float3 prevV = normalize(previousViewOrigin.xyz - previousViewOrigin.w * pos.xyz);
            float3 viewStep = 0.5 * (V - prevV);
            float viewSlope2 = dot(viewStep, viewStep);
            float directional = 1 - BroadLobeShare(alpha);
            float w = width2 / (width2 + viewSlope2);
            confidence = min(confidence, lerp(1.0, w * w, directional));
            // Keep subpixel samples in the same reprojection footprint.
            validReflection = all(offset == 0) || directional <= 0.5 || viewSlope2 * meanHistoryAge * meanHistoryAge <= width2;
        }
    }
    return confidence;
}
#endif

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
    float planeBlend = 0;
    float3 guideNormal = ng;
    float guideRoughness = roughness;
#if defined(SPECULAR) && !defined(SEPARATE_SPECULAR_GUIDE)
    // A steep normal map can isolate a single texel on a continuous plane.
    // Blend toward the plane in proportion to the broad lobe weight and
    // mix the lobe widths in GGX slope space. Keep directional guides for
    // specular-only and anisotropic surfaces, and avoid opposing normals.
    float alpha = roughness * roughness;
    bool joint = s.a > 0 && surface.b == 0 && dot(n, ng) >= 0;
    float3 view = viewOrigin.xyz - viewOrigin.w * pos.xyz;
    float nv = saturate(dot(view, ng) * rsqrt(max(dot(view, view), 1e-20)));
    float share = joint ? DiffuseGuideShare(surface.r, alpha, nv) : 0;
    planeBlend = sqrt(share);
    guideNormal = normalize(lerp(n, ng, planeBlend));
    guideRoughness = sqrt(lerp(alpha, 1, share));
#endif
    outNormal[p] = NRD_FrontEnd_PackNormalAndRoughness(guideNormal, guideRoughness, float(facing | (uint(s.a <= 0) << 1u)));
    outDepth[p] = z;
    // Do not expose the receiver's motion texture as NRD's read/write IN_MV.
    const float2 invalidMotion = float2(2, 2);
    float2 uvMotion = pos.w > 0 ? motion[p] * 0.5 : invalidMotion;
    // The cosine integral over the visible geometric hemisphere is
    // pi * (1 + N.Ng) / 2. Factor out that response before sharing lighting
    // across normal-map texels. REBLURResolve restores the per-texel factor.
    float projected = saturate(0.5 + 0.5 * dot(n, ng));
    outDiffuse[p] = Pack(projected > 0 ? (s.rgb + b.rgb) / projected : 0, b.a, z, 1);
#ifdef SPECULAR
    bool coated = false;
#ifdef SEPARATE_SPECULAR_GUIDE
    coated = GBufferHasCoat(surface);
    if (coated)
    {
        n = DecodeNormal(GBufferCoatOct(surface));
        roughness = DecodeGBufferCoatRoughness(albedo[p].a);
    }
    guideRoughness = roughness;
    outSpecularNormal[p] = NRD_FrontEnd_PackNormalAndRoughness(n, roughness, float(facing | (uint(coated) << 1u)));
#endif
    // Match the traced lobe. The spatial filter reads base normals only.
    bool mirrorHit = (surface.b == 0 || coated) && IsMirrorHit(roughness, r.w);
    if (mirrorHit && !coated)
        r.rgb = FilterMirror(p, int2(width, height), surfaceId.y, n, r);
    // Hit distance normalization must match the roughness packed for NRD.
    outSpecular[p] = Pack(r.rgb, r.a, z, guideRoughness);
    if (all(p == 0))
        outDiffuseConfidence[uint2(0, 0)] = 1;

    bool validReflection;
    outSpecularConfidence[p] = ReflectionConfidence(p, int2(width, height), pos, uvMotion, n, surfaceId.y,
                                                   ng, planeBlend, roughness, r.w, z, mirrorHit, coated, validReflection);
    // Zero confidence still retains part of the previous sample in REBLUR.
    // Mark invalid reflection reprojections out of bounds, preserving diffuse
    // motion when the guides are shared and diffuse lighting is present.
#ifdef SEPARATE_SPECULAR_GUIDE
    outSpecularMotion[p] = validReflection ? uvMotion : invalidMotion;
#else
    if (!validReflection && (s.a <= 0 || surface.r == 1))
        uvMotion = invalidMotion;
#endif
#endif
    outMotion[p] = uvMotion;
}
