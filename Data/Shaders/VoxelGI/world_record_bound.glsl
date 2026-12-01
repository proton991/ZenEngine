#ifndef ZEN_WORLD_RECORD_BOUND
#define ZEN_WORLD_RECORD_BOUND
#include "Graphics/Shared/HybridGI.h"
// World-cache records sum in fixed point (world_cache_accumulate.glsl), so each sample's irradiance/pi is bounded.
// The lighting sampled at a cache miss stands in for a cell's records and must apply the same bound; otherwise a
// surface reads brighter while its cell is missing than once its records exist. The bound reaches a lantern's
// interior a few centimetres from its lamp. Lit at thousands of times the former bound of 40, New Sponza's lantern
// interiors relight the rooms through the gaps in their glass; clipping them left the rooms a fifth of the
// path-traced bounce.
vec3 WorldBoundRecord(vec3 value)
{
    const float bound = float(ZEN_WORLD_IRRADIANCE_BOUND);
    return max(value, vec3(0)) * (bound / max(bound, max(value.r, max(value.g, value.b))));
}
#endif
