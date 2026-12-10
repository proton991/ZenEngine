#define SCREEN_PROBE_COMPUTE
#define SCREEN_PROBE_ACTIVE_READ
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
layout(std430, set = 1, binding = 145) buffer ScreenProbeSpreadIndirect
{
    uvec4 spreadIndirect;
};
// Keep the six directional coefficient sums out of the perpendicular pass's tap-loop registers.
// Every invocation owns its column, so accumulation needs no inter-lane barriers.
shared vec4 directionSums[6][64];
shared uint groupClipped;
#endif
#define PROBE_SIGNALS 2u
#define SignalValues  vec2

const int kMaxFilterTaps = 12;
// Bit i selects a tile offset of magnitude i. At the minimum supported spacing
// the 192-pixel footprint covers 24 tiles on each side.
uint ProbeFilterSupport(float radius, float age)
{
    int reach = min(int(ceil(radius)), kMaxFilterTaps);
    if (radius <= float(kMaxFilterTaps))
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
uint SignalStatistics(uint signal)
{
    return 8u + signal;
}

vec4 ProbeFilterInput(uint index, uint item)
{
#ifdef PROBE_FILTER_VERTICAL
    return horizontalLighting[index * (4u * PROBE_SIGNALS) + item];
#else
    return probeLighting[ProbeLightingAddress(index, item)];
#endif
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
    uint activeIdx = ProbeInvocationIndex(64u);
#ifdef PROBE_FILTER_VERTICAL
    if (gl_LocalInvocationIndex == 0u)
    {
        groupClipped = 0u;
    }
    barrier();
#endif
    if (activeIdx < activeProbeArgs[0].w)
    {
        uint         index = activeProbeList[activeIdx];
        ScreenProbe  probe = probes[index];
        vec4         result[4u * PROBE_SIGNALS];
        SignalValues centerLuma;
#ifdef PROBE_FILTER_VERTICAL
        // Brightest nearest probe on any surface, evaluated at this probe's normal (negative: none).
        SignalValues nearestPeak = SignalValues(-1.0);
#endif
        SignalValues total;
#ifdef PROBE_FILTER_VERTICAL
        float age = probe.normal.w;
#endif
        SignalValues sampleAge, centerNoise;
        float        skyResolved = 0.0;
        SignalValues groupLuma[3], groupWeight[3];
        SignalValues firstOffset = SignalValues(0), secondOffset = SignalValues(0);
        vec3         offsetIrradiance[PROBE_SIGNALS];
        for (int group = 0; group < 3; ++group)
        {
            groupLuma[group] = groupWeight[group] = SignalValues(0);
        }
        for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
        {
            offsetIrradiance[signal] = vec3(0);
            vec4 raw                 = probeLighting[ProbeLightingAddress(index, SignalStatistics(signal))];
#ifdef PROBE_FILTER_VERTICAL
            age = min(age, raw.z);
#endif
            float meanNoise     = ProbeMeanNoise(raw);
            centerNoise[signal] = meanNoise;
            if (signal == 0u)
            {
                skyResolved = 1.0 - smoothstep(.10, .35, ProbeMeanNoiseRatio(raw, meanNoise));
            }
            total[signal]          = max(probeLighting[ProbeLightingAddress(index, signal * 4u + 3u)].w, 1.0);
            sampleAge[signal]      = ProbeSampleAge(raw.z, total[signal]);
            centerLuma[signal]     = HybridLuminance(ProbeFilterInput(index, signal * 4u + 3u).rgb);
            groupWeight[0][signal] = total[signal];
            groupLuma[0][signal]   = centerLuma[signal] * total[signal];
        }
#ifdef PROBE_FILTER_VERTICAL
        SignalValues inputNoise = SignalValues(ProbeFilterInput(index, 3u).w, ProbeFilterInput(index, 7u).w);
#else
        SignalValues inputNoise = centerNoise;
#endif
        SignalValues noiseSum = total * total * inputNoise;
        for (uint item = 0u; item < 4u * PROBE_SIGNALS; ++item)
        {
            vec4 contribution = ProbeFilterInput(index, item) * total[item / 4u];
#ifdef PROBE_FILTER_VERTICAL
            if (item % 4u < 3u)
            {
                directionSums[item / 4u * 3u + item % 4u][gl_LocalInvocationIndex] = contribution;
            }
            else
#endif
            {
                result[item] = contribution;
            }
        }
        if (screenProbe.control.w != 0.0 && probe.position.w != 0.0)
        {
            ivec2        tile          = ivec2(probe.source.yz / screenProbe.spacing);
            SignalValues centerBatches = total;
            // Young probes need a wider footprint. Fade outer rings continuously as
            // samples accumulate instead of changing the image at an age threshold.
            SignalValues radii = clamp(512.0 * inversesqrt(max(sampleAge, SignalValues(1))), SignalValues(8), SignalValues(192))
                               / float(screenProbe.spacing);
            // Use the same geometric kernel for bounced light on exposure and after convergence.
            // Its support fits the existing tap budget without sparse outer rings.
            radii.y            = min(float(kMaxFilterTaps), 192.0 / float(screenProbe.spacing));
            vec4  nearest      = ProbeNearSurface(index);
            vec2  axis         = vec2(1.0, 0.0);
            float minimumReach = 0.0;
            if (nearest.w > 0.0)
            {
                vec4  clip    = screenProbe.projectionView * vec4(probe.position.xyz, 1.0);
                vec3  crease  = cross(probe.normal.xyz, nearest.xyz);
                float length2 = dot(crease, crease);
                if (clip.w > 0.0 && length2 > 1e-4)
                {
                    vec2  tangent       = ProbeProjectDirection(clip, crease * inversesqrt(length2));
                    float tangentPixels = length(tangent);
                    if (tangentPixels > 1e-3)
                    {
                        axis = tangent / tangentPixels;
#ifndef PROBE_FILTER_VERTICAL
                        // Allow the discrete tangent to stray by a tile along a sloping crease.
                        // The perpendicular pass uses the true contact distance at every depth.
                        float perpPixels       = max(length(ProbeProjectDirection(clip, nearest.xyz)), .1 * tangentPixels);
                        float perpSpacing      = float(screenProbe.spacing) / perpPixels;
                        minimumReach           = 1.25 * perpSpacing;
                        float creaseConstraint = 1.0 - smoothstep(1.5, 4.0, nearest.w / perpSpacing);
                        radii                  = max(radii, SignalValues(4.0 * creaseConstraint));
#endif
                    }
                }
            }
#ifdef PROBE_FILTER_VERTICAL
            vec2 filterAxis = vec2(-axis.y, axis.x);
#else
            vec2 filterAxis = axis;
#endif
            vec2         stepDir    = filterAxis / max(abs(filterAxis.x), abs(filterAxis.y));
            float        radius     = max(radii.x, radii.y);
            SignalValues spread     = .5 * (radii + 1.0) * (radii + 1.0);
            float        coldSky    = 1.0 - smoothstep(1.5, 8.0, sampleAge.x);
            float        skyFalloff = mix(.5, .10, coldSky);
            // Each signal's taps follow its own radius; a sparse stride spreads the outer ones (ProbeFilterSupport).
            uint support[PROBE_SIGNALS];
            uint combined = 0u;
            for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
            {
                support[signal]  = ProbeFilterSupport(radii[signal], sampleAge[signal]);
                combined        |= support[signal];
            }
            int   lastTap        = int(ceil(radius));
            float blockThreshold = max(screenProbe.control.x * 0.004, 0.002);
            for (int dirSign = -1; dirSign <= 1; dirSign += 2)
            {
                for (int stepIdx = dirSign < 0 ? 0 : 1; stepIdx <= lastTap; ++stepIdx)
                {
                    int   offset    = dirSign * stepIdx;
                    ivec2 stepTile  = ivec2(round(stepDir * float(offset)));
                    vec2  stepTiles = vec2(stepTile);
                    float dist2     = dot(stepTiles, stepTiles);
                    float dist      = sqrt(dist2);
                    if (dist >= radius + 1.0)
                    {
                        break;
                    }
                    ivec2 neighbor = tile + stepTile;
                    if (any(lessThan(neighbor, ivec2(0))) || any(greaterThanEqual(neighbor, ivec2(screenProbe.grid.xy))))
                    {
                        break;
                    }
                    uint        base      = uint(neighbor.x) + uint(neighbor.y) * screenProbe.grid.x;
                    ScreenProbe baseProbe = probes[base];
                    // Stop marching past a foreground overhang, shelf, or divider protruding in front of this plane.
                    bool blocked = false;
                    if (stepIdx > 0 && baseProbe.position.w != 0.0 && baseProbe.source.w != probe.source.w)
                    {
                        vec3  deltaToBase = baseProbe.position.xyz - probe.position.xyz;
                        float inFront     = dot(deltaToBase, probe.normal.xyz);
                        blocked           = inFront > max(blockThreshold, length(deltaToBase) * 0.08);
                    }
                    uint bit = 1u << uint(abs(offset));
                    if (!blocked && (combined & bit) != 0u)
                    {
                        float axisOffset = dot(stepTiles, filterAxis);
                        for (uint kind = 0u; kind < 2u; ++kind)
                    {
                        uint        other    = kind == 0u ? base : screenProbe.grid.z + base / screenProbe.adaptiveTiles;
                        ScreenProbe adjacent = probes[other];
                        if (kind == 1u && any(notEqual(ivec2(adjacent.source.yz / screenProbe.spacing), neighbor)))
                        {
                            continue;
                        }
#ifdef PROBE_FILTER_VERTICAL
                        if (abs(offset) <= 2 && other != index && adjacent.position.w != 0.0)
                        {
                            vec3 delta = ProbeNormalOffset(adjacent.normal.xyz, probe.normal.xyz);
                            for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
                            {
                                if (sampleAge[signal] >= 16.0 || (support[signal] & bit) == 0u)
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
#endif
                        bool  sameAnchor = all(equal(adjacent.position.xyz, probe.position.xyz));
                        float spatial    = ProbePlaneWeight(probe.position.xyz, probe.normal.xyz, adjacent)
                                         * float(other != index && !sameAnchor && probe.source.w == adjacent.source.w);
                        if (spatial > 0.0)
                        {
                            spatial *= ProbeHitAngleWeight(probe.position.xyz, nearest, adjacent.position.xyz,
                                                           ProbeNearSurface(other), minimumReach);
                        }
                        if (spatial > 0.0)
                        {
                            for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
                            {
                                if ((support[signal] & bit) == 0u)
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
                                float luma   = HybridLuminance(value[3].rgb);
                                float kernel = exp(-dist2 / spread[signal]) * clamp(radii[signal] + 1.0 - dist, 0.0, 1.0);
                                float weight = spatial * kernel * centerBatches[signal];
#ifdef PROBE_FILTER_VERTICAL
                                float otherNoise = value[3].w;
                                if (signal == 0u)
                                {
                                    vec4  b          = probeLighting[ProbeLightingAddress(other, SignalStatistics(signal))];
                                    float batches    = max(probeLighting[ProbeLightingAddress(other, signal * 4u + 3u)].w, 1.0);
                                    float age        = min(sampleAge[signal], ProbeSampleAge(b.z, batches));
                                    float confidence = max(max(clamp((age - 4.0) / 28.0, 0.0, 1.0), skyResolved), coldSky);
                                    float variance   = centerNoise[signal] + ProbeMeanNoise(b);
                                    float difference = luma - centerLuma[signal];
                                    float edge =
                                        mix(1.0, exp(-difference * difference / max(8.0 * variance, 1e-12)), confidence);
                                    weight = spatial * kernel * min(batches, 4.0 * centerBatches[signal]) * edge
                                           * exp(-skyFalloff * dist2);
                                }
#else
                                vec4  b          = probeLighting[ProbeLightingAddress(other, SignalStatistics(signal))];
                                float otherNoise = ProbeMeanNoise(b);
                                if (signal == 0u)
                                {
                                    float batches    = max(probeLighting[ProbeLightingAddress(other, signal * 4u + 3u)].w, 1.0);
                                    float age        = min(sampleAge[signal], ProbeSampleAge(b.z, batches));
                                    float confidence = max(max(clamp((age - 4.0) / 28.0, 0.0, 1.0), skyResolved), coldSky);
                                    float variance   = centerNoise[signal] + otherNoise;
                                    float difference = luma - centerLuma[signal];
                                    float edge =
                                        mix(1.0, exp(-difference * difference / max(8.0 * variance, 1e-12)), confidence);
                                    weight = spatial * kernel * min(batches, 4.0 * centerBatches[signal]) * edge
                                           * exp(-skyFalloff * dist2);
                                }
#endif
                                noiseSum[signal]         += weight * weight * otherNoise;
                                firstOffset[signal]      += axisOffset * weight;
                                secondOffset[signal]     += axisOffset * axisOffset * weight;
                                offsetIrradiance[signal] += axisOffset * weight * value[3].rgb;
                                for (uint item = 0u; item < 4u; ++item)
                                {
#ifdef PROBE_FILTER_VERTICAL
                                    if (item < 3u)
                                    {
                                        directionSums[signal * 3u + item][gl_LocalInvocationIndex] += value[item] * weight;
                                    }
                                    else
#endif
                                    {
                                        result[signal * 4u + item] += value[item] * weight;
                                    }
                                }
                                int  ordinal                = sign(offset) * bitCount(support[signal] & (bit - 1u));
                                uint group                  = uint(ordinal + 24) % 3u;
                                groupWeight[group][signal] += weight;
                                groupLuma[group][signal]   += luma * weight;
                                total[signal]              += weight;
                            }
                        }
                    }
                    }
                    if (blocked)
                    {
                        break;
                    }
                }
            }
        }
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
            result[item].rgb = total[signal] * max(mean + clamp(correction, -.5 * mean, .5 * mean), vec3(0));
            vec3 w           = vec3(groupWeight[0][signal], groupWeight[1][signal], groupWeight[2][signal]);
            vec3 luma        = vec3(groupLuma[0][signal], groupLuma[1][signal], groupLuma[2][signal]);
#ifdef PROBE_FILTER_VERTICAL
            float young = ProbeYoungOutlierStrength(sampleAge[signal]);
#else
            // Only the vertical pass limits young estimates, so that one pass can hand the removed
            // light to the neighbours. Limiting both passes also lost twice the light.
            float young = 0.0;
#endif
            scale[signal] =
                ProbeSpatialOutlierScale(luma, w, total[signal], HybridLuminance(result[item].rgb) / total[signal], young);
#ifdef PROBE_FILTER_VERTICAL
            // The interleaved test needs coplanar support, which a probe on a narrow face or thin
            // detail lacks: its one-frame estimate would otherwise reach the screen unfiltered.
            // Limit only cold, high-variance probes against adjacent neighbours so bright local
            // features resolved across several lanes are not darkened by dark surrounding geometry.
            if (young > 0.0 && nearestPeak[signal] >= 0.0 && min(min(w.x, w.y), w.z) <= .05 * total[signal])
            {
                vec4  raw     = probeLighting[ProbeLightingAddress(index, SignalStatistics(signal))];
                float spiky   = raw.x > 0.0 ? smoothstep(.25, .75, ProbeMeanNoiseRatio(raw, centerNoise[signal])) : 0.0;
                float level   = HybridLuminance(result[item].rgb) / total[signal];
                float limit   = kIsolatedProbeSlack * nearestPeak[signal];
                scale[signal] = min(scale[signal], mix(1.0, clamp(limit / max(level, 1e-20), 0.0, 1.0), young * spiky));
            }
#endif
        }
#ifdef PROBE_FILTER_VERTICAL
        for (uint signal = 0u; signal < PROBE_SIGNALS; ++signal)
        {
            for (uint channel = 0u; channel < 3u; ++channel)
            {
                result[signal * 4u + channel] = directionSums[signal * 3u + channel][gl_LocalInvocationIndex];
            }
        }
#endif
        vec4 kept[4u * PROBE_SIGNALS];
        ProbeFilterFinish(result, scale, total, probe.normal.xyz, kept);
        SignalValues filteredNoise = noiseSum / max(total * total, SignalValues(1e-20));
#ifdef PROBE_FILTER_VERTICAL
        vec2 statsNoise = max(centerNoise.xy, filteredNoise * scale * scale);
        kept[3].w       = uintBitsToFloat(packHalf2x16(min(sqrt(statsNoise), vec2(65504.0))));
        kept[7].w       = age;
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
        outgoing = outgoing >= kProbeSpreadMinimumWeight ? outgoing : 0.0;
        if (index < screenProbe.grid.z)
        {
            uint clippedBase = index * (stride + 1u);
            if (outgoing > 0.0)
            {
                vec4 full[4u * PROBE_SIGNALS];
                ProbeFilterFinish(result, SignalValues(1), total, probe.normal.xyz, full);
                // The spread recovers what clipping ordinary two- to four-fold tail samples removes; conserving a rare
                // spike would spread it into a wide halo. The limit scales a signal uniformly, so its clipped light is
                // (1 - scale) / scale times what it keeps. Hand out at most kProbeSpreadMaximumRatio times the kept light
                // and drop the rest.
                vec2 spreadable = min(vec2(1), kProbeSpreadMaximumRatio * scale / max(vec2(1) - scale, vec2(1e-20)));
                for (uint item = 0u; item < stride; ++item)
                {
                    vec4 diff = (full[item] - kept[item]) * spreadable[item < 4u ? 0u : 1u];
                    if (item == 3u || item == 7u)
                    {
                        diff.w = 0.0;
                    }
                    clippedProbeLighting[clippedBase + item] = diff;
                }
                atomicOr(groupClipped, 1u);
            }
            clippedProbeLighting[clippedBase + stride] = vec4(outgoing, 0.0, 0.0, 0.0);
        }
#else
        kept[3].w         = filteredNoise.x;
        kept[7].w         = filteredNoise.y;
        const uint stride = 4u * PROBE_SIGNALS;
#endif
        for (uint item = 0u; item < stride; ++item)
        {
            filteredProbeLighting[index * stride + item] = kept[item];
        }
    }
#ifdef PROBE_FILTER_VERTICAL
    barrier();
    if (gl_LocalInvocationIndex == 0u && groupClipped != 0u)
    {
        atomicMax(spreadIndirect.x, (screenProbe.grid.z + 63u) / 64u);
    }
#endif
}
