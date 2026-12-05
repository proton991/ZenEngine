#define GI_CACHE_WRITE
#define WRC_LIGHTING_WRITE
#define WORLD_CACHE_UPDATE
#include "hybrid_guides.glsl"
#include "world_cache.glsl"
#include "world_cache_accumulate.glsl"
#include "world_cache_path.glsl"
layout(set = 1, binding = 7) uniform samplerCube coneEnvironmentMap;
#ifdef HYBRID_FIELD_TRAVERSAL
#    include "native_field.glsl"
#else
#    define HYBRID_RECORDED_HIT_SHADING
#    include "hybrid_provider.glsl"
#    include "ray_hit_lighting.glsl"
#    include "ray_hit_bounce.glsl"
#    include "ray_optical_interface.glsl"
#endif
#include "world_cache_sampling.glsl"
layout(push_constant) uniform WorldBounce
{
    uint bounce;
};
layout(local_size_x = 8, local_size_y = 8) in;
// Importance across the six records depends on incident power. The cosine
// projection for each signed axis is applied only after selecting the light.
vec3 WorldSampleLight(vec3 position, vec3 geometric, uint seed, out vec3 direction)
{
    vec3 radiance = vec3(0);
    direction     = vec3(0);
    float sum = 0.0, selectedWeight = 0.0;
    int   chosen = -1;
    for (int i = 0; gi.lighting.x != 0.0 && i <= int(sceneUbo.lightInfo.x); ++i)
    {
        SceneLight light = i == int(sceneUbo.lightInfo.x) ? sceneUbo.cameraLight : sceneUbo.lights[i];
        vec3       axis;
        float      distance;
        vec3       power  = EvaluateLight(light, position, axis, distance);
        float      w      = dot(geometric, axis) > 0.0 ? HybridLuminance(power) : 0.0;
        sum              += w;
        if (w > 0.0 && float(HybridHash(seed ^ uint(i)) >> 8u) / 16777216.0 * sum < w)
        {
            chosen         = i;
            selectedWeight = w;
            radiance       = power;
            direction      = axis;
        }
    }
    if (chosen >= 0)
    {
        SceneLight light      = chosen == int(sceneUbo.lightInfo.x) ? sceneUbo.cameraLight : sceneUbo.lights[chosen];
        vec3       visibility = vec3(1.0);
        if (gi.limits.z > .5 && (chosen == int(sceneUbo.lightInfo.x) || light.coneShadow.z > 0.0))
        {
#ifdef HYBRID_FIELD_TRAVERSAL
            visibility = vec3(NativeFieldVisibility(position, geometric, light));
#else
            visibility = HardwareLightTransmittance(position, geometric, light);
#endif
        }
        radiance *= visibility * (sum / (HYBRID_PI * selectedWeight));
        if (any(greaterThan(visibility, vec3(0.0))) && light.directionType.w > .5)
        {
            float distance = length(light.positionRange.xyz - position);
            uint  word     = (floatBitsToUint(distance) & 0xffff0000u)
                           | (packUnorm4x8(vec4(EncodeGBufferNormal(-direction), 0, 0)) & 0xffffu);
            atomicMin(nextLightFootprint[chosen / 4][chosen % 4], word);
        }
    }
    return radiance;
}
vec3 WorldSkyRadiance(vec3 direction)
{
    return textureLod(coneEnvironmentMap, EnvironmentDirection(direction), 0).rgb
         * (sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y);
}
#ifndef HYBRID_FIELD_TRAVERSAL
vec3 WorldHitReflectance(HybridRayResult hit, vec3 view, out vec3 normal, out vec3 emission, out vec4 cacheNormal)
{
    bool flipped;
    normal = RayHitVertexNormal(hit, vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics), flipped);
    return RayHitBounceReflectance(hit, LoadRayHitMaterial(hit.triangle.z), normal, view, emission, cacheNormal);
}
// One continuation supplies the missing reflected and escaped radiance at an uncached vertex.
vec3 WorldMissIndirect(HybridRayResult surface, vec4 cacheNormal, uint seed)
{
    float weight;
    vec3  direction = WorldSampleDirection(surface.normal, WorldDirectionSample(kNoWorldCell, 0u, seed), true, weight);
    float cosine    = max(dot(cacheNormal.xyz, direction), 0.0);
    vec3  radiance  = vec3(0);
    if (cosine > 0.0 && dot(surface.normal, direction) > 0.0)
    {
        vec3           origin     = HybridTraceOrigin(surface.position, surface.normal, 0.0);
        vec3           throughput = vec3(1.0);
        RayMediumState media;
        BeginRayMedia(media);
        bool dispersive = false;
        for (uint layer = 0u; layer <= kRayContinuationLimit; ++layer)
        {
            HybridRayResult hit = HardwareTraceRay(origin, direction, 1e20, true);
            if (!hit.hit)
            {
                if (hit.valid)
                {
                    radiance += throughput * WorldSkyRadiance(direction);
                }
                break;
            }
            float distance  = length(hit.position - origin);
            throughput     *= RayMediumAttenuation(media.materials[media.depth], distance);
            vec3     normal, emission;
            vec4     nextNormal;
            Material material    = LoadRayHitMaterial(hit.triangle.z);
            vec3     reflectance = WorldHitReflectance(hit, -direction, normal, emission, nextNormal);
            float    coverage;
            vec3     transmission;
            bool continues  = RayLayerContinuation(hit.triangle, hit.barycentrics, material, direction, coverage, transmission);
            vec3 irradiance = vec3(0);
            if (any(greaterThan(reflectance, vec3(0))))
            {
                bool exact, usable;
                irradiance = WorldLookup(hit.position, hit.normal, nextNormal.xyz, exact, usable) * nextNormal.w;
                if (!usable)
                {
                    vec3 axis;
                    vec3 power = WorldSampleLight(hit.position, hit.normal, HybridHash(seed ^ 0xe1172cd5u ^ layer), axis);
                    irradiance = power * max(dot(nextNormal.xyz, axis), 0.0) * nextNormal.w;
                }
            }
            radiance += throughput * coverage * (emission + reflectance * irradiance);
            if (!kTraceMaterialLayers || !continues || layer == kRayContinuationLimit)
            {
                break;
            }
            uint crossing  = RayLayerCrossing(continues, coverage, material, hit.triangle, direction);
            bool reflected = AdvanceRayInterface(crossing, hit.triangle.z, hit.normal, transmission,
                                                 layer == 0u ? distance : 0.0, 1, media, direction, throughput, dispersive);
            if (all(lessThanEqual(throughput, vec3(1e-4))))
            {
                break;
            }
            origin = HybridTraceOrigin(hit.position, reflected ? hit.normal : -hit.normal, 0.0);
        }
    }
    return radiance * (cosine * cacheNormal.w * weight);
}
#endif
void main()
{
    uvec2 tile  = gl_GlobalInvocationID.xy;
    uint  size  = worldCache.schedule.y;
    uvec2 tiles = (uvec2(textureSize(receiverDepth, 0)) + size - 1u) / size;
    if (any(greaterThanEqual(tile, tiles)))
    {
        return;
    }
    uint      index = tile.x + tile.y * tiles.x;
    WorldPath path  = paths[index];
    uint      seed  = HybridHash(index ^ HybridHash(worldCache.schedule.x) ^ HybridHash(bounce));
    // A sky proposal below the receiver contributes zero transport but its direct-light
    // observation still belongs to the cell. Both share the count taken in WorldStart.
    if (bounce == 0u && (path.state.w == kIncludesReceiver || path.state.x != kNoWorldCell))
    {
        vec3 geometric = DecodeGBufferNormal(unpackUnorm2x16(floatBitsToUint(path.origin.w)));
        vec3 axis;
        vec3 power = WorldSampleLight(path.origin.xyz, geometric, seed ^ 0x77254u, axis);
        WorldProjectDirect(path.state.x, axis, power);
    }
    if (path.state.w != kDead)
    {
#ifdef HYBRID_FIELD_TRAVERSAL
        vec3            originNormal = DecodeGBufferNormal(unpackUnorm2x16(floatBitsToUint(path.origin.w)));
        HybridRayResult hit          = NativeTraceRay(path.origin.xyz, originNormal, path.ray.xyz, 1e20, true);
#else
        HybridRayResult hit = MakeHybridRayResult(path.hit.x != 0xffffffffu, vec3(0), vec3(0), ivec3(-1), true);
        if (hit.hit)
        {
            hit.triangle     = RayTriangle(path.hit.x, path.hit.y, path.hit.z);
            hit.barycentrics = unpackUnorm2x16(path.hit.w);
            RaySurfaceGeometry(hit.triangle, RayVertexIndices(hit.triangle), hit.barycentrics, hit.position, hit.normal);
            if (dot(hit.normal, path.ray.xyz) > 0.0)
            {
                hit.normal = -hit.normal;
            }
        }
#endif
        vec3 emission = vec3(0), reflectance = vec3(0), normal = hit.normal;
        vec3 incoming    = vec3(0);
        vec3 skyIncoming = !hit.hit && hit.valid ? WorldSkyRadiance(path.ray.xyz) : vec3(0);
        vec3 throughput  = vec3(1.0);
        uint ordinal     = 0u;
        uint nextSlot    = kNoWorldCell;
        bool extend      = hit.hit && hit.valid && path.state.w != kTerminal;
#ifndef HYBRID_FIELD_TRAVERSAL
        vec3           direction = path.ray.xyz;
        RayMediumState media;
        BeginRayMedia(media);
        bool dispersive = false;
        // Continue past transmissive and partial-alpha-blend layers without polluting opaque world-cache cells.
        for (uint layer = 0u; kTraceMaterialLayers && layer <= kRayContinuationLimit && hit.hit && hit.valid; ++layer)
        {
            Material mat = LoadRayHitMaterial(hit.triangle.z);
            float    layerCoverage;
            vec3     layerTrans;
            bool continues = RayLayerContinuation(hit.triangle, hit.barycentrics, mat, direction, layerCoverage, layerTrans);
            if (!continues)
            {
                break;
            }
            vec3 layerNormal, layerEmission;
            vec4 layerCacheNormal;
            vec3 layerReflect = WorldHitReflectance(hit, -direction, layerNormal, layerEmission, layerCacheNormal);
            vec3 layerLight   = vec3(0.0);
            if (any(greaterThan(layerReflect, vec3(0.0))))
            {
                bool exact, usable;
                layerLight = WorldLookup(hit.position, hit.normal, layerCacheNormal.xyz, true,
                                         WorldFeedbackSelection(seed ^ layer), exact, usable)
                           * layerCacheNormal.w;
                if (!usable)
                {
                    vec3 axis;
                    vec3 power = WorldSampleLight(hit.position, hit.normal, seed ^ (layer * 0x9e3779b9u), axis);
                    layerLight = power * max(dot(layerCacheNormal.xyz, axis), 0.0) * layerCacheNormal.w;
                }
            }
            incoming += throughput * layerCoverage * (layerEmission + layerReflect * layerLight);
            if (layer == kRayContinuationLimit)
            {
                // Account for the surface reached by the last allowed segment without
                // inserting a transparent interface into the opaque irradiance cache.
                hit.valid = false;
                hit.hit   = false;
                extend    = false;
                break;
            }
            uint crossing  = RayLayerCrossing(continues, layerCoverage, mat, hit.triangle, direction);
            bool reflected = AdvanceRayInterface(crossing, hit.triangle.z, hit.normal, layerTrans,
                                                 layer == 0u ? length(hit.position - path.origin.xyz) : 0.0, 1, media,
                                                 direction, throughput, dispersive);
            if (all(lessThanEqual(throughput, vec3(1e-4))))
            {
                hit.hit = false;
                extend  = false;
                break;
            }
            HardwareRayHit next = HardwareQuery(HybridTraceOrigin(hit.position, reflected ? hit.normal : -hit.normal, 0.0),
                                                direction, 1e20, true);
            if (next.ray.hit)
            {
                throughput *= RayMediumAttenuation(media.materials[media.depth], length(next.ray.position - hit.position));
            }
            hit    = next.ray;
            extend = hit.hit && hit.valid && path.state.w != kTerminal;
            if (!hit.hit)
            {
                if (hit.valid)
                {
                    skyIncoming = throughput * WorldSkyRadiance(direction);
                }
                break;
            }
        }
#endif
        if (hit.hit && hit.valid)
        {
            vec4 cacheNormal = vec4(normal, 1.0);
#ifdef HYBRID_FIELD_TRAVERSAL
            extend = NativeFieldMaterial(hit, reflectance, emission) && extend;
#else
            Material hitMaterial = LoadRayHitMaterial(hit.triangle.z);
            reflectance          = WorldHitReflectance(hit, -direction, normal, emission, cacheNormal);
#endif
            bool exact, usable;
            vec3 lighting =
                WorldLookup(hit.position, hit.normal, cacheNormal.xyz, true, WorldFeedbackSelection(seed), exact, usable)
                * cacheNormal.w;
            if (extend)
            {
                nextSlot = WorldBeginSample(hit.position, hit.normal, normal, ordinal);
            }
            // A terminal vertex can still reflect direct light when neither cache level has a usable record.
            bool localMiss = !usable && giCache.grid.z > 0.0;
            if (extend || localMiss)
            {
                vec3 axis;
                vec3 power = WorldSampleLight(hit.position, hit.normal, seed, axis);
                WorldProjectDirect(nextSlot, axis, power);
                if (!usable)
                {
                    lighting = power * max(dot(normal, axis), 0.0);
#ifndef HYBRID_FIELD_TRAVERSAL
                    if (localMiss)
                    {
                        lighting = power * max(dot(cacheNormal.xyz, axis), 0.0) * cacheNormal.w
                                 + WorldMissIndirect(hit, cacheNormal, HybridHash(seed ^ 0x7ad3901bu));
                    }
#endif
                }
            }
            vec3 diffTrans = vec3(0.0);
#ifndef HYBRID_FIELD_TRAVERSAL
            vec3 diffTransFactor = kTraceMaterialLayers ? RayHitDiffuseTransmissionFactor(hit, hitMaterial) : vec3(0);
            if (any(greaterThan(diffTransFactor, vec3(0.0))))
            {
                vec3 backAxis;
                vec3 backPower = WorldSampleLight(hit.position, -hit.normal, seed ^ 0x51a7c3u, backAxis);
                diffTrans      = diffTransFactor * backPower * max(dot(-normal, backAxis), 0.0);
            }
#endif
            incoming += throughput * (emission + reflectance * lighting + diffTrans);
        }
        if (path.state.x != kNoWorldCell)
        {
            vec3 weighted = incoming * path.ray.w;
            WorldProject(path.state.x, path.ray.xyz, weighted * giCache.grid.z + skyIncoming * path.ray.w);
            if (WORLD_HAS_SEED && any(greaterThan(weighted, vec3(0))))
            {
                vec3 previousNormal = DecodeGBufferNormal(unpackUnorm2x16(path.state.y));
                WorldAddRecord(path.state.x * GI_CACHE_RECORDS + WORLD_SEED_RECORD,
                               weighted * max(dot(previousNormal, path.ray.xyz), 0.0));
            }
        }
        bool includesReceiver = path.state.w == kIncludesReceiver;
        path.state.w          = kDead;
        if (extend)
        {
            float weight;
            vec2  u          = WorldDirectionSample(nextSlot, ordinal, seed);
            vec3  direction  = WorldSampleDirection(hit.normal, u, false, weight);
            path.origin      = vec4(hit.position, uintBitsToFloat(packUnorm2x16(EncodeGBufferNormal(hit.normal))));
            path.ray         = vec4(direction, weight);
            float throughput = uintBitsToFloat(path.state.z) * clamp(HybridLuminance(reflectance), 0.0, 1.0);
            float p          = sqrt(throughput);
            bool  material = bounce < (includesReceiver ? 1u : 2u) && float(HybridHash(seed ^ 0x781cu) >> 8u) / 16777216.0 < p;
            if (dot(direction, hit.normal) > 0.0)
            {
                path.state =
                    uvec4(nextSlot, packUnorm2x16(EncodeGBufferNormal(normal)), floatBitsToUint(throughput / max(p, 1e-8)),
                          material ? (includesReceiver ? kIncludesReceiver : kMaterial) : kTerminal);
            }
        }
    }
    paths[index] = path;
}
