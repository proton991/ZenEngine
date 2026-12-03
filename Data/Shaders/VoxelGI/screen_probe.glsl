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
    uint  residualEnvironment;
    uint  placement;  // jitter offset x in bits 0-7, y in bits 8-15; bit 16: re-placed every frame; bit 17: stateless
    uvec4 layoutInfo; // lighting stride, proposal flags, proposal stride, probe sampling pattern
    vec4  environment[ZEN_SCREEN_PROBE_HISTORY_FRAMES]; // effective intensity, rotation, source-tile mask enabled
    vec4  orientation[ZEN_SCREEN_PROBE_HISTORY_FRAMES];
    vec4  nearField;   // fixed scene length, probe spacings, pixel footprint per clip depth, mode (ProbeNearFieldMode)
    uvec4 diagnostics; // x: tap-set switches, y: count churn this frame, z: anchor ramp frames (ProbeGatherDedupe)
}
screenProbe;
#ifdef SCREEN_PROBE_CHURN_ACCESS
// Diagnostic: this frame's anchor churn, counted when diagnostics.y is set (ProbeCountChurn in
// screen_probe_integrate.glsl; ScreenProbeGI::ReadChurnCounts). Words 0-3 base and 4-7 adaptive probes: kept in the
// same slot, kept from another slot of the last frame, kept from an older frame while no probe of the last frame held
// it (revived), new. Words 8-11: last frame's anchors that no probe holds now, base, of those still visible, adaptive,
// still visible. Words 12-15: valid base and adaptive probes now, distinct base and adaptive anchors last frame.
layout(std430, set = 1, binding = 116) SCREEN_PROBE_CHURN_ACCESS coherent buffer ScreenProbeChurnCounts
{
    uint churnCounts[16];
};
#endif
// Diagnostic split of diffuse hits (VoxelGISettings::ProbeNearField): hits nearer than the near-field radius are the
// near field; the rest and every miss are the far field.
const uint kProbeNearFieldOff = 0u, kProbeNearFieldFarOnly = 1u, kProbeNearFieldNearOnly = 2u,
           kProbeNearFieldFarNormalized = 3u;
uint       ProbeNearFieldMode()
{
    return uint(screenProbe.nearField.w);
}
// The cosine-weighted share of a probe's hemisphere whose rays pass the near-field radius, as its lighting vector
// kProbeFarShare keeps it. FarNormalized probes divide their far field by it: the light an open hemisphere would
// receive from the visible far field. A probe whose rays almost all stay within the radius has too few far rays for
// that ratio: the filters weight probes by this share, and the division never takes less than kProbeFarShareMinimum.
const uint  kProbeFarShare        = 12u;
const float kProbeFarShareMinimum = .05;
// The near-field radius at a receiver. Shading next to a junction changes over the junction's distance, which can be
// far below the probe spacing, so a probe cannot resolve light received from nearer than about two of its spacings.
// The spacing is measured along the surface, where a grazing view spreads the screen-locked grid; a fixed scene length
// below it keeps the radius steady while the camera walks toward a surface. Probes and pixels evaluate the same radius.
#ifndef SCREEN_PROBE_CLEAR
float ProbeNearFieldRadius(vec3 position, vec3 normal)
{
    vec4  clip      = screenProbe.projectionView * vec4(position, 1.0);
    vec3  view      = normalize(position - hybrid.worldOrigin.xyz);
    float grazing   = max(abs(dot(view, normal)), .25);
    float footprint = max(clip.w, 0.0) * screenProbe.nearField.z * float(screenProbe.spacing) / grazing;
    return max(screenProbe.nearField.x, screenProbe.nearField.y * footprint);
}
#endif
// The share of a diffuse sample the probes keep under the near-field mode.
float ProbeNearFieldShare(bool near)
{
    uint  mode  = ProbeNearFieldMode();
    float share = 1.0;
    if (mode == kProbeNearFieldFarOnly || mode == kProbeNearFieldFarNormalized)
    {
        share = near ? 0.0 : 1.0;
    }
    else if (mode == kProbeNearFieldNearOnly)
    {
        share = near ? 1.0 : 0.0;
    }
    return share;
}
// The pixel within each tile that this frame's base probes sit on (Doc/HybridGI/ProbeJitterPlan.md).
uvec2 ProbePlacementOffset()
{
    return uvec2(screenProbe.placement & 0xffu, (screenProbe.placement >> 8u) & 0xffu);
}
// Jittered probes are re-placed every frame.
bool ProbeJittered()
{
    return (screenProbe.placement & 0x10000u) != 0u;
}
// Stateless probes carry no lighting history: each holds one frame of rays, and the pixel history averages them.
bool ProbeStateless()
{
    return (screenProbe.placement & 0x20000u) != 0u;
}
// Diagnostic: the diffuse probes skip their spatial filter (VoxelGISettings::probeSpatialFilter, placement bit 18).
bool ProbeDiffuseFilterDisabled()
{
    return (screenProbe.placement & 0x40000u) != 0u;
}
// Diagnostic: the gathered probe quantity that replaces the recorded age (VoxelGISettings::probeGatherDiagnostic,
// placement bits 20-23).
uint ProbeGatherDiagnostic()
{
    return (screenProbe.placement >> 20u) & 15u;
}
// Junction-drift candidates (VoxelGISettings): the diffuse filter measures neighbours by their projected anchors
// (bit 19); probes keep only anchors they own, 1 strict, 2 by surface, 3 strict for base probes only (bits 24-25);
// anchors stay where they are on a still camera (bit 26).
bool ProbeFilterAnchorOffsets()
{
    return (screenProbe.placement & 0x80000u) != 0u;
}
uint ProbeAnchorOwnership()
{
    return (screenProbe.placement >> 24u) & 3u;
}
bool ProbeStillRecenter()
{
    return (screenProbe.placement & 0x4000000u) == 0u;
}
// Junction-drift diagnostics (VoxelGISettings): the gather's slope correction at its measured confidence (0), at full
// strength (1) or off (2) (bits 27-28); a probe that would be re-placed keeps a still visible anchor of another
// orientation in its tile instead (bit 29).
uint ProbeGatherSlope()
{
    return (screenProbe.placement >> 27u) & 3u;
}
bool ProbeAnchorPersist()
{
    return (screenProbe.placement & 0x20000000u) != 0u;
}
// Diagnostics of the tap set the gather sees from frame to frame (VoxelGISettings, diagnostics.x): bit 0 counts an
// anchor that several probes hold once (probeGatherDedupe); bits 1-2 select the adaptive probes, 0 by support deficit,
// 1 none, 2 stable (probeAdaptive); bit 3 keeps a rotation-stable anchor set (probeStableAnchors).
bool ProbeGatherDedupe()
{
    return (screenProbe.diagnostics.x & 1u) != 0u;
}
uint ProbeAdaptiveMode()
{
    return (screenProbe.diagnostics.x >> 1u) & 3u;
}
bool ProbeStableAnchors()
{
    return (screenProbe.diagnostics.x & 8u) != 0u;
}
// probeFilterDirect (diagnostics.x bits 4-5): the diffuse filter gathers over anchors by projected distance, 1 for
// every probe (the reference), 2 for probes whose radius is within the cap (the fast form).
uint ProbeFilterDirectMode()
{
    return (screenProbe.diagnostics.x >> 4u) & 3u;
}
// Whether the camera moved since the last frame: its projection changed.
bool ProbeViewMoved()
{
    bool moved = false;
    for (int column = 0; column < 4; ++column)
    {
        moved = moved || any(notEqual(screenProbe.projectionView[column], screenProbe.previousProjectionViews[0][column]));
    }
    return moved;
}
// Set on frames whose anchor churn is read back (ScreenProbeChurnCounts).
bool ProbeCountChurn()
{
    return screenProbe.diagnostics.y != 0u;
}
// Every probe signal blends at most this many frames of history, whatever changed in the scene. A probe's maturity
// (statistics age) still counts every frame it has been observed.
const float kProbeHistoryFrames = 32.0;
const uint  kProbeSource        = 10u;
// The frames a probe's mean averages: its observed frames up to the window.
float ProbeHistoryWindow(float maturity)
{
    return clamp(maturity, 1.0, kProbeHistoryFrames);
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
#if defined(SCREEN_SPECULAR_WRITE) || defined(PROBE_ATLAS_GUIDE) \
    || (defined(SCREEN_PROBE_CLEAR) && !defined(SCREEN_PROBE_DIFFUSE_ONLY))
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
    return source >> 30u == 0u ? previousProbes[0].values[index]
         : source >> 30u == 1u ? previousProbes[1].values[index]
                               : previousProbes[2].values[index];
}
vec4 PreviousLightingAt(uint source, uint index)
{
    return source >> 30u == 0u ? previousProbeLighting[0].values[index]
         : source >> 30u == 1u ? previousProbeLighting[1].values[index]
                               : previousProbeLighting[2].values[index];
}
vec4 PreviousProbeLighting(uint source, uint item)
{
    return PreviousLightingAt(source, ProbeLightingAddress(source & 0x3fffffffu, item));
}
#    if defined(SCREEN_SPECULAR_WRITE) || defined(PROBE_ATLAS_GUIDE)
uvec2 PreviousProbeSpecular(uint source, uint texel)
{
    uint index = (source & 0x3fffffffu) * ZEN_SCREEN_PROBE_ATLAS_CELLS + texel;
    return source >> 30u == 0u ? previousProbeSpecularData[0].values[index]
         : source >> 30u == 1u ? previousProbeSpecularData[1].values[index]
                               : previousProbeSpecularData[2].values[index];
}
#    endif
#    ifdef SCREEN_CDF_WRITE
uint PreviousProbeCDF(uint source, uint entry)
{
    uint index = (source & 0x3fffffffu) * screenProbe.layoutInfo.z + entry;
    return source >> 30u == 0u ? previousProbeCDF[0].values[index]
         : source >> 30u == 1u ? previousProbeCDF[1].values[index]
                               : previousProbeCDF[2].values[index];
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
    return max(age, batches / mature);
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
// Whether a probe with an index below `limit` holds `anchor`'s world point this frame, or with `previous` in the last
// frame (with `limit` = grid.z: whether a base probe does). A probe keeps an anchor within 0.75 spacing of its
// receiver, outside fast motion, so every probe that holds it belongs to the three by three tiles around the tile the
// anchor projects into. probeGatherDedupe counts an anchor only through its lowest-index holder, the same probe in the
// gather and in both filter passes.
bool ProbeAnchorHeldBelow(uint limit, ScreenProbe anchor, bool previous)
{
    mat4  view = previous ? screenProbe.previousProjectionViews[0] : screenProbe.projectionView;
    ivec2 home = ivec2(floor(ProbeProject(anchor.position.xyz, view) / float(screenProbe.spacing)));
    bool  held = false;
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            ivec2 cell = home + ivec2(x, y);
            if (all(greaterThanEqual(cell, ivec2(0))) && all(lessThan(cell, ivec2(screenProbe.grid.xy))))
            {
                uint base = uint(cell.x) + uint(cell.y) * screenProbe.grid.x;
                for (uint kind = 0u; kind < 2u; ++kind)
                {
                    uint other = kind == 0u ? base : screenProbe.grid.z + base / screenProbe.adaptiveTiles;
                    if (!held && other < limit)
                    {
                        ScreenProbe holder = previous ? PreviousProbe(other) : probes[other];
                        held               = holder.position.w != 0.0 && all(equal(holder.position.xyz, anchor.position.xyz));
                    }
                }
            }
        }
    }
    return held;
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
    vec3  delta      = position - anchor;
    float minimum    = screenProbe.control.x * .00002;
    float tolerance2 = max(minimum * minimum, dot(delta, delta) * .0016);
    float plane      = max(abs(dot(delta, normal)), abs(dot(delta, anchorNormal)));
    float cosine     = max(dot(normal, anchorNormal), 0.0);
    float fourth     = (cosine * cosine) * (cosine * cosine);
    float eighth     = fourth * fourth;
    return (eighth * eighth) * exp2(-plane * plane / tolerance2);
}
float ProbePlaneWeight(vec3 position, vec3 normal, ScreenProbe probe)
{
    return float(probe.position.w != 0.0) * ProbePlaneAgreement(position, normal, probe.position.xyz, probe.normal.xyz);
}
// The G-buffer surface at a pixel as a probe receiver: position, geometric normal and surface identity, invalid on the
// sky.
ScreenProbe ProbeReceiver(ivec2 pixel)
{
    pixel          = clamp(pixel, ivec2(0), ivec2(hybrid.resolution.xy) - 1);
    uint  identity = texelFetch(receiverSurface, pixel, 0).g;
    bool  valid    = texelFetch(receiverDepth, pixel, 0).r < 1.0 && identity != 0u;
    uvec2 tile     = uvec2(pixel) / screenProbe.spacing;
    float birth    = screenProbe.layoutInfo.w == 2u ? 1.0 + float(tile.y * screenProbe.grid.x + tile.x) : 1.0;
    return ScreenProbe(vec4(valid ? HybridPosition(pixel) : vec3(0), valid ? birth : 0.0),
                       vec4(valid ? HybridGeometricNormal(pixel) : vec3(0, 0, 1), 1),
                       uvec4(0xffffffffu, uvec2(pixel), identity));
}
// Whether an old anchor that projects to `pixel` is still visible there: the G-buffer shows its surface.
bool ProbeAnchorVisible(ivec2 pixel, ScreenProbe old)
{
    ScreenProbe surface = ProbeReceiver(pixel);
    return surface.source.w == old.source.w && ProbePlaneWeight(surface.position.xyz, surface.normal.xyz, old) > .5;
}
// A pixel of the two by two around `pixel` whose G-buffer shows an old anchor's surface, or -1. A one-pixel test
// rejects an anchor within a pixel of an edge whenever the edge's sub-pixel phase changes.
ivec2 ProbeAnchorVisiblePixel(vec2 pixel, ScreenProbe old)
{
    ivec2 own   = ivec2(floor(pixel));
    ivec2 step  = ivec2(greaterThanEqual(pixel - vec2(own), vec2(.5))) * 2 - 1;
    ivec2 found = ivec2(-1);
    for (uint corner = 0u; corner < 4u; ++corner)
    {
        ivec2 candidate = own + ivec2(corner & 1u, corner >> 1u) * step;
        if (found.x < 0 && HybridInView(candidate) && ProbeAnchorVisible(candidate, old))
        {
            found = candidate;
        }
    }
    return found;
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
// The far share a probe's lighting divides by (kProbeFarShare); one unless probes normalize their far field.
float ProbeFarShareOf(uint index)
{
    float share = probeLighting[ProbeLightingAddress(index, kProbeFarShare)].x;
    return ProbeNearFieldMode() == kProbeNearFieldFarNormalized ? max(share, kProbeFarShareMinimum) : 1.0;
}
// probeAnchorRamp (diagnostics.z frames): a new anchor's weight in the gather and the diffuse filter rises over that
// many frames, so an anchor that appears does not pop. kProbeFarShare's y holds the frames the anchor has existed.
float ProbeAnchorRamp(uint index)
{
    float ramp = 1.0;
    if (screenProbe.diagnostics.z != 0u)
    {
        float age = probeLighting[ProbeLightingAddress(index, kProbeFarShare)].y;
        ramp      = min((age + 1.0) / float(screenProbe.diagnostics.z), 1.0);
    }
    return ramp;
}
#    endif
// Lumen's angle test (GatherNeighborRadiance in LumenScreenProbeFiltering.usf): a neighbour's light counts by how
// closely the point it was received from lines up with this probe. The nearer of the two probes' surfaces stands for
// that point (Lumen clamps the neighbour's hit distance to its own), and only the separation toward it moves the point
// off the line, so neighbours along a junction stay while those across the shading next to it drop out.
float ProbeHitAngleWeight(vec3 position, vec4 nearest, vec3 neighborPosition, vec4 neighborNearest)
{
    vec4  surface = neighborNearest.w > 0.0 && (nearest.w <= 0.0 || neighborNearest.w < nearest.w) ? neighborNearest : nearest;
    float weight  = 1.0;
    if (surface.w > 0.0)
    {
        float across = abs(dot(neighborPosition - position, surface.xyz));
        weight       = 1.0 - clamp(atan(across, surface.w) / kProbeFilterMaxHitAngle, 0.0, 1.0);
    }
    return weight;
}
// The filters apply the angle test while a probe is young: then its own few samples weigh little against its
// neighbours, and those across a junction brightened it until it settled, as after a re-placement while moving.
// A settled probe's own history outweighs its neighbours. Limiting them as well removed the light they average
// at a junction, and the probe's noise then wandered there as slow shadows on a still camera. The test also
// phases in over the chain's first frames, as Lumen relaxes it on disoccluded probes (bRelaxAngleWeight), whose
// few samples need the neighbours, as after a turn. observedFrames is the probe's maturity in frames.
// Stateless probes take the settled probes' rule: no test. Lumen applies it to every probe at full strength, but a
// one-frame probe then keeps too few neighbours, and the junction band's still-camera drift rose from 11% to 32%.
float ProbeHitAngleStrength(ScreenProbe probe, float observedFrames)
{
    float strength = smoothstep(3.0, 8.0, probe.normal.w) * (1.0 - smoothstep(32.0, 192.0, observedFrames));
    return ProbeStateless() ? 0.0 : strength;
}
// The frames of history a probe's rays build on, which drive the cold ray layout (screen_probe_trace.glsl). The
// proposal stores them in the top byte of the first light word; the light indices use the low 24 bits.
uint ProbePackColdAge(float age)
{
    return uint(ceil(clamp(age, 0.0, 255.0))) << 24u;
}
// High bit of the batch-count word follows the frozen atlas CDF across reprojections.
const uint kProbeAtlasGuide = 1u << 31u;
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
// A relocated probe samples the previous field at its new world position.
// Keep raw histories at their original anchors. Repeated feedback of spatially
// filtered lighting would move energy along the camera path on each relocation.
shared uint  pastIndices[18];
shared float pastWeights[18];
shared vec2  pastOffsets[18];
shared float pastSupport;
shared float pastWeightSum;
void         ProbeHistoryFootprint(ScreenProbe probe, uint lane)
{
    uint  frame = probe.source.x >> 30u;
    vec2  pixel = ProbeProject(probe.position.xyz, screenProbe.previousProjectionViews[frame]);
    ivec2 tile  = ivec2(floor(pixel / float(screenProbe.spacing)));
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
                    float reach = PreviousProbeLighting(index, kProbeSource).x;
                    if (reach > 0.0)
                    {
                        uint  packed        = floatBitsToUint(PreviousProbeLighting(index, kProbeSource + 1u).x);
                        vec3  towardContact = DecodeGBufferNormal(unpackUnorm2x16(packed));
                        float across        = abs(dot(probe.position.xyz - old.position.xyz, towardContact));
                        // Repeated relocations can carry bright history into a concavity. Halve its
                        // weight for each 1/32 of the contact distance crossed. Motion along the edge keeps it.
                        weight *= exp2(-32.0 * contactConfidence * across / reach);
                    }
                }
            }
        }
        pastIndices[tap] = index;
        pastWeights[tap] = weight;
        pastOffsets[tap] = weight * offset;
    }
    barrier();
    if (lane == 0u)
    {
        float total = 0.0;
        vec2  first = vec2(0);
        for (uint tap = 0u; tap < 18u; ++tap)
        {
            total += pastWeights[tap];
            first += pastOffsets[tap];
        }
        vec2 offset   = abs(first) / max(total, 1e-20);
        pastWeightSum = total;
        // Near a disocclusion the available anchors may all lie to one side.
        // Only the overlapping part of their footprint supplies prior samples.
        pastSupport = min(total, 1.0) * max(1.0 - max(offset.x, offset.y), 0.0);
    }
    barrier();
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
    vec4  value      = vec4(0);
    float second     = 0.0;
    vec2  offsetMean = vec2(0), lumaOffset = vec2(0);
    vec3  offsetSecond = vec3(0);
    float tapNoise     = 0.0;
    float squares      = 0.0;
    for (uint tap = 0u; tap < 18u; ++tap)
    {
        float weight = pastWeights[tap];
        if (weight > 0.0)
        {
            uint index       = pastIndices[tap];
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
                vec2  offset  = pastOffsets[tap] / weight;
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
    float total       = max(pastWeightSum, 1e-20);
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
    return measuredBatches * pastSupport * fraction;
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
