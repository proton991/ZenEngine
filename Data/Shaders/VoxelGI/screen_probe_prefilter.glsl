#define SCREEN_CDF_READ
#ifndef SCREEN_PROBE_PREFILTER_HITS
#    define SCREEN_RAYS_READ
#endif
#define SCREEN_SPECULAR_WRITE
#define SCREEN_PROBE_COMPUTE
#define SCREEN_PROBE_ACTIVE_READ
#include "screen_probe.glsl"
#include "gi_common.glsl"
#ifdef SCREEN_PROBE_PREFILTER_HITS
#    include "screen_probe_hits.glsl"
#endif
layout(local_size_x = 64) in;
// Each sample's radiance atlas cell and its inverse PDF (zero below the probe's horizon).
shared uint sampleCells[ZEN_SCREEN_PROBE_SPECULAR_RAYS];
shared vec4 sampleDirections[ZEN_SCREEN_PROBE_SPECULAR_RAYS];
shared vec4 radiance[ZEN_SCREEN_PROBE_SPECULAR_RAYS];
#include "stochastic_half.glsl"
void main()
{
    uint activeIdx = ProbeGroupIndex(), lane = gl_LocalInvocationID.x;
    if (activeIdx < activeProbeArgs[0].w)
    {
        uint        index = activeProbeList[activeIdx];
        ScreenProbe probe = probes[index];
        if (probe.position.w == 0.0)
        {
            for (uint texel = lane; texel < ZEN_SCREEN_PROBE_ATLAS_CELLS; texel += 64u)
            {
                probeSpecularData[index * ZEN_SCREEN_PROBE_ATLAS_CELLS + texel] = uvec2(0);
            }
            return;
        }
        uint sampleCount =
            min(ProbeScheduledBatches(index) * uint(ZEN_SCREEN_PROBE_RAYS), uint(ZEN_SCREEN_PROBE_SPECULAR_RAYS));
        // Accumulate the radiance of escaped paths and their visibility independently.
        float hitGain = hybrid.reflection.x != 0u ? gi.volume.w : 0.0;
        for (uint sampleIndex = lane; sampleIndex < sampleCount; sampleIndex += 64u)
        {
#ifdef SCREEN_PROBE_PREFILTER_HITS
            uint address = ProbeRecordAddress(
                ProbeRecordSlot(index, sampleIndex % ZEN_SCREEN_PROBE_RAYS, sampleIndex / ZEN_SCREEN_PROBE_RAYS));
            // The trace has already resolved these samples for diffuse lighting.
            uint flags = probeHits[address];
            bool sky   = (flags & (kHitValid | kHitSurface)) == kHitValid;
            vec4 ray   = ProbeHitSample(address);
            vec4 sampleLighting;
            if ((flags & kHitTransmittedSky) != 0u)
            {
                sampleLighting =
                    vec4(ProbeUnpackRGBE(probeHits[address + 1u]) + hitGain * ProbeUnpackRGBE(probeHits[address + 2u]),
                         uintBitsToFloat(probeHits[address + 3u]));
            }
            else
            {
                sampleLighting = vec4(ProbeHitRadiance(address) * (sky ? 1.0 : hitGain), float(sky));
            }
#else
            uint address = ProbeSpecularRayAddress(index, sampleIndex);
            vec2 rg = screenRays[address], blueDensity = screenRays[address + 1u];
            vec4 ray            = vec4(DecodeGBufferNormal(screenRays[address + 2u]), abs(blueDensity.y));
            bool sky            = blueDensity.y < 0.0;
            vec3 incoming       = vec3(rg, blueDensity.x);
            vec4 sampleLighting = vec4(incoming * (sky ? 1.0 : hitGain), float(sky));
#endif
            float nl                      = max(dot(probe.normal.xyz, ray.xyz), 0.0);
            sampleCells[sampleIndex]      = ProbeOctBin(ray.xyz);
            sampleDirections[sampleIndex] = vec4(ray.xyz, nl > 0.0 ? 1.0 / ray.w : 0.0);
            radiance[sampleIndex]         = sampleLighting;
        }
        barrier();
        // The radiance atlas: the 64 cells of the octahedral direction map that the proposal CDF also bins
        // (ProbeOctBin), one per lane. The cells above the probe's horizon keep their mean incoming radiance and
        // sky share as history, in place of the sharpest reflection level. Probe rays are drawn for the
        // hemisphere and the lights, not for any reflection lobe, so estimating a lobe from the rays gave a ray
        // near a narrow lobe's peak tens of times its expected weight, and new probes on rims reflected lamps
        // many times brighter than settled. A ray now informs only its own cell, at its inverse PDF against the
        // cell's expected weight, which the uniform proposal lanes bound.
        {
            uint  cell       = lane;
            vec3  axis       = DecodeGBufferNormal((vec2(cell & 7u, cell >> 3u) + .5) / 8.0);
            bool  upper      = dot(axis, probe.normal.xyz) > 0.0;
            float solidAngle = 1.0 / ProbeOctDensity(axis);
            vec4  sum        = vec4(0);
            float weight     = 0.0;
            for (uint sampleIndex = 0u; sampleIndex < sampleCount; ++sampleIndex)
            {
                if (sampleCells[sampleIndex] == cell)
                {
                    float inverse  = sampleDirections[sampleIndex].w;
                    sum           += radiance[sampleIndex] * inverse;
                    weight        += inverse;
                }
            }
            // A cell's samples have unit expected weight per frame. One expected frame of weight reproduces
            // the running mean, as for the probe's diffuse lighting.
            float expected    = float(max(sampleCount, 1u)) * solidAngle;
            vec4  current     = sum / expected;
            float totalWeight = weight / expected;
            if (upper && probe.source.x != 0xffffffffu && screenProbe.control.z != 0.0 && screenProbe.layoutInfo.w > 1u)
            {
                uvec2 packed  = PreviousProbeSpecular(probe.source.x, cell);
                vec4  history = vec4(unpackHalf2x16(packed.x), unpackHalf2x16(packed.y));
                // The source holds radiance only for cells above its own horizon.
                float supported = float(dot(axis, PreviousProbe(probe.source.x).normal.xyz) > 0.0);
                // Both signals contribute to this atlas. The younger signal sets how much history it can use.
                float age    = min(probeLighting[index * uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS) + 8u].z,
                                   probeLighting[index * uint(ZEN_SCREEN_PROBE_LIGHTING_VECTORS) + 9u].z);
                float prior  = (ProbeHistoryWindow(age) - 1.0) * supported;
                current     += history * prior;
                totalWeight += prior;
            }
            // Fill only the unsampled fraction of an upper cell. Use nearby directions
            // first, with a weak cosine-hemisphere prior for cells far from every ray.
            float missing = max(1.0 - totalWeight, 0.0);
            if (upper && missing > 0.0)
            {
                vec4  sumRadiance = vec4(0);
                float sumWeight   = 0.0;
                for (uint sampleIndex = 0u; sampleIndex < sampleCount; ++sampleIndex)
                {
                    vec4  direction      = sampleDirections[sampleIndex];
                    float cosine         = max(dot(axis, direction.xyz), 0.0);
                    float prior          = max(dot(probe.normal.xyz, direction.xyz), 0.0) / 16.0;
                    float angularWeight  = (cosine * cosine + prior) * direction.w;
                    sumRadiance         += radiance[sampleIndex] * angularWeight;
                    sumWeight           += angularWeight;
                }
                current     += (sumRadiance / max(sumWeight, 1e-20)) * missing;
                totalWeight += missing;
            }
            vec4 value = clamp(current / max(totalWeight, 1e-20), vec4(0), vec4(65504, 65504, 65504, 1));
            // Cells below the horizon receive few or no rays and are not read as radiance. The specular spatial
            // filter integrates the reflection levels from the cells above it.
            uint address = index * ZEN_SCREEN_PROBE_ATLAS_CELLS + cell;
            // Stochastic rounding preserves small temporal updates. A current-frame estimate needs only nearest-half rounding.
            probeSpecularData[address] = screenProbe.layoutInfo.w > 1u
                                           ? StochasticPackHalf(value, address ^ HybridHash(hybrid.sampling.x ^ 0x5f3a1u))
                                           : uvec2(packHalf2x16(value.rg), packHalf2x16(value.ba));
        }
    }
}
