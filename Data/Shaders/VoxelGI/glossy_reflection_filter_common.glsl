#define GLOSSY_RAW_READ
#ifndef GLOSSY_FILTER_HORIZONTAL
#    define GLOSSY_FILTER_READ
#endif
#define GLOSSY_FILTER_WRITE
#define GLOSSY_TILE_MASK_READ
#include "glossy_reflection.glsl"
#ifdef GLOSSY_FILTER_HORIZONTAL
#    include "gi_common.glsl"
#    include "Graphics/Shared/EnvironmentSampling.h"
layout(set = 1, binding = 7) uniform samplerCube coneEnvironmentMap;
#    include "hybrid_environment_specular.glsl"
#    define SCREEN_PROBE_SOURCE_SPECULAR
#    include "screen_probe_source_lights.glsl"
#endif

const int kGlossyFilterHalo = 16;

#ifdef GLOSSY_FILTER_HORIZONTAL
layout(local_size_x = 64, local_size_y = 1) in;
const uint kGlossyTileSpan = 64u;
const uint kGlossyHaloSpan = kGlossyTileSpan + uint(2 * kGlossyFilterHalo); // 96

shared uvec2 sValue[kGlossyHaloSpan];
shared uvec2 sDirectMass[kGlossyHaloSpan];
shared uint  sWorkgroupActive;

uvec2 PackGlossyHalf4(vec4 v)
{
    vec4 c = clamp(v, vec4(-65504.0), vec4(65504.0));
    return uvec2(packHalf2x16(c.xy), packHalf2x16(c.zw));
}

vec4 UnpackGlossyHalf4(uvec2 p)
{
    return vec4(unpackHalf2x16(p.x), unpackHalf2x16(p.y));
}

// Subtract each rough coarse texel's own prefiltered sky expectation before spatial filtering.
// That leaves scene hit radiance plus a zero-mean directional sky residual so spatial passes
// never smear the sky dome across curved spheres or high-frequency normal maps.
vec4 GlossyResidualSample(ivec2 q, vec4 slow, GIDenoiseGuide guide, float anisotropy)
{
    vec4 value = slow;
    if (anisotropy <= 0.0 && guide.roughness >= glossy.control.w && gi.lighting.y != 0.0)
    {
        vec3  view         = DenoiseView(guide.position);
        vec3  reflDir      = reflect(-view, guide.normal);
        float clampedRough = clamp(guide.roughness, 0.04, 1.0);
        vec3  expectedSky  = MaterialEnvironment(reflDir, clampedRough) * (sceneUbo.environment.x * sceneUbo.environment.z);
        if ((glossy.extent.z & 4u) != 0u)
        {
            float metallic = GlossyMetallic(texelFetch(receiverRoughness, GlossyPixel(q), 0));
            expectedSky    = max(expectedSky - UnoccludedProbeSourceSpecular(guide.normal, view, metallic, clampedRough),
                                 vec3(0.0));
        }
        value.rgb -= value.a * expectedSky;
    }
    return value;
}

void GlossyLoadHorizontalSlot(uint slot, ivec2 q, bool hasReflectedLights, bool computeResidual, out GlossyHistory outHistory)
{
    outHistory = GlossyEmpty();
    if (GlossyInView(q))
    {
        uint          idx = GlossyIndex(q);
        GlossyHistory h   = glossyCurrent[idx];
        outHistory        = h;
        if (h.position.w != 0u)
        {
            float          anisoQ;
            GIDenoiseGuide guideQ = GlossyUnpackGuide(h.position, h.normal, anisoQ);
            vec4           valQ   = h.moments.z > 0.0
                                      ? (computeResidual ? GlossyResidualSample(q, h.slow, guideQ, anisoQ) : h.slow)
                                      : vec4(0.0);
            sValue[slot]          = PackGlossyHalf4(valQ);
            vec3 dVal = (hasReflectedLights && GlossyReceiver(guideQ, anisoQ)
                         && (anisoQ > 0.0 || guideQ.roughness >= glossy.control.w))
                          ? glossyRaw[2u * idx + 1u].yzw
                          : vec3(0.0);
            sDirectMass[slot] = PackGlossyHalf4(vec4(dVal, h.moments.z));
        }
        else
        {
            sValue[slot]      = uvec2(0u);
            sDirectMass[slot] = uvec2(0u);
        }
    }
    else
    {
        sValue[slot]      = uvec2(0u);
        sDirectMass[slot] = uvec2(0u);
    }
}
#else
layout(local_size_x = 8, local_size_y = 8) in;
shared uint sWorkgroupActive;
#endif

// Field-GI mirror fallback (radius 1, never executed on hardware RT where GlossyDeterministicMirror is true).
// Isolated in its own helper so mirror moments/stdErr never inflate register pressure in the hot rough loop.
void GlossyFilterMirrorTaps(ivec2          p,
                            uint           centerSlot,
                            GIDenoiseGuide guide,
                            vec4           centerMoments,
                            inout vec4     result,
                            inout float    total,
                            inout float    kernelMass)
{
    const bool horizontal   =
#ifdef GLOSSY_FILTER_HORIZONTAL
        true;
#else
        false;
#endif
    float centerLuma    = GlossyLuma(result.rgb);
    float variance      = max(centerMoments.x - centerMoments.w * centerMoments.w, 0.0);
    float centerStdErr  = sqrt(variance / max(centerMoments.z, 1.0));
    float centerSamples = min(centerMoments.z, 4.0) + max(centerMoments.z - kGlossyHistoryFrames, 0.0);
    float spatialWeight = exp2(-(0.5 * 1.44269504));
    for (int dir = -1; dir <= 1; dir += 2)
    {
        ivec2 q = p + (horizontal ? ivec2(dir, 0) : ivec2(0, dir));
        if (!GlossyInView(q))
        {
            continue;
        }
        kernelMass += spatialWeight;
        uint  tapIdx   = GlossyIndex(q);
        uvec4 tapPosId = glossyCurrent[tapIdx].position;
        if (tapPosId.w != guide.identity)
        {
            continue;
        }
        float          sampleAniso;
        GIDenoiseGuide sampleGuide = GlossyUnpackGuide(tapPosId, glossyCurrent[tapIdx].normal, sampleAniso);
#ifdef GLOSSY_FILTER_HORIZONTAL
        uint  tapSlot = uint(int(centerSlot) + dir);
        float mass    = UnpackGlossyHalf4(sDirectMass[tapSlot]).a;
#else
        float mass    = glossyFiltered[2u * tapIdx + 1u].a;
#endif
        if (mass <= 0.0)
        {
            continue;
        }
        vec4  sampleMoments = glossyCurrent[tapIdx].moments;
        float geomWeight    = DenoiseSurfaceWeight(guide, sampleGuide) * DenoiseLobeWeight(guide, sampleGuide)
                            * float(sampleAniso <= 0.0 && sampleGuide.roughness < glossy.control.w)
                            * float(abs(centerMoments.y - sampleMoments.y) <= max(.005, .1 * centerMoments.y));
        if (geomWeight <= 1e-4)
        {
            continue;
        }
#ifdef GLOSSY_FILTER_HORIZONTAL
        vec4 value = UnpackGlossyHalf4(sValue[tapSlot]);
#else
        vec4 value = glossyFiltered[2u * tapIdx];
#endif
        float sampleLuma     = GlossyLuma(value.rgb);
        float sampleVariance = max(sampleMoments.x - sampleMoments.w * sampleMoments.w, 0.0);
        float sampleStdErr   = sqrt(sampleVariance / max(sampleMoments.z, 1.0));
        float pairStdErr     = 0.5 * (centerStdErr + sampleStdErr);
        float lumaScale      = max(max(.02, 2.5 * pairStdErr), .125 * (centerLuma + sampleLuma));
        float weight         = geomWeight * spatialWeight * (min(sampleMoments.z, 4.0) / max(centerSamples, 1.0))
                             * exp2((-abs(sampleLuma - centerLuma) * 1.44269504) / lumaScale);
        result += value * weight;
        total  += weight;
    }
}

void main()
{
#ifdef GLOSSY_UNCOVERED_RESET
    if (gl_GlobalInvocationID == uvec3(0u))
    {
        glossyUncoveredArgs = uvec4(0u, 1u, 1u, 0u);
        glossyEdgeArgs      = uvec4(0u, 1u, 1u, 0u);
        glossyDirectEdgeArgs = uvec4(0u, 1u, 1u, 0u);
    }
#endif

    ivec2 tileGrid = ivec2((glossy.extent.xy + 7u) >> 3u);
    if (gl_LocalInvocationIndex == 0u)
    {
        sWorkgroupActive = 0u;
    }
    barrier();

#ifdef GLOSSY_FILTER_HORIZONTAL
    const bool horizontal = true;
    uint       row        = gl_LocalInvocationID.x;
    {
        int  tx0      = int(gl_WorkGroupID.x) * 8 - 1;
        int  ty0      = int(gl_WorkGroupID.y >> 3u) - 3;
        bool laneHit  = false;
        for (uint k = row; k < 70u && !laneHit; k += 64u)
        {
            int tx = tx0 + int(k % 10u);
            int ty = ty0 + int(k / 10u);
            if (tx >= 0 && tx < tileGrid.x && ty >= 0 && ty < tileGrid.y)
            {
                laneHit = glossyTileMask[uint(ty) * uint(tileGrid.x) + uint(tx)] != 0u;
            }
        }
        if (subgroupBallot(laneHit) != uvec4(0u) && subgroupElect())
        {
            atomicOr(sWorkgroupActive, 1u);
        }
    }
    barrier();
    if (sWorkgroupActive == 0u)
    {
        return;
    }
    ivec2      baseCoord          = ivec2(int(gl_WorkGroupID.x * kGlossyTileSpan), int(gl_WorkGroupID.y));
    ivec2      p                  = baseCoord + ivec2(int(row), 0);
    bool       valid              = GlossyInView(p);
    bool       hasReflectedLights = GlossyHasReflectedLights();
    bool       computeResidual    = gi.lighting.y != 0.0;
    uint       centerSlot         = uint(kGlossyFilterHalo) + row;

    GlossyHistory center;
    GlossyLoadHorizontalSlot(centerSlot, p, hasReflectedLights, computeResidual, center);
    if (row < uint(2 * kGlossyFilterHalo))
    {
        bool          leftHalo = row < uint(kGlossyFilterHalo);
        uint          haloSlot = leftHalo ? row : (kGlossyTileSpan + row);
        int           delta    = leftHalo ? (int(row) - kGlossyFilterHalo)
                                          : (int(kGlossyTileSpan) + int(row) - kGlossyFilterHalo);
        GlossyHistory unused;
        GlossyLoadHorizontalSlot(haloSlot, baseCoord + ivec2(delta, 0), hasReflectedLights, computeResidual, unused);
    }
    barrier();
#else
    const bool horizontal = false;
    {
        bool laneHit = false;
        if (gl_LocalInvocationIndex < 9u)
        {
            int tx = int(gl_WorkGroupID.x) + int(gl_LocalInvocationIndex % 3u) - 1;
            int ty = int(gl_WorkGroupID.y) + int(gl_LocalInvocationIndex / 3u) - 1;
            if (tx >= 0 && tx < tileGrid.x && ty >= 0 && ty < tileGrid.y)
            {
                laneHit = glossyTileMask[uint(ty) * uint(tileGrid.x) + uint(tx)] != 0u;
            }
        }
        if (subgroupBallot(laneHit) != uvec4(0u) && subgroupElect())
        {
            atomicOr(sWorkgroupActive, 1u);
        }
    }
    barrier();
    ivec2 p     = ivec2(gl_GlobalInvocationID.xy);
    bool  valid = GlossyInView(p);
    if (sWorkgroupActive == 0u)
    {
        if (valid)
        {
            uint index                    = GlossyIndex(p);
            glossyOutput[2u * index]      = vec4(0.0);
            glossyOutput[2u * index + 1u] = vec4(0.0);
        }
        return;
    }
    bool hasReflectedLights = GlossyHasReflectedLights();
    uint centerSlot         = 0u;
#endif

    if (valid)
    {
        uint           index = GlossyIndex(p);
        float          aniso;
        GIDenoiseGuide guide;
        vec4           result;
        vec4           centerDM;
        vec4           centerMoments;
        float          centerSlowA;
#ifdef GLOSSY_FILTER_HORIZONTAL
        guide         = GlossyUnpackGuide(center.position, center.normal, aniso);
        result        = UnpackGlossyHalf4(sValue[centerSlot]);
        centerDM      = UnpackGlossyHalf4(sDirectMass[centerSlot]);
        centerMoments = center.moments;
        centerSlowA   = center.slow.a;
#else
        uvec4 centerPos = glossyCurrent[index].position;
        if (centerPos.w != 0u)
        {
            guide         = GlossyUnpackGuide(centerPos, glossyCurrent[index].normal, aniso);
            centerMoments = glossyCurrent[index].moments;
            centerSlowA   = glossyCurrent[index].slow.a;
            result        = glossyFiltered[2u * index];
            centerDM      = glossyFiltered[2u * index + 1u];
        }
        else
        {
            glossyOutput[2u * index]      = vec4(0.0);
            glossyOutput[2u * index + 1u] = vec4(0.0);
            return;
        }
#endif
        bool  measured     = centerMoments.z > 0.0;
        bool  mirror       = aniso <= 0.0 && guide.roughness < glossy.control.w;
        bool  filterDirect = !mirror && GlossyReceiver(guide, aniso) && hasReflectedLights;
        vec3  directSum    = filterDirect ? centerDM.rgb : vec3(0.0);
        float total        = mirror ? float(measured) : centerDM.a;
        result            *= total;
        float kernelMass   = 1.0;
        float directTotal  = 1.0;

        if (guide.identity != 0u && (measured || !mirror) && !GlossyDeterministicMirror(guide, aniso)
            && glossy.control.y != 0.0)
        {
            if (mirror)
            {
                GlossyFilterMirrorTaps(p, centerSlot, guide, centerMoments, result, total, kernelMass);
            }
            else
            {
                float effRough = GlossyEffectiveRoughness(guide.roughness, aniso);
                float roughFraction =
                    clamp((effRough - glossy.control.w) / max(glossy.control.z - glossy.control.w, 1e-4), 0.0, 1.0);
                float viewDist     = max(length(guide.position - sceneUbo.viewPosition.xyz), 0.01);
                float axisDistance = unpackHalf2x16(floatBitsToUint(glossyRaw[2u * index + 1u].x)).y;
                float hitDist      = axisDistance >= 0.0 ? axisDistance : centerMoments.y;
                float hitFactor    = hitDist > 0.0 ? clamp(hitDist / (hitDist + 0.4 * viewDist), 0.15, 1.0)
                                                   : (axisDistance == 0.0 || centerSlowA > 0.1 ? 1.0 : 0.25);
                float coneFactor   = clamp(sqrt(max(roughFraction, 0.04)) * hitFactor, 0.10, 1.0);
                int   radius       = int(round(mix(1.0, 5.0, coneFactor)));
                float spatialSigma = mix(1.0, 3.6, coneFactor);
                vec3  centerLobe   = reflect(-DenoiseView(guide.position), guide.normal);
                {
                    ivec2 axis = horizontal ? ivec2(1, 0) : ivec2(0, 1);
                    ivec2 q    = GlossyInView(p + axis) ? (p + axis) : (p - axis);
                    if (GlossyInView(q))
                    {
                        uint           nIdx = GlossyIndex(q);
                        float          nAniso;
                        GIDenoiseGuide neighbor =
                            GlossyUnpackGuide(glossyCurrent[nIdx].position, glossyCurrent[nIdx].normal, nAniso);
                        if (neighbor.identity == 0u && (glossy.extent.z & 8u) == 0u)
                        {
                            neighbor = GlossyGuide(GlossyPixel(q));
                        }
                        if (DenoiseSurfaceWeight(guide, neighbor) > 0.0)
                        {
                            vec3  axis1     = reflect(-DenoiseView(neighbor.position), neighbor.normal);
                            vec3  target    = guide.position + centerLobe * hitDist;
                            vec3  incident  = hitDist > 0.0 ? normalize(target - neighbor.position) : centerLobe;
                            float stepAngle = length(axis1 - incident);
                            float cone      = 2.0 * atan(effRough * effRough);
                            // Reconstruct at the angular resolution of the VNDF observations.
                            // Longer history improves their mean without narrowing each ray's footprint.
                            float observations = clamp(centerMoments.z, 1.0, kGlossyHistoryFrames);
                            float width        = cone / max(stepAngle * sqrt(observations), 1e-5);
                            spatialSigma    = max(spatialSigma, min(width, 6.0));
                            radius          = max(radius, int(ceil(2.5 * spatialSigma)));
                        }
                    }
                }
                float invSigmaSqLog2 = (0.5 * 1.44269504) / (spatialSigma * spatialSigma);
                float directSigma    = 0.75;
                if (filterDirect)
                {
                    float alpha = effRough * effRough;
                    if (glossy.projection.y < 0.5)
                    {
                        directSigma = clamp((axisDistance > 0.0 ? axisDistance : 0.25 * viewDist) * 1.1 * alpha
                                                * glossy.projection.x,
                                            0.75, 12.0);
                    }
                    else
                    {
                        float directRatio = axisDistance > 0.0 ? clamp(axisDistance / (viewDist + axisDistance), 0.05, 0.75) : 0.25;
                        directSigma       = clamp(glossy.projection.x * 1.1 * alpha * directRatio, 0.75, 12.0);
                    }
                }
                int   directRadius         = filterDirect ? clamp(int(ceil(3.0 * directSigma)), 2, kGlossyFilterHalo) : 0;
                float directInvSigmaSqLog2 = (0.5 * 1.44269504) / (directSigma * directSigma);
                float directEdgeFloor      = exp2(-directInvSigmaSqLog2 * float((directRadius + 1) * (directRadius + 1)));
                float directCenterW        = max(1.0 - directEdgeFloor, 1e-4);
                directSum                 *= directCenterW;
                directTotal                = directCenterW;
                int   loopRadius           = min(max(radius, directRadius), kGlossyFilterHalo);
                float planeLimit           = DenoisePlaneLimit(guide.position);
                for (int dir = -1; dir <= 1; dir += 2)
                {
                    bool directConnected = filterDirect;
                    for (int step = 1; step <= loopRadius; ++step)
                    {
                        int   offset = dir * step;
                        ivec2 q      = p + (horizontal ? ivec2(offset, 0) : ivec2(0, offset));
                        if (!GlossyInView(q))
                        {
                            break;
                        }
                        float offsetSq      = float(step * step);
                        float spatialWeight = step <= radius ? exp2(-invSigmaSqLog2 * offsetSq) : 0.0;
                        kernelMass         += spatialWeight;
                        uint  tapIdx        = GlossyIndex(q);
                        uvec4 tapPosId      = glossyCurrent[tapIdx].position;
                        if (tapPosId.w != guide.identity)
                        {
                            directConnected = false;
                            if (step > radius)
                            {
                                break;
                            }
                            continue;
                        }
                        float          sampleAniso;
                        GIDenoiseGuide sampleGuide = GlossyUnpackGuide(tapPosId, glossyCurrent[tapIdx].normal, sampleAniso);
                        float          geomWeight  = GlossyRoughSurfaceWeight(guide, aniso, sampleGuide, sampleAniso, centerLobe,
                                                                              planeLimit, 0.40, true);
                        if (!GlossyReceiver(sampleGuide, sampleAniso))
                        {
                            directConnected = false;
                        }
                        if (geomWeight <= 1e-4)
                        {
                            directConnected = false;
                            if (step > radius)
                            {
                                break;
                            }
                            continue;
                        }
#ifdef GLOSSY_FILTER_HORIZONTAL
                        uint tapSlot = uint(int(centerSlot) + offset);
                        vec4 tapDM   = UnpackGlossyHalf4(sDirectMass[tapSlot]);
#else
                        vec4 tapDM   = glossyFiltered[2u * tapIdx + 1u];
#endif
                        if (step <= radius && tapDM.a > 0.0)
                        {
#ifdef GLOSSY_FILTER_HORIZONTAL
                            vec4 value = UnpackGlossyHalf4(sValue[tapSlot]);
#else
                            vec4 value = glossyFiltered[2u * tapIdx];
#endif
                            float weight = geomWeight * spatialWeight * tapDM.a;
                            result      += value * weight;
                            total       += weight;
                        }
                        if (directConnected && step <= directRadius)
                        {
                            float dw     = geomWeight * max(exp2(-directInvSigmaSqLog2 * offsetSq) - directEdgeFloor, 0.0);
                            directSum   += tapDM.rgb * dw;
                            directTotal += dw;
                        }
                    }
                }
            }
        }
        uint outIndex                    = GlossyIndex(p);
        result                          /= max(total, 1e-20);
        glossyOutput[2u * outIndex]      = result;
        glossyOutput[2u * outIndex + 1u] = vec4(filterDirect ? directSum / directTotal : vec3(0), total / kernelMass);
    }
}
