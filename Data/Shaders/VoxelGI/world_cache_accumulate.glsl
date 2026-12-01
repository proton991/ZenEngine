#include "world_record_bound.glsl"
// Direct lighting and the returning segment share a single observation count.
// A sample's part up to kWorldFineBound per channel sums in kWorldScale units in x, y and z: two contributions * 40 *
// 4096 units * at most 8192 accepted vertices fit in uint. The rest of its bounded irradiance/pi sums as one magnitude
// in whole units in w, rounded with a dither so that it stays unbiased: two contributions * 3 * 65,536 units * 8192
// vertices fit as well. On resolve the rest takes the fine sum's colour, since the bound scales a sample without
// changing its colour.
const uint  kWorldSamples   = 8192u;
const float kWorldScale     = 4096.0;
const float kWorldFineBound = 40.0;
const uint  kNoWorldCell    = 0xffffffffu;
uint        WorldBeginSample(vec3 position, vec3 normal, out uint ordinal)
{
    ordinal    = 0u;
    int  level = WorldLevel(position);
    uint slot  = CacheClaim(CacheCellKey(position, normal, level));
    if (slot == kNoWorldCell)
    {
        atomicAdd(cacheStats.w, 1u);
    }
    else
    {
        uint index = atomicAdd(worldCells[slot].samples, 1u);
        ordinal    = cacheResolved[slot * GI_CACHE_RECORDS].z + index;
        if (index >= kWorldSamples)
        {
            slot = kNoWorldCell;
        }
        else if (index == 0u && cacheResolved[slot * GI_CACHE_RECORDS].z == 0u)
        {
            // Snapshot yesterday's parent in fill. Resolve must never read a
            // neighboring record another resolve invocation is updating.
            // A new cell starts from its coarser parent's records and their resolve count, as Lumen's world cache does.
            uint parent = WorldFind(position, normal, level + 1, ivec3(0));
            if (parent != kNoWorldCell)
            {
                uint age                   = min(cacheResolved[parent * GI_CACHE_RECORDS].w, 255u);
                worldCells[slot].parentAge = age;
                for (uint axis = 0u; axis < GI_CACHE_RECORDS && age != 0u; ++axis)
                {
                    cacheAccumulation[slot * GI_CACHE_RECORDS + axis].w =
                        HybridPackSignedRGBE(CacheUnpack(cacheResolved[parent * GI_CACHE_RECORDS + axis]));
                }
            }
        }
    }
    return slot;
}
// Stratify the directions leaving a cell even when its screen coverage or number
// of samples changes. Each disjoint block gets an independent digital shift.
vec2 WorldDirectionSample(uint slot, uint ordinal, uint seed)
{
    return slot != kNoWorldCell ? HybridSkySample(uvec2(slot, slot >> 16u), ordinal & 63u, HybridHash(ordinal >> 6u))
                                : vec2(uvec2(HybridHash(seed), HybridHash(seed ^ 0x2d57u)) >> 8u) / 16777216.0;
}
void WorldAddRecord(uint address, vec3 value)
{
    if (any(isnan(value)) || any(isinf(value)))
    {
        return;
    }
    vec3  bounded = WorldBoundRecord(value);
    vec3  fine    = bounded * (kWorldFineBound / max(kWorldFineBound, max(bounded.r, max(bounded.g, bounded.b))));
    float excess  = dot(bounded - fine, vec3(1));
    // A new cell's w carries its parent's records this frame (WorldBeginSample); its bright part waits a frame.
    if (excess > 0.0 && cacheResolved[address].z == 0u)
    {
        excess = 0.0;
    }
    float dither  = float(HybridHash(address ^ floatBitsToUint(excess) ^ (worldCache.schedule.x * 0x9e3779b9u))) / 4294967296.0;
    uvec4 encoded = uvec4(uvec3(round(fine * kWorldScale)), uint(excess + dither));
#ifdef WORLD_SUBGROUP
    // Combine the leader's cohort. Isolated lanes keep their independent atomic adds.
    uint leader = subgroupBroadcastFirst(address);
    if (address == leader)
    {
        encoded = subgroupAdd(encoded);
        if (!subgroupElect())
        {
            return;
        }
    }
#endif
    atomicAdd(cacheAccumulation[address].x, encoded.x);
    atomicAdd(cacheAccumulation[address].y, encoded.y);
    atomicAdd(cacheAccumulation[address].z, encoded.z);
    if (encoded.w != 0u)
    {
        atomicAdd(cacheAccumulation[address].w, encoded.w);
    }
}
// Projects one sample onto the six directional records starting at `first`.
void WorldProjectRecords(uint slot, uint first, vec3 direction, vec3 value)
{
    if (slot != kNoWorldCell && any(greaterThan(value, vec3(0))))
    {
        for (uint axis = 0u; axis < 3u; ++axis)
        {
            if (direction[axis] != 0.0)
            {
                WorldAddRecord(slot * GI_CACHE_RECORDS + first + 2u * axis + uint(direction[axis] < 0.0),
                               value * abs(direction[axis]));
            }
        }
    }
}
// Indirect light arriving along `direction`: sky, or radiance leaving the next surface.
void WorldProject(uint slot, vec3 direction, vec3 value)
{
    WorldProjectRecords(slot, 0u, direction, value);
}
// Direct light from a sampled scene light arriving along `direction`.
void WorldProjectDirect(uint slot, vec3 direction, vec3 value)
{
    WorldProjectRecords(slot, WORLD_DIRECT_RECORD, direction, value);
}
