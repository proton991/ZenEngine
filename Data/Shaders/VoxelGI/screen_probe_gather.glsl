#include "screen_probe.glsl"
#include "gi_common.glsl"
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
#    include "screen_probe_specular.glsl"
layout(set = 1, binding = 7) uniform samplerCube coneEnvironmentMap;
#    define GLOSSY_FILTER_READ
#    include "glossy_reflection.glsl"
#endif
#ifdef SCREEN_PROBE_REFLECTION_HISTORY
#    include "screen_probe_reflection_history.glsl"
#endif
layout(std430, set = 1, binding = 87) readonly buffer FilteredScreenProbeLighting
{
    vec4 filteredProbeLighting[];
};
layout(set = 1, binding = 88, rgba16f) writeonly uniform image2D probeSky;
layout(set = 1, binding = 89, rgba16f) writeonly uniform image2D probeBounce;
layout(set = 1, binding = 90, rgba16f) writeonly uniform image2D probeSpecular;
#ifdef SCREEN_PROBE_GATHER_SOURCES
#    include "screen_probe_source_gather.glsl"
#endif
layout(local_size_x = ZEN_SCREEN_PROBE_SPACING, local_size_y = ZEN_SCREEN_PROBE_SPACING) in;
#include "screen_probe_footprint.glsl"
shared ScreenProbe gatherProbes[kProbeFootprints];
shared vec2        gatherPositions[kProbeFootprints];
shared uint        gatherIndices[kProbeFootprints];
shared uint        gatherMask[kProbeMaskWords];
void               ProbeLoadGatherFootprints()
{
    uint lane = gl_LocalInvocationIndex;
    if (lane < kProbeMaskWords)
    {
        gatherMask[lane] = 0u;
    }
    barrier();
    for (uint tap = lane; tap < kProbeFootprints; tap += gl_WorkGroupSize.x * gl_WorkGroupSize.y)
    {
        uint        index;
        ScreenProbe probe;
        vec2        pixel;
        if (ProbeTileFootprint(tap, index, probe, pixel))
        {
            gatherProbes[tap]    = probe;
            gatherPositions[tap] = pixel;
            gatherIndices[tap]   = index;
            atomicOr(gatherMask[tap / 32u], 1u << (tap % 32u));
        }
    }
    barrier();
}
void main()
{
    ProbeLoadGatherFootprints();
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (HybridInView(pixel))
    {
        vec3   sky = vec3(0), bounce = vec3(0);
        vec4   reflected = vec4(0);
        float  total = 0.0, age = 0.0;
        bool   receiver = false;
        vec2   first = vec2(0), lower = vec2(1e20), upper = vec2(-1e20);
        vec3   second     = vec3(0);
        vec2   lumaSecond = vec2(0), measuredNoise = vec2(0);
        mat2x3 skyMoment = mat2x3(0), bounceMoment = mat2x3(0);
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
        // Below the blend band the glossy reflection replaces the probe estimate entirely.
        // Resolve it first, so those pixels skip the probe GGX reads of every tap.
        GIDenoiseGuide guide        = GlossyGuide(pixel);
        float          aniso        = DecodeGBufferAnisotropyStrength(texelFetch(receiverRoughness, pixel, 0));
        vec3           glossyDirect = vec3(0);
        vec4           glossyValue  = vec4(0);
        float          glossyWeight = 0.0;
        float          directWeight = 0.0;
        float          filterMass   = 0.0;
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
        vec4 fineMoments = vec4(0);
        float atlasSupport = aniso > 0.0 ? 0.0 : smoothstep(kProbeSpecularMinRoughness, glossy.control.z, guide.roughness);
#    endif
        bool           mirror       = false;
        bool           refineMirror = false;
        if (GlossyReceiver(guide, aniso))
        {
            vec2  coordinate       = GlossyCoordinate(vec2(pixel));
            ivec2 base             = ivec2(floor(coordinate));
            vec2  fraction         = fract(coordinate);
            vec4  low              = vec4(1e20);
            vec4  high             = vec4(-1e20);
            mirror                 = GlossyDeterministicMirror(guide, aniso);
            bool  roughTap         = aniso > 0.0 || guide.roughness >= glossy.control.w;
            bool  allSameRough     = true;
            float minGeomCos       = 1.0;
            float minMirrorNormCos = 1.0;
            float planeLimit       = DenoisePlaneLimit(guide.position);
            vec3  centerLobe       = reflect(-DenoiseView(guide.position), guide.normal);
            for (uint tap = 0u; tap < 4u; ++tap)
            {
                ivec2          q          = clamp(base + ivec2(tap & 1u, tap >> 1u), ivec2(0), ivec2(glossy.extent.xy) - 1);
                uint           index      = GlossyIndex(q);
                GlossyHistory  history    = glossyCurrent[index];
                GIDenoiseGuide other      = GlossyHistoryGuide(history, true);
                float          otherAniso = GlossyHistoryAnisotropy(history);
                float          mass       = glossyFiltered[2u * index + 1u].a;
                if (mass <= 0.0)
                {
                    other.identity = 0u;
                }
                vec2           bilinear   = mix(vec2(1) - fraction, fraction, vec2(tap & 1u, tap >> 1u));
                float          w          = bilinear.x * bilinear.y;
                vec4           value      = glossyFiltered[2u * index];
                if (roughTap)
                {
                    float surfW = GlossyRoughSurfaceWeight(guide, aniso, other, otherAniso, centerLobe, planeLimit, 0.35, true);
                    if (surfW > 0.0)
                    {
                        minGeomCos = min(minGeomCos, dot(guide.geometric, other.geometric));
                        low        = min(low, value);
                        high       = max(high, value);
                        w         *= surfW;
                    }
                    else
                    {
                        allSameRough = false;
                        w            = 0.0;
                    }
                }
                else
                {
                    w *= DenoiseSurfaceWeight(guide, other) * DenoiseLobeWeight(guide, other)
                       * float(otherAniso <= 0.0 && other.roughness < glossy.control.w);
                }
                if (mirror)
                {
                    if (other.identity == guide.identity && otherAniso <= 0.0 && other.roughness < glossy.control.w)
                    {
                        minMirrorNormCos = min(minMirrorNormCos, dot(guide.normal, other.normal));
                        low              = min(low, value);
                        high             = max(high, value);
                    }
                    else
                    {
                        refineMirror = true;
                    }
                }


#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
                fineMoments += GlossyObservationMoments(history, w);
#    endif
                if (GlossyReceiver(other, otherAniso))
                {
                    glossyDirect += glossyFiltered[2u * index + 1u].rgb * w;
                    directWeight += w;
                }
                float sampleMass  = mirror ? 1.0 : mass;
                glossyValue      += value * (w * sampleMass);
                filterMass       += w * sampleMass;
                glossyWeight += w;
            }
            if (mirror)
            {
                // A coarse receiver grid cannot place an edge between reflected surfaces or follow a curved mirror.
                // Resolve high-contrast or curved mirror footprints deterministically at the pixel in the uncovered pass.
                refineMirror = refineMirror || minMirrorNormCos < 0.9999 || GlossyEdgeContrast(low, high);
            }
            else if (roughTap && allSameRough && minGeomCos < 0.998 && glossyWeight > .001)
            {
                // Curved glossy receivers suffer C0 bilinear creases on a coarse lattice; use a clamped
                // 12-tap Catmull-Rom reconstruction when the surrounding ring lies on the same surface.
                vec4  wx          = CatmullRomWeights(fraction.x);
                vec4  wy          = CatmullRomWeights(fraction.y);
                vec4  cubicValue  = vec4(0);
                float cubicWeight = 0.0;
                bool  cubicValid  = true;
                for (int cy = -1; cy <= 2 && cubicValid; ++cy)
                {
                    for (int cx = -1; cx <= 2 && cubicValid; ++cx)
                    {
                        if ((cx == -1 || cx == 2) && (cy == -1 || cy == 2))
                        {
                            continue;
                        }
                        ivec2 cq = base + ivec2(cx, cy);
                        if (GlossyInView(cq))
                        {
                            uint           cIndex = GlossyIndex(cq);
                            GlossyHistory  cHist  = glossyCurrent[cIndex];
                            GIDenoiseGuide cOther = GlossyHistoryGuide(cHist);
                            float          cAniso = GlossyHistoryAnisotropy(cHist);
                            vec3           cDelta = cOther.position - guide.position;
                            vec3           cMid   = guide.geometric + cOther.geometric;
                            float          cLenSq = dot(cMid, cMid);
                            float cPlane = cLenSq > 1e-6 ? abs(dot(cDelta, cMid * inversesqrt(cLenSq))) : planeLimit + 1.0;
                            if (cOther.identity == guide.identity && (cAniso > 0.0) == (aniso > 0.0)
                                && (cAniso > 0.0 || cOther.roughness >= glossy.control.w)
                                && dot(guide.geometric, cOther.geometric) >= 0.7 && cPlane <= planeLimit)
                            {
                                float cw     = wx[cx + 1] * wy[cy + 1];
                                cubicValue  += glossyFiltered[2u * cIndex] * cw;
                                cubicWeight += cw;
                            }
                            else
                            {
                                cubicValid = false;
                            }
                        }
                        else
                        {
                            cubicValid = false;
                        }
                    }
                }
                if (cubicValid && cubicWeight > .01)
                {
                    glossyValue = clamp(cubicValue / cubicWeight, low, high) * filterMass;
                }
            }
            if (glossyWeight <= .001 && roughTap)
            {
                // On normal-mapped or roughness-textured surfaces, a tight shading-normal cutoff rejects
                // valid taps on the exact same geometric surface. Reconstruct from coplanar rough taps on
                // the 3x3 glossy lattice (preferring matching shading normal/lobe) so only true thin
                // geometric slivers without a coplanar glossy sample fall through to GlossyUncovered.
                ivec2 nearest  = ivec2(round(coordinate));
                float effRough = GlossyEffectiveRoughness(guide.roughness, aniso);
                float wideLobe = max(4.0 * effRough * effRough, 0.04);
                for (int dy = -1; dy <= 1; ++dy)
                {
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        ivec2 q = nearest + ivec2(dx, dy);
                        if (GlossyInView(q))
                        {
                            uint           index      = GlossyIndex(q);
                            GlossyHistory  hist       = glossyCurrent[index];
                            GIDenoiseGuide other      = GlossyHistoryGuide(hist, true);
                            float          otherAniso = GlossyHistoryAnisotropy(hist);
                            vec3           deltaPos   = other.position - guide.position;
                            vec3           midGeom    = guide.geometric + other.geometric;
                            float          midLenSq   = dot(midGeom, midGeom);
                            float          plane =
                                midLenSq > 1e-6 ? abs(dot(deltaPos, midGeom * inversesqrt(midLenSq))) : planeLimit + 1.0;
                            if (glossyFiltered[2u * index + 1u].a > 0.0 && other.identity == guide.identity
                                && (otherAniso > 0.0) == (aniso > 0.0)
                                && (otherAniso > 0.0 || other.roughness >= glossy.control.w)
                                && dot(guide.geometric, other.geometric) >= 0.7 && plane <= planeLimit)
                            {
                                vec2  delta       = vec2(q) - coordinate;
                                float normalCos   = max(dot(guide.normal, other.normal), 0.0);
                                float normalSq    = normalCos * normalCos;
                                vec3  sampleLobe  = reflect(-DenoiseView(other.position), other.normal);
                                float lobe        = exp(-abs(guide.roughness - other.roughness) * 8.0)
                                                  * exp(-(1.0 - max(dot(centerLobe, sampleLobe), 0.0)) / wideLobe);
                                float w           = exp(-.5 * dot(delta, delta)) * exp(-plane / max(planeLimit * 0.5, 1e-8))
                                                  * max(normalSq * normalSq * lobe, 0.02);
                                if (GlossyReceiver(other, otherAniso))
                                {
                                    glossyDirect += glossyFiltered[2u * index + 1u].rgb * w;
                                    directWeight += w;
                                }
                                float sampleMass  = glossyFiltered[2u * index + 1u].a;
                                glossyValue      += glossyFiltered[2u * index] * (w * sampleMass);
                                filterMass       += w * sampleMass;
                                glossyWeight     += w;
                            }
                        }
                    }
                }
            }
        }
        float probeBlend       = aniso > 0.0 ? 0.0 : smoothstep(glossy.control.z - .05, glossy.control.z, guide.roughness);
        bool  useProbeSpecular = probeBlend > 0.0;
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
        useProbeSpecular = useProbeSpecular || (glossyWeight <= .001 && atlasSupport > 0.0);
#    endif
        vec3  reflectionDirection = vec3(0);
        float roughness           = 1.0;
#endif
        if (texelFetch(receiverDepth, pixel, 0).r < 1.0)
        {
            vec3 position = HybridPosition(pixel), normal = HybridNormal(pixel), geometric = HybridGeometricNormal(pixel);
            uint identity = texelFetch(receiverSurface, pixel, 0).g;
            receiver      = identity != 0u;
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
            vec3 viewDirection =
                normalize(sceneUbo.viewPosition.w < .5 ? sceneUbo.lightInfo.yzw : sceneUbo.viewPosition.xyz - position);
            reflectionDirection = reflect(-viewDirection, guide.normal);
            roughness           = clamp(guide.roughness, 0.04, 1.0);
#endif
            // A reprojected adaptive anchor may lie outside its owning tile.
            // Three surrounding rings contain all anchors whose cubic reaches this pixel.
            for (uint word = 0u; word < kProbeMaskWords; ++word)
            {
                uint mask = gatherMask[word];
                while (mask != 0u)
                {
                    uint tap           = word * 32u + uint(findLSB(mask));
                    mask              &= mask - 1u;
                    ScreenProbe probe  = gatherProbes[tap];
                    if (probe.source.w != identity)
                    {
                        continue;
                    }
                    uint chosen       = gatherIndices[tap];
                    vec2 displacement = gatherPositions[tap] - (vec2(pixel) + .5);
                    vec2 delta        = displacement / float(screenProbe.spacing);
                    // The workgroup preloads footprints for the whole tile. This receiver can
                    // reject the outer taps before evaluating their geometric compatibility.
                    if (any(greaterThanEqual(abs(delta), vec2(2.0))))
                    {
                        continue;
                    }
                    vec2  axisWeight = ProbeCubicWeight(abs(delta));
                    float spatial    = axisWeight.x * axisWeight.y;
                    float weight     = spatial * ProbePlaneAgreement(position, geometric, probe.position.xyz, probe.normal.xyz);
                    if (weight <= 0.0)
                    {
                        continue;
                    }
                    float normalOffset = dot(probe.normal.xyz, normal) - 1.0;
                    vec3  irradiance[2];
                    for (uint signal = 0u; signal < 2u; ++signal)
                    {
                        uint address       = chosen * ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS + signal * 4u;
                        irradiance[signal] = filteredProbeLighting[address + 3u].rgb;
                        for (uint channel = 0u; channel < 3u; ++channel)
                        {
                            vec4 response                = filteredProbeLighting[address + channel];
                            irradiance[signal][channel] += max(dot(response.xyz, normal), 0.0) + response.w * normalOffset;
                        }
                    }
                    first          += weight * delta;
                    second         += weight * vec3(delta.x * delta.x, delta.x * delta.y, delta.y * delta.y);
                    lower           = min(lower, delta);
                    upper           = max(upper, delta);
                    vec3 skyTap     = weight * max(irradiance[0], vec3(0));
                    vec3 bounceTap  = weight * max(irradiance[1], vec3(0));
                    sky            += skyTap;
                    bounce         += bounceTap;
                    skyMoment      += mat2x3(delta.x * skyTap, delta.y * skyTap);
                    bounceMoment   += mat2x3(delta.x * bounceTap, delta.y * bounceTap);
                    total          += weight;
                    vec2 luma =
                        vec2(HybridLuminance(max(irradiance[0], vec3(0))), HybridLuminance(max(irradiance[1], vec3(0))));
                    vec3 statistics  = filteredProbeLighting[ProbeGatherStatisticsAddress(chosen)].xyz;
                    lumaSecond      += weight * luma * luma;
                    measuredNoise   += weight * statistics.xy;
                    age             += weight * statistics.z;
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
                    // At a crease the only probe on the receiver's plane can be in the outer
                    // ring. Integrate rough reflections over the same surface footprint as diffuse.
                    if (useProbeSpecular)
                    {
                        reflected += ProbeSpecular(chosen, reflectionDirection, roughness) * weight;
                    }
#endif
                }
            }
        }
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
        bool hasProbe = useProbeSpecular && total > 0.0;
        if (hasProbe)
        {
            reflected /= total;
        }
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
        float reflectionSupport = total;
        if (receiver && useProbeSpecular && guide.roughness >= glossy.control.z && total < 1.0)
        {
            CombineRoughReceiverSamples(pixel, guide, reflectionDirection, reflectionSupport, reflected);
        }
        hasProbe = receiver && useProbeSpecular && reflectionSupport > 0.0;
#    endif
        // Keep the signed difference from the environment the material adds back.
        // Both terms use the same temporally reconstructed escape fraction.
        if (hasProbe && gi.lighting.y != 0.0)
        {
            float lod = roughness * float(textureQueryLevels(coneEnvironmentMap) - 1);
            vec3 environment = textureLod(coneEnvironmentMap, EnvironmentDirection(reflectionDirection), lod).rgb;
            reflected.rgb -= reflected.a * environment * (sceneUbo.environment.x * sceneUbo.environment.z);
        }
#endif
        sky    /= max(total, 1e-20);
        bounce /= max(total, 1e-20);
        if (total > 0.0)
        {
            // The normalized tent reproduces a constant. At an irregular set of
            // anchors its centroid can miss the receiver, even on one flat surface.
            // Fit the spatial slope and evaluate it at the receiver's own position.
            vec2 center     = first / total;
            vec3 covariance = second / total - vec3(center.x * center.x, center.x * center.y, center.y * center.y);
            // Area of a one-pixel box supplies its position variance along each axis.
            float pixelVariance = 1.0 / (12.0 * float(screenProbe.spacing * screenProbe.spacing));
            covariance.xz       = max(covariance.xz, vec2(0));
            float spread        = length(vec2(covariance.x - covariance.z, 2.0 * covariance.y));
            vec2  eigen         = max(.5 * (covariance.x + covariance.z + vec2(spread, -spread)), vec2(0));
            // Remove null-space components along a line or at a lone anchor.
            // A slope in that direction cannot be observed from these samples.
            vec2 inverse = eigen / (eigen * eigen + pixelVariance * pixelVariance);
            mat2 inverseCovariance =
                mat2(inverse.y)
                + ((inverse.x - inverse.y) / max(spread, 1e-12)) * (mat2(covariance.xy, covariance.yz) - mat2(eigen.y));
            vec2 slope = inverseCovariance * center;
            // The corrected tap weight is w * (1 - dot(slope, delta - center)).
            // Keep every supported weight nonnegative, including one-sided footprints.
            vec2 furthest  = mix(lower, upper, greaterThanEqual(slope, vec2(0)));
            slope         /= max(1.0, dot(slope, furthest - center));
            // A moving footprint also sees noise and shadow boundaries. Estimate
            // a spatial gradient only to the extent that the local linear fit
            // explains measured radiance variation above the probes' uncertainty.
            vec2 mean            = vec2(HybridLuminance(sky), HybridLuminance(bounce));
            vec2 spatialVariance = max(lumaSecond / total - mean * mean, vec2(0));
            vec2 skyCov          = vec2(HybridLuminance(skyMoment[0]), HybridLuminance(skyMoment[1])) / total - mean.x * center;
            vec2 bounceCov = vec2(HybridLuminance(bounceMoment[0]), HybridLuminance(bounceMoment[1])) / total - mean.y * center;
            vec2 explained = vec2(dot(skyCov, inverseCovariance * skyCov), dot(bounceCov, inverseCovariance * bounceCov));
            vec2 confidence = clamp((explained - measuredNoise / total) / max(spatialVariance, vec2(1e-20)), vec2(0), vec2(1));
            float shift     = dot(center, slope);
            sky             = max(sky + confidence.x * (sky * shift - (skyMoment * slope) / total), vec3(0));
            bounce          = max(bounce + confidence.y * (bounce * shift - (bounceMoment * slope) / total), vec3(0));
        }

#ifdef SCREEN_PROBE_GATHER_SOURCES
        vec3 sourceSky      = vec3(0);
        vec3 sourceSpecular = vec3(0);
        bool needSourceSky  = (screenProbe.gatherFlags & 1u) == 0u;
#    ifdef SCREEN_PROBE_DIFFUSE_ONLY
        if (needSourceSky)
        {
            GatherProbeSources(pixel, sourceSky, sourceSpecular);
            sky += sourceSky;
        }
#    else
        bool needSourceSpecular = (receiver && useProbeSpecular)
                               || (glossyWeight > .001 && (aniso > 0.0 || guide.roughness >= glossy.control.w)
                                   && (glossy.extent.z & 4u) != 0u);
        if (needSourceSky || needSourceSpecular)
        {
            GatherProbeSources(pixel, sourceSky, sourceSpecular);
            if (needSourceSky)
            {
                sky += sourceSky;
            }
        }
#    endif
#endif
        // The pixel filter needs the unnormalized footprint mass. Bounce retains the shared probe age.
        float skyMetadata = (screenProbe.gatherFlags & 1u) != 0u ? min(total, 1.0) : age / max(total, 1e-20);
        imageStore(probeSky, pixel, vec4(sky, skyMetadata));
        // Negative age marks a visible receiver with no compatible geometric support.
        float bounceAge = receiver && total == 0.0 ? -1.0 : age / max(total, 1e-20);
        imageStore(probeBounce, pixel, vec4(bounce * gi.volume.w, bounceAge));
#ifdef SCREEN_PROBE_DIFFUSE_ONLY
        imageStore(probeSpecular, pixel, vec4(0, 0, 0, 1));
#else
        bool hasGlossy = glossyWeight > .001;
        float sourceWeight = float(hasProbe);
        vec3 direct = vec3(0);
        if (hasGlossy)
        {
            vec4 glossySample = glossyValue / max(filterMass, 1e-20);
            if (aniso > 0.0)
            {
                // Anisotropic glossy history integrates residual sky + scene directly without isotropic
                // prefiltered subtraction. Add analytic anisotropic compact sources and zero .a so
                // forward shading uses hybridReflectedRadiance directly without adding isotropic IBL.
                glossySample.a = 0.0;
            }
            else if (guide.roughness >= glossy.control.w)
            {
                // GlossyFilter already subtracted each coarse texel's own residual sky expectation.
                // Reconstruct per-pixel analytic environment sources relative to the full environment
                // added by deferred lighting (a * fullEnv(p) + glossySample.rgb).
#    ifdef SCREEN_PROBE_GATHER_SOURCES
                if ((glossy.extent.z & 4u) != 0u)
                {
                    vec3  view       = DenoiseView(guide.position);
                    float metallic   = GlossyMetallic(texelFetch(receiverRoughness, pixel, 0));
                    vec3  subtracted = vec3(0.0);
                    if (gi.lighting.y != 0.0)
                    {
                        float lod     = roughness * float(textureQueryLevels(coneEnvironmentMap) - 1);
                        vec3  fullEnv = textureLod(coneEnvironmentMap, EnvironmentDirection(reflectionDirection), lod).rgb
                                      * (sceneUbo.environment.x * sceneUbo.environment.z);
                        vec3  srcSpec = UnoccludedProbeSourceSpecular(guide.normal, view, metallic, roughness);
                        // Exact counterpart of max(fullEnv - srcSpec, 0) subtracted in GlossyFilter.
                        subtracted = min(fullEnv, srcSpec);
                    }
                    glossySample.rgb -= glossySample.a * subtracted;
                }
#    endif
            }

            float fineWeight = hasProbe ? 1.0 - probeBlend : 1.0;
            reflected        = hasProbe ? mix(glossySample, reflected, probeBlend) : glossySample;
            direct           = (fineWeight / max(directWeight, 1e-20)) * glossyDirect;
            float fineSource = float((aniso > 0.0 || guide.roughness >= glossy.control.w) && (glossy.extent.z & 4u) != 0u);
            sourceWeight     = mix(sourceWeight, fineSource, fineWeight);
        }
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
        // Accumulate measured incident light, independently of the deterministic compact-source term.
        // The signed environment residual belongs to the current receiver's normal and view.
        bool eligible = receiver && aniso <= 0.0 && guide.roughness >= glossy.control.w;
        vec3 localSky = vec3(0);
        if (eligible && gi.lighting.y != 0.0)
        {
            localSky = textureLod(coneEnvironmentMap, EnvironmentDirection(reflectionDirection),
                                  roughness * float(textureQueryLevels(coneEnvironmentMap) - 1))
                           .rgb
                     * (sceneUbo.environment.x * sceneUbo.environment.z);
        }
        reflected.rgb                  += reflected.a * localSky;
        float independentlyReprojected  = hasProbe ? probeBlend * clamp(total, 0.0, 1.0) : 0.0;
        // The fine glossy pass already reprojects its sharp lobes using reflected hit distance.
        if (guide.roughness < kProbeSpecularMinRoughness)
        {
            // A full, low-variance fine-grid footprint already holds the temporal mean.
            // In a stationary view, pool only the precision missing from that estimate.
            float nominal = fineMoments.z > 0.0 ? fineMoments.x * fineMoments.x / fineMoments.z : 0.0;
            float relativePrecision = nominal > 0.0 ? GlossyEffectiveSampleCount(fineMoments) / nominal : 0.0;
            independentlyReprojected = hybrid.resolution.w != 0u ? min(fineMoments.x, 1.0) * relativePrecision : 1.0;
        }
        bool accumulated =
            ResolveProbeReflection(pixel, guide, reflectionDirection, eligible,
                                   max(hasProbe ? reflectionSupport : 0.0, glossyWeight), independentlyReprojected, reflected);
        reflected.rgb -= reflected.a * localSky;
        if (accumulated && !hasGlossy)
        {
            hasProbe     = true;
            sourceWeight = 1.0;
        }
#    endif
        reflected.rgb += direct;
#    ifdef SCREEN_PROBE_GATHER_SOURCES
        reflected.rgb += sourceWeight * sourceSpecular;
#    endif
        // A thin receiver can fall between both sampling grids, and high-contrast, thin, or curved mirror
        // footprints need per-pixel coverage tracing.
        bool uncovered   = !hasProbe && !hasGlossy && guide.identity != 0u && hybrid.rejection.y != 0.0;
        bool edgeResolve = mirror && (refineMirror || !hasGlossy) && GlossyReceiver(guide, aniso);
        if (!hasProbe && !hasGlossy)
        {
            reflected.a = uncovered ? -1.0 : 1.0;
        }
        if (edgeResolve)
        {
            reflected.a = kGlossyEdgeResolve;
        }
        imageStore(probeSpecular, pixel, reflected);
#endif
    }
}
