// Lumen's ScreenProbeTemporalReprojectionCS (Doc/HybridGI/LumenProbeModePlan.md section 9), one invocation per pixel in
// 8 x 8 groups: the gathered diffuse sky, bounce and rough specular blend with last frame's history through the 2 x 2
// taps of lumen_probe_reprojection.glsl.
// - alpha = 1 / (1 + n) with n the accumulated frames, at most 32 (Lumen's 10, section 10 of the plan), and
//   1 / (1 + 4n) where this frame's gather found no probe support (its bounce age -1).
// - No neighbourhood clamp: Lumen clamps only in fast-update mode with FastUpdateModeUseNeighborhoodClamp, off by default.
// - Fast-update mode keeps Lumen's rule, driven by the share of moving hits (LumenLightingMoving), zero for now.
// - The lighting history keeps fewer frames where the probe footprint it was gathered at differs from this frame's
//   (LumenFootprintFrames): the probes' lighting depends on how far away they are seen from, so a history from farther
//   away would carry that bias to a nearer view, and the reverse.
// - Rough specular blends with its history only above the glossy reflections' band, which keep their own history; a
//   receiver marked for the uncovered trace (alpha -1) neither blends nor serves as history.
// With per-pixel environment sources the history keeps the sky without them, as the anchored history keeps the residual
// sky (screen_probe_history.glsl), and this frame's sources return afterwards: their hard shadow edges are never
// resampled. Specular keeps them, as the anchored path does.
// The short-range AO (lumen_probe_ao.rgen) is upsampled from half resolution and accumulated here with the same alpha,
// its history clamped to the traced neighbourhood. This is the Lumen path's last pass, so it also applies the AO, as
// Lumen's composite does: the final sky and bounce are the history times the multi-bounce AO, and the rough specular
// times the bent normal's specular occlusion. The history and the raw images stay unoccluded; this frame's per-pixel
// sources, whose visibility is traced exactly, are added after the AO.
#define LUMEN_ADAPTIVE_UNUSED
#include "lumen_probe.glsl"
#include "gi_common.glsl"
#include "lumen_probe_reprojection.glsl"
#include "lumen_probe_ao.glsl"
#ifdef SCREEN_PROBE_GATHER_SOURCES
// Only the sources' diffuse light leaves the history, so their specular terms are not compiled in.
#    ifdef SCREEN_PROBE_DIFFUSE_ONLY
#        include "screen_probe_source_gather.glsl"
#    else
#        define SCREEN_PROBE_DIFFUSE_ONLY
#        include "screen_probe_source_gather.glsl"
#        undef SCREEN_PROBE_DIFFUSE_ONLY
#    endif
#endif
// This frame's gather and last frame's history.
layout(set = 1, binding = 170) uniform sampler2D lumenInputSky;
layout(set = 1, binding = 171) uniform sampler2D lumenInputBounce;
layout(set = 1, binding = 173) uniform sampler2D lumenPreviousSky;
layout(set = 1, binding = 174) uniform sampler2D lumenPreviousBounce;
// This frame's history. With sources its sky is the residual sky.
layout(set = 1, binding = 176, rgba16f) writeonly uniform image2D lumenHistorySky;
layout(set = 1, binding = 177, rgba16f) writeonly uniform image2D lumenHistoryBounce;
// This frame's lighting: the history with the AO applied, and the sky with the sources.
layout(set = 1, binding = 179, rgba16f) writeonly uniform image2D lumenFinalSky;
layout(set = 1, binding = 187, rgba16f) writeonly uniform image2D lumenFinalBounce;
// The traced AO at half resolution, last frame's accumulated AO and this frame's, as packed bent normals.
layout(set = 1, binding = 183) uniform usampler2D lumenShortRangeAO;
layout(set = 1, binding = 184) uniform usampler2D lumenPreviousAO;
layout(set = 1, binding = 185, r32ui) writeonly uniform uimage2D lumenHistoryAO;
// The receivers' base colour, for the multi-bounce AO.
layout(set = 1, binding = 186) uniform sampler2D receiverAlbedo;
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
const int kLumenHistoryGroupSize = 8;
layout(local_size_x = kLumenHistoryGroupSize, local_size_y = kLumenHistoryGroupSize) in;
// The group's traced AO with a border of one traced pixel, unpacked (Lumen's SharedShortRangeAO).
const int   kLumenAOTileBorder = 1;
const int   kLumenAOTile       = kLumenHistoryGroupSize / kLumenAODownsample + 2 * kLumenAOTileBorder;
shared vec4 lumenSharedAO[kLumenAOTile][kLumenAOTile];
// r.Lumen.ScreenProbeGather.ShortRangeAO.Temporal.NeighborhoodClampScale.
const float kLumenAONeighbourhoodClampScale = 1.0;
// r.Lumen.ScreenProbeGather.Temporal.FractionOfLightingMovingForFastUpdateMode (0.1) and MaxFastUpdateModeAmount.
const float kLumenFastUpdateInvFraction = 10.0;
const float kLumenMaxFastUpdate         = .9;
// Lumen's LightIsMoving: the picked probe's share of hits on moving geometry, from the hits' velocity. Our hits carry
// no velocity yet, so fast-update mode stays off; the hook keeps its rule in place.
float LumenLightingMoving(ivec2 pixel)
{
    return 0.0;
}
// The footprint mismatch the lighting history may carry (LumenProbeModePlan.md section 10). The junction walk's band
// grows by about 0.2 to 0.45 times the log footprint ratio, so 4% keeps it under 2%.
const float kLumenFootprintTolerance = .04;
// A pixel's probe footprint. The probes sit at a fixed pixel spacing, so the surface each one covers grows with the
// distance from the eye: the Euclidean distance, which a pure rotation leaves unchanged. An orthographic view's probes
// cover the same area at any distance.
float LumenFootprint(vec3 position)
{
    return sceneUbo.viewPosition.w < .5 ? 1.0 : distance(sceneUbo.viewPosition.xyz, position);
}
// The most frames the lighting history may hold when its footprint is `ratio` times this frame's. Blending with
// alpha = 1 / (1 + n) leaves the history a mismatch of (1 - alpha) |ratio - 1|, which stays within the tolerance for
// n <= tolerance / (|ratio - 1| - tolerance), in either direction. As NRD cuts a history's accumulation speed by its
// footprint quality and keeps the cut speed (REBLUR_TemporalAccumulation.hlsli, sizeQuality), the cut count is stored.
float LumenFootprintFrames(float ratio)
{
    float mismatch = abs(ratio - 1.0);
    return mismatch > kLumenFootprintTolerance ? kLumenFootprintTolerance / (mismatch - kLumenFootprintTolerance)
                                               : kLumenMaxFramesAccumulated;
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
// The traced pixel at the group's AO tile origin.
ivec2 LumenAOTileOrigin()
{
    return ivec2(gl_WorkGroupID.xy) * (kLumenHistoryGroupSize / kLumenAODownsample) - kLumenAOTileBorder;
}
void LumenLoadAOTile()
{
    int lane = int(gl_LocalInvocationIndex);
    if (lane < kLumenAOTile * kLumenAOTile)
    {
        ivec2 tile                    = ivec2(lane % kLumenAOTile, lane / kLumenAOTile);
        ivec2 traced                  = clamp(LumenAOTileOrigin() + tile, ivec2(0), LumenAOExtent() - 1);
        lumenSharedAO[tile.x][tile.y] = LumenUnpackBentNormal(texelFetch(lumenShortRangeAO, traced, 0).r);
    }
    barrier();
}
// Lumen's GetNormalWeight for upsampling, which drops to .01 at 90 degrees.
float LumenUpsampleNormalWeight(vec3 normal, vec3 sampleNormal)
{
    float weight = 1.0 - clamp(acos(clamp(dot(sampleNormal, normal), 0.0, 1.0)) * (.9 * 2.0 / HYBRID_PI), 0.0, 1.0);
    return weight * weight;
}
// Lumen's stochastic 2 x 2 upsampling of half-resolution lighting (ComputeUpsampleWeights and
// GetStochasticBilinearOffset in the tile classification): triangle weights from the pixel to the pixels the four
// nearest traced pixels stand for, times their distance from the pixel's plane and their normals' agreement; one traced
// pixel is picked by weight. Without enough weight the pixel has no valid sample, unless a weak one is all it has and
// it has no history either (Lumen's fallback sample).
bool LumenAOSample(ivec2 pixel, bool anyHistory, out ivec2 traced)
{
    ivec2 base     = (pixel - 1) >> 1;
    vec3  position = HybridPosition(pixel), normal = HybridNormal(pixel);
    float depth   = LumenProbeSceneDepth(position);
    vec4  weights = vec4(0);
    for (uint corner = 0u; corner < 4u; ++corner)
    {
        ivec2 candidate = base + ivec2(corner & 1u, corner >> 1u);
        ivec2 source    = LumenAOPixel(candidate);
        if (all(greaterThanEqual(candidate, ivec2(0))) && all(lessThan(candidate, LumenAOExtent()))
            && LumenValidReceiver(source))
        {
            vec2  offset    = abs(vec2(source - pixel));
            float relative  = abs(dot(HybridPosition(source) - position, normal)) / depth;
            weights[corner] = max(2.0 - offset.x, 0.0) * max(2.0 - offset.y, 0.0) * exp2(-5000.0 * relative * relative)
                            * LumenUpsampleNormalWeight(normal, HybridNormal(source));
        }
    }
    float sum    = dot(weights, vec4(1));
    bool  valid  = sum >= .01 || (!anyHistory && sum >= .0001);
    float pick   = HybridSample(uvec2(pixel), LumenNoiseFrame(), kLumenAOUpsampleDimension).x * sum;
    uint  chosen = 3u;
    float prefix = 0.0;
    for (uint corner = 0u; corner < 3u; ++corner)
    {
        prefix += weights[corner];
        chosen  = chosen == 3u && pick <= prefix && weights[corner] > 0.0 ? corner : chosen;
    }
    // Without a valid sample Lumen reads the first corner.
    chosen = valid ? chosen : 0u;
    traced = clamp(base + ivec2(chosen & 1u, chosen >> 1u), ivec2(0), LumenAOExtent() - 1);
    return valid;
}
// Lumen's GetShortRangeAONeighborhood: the mean and standard deviation of the traced AO over a traced pixel and its
// neighbours inside the group's tile.
void LumenAONeighbourhood(ivec2 tile, out vec4 mean, out vec4 deviation)
{
    vec4  sum = vec4(0), squares = vec4(0);
    float count = 0.0;
    for (int y = -1; y <= 1; ++y)
    {
        for (int x = -1; x <= 1; ++x)
        {
            ivec2 neighbour = tile + ivec2(x, y);
            if (all(greaterThanEqual(neighbour, ivec2(0))) && all(lessThan(neighbour, ivec2(kLumenAOTile))))
            {
                vec4 value  = lumenSharedAO[neighbour.x][neighbour.y];
                sum        += value;
                squares    += value * value;
                count      += 1.0;
            }
        }
    }
    mean      = sum / count;
    deviation = sqrt(max(squares / count - mean * mean, vec4(0)));
}
// The accumulated AO: last frame's over the valid taps, clamped to the traced neighbourhood (Lumen's rectified
// history), blended with this frame's picked traced AO.
vec4 LumenAccumulateAO(ivec2 traced, LumenReprojection reprojection, float alpha)
{
    ivec2 tile    = traced - LumenAOTileOrigin();
    vec4  history = vec4(0);
    for (uint tap = 0u; tap < 4u; ++tap)
    {
        // Without a valid history every weight is zero, and the half-resolution trace stands in for last frame's AO:
        // it is never read.
        if (reprojection.weights[tap] > 0.0)
        {
            history += reprojection.weights[tap]
                     * LumenUnpackBentNormal(texelFetch(lumenPreviousAO, LumenHistoryTap(reprojection, tap), 0).r);
        }
    }
    history /= max(dot(reprojection.weights, vec4(1)), 1e-5);
    vec4 mean, deviation;
    LumenAONeighbourhood(tile, mean, deviation);
    vec4 extent = kLumenAONeighbourhoodClampScale * deviation;
    return mix(clamp(history, mean - extent, mean + extent), lumenSharedAO[tile.x][tile.y], alpha);
}
// Lumen's GetShadingOcclusion with the bent normal (DiffuseIndirectComposite.usf), from the AO as stored: the
// multi-bounce diffuse occlusion and the specular occlusion of the reflection cone.
void LumenShadingOcclusion(ivec2 pixel, uint storedAO, out vec3 diffuse, out float specular)
{
    vec4  ao        = LumenUnpackBentNormal(storedAO);
    float occlusion = clamp(ao.w, 0.0, 1.0);
    vec3  position  = HybridPosition(pixel);
    diffuse  = LumenAOMultiBounce(min(texelFetch(receiverAlbedo, pixel, 0).rgb, vec3(kLumenAOMaxMultibounceAlbedo)), occlusion);
    specular = LumenSpecularOcclusion(HybridNormal(pixel), texelFetch(receiverRoughness, pixel, 0).g, occlusion,
                                      LumenViewDirection(position), ao.xyz * ao.w);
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
void main()
{
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    LumenLoadAOTile();
    if (HybridInView(pixel))
    {
        // Pixels without a receiver pass the gather through, unoccluded, and keep no history.
        vec4              sky    = texelFetch(lumenInputSky, pixel, 0);
        vec4              bounce = texelFetch(lumenInputBounce, pixel, 0);
        vec4              outSky = sky, outBounce = bounce;
        vec3              sourceSky         = vec3(0);
        LumenPixelHistory written           = LumenPixelHistory(0u, 0u, 0u);
        uint              storedAO          = LumenPackAO(kLumenUnoccluded);
        vec3              diffuseOcclusion  = vec3(1);
        float             specularOcclusion = 1.0;
        // The history images' alphas: the lighting history's frame count and its footprint.
        float lightingFrames = sky.a, blendedFootprint = bounce.a;
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
        vec4 specular    = texelFetch(lumenInputSpecular, pixel, 0);
        vec4 outSpecular = specular;
#endif
        if (LumenValidReceiver(pixel))
        {
            LumenReprojection reprojection = LumenReprojectPixel(pixel);
            bool              anyHistory   = LumenAnyHistory(reprojection);
            ivec2             traced;
            // The gather leaves a receiver without probe support at bounce age -1 (Lumen's invalid lighting). A pixel
            // without a valid half-resolution sample also counts as invalid (Lumen's bValidReconstruction).
            bool lightingValid = LumenAOSample(pixel, anyHistory, traced) && bounce.a >= 0.0;
#ifdef SCREEN_PROBE_GATHER_SOURCES
            vec3 unused;
            GatherProbeSources(pixel, sourceSky, unused);
            sky.rgb = max(sky.rgb - sourceSky, vec3(0));
#endif
            float fastUpdate        = clamp(LumenLightingMoving(pixel) * kLumenFastUpdateInvFraction, 0.0, 1.0);
            fastUpdate              = clamp(min((fastUpdate - .2) / .8, kLumenMaxFastUpdate), 0.0, 1.0);
            float writtenFastUpdate = hybrid.sampling.w != 0u ? fastUpdate : 0.0;
            // The history's fast-update amount stabilizes the current one and speeds up changes where a moving object
            // was last frame.
            fastUpdate = max(fastUpdate, min(LumenHistoryAverage(reprojection, reprojection.fastUpdate), kLumenMaxFastUpdate));
            float accumulated =
                anyHistory ? min(LumenHistoryFrames(reprojection), (1.0 - fastUpdate) * kLumenMaxFramesAccumulated) : 0.0;
            // The lighting history holds at most as many frames, fewer where its footprint differs from this frame's.
            // Its own count and footprint ride in the sky and bounce histories' alphas, through the same taps; the
            // stored count stays the surface's, which the generate pass's disocclusion test reads.
            vec4  oldSky           = LumenHistoryRead(lumenPreviousSky, reprojection);
            vec4  oldBounce        = LumenHistoryRead(lumenPreviousBounce, reprojection);
            float footprint        = LumenFootprint(HybridPosition(pixel));
            float historyFootprint = anyHistory ? oldBounce.a : footprint;
            lightingFrames         = anyHistory ? min(min(oldSky.a + 1.0, accumulated),
                                                      LumenFootprintFrames(historyFootprint / max(footprint, 1e-6)))
                                                : 0.0;
            float alpha            = 1.0 / (1.0 + lightingFrames);
            // Without this frame's lighting, rely on the history.
            if (!lightingValid && lightingFrames >= 1.0)
            {
                alpha = 1.0 / (1.0 + 4.0 * lightingFrames);
            }
            outSky           = vec4(max(mix(oldSky.rgb, sky.rgb, alpha), vec3(0)), accumulated);
            outBounce        = vec4(max(mix(oldBounce.rgb, bounce.rgb, alpha), vec3(0)), accumulated);
            blendedFootprint = mix(historyFootprint, footprint, alpha);
            storedAO         = LumenPackAO(LumenAccumulateAO(traced, reprojection, alpha));
            LumenShadingOcclusion(pixel, storedAO, diffuseOcclusion, specularOcclusion);
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
            // The specular image keeps the escape fraction in alpha and may hold negative rgb (the environment term is
            // subtracted), so it blends as a whole and is not clamped. Its rough share is the probe lobe above the
            // glossy band; as in Lumen, the specular occlusion applies to it and not to the traced reflections.
            float specularWeight;
            vec4  oldSpecular = LumenSpecularHistory(reprojection, specularWeight);
            float roughShare  = smoothstep(ZEN_GLOSSY_ROUGHNESS_LIMIT - .05, ZEN_GLOSSY_ROUGHNESS_LIMIT,
                                           texelFetch(receiverRoughness, pixel, 0).g);
            float share       = specular.a >= 0.0 && specularWeight > 0.0 ? roughShare : 0.0;
            outSpecular       = mix(specular, mix(oldSpecular, specular, alpha), share);
            specularOcclusion = mix(1.0, specularOcclusion, roughShare);
#endif
            written = LumenPixelHistory(floatBitsToUint(LumenProbeSceneDepth(HybridPosition(pixel))),
                                        packUnorm2x16(texelFetch(receiverNormal, pixel, 0).rg),
                                        packHalf2x16(vec2(accumulated, writtenFastUpdate)));
        }
        imageStore(lumenHistorySky, pixel, vec4(outSky.rgb, lightingFrames));
        imageStore(lumenHistoryBounce, pixel, vec4(outBounce.rgb, blendedFootprint));
        imageStore(lumenHistoryAO, pixel, uvec4(storedAO));
        imageStore(lumenFinalSky, pixel, vec4(outSky.rgb * diffuseOcclusion + sourceSky, outSky.a));
        imageStore(lumenFinalBounce, pixel, vec4(outBounce.rgb * diffuseOcclusion, outBounce.a));
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
        imageStore(lumenHistorySpecular, pixel, outSpecular);
        // The uncovered receivers' marks stay for the uncovered trace.
        imageStore(lumenFinalSpecular, pixel, outSpecular.a >= 0.0 ? outSpecular * specularOcclusion : outSpecular);
#endif
        pixelHistory[LumenPixelAddress(pixel)] = written;
    }
}
