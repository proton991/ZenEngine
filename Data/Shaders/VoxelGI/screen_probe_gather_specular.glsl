#include "screen_probe.glsl"
#include "gi_common.glsl"
#include "screen_probe_specular.glsl"
layout(set = 1, binding = 7) uniform samplerCube coneEnvironmentMap;
#ifndef SCREEN_PROBE_ROUGH_ONLY
#    define GLOSSY_FILTER_READ
#endif
#define GLOSSY_UNCOVERED_WRITE
#include "glossy_reflection.glsl"
#ifdef SCREEN_PROBE_REFLECTION_HISTORY
#    include "screen_probe_reflection_history.glsl"
#endif
layout(set = 1, binding = 90, rgba16f) writeonly uniform image2D probeSpecular;
layout(set = 1, binding = 164) uniform sampler2D probeSupportTex;
#ifdef SCREEN_PROBE_TILE_LIST
layout(std430, set = 1, binding = 181) readonly buffer ScreenProbeSpecTileArgs
{
    uvec4 specTileArgs[2];
};
layout(std430, set = 1, binding = 182) readonly buffer ScreenProbeSpecTiles
{
    uint specTiles[];
};
#endif
#ifdef SCREEN_PROBE_GATHER_SOURCES
#    include "screen_probe_source_gather.glsl"
#endif

// Dedicated 8x8 (2-warp) specular gather pass with inner-ring 3x3 probe SMEM and
// 5-tap bilinear RGBA16F reflection history.
layout(local_size_x = 8, local_size_y = 8) in;

shared float sProbePosX[18];
shared float sProbePosY[18];
shared float sProbePosZ[18];
shared uint  sProbeOctNorm[18];
shared uint  sProbePixel[18];
shared uint  sProbeIdx[18];
shared uint  sProbeId[18];
shared uint  sProbeMask;
shared uint  sWantProbes;

void LoadInnerRingProbes(ivec2 probeTile)
{
    uint lane = gl_LocalInvocationIndex;
    if (lane < 18u)
    {
        uint  cellIdx = lane >> 1u;
        ivec2 cell    = probeTile + ivec2(int(cellIdx % 3u) - 1, int(cellIdx / 3u) - 1);
        if (all(greaterThanEqual(cell, ivec2(0))) && all(lessThan(cell, ivec2(screenProbe.grid.xy))))
        {
            uint        base  = uint(cell.x) + uint(cell.y) * screenProbe.grid.x;
            uint        index = (lane & 1u) == 0u ? base : screenProbe.grid.z + base / screenProbe.adaptiveTiles;
            ScreenProbe probe = probes[index];
            if (probe.position.w != 0.0
                && ((lane & 1u) == 0u || all(equal(ivec2(probe.source.yz / screenProbe.spacing), cell))))
            {
                sProbePosX[lane]    = probe.position.x;
                sProbePosY[lane]    = probe.position.y;
                sProbePosZ[lane]    = probe.position.z;
                sProbeOctNorm[lane] = packUnorm2x16(EncodeGBufferNormal(probe.normal.xyz));
                sProbePixel[lane]   = (probe.source.y & 0xffffu) | (probe.source.z << 16u);
                sProbeIdx[lane]     = index;
                sProbeId[lane]      = probe.source.w;
                atomicOr(sProbeMask, 1u << lane);
            }
        }
    }
}

uint FindOuterRingFallbackProbe(ivec2 probeTile, vec2 pixelCenter, float invSpacing, vec3 position, vec3 geometric, uint identity)
{
    uint  bestProbe  = 0xffffffffu;
    float bestWeight = 0.0;
    for (int dy = -2; dy <= 2; ++dy)
    {
        for (int dx = -2; dx <= 2; ++dx)
        {
            ivec2 cell = probeTile + ivec2(dx, dy);
            if (any(lessThan(cell, ivec2(0))) || any(greaterThanEqual(cell, ivec2(screenProbe.grid.xy))))
            {
                continue;
            }
            uint base = uint(cell.x) + uint(cell.y) * screenProbe.grid.x;
            for (uint kind = 0u; kind < 2u; ++kind)
            {
                uint        index = kind == 0u ? base : screenProbe.grid.z + base / screenProbe.adaptiveTiles;
                ScreenProbe probe = probes[index];
                if (probe.position.w == 0.0 || probe.source.w != identity)
                {
                    continue;
                }
                if (kind == 1u && any(notEqual(ivec2(probe.source.yz / screenProbe.spacing), cell)))
                {
                    continue;
                }
                vec2 ad = abs((vec2(probe.source.yz) + 0.5 - pixelCenter) * invSpacing);
                if (any(greaterThanEqual(ad, vec2(2.0))))
                {
                    continue;
                }
                vec2  axisW   = ProbeCubicWeight(ad);
                float spatial = axisW.x * axisW.y;
                if (spatial > bestWeight)
                {
                    float pw = spatial * ProbePlaneAgreement(position, geometric, probe.position.xyz, probe.normal.xyz);
                    if (pw > bestWeight)
                    {
                        bestWeight = pw;
                        bestProbe  = index;
                    }
                }
            }
        }
    }
    return bestProbe;
}

#ifndef SCREEN_PROBE_ROUGH_ONLY
vec4 EvaluateGlossyCatmullRom(GIDenoiseGuide guide,
                              float          aniso,
                              ivec2          base,
                              vec2           fraction,
                              float          planeLimit,
                              vec4           low,
                              vec4           high,
                              float          filterMass,
                              vec4           fallbackValue)
{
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
                float          cAniso;
                GIDenoiseGuide cOther = GlossyUnpackGuide(glossyCurrent[cIndex].position, glossyCurrent[cIndex].normal, cAniso);
                if (cOther.roughness >= glossy.control.z && cAniso == 0.0)
                {
                    cOther.identity = 0u;
                }
                float cGeomCos = dot(guide.geometric, cOther.geometric);
                if (cOther.identity == guide.identity && (cAniso > 0.0) == (aniso > 0.0)
                    && (cAniso > 0.0 || cOther.roughness >= glossy.control.w) && cGeomCos >= 0.7)
                {
                    vec3  cDelta = cOther.position - guide.position;
                    vec3  cMid   = guide.geometric + cOther.geometric;
                    float cLenSq = dot(cMid, cMid);
                    float cPlane = cLenSq > 1e-6 ? abs(dot(cDelta, cMid * inversesqrt(cLenSq))) : planeLimit + 1.0;
                    if (cPlane <= planeLimit)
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
            else
            {
                cubicValid = false;
            }
        }
    }
    return cubicValid && cubicWeight > .01 ? clamp(cubicValue / cubicWeight, low, high) * filterMass : fallbackValue;
}

void EvaluateGlossyWideFallback(GIDenoiseGuide guide,
                                float          aniso,
                                vec3           reflDir,
                                vec2           coordinate,
                                float          planeLimit,
                                inout vec4     glossyValue,
                                inout vec3     glossyDirect,
                                inout float    filterMass,
                                inout float    directWeight,
                                inout float    glossyWeight)
{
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
                uint index      = GlossyIndex(q);
                vec4 directMass = glossyFiltered[2u * index + 1u];
                if (directMass.a > 0.0)
                {
                    float          otherAniso;
                    GIDenoiseGuide other =
                        GlossyUnpackGuide(glossyCurrent[index].position, glossyCurrent[index].normal, otherAniso);
                    float geomCos = dot(guide.geometric, other.geometric);
                    if (other.identity == guide.identity && (otherAniso > 0.0) == (aniso > 0.0)
                        && (otherAniso > 0.0 || other.roughness >= glossy.control.w) && geomCos >= 0.7)
                    {
                        vec3  deltaPos = other.position - guide.position;
                        vec3  midGeom  = guide.geometric + other.geometric;
                        float midLenSq = dot(midGeom, midGeom);
                        float plane =
                            midLenSq > 1e-6 ? abs(dot(deltaPos, midGeom * inversesqrt(midLenSq))) : planeLimit + 1.0;
                        if (plane <= planeLimit)
                        {
                            vec2  delta      = vec2(q) - coordinate;
                            float normalCos  = max(dot(guide.normal, other.normal), 0.0);
                            float normalSq   = normalCos * normalCos;
                            vec3  sampleLobe = reflect(-DenoiseView(other.position), other.normal);
                            float lobe       = exp(-abs(guide.roughness - other.roughness) * 8.0)
                                             * exp(-(1.0 - max(dot(reflDir, sampleLobe), 0.0)) / wideLobe);
                            float w = exp(-.5 * dot(delta, delta)) * exp(-plane / max(planeLimit * 0.5, 1e-8))
                                    * max(normalSq * normalSq * lobe, 0.02);
                            if (GlossyReceiver(other, otherAniso))
                            {
                                glossyDirect += directMass.rgb * w;
                                directWeight += w;
                            }
                            float sampleMass  = directMass.a;
                            glossyValue      += glossyFiltered[2u * index] * (w * sampleMass);
                            filterMass       += w * sampleMass;
                            glossyWeight     += w;
                        }
                    }
                }
            }
        }
    }
}
#endif

void main()
{
#ifdef SCREEN_PROBE_TILE_LIST
    uint tileSlot = gl_WorkGroupID.y * 256u + gl_WorkGroupID.x;
#    ifdef SCREEN_PROBE_ROUGH_ONLY
    const uint kSpecTileBucket = 0u;
#    else
    const uint kSpecTileBucket = 1u;
#    endif
    if (tileSlot >= specTileArgs[kSpecTileBucket].w)
    {
        return;
    }
    uint  packedTile = specTiles[tileSlot];
    uvec2 tileCoord  = uvec2(packedTile & 0xffffu, packedTile >> 16u);
    ivec2 pixel      = ivec2(tileCoord * 8u + gl_LocalInvocationID.xy);
#else
    uvec2 tileCoord  = gl_WorkGroupID.xy;
    ivec2 pixel      = ivec2(gl_GlobalInvocationID.xy);
#endif
    uint lane = gl_LocalInvocationIndex;
    if (lane == 0u)
    {
        sWantProbes = 0u;
        sProbeMask  = 0u;
    }
    bool  inView         = HybridInView(pixel);
    bool  needsUncovered = false;
#ifndef SCREEN_PROBE_ROUGH_ONLY
    bool  needsEdge      = false;
#endif

    bool           hasSurface     = false;
    float          depth          = 1.0;
    uint           myOctGeom      = 0u;
    uint           currentNormals = 0u;
    uint           packedSurface  = 0u;
#ifndef SCREEN_PROBE_ROUGH_ONLY
    float          aniso          = 0.0;
    float          probeBlend     = 0.0;
    vec3           viewDir        = vec3(0);
#endif
    vec3           reflDir        = vec3(0);
    GIDenoiseGuide guide          = GIDenoiseGuide(vec3(0), vec3(0), vec3(0), 0u, 0.0);

    float total         = 0.0;
    bool  needProbeSpec = false;

    if (inView)
    {
        depth      = texelFetch(receiverDepth, pixel, 0).r;
        hasSurface = depth < 1.0;
        if (hasSurface)
        {
            uvec2 surfaceId  = texelFetch(receiverSurface, pixel, 0).rg;
            myOctGeom        = surfaceId.r;
            vec3  position   = HybridPosition(pixel);
            vec2  normalRaw  = texelFetch(receiverNormal, pixel, 0).rg;
            currentNormals   = packUnorm4x8(vec4(normalRaw, unpackUnorm2x16(myOctGeom)));
            vec3  specNormal = DecodeGBufferNormal(normalRaw);
            vec3  geometric  = DecodeGBufferNormal(unpackUnorm2x16(myOctGeom));
            vec4  surface    = texelFetch(receiverRoughness, pixel, 0);
            packedSurface    = packUnorm4x8(surface);
            float guideRough = surface.g;
#ifndef SCREEN_PROBE_ROUGH_ONLY
            if (GBufferHasCoat(surface))
            {
                specNormal = DecodeGBufferCoat(surface);
                guideRough = DecodeGBufferCoatRoughness(texelFetch(receiverAlbedo, pixel, 0).a);
            }
            aniso      = DecodeGBufferAnisotropyStrength(surface);
#endif
#ifdef SCREEN_PROBE_ROUGH_ONLY
            reflDir = reflect(-DenoiseView(position), specNormal);
            guide   = GIDenoiseGuide(position, specNormal, geometric, surfaceId.g, guideRough);
            if (surfaceId.g != 0u)
            {
                vec4 supVal   = texelFetch(probeSupportTex, pixel, 0);
                total         = (screenProbe.gatherFlags & 1u) != 0u ? supVal.a : supVal.r;
                needProbeSpec = total > 0.0;
            }
#else
            viewDir    = DenoiseView(position);
            reflDir    = reflect(-viewDir, specNormal);
            guide      = GIDenoiseGuide(position, specNormal, geometric, surfaceId.g, guideRough);
            probeBlend = aniso > 0.0 ? 0.0 : smoothstep(glossy.control.z - .05, glossy.control.z, guide.roughness);
            if (probeBlend > 0.0)
            {
                vec4 supVal   = texelFetch(probeSupportTex, pixel, 0);
                total         = (screenProbe.gatherFlags & 1u) != 0u ? supVal.a : supVal.r;
                needProbeSpec = total > 0.0;
            }
#endif
        }
    }

    if (subgroupBallot(needProbeSpec) != uvec4(0u))
    {
        if (subgroupElect())
        {
            sWantProbes = 1u;
        }
    }
    barrier();

    ivec2 probeTile = ivec2((tileCoord * 8u) / screenProbe.spacing);
    if (sWantProbes != 0u)
    {
        LoadInnerRingProbes(probeTile);
        barrier();
    }

    if (inView)
    {
        float roughness = clamp(guide.roughness, 0.04, 1.0);
        bool  receiver  = hasSurface && guide.identity != 0u;
        vec4  reflected = vec4(0);
        bool  needOuterFallback = false;
        if (needProbeSpec)
        {
            ProbeSpecularLookup specularLookup = PrepareProbeSpecularLookup(reflDir, roughness);
            float               invSpacing     = 1.0 / float(screenProbe.spacing);
            vec2                pixelCenter    = vec2(pixel) + 0.5;
            float               specTotal      = 0.0;
            uint                mask           = sProbeMask;
            while (mask != 0u)
            {
                uint tap = uint(findLSB(mask));
                mask    &= mask - 1u;
                if (sProbeId[tap] != guide.identity)
                {
                    continue;
                }
                uint packedPix = sProbePixel[tap];
                vec2 probePix  = vec2(float(packedPix & 0xffffu), float(packedPix >> 16u)) + 0.5;
                vec2 ad        = abs((probePix - pixelCenter) * invSpacing);
                if (any(greaterThanEqual(ad, vec2(1.0))))
                {
                    continue;
                }
                vec2  axisW   = ProbeCubicWeight(ad);
                float spatial = max(axisW.x * axisW.y - 0.003, 0.0);
                if (spatial <= 0.0)
                {
                    continue;
                }
                vec3  pPos   = vec3(sProbePosX[tap], sProbePosY[tap], sProbePosZ[tap]);
                uint  pOct   = sProbeOctNorm[tap];
                bool  sameN  = pOct == myOctGeom;
                float planeW;
                if (sameN)
                {
                    vec3  dPos = guide.position - pPos;
                    float minT = screenProbe.control.x * .00002;
                    float tol2 = max(minT * minT, dot(dPos, dPos) * .0016);
                    float pl   = abs(dot(dPos, guide.geometric));
                    float rat  = pl * pl / tol2;
                    planeW     = rat > 24.0 ? 0.0 : exp2(-rat);
                }
                else
                {
                    planeW = ProbePlaneAgreement(guide.position, guide.geometric, pPos,
                                                 DecodeGBufferNormal(unpackUnorm2x16(pOct)));
                }
                float weight = spatial * planeW;
                if (weight > 0.0)
                {
                    reflected += ProbeSpecular(sProbeIdx[tap], specularLookup) * weight;
                    specTotal += weight;
                }
            }
            if (specTotal > 0.0)
            {
                reflected /= specTotal;
            }
            else
            {
                needOuterFallback = true;
            }
        }

        float reflectionSupport = total;
#ifdef SCREEN_PROBE_ROUGH_ONLY
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
        if (receiver && total < 1.0 && !needOuterFallback)
        {
            CombineRoughReceiverSamples(pixel, guide, reflDir, reflectionSupport, reflected);
        }
#    endif
        if (needOuterFallback)
        {
            float invSpacing = 1.0 / float(screenProbe.spacing);
            uint  bestProbe  = FindOuterRingFallbackProbe(probeTile, vec2(pixel) + 0.5, invSpacing, guide.position,
                                                          guide.geometric, guide.identity);
            if (bestProbe != 0xffffffffu)
            {
                reflected = ProbeSpecular(bestProbe, PrepareProbeSpecularLookup(reflDir, roughness));
            }
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
            if (receiver && total < 1.0)
            {
                CombineRoughReceiverSamples(pixel, guide, reflDir, reflectionSupport, reflected);
            }
#    endif
        }
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
        bool hasProbe = receiver && reflectionSupport > 0.0;
        bool eligible = receiver;
#    else
        bool       hasProbe = receiver && total > 0.0;
        const bool eligible = false;
#    endif
        vec3 localEnv = vec3(0);
        if (gi.lighting.y != 0.0 && (hasProbe || eligible))
        {
            float lod = roughness * float(textureQueryLevels(coneEnvironmentMap) - 1);
            localEnv  = textureLod(coneEnvironmentMap, EnvironmentDirection(reflDir), lod).rgb
                      * (sceneUbo.environment.x * sceneUbo.environment.z);
        }
        if (hasProbe && gi.lighting.y != 0.0)
        {
            reflected.rgb -= reflected.a * localEnv;
        }
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
        vec3  localSky                 = eligible ? localEnv : vec3(0);
        reflected.rgb                 += reflected.a * localSky;
        float independentlyReprojected = hasProbe ? clamp(total, 0.0, 1.0) : 0.0;
        bool  accumulated =
            ResolveProbeReflection(pixel, guide, guide.normal, floatBitsToUint(depth), currentNormals, reflDir, eligible,
                                   hasProbe ? reflectionSupport : 0.0, independentlyReprojected, reflected);
        reflected.rgb -= reflected.a * localSky;
        if (accumulated)
        {
            hasProbe = true;
        }
#    endif
#    ifdef SCREEN_PROBE_GATHER_SOURCES
        if (hasProbe)
        {
            vec3 sourceSpecular = vec3(0);
            GatherProbeSourcesSpecular(pixel, guide.normal, guide.normal, DenoiseView(guide.position),
                                       unpackUnorm4x8(packedSurface), roughness, sourceSpecular);
            reflected.rgb += sourceSpecular;
        }
#    endif
        bool uncovered = !hasProbe && receiver && hybrid.rejection.y != 0.0;
        if (!hasProbe)
        {
            reflected.a = uncovered ? -1.0 : 1.0;
        }
        needsUncovered = uncovered;
        imageStore(probeSpecular, pixel, reflected);
#else
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
        if (receiver && probeBlend > 0.0 && guide.roughness >= glossy.control.z && total < 1.0 && !needOuterFallback)
        {
            CombineRoughReceiverSamples(pixel, guide, reflDir, reflectionSupport, reflected);
        }
#    endif

        bool  hasGlossy        = false;
        bool  mirror           = false;
        bool  refineMirror     = false;
        float glossyWeight     = 0.0;
        vec4  glossySample     = vec4(0);
        vec3  glossyDirectNorm = vec3(0);
        float fineIndepReproj  = 0.0;
        bool  isGlossyReceiver = hasSurface && GlossyReceiver(guide, aniso);
        if (isGlossyReceiver)
        {
            vec3  glossyDirect     = vec3(0);
            vec4  glossyValue      = vec4(0);
            float directWeight     = 0.0;
            float filterMass       = 0.0;
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
            vec4 fineMoments       = vec4(0);
            bool needMoments       = guide.roughness < kProbeSpecularMinRoughness;
#    endif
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
            for (uint tap = 0u; tap < 4u; ++tap)
            {
                ivec2          q          = clamp(base + ivec2(tap & 1u, tap >> 1u), ivec2(0), ivec2(glossy.extent.xy) - 1);
                uint           index      = GlossyIndex(q);
                float          otherAniso;
                GIDenoiseGuide other      = GlossyUnpackGuide(glossyCurrent[index].position, glossyCurrent[index].normal, otherAniso);
                vec4           directMass = glossyFiltered[2u * index + 1u];
                float          mass       = directMass.a;
                if (mass <= 0.0)
                {
                    other.identity = 0u;
                }
                vec2  bilinear = mix(vec2(1) - fraction, fraction, vec2(tap & 1u, tap >> 1u));
                float w        = bilinear.x * bilinear.y;
                vec4  value    = glossyFiltered[2u * index];
                if (roughTap)
                {
                    float surfW = GlossyRoughSurfaceWeight(guide, aniso, other, otherAniso, reflDir, planeLimit, 0.35, true);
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
                if (needMoments && w > 0.0)
                {
                    fineMoments += GlossyObservationMomentsVec(glossyCurrent[index].moments, w);
                }
#    endif
                if (w > 0.0 && GlossyReceiver(other, otherAniso))
                {
                    glossyDirect += directMass.rgb * w;
                    directWeight += w;
                }
                float sampleMass  = mirror ? 1.0 : mass;
                glossyValue      += value * (w * sampleMass);
                filterMass       += w * sampleMass;
                glossyWeight     += w;
            }
            if (mirror)
            {
                refineMirror = refineMirror || minMirrorNormCos < 0.9999 || GlossyEdgeContrast(low, high);
            }
            else if (roughTap && allSameRough && minGeomCos < 0.998 && glossyWeight > .001)
            {
                glossyValue = EvaluateGlossyCatmullRom(guide, aniso, base, fraction, planeLimit, low, high, filterMass, glossyValue);
            }
            if (glossyWeight <= .001 && roughTap)
            {
                EvaluateGlossyWideFallback(guide, aniso, reflDir, coordinate, planeLimit, glossyValue, glossyDirect, filterMass,
                                           directWeight, glossyWeight);
            }
            hasGlossy = glossyWeight > .001;
            if (hasGlossy)
            {
                glossySample     = glossyValue / max(filterMass, 1e-20);
                glossyDirectNorm = glossyDirect / max(directWeight, 1e-20);
            }
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
            if (needMoments)
            {
                float nominal           = fineMoments.z > 0.0 ? fineMoments.x * fineMoments.x / fineMoments.z : 0.0;
                float relativePrecision = nominal > 0.0 ? GlossyEffectiveSampleCount(fineMoments) / nominal : 0.0;
                // Rotating a perspective camera leaves the outgoing ray at a reprojected
                // surface point unchanged. Its observations retain their measured precision.
                fineIndepReproj         = GlossyViewDirectionsUnchanged() ? min(fineMoments.x, 1.0) * relativePrecision : 1.0;
            }
#    endif
        }

        bool useProbeSpecular = probeBlend > 0.0;
        bool deferredRoughCombine = false;
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
        if (receiver && !hasGlossy && !useProbeSpecular && aniso <= 0.0 && guide.roughness > kProbeSpecularMinRoughness)
        {
            useProbeSpecular  = true;
            vec4 supVal       = texelFetch(probeSupportTex, pixel, 0);
            total             = (screenProbe.gatherFlags & 1u) != 0u ? supVal.a : supVal.r;
            reflectionSupport = total;
            if (total > 0.0)
            {
                needOuterFallback = true;
            }
        }
        else if (needOuterFallback && receiver && probeBlend > 0.0 && guide.roughness >= glossy.control.z && total < 1.0)
        {
            deferredRoughCombine = true;
        }
#    endif
        if (needOuterFallback)
        {
            float invSpacing = 1.0 / float(screenProbe.spacing);
            uint  bestProbe  = FindOuterRingFallbackProbe(probeTile, vec2(pixel) + 0.5, invSpacing, guide.position,
                                                          guide.geometric, guide.identity);
            if (bestProbe != 0xffffffffu)
            {
                reflected = ProbeSpecular(bestProbe, PrepareProbeSpecularLookup(reflDir, roughness));
            }
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
            if (deferredRoughCombine)
            {
                CombineRoughReceiverSamples(pixel, guide, reflDir, reflectionSupport, reflected);
            }
#    endif
        }
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
        bool hasProbe = receiver && useProbeSpecular && reflectionSupport > 0.0;
        bool eligible = receiver && aniso <= 0.0 && guide.roughness >= glossy.control.w;
#    else
        bool       hasProbe = receiver && useProbeSpecular && total > 0.0;
        const bool eligible = false;
#    endif

        bool needLocalEnv = gi.lighting.y != 0.0
                         && (hasProbe || eligible
                             || (hasGlossy && aniso <= 0.0 && guide.roughness >= glossy.control.w
                                 && (glossy.extent.z & 4u) != 0u));
        vec3 localEnv = vec3(0);
        if (needLocalEnv)
        {
            float lod = roughness * float(textureQueryLevels(coneEnvironmentMap) - 1);
            localEnv  = textureLod(coneEnvironmentMap, EnvironmentDirection(reflDir), lod).rgb
                      * (sceneUbo.environment.x * sceneUbo.environment.z);
        }
        if (hasProbe && gi.lighting.y != 0.0)
        {
            reflected.rgb -= reflected.a * localEnv;
        }

        vec4  surface      = unpackUnorm4x8(packedSurface);
        float sourceWeight = float(hasProbe);
        vec3  direct       = vec3(0);
        if (hasGlossy)
        {
            if (aniso > 0.0)
            {
                glossySample.a = 0.0;
            }
            else if (guide.roughness >= glossy.control.w)
            {
#    ifdef SCREEN_PROBE_GATHER_SOURCES
                if ((glossy.extent.z & 4u) != 0u && gi.lighting.y != 0.0)
                {
                    float metallic    = GlossyMetallic(surface);
                    vec3  srcSpec     = UnoccludedProbeSourceSpecular(guide.normal, viewDir, metallic, roughness);
                    glossySample.rgb -= glossySample.a * min(localEnv, srcSpec);
                }
#    endif
            }
            float fineWeight = hasProbe ? 1.0 - probeBlend : 1.0;
            reflected        = hasProbe ? mix(glossySample, reflected, probeBlend) : glossySample;
            direct           = fineWeight * glossyDirectNorm;
            float fineSource = float((aniso > 0.0 || guide.roughness >= glossy.control.w) && (glossy.extent.z & 4u) != 0u);
            sourceWeight     = mix(sourceWeight, fineSource, fineWeight);
        }

        vec3 baseNormal = hasSurface
                            ? (GBufferHasCoat(surface) ? DecodeGBufferNormal(unpackUnorm4x8(currentNormals).xy) : guide.normal)
                            : vec3(0.0);
#    ifdef SCREEN_PROBE_REFLECTION_HISTORY
        vec3  localSky                 = eligible ? localEnv : vec3(0);
        reflected.rgb                 += reflected.a * localSky;
        float independentlyReprojected = guide.roughness < kProbeSpecularMinRoughness
                                           ? fineIndepReproj
                                           : (hasProbe ? probeBlend * clamp(total, 0.0, 1.0) : 0.0);
        bool  accumulated =
            ResolveProbeReflection(pixel, guide, baseNormal, floatBitsToUint(depth), currentNormals, reflDir, eligible,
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
        bool needSourceSpecular = (receiver && useProbeSpecular)
                               || (hasGlossy && (aniso > 0.0 || guide.roughness >= glossy.control.w)
                                   && (glossy.extent.z & 4u) != 0u);
        if (hasSurface && needSourceSpecular && sourceWeight > 0.0)
        {
            vec3 sourceSpecular = vec3(0);
            GatherProbeSourcesSpecular(pixel, baseNormal, guide.normal, viewDir, surface, roughness, sourceSpecular);
            reflected.rgb += sourceWeight * sourceSpecular;
        }
#    endif
        bool uncovered   = !hasProbe && !hasGlossy && guide.identity != 0u && hybrid.rejection.y != 0.0;
        bool edgeResolve = mirror && (refineMirror || !hasGlossy) && isGlossyReceiver;
        if (!hasProbe && !hasGlossy)
        {
            reflected.a = uncovered ? -1.0 : 1.0;
        }
        if (edgeResolve)
        {
            reflected.a = kGlossyEdgeResolve;
        }
        if (glossy.projection.w > 0.5)
        {
            needsUncovered = uncovered || edgeResolve;
        }
        else
        {
            needsUncovered = uncovered && !edgeResolve;
            needsEdge      = edgeResolve;
        }
        imageStore(probeSpecular, pixel, reflected);
#endif
    }

    if (glossy.projection.z > 0.5)
    {
        uvec4 uncoveredBallot = subgroupBallot(needsUncovered);
        uint  uncoveredCount  = subgroupBallotBitCount(uncoveredBallot);
        if (uncoveredCount > 0u)
        {
            uint uncoveredBase = 0u;
            if (subgroupElect())
            {
                uncoveredBase = atomicAdd(glossyUncoveredArgs.w, uncoveredCount);
                uint newTotal = uncoveredBase + uncoveredCount;
                if (glossy.projection.w > 0.5)
                {
                    atomicMax(glossyUncoveredArgs.x, (newTotal + 31u) >> 5u);
                }
                else
                {
                    atomicMax(glossyUncoveredArgs.x, min(newTotal, 256u));
                    atomicMax(glossyUncoveredArgs.y, (newTotal + 255u) >> 8u);
                }
            }
            uncoveredBase = subgroupBroadcastFirst(uncoveredBase);
            if (needsUncovered)
            {
                uint slot                   = uncoveredBase + subgroupBallotExclusiveBitCount(uncoveredBallot);
                glossyUncoveredPixels[slot] = uint(pixel.x) | (uint(pixel.y) << 16u);
            }
        }
#ifndef SCREEN_PROBE_ROUGH_ONLY
        uvec4 edgeBallot = subgroupBallot(needsEdge);
        uint  edgeCount  = subgroupBallotBitCount(edgeBallot);
        if (edgeCount > 0u)
        {
            uint edgeBase = 0u;
            if (subgroupElect())
            {
                edgeBase      = atomicAdd(glossyEdgeArgs.w, edgeCount);
                uint newTotal = edgeBase + edgeCount;
                uint splitCount = min(newTotal, glossy.extent.w);
                atomicMax(glossyEdgeArgs.x, (splitCount + 63u) >> 6u);
                if (newTotal > splitCount)
                {
                    // Direct edge workgroups cover the remaining list, using 32 lanes per group.
                    uint groups = (newTotal - splitCount + 31u) >> 5u;
                    atomicMax(glossyDirectEdgeArgs.x, min(groups, 256u));
                    atomicMax(glossyDirectEdgeArgs.y, (groups + 255u) >> 8u);
                }
            }
            edgeBase = subgroupBroadcastFirst(edgeBase);
            if (needsEdge)
            {
                uint slot              = edgeBase + subgroupBallotExclusiveBitCount(edgeBallot);
                glossyEdgePixels[slot] = uint(pixel.x) | (uint(pixel.y) << 16u);
            }
        }
#endif
    }
}
