// Lumen's ScreenProbeTemporalReprojectionCS (Doc/HybridGI/LumenProbeModePlan.md section 9), one invocation per pixel in
// 8 x 8 groups: the gathered diffuse sky, bounce and rough specular blend with last frame's history through the 2 x 2
// taps of lumen_probe_reprojection.glsl.
// - alpha = 1 / (1 + n) with n the accumulated frames, at most 10, and 1 / (1 + 4n) where this frame's gather found no
//   probe support (its bounce age -1).
// - No neighbourhood clamp: Lumen clamps only in fast-update mode with FastUpdateModeUseNeighborhoodClamp, off by default.
// - Fast-update mode keeps Lumen's rule, driven by the share of moving hits (LumenLightingMoving), zero for now.
// - Rough specular blends with its history only above the glossy reflections' band, which keep their own history; a
//   receiver marked for the uncovered trace (alpha -1) neither blends nor serves as history.
// With per-pixel environment sources the history keeps the gather without them, as the anchored history keeps the
// residual sky, and this frame's sources return afterwards: their hard shadow edges are never resampled.
// Room is left for L6's short-range AO, which joins this pass with its own neighbourhood clamp.
#define LUMEN_ADAPTIVE_UNUSED
#include "lumen_probe.glsl"
#include "gi_common.glsl"
#include "lumen_probe_reprojection.glsl"
#ifdef SCREEN_PROBE_GATHER_SOURCES
#    include "screen_probe_source_gather.glsl"
#    ifndef SCREEN_PROBE_DIFFUSE_ONLY
// The share of the sources' specular in the gathered specular depends on the glossy reflection's coverage.
#        define GLOSSY_FILTER_READ
#        include "glossy_reflection.glsl"
#        include "lumen_probe_glossy.glsl"
#    endif
#endif
// This frame's gather and last frame's history.
layout(set = 1, binding = 170) uniform sampler2D lumenInputSky;
layout(set = 1, binding = 171) uniform sampler2D lumenInputBounce;
layout(set = 1, binding = 173) uniform sampler2D lumenPreviousSky;
layout(set = 1, binding = 174) uniform sampler2D lumenPreviousBounce;
// This frame's history. With sources its sky is the residual sky, and lumenFinalSky holds the lit one.
layout(set = 1, binding = 176, rgba16f) writeonly uniform image2D lumenHistorySky;
layout(set = 1, binding = 177, rgba16f) writeonly uniform image2D lumenHistoryBounce;
#ifdef SCREEN_PROBE_GATHER_SOURCES
layout(set = 1, binding = 179, rgba16f) writeonly uniform image2D lumenFinalSky;
#endif
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
layout(set = 1, binding = 172) uniform sampler2D lumenInputSpecular;
layout(set = 1, binding = 175) uniform sampler2D lumenPreviousSpecular;
layout(set = 1, binding = 178, rgba16f) writeonly uniform image2D lumenHistorySpecular;
// This frame's specular image, which the uncovered-receiver trace completes after this pass. The history keeps the
// uncovered receivers' marks.
layout(set = 1, binding = 180, rgba16f) writeonly uniform image2D lumenFinalSpecular;
#endif
layout(std430, set = 1, binding = 182) writeonly buffer LumenPixelHistoryState
{
    LumenPixelHistory pixelHistory[];
};
layout(local_size_x = 8, local_size_y = 8) in;
// r.Lumen.ScreenProbeGather.Temporal.FractionOfLightingMovingForFastUpdateMode (0.1) and MaxFastUpdateModeAmount.
const float kLumenFastUpdateInvFraction = 10.0;
const float kLumenMaxFastUpdate         = .9;
// Lumen's LightIsMoving: the picked probe's share of hits on moving geometry, from the hits' velocity. Our hits carry
// no velocity yet, so fast-update mode stays off; the hook keeps its rule in place.
float LumenLightingMoving(ivec2 pixel)
{
    return 0.0;
}
// Lumen's WeightedAverage of a history image over the valid taps.
vec4 LumenHistoryRead(sampler2D history, LumenReprojection reprojection)
{
    vec4 value = vec4(0);
    for (uint tap = 0u; tap < 4u; ++tap)
    {
        value += reprojection.weights[tap] * texelFetch(history, LumenHistoryTap(reprojection, tap), 0);
    }
    return value / max(dot(reprojection.weights, vec4(1)), 1e-5);
}
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
// The specular history over the valid taps that hold a probe or glossy estimate; weight is zero where none does.
vec4 LumenSpecularHistory(LumenReprojection reprojection, out float weight)
{
    vec4 value = vec4(0);
    weight     = 0.0;
    for (uint tap = 0u; tap < 4u; ++tap)
    {
        vec4  old  = texelFetch(lumenPreviousSpecular, LumenHistoryTap(reprojection, tap), 0);
        float w    = old.a >= 0.0 ? reprojection.weights[tap] : 0.0;
        value     += w * old;
        weight    += w;
    }
    return value / max(weight, 1e-5);
}
#endif
#if defined(SCREEN_PROBE_GATHER_SOURCES) && !defined(SCREEN_PROBE_DIFFUSE_ONLY)
// The share of the sources' specular in the gathered specular (lumen_probe_gather.glsl): the gather adds it to the
// probe lobe where the probe supports the receiver, and the probe lobe blends with the glossy reflection over the band
// below the glossy limit where the glossy reflection covers the receiver.
float LumenSourceSpecularShare(ivec2 pixel, bool supported)
{
    GIDenoiseGuide guide      = DenoiseGuide(pixel);
    float          probeBlend = LumenProbeBlend(guide);
    float          share      = supported && probeBlend > 0.0 ? 1.0 : 0.0;
    if (share > 0.0 && probeBlend < 1.0)
    {
        vec4  unused;
        float glossyWeight;
        LumenGlossySample(pixel, guide, unused, glossyWeight);
        share = glossyWeight > kLumenGlossyMinWeight ? probeBlend : 1.0;
    }
    return share;
}
#endif
void main()
{
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (HybridInView(pixel))
    {
        // Pixels without a receiver pass the gather through and keep no history.
        vec4              sky    = texelFetch(lumenInputSky, pixel, 0);
        vec4              bounce = texelFetch(lumenInputBounce, pixel, 0);
        vec4              outSky = sky, outBounce = bounce;
        vec3              sourceSky = vec3(0), sourceSpecular = vec3(0);
        LumenPixelHistory written = LumenPixelHistory(0u, 0u, 0u);
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
        vec4  specular    = texelFetch(lumenInputSpecular, pixel, 0);
        vec4  outSpecular = specular;
        float sourceShare = 0.0;
#endif
        if (LumenValidReceiver(pixel))
        {
            // The gather leaves a receiver without probe support at bounce age -1 (Lumen's invalid lighting).
            bool lightingValid = bounce.a >= 0.0;
#ifdef SCREEN_PROBE_GATHER_SOURCES
            GatherProbeSources(pixel, sourceSky, sourceSpecular);
            sky.rgb = max(sky.rgb - sourceSky, vec3(0));
#    ifndef SCREEN_PROBE_DIFFUSE_ONLY
            sourceShare   = LumenSourceSpecularShare(pixel, lightingValid);
            specular.rgb -= sourceShare * sourceSpecular;
#    endif
#endif
            LumenReprojection reprojection = LumenReprojectPixel(pixel);
            bool              anyHistory   = LumenAnyHistory(reprojection);
            float             fastUpdate   = clamp(LumenLightingMoving(pixel) * kLumenFastUpdateInvFraction, 0.0, 1.0);
            fastUpdate                     = clamp(min((fastUpdate - .2) / .8, kLumenMaxFastUpdate), 0.0, 1.0);
            float writtenFastUpdate        = hybrid.sampling.w != 0u ? fastUpdate : 0.0;
            // The history's fast-update amount stabilizes the current one and speeds up changes where a moving object
            // was last frame.
            fastUpdate = max(fastUpdate, min(LumenHistoryAverage(reprojection, reprojection.fastUpdate), kLumenMaxFastUpdate));
            float accumulated =
                anyHistory ? min(LumenHistoryFrames(reprojection), (1.0 - fastUpdate) * kLumenMaxFramesAccumulated) : 0.0;
            float alpha = 1.0 / (1.0 + accumulated);
            // Without this frame's lighting, rely on the history.
            if (!lightingValid && accumulated >= 1.0)
            {
                alpha = 1.0 / (1.0 + 4.0 * accumulated);
            }
            outSky = vec4(max(mix(LumenHistoryRead(lumenPreviousSky, reprojection).rgb, sky.rgb, alpha), vec3(0)), accumulated);
            outBounce = vec4(max(mix(LumenHistoryRead(lumenPreviousBounce, reprojection).rgb, bounce.rgb, alpha), vec3(0)),
                             accumulated);
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
            // The specular image keeps the escape fraction in alpha and may hold negative rgb (the environment term is
            // subtracted), so it blends as a whole and is not clamped.
            float specularWeight;
            vec4  oldSpecular = LumenSpecularHistory(reprojection, specularWeight);
            float roughness   = texelFetch(receiverRoughness, pixel, 0).g;
            float share       = specular.a >= 0.0 && specularWeight > 0.0
                                  ? smoothstep(ZEN_GLOSSY_ROUGHNESS_LIMIT - .05, ZEN_GLOSSY_ROUGHNESS_LIMIT, roughness)
                                  : 0.0;
            outSpecular       = mix(specular, mix(oldSpecular, specular, alpha), share);
#endif
            written = LumenPixelHistory(floatBitsToUint(LumenProbeSceneDepth(HybridPosition(pixel))),
                                        packUnorm2x16(texelFetch(receiverNormal, pixel, 0).rg),
                                        packHalf2x16(vec2(accumulated, writtenFastUpdate)));
        }
        imageStore(lumenHistorySky, pixel, outSky);
        imageStore(lumenHistoryBounce, pixel, outBounce);
#ifdef SCREEN_PROBE_GATHER_SOURCES
        imageStore(lumenFinalSky, pixel, vec4(outSky.rgb + sourceSky, outSky.a));
#endif
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
        imageStore(lumenHistorySpecular, pixel, outSpecular);
        imageStore(lumenFinalSpecular, pixel, vec4(outSpecular.rgb + sourceShare * sourceSpecular, outSpecular.a));
#endif
        pixelHistory[LumenPixelAddress(pixel)] = written;
    }
}
