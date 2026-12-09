#include "screen_probe_pixel_guide.glsl"

// RGBA16F stores incident radiance and sky escape fraction. Metadata stores log2 of
// the accumulated geometric weight, the UNORM8 receiver roughness and the number
// of frames since this surface last had a probe observation.
struct ProbeReflectionObservation
{
    uvec2 radiance;
    uint  metadata;
    uint  direction;
};
layout(std430, set = 1, binding = 151) readonly buffer PreviousProbeReflection
{
    ProbeReflectionObservation previousReflection[];
};
layout(std430, set = 1, binding = 152) writeonly buffer CurrentProbeReflection
{
    ProbeReflectionObservation currentReflection[];
};

// Both estimators measure incoming radiance plus escape probability, before the current
// material and analytic source terms. Only the unrepresented fraction of the probe footprint
// uses the independent GGX observations. A single bright ray cannot establish a distribution.
void CombineRoughReceiverSamples(ivec2 pixel, GIDenoiseGuide guide, vec3 direction, inout float support, inout vec4 value)
{
    vec2 coordinate = GlossyCoordinate(vec2(pixel)) / float(kRoughProbeSampleStride);
    ivec2 base      = ivec2(floor(coordinate));
    vec2 fraction   = fract(coordinate);
    float limit     = DenoisePlaneLimit(guide.position);
    vec4 sum        = vec4(0);
    vec4 moments    = vec4(0);
    for (int tap = 0; tap < 4; ++tap)
    {
        ivec2 offset = ivec2(tap & 1, tap >> 1);
        ivec2 q      = (base + offset) * kRoughProbeSampleStride;
        if (GlossyInView(q))
        {
            GlossyHistory history = glossyCurrent[GlossyIndex(q)];
            float age = history.moments.z;
            if (age > 0.0)
            {
                GIDenoiseGuide other = GlossyHistoryGuide(history, true);
                vec2 spatial = mix(1.0 - fraction, fraction, vec2(offset));
                float w = spatial.x * spatial.y
                        * GlossyRoughSurfaceWeight(guide, 0.0, other, GlossyHistoryAnisotropy(history), direction, limit, .35);
                sum     += w * history.slow;
                moments += GlossyObservationMoments(history, w);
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
            value = (support * value + (fineWeight / moments.x) * sum) / (support + fineWeight);
            support += fineWeight;
        }
    }
}

// A normalized spatial estimate alone cannot distinguish a footprint on the
// receiver from one grazing a different plane. Reproject the unnormalized mass
// alongside the estimate so the two observations retain their relative precision.
bool ResolveProbeReflection(ivec2          pixel,
                            GIDenoiseGuide guide,
                            vec3           direction,
                            bool           eligible,
                            float          support,
                            float          independentlyReprojected,
                            inout vec4     value)
{
    ivec2 extent = ivec2(hybrid.resolution.xy);
    uint  index  = uint(pixel.y * extent.x + pixel.x);
    float weight = eligible ? min(support, 1.0) : 0.0;
    vec4  sum    = value * weight;
    uint  missed = 0u;
    vec2  previousPixel;
    if (eligible && (screenProbe.gatherFlags & 2u) != 0u && ReprojectProbePixel(pixel, guide.position, extent, previousPixel))
    {
        bool  stationary = hybrid.resolution.w != 0u;
        ivec2 base       = ivec2(floor(previousPixel));
        vec2  fraction   = fract(previousPixel);
        float alpha      = guide.roughness * guide.roughness;
        float window     = ProbeHistoryLimit();
        // The angular atlas already follows world-space probe observations. When the camera
        // moves, evaluate that signal at the new view direction and shading normal. Only
        // the independent receiver observations need another screen-space reprojection.
        float          survival     = (1.0 - 1.0 / window) * (stationary && guide.roughness >= kProbeSpecularMinRoughness ? 1.0 : 1.0 - independentlyReprojected);
        GIDenoiseGuide surfaceGuide = guide;
        if (!stationary)
        {
            // Stored guides describe the base shading normal. Coat direction is compared separately below.
            surfaceGuide.normal = HybridNormal(pixel);
        }
        vec4  wx = CatmullRomWeights(fraction.x), wy = CatmullRomWeights(fraction.y);
        vec4  cubic = vec4(0), low = vec4(1e30), high = vec4(-1e30);
        float cubicWeight = 0.0, currentWeight = weight;
        bool  complete = !stationary;
        for (int tap = 0; tap < (stationary ? 1 : 16); ++tap)
        {
            ivec2 offset = stationary ? ivec2(0) : ivec2(tap & 3, tap >> 2) - 1;
            bool  inner  = all(greaterThanEqual(offset, ivec2(0))) && all(lessThanEqual(offset, ivec2(1)));
            if (!inner && (offset.x == -1 || offset.x == 2) && (offset.y == -1 || offset.y == 2))
            {
                continue;
            }
            ivec2 p = base + offset;
            if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, extent)))
            {
                complete = false;
                continue;
            }
            uint                    oldIndex = uint(p.y * extent.x + p.x);
            PackedProbeHistoryGuide old      = previousGuides[oldIndex];
            if (old.identity != guide.identity
                || (stationary && old.depth != floatBitsToUint(texelFetch(receiverDepth, pixel, 0).r)))
            {
                complete = false;
                continue;
            }
            ProbeReflectionObservation sampleValue  = previousReflection[oldIndex];
            uint                       oldRoughness = bitfieldExtract(sampleValue.metadata, 16, 8);
            uint                       oldMissed    = sampleValue.metadata >> 24u;
            if (oldRoughness == 0u
                || abs(float(oldRoughness) / 255.0 - guide.roughness) > HybridReflectionRoughnessTolerance(guide.roughness)
                || (support == 0.0 && float(oldMissed + 1u) >= window))
            {
                complete = false;
                continue;
            }
            float plane = 1.0;
            if (!stationary)
            {
                vec3           oldPosition     = ReconstructGBufferPosition(vec2(p) + .5, extent, uintBitsToFloat(old.depth),
                                                                            pixelHistory.previousInverseViewProjection)
                                               + pixelHistory.previousWorldOrigin.xyz;
                vec4           normals         = unpackUnorm4x8(old.normals);
                vec3           oldGeometric    = DecodeGBufferNormal(normals.zw);
                GIDenoiseGuide previousSurface = GIDenoiseGuide(oldPosition, DecodeGBufferNormal(normals.xy), oldGeometric,
                                                                old.identity, float(oldRoughness) / 255.0);
                // Even a tiny kernel tail can outweigh a sparse current footprint. An adjacent face
                // of the same mesh is a disocclusion and cannot supply any receiver history.
                if (DenoiseHistoryRejection(surfaceGuide, previousSurface, true) != 0.0)
                {
                    complete = false;
                    continue;
                }
                plane = ProbePlaneAgreement(guide.position, guide.geometric, oldPosition, oldGeometric);
            }
            vec3  oldDirection  = DecodeGBufferNormal(unpackUnorm2x16(sampleValue.direction));
            float angular       = exp(-(1.0 - clamp(dot(direction, oldDirection), 0.0, 1.0)) / max(alpha * alpha, 1e-8));
            vec4  radiance      = vec4(unpackHalf2x16(sampleValue.radiance.x), unpackHalf2x16(sampleValue.radiance.y));
            float cw            = wx[offset.x + 1] * wy[offset.y + 1];
            cubic              += radiance * cw;
            cubicWeight        += cw;
            if (inner)
            {
                vec2  spatial  = mix(vec2(1.0) - fraction, fraction, vec2(offset));
                float area     = spatial.x * spatial.y * plane;
                float w        = area * angular * survival * exp2(unpackHalf2x16(sampleValue.metadata).x);
                sum           += w * radiance;
                weight        += w;
                low            = min(low, radiance);
                high           = max(high, radiance);
                if (w > 0.0)
                {
                    missed = max(missed, oldMissed + 1u);
                }
            }
        }
        if (complete && cubicWeight > 0.0)
        {
            // Carry observation mass with positive bilinear weights. Reconstruct incident radiance
            // separately to avoid diffusing the reflected image on every subpixel camera step.
            sum = currentWeight * value + (weight - currentWeight) * clamp(cubic / cubicWeight, low, high);
        }
    }
    ProbeReflectionObservation stored = ProbeReflectionObservation(uvec2(0), 0u, 0u);
    if (weight > 0.0)
    {
        value            = sum / weight;
        stored.radiance  = uvec2(packHalf2x16(value.rg), packHalf2x16(value.ba));
        stored.metadata  = packHalf2x16(vec2(log2(weight), 0.0)) | (uint(round(255.0 * guide.roughness)) << 16u)
                         | ((support > 0.0 ? 0u : min(missed, 255u)) << 24u);
        stored.direction = packUnorm2x16(EncodeGBufferNormal(direction));
    }
    currentReflection[index] = stored;
    return weight > 0.0;
}
