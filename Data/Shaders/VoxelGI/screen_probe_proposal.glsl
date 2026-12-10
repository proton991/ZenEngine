#define SCREEN_CDF_WRITE
#define SCREEN_REPROJECT_LANES 64u
#define SCREEN_PROBE_COMPUTE
#ifdef SCREEN_PROBE_SAMPLE_HITS
#    define SCREEN_PROBE_BATCH_WRITE
#else
#    define SCREEN_PROBE_ACTIVE_READ
#endif
#include "screen_probe.glsl"
#ifdef SCREEN_PROBE_SAMPLE_HITS
#    include "gi_common.glsl"
#    include "world_cache_lighting.glsl"
#    include "probe_light_sampling.glsl"
#    include "screen_probe_hits.glsl"
#else
#    include "../Common/scene_lighting.glsl"
#endif
layout(local_size_x = 64) in;
shared float weights[64];
shared float retainedFrames[2];
shared uint  sSelectedLights[8];
shared float sStrongestLights[8];
shared vec4  sharedLightDirPower[MAX_SCENE_LIGHTS + 1];
shared float sharedLightScore[MAX_SCENE_LIGHTS + 1];
shared uvec2 sharedLocalLightMask;
#ifdef SCREEN_PROBE_SAMPLE_HITS
shared uint      sharedCDF[ZEN_SCREEN_PROBE_PROPOSAL_WORDS];
shared vec3      guideAxes[8];
shared float     guideWeights[8];
shared float     guideLobes[8];
shared ProbeLobe guideLearned[3];
shared float     guideWeightSum;
shared float     guideLearnedWeight;
#    define SCREEN_PROBE_CDF_WORD(index, word) sharedCDF[(word)]
#    define SCREEN_PROBE_SHARED_GUIDES
float ProbeColdAge(uint index)
{
    return float(sharedCDF[32u] >> 24u);
}
#    include "screen_probe_sampling.glsl"
#endif
void ProbeStoreCDF(uint index, uint word, uint value)
{
    probeCDF[index * screenProbe.layoutInfo.z + word] = value;
#ifdef SCREEN_PROBE_SAMPLE_HITS
    sharedCDF[word] = value;
#endif
}
// Schedule rays by how long the probe's history has observed it. A re-placed probe counts only the share of its
// footprint's history that ProbeRelocatedBatches keeps.
uint ProbeObservationBudget(ScreenProbe probe, uint lane, out float coldAge, out bool relocated)
{
    bool history = probe.source.x != 0xffffffffu && screenProbe.control.z != 0.0;
    relocated    = history && any(notEqual(probe.position.xyz, PreviousProbe(probe.source.x).position.xyz));
    if (relocated)
    {
        ProbeHistoryFootprint(probe, lane);
    }
    if (lane < 2u)
    {
        retainedFrames[lane] = 0.0;
        if (relocated)
        {
            vec4  statistics = ProbePastValue(probe, 8u + lane);
            float spatialVariance;
            vec4  prior = ProbePastValue(probe, 4u * lane + 3u, spatialVariance);
            retainedFrames[lane] =
                statistics.z * ProbeRelocatedBatches(statistics, prior.w, spatialVariance) / max(prior.w, 1e-20);
        }
    }
    barrier();
    // Its cold ray layout and its ray budget follow the frames of history it retains, plus this frame.
    coldAge     = relocated ? min(probe.normal.w, 1.0 + min(retainedFrames[0], retainedFrames[1])) : probe.normal.w;
    float age   = coldAge;
    bool  young = age <= 32.0;
    if (hybrid.resolution.w == 0u && history && !relocated)
    {
        young = age <= 16.0;
    }
    // A mature probe keeps the mature budget for as long as it lives. Its mean uses a bounded window,
    // so a further cut to one batch raised a held view's noise floor.
    uint batches = hybrid.rejection.y != 0.0 && young ? ZEN_SCREEN_PROBE_MAX_BATCHES : ProbeMatureBatches();
    return batches;
}
void ProbeRankLight(float importance, uint candidate)
{
    for (uint slot = 0u; slot < 8u; ++slot)
    {
        if (importance > sStrongestLights[slot])
        {
            float displacedWeight  = sStrongestLights[slot];
            uint  displaced        = sSelectedLights[slot];
            sStrongestLights[slot] = importance;
            sSelectedLights[slot]  = candidate;
            importance             = displacedWeight;
            candidate              = displaced;
        }
    }
}

void ProbeWriteLights(uint index, uint batches, float coldAge)
{
    // Each of the final words carries four six-bit light indices.
    uint word0 = sSelectedLights[0] | (sSelectedLights[1] << 6u) | (sSelectedLights[2] << 12u) | (sSelectedLights[3] << 18u);
    uint word1 = sSelectedLights[4] | (sSelectedLights[5] << 6u) | (sSelectedLights[6] << 12u) | (sSelectedLights[7] << 18u);
    ProbeStoreCDF(index, 32u, word0 | ProbePackColdAge(coldAge));
    ProbeStoreCDF(index, 33u, word1 | (batches << 24u));
}

void ProbePrepareLocalLights(ScreenProbe probe, uint lane)
{
    if (lane == 0u)
    {
        sharedLocalLightMask = uvec2(0u);
    }
    barrier();
    uint lightCount = uint(int(sceneUbo.lightInfo.x) + 1);
    if (lane < lightCount)
    {
        SceneLight light = lane == uint(sceneUbo.lightInfo.x) ? sceneUbo.cameraLight : sceneUbo.lights[lane];
        if (light.directionType.w > .5 && light.colorIntensity.w > 0.0)
        {
            vec3  delta               = light.positionRange.xyz - probe.position.xyz;
            float dist2               = max(dot(delta, delta), 1e-12);
            vec3  dir                 = delta * inversesqrt(dist2);
            float power               = HybridLuminance(light.colorIntensity.rgb) * light.colorIntensity.w / dist2;
            float importance          = power * ProbeLightProjection(dot(probe.normal.xyz, dir));
            sharedLightDirPower[lane] = vec4(dir, power);
            sharedLightScore[lane]    = importance;
            atomicOr(sharedLocalLightMask[lane >> 5u], 1u << (lane & 31u));
        }
    }
    barrier();
}

void ProbeRefreshLights(uint index, uint batches, float coldAge)
{
    for (uint slot = 0u; slot < 8u; ++slot)
    {
        sSelectedLights[slot]  = 0u;
        sStrongestLights[slot] = 0.0;
    }
    if ((sharedLocalLightMask.x | sharedLocalLightMask.y) != 0u)
    {
        for (uint word = 0u; word < 2u; ++word)
        {
            uint mask = sharedLocalLightMask[word];
            while (mask != 0u)
            {
                uint bit  = uint(findLSB(mask));
                mask     &= mask - 1u;
                uint i    = (word << 5u) + bit;
                ProbeRankLight(sharedLightScore[i], i + 1u);
            }
        }
    }
    ProbeWriteLights(index, batches, coldAge);
}
void main()
{
    uint activeIdx = ProbeGroupIndex(), lane = gl_LocalInvocationID.x;
    if (activeIdx < activeProbeArgs[0].w)
    {
        uint        index = activeProbeList[activeIdx];
        ScreenProbe probe = probes[index];
        if (probe.position.w == 0.0)
        {
            // Traversal skips an empty slot. Its accumulation still divides by the scheduled batch count.
            if (lane == 33u)
            {
                ProbeStoreCDF(index, lane, 1u << 24u);
            }
            return;
        }
        ProbePrepareLocalLights(probe, lane);
        uint  batches;
        float coldAge;
        if (screenProbe.layoutInfo.w == 1u)
        {
            // Every frame must cover a full estimate when none of the previous rays contribute.
            batches = hybrid.rejection.y != 0.0 ? ZEN_SCREEN_PROBE_MAX_BATCHES : ProbeMatureBatches();
            coldAge = 1.0;
            if (lane == 0u)
            {
                ProbeRefreshLights(index, batches, coldAge);
            }
        }
        else
        {
            bool relocated;
            batches = ProbeObservationBudget(probe, lane, coldAge, relocated);
            // Once the first four observations are available, replace the untrained proposal.
            bool reuse = probe.source.x != 0xffffffffu && coldAge != kProbeColdFrames + 1.0
                      && (hybrid.sampling.x & 63u) > (probe.source.x >> 30u);
            if (reuse)
            {
                reuse = all(equal(probe.position.xyz, PreviousProbe(probe.source.x).position.xyz));
            }

            if (reuse)
            {
                // Rank the guiding lights from this frame's lights, so a light edit reaches the guides at once.
                if (lane == 0u)
                {
                    ProbeRefreshLights(index, batches, coldAge);
                }
                if (lane < screenProbe.layoutInfo.z && (lane < 32u || lane > 33u))
                {
                    ProbeStoreCDF(index, lane, PreviousProbeCDF(probe.source.x, lane));
                }
            }
            else
            {
                vec3  direction = DecodeGBufferNormal((vec2(lane & 7u, lane >> 3u) + .5) / 8.0);
                float value     = 0.0;
                if (probe.source.x != 0xffffffffu)
                {
                    vec3 radiance = vec3(0), mean = vec3(0);
                    vec4 shDir    = ProbeSH(direction);
                    for (uint signal = 0u; signal < 2u; ++signal)
                    {
                        for (uint channel = 0u; channel < 3u; ++channel)
                        {
                            vec4 coefficients  = PreviousProbeLighting(probe.source.x, signal * 4u + channel);
                            radiance[channel] += max(dot(coefficients, shDir), 0.0);
                            mean[channel]     += max(coefficients.x * .2820947918, 0.0);
                        }
                    }
                    // Guide the broad component with the probe's incident-radiance SH.
                    // The continuous local-light proposal below resolves narrower peaks.
                    value = max(1e-6, .02 * HybridLuminance(mean)) + HybridLuminance(radiance);
                }
                // Nearby illuminated surfaces subtend a cone around each local light.
                // Use their inverse-square envelope to guide new probes before directional
                // history has resolved bright reflectors. Tracing still uses the mixture PDF.
                float prior = 0.0;
                for (uint word = 0u; word < 2u; ++word)
                {
                    uint mask = sharedLocalLightMask[word];
                    while (mask != 0u)
                    {
                        uint  bit      = uint(findLSB(mask));
                        mask          &= mask - 1u;
                        vec4  dirPower = sharedLightDirPower[(word << 5u) + bit];
                        float cosine   = max(dot(dirPower.xyz, direction), 0.0);
                        float shape    = .04 / max(1.04 - cosine * cosine, .04);
                        prior         += dirPower.w * shape;
                    }
                }
                value         += .25 * prior + 1e-6;
                float w = value * max(dot(probe.normal.xyz, direction), .02) / ProbeOctDensity(direction);
                if (lane < 3u)
                {
                    // Freeze the fitted distributions on the same independently scrambled
                    // block as the CDF. Thus training never sees the sample it guides.
                    uvec2 words = uvec2(0);
                    if (probe.source.x != 0xffffffffu)
                    {
                        words.x                       = floatBitsToUint(PreviousProbeLighting(probe.source.x, 10u)[lane + 1u]);
                        words.y                       = floatBitsToUint(PreviousProbeLighting(probe.source.x, 11u)[lane + 1u]);
                        ProbeLobe lobe                = ProbeReadLobe(words.x, words.y);
                        vec4      statistics          = PreviousProbeLighting(probe.source.x, 9u);
                        float     meanSquare          = statistics.x * statistics.x;
                        float     observationVariance = max(statistics.w, statistics.y - meanSquare);
                        float     independent = statistics.z * meanSquare / max(observationVariance + meanSquare, 1e-30);
                        // One exceptionally bright sample alone cannot localize a source.
                        vec2 shape = unpackHalf2x16(words.y);
                        shape.x    = clamp(lobe.concentration * independent / (independent + 1.0), .0001, .999);
                        if (words.y != 0u)
                        {
                            words.y = packHalf2x16(shape);
                        }
                    }
                    ProbeStoreCDF(index, 34u + lane, words.x);
                    ProbeStoreCDF(index, 37u + lane, words.y);
                }
                if (gl_SubgroupSize == 32u)
                {
                    // Constant-shift 32-lane Hillis-Steele scan: 5 SHFL.UP instructions + 2 barriers instead of 12 barriers.
                    uint  sgLane = gl_SubgroupInvocationID;
                    float up     = subgroupShuffleUp(w, 1u);
                    if (sgLane >= 1u)  w += up;
                    up = subgroupShuffleUp(w, 2u);
                    if (sgLane >= 2u)  w += up;
                    up = subgroupShuffleUp(w, 4u);
                    if (sgLane >= 4u)  w += up;
                    up = subgroupShuffleUp(w, 8u);
                    if (sgLane >= 8u)  w += up;
                    up = subgroupShuffleUp(w, 16u);
                    if (sgLane >= 16u) w += up;
                    if (lane < 32u)
                    {
                        weights[lane] = w;
                    }
                    barrier();
                    if (lane >= 32u)
                    {
                        weights[lane] = w + weights[31];
                    }
                    barrier();
                }
                else
                {
                    weights[lane] = w;
                    barrier();
                    for (uint stride = 1u; stride < 64u; stride <<= 1u)
                    {
                        float add = lane >= stride ? weights[lane - stride] : 0.0;
                        barrier();
                        weights[lane] += add;
                        barrier();
                    }
                }
                // Hold the proposal fixed over a scrambled temporal block. Re-estimating it
                // from earlier samples in this block would correlate their inverse PDF with
                // the stratified sequence and bias the estimator.
                if (lane < 32u)
                {
                    vec2 endpoints = vec2(weights[2u * lane], weights[2u * lane + 1u]) / weights[63];
                    ProbeStoreCDF(index, lane, packUnorm2x16(endpoints));
                }
                if (lane == 0u)
                {
                    ProbeRefreshLights(index, batches, coldAge);
                }
            }
        }
#ifdef SCREEN_PROBE_SAMPLE_HITS
        // Draw the direction of every recorded sample from the shared proposal before tracing hits.
        // Samples below the probe's horizon are resolved dark here; the rest wait for the hit trace.
        barrier();
        if (lane < 8u)
        {
            vec3  axis;
            float lobe;
            float w = ProbeLoadLightGuide(uvec2(sharedCDF[32u], sharedCDF[33u]), lane, probe.position.xyz,
                                          probe.normal.xyz, axis, lobe);
            guideAxes[lane]  = axis;
            guideLobes[lane] = lobe;
            float sum        = w;
            sum             += subgroupShuffleXor(sum, 1u);
            sum             += subgroupShuffleXor(sum, 2u);
            sum             += subgroupShuffleXor(sum, 4u);
            guideWeights[lane] = w / max(sum, 1e-20);
            if (lane == 0u)
            {
                guideWeightSum = sum;
            }
        }
        else if (lane == 8u)
        {
            float learnedSum = 0.0;
            bool  mature     = ProbeColdAge(index) > kProbeColdFrames;
            for (uint i = 0u; i < 3u; ++i)
            {
                ProbeLobe lb    = mature ? ProbeReadLobe(sharedCDF[34u + i], sharedCDF[37u + i])
                                         : ProbeLobe(vec3(0, 0, 1), 0.0, 0.0);
                guideLearned[i] = lb;
                learnedSum     += lb.weight;
            }
            if (mature)
            {
                float invLearned = 1.0 / max(learnedSum, 1e-20);
                for (uint i = 0u; i < 3u; ++i)
                {
                    guideLearned[i].weight *= invLearned;
                }
            }
            guideLearnedWeight = learnedSum;
        }
        barrier();
        uint totalSamples = batches * uint(ZEN_SCREEN_PROBE_RAYS);
        if (lane < totalSamples)
        {
            uint  seed       = ProbeAnchorSeed(probe);
            float weightSum  = guideWeightSum;
            bool  hasLearned = guideLearnedWeight > 0.0;
            for (uint sampleIndex = lane; sampleIndex < totalSamples; sampleIndex += 64u)
            {
                uint ray       = sampleIndex % uint(ZEN_SCREEN_PROBE_RAYS);
                uint batch     = sampleIndex / uint(ZEN_SCREEN_PROBE_RAYS);
                vec2 u         = ProbeBatchSample(index, seed, ray, batch, batches);
                vec4 sampleRay = ProbeSampleDirection(index, ray, probe, u, weightSum, hasLearned);
                uint address   = ProbeRecordAddress(ProbeRecordSlot(index, ray, batch));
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
        if (lane == 0u && batches > 0u)
        {
            uint batchBase = atomicAdd(activeProbeArgs[3].w, batches);
            atomicMax(activeProbeArgs[3].y, batchBase + batches);
            for (uint b = 0u; b < batches; ++b)
            {
                activeBatchList[batchBase + b] = (index << 3u) | b;
            }
        }
#endif
    }
}
