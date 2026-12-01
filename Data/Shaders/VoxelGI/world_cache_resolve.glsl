#define GI_CACHE_WRITE
#define GI_CACHE_EXCLUSIVE_READ
#define WRC_LIGHTING_WRITE
#include "world_cache.glsl"
#include "world_cache_accumulate.glsl"
// Anti-lag. A fixed window holds a light change for its whole length, and multi-bounce feedback compounds it: a dimmed
// lantern drained New Sponza's bounce light for more than a hundred frames. As SHaRC's fade acceleration does, a cell
// whose signal keeps moving one way shortens its window. Each group of six directional records (indirect, direct) keeps
// a kWorldFastFrames mean of its relative luminance gap, (now - history) / (now + history), and a kWorldNoiseFrames
// variance of that gap. Past three sigmas of the fast mean the window slides toward kWorldChangeWindow, fully at six,
// SHaRC's equal-weight blend; the window then grows back one resolve at a time. One resolve adds at most four times the
// variance to it, so a change cannot hide behind its own gaps. Records 0 and 1 of a group keep the fast mean and the
// variance as FP16 in the upper half of their age word.
const float kWorldFastFrames   = 4.0;
const float kWorldNoiseFrames  = 16.0;
const float kWorldChangeWindow = 2.0;
const float kWorldGapFloor     = .02;
struct WorldTrend
{
    uint window;
    uint fast;  // FP16 bits
    uint noise; // FP16 bits
};
WorldTrend WorldGroupTrend(uint slot, uint first, uint samples, uint window)
{
    float history = 0.0, now = 0.0;
    for (uint axis = first; axis < first + 6u; ++axis)
    {
        uint  address  = slot * GI_CACHE_RECORDS + axis;
        uvec4 sums     = cacheAccumulation[address];
        history       += dot(CacheUnpack(cacheResolved[address]), vec3(1));
        now           += float(sums.x) + float(sums.y) + float(sums.z);
    }
    now /= kWorldScale * float(samples);
    // A record without a stored variance (a new cell, or one written elsewhere) starts untracked.
    uvec4 head      = cacheResolved[slot * GI_CACHE_RECORDS + first];
    uint  stored    = cacheResolved[slot * GI_CACHE_RECORDS + first + 1u].w >> 16u;
    bool  tracked   = head.z != 0u && stored != 0u;
    float gap       = history + now > 0.0 ? (now - history) / (history + now) : 0.0;
    float fast      = tracked ? unpackHalf2x16(head.w >> 16u).x : 0.0;
    float noise     = tracked ? unpackHalf2x16(stored).x : .25;
    float deviation = (gap - fast) * (gap - fast);
    fast            = mix(fast, gap, 1.0 / kWorldFastFrames);
    // An exponential mean over F resolves has 1 / (2F - 1) of the per-resolve variance. A noiseless cell still needs a
    // sustained gap of three kWorldGapFloor, a 13% luminance change.
    float sigma  = max(sqrt(noise / (2.0 * kWorldFastFrames - 1.0)), kWorldGapFloor);
    float change = tracked ? clamp((abs(fast) / sigma - 3.0) / 3.0, 0.0, 1.0) : 0.0;
    noise        = max(mix(noise, min(deviation, 4.0 * noise), 1.0 / kWorldNoiseFrames), 1e-6);
    WorldTrend trend;
    trend.window = uint(round(mix(float(window), min(float(window), kWorldChangeWindow), change)));
    trend.fast   = packHalf2x16(vec2(fast, 0)) & 0xffffu;
    trend.noise  = packHalf2x16(vec2(noise, 0)) & 0xffffu;
    return trend;
}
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
    uint       cap       = giCache.limits.y;
    uint       parentAge = worldCells[slot].parentAge;
    WorldTrend trends[2];
    if (samples != 0u)
    {
        trends[0] = WorldGroupTrend(slot, 0u, samples, cap);
        trends[1] = WorldGroupTrend(slot, WORLD_DIRECT_RECORD, samples, min(cap, kWorldDirectHistory));
    }
    for (uint axis = 0u; axis < GI_CACHE_RECORDS; ++axis)
    {
        uint  address = slot * GI_CACHE_RECORDS + axis;
        uvec4 result  = uvec4(0);
        if (samples != 0u)
        {
            uvec4      old = cacheResolved[address], sums = cacheAccumulation[address];
            bool       direct   = axis >= WORLD_DIRECT_RECORD && axis < WORLD_SEED_RECORD;
            bool       inherit  = old.z == 0u && parentAge != 0u;
            WorldTrend trend    = trends[direct ? 1u : 0u];
            uint       first    = direct ? WORLD_DIRECT_RECORD : 0u;
            uint       age      = min(trend.window, 1u + (inherit ? parentAge : old.w & 0xffffu));
            uint       state    = axis == first ? trend.fast : (axis == first + 1u ? trend.noise : 0u);
            vec3       previous = inherit ? HybridUnpackSignedRGBE(sums.w) : CacheUnpack(old);
            vec3       current  = vec3(sums.xyz) / (kWorldScale * float(samples));
            // Directional records retain the sampling ordinal; preserve maturity when it wraps in a long-lived hot cell.
            uint count = old.z + samples;
            if (count < old.z)
            {
                count = max(count, 128u);
            }
            result = uvec4(CachePack(max(mix(previous, current, 1.0 / float(age)), vec3(0))), count, age | (state << 16u));
        }
        cacheResolved[address]     = result;
        cacheAccumulation[address] = uvec4(0);
    }
    worldCells[slot] = WorldCellState(0u, worldCache.schedule.x, 0u);
}
