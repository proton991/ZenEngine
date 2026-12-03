#ifndef ZEN_WORLD_RECORD_BOUND
#define ZEN_WORLD_RECORD_BOUND
#include "Graphics/Shared/HybridGI.h"
// World-cache records sum in fixed point (world_cache_accumulate.glsl), so each sample's irradiance/pi is bounded.
// Every estimate that stands in for a record must apply the same bound: a light-edit prediction for a stale cell,
// and the lighting sampled at a cache miss. Otherwise a surface reads brighter while its cell is missing than once
// its records exist. Lamp-lit surfaces a few centimetres from a light, such as the inside of a lantern seen through
// gaps in its opaque glass, read hundreds of times the bound, and their sparse cells come and go with the view.
vec3 WorldBoundRecord(vec3 value)
{
    const float bound = float(ZEN_WORLD_IRRADIANCE_BOUND);
    return max(value, vec3(0)) * (bound / max(bound, max(value.r, max(value.g, value.b))));
}
#endif
