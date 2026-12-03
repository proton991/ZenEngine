#define SCREEN_PROBE_COMPUTE
#include "screen_probe.glsl"
layout(std430, set = 1, binding = 87) writeonly buffer FilteredScreenProbeLighting
{
    vec4 filteredProbeLighting[];
};
#ifdef PROBE_FILTER_VERTICAL
layout(std430, set = 1, binding = 115) readonly buffer HorizontalScreenProbeLighting
{
    vec4 horizontalLighting[];
};
// Per probe: the light the young-probe limit removed from each output coefficient, then the total
// weight with which its coplanar neighbours receive it (screen_probe_spread.comp).
layout(std430, set = 1, binding = 99) writeonly buffer ScreenProbeClipped
{
    vec4 clippedProbeLighting[];
};
#endif
#define PROBE_SIGNALS 2u
#define SignalValues  vec2
// Jittered probes hold one frame of rays each and share one footprint. Lumen filters 16-pixel tiles with three
// 3 x 3 passes, a spread of about 23 pixels; the kernel below spreads (radius + 1) / 2 tiles, the same at 40 pixels.
const float kJitteredFilterRadius = 24.0;
// probeFilterDirect: the radius cap of the two-dimensional pass in spacings, and the tiles around an anchor's own tile
// that hold every anchor within its kernel (each holder lies within one tile of the tile its anchor projects into).
const int  kProbeFilterDirectRadius = 3;
const int  kProbeFilterDirectWindow = kProbeFilterDirectRadius + 2;
const uint kProbeFilterReference = 1u, kProbeFilterFast = 2u;
// The fast form gathers by anchor every probe whose radius is within this many spacings (chains of about 256 sample
// frames and older, below the turn's junction chains), uncapped, over a window of the radius plus two tiles.
const int kProbeFilterFastRadius = 4;

// Bit i selects a tile offset of magnitude i. At the minimum supported spacing
// the 192-pixel footprint covers 24 tiles on each side.
uint ProbeFilterSupport(float radius, float age)
{
    int reach = min(int(ceil(radius)), 12);
    if (radius <= 12.0)
    {
        return (1u << (reach + 1)) - 1u;
    }
    float cold   = 1.0 - smoothstep(1.5, 8.0, age);
    float extra  = radius - float(reach);
    float stride = 1.0 + (1.0 - cold) * extra / float(reach);
    float outer  = cold * extra / max(float(reach - 3), 1.0);
    uint  mask   = 1u;
    for (int tap = 1; tap <= reach; ++tap)
    {
        float t  = float(tap);
        mask    |= 1u << uint(round(t * stride + max(t - 3.0, 0.0) * outer));
    }
    return mask;
}
// The diffuse filter's radius per signal in spacings, at most kProbeFilterDirectRadius when `capped`
// (probeFilterDirect). Young probes need a wider footprint. Fade outer rings continuously as samples accumulate instead
// of changing the image at an age threshold.
SignalValues ProbeFilterRadii(SignalValues sampleAge, bool capped)
{
    SignalValues radii =
        (ProbeStateless() ? SignalValues(kJitteredFilterRadius)
                          : clamp(512.0 * inversesqrt(max(sampleAge, SignalValues(1))), SignalValues(8), SignalValues(192)))
        / float(screenProbe.spacing);
    return capped ? min(radii, SignalValues(kProbeFilterDirectRadius)) : radii;
}
uint SignalStatistics(uint signal)
{
    return 8u + signal;
}

// FarNormalized probes filter their far field divided by their far share: the light an open hemisphere would receive
// from it (ProbeFarShareOf). The horizontal pass's output already is.
vec4 ProbeFilterInput(uint index, uint item)
{
#ifdef PROBE_FILTER_VERTICAL
    return horizontalLighting[index * (4u * PROBE_SIGNALS) + item];
#else
    return probeLighting[ProbeLightingAddress(index, item)] / ProbeFarShareOf(index);
#endif
}
// A signal's temporal luminance moments on the same scale as its lighting.
vec4 ProbeFilterStatistics(uint index, uint signal)
{
    vec4  statistics = probeLighting[ProbeLightingAddress(index, SignalStatistics(signal))];
    float scale      = 1.0 / ProbeFarShareOf(index);
    return vec4(statistics.x * scale, statistics.y * scale * scale, statistics.z, statistics.w * scale * scale);
}
// The output coefficients for one scale per signal: normalized, and in the vertical pass with the normal
// response separated from the anchor.
void ProbeFilterFinish(vec4         sums[4u * PROBE_SIGNALS],
                       SignalValues scale,
                       SignalValues total,
                       vec3         normal,
                       out vec4     finished[4u * PROBE_SIGNALS])
{
    for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
    {
        uint  base          = signal * 4u;
        float normalization = scale[signal] / total[signal];
        vec4  anchor        = sums[base + 3u] * normalization;
        for (uint channel = 0u; channel < 3u; ++channel)
        {
            vec4 filtered = sums[base + channel] * normalization;
#ifdef PROBE_FILTER_VERTICAL
            filtered         = ProbeNormalResponse(filtered, normal);
            anchor[channel] -= max(dot(filtered.xyz, normal), 0.0);
#endif
            finished[base + channel] = filtered;
        }
        finished[base + 3u] = anchor;
    }
}
layout(local_size_x = 64) in;
void main()
{
    uint index = ProbeInvocationIndex(64u);
    if (index < screenProbe.grid.w)
    {
        ScreenProbe probe = probes[index];
        vec4        result[4u * PROBE_SIGNALS];
        vec4        statistics[PROBE_SIGNALS];
#ifdef PROBE_FILTER_VERTICAL
        SignalValues gatherNoise;
#endif
        SignalValues total;
        SignalValues groupLuma[3], groupWeight[3];
        SignalValues firstOffset = SignalValues(0), secondOffset = SignalValues(0);
        vec3         offsetIrradiance[PROBE_SIGNALS];
        // probeFilterDirect fits the slope across the axis as well.
        SignalValues acrossFirst = SignalValues(0), acrossSecond = SignalValues(0);
        vec3         acrossIrradiance[PROBE_SIGNALS];
        // Brightest nearest probe on any surface, evaluated at this probe's normal (negative: none).
        SignalValues nearestPeak = SignalValues(-1.0);
        for (int group = 0; group < 3; ++group)
        {
            groupLuma[group] = groupWeight[group] = SignalValues(0);
        }
        for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
        {
            offsetIrradiance[signal] = vec3(0);
            acrossIrradiance[signal] = vec3(0);
            statistics[signal]       = ProbeFilterStatistics(index, signal);
#ifdef PROBE_FILTER_VERTICAL
            // Gather needs the temporal moments before the spatial filter replaces their mean.
            vec4 raw            = statistics[signal];
            gatherNoise[signal] = max(raw.w, raw.y - raw.x * raw.x) / ProbeHistoryWindow(raw.z);
#endif
            // A probe counts by its far share: few far rays make a noisy ratio (ProbeFarShareOf).
            total[signal] = max(probeLighting[ProbeLightingAddress(index, signal * 4u + 3u)].w, 1.0) * ProbeFarShareOf(index);
            float centerLuma       = HybridLuminance(ProbeFilterInput(index, signal * 4u + 3u).rgb);
            statistics[signal].x   = centerLuma;
            groupWeight[0][signal] = total[signal];
            groupLuma[0][signal]   = centerLuma * total[signal];
        }
        // The filter's sum of squared weights: its effective number of probes is total * total / squares.
        SignalValues squares = total * total;
        for (uint item = 0u; item < 4u * PROBE_SIGNALS; ++item)
        {
            result[item] = ProbeFilterInput(index, item) * total[item / 4u];
        }
        // probeFilterDirect: the vertical pass gathers in two dimensions over the anchors near this probe's own anchor,
        // by projected distance, and the horizontal pass passes its input through. With probeGatherDedupe, the output
        // then depends on which anchors lie near and on their histories, not on which slots hold them. The reference
        // does this for every probe, its radius capped at kProbeFilterDirectRadius spacings, over a fixed window. The
        // fast form does it only for probes whose radius is within kProbeFilterFastRadius (old chains), uncapped, over
        // a window sized to the radius whose tiles beyond reach are skipped unread; younger probes keep the separable
        // passes and their wide footprint, since a slot-independent gather out to 24 spacings would cost far more.
        uint mode        = ProbeFilterDirectMode();
        bool direct      = false;
        bool passThrough = false;
        if (screenProbe.control.w != 0.0 && probe.position.w != 0.0 && !ProbeDiffuseFilterDisabled())
        {
            ivec2        tile = ivec2(probe.source.yz / screenProbe.spacing);
            SignalValues sampleAge;
            for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
            {
                sampleAge[signal] = ProbeSampleAge(statistics[signal].z, total[signal]);
            }
            // probeFilterDirect (above): whether this probe gathers its neighbours by anchor.
            SignalValues uncapped = ProbeFilterRadii(sampleAge, false);
            bool anchorSpace      = mode == kProbeFilterReference
                                 || (mode == kProbeFilterFast && max(uncapped.x, uncapped.y) <= float(kProbeFilterFastRadius));
#ifdef PROBE_FILTER_VERTICAL
            direct = anchorSpace;
#else
            passThrough = anchorSpace;
#endif
            SignalValues radii         = ProbeFilterRadii(sampleAge, direct && mode == kProbeFilterReference);
            vec4         nearest       = ProbeNearSurface(index);
            float        angleStrength = ProbeHitAngleStrength(probe, min(statistics[0].z, statistics[1].z));
            float        radius        = max(radii.x, radii.y);
            SignalValues spread        = .5 * (radii + 1.0) * (radii + 1.0);
            float        coldSky       = 1.0 - smoothstep(1.5, 8.0, sampleAge.x);
            float        skyFalloff    = mix(.5, .10, coldSky);
            // Each signal's taps follow its own radius; a sparse stride spreads the outer ones (ProbeFilterSupport).
            uint support[PROBE_SIGNALS];
            uint combined = 0u;
            for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
            {
                support[signal]  = ProbeFilterSupport(radii[signal], sampleAge[signal]);
                combined        |= support[signal];
            }
            int lastTap = int(ceil(radius));
            // Candidate B (VoxelGISettings::probeFilterAnchors): the kernel and the slope fit measure each
            // neighbour by its projected anchor along this axis, in spacings, rather than by its tile index. An anchor
            // that drifted toward a junction is then weighted and fitted where it sits, not at its tile's centre.
            vec2 anchorPixel = ProbeProject(probe.position.xyz, screenProbe.projectionView);
            // The separable passes step along their axis; the direct pass covers the square of tiles around the tile
            // this probe's anchor projects into.
            ivec2 home   = ivec2(floor(anchorPixel / float(screenProbe.spacing)));
            int   window = mode == kProbeFilterFast ? min(int(ceil(radius + 1.0)) + 1, kProbeFilterFastRadius + 2)
                                                    : kProbeFilterDirectWindow;
            int   side   = 2 * window + 1;
            int   taps   = passThrough ? 0 : direct ? side * side : 2 * lastTap + 1;
            for (int tap = 0; tap < taps; ++tap)
            {
                int  offset = tap - lastTap;
                uint bit    = direct ? 1u : 1u << uint(abs(offset));
                if (!direct && (combined & bit) == 0u)
                {
                    continue;
                }
#ifdef PROBE_FILTER_VERTICAL
                ivec2 square   = ivec2(tap % side, tap / side) - window;
                ivec2 neighbor = direct ? home + square : tile + ivec2(0, offset);
                int   ring     = direct ? max(abs(square.x), abs(square.y)) : abs(offset);
#else
                ivec2 neighbor = tile + ivec2(offset, 0);
                int   ring     = abs(offset);
#endif
                // The fast form skips a tile unread when no probe of it can hold an anchor within reach: an anchor lies
                // within one tile of its holder's tile.
                vec2 lower  = vec2(neighbor * int(screenProbe.spacing));
                bool beyond = direct && mode == kProbeFilterFast
                           && distance(clamp(anchorPixel, lower, lower + float(screenProbe.spacing)), anchorPixel)
                                  > (radius + 2.5) * float(screenProbe.spacing);
                if (all(greaterThanEqual(neighbor, ivec2(0))) && all(lessThan(neighbor, ivec2(screenProbe.grid.xy))) && !beyond)
                {
                    uint base = uint(neighbor.x) + uint(neighbor.y) * screenProbe.grid.x;
                    for (uint kind = 0u; kind < 2u; ++kind)
                    {
                        uint        other    = kind == 0u ? base : screenProbe.grid.z + base / screenProbe.adaptiveTiles;
                        ScreenProbe adjacent = probes[other];
                        if (kind == 1u && any(notEqual(ivec2(adjacent.source.yz / screenProbe.spacing), neighbor)))
                        {
                            continue;
                        }
                        // The direct pass skips anchors beyond its kernel before any further reads.
                        vec2 reach = vec2(0);
                        if (direct || ProbeFilterAnchorOffsets())
                        {
                            reach = (ProbeProject(adjacent.position.xyz, screenProbe.projectionView) - anchorPixel)
                                  / float(screenProbe.spacing);
                        }
                        if (direct && (adjacent.position.w == 0.0 || any(greaterThanEqual(abs(reach), vec2(radius + 1.0)))))
                        {
                            continue;
                        }
                        // probeGatherDedupe: an anchor that several probes hold counts once, through its lowest-index
                        // holder, as in the gather.
                        if (ProbeGatherDedupe() && ProbeAnchorHeldBelow(other, adjacent, false))
                        {
                            continue;
                        }
                        if (ring <= 2 && other != index && adjacent.position.w != 0.0)
                        {
                            vec3 delta = ProbeNormalOffset(adjacent.normal.xyz, probe.normal.xyz);
                            for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
                            {
                                if (statistics[signal].z >= 192.0 || (!direct && (support[signal] & bit) == 0u))
                                {
                                    continue;
                                }
                                vec3 level = ProbeFilterInput(other, signal * 4u + 3u).rgb;
                                for (uint channel = 0u; channel < 3u; ++channel)
                                {
                                    level[channel] += dot(ProbeFilterInput(other, signal * 4u + channel).yzw, delta);
                                }
                                nearestPeak[signal] = max(nearestPeak[signal], HybridLuminance(max(level, vec3(0))));
                            }
                        }
                        float spatial = ProbePlaneWeight(probe.position.xyz, probe.normal.xyz, adjacent)
                                      * float(other != index && probe.source.w == adjacent.source.w);
                        // The neighbour's offset in spacings along this pass's axis (x) and, in the direct pass, across it
                        // (y; there x and y are the screen axes).
                        vec2 along = vec2(float(offset), 0.0);
                        if (ProbeFilterAnchorOffsets() || direct)
                        {
#ifdef PROBE_FILTER_VERTICAL
                            along = direct ? reach : vec2(reach.y, 0.0);
#else
                            along = vec2(reach.x, 0.0);
#endif
                        }
                        if (spatial > 0.0)
                        {
                            spatial *= mix(1.0,
                                           ProbeHitAngleWeight(probe.position.xyz, nearest, adjacent.position.xyz,
                                                               ProbeNearSurface(other)),
                                           angleStrength);
                        }
                        if (spatial > 0.0)
                        {
                            for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
                            {

                                if (!direct && (support[signal] & bit) == 0u)
                                {
                                    continue;
                                }
                                vec4 value[4];
                                for (uint item = 0u; item < 4u; ++item)
                                {
                                    value[item] = ProbeFilterInput(other, signal * 4u + item);
                                }
                                vec3 delta = ProbeNormalOffset(adjacent.normal.xyz, probe.normal.xyz);
                                for (uint channel = 0u; channel < 3u; ++channel)
                                {
                                    value[3][channel] += dot(value[channel].yzw, delta);
                                }
                                vec4  a          = statistics[signal];
                                vec4  b          = ProbeFilterStatistics(other, signal);
                                float variance   = max(a.w, a.y - a.x * a.x) / ProbeHistoryWindow(a.z)
                                                 + max(b.w, b.y - b.x * b.x) / ProbeHistoryWindow(b.z);
                                float difference = dot(value[3].rgb, vec3(.2126, .7152, .0722)) - a.x;
                                // A fresh probe has few rays; a stable neighbor can have
                                // thousands. Preserve resolved lighting edges while using that
                                // mature history to repair uncertain newly exposed receivers.
                                // Count samples, not frames: a young probe's sun and sky estimates
                                // resolve within a few frames and must not spread across sun shadows.
                                // Full edge stopping from 32 sample frames: a later ramp kept newly
                                // exposed probes blurred across lighting edges for over two seconds.
                                float batches = probeLighting[ProbeLightingAddress(other, signal * 4u + 3u)].w;
                                float confidence =
                                    clamp((min(sampleAge[signal], ProbeSampleAge(b.z, batches)) - 4.0) / 28.0, 0.0, 1.0);
                                if (signal == 0u)
                                {
                                    confidence = max(confidence, coldSky);
                                }
                                float edge = mix(1.0, exp(-difference * difference / max(8.0 * variance, 1e-12)), confidence);
                                // The fast form cuts the kernel off at a disc, so the tiles beyond it can be skipped.
                                float kernel  = exp(-dot(along, along) / spread[signal])
                                              * (direct && mode == kProbeFilterFast
                                                     ? clamp(radii[signal] + 1.0 - length(along), 0.0, 1.0)
                                                     : clamp(radii[signal] + 1.0 - abs(along.x), 0.0, 1.0)
                                                           * clamp(radii[signal] + 1.0 - abs(along.y), 0.0, 1.0));
                                float weight  = spatial * kernel * max(batches, 1.0) * edge * ProbeFarShareOf(other);
                                weight       *= ProbeAnchorRamp(other);
                                // Environment-importance rays resolve local sky visibility even at
                                // disocclusion. Keep their repair footprint close to the receiver.
                                if (signal == 0u)
                                {
                                    weight *= exp(-skyFalloff * (direct ? dot(along, along) : float(offset * offset)));
                                }
                                firstOffset[signal]      += along.x * weight;
                                secondOffset[signal]     += along.x * along.x * weight;
                                offsetIrradiance[signal] += along.x * weight * value[3].rgb;
                                acrossFirst[signal]      += along.y * weight;
                                acrossSecond[signal]     += along.y * along.y * weight;
                                acrossIrradiance[signal] += along.y * weight * value[3].rgb;
                                for (uint item = 0u; item < 4u; ++item)
                                {
                                    result[signal * 4u + item] += value[item] * weight;
                                }
                                int  ordinal                = direct ? int(round(along.x)) + 2 * int(round(along.y))
                                                                     : sign(offset) * bitCount(support[signal] & (bit - 1u));
                                uint group                  = uint(ordinal + 24) % 3u;
                                groupWeight[group][signal] += weight;
                                groupLuma[group][signal]   += (difference + a.x) * weight;
                                total[signal]              += weight;
                                squares[signal]            += weight * weight;
                            }
                        }
                    }
                }
            }
        }
#ifdef PROBE_FILTER_VERTICAL
        // A jittered probe's noise is its one frame of rays averaged over the filter's effective probes, in both
        // separable passes; the vertical pass sees only its own weights and assumes the same for the horizontal one.
        SignalValues share                                         = squares / (total * total);
        share                                                      = ProbeStateless() ? share * share : SignalValues(1);
        float age                                                  = min(statistics[0].z, statistics[1].z);
        filteredProbeLighting[ProbeGatherStatisticsAddress(index)] = vec4(gatherNoise.xy * share, age, 0.0);
#endif
        // Test independent, interleaved estimates of the same surface patch.
        // Reduce an isolated high estimate only on young, well-supported probes.
        SignalValues scale = SignalValues(1);
        for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
        {
            // Unequally aged neighbors move the weighted mean away from the
            // receiver. Fit the local irradiance slope along this filter axis.
            float meanOffset = firstOffset[signal] / total[signal];
            float variance   = max(secondOffset[signal] / total[signal] - meanOffset * meanOffset, 0.0);
            uint  item       = 4u * signal + 3u;
            vec3  mean       = result[item].rgb / total[signal];
            vec3  covariance = offsetIrradiance[signal] / total[signal] - meanOffset * mean;
            vec3  correction = -meanOffset * covariance / (variance + 1.0 + meanOffset * meanOffset);
            if (direct)
            {
                float acrossMean        = acrossFirst[signal] / total[signal];
                float acrossVariance    = max(acrossSecond[signal] / total[signal] - acrossMean * acrossMean, 0.0);
                vec3  acrossCovariance  = acrossIrradiance[signal] / total[signal] - acrossMean * mean;
                correction             += -acrossMean * acrossCovariance / (acrossVariance + 1.0 + acrossMean * acrossMean);
            }
            result[item].rgb = total[signal] * max(mean + clamp(correction, -.5 * mean, .5 * mean), vec3(0));
            vec3 w           = vec3(groupWeight[0][signal], groupWeight[1][signal], groupWeight[2][signal]);
            vec3 luma        = vec3(groupLuma[0][signal], groupLuma[1][signal], groupLuma[2][signal]);
#ifdef PROBE_FILTER_VERTICAL
            float young = 1.0 - smoothstep(32.0, 192.0, statistics[signal].z);
#else
            // Only the vertical pass limits young estimates, so that one pass can hand the removed
            // light to the neighbours. Limiting both passes also lost twice the light.
            float young = 0.0;
#endif
            scale[signal] =
                ProbeSpatialOutlierScale(luma, w, total[signal], HybridLuminance(result[item].rgb) / total[signal], young);
            // The interleaved test needs coplanar support, which a probe on a narrow face or thin
            // detail lacks: its one-frame estimate would otherwise reach the screen unfiltered.
            // Use adjacent probes as a ceiling while the isolated receiver is new.
            float isolated = young;
            if (isolated > 0.0 && nearestPeak[signal] >= 0.0 && min(min(w.x, w.y), w.z) <= .05 * total[signal])
            {
                float level   = HybridLuminance(result[item].rgb) / total[signal];
                float limit   = kIsolatedProbeSlack * nearestPeak[signal];
                scale[signal] = min(scale[signal], mix(1.0, clamp(limit / max(level, 1e-20), 0.0, 1.0), isolated));
            }
        }
        vec4 kept[4u * PROBE_SIGNALS];
        ProbeFilterFinish(result, scale, total, probe.normal.xyz, kept);
#ifdef PROBE_FILTER_VERTICAL
        const uint stride = ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS;
        // Record the light the limit removed, so that the coplanar base probes around this one receive it
        // instead of it being lost. A probe without such neighbours keeps the old, lossy limit.
        float outgoing = 0.0;
        if (any(lessThan(scale, SignalValues(1))) && index < screenProbe.grid.z && probe.position.w != 0.0)
        {
            for (int y = -kProbeSpreadReach; y <= kProbeSpreadReach; ++y)
            {
                for (int x = -kProbeSpreadReach; x <= kProbeSpreadReach; ++x)
                {
                    uint other = x != 0 || y != 0 ? ProbeSpreadNeighbor(index, ivec2(x, y)) : 0xffffffffu;
                    if (other != 0xffffffffu)
                    {
                        outgoing += ProbeSpreadWeight(probes[other], probe, ivec2(x, y));
                    }
                }
            }
        }
        outgoing         = outgoing >= kProbeSpreadMinimumWeight ? outgoing : 0.0;
        uint clippedBase = index * (stride + 1u);
        vec4 full[4u * PROBE_SIGNALS];
        if (outgoing > 0.0)
        {
            ProbeFilterFinish(result, SignalValues(1), total, probe.normal.xyz, full);
        }
        // The spread recovers what clipping ordinary two- to four-fold tail samples removes; conserving a rare
        // spike would spread it into a wide halo. The limit scales a signal uniformly, so its clipped light is
        // (1 - scale) / scale times what it keeps. Hand out at most kProbeSpreadMaximumRatio times the kept light
        // and drop the rest.
        vec2 spreadable = min(vec2(1), kProbeSpreadMaximumRatio * scale / max(vec2(1) - scale, vec2(1e-20)));
        for (uint item = 0u; item < stride; ++item)
        {
            clippedProbeLighting[clippedBase + item] =
                outgoing > 0.0 ? (full[item] - kept[item]) * spreadable[item < 4u ? 0u : 1u] : vec4(0);
        }
        clippedProbeLighting[clippedBase + stride] = vec4(outgoing, 0.0, 0.0, 0.0);
#else
        const uint stride = 4u * PROBE_SIGNALS;
#endif
        for (uint item = 0u; item < stride; ++item)
        {
            filteredProbeLighting[index * stride + item] = kept[item];
        }
    }
}
