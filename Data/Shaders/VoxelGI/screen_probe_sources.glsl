// Screen probes integrate the residual environment. Each source tile (a compact sun) is lit per
// pixel instead, so its visibility is resolved at pixel resolution and never enters the probes'
// sparse Monte Carlo estimates. Like the deferred receiver visibility, a coarse pass traces every
// eighth pixel and the full-resolution pass traces only where coplanar coarse samples disagree.
// Each source is treated as directional (screen_probe_sources_setup.comp): its ray follows the
// tile's median direction, which lies in the source, and carries the tile's energy, so the result
// is noise free.
#define HYBRID_HARDWARE_PROVIDER 1
#include "hybrid_provider.glsl"
#include "hybrid_guides.glsl"
#include "hybrid_sampling.glsl"
#include "Graphics/Shared/EnvironmentSampling.h"
#include "Graphics/Shared/ScreenProbeGI.h"
#include "screen_probe_source_lights.glsl"
#ifdef SCREEN_PROBE_BINARY_SOURCES
#    define SOURCE_FORMAT r32ui
#else
#    define SOURCE_FORMAT rgba32ui
#endif
#ifdef SCREEN_PROBE_SOURCES_COARSE
layout(set = 1, binding = 130, SOURCE_FORMAT) uniform writeonly uimage2D coarseSourceVisibility;
#else
layout(set = 1, binding = 129, SOURCE_FORMAT) uniform writeonly uimage2D probeSourceVisibility;
layout(set = 1, binding = 130) uniform usampler2D coarseSourceVisibility;
#endif
#include "screen_probe_source_packing.glsl"
layout(local_size_x = 8, local_size_y = 8) in;
// Per-source 32-bit packing (one channel per compact sky source 0..3):
//   0u           : exact binary occluded (0)
//   0xffffffffu  : exact binary unobstructed (1)
//   otherwise    : packUnorm4x8(vec4(rgbTransmittance, 0.5)) (fractional/chromatic)
uint PackSourceTransmittance(vec3 transmittance)
{
    uint packed = 0u;
    if (all(greaterThanEqual(transmittance, vec3(1.0))))
    {
        packed = 0xffffffffu;
    }
    else if (any(greaterThan(transmittance, vec3(0.0))))
    {
        packed = packUnorm4x8(vec4(clamp(transmittance, vec3(0.0), vec3(1.0)), 0.5));
        if (packed == 0u)
        {
            packed = 0x80000000u;
        }
    }
    return packed;
}
bool SourcePackingIsBinary(uint packed)
{
    return packed == 0u || packed == 0xffffffffu;
}
// Bits of the sources above the receiver's geometric horizon.
uint SourceCandidates(vec3 geometric)
{
    uint candidates = 0u;
    for (uint source = 0u; source < ZEN_ENVIRONMENT_MAX_SOURCES; ++source)
    {
        vec4 direction = sourceLights[2u * source];
        if (direction.w > 0.0 && dot(geometric, direction.xyz) > 0.0)
        {
            candidates |= 1u << source;
        }
    }
    return candidates;
}
#include "ray_optical_interface.glsl"

// The analytic sky term integrates paths that preserve the proposal direction.
// A slab may translate that connection. A curved dielectric generally bends
// it away from the source, leaving that path to the probe transport estimator.
vec3 ProbeSourceTransmittance(vec3 origin, vec3 direction)
{
    if (!kTraceMaterialLayers || !kTraceSolidMedia)
    {
        return HardwareRayTransmittance(origin, direction, 1e20);
    }
    vec3           initial = direction;
    vec3           weight  = vec3(1);
    vec3           result  = vec3(0);
    RayMediumState media;
    BeginRayMedia(media);
    bool dispersive = false;
    for (uint i = 0u; i <= kRayContinuationLimit; ++i)
    {
        HardwareRayHit hit = HardwareMaskedQuery(origin, direction, 1e20, true, ZEN_RAY_MASK_SHADOW_CASTER);
        if (!hit.ray.hit)
        {
            result = RayDirectionPreserved(initial, direction) ? weight : vec3(0);
            break;
        }
        float segment  = length(hit.ray.position - origin);
        weight        *= RayMediumAttenuation(media.materials[media.depth], segment);
        float coverage;
        vec3  transmission;
        bool  continues = RayLayerContinuation(hit.ray.triangle, hit.barycentrics, direction, coverage, transmission);
        if (!continues)
        {
            break;
        }
        uint crossing  = RayLayerCrossing(continues, coverage, hit.ray.triangle, direction);
        vec3 optical   = crossing >= kRadianceEnter ? RayInterfaceNormal(hit.ray, direction) : hit.ray.normal;
        bool reflected = AdvanceRayInterface(crossing, hit.material, optical, hit.ray.normal, transmission, segment, 1, media,
                                             direction, weight, dispersive);
        origin         = HybridTraceOrigin(hit.ray.position, reflected ? hit.ray.normal : -hit.ray.normal, 0.0);
    }
    return result;
}

// Packed RGB transmittance of each candidate source the receiver sees.
uvec4 TraceSources(vec3 position, vec3 geometric, uint candidates)
{
    uvec4 visible = uvec4(0u);
    vec3  origin  = HybridTraceOrigin(position, geometric, 0.0);
    while (candidates != 0u)
    {
        int source       = findLSB(candidates);
        candidates      &= candidates - 1u;
        vec3 trans        = ProbeSourceTransmittance(origin, sourceLights[2 * source].xyz);
        visible[source]  = PackSourceTransmittance(trans);
    }
    return visible;
}
#ifndef SCREEN_PROBE_SOURCES_COARSE
shared vec3  sCoarsePos[9];
shared vec3  sCoarseGeom[9];
shared uvec2 sCoarseMeta[9]; // (identity, valid)
shared uvec4 sCoarseBits[9];

void LoadCoarseNeighborhood()
{
    uint lane = gl_LocalInvocationIndex;
    if (lane < 9u)
    {
        const int stride      = int(ZEN_SCREEN_PROBE_SOURCE_STRIDE);
        ivec2     coarseSize  = textureSize(coarseSourceVisibility, 0);
        ivec2     depthSize   = textureSize(receiverDepth, 0);
        ivec2     coarse      = clamp(ivec2(gl_WorkGroupID.xy) + ivec2(int(lane % 3u) - 1, int(lane / 3u) - 1), ivec2(0),
                                      coarseSize - 1);
        ivec2     samplePixel = min(coarse * stride + stride / 2, depthSize - 1);
        bool      valid       = texelFetch(receiverDepth, samplePixel, 0).r < 1.0;
        sCoarsePos[lane]      = valid ? HybridPosition(samplePixel) : vec3(0.0);
        sCoarseGeom[lane]     = valid ? HybridGeometricNormal(samplePixel) : vec3(0.0);
        sCoarseMeta[lane]     = uvec2(texelFetch(receiverSurface, samplePixel, 0).g, valid ? 1u : 0u);
        sCoarseBits[lane]     = SourceVisibilityChannels(texelFetch(coarseSourceVisibility, coarse, 0));
    }
    barrier();
}

// Reuse the visibility of the surrounding coarse samples only where all four lie on this surface,
// agree, and are exact binary (0 or 1). Any fractional/transmissive coarse tap forces per-pixel tracing.
uvec4 RefinedSourceVisibility(ivec2 pixel, vec3 position, vec3 geometric, uint candidates)
{
    const int stride     = int(ZEN_SCREEN_PROBE_SOURCE_STRIDE);
    uvec4     firstBits  = uvec4(0u);
    uint      agreeMask  = 0xffffffffu;
    uint      binaryMask = 0xffffffffu;
    bool      support    = true;
    uint      identity   = texelFetch(receiverSurface, pixel, 0).g;
    ivec2     wgBase     = ivec2(gl_WorkGroupID.xy) - 1;
    ivec2     base       = ivec2(floor((vec2(pixel) - float(stride / 2)) / float(stride)));
    bool      exact      = all(equal(pixel % stride, ivec2(stride / 2)));
    for (uint tap = 0u; tap < (exact ? 1u : 4u); ++tap)
    {
        ivec2 localOffset = clamp(base + ivec2(tap & 1u, tap >> 1u) - wgBase, ivec2(0), ivec2(2));
        uint  slot        = uint(localOffset.y * 3 + localOffset.x);
        vec3  other       = sCoarseGeom[slot];
        vec3  delta       = sCoarsePos[slot] - position;
        float limit       = max(1e-6, length(delta) * .02);
        uvec2 meta        = sCoarseMeta[slot];
        bool  coplanar    = meta.x == identity && meta.y != 0u && dot(geometric, other) > .995
                         && max(abs(dot(delta, geometric)), abs(dot(delta, other))) <= limit;
        uvec4 bits        = sCoarseBits[slot];
        if (tap == 0u)
        {
            firstBits = bits;
        }
        for (uint s = 0u; s < ZEN_ENVIRONMENT_MAX_SOURCES; ++s)
        {
            if (bits[s] != firstBits[s])
            {
                agreeMask &= ~(1u << s);
            }
            if (!SourcePackingIsBinary(bits[s]))
            {
                binaryMask &= ~(1u << s);
            }
        }
        support = support && coplanar;
    }
    uint  reusable = support ? (candidates & agreeMask & binaryMask) : 0u;
    uint  pending  = candidates & ~reusable;
    uvec4 traced   = TraceSources(position, geometric, pending);
    uvec4 result   = uvec4(0u);
    for (uint s = 0u; s < ZEN_ENVIRONMENT_MAX_SOURCES; ++s)
    {
        uint bit  = 1u << s;
        result[s] = (reusable & bit) != 0u ? firstBits[s] : traced[s];
    }
    return result;
}
#endif

uvec4 SourceStorageValue(uvec4 channels)
{
#ifdef SCREEN_PROBE_BINARY_SOURCES
    return uvec4((channels.x & 1u) | (channels.y & 2u) | (channels.z & 4u) | (channels.w & 8u), 0, 0, 0);
#else
    return channels;
#endif
}
#ifdef SCREEN_PROBE_SOURCES_COARSE
// Geometric source visibility at the center of every eighth pixel in each direction.
void main()
{
    ivec2 coarse = ivec2(gl_GlobalInvocationID.xy);
    if (all(lessThan(coarse, imageSize(coarseSourceVisibility))))
    {
        ivec2 pixel   = min(coarse * int(ZEN_SCREEN_PROBE_SOURCE_STRIDE) + int(ZEN_SCREEN_PROBE_SOURCE_STRIDE / 2),
                            textureSize(receiverDepth, 0) - 1);
        uvec4 visible = uvec4(0u);
        if (texelFetch(receiverDepth, pixel, 0).r < 1.0)
        {
            vec3 geometric = HybridGeometricNormal(pixel);
            visible        = TraceSources(HybridPosition(pixel), geometric, SourceCandidates(geometric));
        }
        imageStore(coarseSourceVisibility, coarse, SourceStorageValue(visible));
    }
}
#else
void main()
{
    LoadCoarseNeighborhood();
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (HybridInView(pixel))
    {
        uvec4 visible = uvec4(0u);
        if (texelFetch(receiverDepth, pixel, 0).r < 1.0)
        {
            vec3 geometric  = HybridGeometricNormal(pixel);
            uint candidates = SourceCandidates(geometric);
            if (candidates != 0u)
            {
                visible = RefinedSourceVisibility(pixel, HybridPosition(pixel), geometric, candidates);
            }
        }
        imageStore(probeSourceVisibility, pixel, SourceStorageValue(visible));
    }
}
#endif
