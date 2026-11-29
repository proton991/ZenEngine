#ifndef ZEN_WORLD_RECORD_BOUND
#define ZEN_WORLD_RECORD_BOUND
// World-cache records sum in fixed point (world_cache_accumulate.glsl), so each sample's irradiance/pi is bounded.
// A light-edit prediction for a stale cell must apply the same bound, or the cell reads brighter than its records
// will settle to.
vec3 WorldBoundRecord(vec3 value)
{
    return max(value, vec3(0)) * (40.0 / max(40.0, max(value.r, max(value.g, value.b))));
}
#endif
