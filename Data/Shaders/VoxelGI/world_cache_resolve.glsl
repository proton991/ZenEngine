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
    // Lumen's world-cache update: N = min(N + 1, window), then a 1/N blend of this frame's samples into the history.
    // Direct records keep the shorter kWorldDirectHistory window. A new cell inherits its parent's records and count.
    uint cap       = giCache.limits.y;
    uint parentAge = worldCells[slot].parentAge;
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
            vec3  fine     = vec3(sums.xyz) / kWorldScale;
            // Bright samples' part above kWorldFineBound takes the fine sum's colour (world_cache_accumulate.glsl). A new
            // cell's w holds its parent's records instead.
            vec3 bright  = old.z != 0u ? float(sums.w) * fine / max(dot(fine, vec3(1)), 1e-20) : vec3(0);
            vec3 current = (fine + bright) / float(samples);
            // Directional records retain the sampling ordinal; preserve maturity when it wraps in a long-lived hot cell.
            uint count = old.z + samples;
            if (count < old.z)
            {
                count = max(count, 128u);
            }
            result = uvec4(CachePack(max(mix(previous, current, 1.0 / float(age)), vec3(0))), count, age);
        }
        cacheResolved[address]     = result;
        cacheAccumulation[address] = uvec4(0);
    }
    worldCells[slot] = WorldCellState(0u, worldCache.schedule.x, 0u);
}
