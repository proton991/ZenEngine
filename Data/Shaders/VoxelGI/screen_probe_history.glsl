#define DENOISE_GUIDE_ONLY
#include "gi_denoise_common.glsl"
#include "gi_common.glsl"
#include "screen_probe.glsl"
#ifdef SCREEN_PROBE_HISTORY_SOURCES
// The environment's compact sources are exact per pixel (screen_probe_sources.comp), and the gather adds
// them to the sky. Resampling them with the history would blur their hard shadow edges during motion,
// and the edge would widen the clamp's neighbourhood variance enough to keep the blur. The history
// keeps only the probes' residual sky; screen_probe_sky_sources.comp adds the current sources again.
#    define SCREEN_PROBE_DIFFUSE_ONLY
#    include "screen_probe_source_gather.glsl"
#endif

layout(std140, set = 1, binding = 133) uniform uScreenProbeHistory
{
    mat4 previousInverseViewProjection;
    vec4 previousWorldOrigin;
}
pixelHistory;
layout(set = 1, binding = 134) uniform sampler2D inputSky;
layout(set = 1, binding = 135) uniform sampler2D inputBounce;
layout(set = 1, binding = 136) uniform sampler2D previousSky;
layout(set = 1, binding = 137) uniform sampler2D previousBounce;
layout(set = 1, binding = 138, rgba16f) writeonly uniform image2D outputSky;
layout(set = 1, binding = 139, rgba16f) writeonly uniform image2D outputBounce;
// Rough reflections from the probes: radiance and escape weight; a negative weight marks a receiver for a reflection
// ray after this pass. Jittered probes keep no reflection history of their own, so their rough reflections share this
// history, as Lumen's screen-probe temporal filter keeps RoughSpecularIndirectHistory beside the diffuse one.
layout(set = 1, binding = 143) uniform sampler2D inputSpecular;
layout(set = 1, binding = 144) uniform sampler2D previousSpecular;
layout(set = 1, binding = 145, rgba16f) writeonly uniform image2D outputSpecular;
// The second, ten-frame stage over the first one's output. With stateless probes the two stages are the probes'
// former 32-frame window followed by this history's ten frames, the same temporal response moved to the screen.
// Otherwise it copies the first stage.
layout(set = 1, binding = 146) uniform sampler2D previousSmoothedSky;
layout(set = 1, binding = 147) uniform sampler2D previousSmoothedBounce;
layout(set = 1, binding = 148) uniform sampler2D previousSmoothedSpecular;
layout(set = 1, binding = 160, rgba16f) writeonly uniform image2D outputSmoothedSky;
layout(set = 1, binding = 161, rgba16f) writeonly uniform image2D outputSmoothedBounce;
layout(set = 1, binding = 162, rgba16f) writeonly uniform image2D outputSmoothedSpecular;
// Sky, bounce and reflection of the first stage, then of the second.
const uint kHistorySignals = 6u;
layout(std430, set = 1, binding = 87) readonly buffer FilteredScreenProbeLighting
{
    vec4 filteredProbeLighting[];
};
struct PackedProbeHistoryGuide
{
    uint depth;
    uint normals;
    uint identity;
};
layout(std430, set = 1, binding = 140) readonly buffer PreviousScreenProbeHistoryGuide
{
    PackedProbeHistoryGuide previousGuides[];
};
layout(std430, set = 1, binding = 141) writeonly buffer ScreenProbeHistoryGuide
{
    PackedProbeHistoryGuide outputGuides[];
};

layout(local_size_x = ZEN_SCREEN_PROBE_SPACING, local_size_y = ZEN_SCREEN_PROBE_SPACING) in;
// Lumen's screen-space temporal filter keeps at most ten frames (MaxFramesAccumulated), whatever changed.
const float kPixelHistoryLimit = 10.0;
// Stateless probes leave this history the only temporal average. It then keeps the probes' constant window
// (kProbeHistoryFrames), so a still view averages as many frames as anchored probes did.
float PixelHistoryLimit()
{
    return ProbeStateless() ? kProbeHistoryFrames : kPixelHistoryLimit;
}
const int   kTileWidth         = int(ZEN_SCREEN_PROBE_SPACING);
const int   kVarianceRadius    = 2;
const int   kNeighborhoodWidth = kTileWidth + 2 * kVarianceRadius;
const int   kHistoryLanes      = kTileWidth * kTileWidth;
shared vec3 gatherLuminance[kNeighborhoodWidth * kNeighborhoodWidth];
shared vec3 gatherRows[kTileWidth * kNeighborhoodWidth];
shared vec3 gatherSquares[kTileWidth * kNeighborhoodWidth];
shared uint needsVariance;

struct HistoryProbe
{
    vec3 position;
    uint identity;
    vec3 normal;
    vec2 noise;
};
shared HistoryProbe historyProbes[18];

// The gathered sky at p without the diffuse light of the per-pixel sources, when the gather lights them.
vec3 PixelResidualSky(ivec2 p)
{
    vec3 sky = texelFetch(inputSky, p, 0).rgb;
#ifdef SCREEN_PROBE_HISTORY_SOURCES
    vec3 sources = vec3(0), unused;
    GatherProbeSources(p, sources, unused);
    sky = max(sky - sources, vec3(0));
#endif
    return sky;
}

uint PixelHistoryAddress(ivec2 p, ivec2 extent)
{
    return uint(p.y * extent.x + p.x);
}

bool PixelHistoryInView(ivec2 p, ivec2 extent)
{
    return all(greaterThanEqual(p, ivec2(0))) && all(lessThan(p, extent));
}

void LoadHistoryProbe(uint lane)
{
    ivec2        coordinate = ivec2(gl_WorkGroupID.xy) + ivec2(int(lane % 9u % 3u), int(lane % 9u / 3u)) - 1;
    HistoryProbe value      = HistoryProbe(vec3(0), 0u, vec3(0), vec2(0));
    if (PixelHistoryInView(coordinate, ivec2(screenProbe.grid.xy)))
    {
        uint        base     = uint(coordinate.y) * screenProbe.grid.x + uint(coordinate.x);
        bool        adaptive = lane >= 9u;
        uint        index    = adaptive ? screenProbe.grid.z + base / screenProbe.adaptiveTiles : base;
        ScreenProbe probe    = probes[index];
        if (probe.position.w != 0.0 && (!adaptive || all(equal(ivec2(probe.source.yz / screenProbe.spacing), coordinate))))
        {
            vec4 stats     = filteredProbeLighting[ProbeGatherStatisticsAddress(index)];
            value.position = probe.position.xyz;
            value.identity = probe.source.w;
            value.normal   = probe.normal.xyz;
            value.noise    = max(stats.xy, vec2(0));
        }
    }
    historyProbes[lane] = value;
}

bool PixelHistoryProbeMatches(HistoryProbe probe, GIDenoiseGuide guide, float planeLimit)
{
    vec3 delta = probe.position - guide.position;
    return probe.identity == guide.identity && dot(probe.normal, guide.geometric) >= .9
        && max(abs(dot(delta, probe.normal)), abs(dot(delta, guide.geometric))) <= planeLimit;
}

// The gathered noise of the compatible probes around a pixel, for the neighbourhood clamp.
vec2 PixelHistoryNoise(GIDenoiseGuide guide, ivec2 local)
{
    vec2  coordinate = (vec2(local) + .5) / float(kTileWidth) + .5;
    ivec2 base       = ivec2(coordinate);
    vec2  fraction   = fract(coordinate);
    float planeLimit = DenoisePlaneLimit(guide.position);
    float weight     = 0.0;
    vec2  noise      = vec2(0);
    for (int tap = 0; tap < 4; ++tap)
    {
        ivec2        offset     = ivec2(tap & 1, tap >> 1);
        ivec2        tile       = base + offset;
        int          index      = tile.y * 3 + tile.x;
        HistoryProbe probe      = historyProbes[index];
        bool         compatible = PixelHistoryProbeMatches(probe, guide, planeLimit);
        if (!compatible)
        {
            probe      = historyProbes[index + 9];
            compatible = PixelHistoryProbeMatches(probe, guide, planeLimit);
        }
        if (compatible)
        {
            vec2  axes  = mix(1.0 - fraction, fraction, vec2(offset));
            float w     = axes.x * axes.y;
            noise      += w * probe.noise;
            weight     += w;
        }
    }
    noise   /= max(weight, 1e-20);
    noise.y *= gi.volume.w * gi.volume.w;
    return noise;
}

// The previous pixel shows the same surface: identity, then position and normals from its stored depth.
bool PixelHistoryTapValid(ivec2 p, ivec2 extent, GIDenoiseGuide guide)
{
    bool valid = false;
    if (PixelHistoryInView(p, extent))
    {
        PackedProbeHistoryGuide old = previousGuides[PixelHistoryAddress(p, extent)];
        if (old.identity == guide.identity)
        {
            vec4           normals  = unpackUnorm4x8(old.normals);
            vec3           position = ReconstructGBufferPosition(vec2(p) + .5, extent, uintBitsToFloat(old.depth),
                                                                 pixelHistory.previousInverseViewProjection)
                                    + pixelHistory.previousWorldOrigin.xyz;
            GIDenoiseGuide oldGuide =
                GIDenoiseGuide(position, DecodeGBufferNormal(normals.xy), DecodeGBufferNormal(normals.zw), old.identity, 0.0);
            valid = DenoiseHistoryRejection(guide, oldGuide, false) == 0.0;
        }
    }
    return valid;
}

// Catmull-Rom over the 4 x 4 footprint without its corners, as CubicHistory in the pixel denoiser.
// Bilinear resampling every frame would soften normal-map detail cumulatively during motion.
vec4 PixelHistoryCubic(sampler2D history, ivec2 base, vec2 fraction)
{
    vec4  wx = CatmullRomWeights(fraction.x), wy = CatmullRomWeights(fraction.y);
    vec4  value  = vec4(0);
    float weight = 0.0;
    for (int y = -1; y <= 2; ++y)
    {
        for (int x = -1; x <= 2; ++x)
        {
            if ((x != -1 && x != 2) || (y != -1 && y != 2))
            {
                float w  = wx[x + 1] * wy[y + 1];
                value   += w * texelFetch(history, base + ivec2(x, y), 0);
                weight  += w;
            }
        }
    }
    return max(value / max(weight, 1e-20), vec4(0));
}

// One previous history signal (kHistorySignals order) at a pixel, and its Catmull-Rom resample.
vec4 PreviousSignal(uint signal, ivec2 p)
{
    vec4 value = signal == 0u ? texelFetch(previousSky, p, 0)
               : signal == 1u ? texelFetch(previousBounce, p, 0)
               : signal == 2u ? texelFetch(previousSpecular, p, 0)
               : signal == 3u ? texelFetch(previousSmoothedSky, p, 0)
               : signal == 4u ? texelFetch(previousSmoothedBounce, p, 0)
                              : texelFetch(previousSmoothedSpecular, p, 0);
    return value;
}
vec4 PreviousSignalCubic(uint signal, ivec2 base, vec2 fraction)
{
    vec4 value = signal == 0u ? PixelHistoryCubic(previousSky, base, fraction)
               : signal == 1u ? PixelHistoryCubic(previousBounce, base, fraction)
               : signal == 2u ? PixelHistoryCubic(previousSpecular, base, fraction)
               : signal == 3u ? PixelHistoryCubic(previousSmoothedSky, base, fraction)
               : signal == 4u ? PixelHistoryCubic(previousSmoothedBounce, base, fraction)
                              : PixelHistoryCubic(previousSmoothedSpecular, base, fraction);
    return value;
}

// The eight outer taps of the cubic footprint also show the same surface.
bool PixelHistoryCubicValid(ivec2 base, ivec2 extent, GIDenoiseGuide guide)
{
    const ivec2 outer[8] =
        ivec2[8](ivec2(-1, 0), ivec2(-1, 1), ivec2(2, 0), ivec2(2, 1), ivec2(0, -1), ivec2(1, -1), ivec2(0, 2), ivec2(1, 2));
    bool valid = true;
    for (int tap = 0; tap < 8 && valid; ++tap)
    {
        valid = PixelHistoryTapValid(base + outer[tap], extent, guide);
    }
    return valid;
}

void LoadPixelHistory(ivec2                   pixel,
                      ivec2                   extent,
                      GIDenoiseGuide          guide,
                      PackedProbeHistoryGuide currentGuide,
                      out vec4                history[kHistorySignals])
{
    for (uint signal = 0u; signal < kHistorySignals; ++signal)
    {
        history[signal] = vec4(0);
    }
    bool stationary    = hybrid.resolution.w != 0u;
    vec4 clip          = hybrid.previousProjectionView * vec4(guide.position, 1);
    vec2 previousPixel = stationary ? vec2(pixel) : (clip.xy / max(clip.w, 1e-20) * .5 + .5) * vec2(extent) - .5;
    if (!stationary)
    {
        // A moving object's previous clip position does not follow camera-only reprojection,
        // even if it slid in its own plane and the world-space guide still matches.
        vec2 motion = texelFetch(receiverMotion, pixel, 0).xy * .5 * vec2(extent);
        if (clip.w <= 0.0 || any(greaterThan(abs(previousPixel - vec2(pixel) - motion), vec2(1.0)))
            || any(lessThanEqual(previousPixel, vec2(-1))) || any(greaterThanEqual(previousPixel, vec2(extent))))
        {
            return;
        }
    }
    ivec2 base     = ivec2(floor(previousPixel));
    vec2  fraction = fract(previousPixel);
    float support  = 0.0;
    bool  complete = !stationary;
    for (int tap = 0; tap < (stationary ? 1 : 4); ++tap)
    {
        ivec2 offset = ivec2(tap & 1, tap >> 1);
        ivec2 p      = base + offset;
        vec2  axes   = mix(1.0 - fraction, fraction, vec2(offset));
        float weight = axes.x * axes.y;
        bool  valid  = false;
        if (stationary && PixelHistoryInView(p, extent))
        {
            PackedProbeHistoryGuide old = previousGuides[PixelHistoryAddress(p, extent)];
            valid = old.identity == guide.identity && old.depth == currentGuide.depth && old.normals == currentGuide.normals;
        }
        // The cubic footprint covers the zero-weight taps too, so every core tap is tested while moving.
        if (!valid && (weight > 0.0 || !stationary))
        {
            valid = PixelHistoryTapValid(p, extent, guide);
        }
        complete = complete && valid;
        if (valid && weight > 0.0)
        {
            for (uint signal = 0u; signal < kHistorySignals; ++signal)
            {
                history[signal] += weight * PreviousSignal(signal, p);
            }
            support += weight;
        }
    }
    bool cubic = complete && PixelHistoryCubicValid(base, extent, guide);
    for (uint signal = 0u; signal < kHistorySignals; ++signal)
    {
        history[signal] = cubic          ? PreviousSignalCubic(signal, base, fraction)
                        : support >= .25 ? history[signal] / support
                                         : vec4(0);
    }
}

void LoadGatherLuminance(ivec2 extent, ivec2 local, vec3 current)
{
    ivec2 origin = ivec2(gl_WorkGroupID.xy) * kTileWidth;
    gatherLuminance[(local.y + kVarianceRadius) * kNeighborhoodWidth + local.x + kVarianceRadius] = current;
    for (int i = int(gl_LocalInvocationIndex); i < kNeighborhoodWidth * kNeighborhoodWidth; i += kHistoryLanes)
    {
        ivec2 offset = ivec2(i % kNeighborhoodWidth, i / kNeighborhoodWidth) - kVarianceRadius;
        if (!PixelHistoryInView(offset, ivec2(kTileWidth)))
        {
            ivec2 p            = clamp(origin + offset, ivec2(0), extent - 1);
            gatherLuminance[i] = vec3(HybridLuminance(PixelResidualSky(p)), HybridLuminance(texelFetch(inputBounce, p, 0).rgb),
                                      HybridLuminance(texelFetch(inputSpecular, p, 0).rgb));
        }
    }
    barrier();
    for (int i = int(gl_LocalInvocationIndex); i < kTileWidth * kNeighborhoodWidth; i += kHistoryLanes)
    {
        int  start = i / kTileWidth * kNeighborhoodWidth + i % kTileWidth;
        vec3 first = vec3(0), second = vec3(0);
        for (int x = 0; x <= 2 * kVarianceRadius; ++x)
        {
            vec3 luminance  = gatherLuminance[start + x];
            first          += luminance;
            second         += luminance * luminance;
        }
        gatherRows[i]    = first;
        gatherSquares[i] = second;
    }
    barrier();
}

vec3 GatherVariance(ivec2 local)
{
    vec3 first = vec3(0), second = vec3(0);
    for (int y = 0; y <= 2 * kVarianceRadius; ++y)
    {
        first  += gatherRows[(local.y + y) * kTileWidth + local.x];
        second += gatherSquares[(local.y + y) * kTileWidth + local.x];
    }
    first  /= 25.0;
    second /= 25.0;
    return max(second - first * first, vec3(0));
}

// A rough reflection follows the view direction to its surface point. A rotation keeps that direction; a moving eye
// turns it by the parallax angle each frame. As in NRD's specular accumulation, the history may span a twentieth of
// the reflected GGX lobe (half-width about 2 alpha); a longer span trailed the reflection while walking. The eye is
// the real one (sceneUbo.viewPosition), not the near-plane centre in hybrid.worldOrigin, so a pure rotation keeps
// the whole history.
const float kSpecularLobeShare = .05;
// A moving eye also changes stateless probes' diffuse estimate at a surface, whose filter and gather footprints are
// in pixels: as the eye approaches, they cover less of the surface. Like the reflection's parallax cap, the first
// stage then keeps only the frames in which the eye moved this share of the distance to the surface. A rotation
// or a still camera keeps the whole window.
const float kTranslationShare = .1;
float       DiffuseHistoryCap(vec3 position)
{
    float frames = PixelHistoryLimit();
    if (ProbeStateless() && sceneUbo.viewPosition.w >= .5)
    {
        float moved    = length(sceneUbo.viewPosition.xyz - hybrid.previousViewPosition.xyz);
        float distance = length(position - sceneUbo.viewPosition.xyz);
        frames         = clamp(kTranslationShare * distance / max(moved, 1e-6), 1.0, PixelHistoryLimit());
    }
    return frames;
}
float SpecularHistoryCap(vec3 position, float roughness)
{
    float frames = PixelHistoryLimit();
    if (sceneUbo.viewPosition.w >= .5)
    {
        vec3  current  = normalize(position - sceneUbo.viewPosition.xyz);
        vec3  previous = normalize(position - hybrid.previousViewPosition.xyz);
        float parallax = length(current - previous);
        frames = clamp(kSpecularLobeShare * 2.0 * roughness * roughness / max(parallax, 1e-6), 1.0, PixelHistoryLimit());
    }
    return frames;
}

vec3 ClampPixelHistory(vec3 history, vec3 current, float difference, float tolerance)
{
    float excess   = max(difference - tolerance, 0.0);
    float pullback = excess / max(difference, 1e-20);
    return mix(history, current, pullback * pullback);
}

void main()
{
    ivec2                   pixel    = ivec2(gl_GlobalInvocationID.xy);
    ivec2                   extent   = imageSize(outputSky);
    bool                    inView   = PixelHistoryInView(pixel, extent);
    ivec2                   p        = min(pixel, extent - 1);
    vec3                    sky      = PixelResidualSky(p);
    vec3                    bounce   = texelFetch(inputBounce, p, 0).rgb;
    vec4                    specular = texelFetch(inputSpecular, p, 0);
    vec2                    age      = vec2(0);
    PackedProbeHistoryGuide packed   = PackedProbeHistoryGuide(0u, 0u, 0u);
    vec4                    oldSky = vec4(0), oldBounce = vec4(0), oldSpecular = vec4(0);
    vec4                    old[kHistorySignals];
    for (uint signal = 0u; signal < kHistorySignals; ++signal)
    {
        old[signal] = vec4(0);
    }
    vec3 current        = vec3(HybridLuminance(sky), HybridLuminance(bounce), HybridLuminance(specular.rgb));
    vec3 difference     = vec3(0);
    vec2 noise          = vec2(0);
    vec3 floorTolerance = .2 * max(current, vec3(.005));
    // The share of the reflection that blends with its history (rough receivers of jittered probes), and the frames
    // its parallax allows.
    float specularHistory = 0.0, specularCap = 1.0;
    bool  historyValid = hybrid.sampling.w != 0u;
    if (historyValid)
    {
        uint lane = gl_LocalInvocationIndex;
        if (lane == 0u)
        {
            needsVariance = 0u;
        }
        if (lane < 18u)
        {
            LoadHistoryProbe(lane);
        }
        barrier();
    }
    if (inView)
    {
        float depth   = texelFetch(receiverDepth, p, 0).r;
        uvec2 surface = texelFetch(receiverSurface, p, 0).rg;
        if (depth < 1.0 && surface.y != 0u)
        {
            vec2 normal    = texelFetch(receiverNormal, p, 0).rg;
            vec2 geometric = unpackUnorm2x16(surface.x);
            packed         = PackedProbeHistoryGuide(floatBitsToUint(depth), packUnorm4x8(vec4(normal, geometric)), surface.y);
            age            = vec2(1);
            if (historyValid)
            {
                vec3           position = ReconstructGBufferPosition(vec2(p) + .5, extent, depth, hybrid.inverseViewProjection)
                                        + hybrid.worldOrigin.xyz;
                GIDenoiseGuide guide =
                    GIDenoiseGuide(position, DecodeGBufferNormal(normal), DecodeGBufferNormal(geometric), surface.y, 0.0);
                LoadPixelHistory(p, extent, guide, packed, old);
                oldSky      = old[0];
                oldBounce   = old[1];
                oldSpecular = old[2];
                // Probe reflections fade in above the glossy limit; below it traced reflections keep their own history.
                float limit     = ZEN_GLOSSY_ROUGHNESS_LIMIT;
                float roughness = texelFetch(receiverRoughness, p, 0).g;
                specularHistory = ProbeStateless() && specular.a >= 0.0 && oldSpecular.a >= 0.0
                                    ? smoothstep(limit - .05, limit, roughness)
                                    : 0.0;
                specularCap     = min(SpecularHistoryCap(position, roughness), DiffuseHistoryCap(position));
                if (oldSky.w > 0.0 || oldBounce.w > 0.0)
                {
                    noise = PixelHistoryNoise(guide, ivec2(gl_LocalInvocationID.xy));
                    age   = clamp(vec2(oldSky.w, oldBounce.w) + 1.0, vec2(1), vec2(DiffuseHistoryCap(position)));
                    difference =
                        abs(vec3(HybridLuminance(oldSky.rgb), HybridLuminance(oldBounce.rgb), HybridLuminance(oldSpecular.rgb))
                            - current);
                    if (any(bvec3(age.x > 1.0 && difference.x > max(3.0 * sqrt(noise.x), floorTolerance.x),
                                  age.y > 1.0 && difference.y > max(3.0 * sqrt(noise.y), floorTolerance.y),
                                  specularHistory > 0.0 && age.y > 1.0 && difference.z > floorTolerance.z)))
                    {
                        atomicOr(needsVariance, 1u);
                    }
                }
            }
        }
    }
    if (historyValid)
    {
        barrier();
        ivec2 local = ivec2(gl_LocalInvocationID.xy);
        // Stateless probes make this history their only temporal average, as Lumen's screen-probe temporal filter is:
        // a history that passed reprojection is not clamped (Lumen clamps only while traced lighting moves), so light
        // changes fade through the window as they did through the probes' own. Clamping toward a one-frame estimate
        // cut the average short wherever the frame was noisy.
        if (needsVariance != 0u && !ProbeStateless())
        {
            LoadGatherLuminance(extent, local, current);
            if (inView)
            {
                vec3 tolerance  = max(3.0 * sqrt(vec3(noise, 0.0) + GatherVariance(local)), floorTolerance);
                oldSky.rgb      = ClampPixelHistory(oldSky.rgb, sky, difference.x, tolerance.x);
                oldBounce.rgb   = ClampPixelHistory(oldBounce.rgb, bounce, difference.y, tolerance.y);
                oldSpecular.rgb = ClampPixelHistory(oldSpecular.rgb, specular.rgb, difference.z, tolerance.z);
            }
        }
    }
    if (inView)
    {
        vec4 first[3] =
            vec4[3](vec4(mix(oldSky.rgb, sky, 1.0 / max(age.x, 1.0)), age.x),
                    vec4(mix(oldBounce.rgb, bounce, 1.0 / max(age.y, 1.0)), age.y),
                    mix(specular, mix(oldSpecular, specular, 1.0 / max(min(age.y, specularCap), 1.0)), specularHistory));
        imageStore(outputSky, p, first[0]);
        imageStore(outputBounce, p, first[1]);
        imageStore(outputSpecular, p, first[2]);
        // The second stage follows the first wherever the first restarted; its ten frames cap the reflection's
        // parallax limit as well.
        // A non-receiver keeps age zero in both stages.
        vec2  smoothedAge = ProbeStateless()
                              ? clamp(vec2(old[3].w, old[4].w) + 1.0, vec2(1), max(min(age, vec2(kPixelHistoryLimit)), vec2(1)))
                                    * step(vec2(.5), age)
                              : vec2(1);
        float specularAge = max(min(smoothedAge.y, specularCap), 1.0);
        imageStore(
            outputSmoothedSky, p,
            vec4(mix(old[3].rgb, first[0].rgb, 1.0 / max(smoothedAge.x, 1.0)), ProbeStateless() ? smoothedAge.x : first[0].w));
        imageStore(
            outputSmoothedBounce, p,
            vec4(mix(old[4].rgb, first[1].rgb, 1.0 / max(smoothedAge.y, 1.0)), ProbeStateless() ? smoothedAge.y : first[1].w));
        imageStore(outputSmoothedSpecular, p, mix(first[2], mix(old[5], first[2], 1.0 / specularAge), specularHistory));
        outputGuides[PixelHistoryAddress(p, extent)] = packed;
    }
}
