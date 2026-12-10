#include "screen_probe_pixel_guide.glsl"

// Separate 2D RGBA16F color (hardware bilinear filterable for 5-tap Jimenez Catmull-Rom)
// and 2D RG32UI metadata (x: log2 geometric weight [16f] | UNORM8 roughness | missed frames,
// y: octahedral direction). Same 16 B/px VRAM as RGBA32UI while cutting outer-tap bandwidth
// in half and replacing 12 manual unpacks with 5 hardware bilinear textureLod() fetches.
layout(set = 1, binding = 151) uniform sampler2D previousReflectionColor;
layout(set = 1, binding = 152, rgba16f) writeonly uniform image2D currentReflectionColor;
layout(set = 1, binding = 167) uniform usampler2D previousReflectionMeta;
layout(set = 1, binding = 168, rg32ui) writeonly uniform uimage2D currentReflectionMeta;

vec4 ReflectionHistoryCubic5Tap(ivec2 base, vec2 fraction, vec2 invExtent)
{
    vec4  wx      = CatmullRomWeights(fraction.x);
    vec4  wy      = CatmullRomWeights(fraction.y);
    float w12x    = wx[1] + wx[2];
    float w12y    = wy[1] + wy[2];
    float u0      = (float(base.x) - 0.5) * invExtent.x;
    float u12     = (float(base.x) + 0.5 + wx[2] / w12x) * invExtent.x;
    float u3      = (float(base.x) + 2.5) * invExtent.x;
    float v0      = (float(base.y) - 0.5) * invExtent.y;
    float v12     = (float(base.y) + 0.5 + wy[2] / w12y) * invExtent.y;
    float v3      = (float(base.y) + 2.5) * invExtent.y;

    float wTop    = w12x * wy[0];
    float wLeft   = wx[0] * w12y;
    float wCenter = w12x * w12y;
    float wRight  = wx[3] * w12y;
    float wBottom = w12x * wy[3];

    vec4 sum = wTop * textureLod(previousReflectionColor, vec2(u12, v0), 0.0)
             + wLeft * textureLod(previousReflectionColor, vec2(u0, v12), 0.0)
             + wCenter * textureLod(previousReflectionColor, vec2(u12, v12), 0.0)
             + wRight * textureLod(previousReflectionColor, vec2(u3, v12), 0.0)
             + wBottom * textureLod(previousReflectionColor, vec2(u12, v3), 0.0);
    return sum / max(wTop + wLeft + wCenter + wRight + wBottom, 1e-20);
}

// Both estimators measure incoming radiance plus escape probability, before the current
// material and analytic source terms. Only the unrepresented fraction of the probe footprint
// uses the independent GGX observations. A single bright ray cannot establish a distribution.
void CombineRoughReceiverSamples(ivec2 pixel, GIDenoiseGuide guide, vec3 direction, inout float support, inout vec4 value)
{
    vec2  coordinate = GlossyCoordinate(vec2(pixel)) / float(kRoughProbeSampleStride);
    ivec2 base       = ivec2(floor(coordinate));
    vec2  fraction   = fract(coordinate);
    float limit      = DenoisePlaneLimit(guide.position);
    vec4  sum        = vec4(0);
    vec4  moments    = vec4(0);
    for (int tap = 0; tap < 4; ++tap)
    {
        ivec2 offset = ivec2(tap & 1, tap >> 1);
        ivec2 q      = (base + offset) * kRoughProbeSampleStride;
        if (GlossyInView(q))
        {
            uint idx  = GlossyIndex(q);
            vec4 hMom = glossyCurrent[idx].moments;
            if (hMom.z > 0.0)
            {
                uvec4          hPos = glossyCurrent[idx].position;
                if (hPos.w == guide.identity)
                {
                    uvec4          hNorm = glossyCurrent[idx].normal;
                    float          otherAniso;
                    GIDenoiseGuide other   = GlossyUnpackGuide(hPos, hNorm, otherAniso);
                    vec2           spatial = mix(1.0 - fraction, fraction, vec2(offset));
                    float          w       = spatial.x * spatial.y
                                           * GlossyRoughSurfaceWeight(guide, 0.0, other, otherAniso, direction, limit, .35);
                    if (w > 0.0)
                    {
                        sum     += w * glossyCurrent[idx].slow;
                        moments += GlossyObservationMomentsVec(hMom, w);
                    }
                }
            }
        }
    }
    if (moments.x > 0.0)
    {
        // Effective sample size of the weighted radiance observations. In a uniform dark
        // field use geometric sample count. A rare high-energy path reduces the count.
        float count = GlossyEffectiveSampleCount(moments);
        // Compare evidence in units of one ordinary probe batch. A second independent
        // batch establishes reproducibility before the fine estimate replaces missing mass.
        float confidence = clamp(count / float(ZEN_SCREEN_PROBE_RAYS) - 1.0, 0.0, 1.0);
        float fineWeight = (1.0 - support) * moments.x * confidence;
        if (fineWeight > 0.0)
        {
            value    = (support * value + (fineWeight / moments.x) * sum) / (support + fineWeight);
            support += fineWeight;
        }
    }
}

// A normalized spatial estimate alone cannot distinguish a footprint on the
// receiver from one grazing a different plane. Reproject the unnormalized mass
// alongside the estimate so the two observations retain their relative precision.
bool ResolveProbeReflection(ivec2          pixel,
                            GIDenoiseGuide guide,
                            vec3           baseNormal,
                            uint           currentDepthBits,
                            uint           currentNormals,
                            vec3           direction,
                            bool           eligible,
                            float          support,
                            float          independentlyReprojected,
                            inout vec4     value)
{
    ivec2 extent     = ivec2(hybrid.resolution.xy);
    float weight     = eligible ? min(support, 1.0) : 0.0;
    vec4  sum        = value * weight;
    uint  missed     = 0u;
    bool  stationary = hybrid.resolution.w != 0u;
    float window     = ProbeHistoryLimit();
    float survival   = (1.0 - 1.0 / window)
                     * (stationary && guide.roughness >= kProbeSpecularMinRoughness ? 1.0 : 1.0 - independentlyReprojected);
    vec2  previousPixel;
    if (eligible && (screenProbe.gatherFlags & 2u) != 0u && survival != 0.0
        && ReprojectProbePixel(pixel, guide.position, extent, previousPixel))
    {
        ivec2 base          = ivec2(floor(previousPixel));
        vec2  fraction      = fract(previousPixel);
        float alpha         = guide.roughness * guide.roughness;
        float invAlpha4     = 1.0 / max(alpha * alpha, 1e-8);
        float roughTol      = HybridReflectionRoughnessTolerance(guide.roughness);
        float roughness255  = guide.roughness * 255.0;
        float roughTol255   = roughTol * 255.0;
        float planeLimit    = 0.0;
        float normThresh    = 0.0;
        vec2  invExtent     = 1.0 / vec2(extent);
        if (!stationary)
        {
            planeLimit = DenoisePlaneLimit(guide.position);
            normThresh = mix(0.99, 0.9, alpha);
        }
        vec4  low           = vec4(1e30);
        vec4  high          = vec4(-1e30);
        float currentWeight = weight;
        bool  complete      = !stationary;
        // Visit the 4 inner bilinear taps FIRST so any failed inner tap immediately aborts all 8 outer taps.
        // Outer taps only validate previousGuide + RG32UI meta; color reconstruction uses 5 bilinear fetches.
        const ivec2 kOffsets[12] = ivec2[12](
            ivec2(0, 0), ivec2(1, 0), ivec2(0, 1), ivec2(1, 1),
            ivec2(0, -1), ivec2(1, -1), ivec2(-1, 0), ivec2(2, 0),
            ivec2(-1, 1), ivec2(2, 1), ivec2(0, 2), ivec2(1, 2));
        int tapCount = stationary ? 1 : 12;
        for (int tap = 0; tap < tapCount; ++tap)
        {
            bool inner = tap < 4;
            if (!inner && (!complete || weight <= currentWeight))
            {
                break;
            }
            ivec2 offset = kOffsets[tap];
            ivec2 p      = base + offset;
            if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, extent)))
            {
                complete = false;
                continue;
            }
            uvec3 oldG = texelFetch(previousGuide, p, 0).xyz;
            if (oldG.z != guide.identity)
            {
                complete = false;
                continue;
            }
            if (stationary && oldG.x != currentDepthBits)
            {
                complete = false;
                continue;
            }
            float plane = 1.0;
            if (!stationary)
            {
                bool sameNorm     = oldG.y == currentNormals;
                vec3 oldGeometric = guide.geometric;
                if (!sameNorm)
                {
                    vec4 normals   = unpackUnorm4x8(oldG.y);
                    vec3 oldNormal = DecodeGBufferNormal(normals.xy);
                    oldGeometric   = DecodeGBufferNormal(normals.zw);
                    if (dot(baseNormal, oldNormal) < normThresh || dot(guide.geometric, oldGeometric) < 0.99)
                    {
                        complete = false;
                        continue;
                    }
                }
                vec2  ndc         = (vec2(p) + 0.5) * invExtent * 2.0 - 1.0;
                vec4  clip        = pixelHistory.previousInverseViewProjection * vec4(ndc, uintBitsToFloat(oldG.x), 1.0);
                vec3  oldPosition = clip.xyz / clip.w + pixelHistory.previousWorldOrigin.xyz;
                vec3  deltaPos    = oldPosition - guide.position;
                float planeErr    = sameNorm ? abs(dot(deltaPos, guide.geometric))
                                             : max(abs(dot(deltaPos, guide.geometric)), abs(dot(deltaPos, oldGeometric)));
                if (planeErr > planeLimit)
                {
                    complete = false;
                    continue;
                }
                if (inner && planeErr > 0.0)
                {
                    if (sameNorm)
                    {
                        float minimum    = screenProbe.control.x * .00002;
                        float tolerance2 = max(minimum * minimum, dot(deltaPos, deltaPos) * .0016);
                        float ratio      = planeErr * planeErr / tolerance2;
                        plane            = ratio > 24.0 ? 0.0 : exp2(-ratio);
                    }
                    else
                    {
                        plane = ProbePlaneAgreement(guide.position, guide.geometric, oldPosition, oldGeometric);
                    }
                }
            }
            uvec2 meta         = texelFetch(previousReflectionMeta, p, 0).xy;
            uint  oldRoughness = bitfieldExtract(meta.x, 16, 8);
            uint  oldMissed    = meta.x >> 24u;
            if (oldRoughness == 0u || abs(float(oldRoughness) - roughness255) > roughTol255
                || (support == 0.0 && float(oldMissed + 1u) >= window))
            {
                complete = false;
                continue;
            }
            if (inner)
            {
                vec4  radiance     = texelFetch(previousReflectionColor, p, 0);
                vec3  oldDirection = DecodeGBufferNormal(unpackUnorm2x16(meta.y));
                float angular      = exp2(-(1.0 - clamp(dot(direction, oldDirection), 0.0, 1.0)) * (invAlpha4 * 1.44269504));
                vec2  spatial      = mix(vec2(1.0) - fraction, fraction, vec2(offset));
                float area         = spatial.x * spatial.y * plane;
                float w            = area * angular * survival * exp2(unpackHalf2x16(meta.x).x);
                sum               += w * radiance;
                weight            += w;
                low                = min(low, radiance);
                high               = max(high, radiance);
                if (w > 0.0)
                {
                    missed = max(missed, oldMissed + 1u);
                }
            }
        }
        if (complete && weight > currentWeight)
        {
            // Carry observation mass with positive bilinear weights. Reconstruct incident radiance
            // with 5 hardware bilinear taps to avoid diffusing the reflected image during motion.
            vec4 cubic = ReflectionHistoryCubic5Tap(base, fraction, invExtent);
            sum        = currentWeight * value + (weight - currentWeight) * clamp(cubic, low, high);
        }
    }
    uvec4 storedMeta = uvec4(0u);
    vec4  storedCol  = vec4(0.0);
    if (weight > 0.0)
    {
        value        = sum / weight;
        storedCol    = value;
        storedMeta.x = packHalf2x16(vec2(log2(weight), 0.0)) | (uint(round(255.0 * guide.roughness)) << 16u)
                     | ((support > 0.0 ? 0u : min(missed, 255u)) << 24u);
        storedMeta.y = packUnorm2x16(EncodeGBufferNormal(direction));
    }
    imageStore(currentReflectionColor, pixel, storedCol);
    imageStore(currentReflectionMeta, pixel, storedMeta);
    return weight > 0.0;
}
