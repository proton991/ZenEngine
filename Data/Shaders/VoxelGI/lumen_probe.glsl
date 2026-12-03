#ifndef ZEN_LUMEN_PROBE
#define ZEN_LUMEN_PROBE
// The Lumen-mirror screen probes (Doc/HybridGI/LumenProbeModePlan.md). They share the screen-probe uniform block and
// probe record with the anchored probes, but keep no lighting history: screen_probe.glsl declares neither the anchored
// probes' previous frames nor their lighting here.
#define SCREEN_PROBE_LUMEN
// Ray generation (LUMEN_PROBE_RAY_PIPELINE) has no compute groups.
#ifndef LUMEN_PROBE_RAY_PIPELINE
#    define SCREEN_PROBE_COMPUTE
#endif
#include "screen_probe.glsl"
#include "Graphics/Shared/LumenProbeGI.h"
const uint kLumenAdaptiveCount = 0u;
#ifndef LUMEN_ADAPTIVE_UNUSED
#    ifdef LUMEN_ADAPTIVE_READ
#        define LUMEN_ADAPTIVE_ACCESS readonly
#    elif defined(LUMEN_ADAPTIVE_WRITE)
#        define LUMEN_ADAPTIVE_ACCESS writeonly
#    else
#        define LUMEN_ADAPTIVE_ACCESS
#    endif
// This frame's adaptive placement: the spawned adaptive probe count, then ZEN_LUMEN_PROBE_TILE_WORDS per uniform tile.
layout(std430, set = 1, binding = 160) LUMEN_ADAPTIVE_ACCESS buffer LumenProbeAdaptive
{
    uint lumenAdaptive[];
};
#endif
// The bits of a tile's candidates without uniform support (ScreenProbeAdaptivePlacementMarkCS).
uint LumenTileMaskAddress(uint tile)
{
    return 1u + tile * ZEN_LUMEN_PROBE_TILE_WORDS;
}
// The number of adaptive probes spawned in a tile (Lumen's ScreenTileAdaptiveProbeHeader).
uint LumenTileCountAddress(uint tile)
{
    return LumenTileMaskAddress(tile) + 1u;
}
// The adaptive probe indices of a tile, counted from the first adaptive slot (ScreenTileAdaptiveProbeIndices).
uint LumenTileProbeAddress(uint tile, uint item)
{
    return LumenTileMaskAddress(tile) + 2u + item;
}
uint LumenProbeTileIndex(uvec2 tile)
{
    return tile.x + tile.y * screenProbe.grid.x;
}
uint LumenMaxAdaptiveProbes()
{
    return screenProbe.grid.w - screenProbe.grid.z;
}
#if !defined(LUMEN_ADAPTIVE_UNUSED) && !defined(LUMEN_ADAPTIVE_WRITE)
// The spawned adaptive probes; the counter keeps counting past the cap (GetNumAdaptiveScreenProbes).
uint LumenAdaptiveProbeCount()
{
    return min(lumenAdaptive[kLumenAdaptiveCount], LumenMaxAdaptiveProbes());
}
#endif
#ifdef SCREEN_PROBE_COMPUTE
// The tile and sample index of a lane when one 64-lane group handles all candidates of eight uniform probes.
const uint kLumenTilesPerGroup = 64u / ZEN_LUMEN_PROBE_ADAPTIVE_SAMPLES;
uint       LumenGroupTile(uint lane)
{
    return ProbeGroupIndex() * kLumenTilesPerGroup + lane / ZEN_LUMEN_PROBE_ADAPTIVE_SAMPLES;
}
#endif
uvec2 LumenTileCoordinate(uint tile)
{
    return uvec2(tile % screenProbe.grid.x, tile / screenProbe.grid.x);
}
// Lumen's GetScreenTileJitter: Hammersley16(index, 8, 0) scaled to the tile, one offset for the whole grid each frame.
uvec2 LumenProbeJitterAt(uint frame)
{
    uint index = frame % ZEN_LUMEN_PROBE_JITTER_FRAMES;
    return uvec2(index, bitfieldReverse(index) >> 29u) * screenProbe.spacing / ZEN_LUMEN_PROBE_JITTER_FRAMES;
}
uvec2 LumenProbeJitter()
{
    return LumenProbeJitterAt(screenProbe.placement);
}
// The frame index of the sampling noise. A measurement's sampling phase (VoxelGISettings::samplingPhase, in
// layoutInfo.w) offsets it by whole jitter and direction cycles, so it reseeds the noise without moving the probes.
uint LumenNoiseFrame()
{
    return screenProbe.placement + screenProbe.layoutInfo.w * 65536u;
}
// Lumen's Rand3DPCG16 (RandomPCG.ush): three 16-bit values per integer coordinate.
uvec3 LumenRand3DPCG16(ivec3 p)
{
    uvec3 v  = uvec3(p) * 1664525u + 1013904223u;
    v.x     += v.y * v.z;
    v.y     += v.z * v.x;
    v.z     += v.x * v.y;
    v.x     += v.y * v.z;
    v.y     += v.z * v.x;
    v.z     += v.x * v.y;
    return v >> 16u;
}
// Lumen's Hammersley16 (MonteCarlo.ush).
vec2 LumenHammersley16(uint index, uint count, uvec2 random)
{
    return vec2(fract(float(index) / float(count) + float(random.x) * (1.0 / 65536.0)),
                float((bitfieldReverse(index) >> 16u) ^ random.y) * (1.0 / 65536.0));
}
// The uniform probe's pixel in a tile: jittered, and kept inside the view (GetUniformScreenProbeScreenPosition).
ivec2 LumenUniformProbePixel(uvec2 tile)
{
    return ivec2(min(tile * screenProbe.spacing + LumenProbeJitter(), hybrid.resolution.xy - 1u));
}
// A candidate for an adaptive probe in a uniform probe's tile (GetAdaptiveSampleCoord). It may lie outside the view.
ivec2 LumenAdaptiveSamplePixel(uvec2 tile, uint sampleIndex)
{
    uvec2 seed   = LumenRand3DPCG16(ivec3(tile, screenProbe.placement % ZEN_LUMEN_PROBE_JITTER_FRAMES)).xy;
    vec2  offset = LumenHammersley16(sampleIndex, ZEN_LUMEN_PROBE_ADAPTIVE_SAMPLES, seed) * float(screenProbe.spacing);
    return ivec2(tile * screenProbe.spacing + LumenProbeJitter()
                 + uvec2(clamp(offset, vec2(0), vec2(screenProbe.spacing - 1u))));
}
bool LumenValidReceiver(ivec2 pixel)
{
    return HybridInView(pixel) && texelFetch(receiverDepth, pixel, 0).r < 1.0 && texelFetch(receiverSurface, pixel, 0).g != 0u;
}
// A probe at a receiver pixel, invalid where the pixel shows no geometry. Probes keep the geometric normal for their
// ray origins, as anchored probes do; normal.w counts no history.
ScreenProbe LumenProbeReceiver(ivec2 pixel)
{
    bool valid = LumenValidReceiver(pixel);
    return ScreenProbe(vec4(valid ? HybridPosition(pixel) : vec3(0), valid ? 1.0 : 0.0),
                       vec4(valid ? HybridGeometricNormal(pixel) : vec3(0, 0, 1), 1),
                       uvec4(0xffffffffu, uvec2(pixel), valid ? texelFetch(receiverSurface, pixel, 0).g : 0u));
}
// Lumen's interpolation weights: InterpolationDepthWeight 1 and its fallback 0.1, each times the -10000 scale.
const float kLumenProbeDepthWeight         = -10000.0;
const float kLumenProbeFallbackDepthWeight = -1000.0;
// Below this summed weight a receiver has no probe support (MIN_PROBE_INTERPOLATION_WEIGHT).
const float kLumenProbeMinWeight = .01;
// Lumen's SceneDepth: the view-space depth of a position.
float LumenProbeSceneDepth(vec3 position)
{
    return max((screenProbe.projectionView * vec4(position, 1)).w, 1e-6);
}
// A receiver's plane (Lumen's ScenePlane) from its shading normal and position.
vec4 LumenReceiverPlane(ivec2 pixel)
{
    vec3 normal = HybridNormal(pixel);
    return vec4(normal, dot(HybridPosition(pixel), normal));
}
// The squared distance of a probe from a receiver's plane, relative to the receiver's depth.
float LumenRelativePlaneDistance(vec4 plane, float depth, vec3 probePosition)
{
    float distance = abs(dot(probePosition, plane.xyz) - plane.w) / depth;
    return distance * distance;
}
// The pixel's position on the uniform probe grid, without the jitter (ScreenProbeFullResScreenCoord).
uvec2 LumenGridPixel(ivec2 pixel, vec2 noiseOffset)
{
    return uvec2(clamp(vec2(pixel) - vec2(LumenProbeJitter()) + noiseOffset, vec2(0), vec2(hybrid.resolution.xy - 1u)));
}
// The first of the 2x2 uniform probe tiles that interpolate a grid pixel (ScreenTileCoord00).
uvec2 LumenCornerTile(uvec2 gridPixel)
{
    return min(gridPixel / screenProbe.spacing, uvec2(max(ivec2(screenProbe.grid.xy) - 2, ivec2(0))));
}
uvec2 LumenCornerOffset(uint corner)
{
    return uvec2(corner & 1u, corner >> 1u);
}
#ifndef SCREEN_PROBE_WRITE
// Lumen's CalculateUniformUpsampleInterpolationWeights with plane weighting: bilinear weights over the 2x2 uniform
// probes around a pixel, on a tile expanded by one pixel, times each probe's distance from the receiver's plane.
// Corners are ordered 00, 10, 01, 11; invalid probes get no weight. Returns the 00 tile.
uvec2 LumenUniformWeights(ivec2 pixel, vec2 noiseOffset, vec4 plane, float depth, out vec4 weights, out vec4 fallback)
{
    uvec2 coordinate = LumenGridPixel(pixel, noiseOffset);
    uvec2 tile00     = LumenCornerTile(coordinate);
    vec2  bilinear   = (vec2(coordinate - tile00 * screenProbe.spacing) + 1.0) / float(screenProbe.spacing + 2u);
    vec4  corners    = vec4((1.0 - bilinear.y) * (1.0 - bilinear.x), (1.0 - bilinear.y) * bilinear.x,
                            bilinear.y * (1.0 - bilinear.x), bilinear.y * bilinear.x);
    for (uint corner = 0u; corner < 4u; ++corner)
    {
        uvec2 tile     = tile00 + LumenCornerOffset(corner);
        float relative = 0.0;
        bool  valid    = all(lessThan(tile, screenProbe.grid.xy));
        if (valid)
        {
            ScreenProbe probe = probes[LumenProbeTileIndex(tile)];
            valid             = probe.position.w != 0.0;
            relative          = LumenRelativePlaneDistance(plane, depth, probe.position.xyz);
        }
        weights[corner]  = valid ? corners[corner] * exp2(kLumenProbeDepthWeight * relative) : 0.0;
        fallback[corner] = valid ? corners[corner] * exp2(kLumenProbeFallbackDepthWeight * relative) : 0.0;
    }
    return tile00;
}
#endif
// Lumen's GetAdaptiveProbeInterpolationWeight: an adaptive probe's plane weight and fallback weight at a pixel, faded
// out over one tile along the nearer axis.
vec2 LumenAdaptiveWeight(ivec2 pixel, vec4 plane, float depth, ivec2 probePixel, vec3 probePosition)
{
    float relative = LumenRelativePlaneDistance(plane, depth, probePosition);
    vec2  distance = abs(vec2(probePixel - pixel));
    float corner   = 1.0 - clamp(min(distance.x, distance.y) / float(screenProbe.spacing), 0.0, 1.0);
    return vec2(exp2(kLumenProbeDepthWeight * relative), exp2(kLumenProbeFallbackDepthWeight * relative)) * corner;
}
#ifdef LUMEN_PROBE_HISTORY
// Last frame's probe records and the luminance of their filtered radiance per octahedral texel. Only read when
// screenProbe.control.y is set: on the first frame after an allocation, a reset or a mode switch they hold nothing.
layout(std430, set = 1, binding = 161) readonly buffer PreviousLumenProbes
{
    ScreenProbe previousLumenProbes[];
};
layout(std430, set = 1, binding = 162) readonly buffer PreviousLumenProbeLuminance
{
    float previousLumenLuminance[];
};
#endif
#ifdef LUMEN_LUMINANCE_WRITE
// The luminance of this frame's filtered radiance per probe texel, which guides the next frame's rays.
layout(std430, set = 1, binding = 163) writeonly buffer LumenProbeLuminance
{
    float lumenLuminance[];
};
#endif
#if defined(LUMEN_RADIANCE_WRITE) || defined(LUMEN_RADIANCE_READ)
#    ifdef LUMEN_RADIANCE_WRITE
#        define LUMEN_RADIANCE_ACCESS writeonly
#    else
#        define LUMEN_RADIANCE_ACCESS readonly
#    endif
// A filter pass's input radiance (ZEN_LUMEN_PROBE_RADIANCE_WORDS per probe texel), which the composite writes. The
// irradiance pass reads the last filter pass's output through it.
layout(std430, set = 1, binding = 164) LUMEN_RADIANCE_ACCESS buffer LumenProbeRadiance
{
    uint lumenRadiance[];
};
#endif
#if defined(LUMEN_RADIANCE_WRITE) || defined(LUMEN_HIT_DISTANCE_READ)
// Each texel's nearest hit: -1 where no ray landed. The filter passes keep the composite's hit distances.
layout(std430, set = 1, binding = 166) LUMEN_RADIANCE_ACCESS buffer LumenProbeHitDistance
{
    float lumenHitDistance[];
};
#endif
#if defined(LUMEN_IRRADIANCE_WRITE) || defined(LUMEN_IRRADIANCE_READ)
#    ifdef LUMEN_IRRADIANCE_WRITE
#        define LUMEN_IRRADIANCE_ACCESS writeonly
#    else
#        define LUMEN_IRRADIANCE_ACCESS readonly
#    endif
// Per probe, the SH3 of its filtered radiance (Lumen's ScreenProbeRadianceSHAmbient and SHDirectional):
// ZEN_LUMEN_PROBE_SH_WORDS coefficients, channel-major over sky RGB, bounce RGB and the escape fraction. Each
// coefficient is the mean over the 64 texels of basis times value, as in ScreenProbeConvertToIrradianceCS.
layout(std430, set = 1, binding = 169) LUMEN_IRRADIANCE_ACCESS buffer LumenProbeIrradiance
{
    float lumenIrradiance[];
};
#endif
#ifdef LUMEN_FILTER_WRITE
// A filter pass's output radiance, in the layout of its input.
layout(std430, set = 1, binding = 167) writeonly buffer LumenProbeFilteredRadiance
{
    uint lumenFilteredRadiance[];
};
#endif
#if defined(LUMEN_DISOCCLUSION_WRITE) || defined(LUMEN_DISOCCLUSION_READ)
#    ifdef LUMEN_DISOCCLUSION_WRITE
#        define LUMEN_DISOCCLUSION_ACCESS writeonly
#    else
#        define LUMEN_DISOCCLUSION_ACCESS readonly
#    endif
// Per probe: 1 where at least 40% of the pixels its BRDF PDF counts have a pixel history of fewer than 4 frames
// (Lumen's ScreenProbeDisocclusion, lumen_probe_generate_rays.glsl), which relaxes the filter's angle test.
layout(std430, set = 1, binding = 168) LUMEN_DISOCCLUSION_ACCESS buffer LumenProbeDisocclusion
{
    uint lumenDisocclusion[];
};
#endif
#if defined(LUMEN_RAYS_WRITE) || defined(LUMEN_RAYS_READ)
#    ifdef LUMEN_RAYS_WRITE
#        define LUMEN_RAYS_ACCESS writeonly
#    else
#        define LUMEN_RAYS_ACCESS readonly
#    endif
// This frame's rays: one 16-bit ray info per ray (LumenPackRayInfo), two per word, ZEN_LUMEN_PROBE_RAY_WORDS per probe.
layout(std430, set = 1, binding = 165) LUMEN_RAYS_ACCESS buffer LumenProbeRays
{
    uint lumenRays[];
};
#endif
// A ray's distance when it hits nothing (Lumen's GetProbeMaxHitDistance).
const float kLumenMaxHitDistance = 65504.0;
// The frames the ray directions cycle through (r.Lumen.ScreenProbeGather.Temporal.MaxRayDirections).
const uint kLumenRayDirectionFrames = 8u;
uint       LumenProbeTexelAddress(uint index, uint texel)
{
    return index * ZEN_LUMEN_PROBE_RAYS + texel;
}
// Lumen's EquiAreaSphericalMapping (MonteCarlo.ush): the probe octahedron's coordinates to a direction, equal areas
// to equal solid angles.
vec3 LumenEquiAreaDirection(vec2 uv)
{
    uv        = 2.0 * uv - 1.0;
    float d   = 1.0 - (abs(uv.x) + abs(uv.y));
    float r   = 1.0 - abs(d);
    float phi = r == 0.0 ? 0.0 : (HYBRID_PI / 4.0) * ((abs(uv.y) - abs(uv.x)) / r + 1.0);
    float f   = r * sqrt(2.0 - r * r);
    return vec3(f * sign(uv.x) * abs(cos(phi)), f * sign(uv.y) * abs(sin(phi)), sign(d) * (1.0 - r * r));
}
// The uniform tile a probe's pixel lies in (Lumen's GetScreenTileCoord).
uvec2 LumenProbeTile(uvec2 pixel)
{
    return uvec2(max(ivec2(pixel) - ivec2(LumenProbeJitter()), ivec2(0))) / screenProbe.spacing;
}
// Lumen's GetProbeTexelCenter: this frame's offset of a tile's ray directions inside their octahedral texels. Lumen
// reads its blue-noise table; this is the Hammersley alternative it ships (JITTER_RAY_DIRECTION without BLUE_NOISE_LUT).
vec2 LumenProbeTexelCenter(uvec2 tile)
{
    return LumenHammersley16(screenProbe.placement % kLumenRayDirectionFrames, kLumenRayDirectionFrames,
                             LumenRand3DPCG16(ivec3(tile, int(screenProbe.layoutInfo.w))).xy);
}
// Lumen's PackRayInfo: a ray's texel on the octahedron of its level (ZEN_LUMEN_PROBE_REFINED_OCTAHEDRON >> level).
uint LumenPackRayInfo(uvec2 texel, uint level)
{
    return (texel.x & 0x3fu) | ((texel.y & 0x3fu) << 6u) | ((level & 0xfu) << 12u);
}
void LumenUnpackRayInfo(uint info, out uvec2 texel, out uint level)
{
    texel = uvec2(info & 0x3fu, (info >> 6u) & 0x3fu);
    level = (info >> 12u) & 0xfu;
}
// Lumen's SHBasisFunction3 (SHCommon.ush): the nine three-band SH basis values of a direction, with Lumen's signs.
void LumenSHBasis3(vec3 direction, out float basis[9])
{
    basis[0] = .282095;
    basis[1] = -.488603 * direction.y;
    basis[2] = .488603 * direction.z;
    basis[3] = -.488603 * direction.x;
    basis[4] = 1.092548 * direction.x * direction.y;
    basis[5] = -1.092548 * direction.y * direction.z;
    basis[6] = .315392 * (3.0 * direction.z * direction.z - 1.0);
    basis[7] = -1.092548 * direction.x * direction.z;
    basis[8] = .546274 * (direction.x * direction.x - direction.y * direction.y);
}
// Lumen's CalcDiffuseTransferSH3 band factors for the clamped cosine (exponent 1).
float LumenCosineBand(uint coefficient)
{
    return coefficient == 0u ? HYBRID_PI : coefficient < 4u ? 2.0 * HYBRID_PI / 3.0 : HYBRID_PI / 4.0;
}
#endif
