#ifndef ZEN_GATHER_RAY_INTENSITY
#define ZEN_GATHER_RAY_INTENSITY
#include "hybrid_common.glsl"
// Closest-hit reports a usable world-cache estimate in the returned ray flags.
const uint HYBRID_HIT_HAS_WORLD_ESTIMATE = 32u;

// A cache hit returns the cell's outgoing radiance, including emission, reflectance and GI intensity.
// On a missing cell the sampled endpoint is an observation, so use the independent absolute ceiling.
float GatherIntensityLimit(vec2 limits, vec3 radiance, bool cacheUsable)
{
    return cacheUsable && limits.x > 0.0 ? limits.x * HybridLuminance(radiance) : (limits.y > 0.0 ? limits.y : -1.0);
}

vec3 LimitGatherRay(vec3 radiance, float proposalWeight, float limit)
{
    float intensity = HybridLuminance(radiance) * proposalWeight;
    return limit >= 0.0 && intensity > limit ? radiance * (limit / intensity) : radiance;
}
#endif
