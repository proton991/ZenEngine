#ifndef ZEN_PROBE_CACHE_ATLAS
#define ZEN_PROBE_CACHE_ATLAS
#ifndef PROBE_CACHE_ATLAS_ACCESS
#    define PROBE_CACHE_ATLAS_ACCESS readonly
#endif
// RGB and depth share four half floats. The low depth nibble records both classes seen
// during this texel's lifetime and the saturated surface sample count used for depth blending.
const uint kCacheSurface = 1u;
const uint kCacheSky     = 2u;
layout(std430, set = 1, binding = 157) PROBE_CACHE_ATLAS_ACCESS buffer ProbeCacheAtlas
{
    uvec2 cacheAtlas[];
};
vec4 ProbeCacheUnpack(uvec2 packed)
{
    return vec4(unpackHalf2x16(packed.x), unpackHalf2x16(packed.y & 0xfff0ffffu));
}
uint ProbeCacheTexel(uint slot, uvec2 cell)
{
    return slot * 256u + cell.y * 16u + cell.x;
}
#endif
