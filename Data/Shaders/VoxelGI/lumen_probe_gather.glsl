// Lumen's ScreenProbeIntegrateCS (Doc/HybridGI/LumenProbeModePlan.md section 7), one invocation per pixel:
// - the plane-weighted bilinear weights of the 2 x 2 uniform probes around the pixel's jittered grid position, with the
//   tiles' adaptive probes and the fallback weights (CalculateUpsampleInterpolationWeights);
// - one probe picked at random by weight (StochasticInterpolation 1);
// - diffuse sky and bounce from that probe's SH3 at the shading normal, and rough specular at the off-specular
//   reflection direction (ROUGH_SPECULAR_ALONG_REFLECTION_DIRECTION).
// The outputs follow the anchored gather's conventions (screen_probe_gather.glsl), so the glossy reflections, the
// per-pixel environment sources and deferred lighting combine with them unchanged.
#define LUMEN_ADAPTIVE_READ
#define LUMEN_IRRADIANCE_READ
#include "lumen_probe.glsl"
#include "gi_common.glsl"
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
layout(set = 1, binding = 7) uniform samplerCube coneEnvironmentMap;
#    define GLOSSY_FILTER_READ
#    include "glossy_reflection.glsl"
#endif
layout(set = 1, binding = 88, rgba16f) writeonly uniform image2D probeSky;
layout(set = 1, binding = 89, rgba16f) writeonly uniform image2D probeBounce;
layout(set = 1, binding = 90, rgba16f) writeonly uniform image2D probeSpecular;
#ifdef SCREEN_PROBE_GATHER_SOURCES
#    include "screen_probe_source_gather.glsl"
#endif
layout(local_size_x = 8, local_size_y = 8) in;
// r.Lumen.ScreenProbeGather.FullResolutionJitterWidth: the lookup moves by up to this many tiles.
const float kLumenJitterWidth = 1.0;
// Lumen halves the jitter from 500 to 1000 units of depth, in centimetres (5 to 10 m).
const float kLumenJitterFadeStart = 5.0;
const float kLumenJitterFadeEnd   = 10.0;
// A jittered lookup counts only where the jittered pixel lies on the receiver's plane.
const float kLumenJitterDepthWeight = -1000000.0;
const float kLumenJitterMinWeight   = .01;
// Noise dimensions of the lookup jitter and the probe pick (HybridSample).
const uint kLumenJitterDimension = 0x6c4a7e15u;
const uint kLumenPickDimension   = 0x2b9d03c7u;
// Lumen's lookup jitter (ScreenProbeIntegrateCS): an offset of the pixel's position on the probe grid. Lumen draws it
// from its blue-noise texture (BlueNoiseVec2 at SCREEN_PROBE_JITTER_INDEX); this draws it from HybridSample, the
// engine's per-pixel Owen-scrambled Sobol rotation in Morton order with the R2 sequence over frames.
vec2 LumenLookupOffset(ivec2 pixel, vec4 plane, float depth)
{
    float metres   = depth / max(screenProbe.control.w, 1e-6);
    float fade     = clamp((metres - kLumenJitterFadeStart) / (kLumenJitterFadeEnd - kLumenJitterFadeStart), 0.0, 1.0);
    float width    = kLumenJitterWidth * mix(1.0, .5, fade);
    vec2  noise    = HybridSample(uvec2(pixel), screenProbe.placement, kLumenJitterDimension);
    vec2  offset   = (noise * 2.0 - 1.0) * float(screenProbe.spacing) * width;
    ivec2 jittered = ivec2(clamp(vec2(pixel) + offset, vec2(0), vec2(hybrid.resolution.xy - 1u)));
    bool  coplanar = false;
    if (texelFetch(receiverDepth, jittered, 0).r < 1.0)
    {
        float relative = LumenRelativePlaneDistance(plane, depth, HybridPosition(jittered));
        coplanar       = exp2(kLumenJitterDepthWeight * relative) > kLumenJitterMinWeight;
    }
    return coplanar ? offset : vec2(0);
}
// Lumen's CalculateUpsampleInterpolationWeights: the uniform corners' weights, where a corner below the minimum weight
// takes the adaptive probe of its tile with the largest weight. Each corner's probe index is returned with them.
void LumenInterpolationWeights(ivec2     pixel,
                               vec2      noiseOffset,
                               vec4      plane,
                               float     depth,
                               out uvec4 corners,
                               out vec4  weights,
                               out vec4  fallback)
{
    uvec2 tile00 = LumenUniformWeights(pixel, noiseOffset, plane, depth, weights, fallback);
    for (uint corner = 0u; corner < 4u; ++corner)
    {
        uvec2 tile      = tile00 + LumenCornerOffset(corner);
        bool  inGrid    = all(lessThan(tile, screenProbe.grid.xy));
        uint  tileIndex = inGrid ? LumenProbeTileIndex(tile) : 0u;
        corners[corner] = tileIndex;
        if (inGrid && weights[corner] < kLumenProbeMinWeight)
        {
            uint count = min(lumenAdaptive[LumenTileCountAddress(tileIndex)], ZEN_LUMEN_PROBE_ADAPTIVE_SAMPLES);
            for (uint item = 0u; item < count; ++item)
            {
                uint        index  = screenProbe.grid.z + lumenAdaptive[LumenTileProbeAddress(tileIndex, item)];
                ScreenProbe probe  = probes[index];
                vec2        weight = probe.position.w != 0.0
                                       ? LumenAdaptiveWeight(pixel, plane, depth, ivec2(probe.source.yz), probe.position.xyz)
                                       : vec2(0);
                if (weight.x > weights[corner])
                {
                    weights[corner]  = weight.x;
                    fallback[corner] = weight.y;
                    corners[corner]  = index;
                }
            }
        }
    }
}
// Lumen's StochasticInterpolation: the weights, or the fallback weights where those are too small, pick one probe at
// random. Returns whether either set supports the pixel.
bool LumenPickProbe(ivec2 pixel, out uint picked)
{
    vec4  plane = LumenReceiverPlane(pixel);
    float depth = LumenProbeSceneDepth(HybridPosition(pixel));
    uvec4 corners;
    vec4  weights, fallback;
    LumenInterpolationWeights(pixel, LumenLookupOffset(pixel, plane, depth), plane, depth, corners, weights, fallback);
    float sum = dot(weights, vec4(1));
    if (sum < kLumenProbeMinWeight)
    {
        weights = fallback;
        sum     = dot(weights, vec4(1));
    }
    // Lumen normalizes the weights first; picking from the unnormalized ones selects the same probe.
    float random = min(HybridSample(uvec2(pixel), screenProbe.placement, kLumenPickDimension).x, .99) * sum;
    picked       = random >= weights.x + weights.y + weights.z ? corners.w
                 : random >= weights.x + weights.y             ? corners.z
                 : random >= weights.x                         ? corners.y
                                                               : corners.x;
    return sum >= kLumenProbeMinWeight;
}
// Lumen's EvaluateSHIrradiance with AO 1, times 4 pi and over pi: the cosine-weighted mean of a probe's sky, bounce and
// escape fraction about a direction. This is the gathered images' convention for diffuse light.
void LumenProbeSH(uint index, vec3 direction, out vec3 sky, out vec3 bounce, out float escape)
{
    float basis[ZEN_LUMEN_PROBE_SH_COEFFICIENTS];
    LumenSHBasis3(direction, basis);
    float values[ZEN_LUMEN_PROBE_SH_CHANNELS] = float[](0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    for (uint coefficient = 0u; coefficient < ZEN_LUMEN_PROBE_SH_COEFFICIENTS; ++coefficient)
    {
        float transfer = basis[coefficient] * LumenCosineBand(coefficient);
        for (uint channel = 0u; channel < ZEN_LUMEN_PROBE_SH_CHANNELS; ++channel)
        {
            uint address     = index * ZEN_LUMEN_PROBE_SH_WORDS + channel * ZEN_LUMEN_PROBE_SH_COEFFICIENTS + coefficient;
            values[channel] += lumenIrradiance[address] * transfer;
        }
    }
    sky    = max(vec3(values[0], values[1], values[2]) * 4.0, vec3(0));
    bounce = max(vec3(values[3], values[4], values[5]) * 4.0, vec3(0));
    escape = clamp(values[6] * 4.0, 0.0, 1.0);
}
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
// The filtered glossy reflection at a pixel, read as the anchored gather reads it.
void LumenGlossySample(ivec2 pixel, GIDenoiseGuide guide, out vec4 value, out float weight)
{
    value  = vec4(0);
    weight = 0.0;
    if (GlossyReceiver(guide))
    {
        vec2  coordinate = GlossyCoordinate(vec2(pixel));
        ivec2 base       = ivec2(floor(coordinate));
        vec2  fraction   = fract(coordinate);
        for (uint tap = 0u; tap < 4u; ++tap)
        {
            ivec2          q         = clamp(base + ivec2(tap & 1u, tap >> 1u), ivec2(0), ivec2(glossy.extent.xy) - 1);
            uint           index     = GlossyIndex(q);
            GIDenoiseGuide other     = GlossyHistoryGuide(glossyCurrent[index]);
            vec2           bilinear  = mix(vec2(1) - fraction, fraction, vec2(tap & 1u, tap >> 1u));
            float          w         = bilinear.x * bilinear.y;
            w                       *= DenoiseSurfaceWeight(guide, other) * DenoiseLobeWeight(guide, other);
            value                   += glossyFiltered[index] * w;
            weight                  += w;
        }
    }
}
// Rough specular in the anchored specular image's convention: rgb plus the escape fraction in alpha. Deferred lighting
// adds the unoccluded environment at the mirror direction times alpha, so rgb keeps the traced lobe minus that term.
// Bounce light reflects only where hybrid reflections are on, as in the anchored probes' prefilter.
vec4 LumenProbeSpecular(uint index, ivec2 pixel)
{
    vec3  position = HybridPosition(pixel), normal = HybridNormal(pixel);
    vec3  view       = normalize(sceneUbo.viewPosition.w < .5 ? sceneUbo.lightInfo.yzw : sceneUbo.viewPosition.xyz - position);
    vec3  reflection = reflect(-view, normal);
    float roughness  = texelFetch(receiverRoughness, pixel, 0).g;
    // Lumen's GetOffSpecularPeakReflectionDir.
    float alpha       = roughness * roughness;
    vec3  offSpecular = normalize(mix(normal, reflection, (1.0 - alpha) * (sqrt(1.0 - alpha) + alpha)));
    vec3  sky, bounce;
    float escape;
    LumenProbeSH(index, offSpecular, sky, bounce, escape);
    vec4 reflected = vec4(sky + bounce * (hybrid.reflection.x != 0u ? gi.volume.w : 0.0), escape);
    if (gi.lighting.y != 0.0)
    {
        float lod          = roughness * float(textureQueryLevels(coneEnvironmentMap) - 1);
        vec3  environment  = textureLod(coneEnvironmentMap, EnvironmentDirection(reflection), lod).rgb;
        reflected.rgb     -= reflected.a * environment * (sceneUbo.environment.x * sceneUbo.environment.z);
    }
    return reflected;
}
#endif
void main()
{
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (HybridInView(pixel))
    {
        vec3 sky = vec3(0), bounce = vec3(0);
        bool receiver = LumenValidReceiver(pixel);
        bool valid    = false;
        uint picked   = 0u;
        if (receiver)
        {
            valid = LumenPickProbe(pixel, picked);
        }
        if (valid)
        {
            float unused;
            LumenProbeSH(picked, HybridNormal(pixel), sky, bounce, unused);
        }
#ifdef SCREEN_PROBE_GATHER_SOURCES
        vec3 sourceSpecular;
        GatherProbeSources(pixel, sky, sourceSpecular);
#endif
        // The Lumen probes keep no history: their age is zero. Negative age marks a visible receiver without support.
        imageStore(probeSky, pixel, vec4(sky, 0.0));
        imageStore(probeBounce, pixel, vec4(bounce * gi.volume.w, receiver && !valid ? -1.0 : 0.0));
#ifdef SCREEN_PROBE_DIFFUSE_ONLY
        imageStore(probeSpecular, pixel, vec4(0, 0, 0, 1));
#else
        // Below the blend band the glossy reflection replaces the probe estimate entirely.
        GIDenoiseGuide guide = DenoiseGuide(pixel);
        vec4           glossyValue;
        float          glossyWeight;
        LumenGlossySample(pixel, guide, glossyValue, glossyWeight);
        float probeBlend = smoothstep(glossy.control.z - .05, glossy.control.z, guide.roughness);
        bool  hasProbe   = valid && probeBlend > 0.0;
        bool  hasGlossy  = glossyWeight > .001;
        vec4  reflected  = vec4(0);
        if (hasProbe)
        {
            reflected = LumenProbeSpecular(picked, pixel);
#    ifdef SCREEN_PROBE_GATHER_SOURCES
            // The probe lobe misses the source tiles; the glossy path traces them itself.
            reflected.rgb += sourceSpecular;
#    endif
        }
        if (hasGlossy)
        {
            vec4 glossySample  = glossyValue / glossyWeight;
            glossySample.rgb  *= hybrid.reflection.x != 0u ? gi.volume.w : 0.0;
            reflected          = hasProbe ? mix(glossySample, reflected, probeBlend) : glossySample;
        }
        // A receiver neither path covers is marked for a reflection ray at this pixel (GlossyUncovered).
        if (!hasProbe && !hasGlossy)
        {
            reflected.a = guide.identity != 0u && hybrid.rejection.y != 0.0 ? -1.0 : 1.0;
        }
        imageStore(probeSpecular, pixel, reflected);
#endif
    }
}
