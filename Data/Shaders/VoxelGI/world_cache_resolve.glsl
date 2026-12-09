#define GI_CACHE_WRITE
#define GI_CACHE_EXCLUSIVE_READ
#define WRC_LIGHTING_WRITE
#include "world_cache.glsl"
#include "world_cache_accumulate.glsl"
layout(local_size_x = 256) in;
void main()
{
    uint slot = gl_GlobalInvocationID.x;
    if (slot >= giCache.limits.x)
    {
        return;
    }
    if (CacheLoadKey(slot) == CacheKey(0))
    {
        return;
    }
    uint samples = min(worldCells[slot].samples, kWorldSamples);
    bool expired = samples == 0u && worldCache.schedule.x - worldCells[slot].lastSample >= giCache.limits.z;
    if (!expired && samples == 0u)
    {
        return;
    }
    if (expired)
    {
#ifdef GI_CACHE_KEY64
        cacheKeys[slot] = CacheKey(0);
#else
        cacheKeys[slot] = uvec2(0);
#endif
        atomicAdd(cacheStats.z, 0xffffffffu);
    }
    else if (cacheResolved[slot * GI_CACHE_RECORDS].z == 0u)
    {
        atomicAdd(cacheStats.z, 1u);
    }
    uint cap            = giCache.limits.y;
    bool newCell        = cacheResolved[slot * GI_CACHE_RECORDS].z == 0u;
    uint previousWeight = worldCells[slot].historyWeight;
    uint parentAge      = newCell ? previousWeight : 0u;
    // Parent records are a prior measured in resolve batches. Convert it into the same
    // units as this cell's first batch, preserving the warm-start weight.
    uint prior = newCell ? min(parentAge, cap - 1u) * samples : previousWeight;
    uint changedFrame = max(giCache.limits.w, lightFootprint[8].y);
    if (!newCell && worldCells[slot].lastSample < changedFrame)
    {
        prior = 0u;
    }
    // Use the configured response window while a lighting or geometry edit propagates.
    // In a stationary lighting field every accepted path estimates the same integral.
    if (cap == 1u || worldCache.schedule.x - changedFrame < cap)
    {
        prior = min(prior, (cap - 1u) * samples);
    }
    uint effectiveSamples = min(prior, 0xffffffffu - samples) + samples;
    for (uint axis = 0u; axis < GI_CACHE_RECORDS; ++axis)
    {
        uint  address = slot * GI_CACHE_RECORDS + axis;
        uvec4 result  = uvec4(0);
        if (samples != 0u)
        {
            uvec4 old = cacheResolved[address], sums = cacheAccumulation[address];
            bool  direct   = axis >= WORLD_DIRECT_RECORD && axis < WORLD_SEED_RECORD;
            bool  inherit  = old.z == 0u && parentAge != 0u;
            uint  age      = min(direct ? min(cap, kWorldDirectHistory) : cap, 1u + (inherit ? parentAge : old.w));
            vec3  previous = inherit ? HybridUnpackSignedRGBE(sums.w) : CacheUnpack(old);
            vec3  current  = vec3(sums.xyz) / (kWorldScale * float(samples));
            // Directional records retain the sampling ordinal; preserve maturity when it wraps in a long-lived hot cell.
            uint count = old.z + samples;
            if (count < old.z)
            {
                count = max(count, 128u);
            }
            float blend = float(samples) / float(effectiveSamples);
            if ((axis >= WORLD_SEED_RECORD && !WORLD_HAS_SKY_SOURCE) || (direct && worldCache.schedule.x - changedFrame < cap))
            {
                blend = 1.0 / float(age);
            }
            result = uvec4(CachePack(max(mix(previous, current, blend), vec3(0))), count, age);
        }
        cacheResolved[address]     = result;
        cacheAccumulation[address] = uvec4(0);
    }
    uint peak = max(prior > 0u && !newCell ? worldCells[slot].historyPeak : 0u, worldCells[slot].batchPeak);
    worldCells[slot] = WorldCellState(0u, worldCache.schedule.x, expired ? 0u : effectiveSamples, 0u, expired ? 0u : peak);
}
