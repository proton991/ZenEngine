uint ProbeRecordSlot(uint index, uint ray, uint batch)
{
    return (batch * screenProbe.grid.w + index) * uint(ZEN_SCREEN_PROBE_RAYS) + ray;
}
// One six-word record per recorded sample: flags (with the geometry index in bits 8-31), then
// instance, primitive and packed barycentrics of a recorded hit, or the radiance of a resolved
// sample; then the sample direction and its probability density. Zero flags mark a sample still
// to be traced. Slots without a sample this frame are never read.
const uint kHitRecorded = 1u, kHitResolved = 2u, kHitSurface = 4u, kHitValid = 8u;
// A surface path which escapes stores separate packed sky and surface radiance, then its sky transmittance.
const uint kHitTransmittedSky = 16u;
#if defined(SCREEN_PROBE_SAMPLE_HITS)
#    define SCREEN_PROBE_HITS_ACCESS writeonly
#elif defined(SCREEN_PROBE_HITS_READ) || defined(SCREEN_PROBE_PREFILTER_HITS)
#    define SCREEN_PROBE_HITS_ACCESS readonly
#else
#    define SCREEN_PROBE_HITS_ACCESS
#endif
layout(std430, set = 1, binding = 97) SCREEN_PROBE_HITS_ACCESS buffer ScreenProbeHits
{
    uint probeHits[];
};
#if defined(SCREEN_PROBE_SHADE_FAST)
layout(std430, set = 1, binding = 159) buffer ScreenProbeMissArgs
{
    uvec4 probeMissArgs;
};
layout(std430, set = 1, binding = 160) writeonly buffer ScreenProbeMissList
{
    uint probeMissList[];
};
#elif defined(SCREEN_PROBE_SHADE_MISS)
layout(std430, set = 1, binding = 159) readonly buffer ScreenProbeMissArgs
{
    uvec4 probeMissArgs;
};
layout(std430, set = 1, binding = 160) readonly buffer ScreenProbeMissList
{
    uint probeMissList[];
};
#endif
uint ProbeRecordAddress(uint slot)
{
    return slot * uint(ZEN_SCREEN_PROBE_HIT_WORDS);
}
#if !defined(SCREEN_PROBE_HITS_READ) && !defined(SCREEN_PROBE_PREFILTER_HITS)
void ProbeWriteResolved(uint address, vec3 radiance, bool surface, bool valid)
{
    probeHits[address]      = kHitResolved | (surface ? kHitSurface : 0u) | (valid ? kHitValid : 0u);
    probeHits[address + 1u] = floatBitsToUint(radiance.r);
    probeHits[address + 2u] = floatBitsToUint(radiance.g);
    probeHits[address + 3u] = floatBitsToUint(radiance.b);
}
#endif
#ifndef SCREEN_PROBE_SAMPLE_HITS
// Direction and density of a recorded sample.
vec4 ProbeHitSample(uint address)
{
    return vec4(DecodeGBufferNormal(unpackUnorm2x16(probeHits[address + 4u])), uintBitsToFloat(probeHits[address + 5u]));
}
vec3 ProbeHitRadiance(uint address)
{
    return uintBitsToFloat(uvec3(probeHits[address + 1u], probeHits[address + 2u], probeHits[address + 3u]));
}
#endif
