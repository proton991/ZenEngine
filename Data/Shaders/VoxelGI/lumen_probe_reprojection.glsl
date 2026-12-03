#ifndef ZEN_LUMEN_PROBE_REPROJECTION
#define ZEN_LUMEN_PROBE_REPROJECTION
// Lumen's per-pixel history reprojection (Doc/HybridGI/LumenProbeModePlan.md section 9), as the REPROJECT_LUMEN branch
// of StochasticLightingTileClassification.usf computes it into the packed pixel data that ScreenProbeTemporalReprojectionCS
// and the BRDF PDF pass's disocclusion count read. Lumen computes it once per pixel; here the history pass and the
// generate pass compute it from the same inputs and noise, so both see the same taps. Include after lumen_probe.glsl.
#include "../Common/scene_lighting.glsl"
#include "hybrid_sampling.glsl"
// Per pixel of last frame (lumen_probe_history.glsl writes this frame's): the receiver's view depth, 0 without a
// receiver; its encoded shading normal; and its accumulated frame count and fast-update amount as two halves.
struct LumenPixelHistory
{
    uint depth;
    uint normal;
    uint state;
};
// Only read when hybrid.sampling.w is set: a submitted Lumen frame wrote it and nothing reset the history since.
layout(std430, set = 1, binding = 181) readonly buffer LumenPreviousPixelHistory
{
    LumenPixelHistory previousPixelHistory[];
};
// r.Lumen.ScreenProbeGather.Temporal.DistanceThreshold: the relative depth difference that rejects a history tap.
const float kLumenHistoryDistanceThreshold = .01;
// r.Lumen.ScreenProbeGather.Temporal.NormalThreshold (45 degrees), as RejectBasedOnNormal applies it.
const float kLumenHistoryNormalCos = .70710678;
// The history's frame limit. Lumen's r.Lumen.ScreenProbeGather.Temporal.MaxFramesAccumulated is 10, and TSR hides the
// stateless probes' per-frame noise; without TSR the history keeps 32 frames, the anchored probes' window
// (LumenProbeModePlan.md section 10).
const float kLumenMaxFramesAccumulated = 32.0;
// Taps of at most this bilinear weight are left out: renormalization would overweight them.
const float kLumenHistoryMinTapWeight = .01;
// Noise dimension of the per-pixel depth threshold (HybridSample).
const uint kLumenHistoryNoiseDimension = 0x9e3c5a71u;
// The 2 x 2 taps around a pixel's position in last frame's view; their bilinear weights times their validity (Lumen's
// FinalWeights), all zero where no tap is valid; and the taps' accumulated frame counts and fast-update amounts.
struct LumenReprojection
{
    ivec2 base;
    vec4  weights;
    vec4  frames;
    vec4  fastUpdate;
};
uint LumenPixelAddress(ivec2 pixel)
{
    return uint(pixel.y) * hybrid.resolution.x + uint(pixel.x);
}
ivec2 LumenHistoryTap(LumenReprojection reprojection, uint tap)
{
    return min(reprojection.base + ivec2(tap & 1u, tap >> 1u), ivec2(hybrid.resolution.xy) - 1);
}
// The direction from a position towards the camera, or against an orthographic view's direction.
vec3 LumenViewDirection(vec3 position)
{
    return normalize(sceneUbo.viewPosition.w < .5 ? sceneUbo.lightInfo.yzw : sceneUbo.viewPosition.xyz - position);
}
// Lumen's history position (GetHistoryScreenPosition: camera reprojection, or a dynamic pixel's velocity), on screen,
// then per tap the depth test with its noisy grazing-angle threshold and the normal test. The G-buffer motion holds
// both kinds of motion, and the position's w holds the previous clip depth (offscreen_surface.glsl).
LumenReprojection LumenReprojectPixel(ivec2 pixel)
{
    LumenReprojection reprojection = LumenReprojection(ivec2(0), vec4(0), vec4(0), vec4(0));
    vec4              motion       = HybridMotion(pixel);
    if (hybrid.sampling.w != 0u && motion.z > 0.0)
    {
        vec2 extent = vec2(hybrid.resolution.xy);
        // The CPU verifies unchanged projection, geometry and surfaces; avoid fractional roundoff motion in that case.
        vec2 previous = hybrid.resolution.w != 0u ? vec2(pixel) : vec2(pixel) + motion.xy * .5 * extent;
        if (all(greaterThanEqual(previous, vec2(0))) && all(lessThanEqual(previous, extent - 1.0)))
        {
            vec3  position = HybridPosition(pixel), normal = HybridNormal(pixel);
            vec3  view        = LumenViewDirection(position);
            float noise       = HybridSample(uvec2(pixel), LumenNoiseFrame(), kLumenHistoryNoiseDimension).x;
            float threshold   = motion.z * kLumenHistoryDistanceThreshold * mix(.5, 1.5, noise)
                              / mix(.1, 1.0, clamp(dot(normal, view), 0.0, 1.0));
            reprojection.base = ivec2(floor(previous));
            vec2 fraction     = previous - vec2(reprojection.base);
            for (uint tap = 0u; tap < 4u; ++tap)
            {
                vec2              axes       = mix(vec2(1) - fraction, fraction, vec2(tap & 1u, tap >> 1u));
                LumenPixelHistory old        = previousPixelHistory[LumenPixelAddress(LumenHistoryTap(reprojection, tap))];
                vec2              state      = unpackHalf2x16(old.state);
                bool valid                   = axes.x * axes.y > kLumenHistoryMinTapWeight
                                            && abs(uintBitsToFloat(old.depth) - motion.z) < threshold
                                            && dot(DecodeGBufferNormal(unpackUnorm2x16(old.normal)), normal) >= kLumenHistoryNormalCos;
                reprojection.weights[tap]    = valid ? axes.x * axes.y : 0.0;
                reprojection.frames[tap]     = state.x;
                reprojection.fastUpdate[tap] = state.y;
            }
        }
    }
    return reprojection;
}
// Whether any tap is valid (Lumen's AnyHistoryValid).
bool LumenAnyHistory(LumenReprojection reprojection)
{
    return any(greaterThan(reprojection.weights, vec4(0)));
}
// Lumen's WeightedAverage over the valid taps.
float LumenHistoryAverage(LumenReprojection reprojection, vec4 values)
{
    return dot(values, reprojection.weights) / max(dot(reprojection.weights, vec4(1)), 1e-5);
}
// The frames this pixel's history holds with this frame's lighting (Lumen's NumFramesAccumulated).
float LumenHistoryFrames(LumenReprojection reprojection)
{
    return min(LumenHistoryAverage(reprojection, reprojection.frames + 1.0), kLumenMaxFramesAccumulated);
}
#endif
