#ifndef ZEN_PROBE_CACHE_LOOKUP
#define ZEN_PROBE_CACHE_LOOKUP
#include "probe_cache.glsl"
#include "probe_cache_atlas.glsl"

float ProbeCacheCornerWeight(ivec3 offset, vec3 fraction)
{
    vec3 weights = mix(1.0 - fraction, fraction, vec3(offset));
    return weights.x * weights.y * weights.z;
}
// The mean of the bin's four cache cells, trilinearly interpolated across traced probes.
// Keep the fine luminances as well so optional sub-texel sampling uses the same data.
vec3 ProbeCacheGuideSubcells(vec3 position, uint bin, out vec4 subcellLuma, out bool valid)
{
    uint  level;
    ivec3 base;
    vec3  fraction;
    subcellLuma = vec4(0);
    vec3  value = vec3(0);
    float total = 0.0;
    if (ProbeCacheFootprint(position, level, base, fraction))
    {
        uvec2 first = 2u * uvec2(bin & 7u, bin >> 3u);
        for (uint corner = 0u; corner < 8u; ++corner)
        {
            ivec3 offset = ProbeCacheCorner(corner);
            uint  slot   = ProbeCacheSlot(base + offset, level);
            if (slot != kCacheInvalid)
            {
                float weight = ProbeCacheCornerWeight(offset, fraction);
                for (uint sub = 0u; sub < 4u; ++sub)
                {
                    uvec2 cell        = first + uvec2(sub & 1u, sub >> 1u);
                    vec3  rgb         = weight * ProbeCacheUnpack(cacheAtlas[ProbeCacheTexel(slot, cell)]).rgb;
                    subcellLuma[sub] += dot(rgb, vec3(.2126, .7152, .0722));
                    value            += rgb;
                }
                total += weight;
            }
        }
    }
    valid        = total > 0.0;
    subcellLuma /= max(total, 1e-20);
    return value * (.25 / max(total, 1e-20));
}
vec3 ProbeCacheGuide(vec3 position, uint bin, out bool valid)
{
    vec4 subcellLuma;
    return ProbeCacheGuideSubcells(position, bin, subcellLuma, valid);
}
#ifdef PROBE_CACHE_FAR
// Octahedral edges mirror the coordinate along the edge when crossing into the neighbouring chart.
uvec2 ProbeCacheWrapCell(ivec2 cell)
{
    if (cell.x < 0 || cell.x >= 16)
    {
        cell.x = cell.x < 0 ? -1 - cell.x : 31 - cell.x;
        cell.y = 15 - cell.y;
    }
    if (cell.y < 0 || cell.y >= 16)
    {
        cell.y = cell.y < 0 ? -1 - cell.y : 31 - cell.y;
        cell.x = 15 - cell.x;
    }
    return uvec2(cell);
}
// Use bilinear taps from the same signal. An absent or mixed tap leaves its
// probability for exact continuation instead of spreading it among its neighbours.
void ProbeCacheTap(uint slot, vec2 point, uint tap, out float weight, out uint category, out vec4 value)
{
    ivec2 offset  = ivec2(tap & 1u, tap >> 1u);
    vec2  weights = mix(1.0 - fract(point), fract(point), vec2(offset));
    weight        = weights.x * weights.y;
    uvec2 texel   = ProbeCacheWrapCell(ivec2(floor(point)) + offset);
    uvec2 packed  = cacheAtlas[ProbeCacheTexel(slot, texel)];
    value         = ProbeCacheUnpack(packed);
    category      = (packed.y >> 16u) & 3u;
}
#    ifdef SCREEN_PROBE_LUMEN
// The distance along the ray to the surface the last ProbeCacheFar call reprojected: its corners' sphere hits, weighted
// by their surface mass. The Lumen probes' spatial filter takes it as a cache surface read's hit distance.
float probeCacheSurfaceDistance;
#    endif
vec3 ProbeCacheFar(vec3     position,
                   vec3     direction,
                   uint     level,
                   ivec3    base,
                   vec3     fraction,
                   float    handoff,
                   float    draw,
                   out bool valid,
                   out bool surface)
{
    vec4 sky = vec4(0), reflected = vec4(0);
    vec2 initial = EncodeGBufferNormal(direction) * 16.0 - .5;
#    ifdef SCREEN_PROBE_LUMEN
    vec2 surfaceDistance = vec2(0);
#    endif
    for (uint corner = 0u; corner < 8u; ++corner)
    {
        ivec3 offset  = ProbeCacheCorner(corner);
        float spatial = ProbeCacheCornerWeight(offset, fraction);
        uint  slot    = ProbeCacheSlot(base + offset, level);
        if (slot != kCacheInvalid && spatial > 0.0)
        {
            vec3  delta          = position - ProbeCacheCenter(slot).xyz;
            float axial          = dot(delta, direction);
            float perpendicular2 = max(dot(delta, delta) - axial * axial, 0.0);
            float radiusSum = 0.0, surfaceMass = 0.0;
            for (uint tap = 0u; tap < 4u; ++tap)
            {
                uint  category;
                float angular;
                vec4  value;
                ProbeCacheTap(slot, initial, tap, angular, category, value);
                if (category == kCacheSky)
                {
                    sky += spatial * angular * vec4(value.rgb, 1.0);
                }
                else if (category == kCacheSurface)
                {
                    // Reject each occluded tap before averaging its sphere radius.
                    float radius2 = value.w * value.w;
                    if (radius2 >= perpendicular2 && sqrt(max(radius2 - perpendicular2, 0.0)) - axial >= handoff)
                    {
                        radiusSum   += angular * value.w;
                        surfaceMass += angular;
                    }
                }
            }
            if (surfaceMass > 0.0)
            {
                float radius    = radiusSum / surfaceMass;
                float distance  = sqrt(max(radius * radius - perpendicular2, 0.0)) - axial;
                vec3  projected = normalize(delta + direction * distance);
                vec2  point     = EncodeGBufferNormal(projected) * 16.0 - .5;
#    ifdef SCREEN_PROBE_LUMEN
                surfaceDistance += spatial * surfaceMass * vec2(distance, 1.0);
#    endif
                for (uint tap = 0u; tap < 4u; ++tap)
                {
                    uint  category;
                    float angular;
                    vec4  value;
                    ProbeCacheTap(slot, point, tap, angular, category, value);
                    float axialHit = dot(projected * value.w - delta, direction);
                    if (category == kCacheSurface && axialHit >= handoff)
                    {
                        float confidence  = 1.0 / (1.0 + abs(axialHit - distance) / ProbeCacheWidth(level));
                        reflected        += spatial * surfaceMass * angular * confidence * vec4(value.rgb, 1.0);
                    }
                }
            }
        }
    }
#    ifdef SCREEN_PROBE_LUMEN
    probeCacheSurfaceDistance = surfaceDistance.x / max(surfaceDistance.y, 1e-20);
#    endif
    // Each signal gets its original interpolation mass in expectation. Unassigned
    // probability traces the actual scene along the original direction and PDF.
    surface       = draw >= sky.a;
    valid         = draw < sky.a + reflected.a;
    vec4 selected = surface ? reflected : sky;
    return selected.rgb / max(selected.a, 1e-20);
}
#endif
#endif
