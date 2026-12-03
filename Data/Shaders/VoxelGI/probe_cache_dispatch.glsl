layout(std430, set = 1, binding = 155) writeonly buffer ProbeCacheDispatch
{
    uint cacheDispatch[];
};
void ProbeCacheWriteDispatch(uint blocks)
{
    uint budgetBlocks = ZEN_PROBE_CACHE_RAYS_PER_CHUNK / 64u;
    for (uint chunk = 0u; chunk < ZEN_PROBE_CACHE_CHUNKS(ZEN_PROBE_CACHE_MAX_CAPACITY); ++chunk)
    {
        uint count                  = min(blocks, budgetBlocks);
        uint offset                 = chunk * 6u;
        cacheDispatch[offset]       = 64u;
        cacheDispatch[offset + 1u]  = count;
        cacheDispatch[offset + 2u]  = 1u;
        cacheDispatch[offset + 3u]  = count;
        cacheDispatch[offset + 4u]  = 1u;
        cacheDispatch[offset + 5u]  = 1u;
        blocks                     -= count;
    }
}
