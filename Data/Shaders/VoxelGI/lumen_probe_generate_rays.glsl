// The Lumen probes' ray directions (Doc/HybridGI/LumenProbeModePlan.md section 4), one 64-lane group per probe: Lumen's
// BRDF PDF (ScreenProbeGatherScreenDataCS), lighting PDF (ScreenProbeComputeLightingProbabilityDensityFunctionCS) and
// ray refinement (ScreenProbeGenerateRaysCS). The rays go to the shared hit records (screen_probe_hits.glsl), which the
// shared trace and shade passes resolve, and to the ray list the composite reads. Probes over pixels whose history holds
// few frames are marked for the filter's relaxed angle test (Lumen's ScreenProbeDisocclusion).
#define LUMEN_ADAPTIVE_UNUSED
#define LUMEN_PROBE_HISTORY
#define LUMEN_RAYS_WRITE
#define LUMEN_DISOCCLUSION_WRITE
// The records' first writer; the hit passes complete them (probe_hit_records.glsl).
#define SCREEN_PROBE_SAMPLE_HITS
#include "lumen_probe.glsl"
#include "world_cache.glsl"
#ifdef LUMEN_PROBE_RADIANCE_CACHE
#    include "probe_cache_lookup.glsl"
#endif
#include "screen_probe_hits.glsl"
#include "lumen_probe_reprojection.glsl"
layout(local_size_x = ZEN_LUMEN_PROBE_RAYS) in;
// Directions below this combined PDF give their rays to refinement (r.Lumen.ScreenProbeGather.ImportanceSample.MinPDFToTrace).
const float kLumenMinPDFToTrace = .1;
// The 8 x 8 octahedron is level 1 of the refined 16 x 16 one.
const uint kLumenUniformLevel = 1u;
// Per lane, reduced into the first column: the BRDF PDF's SH3 coefficients of the lane's pixel and whether the pixel
// counts, then the lane's texel's lighting estimates: last frame's luminance, a cache's luminance where one is usable,
// and whether one is; and whether the lane's pixel counts as disoccluded.
const uint kLumenAcceptedRow    = 9u;
const uint kLumenHistoryRow     = 10u;
const uint kLumenCacheRow       = 11u;
const uint kLumenUsableRow      = 12u;
const uint kLumenDisoccludedRow = 13u;
const uint kLumenSumRows        = 14u;
// r.Lumen.ScreenProbeGather.SpatialFilter.DisocclusionMaxFrames and DisocclusionFraction: a pixel whose history would
// hold fewer frames than this counts as disoccluded, and a probe whose counted pixels are at least this share
// disoccluded relaxes the filter's angle test.
const float  kLumenDisocclusionMaxFrames = 4.0;
const float  kLumenDisocclusionFraction  = .4;
shared float probeSums[kLumenSumRows][ZEN_LUMEN_PROBE_RAYS];
// Last frame's 2 x 2 uniform probes around the reprojected position and their plane-test weights.
shared uint  historySources[4];
shared float historyWeights[4];
// Lumen's RaysToRefine: each texel's ray, then the rays sorted by PDF.
shared uvec2 raysToRefine[2u * ZEN_LUMEN_PROBE_RAYS];
shared uint  raysToSubdivide;
// ScreenProbeGatherScreenDataCS with BRDF_PDF_SPHERICAL_HARMONIC: the SH3 cosine lobe of one of 8 x 8 pixels across
// twice the tile, kept when it is coplanar with the probe. The probe's own pixel always counts.
void LumenAddBRDF(ScreenProbe probe, float depth, uint lane)
{
    uvec2 cell     = uvec2(lane % 8u, lane / 8u);
    bool  center   = all(equal(cell, uvec2(4u)));
    vec2  offset   = center ? vec2(0) : ((vec2(cell) + .5) / 8.0 * 2.0 - 1.0) * float(screenProbe.spacing);
    ivec2 pixel    = ivec2(clamp(vec2(probe.source.yz) + .5 + offset, vec2(0), vec2(hybrid.resolution.xy - 1u)));
    bool  accepted = LumenValidReceiver(pixel);
    if (accepted && !center)
    {
        float relative = LumenRelativePlaneDistance(LumenReceiverPlane(pixel), depth, probe.position.xyz);
        accepted       = exp2(kLumenProbeDepthWeight * relative) > .01;
    }
    float basis[9];
    LumenSHBasis3(HybridNormal(pixel), basis);
    for (uint coefficient = 0u; coefficient < 9u; ++coefficient)
    {
        probeSums[coefficient][lane] = accepted ? basis[coefficient] * LumenCosineBand(coefficient) : 0.0;
    }
    probeSums[kLumenAcceptedRow][lane] = accepted ? 1.0 : 0.0;
    // Lumen's disocclusion pixel: one without a valid history tap, or whose history would hold fewer frames than the
    // limit with this frame's. Without any history every pixel counts.
    bool disoccluded = true;
    if (accepted)
    {
        LumenReprojection reprojection = LumenReprojectPixel(pixel);
        if (LumenAnyHistory(reprojection))
        {
            disoccluded = LumenHistoryFrames(reprojection) < kLumenDisocclusionMaxFrames;
        }
    }
    probeSums[kLumenDisoccludedRow][lane] = accepted && disoccluded ? 1.0 : 0.0;
}
// Lumen's PROBE_RADIANCE_HISTORY branch, as ProbeJitteredGuide (e4898fe7) ported it: last frame's 2 x 2 uniform
// probes around the reprojected position, each kept by a binary plane test. Lanes 0-3 test one probe each.
void LumenFindHistory(ScreenProbe probe, vec4 plane, float depth, uint lane)
{
    if (lane < 4u)
    {
        uint  source = 0u;
        float weight = 0.0;
        vec2  pixel  = ProbeProject(probe.position.xyz, screenProbe.previousProjectionViews[0]);
        // Lumen keeps the history inside last frame's view, up to half a pixel beyond its outer pixel centres.
        if (screenProbe.control.y > 0.0 && all(greaterThanEqual(pixel, vec2(0)))
            && all(lessThanEqual(pixel, vec2(hybrid.resolution.xy))))
        {
            uint  frame          = (screenProbe.placement + ZEN_LUMEN_PROBE_JITTER_FRAMES - 1u) % ZEN_LUMEN_PROBE_JITTER_FRAMES;
            vec2  tile           = (pixel - vec2(LumenProbeJitterAt(frame)) - .5) / float(screenProbe.spacing);
            uvec2 coordinate     = uvec2(clamp(tile + vec2(LumenCornerOffset(lane)), vec2(0), vec2(screenProbe.grid.xy - 1u)));
            source               = LumenProbeTileIndex(coordinate);
            ScreenProbe old      = previousLumenProbes[source];
            float       relative = LumenRelativePlaneDistance(plane, depth, old.position.xyz);
            weight               = float(old.position.w != 0.0 && exp2(kLumenProbeDepthWeight * relative) > .1);
        }
        historySources[lane] = source;
        historyWeights[lane] = weight;
    }
    barrier();
}
// The summed plane-test weight of last frame's 2 x 2 probes: 4 when all pass, 0 when none does.
float LumenHistoryWeight()
{
    return historyWeights[0] + historyWeights[1] + historyWeights[2] + historyWeights[3];
}
// The luminance estimates of the light arriving through a texel: last frame's probes where they pass the plane test,
// and, when they do not all pass, Lumen's radiance cache where it covers the probe, else the world cache at the probe.
void LumenTexelLighting(ScreenProbe probe, uint texel, vec2 texelCenter, out float history, out float cache, out bool usable)
{
    float weightSum = 0.0;
    history         = 0.0;
    cache           = 0.0;
    usable          = false;
    for (uint tap = 0u; tap < 4u; ++tap)
    {
        float weight = historyWeights[tap];
        if (weight > 0.0)
        {
            history   += previousLumenLuminance[LumenProbeTexelAddress(historySources[tap], texel)] * weight;
            weightSum += weight;
        }
    }
    history = weightSum > 0.0 ? history / weightSum : 0.0;
    if (weightSum < 4.0)
    {
        uvec2 cell      = uvec2(texel % ZEN_LUMEN_PROBE_OCTAHEDRON, texel / ZEN_LUMEN_PROBE_OCTAHEDRON);
        vec3  direction = LumenEquiAreaDirection((vec2(cell) + texelCenter) / float(ZEN_LUMEN_PROBE_OCTAHEDRON));
#ifdef LUMEN_PROBE_RADIANCE_CACHE
        // Lumen's SampleRadianceCacheInterpolated over about one tracing texel's cone: the cache bin of 2 x 2 atlas
        // texels holding the direction, trilinearly interpolated across the cache probes that have been traced.
        uvec2 bin      = min(uvec2(EncodeGBufferNormal(direction) * 8.0), uvec2(7u));
        vec3  radiance = ProbeCacheGuide(probe.position.xyz, bin.x + 8u * bin.y, usable);
        if (usable)
        {
            cache = HybridLuminance(radiance);
        }
        else
#endif
        {
            bool found;
            vec3 world = WorldLookup(probe.position.xyz, probe.normal.xyz, direction, found, usable);
            cache      = usable ? HybridLuminance(world) : 0.0;
        }
    }
}
// The estimate of a texel the cache does not cover, for the share last frame's probes miss. Lumen uses 1 there, which
// weighs against real luminance by the scene's brightness; this takes the probe's own mean: last frame's mean where
// last frame's probes count, else the mean of the texels the cache covers. With neither, every texel gets the same
// value and the lighting PDF is uniform.
float LumenLightingFill(float weightSum)
{
    float usable = probeSums[kLumenUsableRow][0];
    return weightSum > 0.0 ? probeSums[kLumenHistoryRow][0] / float(ZEN_LUMEN_PROBE_RAYS)
         : usable > 0.0    ? probeSums[kLumenCacheRow][0] / usable
                           : 1.0;
}
// Sum every row over the group's lanes into its first column.
void LumenReduce(uint lane)
{
    for (uint stride = ZEN_LUMEN_PROBE_RAYS / 2u; stride > 0u; stride /= 2u)
    {
        if (lane < stride)
        {
            for (uint row = 0u; row < kLumenSumRows; ++row)
            {
                probeSums[row][lane] += probeSums[row][lane + stride];
            }
        }
        barrier();
    }
}
// The BRDF PDF at a texel's centre from the probe's mean SH3 cosine lobe.
float LumenBRDFPdf(uvec2 texel)
{
    float basis[9];
    LumenSHBasis3(LumenEquiAreaDirection((vec2(texel) + .5) / float(ZEN_LUMEN_PROBE_OCTAHEDRON)), basis);
    float pdf = 0.0;
    for (uint coefficient = 0u; coefficient < 9u; ++coefficient)
    {
        pdf += probeSums[coefficient][0] * basis[coefficient];
    }
    return max(pdf / probeSums[kLumenAcceptedRow][0], 0.0);
}
uvec2 LumenPackRaySort(uvec2 texel, uint level, float pdf)
{
    return uvec2((texel.x & 0xffu) | ((texel.y & 0xffu) << 8u) | ((level & 0xffu) << 16u), floatBitsToUint(pdf));
}
void LumenUnpackRaySort(uvec2 info, out uvec2 texel, out uint level, out float pdf)
{
    texel = uvec2(info.x & 0xffu, (info.x >> 8u) & 0xffu);
    level = (info.x >> 16u) & 0xffu;
    pdf   = uintBitsToFloat(info.y);
}
// ScreenProbeGenerateRaysCS: sort the rays by PDF, then give each three rays below kLumenMinPDFToTrace to one of the
// highest-PDF rays, which splits into its four texels of the refined octahedron.
void LumenRefineRays(uint lane)
{
    const uint count = ZEN_LUMEN_PROBE_RAYS;
    uvec2      texel;
    uint       level;
    float      key;
    LumenUnpackRaySort(raysToRefine[lane], texel, level, key);
    uint smaller = 0u;
    for (uint other = 0u; other < count; ++other)
    {
        uvec2 otherTexel;
        uint  otherLevel;
        float otherKey;
        LumenUnpackRaySort(raysToRefine[other], otherTexel, otherLevel, otherKey);
        // Equal keys keep Lumen's order: the higher unsorted index first.
        smaller += uint(otherKey < key || (otherKey == key && other > lane));
    }
    raysToRefine[count + smaller] = raysToRefine[lane];
    if (lane == 0u)
    {
        raysToSubdivide = 0u;
    }
    barrier();
    uint  merge      = lane % 3u;
    uint  mergeIndex = lane / 3u;
    uint  refine     = uint(max(int(count) - int(mergeIndex) - 1, 0));
    uint  merge2     = mergeIndex * 3u + 2u;
    bool  merged     = false;
    uvec2 refined    = uvec2(0);
    if (merge2 < refine)
    {
        uvec2 texel2;
        uint  level2;
        float pdf2;
        LumenUnpackRaySort(raysToRefine[count + merge2], texel2, level2, pdf2);
        if (pdf2 < kLumenMinPDFToTrace)
        {
            LumenUnpackRaySort(raysToRefine[count + refine], texel, level, key);
            refined = LumenPackRaySort(texel * 2u + uvec2((merge + 1u) % 2u, (merge + 1u) / 2u), level - 1u, 0.0);
            merged  = true;
        }
    }
    // Lumen reassigns the rays in place; reading every input first gives the same rays without a data race.
    barrier();
    if (merged)
    {
        raysToRefine[count + lane] = refined;
        if (merge == 0u)
        {
            atomicAdd(raysToSubdivide, 1u);
        }
    }
    barrier();
    if (lane < raysToSubdivide)
    {
        uint subdivide = count - lane - 1u;
        LumenUnpackRaySort(raysToRefine[count + subdivide], texel, level, key);
        raysToRefine[count + subdivide] = LumenPackRaySort(texel * 2u, level - 1u, 0.0);
    }
    barrier();
}
// Write a lane's sorted ray as a hit record. Directions below the probe's surface are not traced: they stay resolved
// without kHitValid, as the anchored probes leave them, and the composite adds nothing for them.
void LumenWriteRay(ScreenProbe probe, uint index, uint lane, vec2 texelCenter)
{
    uvec2 texel;
    uint  level;
    float pdf;
    LumenUnpackRaySort(raysToRefine[ZEN_LUMEN_PROBE_RAYS + lane], texel, level, pdf);
    float mipSize           = float(ZEN_LUMEN_PROBE_REFINED_OCTAHEDRON >> level);
    uint  packed            = packUnorm2x16(EncodeGBufferNormal(LumenEquiAreaDirection((vec2(texel) + texelCenter) / mipSize)));
    bool  above             = dot(probe.normal.xyz, DecodeGBufferNormal(unpackUnorm2x16(packed))) > 0.0;
    uint  rays              = uint(ZEN_SCREEN_PROBE_RAYS);
    uint  address           = ProbeRecordAddress(ProbeRecordSlot(index, lane % rays, lane / rays));
    probeHits[address]      = above ? 0u : kHitResolved;
    probeHits[address + 1u] = 0u;
    probeHits[address + 2u] = 0u;
    probeHits[address + 3u] = 0u;
    probeHits[address + 4u] = packed;
    // The shade pass replaces it with the hit's distance.
    probeHits[address + 5u] = floatBitsToUint(kLumenMaxHitDistance);
}
void main()
{
    uint index       = ProbeGroupIndex();
    uint lane        = gl_LocalInvocationID.x;
    bool disoccluded = false;
    // The condition is uniform over the group, so the whole group reaches each barrier below or none does.
    if (index < screenProbe.grid.w && probes[index].position.w != 0.0)
    {
        ScreenProbe probe       = probes[index];
        float       depth       = LumenProbeSceneDepth(probe.position.xyz);
        vec2        texelCenter = LumenProbeTexelCenter(LumenProbeTile(probe.source.yz));
        uvec2       texel       = uvec2(lane % ZEN_LUMEN_PROBE_OCTAHEDRON, lane / ZEN_LUMEN_PROBE_OCTAHEDRON);
        float       history, cache;
        bool        usable;
        LumenAddBRDF(probe, depth, lane);
        LumenFindHistory(probe, LumenReceiverPlane(ivec2(probe.source.yz)), depth, lane);
        LumenTexelLighting(probe, lane, texelCenter, history, cache, usable);
        probeSums[kLumenHistoryRow][lane] = history;
        probeSums[kLumenCacheRow][lane]   = cache;
        probeSums[kLumenUsableRow][lane]  = usable ? 1.0 : 0.0;
        barrier();
        LumenReduce(lane);
        float weightSum    = LumenHistoryWeight();
        float transparency = 1.0 - clamp(weightSum / 4.0, 0.0, 1.0);
        float fill         = LumenLightingFill(weightSum);
        float lighting     = history + transparency * (usable ? cache : fill);
        float uncovered    = float(ZEN_LUMEN_PROBE_RAYS) - probeSums[kLumenUsableRow][0];
        float total        = probeSums[kLumenHistoryRow][0] + transparency * (probeSums[kLumenCacheRow][0] + uncovered * fill);
        float brdf         = LumenBRDFPdf(texel);
        float pdf          = brdf * lighting / max(total, .0001) * float(ZEN_LUMEN_PROBE_RAYS);
        disoccluded        = probeSums[kLumenDisoccludedRow][0] >= probeSums[kLumenAcceptedRow][0] * kLumenDisocclusionFraction;
        // A direction the BRDF keeps is not dropped for lack of incoming light.
        pdf                = brdf >= kLumenMinPDFToTrace ? max(pdf, kLumenMinPDFToTrace) : pdf;
        raysToRefine[lane] = LumenPackRaySort(texel, kLumenUniformLevel, pdf);
        barrier();
        LumenRefineRays(lane);
        LumenWriteRay(probe, index, lane, texelCenter);
        if (lane < ZEN_LUMEN_PROBE_RAY_WORDS)
        {
            uint info[2];
            for (uint item = 0u; item < 2u; ++item)
            {
                uvec2 rayTexel;
                uint  rayLevel;
                float rayPdf;
                LumenUnpackRaySort(raysToRefine[ZEN_LUMEN_PROBE_RAYS + 2u * lane + item], rayTexel, rayLevel, rayPdf);
                info[item] = LumenPackRayInfo(rayTexel, rayLevel);
            }
            lumenRays[index * ZEN_LUMEN_PROBE_RAY_WORDS + lane] = info[0] | (info[1] << 16u);
        }
    }
    if (index < screenProbe.grid.w && lane == 0u)
    {
        lumenDisocclusion[index] = disoccluded ? 1u : 0u;
    }
}
