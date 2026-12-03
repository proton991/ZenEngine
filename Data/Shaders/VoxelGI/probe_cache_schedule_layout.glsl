// Temporary scheduling data in ProbeCacheWork. The first four words are also the readback counters.
const uint kCacheMissing     = 4u;
const uint kCacheFree        = 5u;
const uint kCacheRetained    = 6u;
const uint kCacheNewBlocks   = 7u;
const uint kCacheHistogram   = 16u;
const uint kCacheBuckets     = 33u;
const uint kCacheAccepted    = kCacheHistogram + kCacheBuckets;
const uint kCacheBlockBase   = kCacheAccepted + kCacheBuckets;
const uint kCacheGroupPrefix = 128u;
uint       ProbeCacheOrder(uint frame)
{
    return ZEN_PROBE_CACHE_WORK_HEADER + (frame & 1u) * probeCache.control.y;
}
uint ProbeCacheRequests()
{
    return ZEN_PROBE_CACHE_WORK_HEADER + 2u * probeCache.control.y;
}
uint ProbeCacheTickets()
{
    return ZEN_PROBE_CACHE_WORK_HEADER + 3u * probeCache.control.y;
}
