#ifndef ZEN_WORLD_CACHE_DATA
#define ZEN_WORLD_CACHE_DATA
#include "world_cache_lighting.glsl"
layout(std140, set = 1, binding = 75) uniform uWorldCacheData
{
    uvec4 schedule;   // frame + 1, tile side, path count, initialization (1) and geometry change (2) bits
    uvec4 lightCount; // local lights, records per cell, indirect intensity bits, BRDF-aware per-pixel hit shading
    vec4  localLights[33];
}
worldCache;
#endif
