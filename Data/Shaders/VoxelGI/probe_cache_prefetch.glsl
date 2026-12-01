#define WORLD_PATH_READ
#include "world_cache_path.glsl"
#include "world_cache.glsl"
#define PROBE_CACHE_GRID_ACCESS
#define PROBE_CACHE_SLOT_ACCESS
#define PROBE_CACHE_WORK_ACCESS
#include "probe_cache.glsl"
#include "probe_cache_schedule_layout.glsl"
#include "probe_cache_dispatch.glsl"
layout(std140, set = 1, binding = 159) uniform uPrefetchView
{
    mat4 projectionView;
}
prefetchView;
layout(local_size_x = 64) in;
shared uint candidates;
void        main()
{
    uint lane = gl_LocalInvocationIndex;
    if (lane == 0u)
    {
        candidates = 0u;
    }
    barrier();
    uint usedBlocks      = cacheWork[3] / 64u;
    uint freeSlots       = cacheWork[kCacheFree] - min(cacheWork[1], cacheWork[kCacheFree]);
    uint remainingBlocks = probeCache.control.y - min(usedBlocks, probeCache.control.y);
    // Up to 1024 extra rays from idle slots after visible and retained jobs have been assigned.
    uint limit = min(16u, min(freeSlots, remainingBlocks));
    if (limit != 0u && usedBlocks <= ZEN_PROBE_CACHE_RAYS_PER_CHUNK / 64u)
    {
        uint frame = probeCache.control.x;
        for (uint trial = 0u; trial < 8u; ++trial)
        {
            uint      seed = HybridHash(frame ^ HybridHash(lane + trial * 64u));
            WorldPath path = paths[seed % worldCache.schedule.z];
            vec4      clip = prefetchView.projectionView * vec4(path.origin.xyz, 1.0);
            if (path.state.x < giCache.limits.x && (clip.w <= 0.0 || any(greaterThan(abs(clip.xy), vec2(clip.w)))))
            {
                vec3     normal = DecodeGBufferNormal(unpackUnorm2x16(floatBitsToUint(path.origin.w)));
                CacheKey key    = CacheCellKey(path.origin.xyz, normal, WorldLevel(path.origin.xyz));
                uint     level;
                ivec3    base;
                vec3     fraction;
                if (CacheLoadKey(path.state.x) == key && cacheResolved[path.state.x * GI_CACHE_RECORDS].z != 0u
                    && ProbeCacheFootprint(path.origin.xyz, level, base, fraction))
                {
                    ivec3 local =
                        base - ProbeCacheOrigin(probeCache.cameraCell.xyz, level) + ProbeCacheCorner((seed >> 16u) & 7u);
                    uint address = ProbeCacheIndex(local, level);
                    // No other pass can allocate after the visible schedule; the grid claim deduplicates candidate vertices.
                    if (atomicCompSwap(cacheGrid[address], 0u, kCacheMarked) == 0u)
                    {
                        uint rank = atomicAdd(candidates, 1u);
                        if (rank < limit)
                        {
                            uint slot                                          = cacheWork[ProbeCacheOrder(frame) + rank];
                            cacheSlots[slot]                                   = uvec4(address, 0u, frame, 1u);
                            cacheWork[ProbeCacheJobBase() + usedBlocks + rank] = (slot << 3u) | 4u;
                            atomicExchange(cacheGrid[address], slot + 1u);
                        }
                        else
                        {
                            atomicExchange(cacheGrid[address], 0u);
                        }
                    }
                }
            }
        }
    }
    barrier();
    if (lane == 0u)
    {
        uint extra                                      = min(candidates, limit);
        cacheWork[ZEN_PROBE_CACHE_PREFETCH_COUNT_WORD]  = extra;
        cacheWork[2]                                   += extra;
        cacheWork[3]                                   += extra * 64u;
        ProbeCacheWriteDispatch(usedBlocks + extra);
    }
}
