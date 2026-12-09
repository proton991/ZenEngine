#ifndef ZEN_WORLD_CACHE
#define ZEN_WORLD_CACHE
#include "world_cache_data.glsl"
// Six directional records of indirect irradiance/pi (sky and bounce), then six of direct irradiance/pi from the scene's
// lights. The optional last record holds only the indirect part along the cell's shading normal, which seeds
// disoccluded pixel histories (WorldIndirect).
#define WORLD_DIRECT_RECORD 6u
#define WORLD_AUX_RECORD    12u
#define WORLD_SEED_RECORD   WORLD_AUX_RECORD
#define GI_CACHE_RECORDS    max(12u, worldCache.lightCount.y)
// Screen probes use the optional thirteenth record for incident power from the
// dominant compact sky tile. Pixel histories use this slot for their seed instead.
#define WORLD_HAS_SKY_SOURCE ((worldCache.schedule.w & 4u) != 0u)
#define WORLD_HAS_SEED       (GI_CACHE_RECORDS >= 13u && !WORLD_HAS_SKY_SOURCE)
#define WORLD_NORMAL_RECORD 13u
#include "../Common/gbuffer.glsl"
#include "gi_radiance_cache.glsl"
// Direct illumination reacts within a short window following a lighting or geometry edit.
const uint kWorldDirectHistory = 4u;
struct WorldCellState
{
    uint samples;
    uint lastSample;
    uint historyWeight; // inherited resolve age for a new cell, then effective diffuse sample count
    uint batchPeak;    // largest indirect path weight in the current resolve batch, float bits
    uint historyPeak;  // largest weight contributing to the accumulated irradiance
};
#ifdef GI_CACHE_WRITE
layout(std430, set = 1, binding = 76) buffer WorldCacheCells
#else
layout(std430, set = 1, binding = 76) readonly buffer WorldCacheCells
#endif
{
    WorldCellState worldCells[];
};
// Bound spatial variation from inverse-square light sources. Camera distance
// alone can put an entire bright reflector in one cell when seen across a room.
int WorldLevel(vec3 position)
{
    int   level          = CacheLevel(position, giCache.camera.xyz);
    float footprint      = 8.0 * CacheCellSize(level);
    float nearestSquared = footprint * footprint;
    for (uint i = 0u; i < worldCache.lightCount.x; ++i)
    {
        vec3 delta     = worldCache.localLights[i].xyz - position;
        nearestSquared = min(nearestSquared, dot(delta, delta));
    }
    if (nearestSquared < footprint * footprint)
    {
        // Scene lighting clamps squared distance at 1e-6 inside a light.
        float baseFootprint = 8.0 * giCache.grid.x;
        int   localLevel    = int(floor(.5 * log2(max(nearestSquared, 1e-6) / (baseFootprint * baseFootprint))));
        level               = min(level, max(localLevel, -4));
    }
    return level;
}
uint WorldFind(vec3 position, vec3 geometric, int level, ivec3 offset)
{
    ivec3 cell = ivec3(floor(position / CacheCellSize(level))) + offset;
    return CacheFind(CacheSpatialKey(cell, CacheNormalBin(geometric), level));
}
vec3 WorldEvaluateRecords(uint slot, vec3 geometric, vec3 normal, uint firstSet, uint lastSet, out bool found)
{
    vec3 value = vec3(0);
    found      = false;
    if (slot != 0xffffffffu)
    {
        vec3 total[3], moment[3];
        vec3 ambient = vec3(1e30), axial = vec3(0);
        for (uint axis = 0u; axis < 3u; ++axis)
        {
            // Each face stores independent measurements of direct and indirect irradiance.
            vec3 a = vec3(0), b = vec3(0);
            for (uint set = firstSet; set <= lastSet; set += WORLD_DIRECT_RECORD)
            {
                uvec4 positive  = cacheResolved[slot * GI_CACHE_RECORDS + set + axis * 2u];
                uvec4 negative  = cacheResolved[slot * GI_CACHE_RECORDS + set + axis * 2u + 1u];
                a              += positive.z != 0u ? CacheUnpack(positive) : vec3(0);
                b              += negative.z != 0u ? CacheUnpack(negative) : vec3(0);
                found           = found || positive.z != 0u || negative.z != 0u;
            }
            total[axis]   = a + b;
            moment[axis]  = a - b;
            axial        += moment[axis] * geometric[axis];
            // The six face measurements bound the common uniform hemisphere.
            // A collimated component contributes nothing to its three opposite faces.
            float pa = .25 * (1.0 + geometric[axis]), pb = .25 * (1.0 - geometric[axis]);
            if (pa > 0.0)
            {
                ambient = min(ambient, a / pa);
            }
            if (pb > 0.0)
            {
                ambient = min(ambient, b / pb);
            }
        }
        ambient         = min(ambient, 2.0 * max(axial, vec3(0)));
        float alignment = dot(geometric, normal);
        vec3  tangent   = normal - geometric * alignment;
        vec3  projected = vec3(0), spread = vec3(0);
        for (uint axis = 0u; axis < 3u; ++axis)
        {
            vec3 directed  = moment[axis] - .5 * ambient * geometric[axis];
            projected     += directed * normal[axis];
            // Opposed residual contributions have zero first moment. Their
            // angular spread vanishes along the geometric hemisphere normal.
            spread += max(total[axis] - .5 * ambient - abs(directed), vec3(0)) * (tangent[axis] * tangent[axis]);
        }
        value = .25 * (1.0 + alignment) * ambient + max(projected, vec3(0)) + .5 * spread;
    }
    return max(value, vec3(0));
}
vec3 WorldEvaluate(uint slot, vec3 geometric, vec3 normal, bool includeDirect, out bool found)
{
    return WorldEvaluateRecords(slot, geometric, normal, 0u, includeDirect ? WORLD_DIRECT_RECORD : 0u, found);
}
vec3 WorldEvaluate(uint slot, vec3 geometric, vec3 normal, out bool found)
{
    return WorldEvaluate(slot, geometric, normal, true, found);
}
// Reconstruct incoming radiance on the surface before it enters another bounce.
// A cell stores an area mean; nearest-cell feedback broadcasts the noise of
// one record to every path that lands anywhere in that footprint.
// Each path reads one bilinear tap, chosen per axis with its tent weight, so its
// expected value is the bilinear reconstruction. A neighbor costs up to four
// hash probes; this way a path pays for at most one instead of three.
// A missing neighbor's weight stays with the center cell.
struct WorldSurfaceFootprint
{
    ivec3 axes;
    vec2  phase;
    float height;
};
WorldSurfaceFootprint WorldFootprint(vec3 position, vec3 geometric, int level)
{
    int   z        = int(CacheNormalBin(geometric) / 2u);
    ivec3 axes     = ivec3((z + 1) % 3, (z + 2) % 3, z);
    vec3  fraction = fract(position / CacheCellSize(level));
    return WorldSurfaceFootprint(axes, vec2(fraction[axes.x], fraction[axes.y]) - 0.5, fraction[z]);
}
vec3 WorldSurfaceTap(vec3                  position,
                     vec3                  geometric,
                     vec3                  normal,
                     int                   level,
                     WorldSurfaceFootprint footprint,
                     vec3                  centerValue,
                     ivec2                 corner,
                     bool                  includeDirect,
                     inout uint            sampledSlot)
{
    int   x = footprint.axes.x, y = footprint.axes.y, z = footprint.axes.z;
    vec2  phase  = footprint.phase;
    ivec2 step   = ivec2(sign(phase));
    vec3  value  = centerValue;
    if (any(notEqual(corner, ivec2(0))))
    {
        ivec3 offset = ivec3(0);
        offset[x]    = corner.x * step.x;
        offset[y]    = corner.y * step.y;
        // Intersect this receiver's tangent plane with the neighboring column.
        vec2 shift = vec2(offset[x], offset[y]) - phase;
        offset[z]  = int(floor(footprint.height - dot(vec2(geometric[x], geometric[y]), shift) / geometric[z]));
        bool found;
        uint neighbor   = WorldFind(position, geometric, level, offset);
        vec3 irradiance = WorldEvaluate(neighbor, geometric, normal, includeDirect, found);
        if (found)
        {
            sampledSlot = neighbor;
            value       = irradiance;
        }
    }
    return value;
}
// A separable cubic B-spline integrates neighboring surface cells. Keep the covered
// kernel mass so a first observation at its edge cannot light the entire receiver.
vec4 WorldFilteredIrradiance(vec3 position, vec3 geometric, vec3 normal, int level, bool poolObservations, float sourceCosine)
{
    WorldSurfaceFootprint footprint = WorldFootprint(position, geometric, level);
    ivec3                 axes      = footprint.axes;
    vec4                  value     = vec4(0);
    float                 varianceWeight = 0.0;
    ivec2                 base      = ivec2(floor(footprint.phase));
    for (int j = -1; j <= 2; ++j)
    {
        for (int i = -1; i <= 2; ++i)
        {
            ivec2 cell  = base + ivec2(i, j);
            vec2  delta = vec2(cell) - footprint.phase;
            ivec3 offset;
            offset[axes.x] = cell.x;
            offset[axes.y] = cell.y;
            offset[axes.z] =
                int(floor(footprint.height - dot(vec2(geometric[axes.x], geometric[axes.y]), delta) / geometric[axes.z]));
            uint slot = WorldFind(position, geometric, level, offset);
            bool found;
            vec3 tap = WorldEvaluate(slot, geometric, normal, false, found);
            if (found)
            {
                vec2  r       = abs(delta);
                vec2  tail    = 2.0 - r;
                vec2  weight  = mix(tail * tail * tail, 4.0 + r * r * (3.0 * r - 6.0), lessThan(r, vec2(1.0)));
                float count   = float(min(cacheResolved[slot * GI_CACHE_RECORDS].z, worldCells[slot].historyWeight));
                float samples = count;
                // For nonnegative contributions, sum(w)/max(w) is a lower bound on the
                // effective sample count sum(w)^2/sum(w^2). A rare bright path must not
                // give a camera-visible cell the confidence of many comparable observations.
                float peak = uintBitsToFloat(worldCells[slot].historyPeak);
                float mean = dot(tap, vec3(.2126, .7152, .0722));
                if (peak > 0.0)
                {
                    samples *= min(mean / peak, 1.0);
                }
                // Each cubic axis sums to six. Reserve one observation of prior
                // irradiance so the first ray in an empty cell enters continuously.
                float spatial = weight.x * weight.y / 36.0;
                float w       = spatial * samples / (1.0 + samples);
                if (poolObservations)
                {
                    // Do not change relative surface weights according to how bright their paths were.
                    if (WORLD_HAS_SKY_SOURCE && sourceCosine > 0.0)
                    {
                        vec3 sourcePower = CacheUnpack(cacheResolved[slot * GI_CACHE_RECORDS + WORLD_AUX_RECORD]);
                        tap              = max(tap - sourceCosine * sourcePower, vec3(0));
                    }
                    w               = spatial * count / (1.0 + count);
                    varianceWeight += w * w / max(samples, 1.0);
                }
                value += w * vec4(tap, 1.0);
            }
        }
    }
    if (poolObservations && value.a > 0.0)
    {
        // Variance of an interpolated mean is proportional to sum(w*w/n)/sum(w)^2.
        float effectiveSamples = value.a * value.a / max(varianceWeight, 1e-20);
        // Keep missing spatial support available for the parent level or the continuation.
        value *= effectiveSamples / (1.0 + effectiveSamples);
    }
    return value;
}
// Two uniforms, independent of the path's other decisions, select one feedback tap.
vec2 WorldFeedbackSelection(uint seed)
{
    return vec2(uvec2(HybridHash(seed ^ 0x7f4a7c15u), HybridHash(seed ^ 0x94d049bbu)) >> 8u) / 16777216.0;
}
// `found`: the receiver's own cell has a record. `usable`: it or its parent has one.
vec3 WorldLookup(vec3     position,
                 vec3     geometric,
                 vec3     normal,
                 bool     feedback,
                 vec2     selection,
                 bool     includeDirect,
                 out bool found,
                 out bool usable,
                 out uint sampledSlot)
{
    int  level  = WorldLevel(position);
    uint slot   = WorldFind(position, geometric, level, ivec3(0));
    vec3 value  = WorldEvaluate(slot, geometric, normal, includeDirect, found);
    sampledSlot = slot;
    usable      = found;
    if (found && feedback && giCache.grid.z > 0.0)
    {
        WorldSurfaceFootprint footprint = WorldFootprint(position, geometric, level);
        ivec2                 corner    = ivec2(lessThan(selection, abs(footprint.phase)));
        value = WorldSurfaceTap(position, geometric, normal, level, footprint, value, corner, includeDirect, sampledSlot);
    }
    if (!found)
    {
        uint parent = WorldFind(position, geometric, level + 1, ivec3(0));
        sampledSlot = parent;
        value       = WorldEvaluate(parent, geometric, normal, includeDirect, usable);
    }
    return value;
}
vec3 WorldLookup(vec3     position,
                 vec3     geometric,
                 vec3     normal,
                 bool     feedback,
                 vec2     selection,
                 out bool found,
                 out bool usable,
                 out uint sampledSlot)
{
    return WorldLookup(position, geometric, normal, feedback, selection, true, found, usable, sampledSlot);
}
vec4 WorldLookupFilteredIndirect(vec3 position, vec3 geometric, vec3 normal, bool poolObservations, float sourceCosine)
{
    int level = WorldLevel(position);
    vec4 field = WorldFilteredIrradiance(position, geometric, normal, level, poolObservations, sourceCosine);
    if (field.a < 1.0)
    {
        field += max(1.0 - field.a, 0.0)
               * WorldFilteredIrradiance(position, geometric, normal, level + 1, poolObservations, sourceCosine);
    }
    return field;
}
vec4 WorldLookupFilteredIndirect(vec3 position, vec3 geometric, vec3 normal)
{
    return WorldLookupFilteredIndirect(position, geometric, normal, false, 0.0);
}
vec3 WorldLookup(vec3 position, vec3 geometric, vec3 normal, bool feedback, vec2 selection, out bool found, out bool usable)
{
    uint sampledSlot;
    return WorldLookup(position, geometric, normal, feedback, selection, found, usable, sampledSlot);
}
vec3 WorldLookup(vec3 position, vec3 geometric, vec3 normal, out bool found, out bool usable)
{
    return WorldLookup(position, geometric, normal, false, vec2(0), found, usable);
}
vec3 WorldLookup(vec3 position, vec3 geometric, vec3 normal, out bool found)
{
    bool usable;
    return WorldLookup(position, geometric, normal, found, usable);
}
vec3 WorldLookup(vec3 position, vec3 geometric, vec3 normal)
{
    bool found;
    return WorldLookup(position, geometric, normal, found);
}
#ifdef WRC_LIGHTING_WRITE
// One in 64 first-hit probe samples across the hardware and field traversal paths.
void WorldCountProbe(uint seed, vec3 position, vec3 normal, bool exact, bool usable)
{
    if ((seed & 63u) == 0u)
    {
        if (exact)
        {
            atomicAdd(cacheStats.x, 1u);
        }
        else
        {
            atomicAdd(cacheStats.y, 1u);
            if (usable)
            {
                atomicAdd(lookupCounts.x, 1u);
            }
            else if (WorldFind(position, normal, WorldLevel(position), ivec3(0)) == 0xffffffffu)
            {
                atomicAdd(lookupCounts.y, 1u);
            }
            else
            {
                atomicAdd(lookupCounts.z, 1u);
            }
        }
    }
}
#endif
// Indirect irradiance/pi of the receiver's own cell along the sampled shading normals, without the
// cell's direct light. The seed becomes available once enough observations have resolved.
bool WorldIndirect(vec3 position, vec3 geometric, vec3 normal, uint minimumUpdates, out vec3 value, out bool parent)
{
    bool found = false;
    value      = vec3(0);
    parent     = false;
    if (WORLD_HAS_SEED)
    {
        int level = WorldLevel(position);
        for (int offset = 0; offset < 2 && !found; ++offset)
        {
            uint slot = WorldFind(position, geometric, level + offset, ivec3(0));
            if (slot != 0xffffffffu)
            {
                uvec4 record = cacheResolved[slot * GI_CACHE_RECORDS + WORLD_SEED_RECORD];
                found        = record.z >= minimumUpdates;
                parent       = found && offset != 0;
                value        = found ? CacheUnpack(record) : vec3(0);
            }
        }
    }
    return found;
}
bool WorldIndirect(vec3 position, vec3 geometric, vec3 normal, uint minimumUpdates, out vec3 value)
{
    bool parent;
    return WorldIndirect(position, geometric, normal, minimumUpdates, value, parent);
}
#endif
