#ifndef ZEN_WORLD_CACHE_DATA
#define ZEN_WORLD_CACHE_DATA
#include "world_cache_lighting.glsl"
layout(std140, set = 1, binding = 75) uniform uWorldCacheData
{
    uvec4 schedule;   // frame + 1, tile side, path count, initialization (1) and geometry change (2) bits
    uvec4 lightCount; // local lights, records per cell (12, or 13 with the seed record), indirect intensity bits
    vec4  localLights[33];
}
worldCache;
#endif
