#ifndef ZEN_GI_RADIANCE_CACHE
#define ZEN_GI_RADIANCE_CACHE
// The world cache's spatial hash: keys, per-frame accumulation and resolved records (world_cache.glsl).
#include "hybrid_sampling.glsl"
#ifdef GI_CACHE_KEY64
#    extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#    extension GL_EXT_shader_atomic_int64 : require
#    define CacheKey uint64_t
#elif defined(GI_CACHE_PORTABLE_LOOKUP)
#    define CacheKey uvec2
#else
#    define CacheKey uint
#endif
layout(std140, set = 1, binding = 70) uniform uGICacheData
{
    uvec4 limits; // capacity (power of two), frame cap, stale cap, last radiance change frame
    vec4  camera;
    vec4  previousCamera;
    vec4  grid; // base cell size, minimum distance, moving, clear
}
giCache;
#ifdef GI_CACHE_WRITE
#    define CACHE_ACCESS
#else
#    define CACHE_ACCESS readonly
#endif
layout(std430, set = 1, binding = 71) CACHE_ACCESS buffer GICacheKeys
{
#ifdef GI_CACHE_KEY64
    uint64_t cacheKeys[];
#else
    uvec2 cacheKeys[]; // Keep the same 40-byte entry budget on both capability paths.
#endif
};
#ifndef GI_CACHE_PORTABLE_LOOKUP
layout(std430, set = 1, binding = 72) CACHE_ACCESS buffer GICacheAccumulation
{
    uvec4 cacheAccumulation[];
};
#endif
layout(std430, set = 1, binding = 73) CACHE_ACCESS buffer GICacheResolved
{
    uvec4 cacheResolved[];
};

int CacheLevel(vec3 position, vec3 camera)
{
    return clamp(int(floor(log2(max(length(position - camera), giCache.grid.y) / giCache.grid.y))), 0, 20);
}
float CacheCellSize(int level)
{
    return giCache.grid.x * exp2(float(level));
}
uint CacheNormalBin(vec3 normal)
{
    vec3 magnitude = abs(normal);
    uint axis      = magnitude.x >= magnitude.y && magnitude.x >= magnitude.z ? 0u : magnitude.y >= magnitude.z ? 1u : 2u;
    return axis * 2u + uint(normal[axis] < 0.0);
}
CacheKey CacheSpatialKey(ivec3 cell, uint surface, int level)
{
    uint low = HybridHash(uint(cell.x) ^ HybridHash(uint(cell.y)) ^ HybridHash(uint(cell.z) + 0x92d68ca2u));
    low      = HybridHash(low ^ (uint(level) << 3u) ^ surface) | 1u;
#if defined(GI_CACHE_KEY64) || defined(GI_CACHE_PORTABLE_LOOKUP)
    uint high = HybridHash(uint(cell.z) ^ HybridHash(uint(cell.x) + 0x18bc9a53u) ^ HybridHash(uint(cell.y) + 0xa0761d65u)
                           ^ (uint(level) * 8u + surface));
#    ifdef GI_CACHE_PORTABLE_LOOKUP
    return uvec2(low, cacheWideKeys ? high : 0u);
#    else
    return (uint64_t(high) << 32) | uint64_t(low);
#    endif
#else
    return low;
#endif
}
CacheKey CacheCellKey(vec3 position, vec3 normal, int level)
{
    return CacheSpatialKey(ivec3(floor(position / CacheCellSize(level))), CacheNormalBin(normal), level);
}
CacheKey CacheLoadKey(uint slot)
{
#ifdef GI_CACHE_KEY64
#    if defined(GI_CACHE_WRITE) && !defined(GI_CACHE_EXCLUSIVE_READ)
    return atomicCompSwap(cacheKeys[slot], uint64_t(0), uint64_t(0));
#    else
    return cacheKeys[slot];
#    endif
#elif defined(GI_CACHE_PORTABLE_LOOKUP)
    return uvec2(cacheKeys[slot].x, cacheWideKeys ? cacheKeys[slot].y : 0u);
#else
#    if defined(GI_CACHE_WRITE) && !defined(GI_CACHE_EXCLUSIVE_READ)
    return atomicCompSwap(cacheKeys[slot].x, 0u, 0u);
#    else
    return cacheKeys[slot].x;
#    endif
#endif
}
uint CacheProbeSlot(CacheKey key, uint probe)
{
    // The low bit of every valid key is set. Use the remaining bits for
    // the home slot and independently displaced pairs for collisions.
    // Independent pairs disperse keys with a shared home slot.
#ifdef GI_CACHE_KEY64
    uint stride = uint(key >> 32u) | 1u;
#elif defined(GI_CACHE_PORTABLE_LOOKUP)
    uint stride = (cacheWideKeys ? key.y : HybridHash(key.x ^ 0xa0761d65u)) | 1u;
#else
    uint stride = HybridHash(uint(key) ^ 0xa0761d65u) | 1u;
#endif
    uint address = (uint(key) >> 1u) + (probe & ~1u) * stride + (probe & 1u);
    return address & (giCache.limits.x - 1u);
}
const uint kCacheProbes = 4u;
// The slot that holds key, or 0xffffffff.
uint CacheFind(CacheKey key)
{
    uint found = 0xffffffffu;
    // Do not stop at an empty slot: eviction can leave a hole before a live colliding key.
    for (uint probe = 0u; probe < kCacheProbes && found == 0xffffffffu; ++probe)
    {
        uint slot = CacheProbeSlot(key, probe);
        if (CacheLoadKey(slot) == key)
        {
            found = slot;
        }
    }
    return found;
}
vec3 CacheUnpack(uvec4 data)
{
    vec2 chroma = unpackHalf2x16(data.x);
    vec3 color  = vec3(chroma, max(0.0, 1.0 - chroma.x - chroma.y));
    return color * (uintBitsToFloat(data.y) / max(1.0, chroma.x + chroma.y));
}
uvec2 CachePack(vec3 value)
{
    // Preserve intensity in FP32 so long feedback histories keep small updates.
    // Two normalized color coordinates need only FP16; reconstructing the third
    // preserves the RGB sum even when their quantization crosses the simplex edge.
    float magnitude = value.r + value.g + value.b;
    vec2  chroma    = magnitude > 0.0 ? value.rg / magnitude : vec2(0);
    return uvec2(packHalf2x16(chroma), floatBitsToUint(magnitude));
}
#ifdef GI_CACHE_WRITE
uint CacheClaim(CacheKey key)
{
    // An eviction hole may precede this key. Reuse its existing resolved history
    // before claiming a hole; otherwise one key can acquire two independent means.
    uint found = CacheFind(key);
    for (uint probe = 0u; probe < kCacheProbes && found == 0xffffffffu; ++probe)
    {
        uint slot = CacheProbeSlot(key, probe);
#    ifdef GI_CACHE_KEY64
        CacheKey old = atomicCompSwap(cacheKeys[slot], uint64_t(0), key);
#    else
        CacheKey old = atomicCompSwap(cacheKeys[slot].x, 0u, key);
#    endif
        if (old == CacheKey(0) || old == key)
        {
            found = slot;
        }
    }
    return found;
}
#endif
#undef CACHE_ACCESS
#endif
