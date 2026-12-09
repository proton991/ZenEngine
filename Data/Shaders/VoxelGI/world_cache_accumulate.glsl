#include "world_record_bound.glsl"
// Direct lighting and the returning segment share a single observation count.
// Two bounded contributions * 4096 units * at most 8192 accepted vertices fit in uint.
const uint  kWorldSamples = 8192u;
const float kWorldScale   = 4096.0;
const uint  kNoWorldCell  = 0xffffffffu;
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
    uvec3 encoded = uvec3(round(bounded * kWorldScale));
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
}
uint WorldBeginSample(vec3 position, vec3 geometric, vec3 shadingNormal, out uint ordinal)
{
    ordinal    = 0u;
    int  level = WorldLevel(position);
    uint slot  = CacheClaim(CacheCellKey(position, geometric, level));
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
            uint parent = WorldFind(position, geometric, level + 1, ivec3(0));
            if (parent != kNoWorldCell)
            {
                uint age                   = min(cacheResolved[parent * GI_CACHE_RECORDS].w, 255u);
                worldCells[slot].historyWeight = age;
                for (uint axis = 0u; axis < GI_CACHE_RECORDS && age != 0u; ++axis)
                {
                    cacheAccumulation[slot * GI_CACHE_RECORDS + axis].w =
                        HybridPackSignedRGBE(CacheUnpack(cacheResolved[parent * GI_CACHE_RECORDS + axis]));
                }
            }
        }
    }
    if (slot != kNoWorldCell && GI_CACHE_RECORDS > WORLD_NORMAL_RECORD)
    {
        // Every accepted observation counts, even when its outgoing ray misses or terminates.
        WorldAddRecord(slot * GI_CACHE_RECORDS + WORLD_NORMAL_RECORD, shadingNormal * .5 + .5);
    }
    return slot;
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
    float energy = dot(value, vec3(.2126, .7152, .0722));
    if (slot != kNoWorldCell && energy > 0.0 && !isinf(energy))
    {
        atomicMax(worldCells[slot].batchPeak, floatBitsToUint(energy));
    }
    WorldProjectRecords(slot, 0u, direction, value);
}
// Direct light from a sampled scene light arriving along `direction`.
void WorldProjectDirect(uint slot, vec3 direction, vec3 value)
{
    WorldProjectRecords(slot, WORLD_DIRECT_RECORD, direction, value);
}
