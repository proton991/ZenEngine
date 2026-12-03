// Lumen's ScreenProbeFilterGatherTracesCS (Doc/HybridGI/LumenProbeModePlan.md section 6), one pass of three, one 64-lane
// group per probe: each octahedral texel averages itself and the same texel of the uniform probes in the four
// neighbouring tiles, weighted by their depth and by the angle to the neighbour's hit. Sky, bounce and the escape
// fraction share the weights. Adaptive probes filter with the uniform probes around their own tile, as in Lumen
// (FILTER_SEARCH_ADAPTIVE_PROBES 0). The last pass also writes the luminance the next frame's rays are guided by.
#define LUMEN_ADAPTIVE_UNUSED
#define LUMEN_RADIANCE_READ
#define LUMEN_HIT_DISTANCE_READ
#define LUMEN_FILTER_WRITE
#define LUMEN_DISOCCLUSION_READ
#include "lumen_probe.glsl"
layout(local_size_x = ZEN_LUMEN_PROBE_RAYS) in;
// r.Lumen.ScreenProbeGather.SpatialFilterPositionWeightScale and SpatialFilterMaxRadianceHitAngle (10 degrees).
const float kLumenFilterPositionWeightScale = 1000.0;
const float kLumenFilterMaxHitAngle         = 10.0 * HYBRID_PI / 180.0;
// Lumen's GetFilterPositionWeight: how close a neighbour's depth is to the probe's.
float LumenFilterPositionWeight(float neighbourDepth, float depth)
{
    float relative = (neighbourDepth - depth) / depth;
    return exp2(-kLumenFilterPositionWeightScale * relative * relative);
}
// Lumen's GetScreenProbeMoving: the share of a probe's traces that hit moving geometry, which relaxes the angle test
// and widens the kernel. Our hits carry no velocity yet (plan section 9), so no probe counts as moving and the wider
// kernel stays an unused hook.
float LumenProbeTracesMoving(uint index)
{
    return 0.0;
}
// Lumen's GatherNeighborRadiance: the same texel of the uniform probe in a neighbouring tile, weighted by its depth and,
// unless relaxed, by the angle between this texel's direction and the neighbour's hit seen from the probe.
void LumenGatherNeighbour(ivec2       tile,
                          uint        lane,
                          ScreenProbe probe,
                          vec3        direction,
                          float       depth,
                          float       hitDistance,
                          bool        relax,
                          inout vec3  sky,
                          inout vec3  bounce,
                          inout float escape,
                          inout float total)
{
    if (all(greaterThanEqual(tile, ivec2(0))) && all(lessThan(tile, ivec2(screenProbe.grid.xy))))
    {
        uint        neighbourIndex = LumenProbeTileIndex(uvec2(tile));
        ScreenProbe neighbour      = probes[neighbourIndex];
        uint        texel          = LumenProbeTexelAddress(neighbourIndex, lane);
        float       neighbourHit   = lumenHitDistance[texel];
        float       weight =
            neighbour.position.w != 0.0 ? LumenFilterPositionWeight(LumenProbeSceneDepth(neighbour.position.xyz), depth) : 0.0;
        if (weight > 0.0 && neighbourHit >= 0.0)
        {
            if (!relax)
            {
                // Lumen clamps the neighbour's hit distance to our own. This keeps contact shadows: a long neighbour hit
                // gives a small angle and biases toward distant light.
                neighbourHit  = hitDistance >= 0.0 ? min(neighbourHit, hitDistance) : neighbourHit;
                vec3  toHit   = neighbour.position.xyz + direction * neighbourHit - probe.position.xyz;
                float cosine  = dot(toHit, direction) / max(length(toHit), 1e-20);
                weight       *= 1.0 - clamp(acos(clamp(cosine, -1.0, 1.0)) / kLumenFilterMaxHitAngle, 0.0, 1.0);
            }
            uint address  = texel * ZEN_LUMEN_PROBE_RADIANCE_WORDS;
            sky          += ProbeUnpackRGBE(lumenRadiance[address]) * weight;
            bounce       += ProbeUnpackRGBE(lumenRadiance[address + 1u]) * weight;
            escape       += uintBitsToFloat(lumenRadiance[address + 2u]) * weight;
            total        += weight;
        }
    }
}
void main()
{
    uint index = ProbeGroupIndex();
    uint lane  = gl_LocalInvocationID.x;
    if (index < screenProbe.grid.w)
    {
        ScreenProbe probe   = probes[index];
        uint        texel   = LumenProbeTexelAddress(index, lane);
        uint        address = texel * ZEN_LUMEN_PROBE_RADIANCE_WORDS;
        vec3        sky     = vec3(0);
        vec3        bounce  = vec3(0);
        float       escape  = 0.0;
        // A probe without a surface keeps no light.
        if (probe.position.w != 0.0)
        {
            float depth  = LumenProbeSceneDepth(probe.position.xyz);
            uvec2 tile   = LumenProbeTile(probe.source.yz);
            uvec2 cell   = uvec2(lane % ZEN_LUMEN_PROBE_OCTAHEDRON, lane / ZEN_LUMEN_PROBE_OCTAHEDRON);
            vec2  uv     = (vec2(cell) + LumenProbeTexelCenter(tile)) / float(ZEN_LUMEN_PROBE_OCTAHEDRON);
            vec3  dir    = LumenEquiAreaDirection(uv);
            float hit    = lumenHitDistance[texel];
            bool  moving = LumenProbeTracesMoving(index) > .01;
            bool  relax  = moving || lumenDisocclusion[index] != 0u;
            float total  = 0.0;
            // A texel no ray landed in (hit distance -1) takes its light from the neighbours alone.
            if (hit >= 0.0)
            {
                sky    = ProbeUnpackRGBE(lumenRadiance[address]);
                bounce = ProbeUnpackRGBE(lumenRadiance[address + 1u]);
                escape = uintBitsToFloat(lumenRadiance[address + 2u]);
                total  = 1.0;
            }
            const ivec2 crossOffsets[4] = ivec2[](ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1));
            for (uint offset = 0u; offset < 4u; ++offset)
            {
                LumenGatherNeighbour(ivec2(tile) + crossOffsets[offset], lane, probe, dir, depth, hit, relax, sky, bounce,
                                     escape, total);
            }
            // Lumen widens the kernel where the temporal filter will be shortened.
            if (moving)
            {
                const ivec2 wideOffsets[8] = ivec2[](ivec2(-2, 0), ivec2(2, 0), ivec2(0, -2), ivec2(0, 2), ivec2(-1, 1),
                                                     ivec2(1, 1), ivec2(-1, -1), ivec2(1, -1));
                for (uint offset = 0u; offset < 8u; ++offset)
                {
                    LumenGatherNeighbour(ivec2(tile) + wideOffsets[offset], lane, probe, dir, depth, hit, relax, sky, bounce,
                                         escape, total);
                }
            }
            sky    = total > 0.0 ? sky / total : sky;
            bounce = total > 0.0 ? bounce / total : bounce;
            escape = total > 0.0 ? escape / total : escape;
        }
        lumenFilteredRadiance[address]      = ProbePackRGBE(sky);
        lumenFilteredRadiance[address + 1u] = ProbePackRGBE(bounce);
        lumenFilteredRadiance[address + 2u] = floatBitsToUint(escape);
#ifdef LUMEN_LUMINANCE_WRITE
        lumenLuminance[texel] = HybridLuminance(sky + bounce);
#endif
    }
}
