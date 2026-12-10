#include "screen_probe.glsl"
#include "gi_common.glsl"
layout(std430, set = 1, binding = 87) readonly buffer FilteredScreenProbeLighting
{
    vec4 filteredProbeLighting[];
};
layout(set = 1, binding = 88, rgba16f) writeonly uniform image2D probeSky;
layout(set = 1, binding = 89, rgba16f) writeonly uniform image2D probeBounce;
layout(set = 1, binding = 90, rgba16f) writeonly uniform image2D probeSpecular;
layout(set = 1, binding = 161, rg16f) writeonly uniform image2D probeNoise;
#ifdef SCREEN_PROBE_GATHER_SOURCES
#    include "screen_probe_source_gather.glsl"
#endif
layout(local_size_x = ZEN_SCREEN_PROBE_SPACING, local_size_y = ZEN_SCREEN_PROBE_SPACING) in;
#include "screen_probe_footprint.glsl"
const uint kProbeSubtileWidth = ZEN_SCREEN_PROBE_SPACING / 2u;
const uint kProbeSubtileArea  = kProbeSubtileWidth * kProbeSubtileWidth;
// Store all 98 footprint slots directly in compact SoA SMEM (2,432 B, 2,560 B aligned -> 3 CTAs/SM
// even inside Blackwell's 8 KB/SM carveout) with zero overflow code or ProbeTileFootprint in the gather loop.
shared float gatherPosX[kProbeFootprints];
shared float gatherPosY[kProbeFootprints];
shared float gatherPosZ[kProbeFootprints];
shared uint  gatherId[kProbeFootprints];
shared uint  gatherOctNorm[kProbeFootprints];
shared uint  gatherRelSpacing[kProbeFootprints];
shared uint  gatherMask[kProbeMaskWords];
shared uint  gatherExcluded[4][kProbeMaskWords]; // left, right, top, bottom

void ProbeMaskGatherSlot(uint tap, vec2 pixel)
{
    uint  word        = tap >> 5u;
    uint  bit         = 1u << (tap & 31u);
    uvec2 origin      = gl_WorkGroupID.xy * gl_WorkGroupSize.xy;
    vec2  low         = clamp(pixel, vec2(origin) + .5, vec2(origin + (kProbeSubtileWidth - 1u)) + .5);
    vec2  high        = clamp(pixel, vec2(origin + kProbeSubtileWidth) + .5, vec2(origin + (gl_WorkGroupSize.xy - 1u)) + .5);
    float spacing     = float(screenProbe.spacing);
    bvec2 excludeLow  = greaterThanEqual(abs((pixel - low) / spacing), vec2(2.0));
    bvec2 excludeHigh = greaterThanEqual(abs((pixel - high) / spacing), vec2(2.0));
    atomicOr(gatherMask[word], bit);
    if (excludeLow.x)
    {
        atomicOr(gatherExcluded[0][word], bit);
    }
    if (excludeHigh.x)
    {
        atomicOr(gatherExcluded[1][word], bit);
    }
    if (excludeLow.y)
    {
        atomicOr(gatherExcluded[2][word], bit);
    }
    if (excludeHigh.y)
    {
        atomicOr(gatherExcluded[3][word], bit);
    }
}

void ProbeLoadGatherFootprints()
{
    uint lane = gl_LocalInvocationIndex;
    if (lane < kProbeMaskWords)
    {
        gatherMask[lane] = 0u;
        for (uint side = 0u; side < 4u; ++side)
        {
            gatherExcluded[side][lane] = 0u;
        }
    }
    barrier();
    vec2  tileCenter = (vec2(gl_WorkGroupID.xy) + 0.5) * float(screenProbe.spacing);
    float invSpacing = 1.0 / float(screenProbe.spacing);
    for (uint tap = lane; tap < kProbeFootprints; tap += gl_WorkGroupSize.x * gl_WorkGroupSize.y)
    {
        uint        index;
        ScreenProbe probe;
        vec2        pixel;
        if (ProbeTileFootprint(tap, index, probe, pixel))
        {
            gatherPosX[tap]       = probe.position.x;
            gatherPosY[tap]       = probe.position.y;
            gatherPosZ[tap]       = probe.position.z;
            gatherId[tap]         = probe.source.w;
            gatherOctNorm[tap]    = packUnorm2x16(EncodeGBufferNormal(probe.normal.xyz));
            gatherRelSpacing[tap] = packSnorm2x16((pixel - tileCenter) * (invSpacing * 0.4));
            ProbeMaskGatherSlot(tap, pixel);
        }
    }
    barrier();
}

ivec2 GatherPixel(uint lane)
{
    uint  subtileIndex = lane >> 6u;
    uvec2 subtile      = uvec2(subtileIndex & 1u, subtileIndex >> 1u);
    uvec2 localPixel   = uvec2(lane & 7u, (lane >> 3u) & 7u);
    return ivec2(gl_WorkGroupID.xy * gl_WorkGroupSize.xy + subtile * kProbeSubtileWidth + localPixel);
}

vec2 GatherMyRel(uint lane)
{
    uint  subtileIndex = lane >> 6u;
    uvec2 subtile      = uvec2(subtileIndex & 1u, subtileIndex >> 1u);
    uvec2 localPixel   = uvec2(lane & 7u, (lane >> 3u) & 7u);
    return (vec2(subtile * kProbeSubtileWidth + localPixel) - 7.5) * (1.0 / float(ZEN_SCREEN_PROBE_SPACING));
}

vec3 EvaluateFilteredSignal(uint baseAddr, float normalOffset, vec3 baseNormal, out float extra)
{
    vec4  c0 = filteredProbeLighting[baseAddr + 0u];
    vec4  c1 = filteredProbeLighting[baseAddr + 1u];
    float r  = max(dot(c0.xyz, baseNormal), 0.0) + c0.w * normalOffset;
    float g  = max(dot(c1.xyz, baseNormal), 0.0) + c1.w * normalOffset;
    vec4  c2 = filteredProbeLighting[baseAddr + 2u];
    vec4  c3 = filteredProbeLighting[baseAddr + 3u];
    float b  = max(dot(c2.xyz, baseNormal), 0.0) + c2.w * normalOffset;
    extra    = c3.w;
    return max(c3.rgb + vec3(r, g, b), vec3(0.0));
}

void main()
{
    ProbeLoadGatherFootprints();
    ivec2 pixel = GatherPixel(gl_LocalInvocationIndex);
    if (HybridInView(pixel))
    {
        float  depth        = texelFetch(receiverDepth, pixel, 0).r;
        bool   hasSurface   = depth < 1.0;
        vec3   baseNormal   = vec3(0);
        uint   identity     = 0u;
        vec3   sky = vec3(0), bounce = vec3(0);
        float  total = 0.0, age = 0.0;
        vec2   measuredNoise = vec2(0);

        if (hasSurface)
        {
            vec2   first        = vec2(0);
            uvec2  lowerUpper   = uvec2(packHalf2x16(vec2(1e4)), packHalf2x16(vec2(-1e4)));
            vec3   second       = vec3(0);
            vec2   lumaSecond   = vec2(0);
            mat2x3 skyMoment    = mat2x3(0);
            mat2x3 bounceMoment = mat2x3(0);
            uvec2  surfaceId    = texelFetch(receiverSurface, pixel, 0).rg;
            identity            = surfaceId.g;
            uint  myOctGeom     = surfaceId.r;
            vec3  position      = HybridPosition(pixel);
            baseNormal          = HybridNormal(pixel);
            vec3  geometric     = DecodeGBufferNormal(unpackUnorm2x16(myOctGeom));
            uint  fallbackTap   = 0xffffffffu;
            float fallbackW     = 0.0;
            for (uint word = 0u; word < kProbeMaskWords; ++word)
            {
                uint subIdx = gl_LocalInvocationIndex >> 6u;
                uint mask   = gatherMask[word] & ~(gatherExcluded[subIdx & 1u][word] | gatherExcluded[2u + (subIdx >> 1u)][word]);
                while (mask != 0u)
                {
                    uint tap = (word << 5u) + uint(findLSB(mask));
                    mask    &= mask - 1u;
                    if (gatherId[tap] != identity)
                    {
                        continue;
                    }
                    vec2 delta = unpackSnorm2x16(gatherRelSpacing[tap]) * 2.5 - GatherMyRel(gl_LocalInvocationIndex);
                    vec2 ad    = abs(delta);
                    if (any(greaterThanEqual(ad, vec2(2.0))))
                    {
                        continue;
                    }
                    vec2  axisWeight = ProbeCubicWeight(ad);
                    float rawSpatial = axisWeight.x * axisWeight.y;
                    float spatial    = max(rawSpatial - 0.003, 0.0);
                    if (spatial <= 0.0 && (total > 0.0 || rawSpatial <= fallbackW))
                    {
                        continue;
                    }
                    vec3  probePos = vec3(gatherPosX[tap], gatherPosY[tap], gatherPosZ[tap]);
                    uint  octNorm  = gatherOctNorm[tap];
                    float planeW;
                    float normalOffset;
                    if (octNorm == myOctGeom)
                    {
                        vec3  dPos = position - probePos;
                        float pl   = abs(dot(dPos, geometric));
                        if (pl == 0.0)
                        {
                            planeW = 1.0;
                        }
                        else
                        {
                            float minT = screenProbe.control.x * .00002;
                            float tol2 = max(minT * minT, dot(dPos, dPos) * .0016);
                            float rat  = pl * pl / tol2;
                            planeW     = rat > 24.0 ? 0.0 : exp2(-rat);
                        }
                        normalOffset = dot(geometric, baseNormal) - 1.0;
                    }
                    else
                    {
                        vec3 probeNorm = DecodeGBufferNormal(unpackUnorm2x16(octNorm));
                        planeW         = ProbePlaneAgreement(position, geometric, probePos, probeNorm);
                        normalOffset   = dot(probeNorm, baseNormal) - 1.0;
                    }
                    float weight = spatial * planeW;
                    if (weight <= 0.0)
                    {
                        float pw = rawSpatial * planeW;
                        if (total == 0.0 && pw > fallbackW)
                        {
                            fallbackW   = pw;
                            fallbackTap = tap;
                        }
                        continue;
                    }
                    uint baseAddr = ProbeFootprintIndex(tap) * ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS;

                    first        += weight * delta;
                    second       += weight * vec3(delta.x * delta.x, delta.x * delta.y, delta.y * delta.y);
                    lowerUpper.x  = packHalf2x16(min(unpackHalf2x16(lowerUpper.x), delta));
                    lowerUpper.y  = packHalf2x16(max(unpackHalf2x16(lowerUpper.y), delta));
                    total        += weight;

                    float extra0;
                    vec3  irr0     = EvaluateFilteredSignal(baseAddr, normalOffset, baseNormal, extra0);
                    float luma0    = HybridLuminance(irr0);
                    lumaSecond.x  += weight * luma0 * luma0;
                    vec2 noiseStd  = unpackHalf2x16(floatBitsToUint(extra0));
                    measuredNoise += weight * (noiseStd * noiseStd);
                    irr0          *= weight;
                    sky           += irr0;
                    skyMoment     += mat2x3(delta.x * irr0, delta.y * irr0);

                    float probeAge;
                    vec3  irr1    = EvaluateFilteredSignal(baseAddr + 4u, normalOffset, baseNormal, probeAge);
                    float luma1   = HybridLuminance(irr1);
                    lumaSecond.y += weight * luma1 * luma1;
                    age          += weight * probeAge;
                    irr1         *= weight;
                    bounce       += irr1;
                    bounceMoment += mat2x3(delta.x * irr1, delta.y * irr1);
                }
            }
            if (total > 0.0)
            {
                float invTotal  = 1.0 / max(total, 1e-20);
                sky            *= invTotal;
                bounce         *= invTotal;
                measuredNoise  *= invTotal;
                age            *= invTotal;
                vec2  center        = first * invTotal;
                vec3  covariance    = second * invTotal - vec3(center.x * center.x, center.x * center.y, center.y * center.y);
                float pixelVariance = 1.0 / (12.0 * float(screenProbe.spacing * screenProbe.spacing));
                covariance.xz       = max(covariance.xz, vec2(0));
                float spread        = length(vec2(covariance.x - covariance.z, 2.0 * covariance.y));
                vec2  eigen         = max(.5 * (covariance.x + covariance.z + vec2(spread, -spread)), vec2(0));
                vec2  inverse       = eigen / (eigen * eigen + pixelVariance * pixelVariance);
                mat2  inverseCovariance =
                    mat2(inverse.y)
                    + ((inverse.x - inverse.y) / max(spread, 1e-12)) * (mat2(covariance.xy, covariance.yz) - mat2(eigen.y));
                vec2  slope     = inverseCovariance * center;
                vec2  furthest  = mix(unpackHalf2x16(lowerUpper.x), unpackHalf2x16(lowerUpper.y), greaterThanEqual(slope, vec2(0)));
                slope          /= max(1.0, dot(slope, furthest - center));
                vec2  mean      = vec2(HybridLuminance(sky), HybridLuminance(bounce));
                vec2  spatialVariance = max(lumaSecond * invTotal - mean * mean, vec2(0));
                vec2  skyCov    = vec2(HybridLuminance(skyMoment[0]), HybridLuminance(skyMoment[1])) * invTotal - mean.x * center;
                vec2  bounceCov =
                    vec2(HybridLuminance(bounceMoment[0]), HybridLuminance(bounceMoment[1])) * invTotal - mean.y * center;
                vec2  explained  = vec2(dot(skyCov, inverseCovariance * skyCov), dot(bounceCov, inverseCovariance * bounceCov));
                vec2  confidence = clamp((explained - measuredNoise) / max(spatialVariance, vec2(1e-20)), vec2(0), vec2(1));
                float shift      = dot(center, slope);
                sky              = max(sky + confidence.x * (sky * shift - (skyMoment * slope) * invTotal), vec3(0));
                bounce           = max(bounce + confidence.y * (bounce * shift - (bounceMoment * slope) * invTotal), vec3(0));
            }
            else if (fallbackTap != 0xffffffffu)
            {
                vec3  fbNorm       = DecodeGBufferNormal(unpackUnorm2x16(gatherOctNorm[fallbackTap]));
                float normalOffset = dot(fbNorm, baseNormal) - 1.0;
                uint  baseAddr     = ProbeFootprintIndex(fallbackTap) * ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS;
                float extra0;
                sky                = EvaluateFilteredSignal(baseAddr, normalOffset, baseNormal, extra0);
                vec2  noiseStd     = unpackHalf2x16(floatBitsToUint(extra0));
                measuredNoise      = noiseStd * noiseStd;
                bounce             = EvaluateFilteredSignal(baseAddr + 4u, normalOffset, baseNormal, age);
                total              = fallbackW;
            }
        }

        pixel = GatherPixel(gl_LocalInvocationIndex);
#ifdef SCREEN_PROBE_GATHER_SOURCES
        if (hasSurface && (screenProbe.gatherFlags & 1u) == 0u)
        {
            vec3 sourceSky = vec3(0);
            GatherProbeSourcesDiffuse(pixel, baseNormal, sourceSky);
            sky += sourceSky;
        }
#endif
        float clampedSupport = min(total, 1.0);
        float skyMetadata    = (screenProbe.gatherFlags & 1u) != 0u ? clampedSupport : age;
        imageStore(probeSky, pixel, vec4(sky, skyMetadata));
        float bounceAge = (identity != 0u && total == 0.0) ? -1.0 : age;
        imageStore(probeBounce, pixel, vec4(bounce * gi.volume.w, bounceAge));
        if ((screenProbe.gatherFlags & 1u) != 0u)
        {
            vec2 scaledNoise = max(vec2(measuredNoise.x, measuredNoise.y * gi.volume.w * gi.volume.w), vec2(0.0));
            imageStore(probeNoise, pixel, vec4(sqrt(scaledNoise), 0.0, 0.0));
        }
        else if ((screenProbe.gatherFlags & 4u) != 0u)
        {
            imageStore(probeNoise, pixel, vec4(clampedSupport, 0.0, 0.0, 0.0));
        }
        if ((screenProbe.gatherFlags & 4u) == 0u)
        {
            imageStore(probeSpecular, pixel, vec4(0, 0, 0, 1));
        }
    }
}
