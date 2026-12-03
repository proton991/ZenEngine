// Write each accepted slot's blocks to the job list in its bucket's range (probe_cache_budget.glsl) and record the
// update. The Lumen variant (lumen_probe_cache_schedule.comp) follows that budget's new-slot split.
#define PROBE_CACHE_SLOT_ACCESS
#define PROBE_CACHE_WORK_ACCESS
#include "probe_cache.glsl"
#include "probe_cache_schedule_layout.glsl"
layout(local_size_x = 64) in;
void main()
{
    uint slot   = gl_GlobalInvocationID.x;
    uint ticket = cacheWork[ProbeCacheTickets() + slot];
    uint bucket = ticket >> 16u;
    uint rank   = ticket & 0xffffu;
    if (bucket < kCacheBuckets && rank < cacheWork[kCacheAccepted + bucket])
    {
#ifdef LUMEN_PROBE_CACHE_BUDGET
        // The first kCacheNewBlocks new slots trace all four blocks; the other new slots follow with one coarse block.
        uint full   = cacheWork[kCacheNewBlocks];
        uint blocks = bucket != 0u || rank < full ? 4u : 1u;
        uint first  = cacheWork[kCacheBlockBase + bucket] + (blocks == 4u ? rank * 4u : 3u * full + rank);
#else
        uint blocks = bucket == 0u ? cacheWork[kCacheNewBlocks] : 4u;
        uint first  = cacheWork[kCacheBlockBase + bucket] + rank * blocks;
#endif
        for (uint block = 0u; block < blocks; ++block)
        {
            cacheWork[ProbeCacheJobBase() + first + block] = (slot << 3u) | (blocks == 1u ? 4u : block);
        }
        cacheSlots[slot].z = probeCache.control.x;
        cacheSlots[slot].w = min(cacheSlots[slot].w + 1u, 4u);
    }
}
