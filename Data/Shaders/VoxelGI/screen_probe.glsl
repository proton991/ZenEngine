#ifndef ZEN_SCREEN_PROBE
#define ZEN_SCREEN_PROBE
#ifndef SCREEN_PROBE_CLEAR
#    include "hybrid_guides.glsl"
#    include "hybrid_sampling.glsl"
#endif
#include "Graphics/Shared/ScreenProbeGI.h"
layout(std140, set = 1, binding = 80) uniform uScreenProbeData
{
    mat4  projectionView;
    mat4  previousProjectionViews[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
    uvec4 grid;    // tile extent, base count, total count
    vec4  control; // scene scale, valid history frames, temporal enabled, spatial enabled
    uint  spacing;
    uint  adaptiveTiles;
    // Nonzero when per-pixel rays light the environment's source tiles (screen_probe_sources.comp).
    // Probes then sample and integrate only the residual environment.
    uint residualEnvironment;
    // Bit 0 leaves probeSky residual for pixel history. Bit 1 allows reuse of the previous rough reflection.
    uint  gatherFlags;
    uvec4 layoutInfo; // lighting stride, sampling phase, proposal stride, probe history frames
    vec4  environment[ZEN_SCREEN_PROBE_HISTORY_FRAMES]; // effective intensity, rotation, source-tile mask enabled
    vec4  orientation[ZEN_SCREEN_PROBE_HISTORY_FRAMES];
}
screenProbe;
const uint kProbeSource = 10u;
// Use current light and sky proposals until there are observations to guide the rays.
const float kProbeColdFrames = 4.0;
// All probe lighting means share this window. Probe maturity still counts the frames the probe has been observed.
float ProbeHistoryLimit()
{
    return float(screenProbe.layoutInfo.w);
}
float ProbeHistoryWindow(float maturity)
{
    return clamp(maturity, 1.0, ProbeHistoryLimit());
}
// How far a probe chain of this age trusts junction distances when it inherits history: a newly exposed probe still
// needs whatever its footprint offers, while an older one should not take light from across a junction's shading.
float ProbeContactConfidence(float age)
{
    return smoothstep(6.0, 16.0, age);
}
uint ProbeLightingAddress(uint index, uint item)
{
    return index * uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS) + item;
}
uint ProbeGatherStatisticsAddress(uint index)
{
    return screenProbe.grid.w * ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS + index;
}
struct ScreenProbe
{
    vec4  position;
    vec4  normal; // accepted history length in w
    uvec4 source; // previous probe (high two bits: frame offset), pixel x/y, surface identity
};
#if defined(SCREEN_PROBE_READ_WRITE)
#    define PROBE_ACCESS
#elif defined(SCREEN_PROBE_WRITE)
#    define PROBE_ACCESS writeonly
#else
#    define PROBE_ACCESS readonly
#endif
layout(std430, set = 1, binding = 81) PROBE_ACCESS buffer ScreenProbes
{
    ScreenProbe probes[];
};
#ifdef SCREEN_PROBE_CLEAR
#    define PREVIOUS_ACCESS writeonly
#else
#    define PREVIOUS_ACCESS readonly
#endif
layout(std430, set = 1, binding = 82) PREVIOUS_ACCESS buffer PreviousScreenProbes
{
    ScreenProbe values[];
}
previousProbes[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
// Three RGB L1 coefficient vectors and exact irradiance/pi at the anchor normal, per signal.
#ifdef SCREEN_LIGHT_READ_WRITE
#    define LIGHT_ACCESS
#elif defined(SCREEN_LIGHT_WRITE)
#    define LIGHT_ACCESS writeonly
#else
#    define LIGHT_ACCESS readonly
#endif
layout(std430, set = 1, binding = 83) LIGHT_ACCESS buffer ScreenProbeLighting
{
    vec4 probeLighting[];
};
layout(std430, set = 1, binding = 84) PREVIOUS_ACCESS buffer PreviousScreenProbeLighting
{
    vec4 values[];
}
previousProbeLighting[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
#if defined(SCREEN_SPECULAR_READ) || defined(SCREEN_SPECULAR_WRITE) \
    || (defined(SCREEN_PROBE_CLEAR) && !defined(SCREEN_PROBE_DIFFUSE_ONLY))
#    if defined(SCREEN_SPECULAR_WRITE) || defined(SCREEN_PROBE_CLEAR)
#        define SPECULAR_ACCESS writeonly
#    else
#        define SPECULAR_ACCESS readonly
#    endif
// Each probe's radiance atlas history (ZEN_SCREEN_PROBE_ATLAS_CELLS cells, RGBA16F), then one age word per probe.
layout(std430, set = 1, binding = 91) SPECULAR_ACCESS buffer ScreenProbeSpecular
{
    uvec2 probeSpecularData[];
};
#endif
#if defined(SCREEN_SPECULAR_WRITE) || (defined(SCREEN_PROBE_CLEAR) && !defined(SCREEN_PROBE_DIFFUSE_ONLY))
layout(std430, set = 1, binding = 92) PREVIOUS_ACCESS buffer PreviousScreenProbeSpecular
{
    uvec2 values[];
}
previousProbeSpecularData[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
#endif
#ifdef SCREEN_CDF_WRITE
#    define CDF_ACCESS writeonly
#else
#    define CDF_ACCESS readonly
#endif
#if defined(SCREEN_CDF_WRITE) || defined(SCREEN_CDF_READ)
layout(std430, set = 1, binding = 85) CDF_ACCESS buffer ScreenProbeCDF
{
    uint probeCDF[];
};
#endif
#if defined(SCREEN_CDF_WRITE)
layout(std430, set = 1, binding = 95) PREVIOUS_ACCESS buffer PreviousScreenProbeCDF
{
    uint values[];
}
previousProbeCDF[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
#endif
#if defined(SCREEN_PROBE_ACTIVE_WRITE)
layout(std430, set = 1, binding = 178) buffer ScreenProbeActiveArgs
{
    uvec4 activeProbeArgs[4];
};
layout(std430, set = 1, binding = 179) writeonly buffer ScreenProbeActiveList
{
    uint activeProbeList[];
};
#elif defined(SCREEN_PROBE_BATCH_WRITE)
layout(std430, set = 1, binding = 178) buffer ScreenProbeActiveArgs
{
    uvec4 activeProbeArgs[4];
};
layout(std430, set = 1, binding = 179) readonly buffer ScreenProbeActiveList
{
    uint activeProbeList[];
};
layout(std430, set = 1, binding = 180) writeonly buffer ScreenProbeActiveBatches
{
    uint activeBatchList[];
};
#elif defined(SCREEN_PROBE_ACTIVE_READ)
layout(std430, set = 1, binding = 178) readonly buffer ScreenProbeActiveArgs
{
    uvec4 activeProbeArgs[4];
};
layout(std430, set = 1, binding = 179) readonly buffer ScreenProbeActiveList
{
    uint activeProbeList[];
};
#elif defined(SCREEN_PROBE_BATCH_READ)
layout(std430, set = 1, binding = 178) readonly buffer ScreenProbeActiveArgs
{
    uvec4 activeProbeArgs[4];
};
layout(std430, set = 1, binding = 180) readonly buffer ScreenProbeActiveBatches
{
    uint activeBatchList[];
};
#endif
#ifdef SCREEN_PROBE_COMPUTE
uint ProbeGroupIndex()
{
    return gl_WorkGroupID.x + gl_WorkGroupID.y * gl_NumWorkGroups.x;
}
uint ProbeInvocationIndex(uint groupSize)
{
    return ProbeGroupIndex() * groupSize + gl_LocalInvocationID.x;
}
#endif
#ifndef SCREEN_PROBE_CLEAR
// Constant descriptor indices keep this path available without nonuniform storage-buffer indexing.
ScreenProbe PreviousProbe(uint source)
{
    uint index = source & 0x3fffffffu;
#if ZEN_SCREEN_PROBE_HISTORY_FRAMES == 2
    return previousProbes[0].values[index];
#elif ZEN_SCREEN_PROBE_HISTORY_FRAMES == 3
    return source >> 30u == 0u ? previousProbes[0].values[index] : previousProbes[1].values[index];
#else
    return source >> 30u == 0u ? previousProbes[0].values[index]
         : source >> 30u == 1u ? previousProbes[1].values[index]
                               : previousProbes[2].values[index];
#endif
}
vec4 PreviousLightingAt(uint source, uint index)
{
#if ZEN_SCREEN_PROBE_HISTORY_FRAMES == 2
    return previousProbeLighting[0].values[index];
#elif ZEN_SCREEN_PROBE_HISTORY_FRAMES == 3
    return source >> 30u == 0u ? previousProbeLighting[0].values[index] : previousProbeLighting[1].values[index];
#else
    return source >> 30u == 0u ? previousProbeLighting[0].values[index]
         : source >> 30u == 1u ? previousProbeLighting[1].values[index]
                               : previousProbeLighting[2].values[index];
#endif
}
vec4 PreviousProbeLighting(uint source, uint item)
{
    return PreviousLightingAt(source, ProbeLightingAddress(source & 0x3fffffffu, item));
}
#    ifdef SCREEN_SPECULAR_WRITE
uvec2 PreviousProbeSpecular(uint source, uint texel)
{
    uint index = (source & 0x3fffffffu) * ZEN_SCREEN_PROBE_ATLAS_CELLS + texel;
#        if ZEN_SCREEN_PROBE_HISTORY_FRAMES == 2
    return previousProbeSpecularData[0].values[index];
#        elif ZEN_SCREEN_PROBE_HISTORY_FRAMES == 3
    return source >> 30u == 0u ? previousProbeSpecularData[0].values[index] : previousProbeSpecularData[1].values[index];
#        else
    return source >> 30u == 0u ? previousProbeSpecularData[0].values[index]
         : source >> 30u == 1u ? previousProbeSpecularData[1].values[index]
                               : previousProbeSpecularData[2].values[index];
#        endif
}
#    endif
#    ifdef SCREEN_CDF_WRITE
uint PreviousProbeCDF(uint source, uint entry)
{
    uint index = (source & 0x3fffffffu) * screenProbe.layoutInfo.z + entry;
#        if ZEN_SCREEN_PROBE_HISTORY_FRAMES == 2
    return previousProbeCDF[0].values[index];
#        elif ZEN_SCREEN_PROBE_HISTORY_FRAMES == 3
    return source >> 30u == 0u ? previousProbeCDF[0].values[index] : previousProbeCDF[1].values[index];
#        else
    return source >> 30u == 0u ? previousProbeCDF[0].values[index]
         : source >> 30u == 1u ? previousProbeCDF[1].values[index]
                               : previousProbeCDF[2].values[index];
#        endif
}
#    endif
uint ProbeMatureBatches()
{
    return hybrid.rejection.y == 0.0 ? ZEN_SCREEN_PROBE_DIFFUSE_BATCHES : ZEN_SCREEN_PROBE_MATURE_BATCHES;
}
// Accumulated ray batches in frames of a mature probe's sampling rate. Young probes trace
// extra batches, so their frame age understates how much they have resolved.
float ProbeSampleAge(float age, float batches)
{
    float mature = float(ProbeMatureBatches());
    return max(ProbeHistoryWindow(age), batches / mature);
}
// Outlier clipping only suppresses cold-probe spikes; by 16 sample frames a probe has already averaged
// hundreds of rays and keeping the limit active until 192 frames leaves newly exposed areas too dark.
float ProbeYoungOutlierStrength(float sampleAge)
{
    return 1.0 - smoothstep(4.0, 16.0, sampleAge);
}
// Temporal mean-squared error of a probe signal's raw running mean.
float ProbeMeanNoise(vec4 statistics)
{
    return max(max(statistics.w, statistics.y - statistics.x * statistics.x), 0.0) / ProbeHistoryWindow(statistics.z);
}
// Squared coefficient of variation of a probe signal's mean: near 1 for a single-lane spike, small once
// several lanes observe a consistent bright source.
float ProbeMeanNoiseRatio(vec4 statistics, float meanNoise)
{
    return statistics.x > 0.0 ? meanNoise / max(statistics.x * statistics.x, 1e-20) : 1.0;
}
// A young probe without coplanar support may exceed its brightest adjacent probe by this factor.
const float kIsolatedProbeSlack = 2.0;
// Limit a young estimate only when three independently weighted groups of taps support the comparison.
float ProbeSpatialOutlierScale(vec3 groupLuma, vec3 groupWeight, float total, float mean, float young)
{
    float scale = 1.0;
    if (young > 0.0 && min(min(groupWeight.x, groupWeight.y), groupWeight.z) > .05 * total)
    {
        vec3  luma = groupLuma / groupWeight;
        float lo = min(min(luma.x, luma.y), luma.z), hi = max(max(luma.x, luma.y), luma.z);
        float median = luma.x + luma.y + luma.z - lo - hi;
        float limit  = median + 2.0 * min(median - lo, hi - median);
        scale        = mix(1.0, clamp(limit / max(mean, 1e-20), 0.0, 1.0), young);
    }
    return scale;
}
#    ifdef SCREEN_RAYS_WRITE
#        define RAYS_ACCESS writeonly
#    else
#        define RAYS_ACCESS readonly
#    endif
#    if defined(SCREEN_RAYS_WRITE) || defined(SCREEN_RAYS_READ)
layout(std430, set = 1, binding = 86) RAYS_ACCESS buffer ScreenProbeRays
{
    vec2 screenRays[];
};
// Each diffuse lane stores eight packed RGB moments. Each optional GGX ray stores
// six floats (radiance, signed density and an octahedral direction).
uint ProbeSpecularRayAddress(uint index, uint sampleIndex)
{
    return 4u * screenProbe.grid.w * uint(ZEN_SCREEN_PROBE_RAYS)
         + 3u * (index * uint(ZEN_SCREEN_PROBE_SPECULAR_RAYS) + sampleIndex);
}
#    endif
uint ProbePackRGBE(vec3 value)
{
    float largest  = max(value.x, max(value.y, value.z));
    float exponent = clamp(ceil(log2(max(largest, 1e-30))), -126.0, 127.0);
    return packUnorm4x8(vec4(value * exp2(-exponent), (exponent + 127.0) / 255.0));
}
vec3 ProbeUnpackRGBE(uint word)
{
    vec4 packed = unpackUnorm4x8(word);
    return packed.rgb * exp2(round(packed.a * 255.0) - 127.0);
}
vec4 ProbeSH(vec3 direction)
{
    return vec4(.2820947918, .4886025119 * direction);
}
// All traced directions lie in the geometric hemisphere. Differentiating the
// clamped cosine at its anchor gives the full tangential first moment divided
// by pi. The normal component integrates constant hemispherical radiance
// exactly at a tilted normal, with a factor of (1 + dot(n, anchor)) / 2.
// Fit uniform hemispherical radiance plus a directional component to the
// measured zeroth and first moments. Both components integrate exactly for
// any receiver normal. Keep the measured irradiance at the anchor itself.
vec4 ProbeNormalResponse(vec4 sh, vec3 anchor)
{
    float energy  = max(sh.x / (.2820947918 * HYBRID_PI), 0.0);
    vec3  moment  = sh.yzw / (.4886025119 * HYBRID_PI);
    float axial   = max(dot(moment, anchor), 0.0);
    float c       = max(energy * energy - dot(moment, moment), 0.0);
    float b       = 2.0 * energy - axial;
    float ambient = 2.0 * c / max(b + sqrt(max(b * b - 3.0 * c, 0.0)), 1e-20);
    ambient       = clamp(ambient, 0.0, min(energy, 2.0 * axial));
    return vec4(moment - .5 * ambient * anchor, .25 * ambient);
}
float ProbeNormalCorrection(vec4 response, vec3 anchor, vec3 normal)
{
    return max(dot(response.xyz, normal), 0.0) - max(dot(response.xyz, anchor), 0.0) + response.w * (dot(anchor, normal) - 1.0);
}
vec3 ProbeNormalOffset(vec3 anchor, vec3 normal)
{
    vec3 delta = normal - anchor;
    return (delta - .5 * anchor * dot(delta, anchor)) / (HYBRID_PI * .4886025119);
}
vec2 ProbeProject(vec3 position, mat4 matrix)
{
    vec4 clip = matrix * vec4(position, 1);
    return clip.w > 0.0 ? (clip.xy / clip.w * .5 + .5) * vec2(hybrid.resolution.xy) : vec2(-1e8);
}
// Screen-space pixel velocity (dPixel / dWorld) of a unit world-space direction at a projected clip point.
vec2 ProbeProjectDirection(vec4 clip, vec3 direction)
{
    vec4 dClip = screenProbe.projectionView * vec4(direction, 0.0);
    return (dClip.xy * clip.w - clip.xy * dClip.w) / (clip.w * clip.w) * (.5 * vec2(hybrid.resolution.xy));
}
// World-space distance spanned by one probe spacing along an in-plane direction, capped at 10:1 foreshortening.
float ProbeDirectionSpacing(vec4 clip, vec3 normal, vec3 direction)
{
    float spacing = 0.0;
    if (clip.w > 0.0)
    {
        vec3  ortho        = cross(normal, direction);
        float orthoLength2 = dot(ortho, ortho);
        float orthoPixels  = orthoLength2 > 1e-4 ? length(ProbeProjectDirection(clip, ortho * inversesqrt(orthoLength2))) : 0.0;
        float dirPixels    = max(length(ProbeProjectDirection(clip, direction)), .1 * orthoPixels);
        if (dirPixels > 1e-6)
        {
            spacing = float(screenProbe.spacing) / dirPixels;
        }
    }
    return spacing;
}
// Average the projected cosine over a finite guide footprint. A lamp at the
// horizon can illuminate a patch above it, even when its center has zero cosine.
float ProbeLightProjection(float cosine)
{
    const float width = .35; // RMS chord length of the broad g = .94 proposal.
    float       edge  = max(width - abs(cosine), 0.0);
    return max(max(cosine, 0.0) + edge * edge / (4.0 * width), .001);
}
float ProbePlaneAgreement(vec3 position, vec3 normal, vec3 anchor, vec3 anchorNormal)
{
    float cosine = dot(normal, anchorNormal);
    if (cosine <= 0.25)
    {
        return 0.0;
    }
    vec3  delta      = position - anchor;
    float minimum    = screenProbe.control.x * .00002;
    float tolerance2 = max(minimum * minimum, dot(delta, delta) * .0016);
    float plane      = max(abs(dot(delta, normal)), abs(dot(delta, anchorNormal)));
    float ratio      = plane * plane / tolerance2;
    if (ratio > 24.0)
    {
        return 0.0;
    }
    float fourth = (cosine * cosine) * (cosine * cosine);
    float eighth = fourth * fourth;
    return (eighth * eighth) * exp2(-ratio);
}
float ProbePlaneWeight(vec3 position, vec3 normal, ScreenProbe probe)
{
    return float(probe.position.w != 0.0) * ProbePlaneAgreement(position, normal, probe.position.xyz, probe.normal.xyz);
}
// The cubic B-spline has support over two grid spacings and a continuous
// derivative at every cell boundary. All eligible probes use the same kernel.
vec2 ProbeCubicWeight(vec2 distance)
{
    vec2 outer = max(2.0 - distance, vec2(0));
    vec2 inner = max(1.0 - distance, vec2(0));
    return (outer * outer * outer - 4.0 * inner * inner * inner) / 6.0;
}
uint ProbeBaseTile(uint index)
{
    return index < screenProbe.grid.z ? index : (index - screenProbe.grid.z) * screenProbe.adaptiveTiles;
}
// Light a young-probe limit removes is handed to the coplanar base probes within this many tiles.
const int kProbeSpreadReach = 2;
// The least total receiving weight, about three adjacent coplanar probes, over which clipped light is
// spread. Fewer receivers would each take a large share of a spike and turn into specks themselves.
const float kProbeSpreadMinimumWeight = 1.5;
// A clipping probe hands out at most this multiple of the light it keeps (screen_probe_filter.glsl).
const float kProbeSpreadMaximumRatio = 3.0;
// The base probe at a tile offset from a base probe, or ~0u outside the grid. Both sides of the spread
// walk tiles by probe index, so they always agree on which probes are neighbours.
uint ProbeSpreadNeighbor(uint index, ivec2 offset)
{
    ivec2 tile   = ivec2(uvec2(index % screenProbe.grid.x, index / screenProbe.grid.x)) + offset;
    bool  inside = all(greaterThanEqual(tile, ivec2(0))) && all(lessThan(tile, ivec2(screenProbe.grid.xy)));
    return inside ? uint(tile.x) + uint(tile.y) * screenProbe.grid.x : 0xffffffffu;
}
// The weight with which a base probe receives the light clipped from a neighbouring base probe at a
// tile offset. The clipping probe sums the same weights over its receivers, so the light is handed
// out exactly once (screen_probe_spread.comp).
float ProbeSpreadWeight(ScreenProbe receiver, ScreenProbe source, ivec2 offset)
{
    return exp(-.5 * float(dot(offset, offset))) * float(receiver.position.w != 0.0 && receiver.source.w == source.source.w)
         * ProbePlaneWeight(receiver.position.xyz, receiver.normal.xyz, source);
}
float ProbeOctDensity(vec3 direction)
{
    float l1 = dot(abs(direction), vec3(1));
    return 16.0 / (l1 * l1 * l1);
}
uint ProbeOctBin(vec3 direction)
{
    uvec2 bin = min(uvec2(EncodeGBufferNormal(direction) * 8.0), uvec2(7));
    return bin.x + bin.y * 8u;
}
// The spatial filters' largest angle between a neighbour's light and the direction from this probe to the point that
// light was received from. Lumen limits each traced direction to 10 degrees
// (r.Lumen.ScreenProbeGather.SpatialFilterMaxRadianceHitAngle); one nearest surface stands for a whole hemisphere
// here, so the limit is wider.
const float kProbeFilterMaxHitAngle = radians(20.0);
// Writing passes cannot read the probes' lighting.
#    ifndef SCREEN_LIGHT_WRITE
// Direction along the receiver plane and distance to the nearest detected junction. Zero distance means no junction.
vec4 ProbeNearSurface(uint index)
{
    float surface   = probeLighting[ProbeLightingAddress(index, kProbeSource)].x;
    uint  direction = floatBitsToUint(probeLighting[ProbeLightingAddress(index, kProbeSource + 1u)].x);
    return vec4(DecodeGBufferNormal(unpackUnorm2x16(direction)), surface);
}
#    endif
// Lumen's angle test (GatherNeighborRadiance in LumenScreenProbeFiltering.usf): a neighbour's light counts by how
// closely the point it was received from lines up with this probe. The nearer of the two probes' surfaces stands for
// that point (Lumen clamps the neighbour's hit distance to its own), and only the separation toward it moves the point
// off the line, so neighbours along a junction stay while those across the shading next to it drop out.
float ProbeHitAngleWeight(vec3 position, vec4 nearest, vec3 neighborPosition, vec4 neighborNearest, float minimumReach)
{
    vec4  surface = neighborNearest.w > 0.0 && (nearest.w <= 0.0 || neighborNearest.w < nearest.w) ? neighborNearest : nearest;
    float weight  = 1.0;
    if (surface.w > 0.0)
    {
        float across = abs(dot(neighborPosition - position, surface.xyz));
        weight       = 1.0 - clamp(atan(across, max(surface.w, minimumReach)) / kProbeFilterMaxHitAngle, 0.0, 1.0);
    }
    return weight;
}
float ProbeHitAngleWeight(vec3 position, vec4 nearest, vec3 neighborPosition, vec4 neighborNearest)
{
    return ProbeHitAngleWeight(position, nearest, neighborPosition, neighborNearest, 0.0);
}
// The specular 2D filter applies the angle test while its footprint is widened from 3 x 3 to 7 x 7; the
// diffuse filter aligns its first pass with the crease tangent and keeps the angle test on at every age.
// ProbeNearSurface comes from the current frame's G-buffer, so newly uncovered seam probes do not wait for
// chain age before blocking cross-junction light.
float ProbeHitAngleStrength(ScreenProbe probe, float observedFrames)
{
    return 1.0 - smoothstep(16.0, 64.0, observedFrames);
}
// The frames of history a probe's rays build on, which drive the cold ray layout (screen_probe_trace.glsl). The
// proposal stores them in the top byte of the first light word; the light indices use the low 24 bits.
uint ProbePackColdAge(float age)
{
    return uint(ceil(clamp(age, 0.0, 255.0))) << 24u;
}
#    ifdef SCREEN_CDF_READ
uint ProbeScheduledBatches(uint index)
{
    return bitfieldExtract(probeCDF[index * screenProbe.layoutInfo.z + 33u], 24, 7);
}
float ProbeColdAge(uint index)
{
    return float(probeCDF[index * screenProbe.layoutInfo.z + 32u] >> 24u);
}
#    endif
#    ifdef SCREEN_REPROJECT_LANES
#        ifndef SCREEN_REPROJECT_SLOTS
#            define SCREEN_REPROJECT_SLOTS 1u
#        endif
#        ifndef SCREEN_REPROJECT_SLOT
#            define SCREEN_REPROJECT_SLOT 0u
#        endif
// A relocated probe samples the previous field at its new world position.
// Keep raw histories at their original anchors. Repeated feedback of spatially
// filtered lighting would move energy along the camera path on each relocation.
shared uint  pastIndices[SCREEN_REPROJECT_SLOTS][18];
shared float pastWeights[SCREEN_REPROJECT_SLOTS][18];
shared vec2  pastOffsets[SCREEN_REPROJECT_SLOTS][18];
shared float pastSupport[SCREEN_REPROJECT_SLOTS];
shared float pastWeightSum[SCREEN_REPROJECT_SLOTS];
void         ProbeHistoryFootprint(ScreenProbe probe, vec4 nearest, uint lane, bool enabled)
{
    uint slot = SCREEN_REPROJECT_SLOT;
    if (enabled)
    {
        uint  frame = probe.source.x >> 30u;
        vec2  pixel = ProbeProject(probe.position.xyz, screenProbe.previousProjectionViews[frame]);
        ivec2 tile  = ivec2(floor(pixel / float(screenProbe.spacing)));
        vec4  clip  = screenProbe.projectionView * vec4(probe.position.xyz, 1.0);
        // How far this probe's chain trusts the taps' junction distances (ProbeContactConfidence).
        float contactConfidence = ProbeContactConfidence(probe.normal.w);
        for (uint tap = lane; tap < 18u; tap += SCREEN_REPROJECT_LANES)
        {
            uint  neighbor = tap / 2u;
            ivec2 cell     = tile + ivec2(int(neighbor % 3u) - 1, int(neighbor / 3u) - 1);
            float weight   = 0.0;
            vec2  offset   = vec2(0);
            uint  index    = 0u;
            if (all(greaterThanEqual(cell, ivec2(0))) && all(lessThan(cell, ivec2(screenProbe.grid.xy))))
            {
                uint base = uint(cell.x) + screenProbe.grid.x * uint(cell.y);
                index     = ((tap & 1u) == 0u ? base : screenProbe.grid.z + base / screenProbe.adaptiveTiles) | (frame << 30u);
                ScreenProbe old = PreviousProbe(index);
                if (old.source.w == probe.source.w && old.position.w != 0.0
                    && ((tap & 1u) == 0u || all(equal(ivec2(old.source.yz / screenProbe.spacing), cell))))
                {
                    offset    = (ProbeProject(old.position.xyz, screenProbe.previousProjectionViews[frame]) - pixel)
                              / (1.25 * float(screenProbe.spacing));
                    vec2 tent = max(vec2(1) - abs(offset), vec2(0));
                    weight    = tent.x * tent.y * ProbePlaneWeight(probe.position.xyz, probe.normal.xyz, old);
                    if (weight > 0.0 && contactConfidence > 0.0)
                    {
                        float oldReach = PreviousProbeLighting(index, kProbeSource).x;
                        vec4  surface  = nearest;
                        if (oldReach > 0.0 && (surface.w <= 0.0 || oldReach < surface.w))
                        {
                            uint packed = floatBitsToUint(PreviousProbeLighting(index, kProbeSource + 1u).x);
                            surface     = vec4(DecodeGBufferNormal(unpackUnorm2x16(packed)), oldReach);
                        }
                        if (surface.w > 0.0)
                        {
                            float across       = abs(dot(probe.position.xyz - old.position.xyz, surface.xyz));
                            float minimumReach = .5 * ProbeDirectionSpacing(clip, probe.normal.xyz, surface.xyz);
                            // Reject cross-seam relocations symmetrically using the closer contact distance,
                            // floored at half a probe spacing so sub-tile shifts along a sloping crease keep history.
                            weight *= exp2(-8.0 * contactConfidence * across / max(surface.w, minimumReach));
                        }
                    }
                }
            }
            pastIndices[slot][tap] = index;
            pastWeights[slot][tap] = weight;
            pastOffsets[slot][tap] = weight * offset;
        }
    }
    barrier();
    if (enabled && lane == 0u)
    {
        float total = 0.0;
        vec2  first = vec2(0);
        for (uint tap = 0u; tap < 18u; ++tap)
        {
            total += pastWeights[slot][tap];
            first += pastOffsets[slot][tap];
        }
        vec2 offset         = abs(first) / max(total, 1e-20);
        pastWeightSum[slot] = total;
        // Near a disocclusion the available anchors may all lie to one side.
        // Only the overlapping part of their footprint supplies prior samples.
        pastSupport[slot] = min(total, 1.0) * max(1.0 - max(offset.x, offset.y), 0.0);
    }
    barrier();
}
void ProbeHistoryFootprint(ScreenProbe probe, uint lane)
{
    ProbeHistoryFootprint(probe, vec4(0), lane, true);
}
// radianceVariance is the error variance of the footprint's value as this probe's prior. The spread of the
// taps around their mean also counts a smooth gradient, which the tent-weighted value follows, and each tap's
// own sampling noise, which averaging the taps reduces. Count only what a plane through the taps leaves
// unexplained beyond that noise, plus the plane's offset between the taps' centre and the probe. During motion
// every anchor is re-placed each frame; counting young taps' noise as bias discounted every relocation and kept
// probes young. Both spreads are corrected for the degrees of freedom of the taps' effective count n, by
// n / (n - 1) and n / (n - 3), so a plane through few taps cannot read as agreement. Below four effective taps,
// or where the fit would exceed the plain spread, keep the plain spread less the noise.
vec4 ProbePastValue(ScreenProbe probe, uint item, out float radianceVariance)
{
    uint  slot       = SCREEN_REPROJECT_SLOT;
    vec4  value      = vec4(0);
    float second     = 0.0;
    vec2  offsetMean = vec2(0), lumaOffset = vec2(0);
    vec3  offsetSecond = vec3(0);
    float tapNoise     = 0.0;
    float squares      = 0.0;
    for (uint tap = 0u; tap < 18u; ++tap)
    {
        float weight = pastWeights[slot][tap];
        if (weight > 0.0)
        {
            uint index       = pastIndices[slot][tap];
            vec4 sampleValue = PreviousProbeLighting(index, item);
            if ((item & 3u) == 3u)
            {
                vec3 anchor = PreviousProbe(index).normal.xyz;
                for (uint channel = 0u; channel < 3u; ++channel)
                {
                    vec4 sh               = PreviousProbeLighting(index, item - 3u + channel);
                    sampleValue[channel] += ProbeNormalCorrection(ProbeNormalResponse(sh, anchor), anchor, probe.normal.xyz);
                }
            }
            if ((item & 3u) == 3u)
            {
                float luma    = HybridLuminance(sampleValue.rgb);
                vec2  offset  = pastOffsets[slot][tap] / weight;
                second       += weight * luma * luma;
                offsetMean   += weight * offset;
                lumaOffset   += weight * luma * offset;
                offsetSecond += weight * vec3(offset.x * offset.x, offset.x * offset.y, offset.y * offset.y);
                squares      += weight * weight;
                // A tap's estimate varies by its per-frame variance over the frames its mean averages.
                vec4 statistics  = PreviousProbeLighting(index, 8u + (item >> 2u));
                tapNoise        += weight * max(statistics.w, 0.0) / ProbeHistoryWindow(statistics.z);
            }
            value += sampleValue * weight;
        }
    }
    float total       = max(pastWeightSum[slot], 1e-20);
    value            /= total;
    float mean        = HybridLuminance(value.rgb);
    float noise       = tapNoise / total;
    float taps        = squares > 0.0 ? total * total / squares : 0.0;
    float plain       = max(second / total - mean * mean, 0.0);
    radianceVariance  = taps > 1.0 ? plain * taps / (taps - 1.0) : plain;
    offsetMean       /= total;
    vec2 covariance   = lumaOffset / total - mean * offsetMean;
    vec3 spread =
        offsetSecond / total - vec3(offsetMean.x * offsetMean.x, offsetMean.x * offsetMean.y, offsetMean.y * offsetMean.y);
    float determinant = spread.x * spread.z - spread.y * spread.y;
    if (taps >= 4.0 && determinant > 1e-4 * max(spread.x * spread.z, 1e-20))
    {
        vec2 gradient =
            vec2(spread.z * covariance.x - spread.y * covariance.y, spread.x * covariance.y - spread.y * covariance.x)
            / determinant;
        float residual   = max(plain - dot(covariance, gradient), 0.0) * taps / (taps - 3.0);
        float bias       = dot(gradient, offsetMean);
        radianceVariance = min(radianceVariance, residual + bias * bias);
    }
    radianceVariance = max(radianceVariance - noise, 0.0);
    return value;
}
vec4 ProbePastValue(ScreenProbe probe, uint item)
{
    float unused;
    return ProbePastValue(probe, item, unused);
}
float ProbeRelocatedBatches(vec4 statistics, float measuredBatches, float spatialVariance)
{
    float frameVariance = max(statistics.w, statistics.y - statistics.x * statistics.x);
    float priorVariance = frameVariance + ProbeHistoryWindow(statistics.z) * spatialVariance;
    float fraction      = priorVariance > 0.0 ? frameVariance / priorVariance : 1.0;
    return measuredBatches * pastSupport[SCREEN_REPROJECT_SLOT] * fraction;
}
#    endif
// Each direction distribution stores its normalized first angular moment and radiant weight.
struct ProbeLobe
{
    vec3  axis;
    float concentration;
    float weight;
};
ProbeLobe ProbeReadLobe(uint axis, uint shape)
{
    vec2 data = unpackHalf2x16(shape);
    return ProbeLobe(DecodeGBufferNormal(unpackUnorm2x16(axis)), data.x, shape != 0u ? exp2(data.y) : 0.0);
}
uvec2 ProbeWriteLobe(vec4 moment)
{
    float magnitude = length(moment.xyz);
    vec3  axis      = magnitude > 0.0 ? moment.xyz / magnitude : vec3(0, 0, 1);
    uint  shape     = moment.w > 0.0 ? packHalf2x16(vec2(clamp(magnitude / moment.w, .0001, 1.0), log2(moment.w))) : 0u;
    return uvec2(packUnorm2x16(EncodeGBufferNormal(axis)), shape);
}
#endif
#endif
