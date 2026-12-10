#define GI_CACHE_WRITE
#define WRC_LIGHTING_WRITE
#define WORLD_CACHE_UPDATE
#define WORLD_PATH_SEGMENTS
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
        if (light.colorIntensity.w <= 0.0)
        {
            continue;
        }
        if (int(light.directionType.w) != 0)
        {
            vec3 toLight = light.positionRange.xyz - position;
            if (dot(geometric, toLight) <= 0.0)
            {
                continue;
            }
            float range = light.positionRange.w;
            if (range > 0.0 && dot(toLight, toLight) >= range * range)
            {
                continue;
            }
        }
        else if (dot(geometric, -light.directionType.xyz) <= 0.0)
        {
            continue;
        }
        vec3       axis;
        float      distance;
        vec3       power  = EvaluateLight(light, position, axis, distance);
        float      w      = HybridLuminance(power);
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
            uint word = (floatBitsToUint(distance) & 0xffff0000u)
                      | (packUnorm4x8(vec4(EncodeGBufferNormal(-direction), 0, 0)) & 0xffffu);
            if (word < nextLightFootprint[chosen / 4][chosen % 4])
            {
                atomicMin(nextLightFootprint[chosen / 4][chosen % 4], word);
            }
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
    return RayHitBounceReflectance(hit, normal, view, emission, cacheNormal);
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
        if (kTraceSolidMedia)
        {
            BeginRayMedia(media);
        }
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
            float distance = length(hit.position - origin);
            if (kTraceSolidMedia)
            {
                throughput *= RayMediumAttenuation(media.materials[media.depth], distance);
            }
            vec3  normal, emission;
            vec4  nextNormal;
            vec3  reflectance = WorldHitReflectance(hit, -direction, normal, emission, nextNormal);
            float coverage;
            vec3  transmission;
            bool  continues  = RayLayerContinuation(hit.triangle, hit.barycentrics, direction, coverage, transmission);
            vec3  irradiance = vec3(0);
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
            uint crossing  = RayLayerCrossing(continues, coverage, hit.triangle, direction);
            vec3 optical   = crossing >= kRadianceEnter ? RayInterfaceNormal(hit, direction) : hit.normal;
            bool reflected = AdvanceRayInterface(crossing, hit.triangle.z, optical, hit.normal, transmission,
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
void WorldProjectSegment(uint  slot,
                         vec3  direction,
                         float rayWeight,
                         float prevCos,
                         vec3  incoming,
                         vec3  skyIncoming,
                         bool  directSky)
{
    if (slot != kNoWorldCell)
    {
        vec3 weighted = incoming * rayWeight;
        WorldProject(slot, direction, weighted * giCache.grid.z + skyIncoming * rayWeight);
        if (WORLD_HAS_SKY_SOURCE && directSky && environmentSourceCount > 0u && any(greaterThan(skyIncoming, vec3(0))))
        {
            uint  face;
            vec2  uv, st;
            uvec2 cell;
            EnvironmentLocate(direction, face, uv, cell, st);
            if (EnvironmentTileOf(face, cell) == environmentSourceTiles[0])
            {
                WorldAddRecord(slot * GI_CACHE_RECORDS + WORLD_AUX_RECORD, skyIncoming * rayWeight);
            }
        }
        if (WORLD_HAS_SEED && any(greaterThan(weighted, vec3(0))))
        {
            WorldAddRecord(slot * GI_CACHE_RECORDS + WORLD_SEED_RECORD, weighted * prevCos);
        }
    }
}
void main()
{
    uvec2 tile  = gl_GlobalInvocationID.xy;
    uint  size  = worldCache.schedule.y;
    uvec2 tiles = (uvec2(textureSize(receiverDepth, 0)) + size - 1u) / size;
    if (any(greaterThanEqual(tile, tiles)))
    {
        return;
    }
    uint      tileCount = tiles.x * tiles.y;
    uint      index     = tile.x + tile.y * tiles.x;
    WorldPath path      = paths[index];
    uint      seed      = HybridHash(index ^ HybridHash(worldCache.schedule.x) ^ HybridHash(bounce));
    // A sky proposal below the receiver contributes zero transport but its direct-light
    // observation still belongs to the cell. Both share the count taken in WorldStart.
    if (bounce == 0u && (path.state.w == kIncludesReceiver || path.state.x != kNoWorldCell))
    {
        vec3 geometric = DecodeGBufferNormal(unpackUnorm2x16(floatBitsToUint(path.origin.w)));
        vec3 axis;
        vec3 power = WorldSampleLight(path.origin.xyz, geometric, seed ^ 0x77254u, axis);
        WorldProjectDirect(path.state.x, axis, power);
    }
    vec3  baseRadiance     = vec3(0);
    vec3  skyIncoming      = vec3(0);
    vec3  carryReflectance = vec3(0);
    float carryFactor      = 0.0;
    uint  segmentFlags     = 0u;
    uint  segmentSlot      = path.state.x;
    vec3  segmentDir       = vec3(0.0, 0.0, 1.0);
    float segmentRayWeight = path.ray.w;
    float segmentPrevCos   = 0.0;
    if (path.state.w != kDead)
    {
        segmentFlags        = kWorldSegmentActive;
        segmentDir          = path.ray.xyz;
        vec3 previousNormal = DecodeGBufferNormal(unpackUnorm2x16(path.state.y));
        segmentPrevCos      = max(dot(previousNormal, path.ray.xyz), 0.0);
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
        vec3 incoming   = vec3(0);
        skyIncoming     = !hit.hit && hit.valid ? WorldSkyRadiance(path.ray.xyz) : vec3(0);
        if (!hit.hit && hit.valid)
        {
            segmentFlags |= kWorldSegmentDirectSky;
        }
        vec3 throughput = vec3(1.0);
        uint ordinal    = 0u;
        uint nextSlot   = kNoWorldCell;
        uint prevState  = path.state.w;
        bool extend     = hit.hit && hit.valid && prevState != kTerminal && bounce < 3u;
#ifndef HYBRID_FIELD_TRAVERSAL
        vec3           direction = path.ray.xyz;
        RayMediumState media;
        if (kTraceSolidMedia)
        {
            BeginRayMedia(media);
        }
        bool dispersive = false;
        // Continue past transmissive and partial-alpha-blend layers without polluting opaque world-cache cells.
        for (uint layer = 0u; kTraceMaterialLayers && layer <= kRayContinuationLimit && hit.hit && hit.valid; ++layer)
        {
            float layerCoverage;
            vec3  layerTrans;
            bool  continues = RayLayerContinuation(hit.triangle, hit.barycentrics, direction, layerCoverage, layerTrans);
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
            uint crossing  = RayLayerCrossing(continues, layerCoverage, hit.triangle, direction);
            vec3 optical   = crossing >= kRadianceEnter ? RayInterfaceNormal(hit, direction) : hit.normal;
            bool reflected = AdvanceRayInterface(crossing, hit.triangle.z, optical, hit.normal, layerTrans,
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
            if (kTraceSolidMedia && next.ray.hit)
            {
                throughput *= RayMediumAttenuation(media.materials[media.depth], length(next.ray.position - hit.position));
            }
            hit    = next.ray;
            extend = hit.hit && hit.valid && prevState != kTerminal && bounce < 3u;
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
        vec4 cacheNormal = vec4(normal, 1.0);
        bool backprop    = false;
        if (hit.hit && hit.valid)
        {
#ifdef HYBRID_FIELD_TRAVERSAL
            extend = NativeFieldMaterial(hit, reflectance, emission) && extend;
#else
            reflectance = WorldHitReflectance(hit, -direction, normal, emission, cacheNormal);
#endif
            bool claimsCell = extend && prevState != kSuffixContinue;
            backprop        = extend && giCache.grid.z > 0.0;
            if (claimsCell)
            {
                nextSlot = WorldBeginSample(hit.position, hit.normal, normal, ordinal);
            }
            vec3 lighting = vec3(0);
            if (backprop)
            {
                // Non-terminal feedback vertices supply fresh direct light now and receive multi-bounce
                // indirect radiance from the downstream path segment during backward propagation.
                vec3 axis;
                vec3 power = WorldSampleLight(hit.position, hit.normal, seed, axis);
                WorldProjectDirect(nextSlot, axis, power);
                lighting = WorldBoundRecord(power * max(dot(cacheNormal.xyz, axis), 0.0) * cacheNormal.w);
            }
            else
            {
                bool exact, usable;
                lighting =
                    WorldLookup(hit.position, hit.normal, cacheNormal.xyz, true, WorldFeedbackSelection(seed), exact, usable)
                    * cacheNormal.w;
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
            }
            vec3 diffTrans = vec3(0.0);
#ifndef HYBRID_FIELD_TRAVERSAL
            float slabDepth;
            vec3 diffTransFactor = kTraceMaterialLayers ? RayHitDiffuseTransmissionFactor(hit, slabDepth) : vec3(0);
            if (any(greaterThan(diffTransFactor, vec3(0.0))))
            {
                vec3 backAxis;
                HybridRayResult backHit = RayDiffuseBackHit(hit, slabDepth);
                vec3 backPower = WorldSampleLight(backHit.position, backHit.normal, seed ^ 0x51a7c3u, backAxis);
                diffTrans      = diffTransFactor * backPower * max(dot(-normal, backAxis), 0.0);
            }
#endif
            incoming += throughput * (emission + reflectance * lighting + diffTrans);
        }
        baseRadiance          = incoming;
        bool includesReceiver = prevState == kIncludesReceiver;
        bool suffixContinue   = prevState == kSuffixContinue;
        path.state.w          = kDead;
        if (extend)
        {
            float weight;
            vec2  u         = WorldDirectionSample(nextSlot, ordinal, seed);
            vec3  nextDir   = WorldSampleDirection(hit.normal, u, false, weight);
            path.origin     = vec4(hit.position, uintBitsToFloat(packUnorm2x16(EncodeGBufferNormal(hit.normal))));
            path.ray        = vec4(nextDir, weight);
            float pathThru  = uintBitsToFloat(path.state.z) * clamp(HybridLuminance(reflectance), 0.0, 1.0);
            float p         = sqrt(pathThru);
            bool  survives  = float(HybridHash(seed ^ 0x781cu) >> 8u) / 16777216.0 < p;
            uint  nextState = kTerminal;
            if (!suffixContinue && survives)
            {
                if (includesReceiver)
                {
                    nextState = bounce == 0u ? kIncludesReceiver : (giCache.grid.z > 0.0 ? kSuffixContinue : kTerminal);
                }
                else if (bounce < 2u)
                {
                    nextState = kMaterial;
                }
            }
            if (dot(nextDir, hit.normal) > 0.0)
            {
                path.state = uvec4(nextSlot, packUnorm2x16(EncodeGBufferNormal(normal)),
                                   floatBitsToUint(pathThru / max(p, 1e-8)), nextState);
                if (backprop)
                {
                    float nextCos = max(dot(cacheNormal.xyz, nextDir), 0.0);
                    if (nextCos > 0.0)
                    {
                        carryReflectance = throughput * reflectance;
                        carryFactor      = nextCos * cacheNormal.w * weight;
                        segmentFlags    |= kWorldSegmentCarry;
                    }
                }
            }
        }
    }
    if (bounce < 3u)
    {
        WorldSegment seg;
        seg.a = uvec4(segmentSlot, packUnorm2x16(EncodeGBufferNormal(segmentDir)), floatBitsToUint(segmentRayWeight),
                      packHalf2x16(vec2(carryFactor, segmentPrevCos)));
        seg.b = uvec4(WorldPackRGBE(baseRadiance), WorldPackRGBE(skyIncoming), WorldPackRGBE(carryReflectance), segmentFlags);
        segments[bounce * tileCount + index] = seg;
    }
    else
    {
        vec3 nextTotal = vec3(0.0);
        if ((segmentFlags & kWorldSegmentActive) != 0u)
        {
            WorldProjectSegment(segmentSlot, segmentDir, segmentRayWeight, segmentPrevCos, baseRadiance, skyIncoming,
                                (segmentFlags & kWorldSegmentDirectSky) != 0u);
            nextTotal = baseRadiance + skyIncoming;
        }
        for (int prev = 2; prev >= 0; --prev)
        {
            WorldSegment seg = segments[uint(prev) * tileCount + index];
            if ((seg.b.w & kWorldSegmentActive) != 0u)
            {
                vec2 factors = unpackHalf2x16(seg.a.w);
                vec3 segInc  = WorldUnpackRGBE(seg.b.x);
                if ((seg.b.w & kWorldSegmentCarry) != 0u)
                {
                    segInc += WorldUnpackRGBE(seg.b.z) * WorldBoundRecord(nextTotal * factors.x);
                }
                vec3 segSky = WorldUnpackRGBE(seg.b.y);
                WorldProjectSegment(seg.a.x, DecodeGBufferNormal(unpackUnorm2x16(seg.a.y)), uintBitsToFloat(seg.a.z), factors.y,
                                    segInc, segSky, (seg.b.w & kWorldSegmentDirectSky) != 0u);
                nextTotal = segInc + segSky;
            }
            else
            {
                nextTotal = vec3(0.0);
            }
        }
    }
    paths[index] = path;
}
