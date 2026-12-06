#if defined(SCREEN_PROBE_SAMPLE_HITS) || defined(SCREEN_PROBE_SHADE_HITS)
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
void ProbeWriteResolved(uint address, vec3 radiance, bool surface, bool valid)
{
    probeHits[address]      = kHitResolved | (surface ? kHitSurface : 0u) | (valid ? kHitValid : 0u);
    probeHits[address + 1u] = floatBitsToUint(radiance.r);
    probeHits[address + 2u] = floatBitsToUint(radiance.g);
    probeHits[address + 3u] = floatBitsToUint(radiance.b);
}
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
// Lanes drawn from the environment's importance distribution when it lights the scene. Without
// them a new probe finds the sun and bright sky only by chance: too dark until a rare hit, and
// a sparkle when one arrives, for hundreds of frames after the view turns.
const uint kProbeEnvironmentLanes = 4u;
bool       ProbeEnvironmentSampling()
{
    return sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y > 0.0
        && EnvironmentRow(screenProbe.residualEnvironment != 0u, ZEN_ENVIRONMENT_IMPORTANCE_ROWS) > 0.0;
}
// Sample and evaluate the same quantized CDF, including bins rounded to zero.
float ProbeCDFBoundary(uint index, uint boundary)
{
    uint entry = max(boundary, 1u) - 1u;
    vec2 pair  = unpackUnorm2x16(probeCDF[index * screenProbe.layoutInfo.z + entry / 2u]);
    return boundary == 0u ? 0.0 : pair[entry & 1u];
}
vec4 ProbeSampleDirection(uint        index,
                          uint        ray,
                          ScreenProbe probe,
                          vec2        u,
                          float       weightSum,
                          vec3        axes[8],
                          float       weights[8],
                          float       lobes[8],
                          ProbeLobe   learned[3],
                          bool        hasLearned)
{
    vec3  normal = probe.normal.xyz;
    vec3  direction;
    float pdf;
    bool  cold             = ProbeColdAge(index) <= kProbeColdFrames;
    bool  residualSky      = screenProbe.residualEnvironment != 0u;
    uint  environmentCount = ProbeEnvironmentSampling() ? (residualSky && !cold ? 2u : kProbeEnvironmentLanes) : 0u;
    uint  localCount, hemisphereCount, learnedCount, cdfCount;
    if (cold)
    {
        // On an uncovered receiver only current lights and the sky have reliable directional guides.
        // A single-frame quadrature also needs proposals independent of its own fixed directions.
        localCount      = weightSum > 1e-20 ? uint(ZEN_SCREEN_PROBE_RAYS / 4) : 0u;
        hemisphereCount = uint(ZEN_SCREEN_PROBE_RAYS) - environmentCount - localCount;
        learnedCount    = 0u;
        cdfCount        = 0u;
    }
    else
    {
        // Per-pixel source rays already integrate compact HDR sources. Give broad incident
        // directions enough lanes to cover indirect surfaces when tracing the residual sky.
        localCount      = weightSum > 1e-20 ? (residualSky ? 4u : uint(3 * ZEN_SCREEN_PROBE_RAYS / 4) - environmentCount) : 0u;
        hemisphereCount = residualSky ? (localCount != 0u ? 6u : 8u)
                                      : (uint(ZEN_SCREEN_PROBE_RAYS) - environmentCount) / 2u - localCount / 2u;
        cdfCount        = uint(ZEN_SCREEN_PROBE_RAYS) - localCount - hemisphereCount - environmentCount;
        learnedCount =
            hasLearned ? min(uint(ZEN_SCREEN_PROBE_RAYS / 4), residualSky ? cdfCount : localCount + cdfCount / 2u) : 0u;
        uint fromLights  = residualSky ? 0u : min(localCount, learnedCount);
        localCount      -= fromLights;
        cdfCount        -= learnedCount - fromLights;
    }
    if (ray < hemisphereCount)
    {
        // The stratification grid tiles all hemisphere lanes.
        uint columns = hemisphereCount >= 4u ? hemisphereCount / 2u : hemisphereCount;
        u            = (vec2(ray % columns, ray / columns) + u) / vec2(columns, hemisphereCount / columns);
        // Draw a cosine-weighted direction with a one-quarter uniform component to cover grazing reflection cells.
        float cosine = (sqrt(1.0 + 48.0 * u.x) - 1.0) / 6.0;
        float radius = sqrt(max(0.0, 1.0 - cosine * cosine));
        direction =
            HybridBasis(normal) * vec3(radius * cos(2.0 * HYBRID_PI * u.y), radius * sin(2.0 * HYBRID_PI * u.y), cosine);
    }
    else if (ray < hemisphereCount + localCount)
    {
        // Stratify the light mixture across lanes, then remap into the selected lobe.
        float ring     = (float(ray - hemisphereCount) + u.x) / float(localCount);
        uint  selected = 0u;
        while (selected < 7u && ring >= weights[selected])
        {
            ring -= weights[selected];
            ++selected;
        }
        ring      = clamp(ring / max(weights[selected], 1e-20), 0.0, 1.0);
        direction = ProbeLightSample(axes[selected], vec2(ring, u.y), lobes[selected]);
    }
    else if (ray < hemisphereCount + localCount + learnedCount)
    {
        float select = (float(ray - hemisphereCount - localCount) + u.x) / float(learnedCount);
        uint  group  = 0u;
        while (group < 2u && select >= learned[group].weight)
        {
            select -= learned[group].weight;
            ++group;
        }
        u.x       = clamp(select / max(learned[group].weight, 1e-20), 0.0, 1.0);
        direction = HybridHenyeyGreensteinSample(learned[group].axis, u, learned[group].concentration);
    }
    else if (ray < hemisphereCount + localCount + learnedCount + environmentCount)
    {
        // Stratify the environment's row selection across its lanes.
        float row = (float(ray - hemisphereCount - localCount - learnedCount) + u.y) / float(environmentCount);
        float environmentPdf;
        direction = SampleEnvironmentDistribution(vec2(u.x, min(row, 0.99999994)), screenProbe.residualEnvironment != 0u,
                                                  environmentPdf);
    }
    else
    {
        float selection = (float(ray - hemisphereCount - localCount - learnedCount - environmentCount) + u.x) / float(cdfCount);
        uint  lo = 0u, hi = 64u;
        for (uint step = 0u; step < 6u; ++step)
        {
            uint middle = (lo + hi) / 2u;
            if (selection < ProbeCDFBoundary(index, middle))
            {
                hi = middle;
            }
            else
            {
                lo = middle;
            }
        }
        float a = ProbeCDFBoundary(index, lo), b = ProbeCDFBoundary(index, lo + 1u);
        uvec2 binCell = uvec2(lo & 7u, lo >> 3u);
        vec2  within  = vec2((selection - a) / max(b - a, 1e-20), u.y);
        vec2  oct     = (vec2(binCell) + within) / 8.0;
        direction     = DecodeGBufferNormal(oct);
    }
    // Recorded hits store the direction as 16-bit octahedral coordinates (screen_probe_hits.glsl), and the hit
    // trace and its miss shading use the decoded direction. Evaluate the density for exactly that direction:
    // next to a source tile's edge or on a steep radiance gradient, the stored and the drawn direction can see
    // a different density or a different side of the tile. Re-encoding the decoded direction gives the same code.
    direction         = DecodeGBufferNormal(unpackUnorm2x16(packUnorm2x16(EncodeGBufferNormal(direction))));
    float probability = 0.0;
    if (cdfCount != 0u)
    {
        uint bin    = ProbeOctBin(direction);
        probability = ProbeCDFBoundary(index, bin + 1u) - ProbeCDFBoundary(index, bin);
    }
    float localPdf = 0.0;
    for (uint i = 0u; i < 8u; ++i)
    {
        localPdf += weights[i] * ProbeLightPDF(axes[i], direction, lobes[i]);
    }
    float learnedPdf = 0.0;
    if (learnedCount != 0u)
    {
        for (uint i = 0u; i < 3u; ++i)
        {
            vec3 chord  = direction - learned[i].axis;
            learnedPdf += learned[i].weight * HybridHenyeyGreensteinPDF(.5 * dot(chord, chord), learned[i].concentration);
        }
    }
    bool  source;
    float environmentDensity = environmentCount == 0u                ? 0.0
                             : screenProbe.residualEnvironment != 0u ? EnvironmentResidualPDF(direction, source)
                                                                     : EnvironmentPDF(direction);
    pdf = (float(hemisphereCount) * ((.125 + .75 * max(dot(normal, direction), 0.0)) / HYBRID_PI) + float(localCount) * localPdf
           + float(environmentCount) * environmentDensity + float(cdfCount) * probability * ProbeOctDensity(direction)
           + float(learnedCount) * learnedPdf)
        / float(ZEN_SCREEN_PROBE_RAYS);
    return vec4(direction, max(pdf, 1e-20));
}
// The light lobes and learned lobes that guide one probe's directions; returns the unnormalized
// light weight.
float ProbeLoadGuides(ScreenProbe   probe,
                      uint          index,
                      out vec3      axes[8],
                      out float     weights[8],
                      out float     lobes[8],
                      out ProbeLobe learned[3],
                      out float     learnedWeight)
{
    uint  lightOffset  = index * screenProbe.layoutInfo.z + 32u;
    uvec2 lightIndices = uvec2(probeCDF[lightOffset], probeCDF[lightOffset + 1u]);
    float weightSum    = 0.0;
    for (uint i = 0u; i < 8u; ++i)
    {
        int lightIndex = int((lightIndices[i / 4u] >> ((i % 4u) * 6u)) & 63u) - 1;
        lobes[i]       = kProbeLightAnisotropy;
        axes[i]        = vec3(0);
        weights[i]     = 0.0;
        if (lightIndex >= 0 && lightIndex <= int(sceneUbo.lightInfo.x))
        {
            SceneLight light = lightIndex == int(sceneUbo.lightInfo.x) ? sceneUbo.cameraLight : sceneUbo.lights[lightIndex];
            vec3       delta = light.positionRange.xyz - probe.position.xyz;
            float      dist2 = dot(delta, delta);
            if (dist2 > 1e-12 && light.directionType.w > .5)
            {
                vec4 guide = ProbeReflectedGuide(lightIndex, delta, sqrt(dist2));
                lobes[i]   = guide.w;
                axes[i]    = guide.xyz;
                weights[i] = HybridLuminance(light.colorIntensity.rgb) * light.colorIntensity.w
                           * ProbeLightProjection(dot(probe.normal.xyz, axes[i])) / dist2;
            }
        }
        weightSum += weights[i];
    }
    for (uint i = 0; i < 8u; ++i)
    {
        weights[i] /= max(weightSum, 1e-20);
    }
    learnedWeight = 0.0;
    if (ProbeColdAge(index) > kProbeColdFrames)
    {
        for (uint i = 0u; i < 3u; ++i)
        {
            learned[i]     = ProbeReadLobe(probeCDF[lightOffset + 2u + i], probeCDF[lightOffset + 5u + i]);
            learnedWeight += learned[i].weight;
        }
        for (uint i = 0u; i < 3u; ++i)
        {
            learned[i].weight /= max(learnedWeight, 1e-20);
        }
    }
    return weightSum;
}
// Anchored probes keep their sequence when reprojected to another tile.
uint ProbeAnchorSeed(ScreenProbe probe)
{
    uvec3 anchor = floatBitsToUint(probe.position.xyz);
    return HybridHash(anchor.x ^ HybridHash(anchor.y) ^ HybridHash(anchor.z));
}
// Without temporal integration, use a reproducible quadrature at each world anchor.
// Retrace it against current geometry and lighting every frame.
uint ProbeSamplingFrame()
{
    return screenProbe.layoutInfo.w == 1u ? screenProbe.layoutInfo.y : hybrid.sampling.x;
}
// Each 64-frame block has an independent scramble and a fixed proposal. Later batches take a
// contiguous power-of-two Sobol interval, which covers each new receiver within this frame.
vec2 ProbeBatchSample(uint index, uint seed, uint ray, uint batch, uint batches)
{
    uint count       = batches - 1u;
    uint frame       = ProbeSamplingFrame();
    uint sampleIndex = frame & 63u;
    uint dimension   = 0x83a91u;
    if (batch != 0u)
    {
        sampleIndex = sampleIndex * count + batch - 1u;
        dimension   = 0x7c51a3u ^ HybridHash(count);
    }
    // The initial light-only proposal and the first learned proposal use independent scrambles.
    bool cold = ProbeColdAge(index) <= kProbeColdFrames;
    uint key  = HybridHash((frame >> 6u) ^ dimension ^ (cold && screenProbe.layoutInfo.w > 1u ? 0x1b873593u : 0u));
    vec2 u    = HybridSkySample(uvec2(seed, ray), sampleIndex, key);
    // A lane samples the same proposal in each batch. Cover both coordinates within this
    // frame, permuting rows across anchors and frames to preserve the joint distribution.
    uint shuffle = HybridHash(seed ^ HybridHash(ray) ^ HybridHash(frame));
    uint order   = (shuffle >> 31u) == 0u ? batch : batches - 1u - batch;
    uint row     = (order + (shuffle & 0x7fffffffu) % batches) % batches;
    return (vec2(batch, row) + u) / float(batches);
}
uint ProbePathSeed(uint seed, uint ray, uint batch)
{
    return HybridHash(seed ^ HybridHash(ray) ^ HybridHash(ProbeSamplingFrame()) ^ HybridHash(batch));
}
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
#ifdef SCREEN_PROBE_SAMPLE_HITS
// Draw the direction of every recorded sample, one thread per probe ray. Samples below the probe's
// horizon are resolved dark here; the rest wait for the hit trace.
void main()
{
    uint thread = ProbeComputeThread();
    uint index = thread / uint(ZEN_SCREEN_PROBE_RAYS), ray = thread % uint(ZEN_SCREEN_PROBE_RAYS);
    if (index < screenProbe.grid.w)
    {
        ScreenProbe probe = probes[index];
        if (probe.position.w != 0.0)
        {
            uint      batches = ProbeScheduledBatches(index);
            uint      seed    = ProbeAnchorSeed(probe);
            vec3      axes[8];
            float     weights[8], lobes[8];
            ProbeLobe learned[3];
            float     learnedWeight;
            float     weightSum = ProbeLoadGuides(probe, index, axes, weights, lobes, learned, learnedWeight);
            for (uint batch = 0u; batch < batches; ++batch)
            {
                vec2 u = ProbeBatchSample(index, seed, ray, batch, batches);
                vec4 sampleRay =
                    ProbeSampleDirection(index, ray, probe, u, weightSum, axes, weights, lobes, learned, learnedWeight > 0.0);
                uint address            = ProbeRecordAddress(ProbeRecordSlot(index, ray, batch));
                probeHits[address + 4u] = packUnorm2x16(EncodeGBufferNormal(sampleRay.xyz));
                probeHits[address + 5u] = floatBitsToUint(sampleRay.w);
                if (dot(probe.normal.xyz, sampleRay.xyz) > 0.0)
                {
                    probeHits[address] = 0u;
                }
                else
                {
                    ProbeWriteResolved(address, vec3(0), false, false);
                }
            }
        }
    }
}
#elif defined(SCREEN_PROBE_TRACE_HITS)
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
        bool reflected = AdvanceRayInterface(crossing, hit.triangle.z, hit.normal, layerTransmittance,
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
                vec3 missSky = throughput * ProbeMissRadiance(sampleRay.xyz, true);
                if (dot(sampleRay.xyz, initialDirection) < 0.999)
                {
                    // A refractive or total-internal-reflection deflection leaves the ray pointing in a sky
                    // direction uncorrelated with the initial proposal density sampleRay.w. Bound the deflected
                    // sample at the residual sky's importance-sampled weight ceiling so unguided caustics do
                    // not firefly on remaining compact HDR peaks.
                    vec4  env           = screenProbe.environment[0];
                    float residualTotal = EnvironmentRow(env.z != 0.0, ZEN_ENVIRONMENT_IMPORTANCE_ROWS);
                    float residualFlux  = residualTotal
                                        * (4.0 / float(ZEN_ENVIRONMENT_IMPORTANCE_SIZE * ZEN_ENVIRONMENT_IMPORTANCE_SIZE))
                                        * (env.x * gi.lighting.y);
                    float skyLuma       = HybridLuminance(missSky);
                    float maxSkyLuma    = 8.0 * residualFlux * sampleRay.w;
                    if (residualFlux > 0.0 && skyLuma > maxSkyLuma)
                    {
                        missSky *= maxSkyLuma / skyLuma;
                    }
                }
                probeHits[address]      = kHitResolved | kHitValid | kHitTransmittedSky;
                probeHits[address + 1u] = ProbePackRGBE(missSky);
                probeHits[address + 2u] = ProbePackRGBE(accumulated);
                probeHits[address + 3u] = floatBitsToUint(HybridLuminance(throughput));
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
