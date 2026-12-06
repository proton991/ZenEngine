#define SCREEN_LIGHT_WRITE
#ifdef SCREEN_PROBE_INTEGRATE_HITS
// Recorded hits are accumulated here.
#    define SCREEN_PROBE_HITS_READ
#else
#    define SCREEN_RAYS_READ
#endif
#define SCREEN_CDF_READ
#define SCREEN_REPROJECT_LANES uint(ZEN_SCREEN_PROBE_RAYS)
#define SCREEN_REPROJECT_SLOTS 4u
#define SCREEN_REPROJECT_SLOT  gl_LocalInvocationID.y
#define SCREEN_PROBE_COMPUTE
#include "screen_probe.glsl"
const uint kIntegrateProbesPerGroup = 4u;
// Pack four 16-lane probes per 64-thread workgroup so warps execute at full occupancy.
layout(local_size_x = ZEN_SCREEN_PROBE_RAYS, local_size_y = kIntegrateProbesPerGroup) in;
shared vec4  sum[kIntegrateProbesPerGroup][ZEN_SCREEN_PROBE_RAYS][8];
shared float batchWeight[kIntegrateProbesPerGroup][2];
shared float frameAlpha[kIntegrateProbesPerGroup][2];
const uint   kStatistics = 8u, kSource = 10u;
shared vec4  pastIrradiance[kIntegrateProbesPerGroup][2];
// The trace already returns the directional first moment of every lane. Keep
// separate angular sectors: a single mean can point between two bright surfaces.
shared vec4  observedDirection[kIntegrateProbesPerGroup][ZEN_SCREEN_PROBE_RAYS];
shared uint  observedSector[kIntegrateProbesPerGroup][ZEN_SCREEN_PROBE_RAYS];
shared uvec2 currentLobes[kIntegrateProbesPerGroup][3];
#ifdef SCREEN_PROBE_INTEGRATE_HITS
#    include "screen_probe_hits.glsl"
#    include "screen_probe_moments.glsl"
// This lane's recorded samples as the packed moments of both signals.
void ProbeAccumulateHits(ScreenProbe probe, uint index, uint ray, uint batches, mat3 basis, out uvec4 packed[2])
{
    mat4x3 moments[2] = {mat4x3(0), mat4x3(0)};
    for (uint batch = 0u; batch < batches; ++batch)
    {
        uint address   = ProbeRecordAddress(ProbeRecordSlot(index, ray, batch));
        uint flags     = probeHits[address];
        vec4 sampleRay = ProbeHitSample(address);
        if ((flags & kHitTransmittedSky) != 0u)
        {
            ProbeAddSample(moments, basis, probe.normal.xyz, sampleRay, ProbeUnpackRGBE(probeHits[address + 1u]), false, true);
            ProbeAddSample(moments, basis, probe.normal.xyz, sampleRay, ProbeUnpackRGBE(probeHits[address + 2u]), true, true);
        }
        else
        {
            ProbeAddSample(moments, basis, probe.normal.xyz, sampleRay, ProbeHitRadiance(address), (flags & kHitSurface) != 0u,
                           (flags & kHitValid) != 0u);
        }
    }
    for (uint signal = 0u; signal < 2u; ++signal)
    {
        packed[signal] = ProbePackMoments(moments[signal], batches);
    }
}
#endif
// Each lane's nearest qualifying surface: direction along the probe plane and distance (1e30: none).
shared vec4 nearSurface[kIntegrateProbesPerGroup][ZEN_SCREEN_PROBE_RAYS];
shared vec4 resolvedNearest[kIntegrateProbesPerGroup];
// Screen distance in pixels the near-surface search reaches: twice the young filter's widest radius (192 pixels in
// screen_probe_filter.glsl), so a junction is found for every neighbour that footprint can reach.
const float kProbeNearSurfaceReach = 384.0;
// Estimate the closest junction between the receiver plane and a visible facing surface.
// Centre the spiral on the world anchor, which can drift from the current tile's placement pixel.
// Inner taps (< one probe spacing) sample the L1-hot G-buffer for sub-tile corner accuracy;
// outer taps (8..384 px) read the L2-resident base ScreenProbes grid instead of thrashing DRAM across 4K G-buffers.
vec4 ProbeNearSurfaceSample(ScreenProbe probe, uint lane)
{
    vec4  nearest = vec4(0, 0, 0, 1e30);
    float inner   = .5 * float(screenProbe.spacing);
    vec2  center  = ProbeProject(probe.position.xyz, screenProbe.projectionView);
    for (uint step = 0u; step < 2u; ++step)
    {
        float order      = float(lane * 2u + step) + .5;
        float radius     = inner * pow(kProbeNearSurfaceReach / inner, order / float(2u * uint(ZEN_SCREEN_PROBE_RAYS)));
        float angle      = order * 2.3999632; // Golden angle.
        vec2  samplePos  = center + radius * vec2(cos(angle), sin(angle));
        vec3  otherPos   = vec3(0);
        vec3  faceNormal = vec3(0);
        bool  hasSurface = false;
        if (radius < float(screenProbe.spacing))
        {
            ivec2 pixel = ivec2(floor(samplePos));
            if (HybridInView(pixel) && texelFetch(receiverDepth, pixel, 0).r < 1.0 && texelFetch(receiverSurface, pixel, 0).g != 0u)
            {
                otherPos   = HybridPosition(pixel);
                faceNormal = HybridGeometricNormal(pixel);
                hasSurface = true;
            }
        }
        else
        {
            ivec2 tile = ivec2(floor(samplePos / float(screenProbe.spacing)));
            if (all(greaterThanEqual(tile, ivec2(0))) && all(lessThan(tile, ivec2(screenProbe.grid.xy))))
            {
                ScreenProbe sampleProbe = probes[uint(tile.x) + uint(tile.y) * screenProbe.grid.x];
                if (sampleProbe.position.w != 0.0)
                {
                    otherPos   = sampleProbe.position.xyz;
                    faceNormal = sampleProbe.normal.xyz;
                    hasSurface = true;
                }
            }
        }
        if (hasSurface)
        {
            vec3  toSurface  = otherPos - probe.position.xyz;
            float span       = length(toSurface);
            float height     = dot(toSurface, probe.normal.xyz);
            vec3  tangent    = faceNormal - dot(faceNormal, probe.normal.xyz) * probe.normal.xyz;
            float slope      = length(tangent);
            float separation = -dot(faceNormal, toSurface);
            if (height > .25 * span && slope > .5 && separation > 0.0)
            {
                // The shortest path to the intersection runs along the projected face normal.
                // Limit extrapolation from distant samples on a finite face or silhouette.
                float reach = max(separation / slope, .25 * span);
                if (reach < nearest.w)
                {
                    nearest = vec4(-tangent, reach);
                }
            }
        }
    }
    return nearest;
}
void ProbeObserveDirection(uint slot, uint lane, mat3 basis)
{
    vec4  sh                      = .2126 * sum[slot][lane][4] + .7152 * sum[slot][lane][5] + .0722 * sum[slot][lane][6];
    float weight                  = HybridLuminance(sum[slot][lane][7].rgb);
    vec3  mean                    = sh.x > 0.0 ? .5773502692 * sh.yzw / sh.x : vec3(0);
    vec2  tangent                 = vec2(dot(basis[0], mean), dot(basis[1], mean));
    vec3  sector                  = vec3(tangent.x, -.5 * tangent.x + .8660254 * tangent.y, -.5 * tangent.x - .8660254 * tangent.y);
    observedSector[slot][lane]    = sector.x >= max(sector.y, sector.z) ? 0u : sector.y >= sector.z ? 1u : 2u;
    observedDirection[slot][lane] = vec4(mean * weight, weight);
}
void ProbeFitLobe(uint slot, ScreenProbe probe, uint sector, bool history)
{
    vec4 observed = vec4(0);
    for (uint lane = 0u; lane < uint(ZEN_SCREEN_PROBE_RAYS); ++lane)
    {
        if (observedSector[slot][lane] == sector)
        {
            observed += observedDirection[slot][lane];
        }
    }
    if (history)
    {
        uint      a      = floatBitsToUint(PreviousProbeLighting(probe.source.x, kSource)[1u + sector]);
        uint      b      = floatBitsToUint(PreviousProbeLighting(probe.source.x, kSource + 1u)[1u + sector]);
        ProbeLobe prior  = ProbeReadLobe(a, b);
        vec4      moment = vec4(prior.axis * prior.concentration, 1.0) * prior.weight;
        observed         = mix(moment, observed, frameAlpha[slot][1]);
    }
    currentLobes[slot][sector] = ProbeWriteLobe(observed);
}
void main()
{
    uint        slot     = gl_LocalInvocationID.y;
    uint        lane     = gl_LocalInvocationID.x;
    uint        index    = ProbeGroupIndex() * kIntegrateProbesPerGroup + slot;
    bool        inBounds = index < screenProbe.grid.w;
    ScreenProbe probe    = inBounds ? probes[index] : ScreenProbe(vec4(0), vec4(0, 0, 1, 0), uvec4(0xffffffffu, 0u, 0u, 0u));
    bool        valid    = inBounds && probe.position.w != 0.0;
    if (inBounds && !valid && lane < uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS))
    {
        // An empty placement has no reprojectable radiance. Clear the two diffuse signals and their guides.
        probeLighting[ProbeLightingAddress(index, lane)] = vec4(0);
    }
    bool history      = valid && probe.source.x != 0xffffffffu && screenProbe.control.z != 0.0;
    bool relocated    = history && any(notEqual(probe.position.xyz, PreviousProbe(probe.source.x).position.xyz));
    bool reuseNearest = history && !relocated && hybrid.resolution.w != 0u && (probe.source.x >> 30u) == 0u;
    if (valid && !reuseNearest)
    {
        nearSurface[slot][lane] = ProbeNearSurfaceSample(probe, lane);
    }
    barrier();
    if (valid && lane == 0u)
    {
        if (reuseNearest)
        {
            float surface   = PreviousProbeLighting(probe.source.x, kSource).x;
            uint  direction = floatBitsToUint(PreviousProbeLighting(probe.source.x, kSource + 1u).x);
            resolvedNearest[slot] = vec4(DecodeGBufferNormal(unpackUnorm2x16(direction)), surface);
        }
        else
        {
            vec4 nearest = nearSurface[slot][0];
            for (uint other = 1u; other < uint(ZEN_SCREEN_PROBE_RAYS); ++other)
            {
                nearest = nearSurface[slot][other].w < nearest.w ? nearSurface[slot][other] : nearest;
            }
            resolvedNearest[slot] = nearest.w < 1e29 && dot(nearest.xyz, nearest.xyz) > 0.0
                                      ? vec4(normalize(nearest.xyz), nearest.w)
                                      : vec4(probe.normal.xyz, 0.0);
        }
    }
    barrier();
    vec4 nearest = valid ? resolvedNearest[slot] : vec4(0);
    uint batches = 1u;
    if (valid)
    {
        batches    = ProbeScheduledBatches(index);
        mat3 basis = HybridBasis(probe.normal.xyz);
#ifdef SCREEN_PROBE_INTEGRATE_HITS
        uvec4 packedSignals[2];
        ProbeAccumulateHits(probe, index, lane, batches, basis, packedSignals);
#else
        uint  address          = (index * uint(ZEN_SCREEN_PROBE_RAYS) + lane) * 4u;
        uvec4 packedSignals[2] = {floatBitsToUint(vec4(screenRays[address], screenRays[address + 1u])),
                                  floatBitsToUint(vec4(screenRays[address + 2u], screenRays[address + 3u]))};
#endif
        for (uint signal = 0u; signal < 2u; ++signal)
        {
            uvec4 packed = packedSignals[signal];
            vec3  energy = ProbeUnpackRGBE(packed.x);
            vec3  x = HybridUnpackSignedRGBE(packed.y), y = HybridUnpackSignedRGBE(packed.z), z = ProbeUnpackRGBE(packed.w);
            for (uint channel = 0u; channel < 3u; ++channel)
            {
                vec3 directionMoment = basis * vec3(x[channel], y[channel], z[channel]);
                sum[slot][lane][signal * 4u + channel] =
                    vec4(.2820947918 * energy[channel], .4886025119 * directionMoment) / float(ZEN_SCREEN_PROBE_RAYS);
            }
            vec3  irradiance                  = z / (HYBRID_PI * float(ZEN_SCREEN_PROBE_RAYS));
            float luminance                   = dot(irradiance, vec3(.2126, .7152, .0722));
            sum[slot][lane][signal * 4u + 3u] = vec4(irradiance, luminance * luminance);
        }
        ProbeObserveDirection(slot, lane, basis);
    }
    // ProbeHistoryFootprint executes uniform workgroup barriers and also synchronizes sum[]/observed*.
    ProbeHistoryFootprint(probe, nearest, lane, valid && relocated);
    if (valid && relocated)
    {
        history = pastWeightSum[slot] > 1e-4;
    }
    for (uint stride = uint(ZEN_SCREEN_PROBE_RAYS / 2); stride != 0u; stride /= 2u)
    {
        if (valid && lane < stride)
        {
            for (uint item = 0u; item < 8u; ++item)
            {
                sum[slot][lane][item] += sum[slot][lane + stride][item];
            }
        }
        barrier();
    }
    if (valid && lane < 2u)
    {
        vec4 statistics = history ? (relocated ? ProbePastValue(probe, kStatistics + lane)
                                               : PreviousProbeLighting(probe.source.x, kStatistics + lane))
                                  : vec4(0);
        // A re-placed probe inherits its footprint's age, but only the share of that history that
        // ProbeRelocatedBatches retains applies here. Record that share in frames, so the spatial filter
        // widens a re-placed probe's footprint and the gather and pixel history see its actual noise.
        float retained = 1.0;
        if (history && relocated)
        {
            float spatialVariance;
            pastIrradiance[slot][lane]  = ProbePastValue(probe, lane * 4u + 3u, spatialVariance);
            retained                    = ProbeRelocatedBatches(statistics, 1.0, spatialVariance);
            statistics.z               *= retained;
        }
        // `maturity` counts the frames this probe has been observed, up to its lifetime cap; the spatial filter,
        // gather and pixel history read that age. The blend only uses the configured history window.
        float maturity  = history && (lane == 0u || hybrid.bounce.y != 0u) ? min(statistics.z + 1.0, probe.normal.w) : 1.0;
        float luminance = dot(sum[slot][0][lane * 4u + 3u].rgb, vec3(.2126, .7152, .0722));
        float variance  = max((float(ZEN_SCREEN_PROBE_RAYS) * sum[slot][0][lane * 4u + 3u].w - luminance * luminance)
                                  / float(ZEN_SCREEN_PROBE_RAYS - 1),
                              0.0);
        // A window that shortened on an observed change made its probe's noise jump for a few frames, which showed
        // as flicker. The window is constant: any change fades through it.
        float window         = ProbeHistoryWindow(maturity);
        float previousWindow = min(max(statistics.z, 1e-6), ProbeHistoryLimit());
        // Each batch carries an independent estimate. The history's accumulated batches cover its own window.
        float previousBatches = 0.0;
        if (history && relocated)
        {
            previousBatches = pastIrradiance[slot][lane].w * retained;
        }
        else if (history)
        {
            previousBatches = PreviousProbeLighting(probe.source.x, lane * 4u + 3u).w;
        }
        // The first estimate uses untrained proposals. Keep its full radiance but give later guided batches more weight.
        float observation = history || screenProbe.layoutInfo.w == 1u ? float(batches) : 1.0;
        // A re-placed probe's retained age can be below one frame; its batches are already discounted, so a
        // history that has not reached the window keeps all of them.
        batchWeight[slot][lane] = observation + previousBatches * ((window - 1.0) / previousWindow);
        float alpha             = observation / max(batchWeight[slot][lane], 1e-20);
        frameAlpha[slot][lane]  = alpha;
        probeLighting[index * uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS) + kStatistics + lane] =
            vec4(mix(statistics.x, luminance, alpha), mix(statistics.y, luminance * luminance, alpha), maturity,
                 mix(statistics.w, variance, alpha));
    }
    barrier();
    if (valid && lane < 3u)
    {
        ProbeFitLobe(slot, probe, lane, history);
    }
    barrier();
    if (valid)
    {
        if (lane < 2u)
        {
            float surface = lane == 0u ? nearest.w : uintBitsToFloat(packUnorm2x16(EncodeGBufferNormal(nearest.xyz)));
            uvec3 words   = uvec3(currentLobes[slot][0][lane], currentLobes[slot][1][lane], currentLobes[slot][2][lane]);
            probeLighting[index * uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS) + kSource + lane] =
                vec4(surface, uintBitsToFloat(words));
        }
        if (lane < 8u)
        {
            uint signal = lane / 4u;
            vec4 result = sum[slot][0][lane];
            if (history)
            {
                vec4  previous = relocated ? ((lane & 3u) == 3u ? pastIrradiance[slot][signal] : ProbePastValue(probe, lane))
                                           : PreviousProbeLighting(probe.source.x, lane);
                float alpha    = frameAlpha[slot][signal];
                result         = mix(previous, result, alpha);
            }
            if ((lane & 3u) == 3u)
            {
                result.w = batchWeight[slot][signal];
            }
            probeLighting[index * uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS) + lane] = result;
        }
    }
}
