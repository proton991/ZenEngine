#if defined(SCREEN_PROBE_SHADE_HITS)
#    define SCREEN_PROBE_HIT_COMPUTE
#endif
#if defined(SCREEN_PROBE_HIT_COMPUTE) || defined(SCREEN_PROBE_TRACE_HITS)
#    define SCREEN_PROBE_HIT_PASS
#else
#    define SCREEN_RAYS_WRITE
#endif
#ifdef SCREEN_PROBE_HIT_COMPUTE
#    define HYBRID_RECORDED_HIT_SHADING
#    define WRC_LIGHTING_WRITE
#endif
#define SCREEN_CDF_READ
#ifdef HYBRID_FIELD_TRAVERSAL
#    define SCREEN_PROBE_COMPUTE
#endif
#include "screen_probe.glsl"
#define NATIVE_CACHE_MISS_TRANSPORT
layout(set = 1, binding = 7) uniform samplerCube coneEnvironmentMap;
#ifdef HYBRID_FIELD_TRAVERSAL
#    include "native_field.glsl"
#    include "screen_probe_moments.glsl"
layout(local_size_x = ZEN_SCREEN_PROBE_RAYS) in;
#else
#    include "hybrid_provider.glsl"
#endif
#ifdef SCREEN_PROBE_HIT_COMPUTE
// The compute passes read the cache at recorded hits; they trace no paths.
#    include "world_cache.glsl"
#    include "hybrid_common.glsl"
#else
#    include "native_path.glsl"
#endif
#include "probe_light_sampling.glsl"
#include "environment_sampling.glsl"
#ifdef SCREEN_PROBE_HIT_COMPUTE
// Every compute variant declares the shading pass's resources, so all bind the same inputs.
#    include "ray_hit_lighting.glsl"
#    ifdef SCREEN_PROBE_SHADE_HITS
#        include "sampled_hit_diffuse.glsl"
#    endif
// Compute passes: an RT pipeline would give these threads its traversal register allocation.
layout(local_size_x = 64) in;
// Threads of the two-dimensional grids of 64-thread groups, in order.
uint ProbeComputeThread()
{
    return (gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x) * gl_WorkGroupSize.x + gl_LocalInvocationID.x;
}
#endif
#ifdef SCREEN_PROBE_HIT_PASS
#    include "screen_probe_hits.glsl"
// The sample a record slot holds this frame; false for an empty slot.
bool ProbeSlotSample(uint slot, out uint index, out uint ray, out uint batch)
{
    uint rays  = uint(ZEN_SCREEN_PROBE_RAYS);
    index      = slot / rays % screenProbe.grid.w;
    ray        = slot % rays;
    batch      = slot / rays / screenProbe.grid.w;
    bool valid = probes[index].position.w != 0.0 && batch < ProbeScheduledBatches(index);
    return valid;
}
#endif
#include "screen_probe_sampling.glsl"
#if defined(SCREEN_PROBE_TRACE_HITS) || defined(SCREEN_PROBE_SHADE_HITS)
// Probes integrate the residual environment when per-pixel rays light the source tiles.
vec3 ProbeMissRadiance(vec3 direction, bool valid)
{
    bool source        = false;
    vec4 env           = screenProbe.environment[0];
    vec3 cubeDirection = EnvironmentDirection(direction, env.y, screenProbe.orientation[0]);
    if (env.z != 0.0)
    {
        source = EnvironmentCubeDirectionIsSource(cubeDirection);
    }
    return !valid || source ? vec3(0) : textureLod(coneEnvironmentMap, cubeDirection, 0).rgb * (env.x * gi.lighting.y);
}
#endif
#if defined(SCREEN_PROBE_TRACE_HITS)
void ProbeStoreTrace(uint address, vec3 direction, HybridRayResult hit)
{
    if (hit.hit)
    {
        // The record-only closest-hit shader returns the hit's indices and barycentrics.
        uvec3 primitive         = floatBitsToUint(hit.position);
        probeHits[address]      = kHitRecorded | (primitive.y << 8u);
        probeHits[address + 1u] = primitive.x;
        probeHits[address + 2u] = primitive.z;
        probeHits[address + 3u] = packUnorm2x16(hit.normal.xy);
    }
    else
    {
        ProbeWriteResolved(address, ProbeMissRadiance(direction, hit.valid), false, hit.valid);
    }
}
// Trace the first segment of every screen sample still to be traced with the record-only hit shader.
void main()
{
    uint slot = gl_LaunchIDEXT.y * uint(ZEN_SCREEN_PROBE_RAYS) + gl_LaunchIDEXT.x;
    uint index, ray, batch;
    if (ProbeSlotSample(slot, index, ray, batch))
    {
        uint address = ProbeRecordAddress(slot);
        if (probeHits[address] == 0u)
        {
            ScreenProbe probe     = probes[index];
            vec3        direction = ProbeHitSample(address).xyz;
            vec3        origin    = HybridTraceOrigin(probe.position.xyz, probe.normal.xyz, 0.0);
            rayShading            = uvec3(0u, 3u, 2u);
            ProbeStoreTrace(address, direction, HardwareTraceRay(origin, direction, 1e20, true));
        }
    }
}
#elif defined(SCREEN_PROBE_SHADE_HITS)
#    include "ray_hit_bounce.glsl"
#    include "ray_optical_interface.glsl"
vec3 ProbeRecordedSurface(HybridRayResult hit,
                          Material        material,
                          vec3            direction,
                          uint            seed,
                          bool            recordOpaqueHit,
                          out vec3        normal)
{
    vec3 emission;
    bool flipped;
    normal = RayHitVertexNormal(hit, vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics), flipped);
    vec4 cacheNormal;
    vec3 reflectance   = RayHitBounceReflectance(hit, material, normal, -direction, emission, cacheNormal);
    vec3 layerRadiance = emission;
    if (any(greaterThan(reflectance, vec3(0.0))))
    {
        bool found, usable;
        vec3 diffuse = WorldLookup(hit.position, hit.normal, cacheNormal.xyz, false, vec2(0), found, usable) * cacheNormal.w;
        if (!usable)
        {
            diffuse = WorldMissDiffuse(hit, normal, seed);
        }
        if (recordOpaqueHit)
        {
            WorldCountProbe(seed, hit.position, hit.normal, found, usable);
        }
        layerRadiance += reflectance * diffuse;
    }
    return layerRadiance;
}
void ProbeShadeRecorded(uint address, uint seed, vec3 origin)
{
    uint            flags     = probeHits[address];
    vec4            sampleRay = ProbeHitSample(address);
    uvec4           triangle  = RayTriangle(probeHits[address + 1u], flags >> 8u, probeHits[address + 2u]);
    HybridRayResult hit       = MakeHybridRayResult(true, vec3(0), vec3(0), ivec3(-1), true);
    hit.triangle              = triangle;
    hit.barycentrics          = unpackUnorm2x16(probeHits[address + 3u]);
    RaySurfaceGeometry(triangle, RayVertexIndices(triangle), hit.barycentrics, hit.position, hit.normal);
    if (dot(hit.normal, sampleRay.xyz) >= 0.0)
    {
        hit.normal = -hit.normal;
    }

    if (!kTraceMaterialLayers)
    {
        vec3 normal;
        vec3 radiance = ProbeRecordedSurface(hit, LoadRayHitMaterial(triangle.z), sampleRay.xyz, seed, true, normal);
        ProbeWriteResolved(address, radiance, true, true);
        return;
    }
    vec3           initialDirection = sampleRay.xyz;
    vec3           accumulated      = vec3(0.0);
    vec3           throughput       = vec3(1.0);
    RayMediumState media;
    BeginRayMedia(media);
    bool dispersive = false;
    for (uint layer = 0u; layer <= kRayContinuationLimit; ++layer)
    {
        Material material = LoadRayHitMaterial(hit.triangle.z);
        float    layerCoverage;
        vec3     layerTransmittance;
        bool     continues =
            RayLayerContinuation(hit.triangle, hit.barycentrics, material, sampleRay.xyz, layerCoverage, layerTransmittance);
        vec3 normal;
        vec3 layerRadiance =
            ProbeRecordedSurface(hit, material, sampleRay.xyz, seed ^ (layer * 0x9e3779b9u), !continues, normal);
        vec3 diffTransFactor = kTraceMaterialLayers ? RayHitDiffuseTransmissionFactor(hit, material) : vec3(0);
        if (any(greaterThan(diffTransFactor, vec3(0.0))))
        {
            HybridRayResult backHit  = hit;
            backHit.normal           = -hit.normal;
            layerRadiance           += diffTransFactor * WorldMissDiffuse(backHit, -normal, seed ^ 0x51a7c3u ^ layer);
        }
        accumulated += throughput * layerCoverage * layerRadiance;
        if (!kTraceMaterialLayers || !continues || layer == kRayContinuationLimit)
        {
            break;
        }
        uint crossing  = RayLayerCrossing(continues, layerCoverage, material, hit.triangle, sampleRay.xyz);
        vec3 optical   = crossing >= kRadianceEnter ? RayInterfaceNormal(hit, sampleRay.xyz) : hit.normal;
        bool reflected = AdvanceRayInterface(crossing, hit.triangle.z, optical, hit.normal, layerTransmittance,
                                             layer == 0u ? length(hit.position - origin) : 0.0, 1, media, sampleRay.xyz,
                                             throughput, dispersive);
        if (all(lessThanEqual(throughput, vec3(1e-4))))
        {
            break;
        }
        HardwareRayHit next = HardwareQuery(HybridTraceOrigin(hit.position, reflected ? hit.normal : -hit.normal, 0.0),
                                            sampleRay.xyz, 1e20, true);
        if (!next.ray.hit)
        {
            if (next.ray.valid)
            {
                // Straight escaped paths are shared with analytic source lighting.
                // After a dielectric deflection the original proposal no longer
                // samples that source connection, so the probe carries the full sky.
                vec3 missSky = ProbeMissRadiance(sampleRay.xyz, true);
                if (!RayDirectionPreserved(initialDirection, sampleRay.xyz))
                {
                    vec4 env  = screenProbe.environment[0];
                    vec3 cube = EnvironmentDirection(sampleRay.xyz, env.y, screenProbe.orientation[0]);
                    // Estimate the angular radiance density after the path bends. For a
                    // two-dimensional angular kernel, variance is O(1 / (N h^2)) and
                    // squared bias O(h^4), giving solid angle proportional to N^-1/3.
                    // Match the median of that angular footprint to the prefiltered GGX lobe.
                    float area      = 1.0 / (pow(float(ZEN_SCREEN_PROBE_RAYS), 1.0 / 3.0) * sampleRay.w);
                    float medianCos = 1.0 - min(area / (4.0 * HYBRID_PI), 1.0);
                    float roughness = sqrt(sqrt((1.0 - medianCos) / (1.0 + medianCos)));
                    float lod       = roughness * float(textureQueryLevels(coneEnvironmentMap) - 1);
                    missSky         = textureLod(coneEnvironmentMap, cube, lod).rgb * (env.x * gi.lighting.y);
                }
                missSky                 *= throughput;
                probeHits[address]       = kHitResolved | kHitValid | kHitTransmittedSky;
                probeHits[address + 1u]  = ProbePackRGBE(missSky);
                probeHits[address + 2u]  = ProbePackRGBE(accumulated);
                probeHits[address + 3u]  = floatBitsToUint(HybridLuminance(throughput));
                return;
            }
            break;
        }
        throughput *= RayMediumAttenuation(media.materials[media.depth], length(next.ray.position - hit.position));
        hit         = next.ray;
    }
    ProbeWriteResolved(address, accumulated, true, true);
}
void main()
{
    uint record  = ProbeComputeThread();
    uint address = ProbeRecordAddress(record);
    uint index, ray, batch;
    if (ProbeSlotSample(record, index, ray, batch) && (probeHits[address] & 0xffu) == kHitRecorded)
    {
        ProbeShadeRecorded(address, ProbePathSeed(ProbeAnchorSeed(probes[index]), ray, batch), probes[index].position.xyz);
    }
}
#else
void main()
{
    uint index = ProbeGroupIndex(), ray = gl_LocalInvocationID.x;
    if (index < screenProbe.grid.w)
    {
        ScreenProbe probe        = probes[index];
        mat4x3      moments[2]   = {mat4x3(0), mat4x3(0)};
        mat3        basis        = HybridBasis(probe.normal.xyz);
        uint        batches      = ProbeScheduledBatches(index);
        uint        specularRays = hybrid.rejection.y != 0.0 ? uint(ZEN_SCREEN_PROBE_SPECULAR_RAYS) : 0u;
        // Only the untraced GGX lanes need clearing. The diffuse slots are fully overwritten below.
        uint firstUnused = probe.position.w != 0.0 ? batches * uint(ZEN_SCREEN_PROBE_RAYS) + ray : ray;
        for (uint sampleIndex = firstUnused; sampleIndex < specularRays; sampleIndex += uint(ZEN_SCREEN_PROBE_RAYS))
        {
            uint address             = ProbeSpecularRayAddress(index, sampleIndex);
            screenRays[address]      = vec2(0);
            screenRays[address + 1u] = vec2(0);
            screenRays[address + 2u] = vec2(0);
        }
        if (probe.position.w != 0.0)
        {
            uint      seed = ProbeAnchorSeed(probe);
            vec3      axes[8];
            float     weights[8], lobes[8], learnedWeight;
            ProbeLobe learned[3];
            float     weightSum = ProbeLoadGuides(probe, index, axes, weights, lobes, learned, learnedWeight);
            for (uint batch = 0u; batch < batches; ++batch)
            {
                vec3 incoming = vec3(0);
                bool hit = false, valid = false;
                vec2 u = ProbeBatchSample(index, seed, ray, batch, batches);
                vec4 sampleRay =
                    ProbeSampleDirection(index, ray, probe, u, weightSum, axes, weights, lobes, learned, learnedWeight > 0.0);
                if (dot(probe.normal.xyz, sampleRay.xyz) > 0.0)
                {
                    incoming = NativePathRadiance(probe.position.xyz, probe.normal.xyz, sampleRay.xyz,
                                                  ProbePathSeed(seed, ray, batch), hit, valid);
                }
                uint signal      = ProbeAddSample(moments, basis, probe.normal.xyz, sampleRay, incoming, hit, valid);
                uint sampleIndex = ray + batch * uint(ZEN_SCREEN_PROBE_RAYS);
                if (sampleIndex < specularRays)
                {
                    uint address             = ProbeSpecularRayAddress(index, sampleIndex);
                    screenRays[address]      = incoming.rg;
                    screenRays[address + 1u] = vec2(incoming.b, signal == 0u ? -sampleRay.w : sampleRay.w);
                    screenRays[address + 2u] = EncodeGBufferNormal(sampleRay.xyz);
                }
            }
        }
        uint address = (index * uint(ZEN_SCREEN_PROBE_RAYS) + ray) * 4u;
        for (uint signal = 0u; signal < 2u; ++signal)
        {
            uvec4 packed                           = ProbePackMoments(moments[signal], batches);
            screenRays[address + 2u * signal]      = uintBitsToFloat(packed.xy);
            screenRays[address + 2u * signal + 1u] = uintBitsToFloat(packed.zw);
        }
    }
}
#endif
