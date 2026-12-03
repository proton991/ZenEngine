// Mark the eight cache cells around every probe for allocation. The anchored probes include it as is; the Lumen
// probes define SCREEN_PROBE_LUMEN first (lumen_probe_cache_mark.comp).
#define PROBE_CACHE_GRID_ACCESS
#define PROBE_CACHE_WORK_ACCESS
#include "probe_cache.glsl"
#include "screen_probe.glsl"

layout(local_size_x = 64) in;
void main()
{
    uint index = gl_GlobalInvocationID.x;
    if (index < screenProbe.grid.w && probes[index].position.w != 0.0)
    {
        uint  level;
        ivec3 base;
        vec3  fraction;
        if (ProbeCacheFootprint(probes[index].position.xyz, level, base, fraction))
        {
            ivec3 local = base - ProbeCacheOrigin(probeCache.cameraCell.xyz, level);
            for (uint corner = 0u; corner < 8u; ++corner)
            {
                uint address = ProbeCacheIndex(local + ProbeCacheCorner(corner), level);
                if (atomicOr(cacheGrid[address], kCacheMarked) == 0u)
                {
                    atomicAdd(cacheWork[0], 1u);
                }
            }
        }
    }
}
