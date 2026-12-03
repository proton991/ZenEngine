#ifndef ZEN_PROBE_CACHE_GLSL
#define ZEN_PROBE_CACHE_GLSL
#include "Graphics/Shared/ProbeRadianceCache.h"

layout(std140, set = 1, binding = 150) uniform uProbeCacheData
{
    vec4  cameraCell;
    vec4  previousCamera;
    uvec4 control; // submitted frame, slot capacity, reset, cache mode
}
probeCache;

#ifndef PROBE_CACHE_GRID_ACCESS
#    define PROBE_CACHE_GRID_ACCESS readonly
#endif
#ifndef PROBE_CACHE_SLOT_ACCESS
#    define PROBE_CACHE_SLOT_ACCESS readonly
#endif
#ifndef PROBE_CACHE_WORK_ACCESS
#    define PROBE_CACHE_WORK_ACCESS readonly
#endif

layout(std430, set = 1, binding = 151) PROBE_CACHE_GRID_ACCESS buffer ProbeCacheGrid
{
    uint cacheGrid[];
};
layout(std430, set = 1, binding = 152) PROBE_CACHE_SLOT_ACCESS buffer ProbeCacheSlots
{
    uvec4 cacheSlots[]; // local cell index or ~0u, last used frame, last traced frame, accumulated updates
};
layout(std430, set = 1, binding = 153) PROBE_CACHE_WORK_ACCESS buffer ProbeCacheWork
{
    uint cacheWork[];
};

const uint kCacheMarked  = 1u << 31u;
const uint kCacheInvalid = ~0u;
float      ProbeCacheWidth(uint level)
{
    return probeCache.cameraCell.w * float(1u << level);
}
ivec3 ProbeCacheOrigin(vec3 camera, uint level)
{
    return ivec3(floor(camera / ProbeCacheWidth(level))) - ivec3(int(ZEN_PROBE_CACHE_SIDE / 2u));
}
bool ProbeCacheInside(ivec3 local)
{
    return all(greaterThanEqual(local, ivec3(0))) && all(lessThan(local, ivec3(ZEN_PROBE_CACHE_SIDE)));
}
uint ProbeCacheIndex(ivec3 local, uint level)
{
    return uint(local.x) + ZEN_PROBE_CACHE_SIDE * (uint(local.y) + ZEN_PROBE_CACHE_SIDE * uint(local.z))
         + ZEN_PROBE_CACHE_LEVEL_CELLS * level;
}
ivec3 ProbeCacheLocal(uint index)
{
    return ivec3(index % ZEN_PROBE_CACHE_SIDE, index / ZEN_PROBE_CACHE_SIDE % ZEN_PROBE_CACHE_SIDE,
                 index / (ZEN_PROBE_CACHE_SIDE * ZEN_PROBE_CACHE_SIDE) % ZEN_PROBE_CACHE_SIDE);
}
// The full trilinear footprint must fit at the chosen level; otherwise use the next coarser clipmap.
bool ProbeCacheFootprint(vec3 position, out uint level, out ivec3 base, out vec3 fraction)
{
    bool found = false;
    for (uint candidate = 0u; candidate < ZEN_PROBE_CACHE_LEVELS && !found; ++candidate)
    {
        vec3 point  = position / ProbeCacheWidth(candidate) - .5;
        base        = ivec3(floor(point));
        fraction    = fract(point);
        level       = candidate;
        ivec3 local = base - ProbeCacheOrigin(probeCache.cameraCell.xyz, level);
        found       = ProbeCacheInside(local) && ProbeCacheInside(local + 1);
    }
    return found;
}
ivec3 ProbeCacheCorner(uint corner)
{
    return ivec3(corner & 1u, (corner >> 1u) & 1u, corner >> 2u);
}
uint ProbeCacheSlot(ivec3 cell, uint level)
{
    ivec3 local = cell - ProbeCacheOrigin(probeCache.cameraCell.xyz, level);
    uint  slot  = kCacheInvalid;
    if (ProbeCacheInside(local))
    {
        // Cell words leave the mark bit in place for allocation. Zero denotes no assigned slot.
        uint entry = cacheGrid[ProbeCacheIndex(local, level)] & ~kCacheMarked;
        if (entry != 0u && cacheSlots[entry - 1u].w != 0u)
        {
            slot = entry - 1u;
        }
    }
    return slot;
}
vec4 ProbeCacheCenter(uint slot)
{
    uint  index = cacheSlots[slot].x;
    uint  level = index / ZEN_PROBE_CACHE_LEVEL_CELLS;
    ivec3 cell  = ProbeCacheLocal(index) + ProbeCacheOrigin(probeCache.cameraCell.xyz, level);
    float width = ProbeCacheWidth(level);
    return vec4((vec3(cell) + .5) * width, width);
}
uint ProbeCacheJobBase()
{
    return ZEN_PROBE_CACHE_WORK_HEADER + 4u * probeCache.control.y;
}
bool ProbeCacheRay(uint ray, out uint slot, out uint texel, out bool coarse)
{
    bool valid = ray < cacheWork[3];
    slot       = 0u;
    coarse     = false;
    texel      = 0u;
    if (valid)
    {
        uint job = cacheWork[ProbeCacheJobBase() + ray / 64u];
        slot     = job >> 3u;
        coarse   = (job & 4u) != 0u;
        texel    = (job & 3u) * 64u + ray % 64u;
    }
    return valid;
}
#endif
