#define SCREEN_LIGHT_WRITE
#ifdef SCREEN_PROBE_INTEGRATE_HITS
// Recorded hits are accumulated here.
#    define SCREEN_PROBE_HITS_READ
#else
#    define SCREEN_RAYS_READ
#endif
#define SCREEN_CDF_READ
#define SCREEN_REPROJECT_LANES uint(ZEN_SCREEN_PROBE_RAYS)
#define SCREEN_PROBE_COMPUTE
#include "screen_probe.glsl"
layout(local_size_x = ZEN_SCREEN_PROBE_RAYS) in;
shared vec4  sum[ZEN_SCREEN_PROBE_RAYS][8];
shared float batchWeight[2];
shared float frameAlpha[2];
const uint   kStatistics = 8u, kSource = 10u;
shared vec4  pastIrradiance[2];
// The trace already returns the directional first moment of every lane. Keep
// separate angular sectors: a single mean can point between two bright surfaces.
shared vec4  observedDirection[ZEN_SCREEN_PROBE_RAYS];
shared uint  observedSector[ZEN_SCREEN_PROBE_RAYS];
shared uvec2 currentLobes[3];
#ifdef SCREEN_PROBE_INTEGRATE_HITS
#    include "screen_probe_hits.glsl"
#    include "screen_probe_moments.glsl"
// This lane's recorded samples as the packed moments of both signals.
void ProbeAccumulateHits(ScreenProbe probe, uint index, uint ray, uint batches, mat3 basis, out uvec4 packed[2])
{
    mat4x3 moments[2] = {mat4x3(0), mat4x3(0)};
    if (probe.position.w != 0.0)
    {
        for (uint batch = 0u; batch < batches; ++batch)
        {
            uint address = ProbeRecordAddress(ProbeRecordSlot(index, ray, batch));
            uint flags   = probeHits[address];
            ProbeAddSample(moments, basis, probe.normal.xyz, ProbeHitSample(address), ProbeHitRadiance(address),
                           (flags & kHitSurface) != 0u, (flags & kHitValid) != 0u);
        }
    }
    for (uint signal = 0u; signal < 2u; ++signal)
    {
        packed[signal] = ProbePackMoments(moments[signal], batches);
    }
}
#endif
// Each lane's nearest qualifying surface: direction along the probe plane and distance (1e30: none).
shared vec4 nearSurface[ZEN_SCREEN_PROBE_RAYS];
// Screen distance in pixels the near-surface search reaches: twice the young filter's widest radius (192 pixels in
// screen_probe_filter.glsl), so a junction is found for every neighbour that footprint can reach.
const float kProbeNearSurfaceReach = 384.0;
// Estimate the closest junction between the receiver plane and a visible facing surface.
// Centre the spiral on the world anchor, which can drift from the current tile's placement pixel.
vec4 ProbeNearSurfaceSample(ScreenProbe probe, uint lane)
{
    vec4  nearest = vec4(0, 0, 0, 1e30);
    float inner   = .5 * float(screenProbe.spacing);
    vec2  center  = ProbeProject(probe.position.xyz, screenProbe.projectionView);
    for (uint step = 0u; step < 2u; ++step)
    {
        float order  = float(lane * 2u + step) + .5;
        float radius = inner * pow(kProbeNearSurfaceReach / inner, order / float(2u * uint(ZEN_SCREEN_PROBE_RAYS)));
        float angle  = order * 2.3999632; // Golden angle.
        ivec2 pixel  = ivec2(floor(center + radius * vec2(cos(angle), sin(angle))));
        if (HybridInView(pixel) && texelFetch(receiverDepth, pixel, 0).r < 1.0 && texelFetch(receiverSurface, pixel, 0).g != 0u)
        {
            vec3  toSurface  = HybridPosition(pixel) - probe.position.xyz;
            float span       = length(toSurface);
            float height     = dot(toSurface, probe.normal.xyz);
            vec3  faceNormal = HybridGeometricNormal(pixel);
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
// Anti-lag, as the per-pixel denoiser's ClampSlowColor does with its fast history (gi_denoise_history_fix.glsl, after
// NVIDIA's ReBLUR): each probe also keeps a short-window luminance per signal in kProbeFastVector.
const float kProbeFastFrames = 4.0;
// The change test pools the previous frame's base probes over this many tiles on each side.
const int kProbeChangeReach = 2;
// Per lane and signal: summed weight, weighted fast-minus-slow gap, weighted squared gap, weighted slow mean; and the
// summed squared weights, for the effective number of pooled probes.
shared vec4  changeSums[ZEN_SCREEN_PROBE_RAYS][2];
shared float changeWeightSquares[ZEN_SCREEN_PROBE_RAYS];
shared float fastLuminance[2];
shared float measuredChange[2];
// This lane's share of the change evidence around the probe's previous position: the previous frame's base probes on
// the probe's plane in a square tile neighbourhood. One probe's gap is mostly noise; a lighting change moves every
// probe the same way. The gaps' own scatter measures that noise, as ReBLUR measures it from neighbourhood moments:
// a per-probe variance estimate is dominated by rare bright hits and hid real changes.
void ProbeChangeEvidence(ScreenProbe probe, uint lane)
{
    uint  frame   = probe.source.x >> 30u;
    vec2  pixel   = ProbeProject(probe.position.xyz, screenProbe.previousProjectionViews[frame]);
    ivec2 tile    = ivec2(floor(pixel / float(screenProbe.spacing)));
    int   side    = 2 * kProbeChangeReach + 1;
    vec4  sums[2] = {vec4(0), vec4(0)};
    float squares = 0.0;
    for (uint tap = lane; tap < uint(side * side); tap += uint(ZEN_SCREEN_PROBE_RAYS))
    {
        ivec2 cell = tile + ivec2(int(tap) % side, int(tap) / side) - kProbeChangeReach;
        if (all(greaterThanEqual(cell, ivec2(0))) && all(lessThan(cell, ivec2(screenProbe.grid.xy))))
        {
            uint        index = (uint(cell.x) + screenProbe.grid.x * uint(cell.y)) | (frame << 30u);
            ScreenProbe old   = PreviousProbe(index);
            float weight = old.source.w == probe.source.w ? ProbePlaneWeight(probe.position.xyz, probe.normal.xyz, old) : 0.0;
            if (weight > 0.0)
            {
                vec4 fast  = PreviousProbeLighting(index, kProbeFastVector);
                squares   += weight * weight;
                for (uint signal = 0u; signal < 2u; ++signal)
                {
                    float slow    = PreviousProbeLighting(index, kStatistics + signal).x;
                    float gap     = fast[signal] - slow;
                    sums[signal] += weight * vec4(1.0, gap, gap * gap, slow);
                }
            }
        }
    }
    changeSums[lane][0]       = sums[0];
    changeSums[lane][1]       = sums[1];
    changeWeightSquares[lane] = squares;
}
void ProbeObserveDirection(uint lane, mat3 basis)
{
    vec4  sh                = .2126 * sum[lane][4] + .7152 * sum[lane][5] + .0722 * sum[lane][6];
    float weight            = HybridLuminance(sum[lane][7].rgb);
    vec3  mean              = sh.x > 0.0 ? .5773502692 * sh.yzw / sh.x : vec3(0);
    vec2  tangent           = vec2(dot(basis[0], mean), dot(basis[1], mean));
    vec3  sector            = vec3(tangent.x, -.5 * tangent.x + .8660254 * tangent.y, -.5 * tangent.x - .8660254 * tangent.y);
    observedSector[lane]    = sector.x >= max(sector.y, sector.z) ? 0u : sector.y >= sector.z ? 1u : 2u;
    observedDirection[lane] = vec4(mean * weight, weight);
}
void ProbeFitLobe(ScreenProbe probe, uint sector, bool history)
{
    vec4 observed = vec4(0);
    for (uint lane = 0u; lane < uint(ZEN_SCREEN_PROBE_RAYS); ++lane)
    {
        if (observedSector[lane] == sector)
        {
            observed += observedDirection[lane];
        }
    }
    if (history)
    {
        uint      a      = floatBitsToUint(PreviousProbeLighting(probe.source.x, kSource)[1u + sector]);
        uint      b      = floatBitsToUint(PreviousProbeLighting(probe.source.x, kSource + 1u)[1u + sector]);
        ProbeLobe prior  = ProbeReadLobe(a, b);
        vec4      moment = vec4(prior.axis * prior.concentration, 1.0) * prior.weight;
        observed         = mix(moment, observed, frameAlpha[1]);
    }
    currentLobes[sector] = ProbeWriteLobe(observed);
}
void main()
{
    uint index = ProbeGroupIndex(), lane = gl_LocalInvocationID.x;
    if (index < screenProbe.grid.w)
    {
        ScreenProbe probe = probes[index];
#ifdef SCREEN_PROBE_INTEGRATE_HITS
        uint  batches = ProbeScheduledBatches(index);
        mat3  basis   = HybridBasis(probe.normal.xyz);
        uvec4 packedSignals[2];
        ProbeAccumulateHits(probe, index, lane, batches, basis, packedSignals);
#endif
        if (probe.position.w == 0.0)
        {
            // An empty placement has no reprojectable radiance. Clear the two diffuse signals and their guides.
            if (lane < uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS))
            {
                probeLighting[ProbeLightingAddress(index, lane)] = vec4(0);
            }
            return;
        }
        nearSurface[lane] = ProbeNearSurfaceSample(probe, lane);
        barrier();
        // Store the in-plane direction and distance to the closest junction in the two lobe vectors.
        // Zero distance marks a probe with no contact guide.
        vec4 nearest = nearSurface[0];
        for (uint other = 1u; other < uint(ZEN_SCREEN_PROBE_RAYS); ++other)
        {
            nearest = nearSurface[other].w < nearest.w ? nearSurface[other] : nearest;
        }
        nearest = nearest.w < 1e29 && dot(nearest.xyz, nearest.xyz) > 0.0 ? vec4(normalize(nearest.xyz), nearest.w)
                                                                          : vec4(probe.normal.xyz, 0.0);
#ifndef SCREEN_PROBE_INTEGRATE_HITS
        uint  address          = (index * uint(ZEN_SCREEN_PROBE_RAYS) + lane) * 4u;
        uint  batches          = ProbeScheduledBatches(index);
        mat3  basis            = HybridBasis(probe.normal.xyz);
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
                sum[lane][signal * 4u + channel] =
                    vec4(.2820947918 * energy[channel], .4886025119 * directionMoment) / float(ZEN_SCREEN_PROBE_RAYS);
            }
            vec3  irradiance            = z / (HYBRID_PI * float(ZEN_SCREEN_PROBE_RAYS));
            float luminance             = dot(irradiance, vec3(.2126, .7152, .0722));
            sum[lane][signal * 4u + 3u] = vec4(irradiance, luminance * luminance);
        }
        ProbeObserveDirection(lane, basis);
        bool history   = probe.source.x != 0xffffffffu && screenProbe.control.z != 0.0;
        bool relocated = history && any(notEqual(probe.position.xyz, PreviousProbe(probe.source.x).position.xyz));
        if (relocated)
        {
            ProbeHistoryFootprint(probe, lane);
            history = pastWeightSum > 1e-4;
        }
        if (history)
        {
            ProbeChangeEvidence(probe, lane);
        }
        barrier();
        for (uint stride = uint(ZEN_SCREEN_PROBE_RAYS / 2); stride != 0u; stride /= 2u)
        {
            if (lane < stride)
            {
                for (uint item = 0u; item < 8u; ++item)
                {
                    sum[lane][item] += sum[lane + stride][item];
                }
            }
            barrier();
        }
        if (lane < 2u)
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
                pastIrradiance[lane]  = ProbePastValue(probe, lane * 4u + 3u, spatialVariance);
                retained              = ProbeRelocatedBatches(statistics, 1.0, spatialVariance);
                statistics.z         *= retained;
            }
            // `maturity` counts the frames this probe has been observed, up to its lifetime cap; the spatial filter,
            // gather and pixel history read it as before. The blend keeps at most kProbeHistoryFrames of them.
            float maturity  = history && (lane == 0u || hybrid.bounce.y != 0u) ? min(statistics.z + 1.0, probe.normal.w) : 1.0;
            float luminance = dot(sum[0][lane * 4u + 3u].rgb, vec3(.2126, .7152, .0722));
            float variance  = max((float(ZEN_SCREEN_PROBE_RAYS) * sum[0][lane * 4u + 3u].w - luminance * luminance)
                                      / float(ZEN_SCREEN_PROBE_RAYS - 1),
                                  0.0);
            // The window shortens only on a measured change: past three noise sigmas of the pooled gap it slides toward
            // kProbeFastFrames, fully at six. A one-frame floor drained a lantern dimmed 1,300 times more slowly 32 to 128
            // frames later. Maturity drops with the window and grows back one frame at a time, so the spatial filter
            // widens over the short history (ReBLUR's history fix) and the window never jumps back.
            float window         = min(maturity, kProbeHistoryFrames);
            measuredChange[lane] = 0.0;
            if (history)
            {
                vec4  pooled  = vec4(0);
                float squares = 0.0;
                for (uint other = 0u; other < uint(ZEN_SCREEN_PROBE_RAYS); ++other)
                {
                    pooled  += changeSums[other][lane];
                    squares += changeWeightSquares[other];
                }
                // At least four effective probes, so a scatter estimate from a handful cannot read as agreement.
                float probes = squares > 0.0 ? pooled.x * pooled.x / squares : 0.0;
                if (probes >= 4.0)
                {
                    float mean           = pooled.y / pooled.x;
                    float sigma          = sqrt(max(pooled.z / pooled.x - mean * mean, 0.0) / (probes - 1.0));
                    sigma                = max(sigma, .02 * max(pooled.w, 0.0) / pooled.x);
                    float change         = clamp((abs(mean) / max(sigma, 1e-12) - 3.0) / 3.0, 0.0, 1.0);
                    measuredChange[lane] = change;
                    if (change > 0.0)
                    {
                        window   = mix(window, min(window, kProbeFastFrames), change);
                        maturity = min(maturity, window);
                    }
                }
            }
            vec4 fastPrevious = vec4(luminance);
            if (history && relocated)
            {
                fastPrevious = ProbePastValue(probe, kProbeFastVector);
            }
            else if (history)
            {
                fastPrevious = PreviousProbeLighting(probe.source.x, kProbeFastVector);
            }
            fastLuminance[lane]  = mix(fastPrevious[lane], luminance, 1.0 / min(maturity, kProbeFastFrames));
            float previousWindow = min(max(statistics.z, 1e-6), kProbeHistoryFrames);
            // Each batch carries an independent estimate. The history's accumulated batches cover its own window.
            float previousBatches = 0.0;
            if (history && relocated)
            {
                previousBatches = pastIrradiance[lane].w * retained;
            }
            else if (history)
            {
                previousBatches = PreviousProbeLighting(probe.source.x, lane * 4u + 3u).w;
            }
            float observation = float(batches);
            // A re-placed probe's retained age can be below one frame; its batches are already discounted, so a
            // history that has not reached the window keeps all of them.
            batchWeight[lane] = observation + previousBatches * ((window - 1.0) / previousWindow);
            float alpha       = observation / max(batchWeight[lane], 1e-20);
            frameAlpha[lane]  = alpha;
            probeLighting[index * uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS) + kStatistics + lane] =
                vec4(mix(statistics.x, luminance, alpha), mix(statistics.y, luminance * luminance, alpha), maturity,
                     mix(statistics.w, variance, alpha));
        }
        barrier();
        if (lane < 3u)
        {
            ProbeFitLobe(probe, lane, history);
        }
        barrier();
        if (lane < 2u)
        {
            float surface = lane == 0u ? nearest.w : uintBitsToFloat(packUnorm2x16(EncodeGBufferNormal(nearest.xyz)));
            uvec3 words   = uvec3(currentLobes[0][lane], currentLobes[1][lane], currentLobes[2][lane]);
            probeLighting[index * uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS) + kSource + lane] =
                vec4(surface, uintBitsToFloat(words));
            if (lane == 0u)
            {
                probeLighting[index * uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS) + kProbeFastVector] =
                    vec4(fastLuminance[0], fastLuminance[1], measuredChange[0], measuredChange[1]);
            }
        }
        if (lane < 8u)
        {
            uint signal = lane / 4u;
            vec4 result = sum[0][lane];
            if (history)
            {
                vec4  previous = relocated ? ((lane & 3u) == 3u ? pastIrradiance[signal] : ProbePastValue(probe, lane))
                                           : PreviousProbeLighting(probe.source.x, lane);
                float alpha    = frameAlpha[signal];
                result         = mix(previous, result, alpha);
            }
            if ((lane & 3u) == 3u)
            {
                result.w = batchWeight[signal];
            }
            probeLighting[index * uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS) + lane] = result;
        }
    }
}
