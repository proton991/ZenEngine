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
#ifdef PROBE_CACHE_UPDATE
#    include "probe_cache.glsl"
#    include "probe_cache_chunk.glsl"
#elif defined(PROBE_CACHE_FAR)
#    include "probe_cache_lookup.glsl"
#endif
// Lanes drawn from the environment's importance distribution when it lights the scene. Without
// them a new probe finds the sun and bright sky only by chance: too dark until a rare hit, and
// a sparkle when one arrives, for hundreds of frames after the view turns.
const uint kProbeEnvironmentLanes = 4u;
// Until a newly exposed probe has four frames of history, spend half of each
// existing batch on the HDR environment, then restore the local-light proposals.
const float kProbeColdFrames = 4.0;
bool        ProbeEnvironmentSampling()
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
#ifdef SCREEN_PROBE_SAMPLE_HITS
// Read the four conditional weights frozen with this coarse CDF bin. Zero codes use equal areas.
vec4 ProbeSubcellWeights(uint index, uint bin)
{
    uint word = probeCDF[index * screenProbe.layoutInfo.z + ZEN_SCREEN_PROBE_PROPOSAL_WORDS + bin / 4u];
    uint code = (word >> (8u * (bin & 3u))) & 255u;
    return code == 0u ? vec4(1) : vec4((uvec4(code) >> uvec4(0u, 2u, 4u, 6u)) & 3u);
}
#endif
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
    uint  environmentCount = ProbeEnvironmentSampling() ? (cold ? 2u * kProbeEnvironmentLanes : kProbeEnvironmentLanes) : 0u;
    uint  localCount       = weightSum > 1e-20 ? uint(3 * ZEN_SCREEN_PROBE_RAYS / 4) - environmentCount : 0u;
    uint  uniformCount     = (uint(ZEN_SCREEN_PROBE_RAYS) - environmentCount) / 2u - localCount / 2u;
    uint  cdfCount         = uint(ZEN_SCREEN_PROBE_RAYS) - localCount - uniformCount - environmentCount;
    // A cold probe can inherit a learned guide before it has seen a nearby
    // lamp. Keep half of the lamp lanes so its measured PDF covers both guides.
    uint replaceableLights  = cold ? localCount / 2u : localCount;
    uint learnedCount       = hasLearned ? min(uint(ZEN_SCREEN_PROBE_RAYS / 4), replaceableLights + cdfCount / 2u) : 0u;
    uint fromLights         = min(replaceableLights, learnedCount);
    localCount             -= fromLights;
    cdfCount               -= learnedCount - fromLights;
#ifdef SCREEN_PROBE_SAMPLE_HITS
    if ((probeCDF[index * screenProbe.layoutInfo.z + 33u] & kProbeAtlasGuide) != 0u)
    {
        uniformCount     = 3u;
        localCount       = weightSum > 1e-20 ? 4u : 0u;
        environmentCount = min(environmentCount, 2u);
        learnedCount     = hasLearned ? 2u - environmentCount : 0u;
        cdfCount         = uint(ZEN_SCREEN_PROBE_RAYS) - uniformCount - localCount - environmentCount - learnedCount;
    }
#endif
    if (ray < uniformCount)
    {
        // The stratification grid must tile every uniform lane.
        uint columns = uniformCount >= 4u ? uniformCount / 2u : uniformCount;
        u            = (vec2(ray % columns, ray / columns) + u) / vec2(columns, uniformCount / columns);
        float radius = sqrt(max(0.0, 1.0 - u.x * u.x));
        direction = HybridBasis(normal) * vec3(radius * cos(2.0 * HYBRID_PI * u.y), radius * sin(2.0 * HYBRID_PI * u.y), u.x);
    }
    else if (ray < uniformCount + localCount)
    {
        // Stratify the light mixture across lanes, then remap into the selected lobe.
        float ring     = (float(ray - uniformCount) + u.x) / float(localCount);
        uint  selected = 0u;
        while (selected < 7u && ring >= weights[selected])
        {
            ring -= weights[selected];
            ++selected;
        }
        ring      = clamp(ring / max(weights[selected], 1e-20), 0.0, 1.0);
        direction = ProbeLightSample(axes[selected], vec2(ring, u.y), lobes[selected]);
    }
    else if (ray < uniformCount + localCount + learnedCount)
    {
        float select = (float(ray - uniformCount - localCount) + u.x) / float(learnedCount);
        uint  group  = 0u;
        while (group < 2u && select >= learned[group].weight)
        {
            select -= learned[group].weight;
            ++group;
        }
        u.x       = clamp(select / max(learned[group].weight, 1e-20), 0.0, 1.0);
        direction = HybridHenyeyGreensteinSample(learned[group].axis, u, learned[group].concentration);
    }
    else if (ray < uniformCount + localCount + learnedCount + environmentCount)
    {
        // Stratify the environment's row selection across its lanes.
        float row = (float(ray - uniformCount - localCount - learnedCount) + u.y) / float(environmentCount);
        float environmentPdf;
        direction = SampleEnvironmentDistribution(vec2(u.x, min(row, 0.99999994)), screenProbe.residualEnvironment != 0u,
                                                  environmentPdf);
    }
    else
    {
        float selection = (float(ray - uniformCount - localCount - learnedCount - environmentCount) + u.x) / float(cdfCount);
#ifdef SCREEN_PROBE_SAMPLE_HITS
        if ((screenProbe.layoutInfo.y & 2u) != 0u)
        {
            selection = min(selection, .99999994);
        }
#endif
        uint lo = 0u, hi = 64u;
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
#ifdef SCREEN_PROBE_SAMPLE_HITS
        if ((screenProbe.layoutInfo.y & 2u) != 0u)
        {
            vec4  weights = ProbeSubcellWeights(index, lo);
            uvec2 offset  = min(uvec2(within * 2.0), uvec2(1));
            if (any(notEqual(weights, weights.xxxx)))
            {
                // Select against integer boundaries so rounding cannot select a zero-weight child.
                float t     = clamp(within.x, 0.0, .99999994) * dot(weights, vec4(1));
                uint  child = 0u;
                while (child < 3u && t >= weights[child])
                {
                    t -= weights[child];
                    ++child;
                }
                offset = uvec2(child & 1u, child >> 1u);
                within = .5 * (vec2(offset) + vec2(t / weights[child], u.y));
            }
            // At a zero-weight boundary, oct16 rounding can otherwise place the drawn ray
            // in a cell with no CDF support. Codes on the folded chart's seams are ambiguous.
            uvec2 fine    = 2u * binCell + offset;
            uvec2 lowest  = max((fine * 65535u + 15u) / 16u, uvec2(1u));
            uvec2 highest = min(((fine + 1u) * 65535u + 15u) / 16u - 1u, uvec2(65534u));
            vec2  code    = round((vec2(binCell) + within) * (65535.0 / 8.0));
            oct           = clamp(code, vec2(lowest), vec2(highest)) / 65535.0;
        }
#endif
        direction = DecodeGBufferNormal(oct);
    }
    // Recorded hits store the direction as 16-bit octahedral coordinates (screen_probe_hits.glsl), and the hit
    // trace and its miss shading use the decoded direction. Evaluate the density for exactly that direction:
    // next to a source tile's edge or on a steep radiance gradient, the stored and the drawn direction can see
    // a different density or a different side of the tile. Re-encoding the decoded direction gives the same code.
    direction         = DecodeGBufferNormal(unpackUnorm2x16(packUnorm2x16(EncodeGBufferNormal(direction))));
    uint  bin         = ProbeOctBin(direction);
    float probability = ProbeCDFBoundary(index, bin + 1u) - ProbeCDFBoundary(index, bin);

#ifdef SCREEN_PROBE_SAMPLE_HITS
    if ((screenProbe.layoutInfo.y & 2u) != 0u)
    {
        // All five proposals enter the same MIS density. Use the actually recorded direction's fine cell.
        uvec2 cell     = min(uvec2(EncodeGBufferNormal(direction) * 16.0), uvec2(15u));
        vec4  weights  = ProbeSubcellWeights(index, bin);
        probability   *= 4.0 * weights[(cell.x & 1u) | ((cell.y & 1u) << 1u)] / dot(weights, vec4(1));
    }
#endif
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
    pdf = (float(uniformCount) * (.5 / HYBRID_PI) + float(localCount) * localPdf + float(environmentCount) * environmentDensity
           + float(cdfCount) * probability * ProbeOctDensity(direction) + float(learnedCount) * learnedPdf)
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
    for (uint i = 0u; i < 3u; ++i)
    {
        learned[i]     = ProbeReadLobe(probeCDF[lightOffset + 2u + i], probeCDF[lightOffset + 5u + i]);
        learnedWeight += learned[i].weight;
    }
    for (uint i = 0u; i < 3u; ++i)
    {
        learned[i].weight /= max(learnedWeight, 1e-20);
    }
    return weightSum;
}
// Anchored probes keep their sequence when reprojected to another tile.
uint ProbeAnchorSeed(ScreenProbe probe)
{
    uvec3 anchor = floatBitsToUint(probe.position.xyz);
    return HybridHash(anchor.x ^ HybridHash(anchor.y) ^ HybridHash(anchor.z));
}
#ifdef PROBE_TILE_SAMPLING
layout(std140, set = 1, binding = 132) uniform uProbeBlueNoise
{
    uvec4 ranks[1024]; // 16 x 16 x 64 scalar temporal ranks, packed four per word.
}
probeBlueNoise;
vec2 ProbeBlueNoiseSample(uvec2 tile, uint sampleIndex, uint key)
{
    uint  offset  = HybridHash(key ^ (sampleIndex >> 6u));
    uvec2 point   = (tile + uvec2(offset, offset >> 8u)) & 15u;
    uint  t       = (sampleIndex + (offset >> 16u)) & 63u;
    uint  address = (t * 16u + point.y) * 16u + point.x;
    uint  word    = probeBlueNoise.ranks[address >> 4u][(address >> 2u) & 3u];
    uint  rank    = bitfieldExtract(word, int(8u * (address & 3u)), 8);
    // Preserve the complete 64-point 2D Sobol net on a held tile. Rank orders its first
    // coordinate in blue-noise order. Independent block jitters cover sub-bin positions.
    uint index  = bitfieldReverse(rank) >> 26u;
    uint jitter = HybridHash(offset ^ 0x231f57abu);
    uint x      = ((rank << 26u) | (jitter & 0x03ffffffu)) ^ (0u - (jitter >> 31u));
    return vec2(uvec2(x, HybridSobol1(index) ^ HybridHash(offset)) >> 8u) / 16777216.0;
}
#endif
// Each 64-frame block has an independent scramble and a fixed proposal. Later batches take a
// contiguous power-of-two Sobol interval, which covers each new receiver within this frame.
vec2 ProbeBatchSample(ScreenProbe probe, uint index, uint seed, uint ray, uint batch, uint batches)
{
    uint count       = batches - 1u;
    uint sampleIndex = hybrid.sampling.x & 63u;
    uint dimension   = 0x83a91u;
    if (batch != 0u)
    {
        sampleIndex = sampleIndex * count + batch - 1u;
        dimension   = 0x7c51a3u ^ HybridHash(count);
    }
    uint key = HybridHash((hybrid.sampling.x >> 6u) ^ dimension);
#ifdef PROBE_TILE_SAMPLING
    uint  birth = uint(probe.position.w) - 1u;
    uvec2 tile  = screenProbe.layoutInfo.w == 2u ? uvec2(birth % screenProbe.grid.x, birth / screenProbe.grid.x)
                                                 : probe.source.yz / screenProbe.spacing;
    vec2  u     = ProbeBlueNoiseSample(tile, sampleIndex, key ^ HybridHash(ray));
#else
    vec2 u = HybridSkySample(uvec2(seed, ray), sampleIndex, key);
#endif
    // Stratify all three batches in both coordinates on a newly exposed surface. Shuffle
    // the permutation each frame so every joint stratum remains represented over time.
    if (ProbeColdAge(index) <= kProbeColdFrames && batches == 3u)
    {
        uint key = HybridHash(seed ^ HybridHash(ray) ^ HybridHash(hybrid.sampling.x));
        uint row = (batch * (1u + (key >> 31u)) + (key & 0x7fffffffu) % 3u) % 3u;
        u        = (vec2(batch, row) + u) / 3.0;
    }
    return u;
}
uint ProbePathSeed(uint seed, uint ray, uint batch)
{
    return HybridHash(seed ^ HybridHash(ray) ^ HybridHash(hybrid.sampling.x) ^ HybridHash(batch));
}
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
                vec2 u = ProbeBatchSample(probe, index, seed, ray, batch, batches);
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
// Probes integrate the residual environment when per-pixel rays light the source tiles.
vec3 ProbeMissRadiance(vec3 direction, bool valid)
{
    bool source        = false;
    vec4 env           = screenProbe.environment[0];
    vec3 cubeDirection = EnvironmentDirection(direction, env.y, screenProbe.orientation[0]);
    if (env.z != 0.0)
    {
        uint  face;
        vec2  uv, st;
        uvec2 cell;
        EnvironmentLocateCube(cubeDirection, face, uv, cell, st);
        source = EnvironmentSourceTile(EnvironmentTileOf(face, cell));
    }
    return !valid || source ? vec3(0) : textureLod(coneEnvironmentMap, cubeDirection, 0).rgb * (env.x * gi.lighting.y);
}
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
#    ifdef PROBE_CACHE_UPDATE
void main()
{
    uint record = gl_LaunchIDEXT.y * gl_LaunchSizeEXT.x + gl_LaunchIDEXT.x;
    uint slot, texel;
    bool coarse;
    if (ProbeCacheRay(cacheChunk.x + record, slot, texel, coarse))
    {
        vec4 center             = ProbeCacheCenter(slot);
        uint side               = coarse ? 8u : 16u;
        vec2 jitter             = HybridSkySample(uvec2(slot, texel), probeCache.control.x, 0xb497c093u);
        vec3 direction          = DecodeGBufferNormal((vec2(texel % side, texel / side) + jitter) / float(side));
        uint address            = ProbeRecordAddress(record);
        probeHits[address + 4u] = packUnorm2x16(EncodeGBufferNormal(direction));
        direction               = DecodeGBufferNormal(unpackUnorm2x16(probeHits[address + 4u]));
        rayShading              = uvec3(0u, 3u, 2u);
        // Tracing starts one cell diagonal outside the probe, beyond the screen probe's near field.
        vec3 origin = center.xyz + direction * (sqrt(3.0) * center.w);
        ProbeStoreTrace(address, direction, HardwareTraceRay(origin, direction, 1e20, true));
        probeHits[address + 5u] = 0u; // No depth on a miss. Shading records hit distance from the probe center.
    }
}
#    else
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
#        ifdef PROBE_CACHE_FAR
            uint            level;
            ivec3           base;
            vec3            fraction;
            bool            covered = ProbeCacheFootprint(probe.position.xyz, level, base, fraction);
            float           handoff = covered ? 2.0 * sqrt(3.0) * ProbeCacheWidth(level) : 1e20;
            HybridRayResult hit     = HardwareTraceRay(origin, direction, handoff, true);
            if (covered && !hit.hit && hit.valid)
            {
                bool valid, surface;
                // Choose a contribution channel independently of the proposals that drew this direction.
                uint  draw  = ProbePathSeed(ProbeAnchorSeed(probe) ^ 0x5be0cd19u, ray, batch);
                float u     = float(draw >> 8u) * (1.0 / 16777216.0);
                vec3  light = ProbeCacheFar(origin, direction, level, base, fraction, handoff, u, valid, surface);
                if (valid)
                {
                    ProbeWriteResolved(address, light, surface, true);
                }
                else
                {
                    // The first segment already missed. Continue at the handoff with exactly the same direction.
                    ProbeStoreTrace(address, direction, HardwareTraceRay(origin + handoff * direction, direction, 1e20, true));
                }
            }
            else
            {
                ProbeStoreTrace(address, direction, hit);
            }
#        else
            ProbeStoreTrace(address, direction, HardwareTraceRay(origin, direction, 1e20, true));
#        endif
        }
    }
}
#    endif
#elif defined(SCREEN_PROBE_SHADE_HITS)
#    include "ray_hit_bounce.glsl"
// A recorded cache hit and a screen-probe hit reconstruct the same surface and evaluate the same bounce.
vec3 ProbeShadeRecorded(uint address, uint seed)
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
    Material material = LoadRayHitMaterial(triangle.z);
    vec3     emission;
    // Probe rays carry ray flag 1, so their hits shade with the interpolated vertex normal.
    bool flipped;
    vec3 normal = RayHitVertexNormal(hit, vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics), flipped);
    vec4 cacheNormal;
    vec3 reflectance = RayHitBounceReflectance(hit, material, normal, -sampleRay.xyz, emission, cacheNormal);
    bool found, usable;
    vec3 diffuse = WorldLookup(hit.position, hit.normal, cacheNormal.xyz, false, vec2(0), found, usable) * cacheNormal.w;
    if (!usable)
    {
        diffuse = WorldMissDiffuse(hit, normal, seed);
    }
    WorldCountProbe(seed, hit.position, hit.normal, found, usable);
    ProbeWriteResolved(address, emission + reflectance * diffuse, true, true);
    return hit.position;
}
void main()
{
    uint record  = ProbeComputeThread();
    uint address = ProbeRecordAddress(record);
#    ifdef PROBE_CACHE_UPDATE
    uint slot, texel;
    bool coarse;
    if (ProbeCacheRay(cacheChunk.x + record, slot, texel, coarse) && (probeHits[address] & 0xffu) == kHitRecorded)
    {
        vec3 position = ProbeShadeRecorded(address, HybridHash(probeCache.control.x ^ HybridHash(slot) ^ HybridHash(texel)));
        probeHits[address + 5u] = floatBitsToUint(length(position - ProbeCacheCenter(slot).xyz));
    }
#    else
    uint index, ray, batch;
    if (ProbeSlotSample(record, index, ray, batch) && (probeHits[address] & 0xffu) == kHitRecorded)
    {
        ScreenProbe probe    = probes[index];
        vec3        position = ProbeShadeRecorded(address, ProbePathSeed(ProbeAnchorSeed(probe), ray, batch));
        if (ProbeNearFieldMode() != kProbeNearFieldOff
            && distance(position, probe.position.xyz) < ProbeNearFieldRadius(probe.position.xyz, probe.normal.xyz))
        {
            probeHits[address] |= kHitNear;
        }
    }
#    endif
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
                vec2 u = ProbeBatchSample(probe, index, seed, ray, batch, batches);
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
