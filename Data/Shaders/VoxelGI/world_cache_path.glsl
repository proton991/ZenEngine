// One path per screen tile. Only the trace and shade stages of that path access this record.
struct WorldPath
{
    vec4  origin; // Unoffset previous vertex and packed geometric normal
    vec4  ray;    // Direction and inverse pi*PDF of the previous sample
    uvec4 state;  // Previous slot, shading normal, cumulative albedo luminance, path status
    uvec4 hit;    // Recorded instance, geometry, primitive and barycentrics
};
#ifdef WORLD_PATH_START
layout(std430, set = 1, binding = 113) writeonly buffer WorldCachePaths
#elif defined(WORLD_PATH_READ)
layout(std430, set = 1, binding = 113) readonly buffer WorldCachePaths
#else
layout(std430, set = 1, binding = 113) buffer WorldCachePaths
#endif
{
    WorldPath paths[];
};
const uint kDead = 0u, kMaterial = 1u, kTerminal = 2u, kIncludesReceiver = 3u, kSuffixContinue = 4u;
#if defined(WORLD_PATH_SEGMENTS) || defined(WORLD_PATH_START)
// Compact per-bounce record for in-frame backward multi-bounce propagation (32 bytes).
// a: slot, packed ray direction, ray inverse pi*PDF (FP32), packed half2(carryFactor, prevCos)
// b: packed RGBE baseRadiance, skyIncoming, carryReflectance, flags (active, carry, direct sky escape)
struct WorldSegment
{
    uvec4 a;
    uvec4 b;
};
#    ifdef WORLD_PATH_START
layout(std430, set = 1, binding = 114) writeonly buffer WorldCacheSegments
#    else
layout(std430, set = 1, binding = 114) buffer WorldCacheSegments
#    endif
{
    WorldSegment segments[];
};
const uint kWorldSegmentActive = 1u, kWorldSegmentCarry = 2u, kWorldSegmentDirectSky = 4u;
#endif
#ifdef WORLD_PATH_SEGMENTS
uint WorldPackRGBE(vec3 value)
{
    uint encoded = 0u;
    if (!any(isnan(value)) && !any(isinf(value)))
    {
        vec3  clamped = max(value, vec3(0.0));
        float largest = max(clamped.x, max(clamped.y, clamped.z));
        if (largest > 0.0)
        {
            float exponent = clamp(ceil(log2(max(largest, 1e-30))), -126.0, 127.0);
            encoded        = packUnorm4x8(vec4(clamped * exp2(-exponent), (exponent + 127.0) / 255.0));
        }
    }
    return encoded;
}
vec3 WorldUnpackRGBE(uint word)
{
    vec3 value = vec3(0.0);
    if (word != 0u)
    {
        vec4 packed = unpackUnorm4x8(word);
        value       = packed.rgb * exp2(round(packed.a * 255.0) - 127.0);
    }
    return value;
}
#endif
