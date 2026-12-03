// The cache's update budget over the slots' priority buckets (probe_cache_allocate.comp). Bucket 0 holds the new
// slots, which always trace. The anchored probes' cache spends ZEN_PROBE_CACHE_RAYS_PER_CHUNK rays a frame; the Lumen
// probes' cache spends Lumen's budget (lumen_probe_cache_budget.comp).
#define PROBE_CACHE_WORK_ACCESS
#include "probe_cache.glsl"
#include "probe_cache_schedule_layout.glsl"
#include "probe_cache_dispatch.glsl"
layout(local_size_x = 1) in;
#ifdef LUMEN_PROBE_CACHE_BUDGET
// r.Lumen.ScreenProbeGather.RadianceCache.NumProbesToTraceBudget: full probe updates a frame, four blocks each (Lumen's
// PROBE_TRACE_COST_NORMAL 4).
const uint kLumenCacheProbeBudget = 100u;
#endif
void main()
{
#ifdef LUMEN_PROBE_CACHE_BUDGET
    // Lumen's SelectMaxPriorityBucketCS and AllocateProbeTraces (LumenRadianceCacheUpdate.usf). Every new slot traces
    // and counts its full cost against the budget, so re-traces get only what the new slots leave, oldest bucket first.
    // MinNewProbeTraceCost: the new slots' cost starts at one coarse block each, and a new slot traces all four blocks
    // while its three extra blocks keep that cost within the budget; the rest trace one coarse block. The job list
    // holds one block per slot.
    uint budgetBlocks = 4u * kLumenCacheProbeBudget;
    uint newProbes    = cacheWork[1];
    uint capacity     = probeCache.control.y;
    uint spareBlocks  = budgetBlocks - min(newProbes, budgetBlocks);
    uint spareSlots   = capacity - min(newProbes, capacity);
    uint fullNew      = min(newProbes, min(spareBlocks, spareSlots) / 3u);
    uint remaining    = budgetBlocks - min(4u * newProbes, budgetBlocks);
    uint blocks       = 0u;
    uint updated      = 0u;
    for (uint bucket = 0u; bucket < kCacheBuckets; ++bucket)
    {
        uint count                           = cacheWork[kCacheHistogram + bucket];
        uint take                            = bucket == 0u ? count : min(count, remaining / 4u);
        cacheWork[kCacheAccepted + bucket]   = take;
        cacheWork[kCacheBlockBase + bucket]  = blocks;
        blocks                              += bucket == 0u ? take + 3u * fullNew : 4u * take;
        remaining                           -= bucket == 0u ? 0u : 4u * take;
        updated                             += take;
    }
    // The schedule reads the Lumen variant's word as the count of new slots that trace all four blocks.
    cacheWork[kCacheNewBlocks] = fullNew;
#else
    uint budgetBlocks = ZEN_PROBE_CACHE_RAYS_PER_CHUNK / 64u;
    uint newProbes    = cacheWork[1];
    uint newBlocks    = newProbes > budgetBlocks / 4u ? 1u : 4u;
    uint blocks       = 0u;
    uint updated      = 0u;
    for (uint bucket = 0u; bucket < kCacheBuckets; ++bucket)
    {
        uint count                         = cacheWork[kCacheHistogram + bucket];
        uint take                          = bucket == 0u ? count : min(count, (budgetBlocks - min(blocks, budgetBlocks)) / 4u);
        cacheWork[kCacheAccepted + bucket] = take;
        cacheWork[kCacheBlockBase + bucket]  = blocks;
        blocks                              += take * (bucket == 0u ? newBlocks : 4u);
        updated                             += take;
    }
    cacheWork[kCacheNewBlocks] = newBlocks;
#endif
    cacheWork[2] = updated;
    cacheWork[3] = blocks * 64u;
    ProbeCacheWriteDispatch(blocks);
}
