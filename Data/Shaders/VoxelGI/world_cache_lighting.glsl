#ifndef ZEN_WORLD_CACHE_LIGHTING
#define ZEN_WORLD_CACHE_LIGHTING
#include "../Common/light_parameters.glsl"
#ifdef WRC_LIGHTING_WRITE
layout(std430, set = 1, binding = 78) buffer WorldCacheLighting
#else
layout(std430, set = 1, binding = 78) readonly buffer WorldCacheLighting
#endif
{
    uvec4 cacheStats;   // exact probe hits, other probe hits, resident cells, inserts rejected
    uvec4 lookupCounts; // parent usable, absent, unresolved, last light count + 1 (world_cache_lighting.comp)
    // Per-light probe guides: the nearest shadow-ray occluder each light saw last frame (probe_light_sampling.glsl).
    uvec4      lightFootprint[9];
    uvec4      nextLightFootprint[9];
    SceneLight lastLights[33];
    // Last, for the CPU seed-count readback.
    uvec4 seedCounts; // age-zero probes, exact warm hits, warm parent hits
};
#endif
