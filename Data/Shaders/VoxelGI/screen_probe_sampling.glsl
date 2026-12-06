#ifndef ZEN_SCREEN_PROBE_SAMPLING
#define ZEN_SCREEN_PROBE_SAMPLING
#ifndef SCREEN_PROBE_CDF_WORD
#    define SCREEN_PROBE_CDF_WORD(index, word) probeCDF[(index) * screenProbe.layoutInfo.z + (word)]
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
    vec2 pair  = unpackUnorm2x16(SCREEN_PROBE_CDF_WORD(index, entry / 2u));
    return boundary == 0u ? 0.0 : pair[entry & 1u];
}
#ifdef SCREEN_PROBE_SHARED_GUIDES
#    define PROBE_GUIDE_AXIS(i)    guideAxes[(i)]
#    define PROBE_GUIDE_WEIGHT(i)  guideWeights[(i)]
#    define PROBE_GUIDE_LOBE(i)    guideLobes[(i)]
#    define PROBE_GUIDE_LEARNED(i) guideLearned[(i)]
vec4 ProbeSampleDirection(uint index, uint ray, ScreenProbe probe, vec2 u, float weightSum, bool hasLearned)
#else
#    define PROBE_GUIDE_AXIS(i)    axes[(i)]
#    define PROBE_GUIDE_WEIGHT(i)  weights[(i)]
#    define PROBE_GUIDE_LOBE(i)    lobes[(i)]
#    define PROBE_GUIDE_LEARNED(i) learned[(i)]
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
#endif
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
        while (selected < 7u && ring >= PROBE_GUIDE_WEIGHT(selected))
        {
            ring -= PROBE_GUIDE_WEIGHT(selected);
            ++selected;
        }
        ring      = clamp(ring / max(PROBE_GUIDE_WEIGHT(selected), 1e-20), 0.0, 1.0);
        direction = ProbeLightSample(PROBE_GUIDE_AXIS(selected), vec2(ring, u.y), PROBE_GUIDE_LOBE(selected));
    }
    else if (ray < hemisphereCount + localCount + learnedCount)
    {
        float select = (float(ray - hemisphereCount - localCount) + u.x) / float(learnedCount);
        uint  group  = 0u;
        while (group < 2u && select >= PROBE_GUIDE_LEARNED(group).weight)
        {
            select -= PROBE_GUIDE_LEARNED(group).weight;
            ++group;
        }
        ProbeLobe chosen = PROBE_GUIDE_LEARNED(group);
        u.x              = clamp(select / max(chosen.weight, 1e-20), 0.0, 1.0);
        direction        = HybridHenyeyGreensteinSample(chosen.axis, u, chosen.concentration);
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
    if (localCount != 0u)
    {
        for (uint i = 0u; i < 8u; ++i)
        {
            float w = PROBE_GUIDE_WEIGHT(i);
            if (w > 0.0)
            {
                localPdf += w * ProbeLightPDF(PROBE_GUIDE_AXIS(i), direction, PROBE_GUIDE_LOBE(i));
            }
        }
    }
    float learnedPdf = 0.0;
    if (learnedCount != 0u)
    {
        for (uint i = 0u; i < 3u; ++i)
        {
            ProbeLobe lobe = PROBE_GUIDE_LEARNED(i);
            if (lobe.weight > 0.0)
            {
                vec3 chord  = direction - lobe.axis;
                learnedPdf += lobe.weight * HybridHenyeyGreensteinPDF(.5 * dot(chord, chord), lobe.concentration);
            }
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
float ProbeLoadLightGuide(uvec2 lightIndices, uint slot, vec3 position, vec3 normal, out vec3 axis, out float lobe)
{
    int lightIndex = int((lightIndices[slot / 4u] >> ((slot % 4u) * 6u)) & 63u) - 1;
    lobe           = kProbeLightAnisotropy;
    axis           = vec3(0);
    float weight   = 0.0;
    if (lightIndex >= 0 && lightIndex <= int(sceneUbo.lightInfo.x))
    {
        SceneLight light = lightIndex == int(sceneUbo.lightInfo.x) ? sceneUbo.cameraLight : sceneUbo.lights[lightIndex];
        vec3       delta = light.positionRange.xyz - position;
        float      dist2 = dot(delta, delta);
        if (dist2 > 1e-12 && light.directionType.w > .5)
        {
            vec4 guide = ProbeReflectedGuide(lightIndex, delta, sqrt(dist2));
            lobe       = guide.w;
            axis       = guide.xyz;
            weight     = HybridLuminance(light.colorIntensity.rgb) * light.colorIntensity.w
                       * ProbeLightProjection(dot(normal, axis)) / dist2;
        }
    }
    return weight;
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
    uvec2 lightIndices = uvec2(SCREEN_PROBE_CDF_WORD(index, 32u), SCREEN_PROBE_CDF_WORD(index, 33u));
    float weightSum    = 0.0;
    for (uint i = 0u; i < 8u; ++i)
    {
        vec3  axis;
        float lobe;
        weights[i]  = ProbeLoadLightGuide(lightIndices, i, probe.position.xyz, probe.normal.xyz, axis, lobe);
        axes[i]     = axis;
        lobes[i]    = lobe;
        weightSum  += weights[i];
    }
    for (uint i = 0u; i < 8u; ++i)
    {
        weights[i] /= max(weightSum, 1e-20);
    }
    learnedWeight = 0.0;
    if (ProbeColdAge(index) > kProbeColdFrames)
    {
        for (uint i = 0u; i < 3u; ++i)
        {
            learned[i]     = ProbeReadLobe(SCREEN_PROBE_CDF_WORD(index, 34u + i), SCREEN_PROBE_CDF_WORD(index, 37u + i));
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
#endif
