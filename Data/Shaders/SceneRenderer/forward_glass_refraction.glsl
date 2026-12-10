#ifndef ZEN_FORWARD_GLASS_REFRACTION
#define ZEN_FORWARD_GLASS_REFRACTION

#include "../VoxelGI/ray_optical_interface.glsl"
#define GI_CACHE_PORTABLE_LOOKUP
#define cacheWideKeys (forwardCacheKeys64 != 0u)
#include "../VoxelGI/world_cache.glsl"

float ForwardGlassFresnel(float cosI, float etaI, float etaT)
{
    float sinI2 = max(1.0 - cosI * cosI, 0.0);
    float eta   = etaI / max(etaT, 1e-6);
    float sinT2 = eta * eta * sinI2;
    float F     = 1.0;
    if (sinT2 < 1.0)
    {
        float cosT = sqrt(max(1.0 - sinT2, 0.0));
        float rs   = (etaI * cosI - etaT * cosT) / max(etaI * cosI + etaT * cosT, 1e-6);
        float rp   = (etaT * cosI - etaI * cosT) / max(etaT * cosI + etaI * cosT, 1e-6);
        F          = clamp(0.5 * (rs * rs + rp * rp), 0.0, 1.0);
    }
    return F;
}

vec3 ForwardGlassSky(vec3 direction, float roughness)
{
    float scale   = sceneUbo.environment.x * sceneUbo.environment.z;
    vec3  sharp   = textureLod(envSourceMap, EnvironmentSourceDirection(direction), 0.0).rgb;
    float maxMip  = float(textureQueryLevels(envPrefilteredMap) - 1);
    vec3  blurred = textureLod(envPrefilteredMap, EnvironmentDirection(direction), roughness * maxMip).rgb;
    return max(mix(sharp, blurred, smoothstep(0.02, 0.08, roughness)) * scale, vec3(0.0));
}

bool ForwardGlassTryOpaqueBuffer(HardwareRayHit hit,
                                 vec3           rayDir,
                                 float          coneRoughness,
                                 bool           allowOpaqueBuffer,
                                 out vec3       color,
                                 out bool       screenMatched,
                                 out ivec2      screenPixel,
                                 out uvec2      screenVis)
{
    color         = vec3(0.0);
    screenMatched = false;
    screenPixel   = ivec2(0);
    screenVis     = uvec2(0);
    bool used     = false;
#ifdef HYBRID_GI
    vec3 camV = uProjMatrix[3][3] > 0.5 ? normalize(transpose(mat3(uViewMatrix))[2])
                                        : SafeNormalize(sceneUbo.viewPosition.xyz - hit.ray.position, hit.ray.normal);
    vec4 clip = uProjViewMatrix * vec4(hit.ray.position, 1.0);
    if (clip.w > 0.0)
    {
        vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
        if (all(greaterThan(uv, vec2(0.001))) && all(lessThan(uv, vec2(0.999))))
        {
            ivec2 dim        = textureSize(hybridDepth, 0);
            ivec2 pixel      = clamp(ivec2(uv * vec2(dim)), ivec2(0), dim - ivec2(1));
            float bufDepth   = texelFetch(hybridDepth, pixel, 0).r;
            uvec2 bufSurface = texelFetch(hybridSurface, pixel, 0).rg;
            if (bufDepth < 1.0 && bufSurface.y / 2u == hit.ray.triangle.y + 1u)
            {
                vec3  bufNormal = DecodeGBufferNormal(unpackUnorm2x16(bufSurface.x));
                float hitViewZ  = (uViewMatrix * vec4(hit.ray.position, 1.0)).z;
                float bufViewZ =
                    (uProjMatrix[3][2] - bufDepth * uProjMatrix[3][3]) / (bufDepth * uProjMatrix[2][3] - uProjMatrix[2][2]);
                if (dot(bufNormal, hit.ray.normal) > 0.5 && abs(hitViewZ - bufViewZ) <= max(0.02 * abs(hitViewZ), 0.005))
                {
                    screenMatched = true;
                    screenPixel   = pixel;
                    screenVis     = texelFetch(receiverLightVisibility, pixel, 0).rg;
                    if (allowOpaqueBuffer && dot(camV, -rayDir) > 0.99)
                    {
                        float maxLod = float(textureQueryLevels(opaqueColorMap) - 1);
                        // A GGX slope has median radius alpha. Reflection about the microfacet
                        // normal doubles that angle, and the projected footprint grows from
                        // the transmitting interface to the opaque endpoint.
                        float alpha         = coneRoughness * coneRoughness;
                        float distanceToHit = length(hit.ray.position - inWorldPos);
                        float pixelScale    = abs(uProjMatrix[1][1]) * float(dim.y) / clip.w;
                        float diameter      = 2.0 * alpha * distanceToHit * pixelScale;
                        float lod           = clamp(log2(max(diameter, 1.0)), 0.0, maxLod);
                        color               = textureLod(opaqueColorMap, uv, lod).rgb;
                        used         = true;
                    }
                }
            }
        }
    }
#endif
    return used;
}

int ForwardGlassDominantLight(vec3 position, vec3 geomN, uvec2 screenVis, bool screenMatched, out vec3 outL, out float outDist)
{
    int   bestLight = -1;
    float bestPower = 0.0;
    outL            = vec3(0.0, 1.0, 0.0);
    outDist         = 1e20;
    for (int i = 0; i <= int(sceneUbo.lightInfo.x); ++i)
    {
        bool alreadyTraced = screenMatched && i < int(sceneUbo.lightInfo.x) && ((screenVis.x >> uint(i)) & 1u) != 0u;
        if (alreadyTraced || (i < int(sceneUbo.lightInfo.x) && sceneUbo.lights[i].coneShadow.z <= 0.0))
        {
            continue;
        }
        SceneLight light = i == int(sceneUbo.lightInfo.x) ? sceneUbo.cameraLight : sceneUbo.lights[i];
        vec3       L;
        float      distToLight;
        vec3       inc = EvaluateLight(light, position, L, distToLight);
        float      p   = dot(geomN, L) > 0.0 ? dot(inc, vec3(0.2126, 0.7152, 0.0722)) : 0.0;
        if (p > bestPower)
        {
            bestPower = p;
            bestLight = i;
            outL      = L;
            outDist   = distToLight;
        }
    }
    return bestLight;
}

vec3 ForwardGlassShadeOpaqueDirect(HardwareRayHit hit,
                                   vec3           rayDir,
                                   float          coneRoughness,
                                   bool           screenMatched,
                                   ivec2          screenPixel,
                                   uvec2          screenVis,
                                   bool           traceShadow,
                                   out bool       usedShadowRay)
{
    usedShadowRay       = false;
    vec3  color         = vec3(0.0);
    uint  matIndex      = hit.material;
    vec4  surfProp      = materialData[matIndex].surfaceProperties;
    vec4  matProp       = materialData[matIndex].materialProperties;
    vec2  sampling      = materialData[matIndex].textureSampling.xy;
    bool  specMode      = surfProp.w > 0.5;
    uvec3 vi            = RayVertexIndices(hit.ray.triangle);
    vec3  weights       = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);
    vec4  albedo        = RaySampleBaseAlbedoIndex(matIndex, specMode, vi, hit.barycentrics);
    if (matProp.y > 0.5)
    {
        color = albedo.rgb;
    }
    else
    {
        vec3  hitN  = RayInterfaceNormal(hit.ray, rayDir);
#ifdef HYBRID_GI
        if (screenMatched)
        {
            hitN = DecodeGBufferNormal(texelFetch(hybridNormal, screenPixel, 0).rg);
        }
#endif
        vec3  hitV  = -rayDir;
        float hitNV = max(dot(hitN, hitV), 1e-4);
        float metal = RaySampleMetallicIndex(matIndex, specMode, vi, weights);
        float rough = clamp(materialData[matIndex].roughnessFactor
                                * RaySampleBoundSlot(materialData[matIndex].mrTexIndex, materialData[matIndex].mrTexSet,
                                                     materialData[matIndex].textureTransforms[1], sampling, vi, weights)
                                      .g,
                            0.04, 1.0);
        vec3 dielF0  = RayDielectricFresnelIndex(matIndex, vi, weights, 1.0);
        vec3 f0      = mix(dielF0, albedo.rgb, metal);
        vec3 diffuse = albedo.rgb * (1.0 - metal);
        if (specMode)
        {
            vec4 specRough = MaterialSpecularRoughness(
                materialData[matIndex].specularGlossiness,
                RaySampleBoundFeature(materialData[matIndex].featureTextures[3], sampling, vi, weights));
            f0       = specRough.rgb;
            dielF0   = f0;
            rough    = specRough.a;
            diffuse *= 1.0 - max(max(f0.r, f0.g), f0.b);
        }
        float envS    = sceneUbo.environment.x * sceneUbo.environment.z;
        vec2  brdf    = textureLod(lutBRDFMap, vec2(hitNV, rough), 0.0).rg;
        vec3  specIBL = clamp(f0 * brdf.x + vec3(brdf.y), vec3(0.0), vec3(1.0));
        vec3  irr     = textureLod(envIrradianceMap, EnvironmentDirection(hitN), 0.0).rgb * envS;
#ifdef HYBRID_GI
        if (screenMatched && gi.indirect.x > 0.5)
        {
            irr = texelFetch(hybridBounce, screenPixel, 0).rgb + HybridSky(screenPixel);
        }
        else if (gi.indirect.x > 0.5 && giCache.limits.x != 0u)
        {
            vec4 cached = WorldLookupFilteredIndirect(hit.ray.position, hit.ray.normal, hitN);
            irr = cached.rgb + max(1.0 - cached.a, 0.0) * irr;
        }
#endif
        vec3 reflected = ForwardGlassSky(reflect(rayDir, hitN), max(rough, coneRoughness));
#ifdef HYBRID_GI
        if (screenMatched && (uint(gi.indirect.y) & 18u) != 0u)
        {
            vec4 surface = texelFetch(hybridRoughness, screenPixel, 0);
            if (!GBufferHasCoat(surface) && DecodeGBufferAnisotropyStrength(surface) == 0.0)
            {
                vec3 cameraV = uProjMatrix[3][3] > 0.5 ? normalize(transpose(mat3(uViewMatrix))[2])
                                                       : SafeNormalize(sceneUbo.viewPosition.xyz - hit.ray.position, hitN);
                // Reuse the denoised scene contribution in proportion to the overlap with
                // its camera lobe. At a coincident view this reconstructs that lobe exactly.
                float cosineSquared = 0.5 * (1.0 + clamp(dot(cameraV, hitV), -1.0, 1.0));
                float alphaSquared  = rough * rough * rough * rough;
                float overlap       = alphaSquared / (1.0 - cosineSquared + alphaSquared * cosineSquared);
                vec4  signal        = texelFetch(hybridSpecular, screenPixel, 0);
                vec3  environment   = textureLod(envPrefilteredMap, EnvironmentDirection(reflect(-cameraV, hitN)),
                                                 rough * float(textureQueryLevels(envPrefilteredMap) - 1))
                                          .rgb
                                    * envS;
                vec3  measured      = max(signal.rgb + signal.a * environment, vec3(0));
                reflected           = mix(reflected, measured, overlap * overlap);
            }
        }
#endif
        color = (vec3(1.0) - dielF0) * (1.0 - DiffuseSchlickWeight(hitNV)) * diffuse * irr + specIBL * reflected;
        vec3  shadowDirection;
        float shadowDistance;
        int shadowLightIdx = traceShadow ? ForwardGlassDominantLight(hit.ray.position, hit.ray.normal, screenVis, screenMatched,
                                                                     shadowDirection, shadowDistance)
                                         : -1;
        vec3 shadowLightVis = vec3(1.0);
        if (shadowLightIdx >= 0 && gi.limits.z > 0.5)
        {
            usedShadowRay  = true;
            vec3 origin    = HybridTraceOrigin(hit.ray.position, hit.ray.normal, 0.0);
            shadowLightVis = HardwareRayTransmittance(origin, shadowDirection, shadowDistance);
        }
        float alpha = rough * rough;
        for (int i = 0; i <= int(sceneUbo.lightInfo.x); ++i)
        {
            SceneLight light = i == int(sceneUbo.lightInfo.x) ? sceneUbo.cameraLight : sceneUbo.lights[i];
            vec3       L;
            float      distToLight;
            vec3       incoming = EvaluateLight(light, hit.ray.position, L, distToLight);
            float      nl       = max(dot(hitN, L), 0.0);
            if (nl > 0.0 && dot(hit.ray.normal, L) > 0.0 && any(greaterThan(incoming, vec3(0.0))))
            {
                vec3 vis = (i == shadowLightIdx) ? shadowLightVis : vec3(1.0);
                if (screenMatched && i < int(sceneUbo.lightInfo.x) && ((screenVis.x >> uint(i)) & 1u) != 0u)
                {
                    vis = vec3(float((screenVis.y >> uint(i)) & 1u));
                }
                if (any(greaterThan(vis, vec3(0.0))))
                {
                    vec3  H    = SafeNormalize(hitV + L, hitN);
                    vec3  F    = F_Schlick(f0, vec3(1.0), max(dot(hitV, H), 0.0));
                    vec3  spec = F * BRDF_specularGGX(alpha, nl, hitNV, max(dot(hitN, H), 0.0));
                    vec3  diff  = (vec3(1.0) - F_Schlick(dielF0, vec3(1.0), max(dot(hitV, H), 0.0))) * diffuse / M_PI;
                    color     += nl * (diff + spec) * incoming * vis;
                }
            }
        }
        vec3 emissiveFactor = materialData[matIndex].emissiveFactor.rgb;
        if (any(notEqual(emissiveFactor, vec3(0.0))))
        {
            color += emissiveFactor
                   * RaySampleBoundSlot(materialData[matIndex].emissiveTexIndex, materialData[matIndex].emissiveTexSet,
                                        materialData[matIndex].textureTransforms[4], sampling, vi, weights)
                         .rgb;
        }
    }
    return max(color, vec3(0.0));
}

// Single-callsite bounded optical transport for transmissive glass (thin sheets, solid
// Beer-Lambert volumes, nested shells, optional RGB dispersion) and 2-spp diffuse-transmissive
// back-hemisphere irradiance, with no nested shadow rayQueries.
void ForwardEvaluateGlass(MaterialSurface s,
                          vec3            N,
                          vec3            shadowN,
                          vec3            V,
                          bool            traceFrontRefl,
                          out vec3        frontRefl,
                          out vec3        refraction,
                          out vec3        backIrradiance)
{
    frontRefl      = vec3(0.0);
    refraction     = vec3(0.0);
    vec3 envBack   = texture(envIrradianceMap, EnvironmentDirection(-N)).rgb * sceneUbo.environment.x * sceneUbo.environment.z;
    backIrradiance = envBack;
    bool hasTrans  = s.transmission > 0.0;
    bool hasDiffTr = s.diffuseTransmission > 0.0;
    bool diffOnly  = !hasTrans && hasDiffTr;
    bool solid     = hasTrans && kTraceSolidMedia && s.thickness > 0.0;
    bool dispersive = hasTrans && s.dispersion > 0.0;

    vec4 backField = vec4(0);
    if (diffOnly && gi.indirect.x > 0.5 && giCache.limits.x != 0u)
    {
        // A double-sided transmitting sheet has a distinct world-cache record on
        // each side. The reverse side supplies the incident hemisphere integral.
        backField = WorldLookupFilteredIndirect(inWorldPos, -shadowN, -N);
    }
    // Align 2 opposing 45-degree back-hemisphere rays with the dominant light's tangent
    // projection so diffuse-transmissive sheets integrate both the shadowed and lit sides.
    vec3 diffTangent = vec3(0.0);
    if (diffOnly)
    {
        float bestP = 0.0;
        vec3  bestL = vec3(0.0);
        for (int i = 0; i <= int(sceneUbo.lightInfo.x); ++i)
        {
            SceneLight light = i == int(sceneUbo.lightInfo.x) ? sceneUbo.cameraLight : sceneUbo.lights[i];
            vec3       L;
            float      d;
            vec3       inc = EvaluateLight(light, inWorldPos, L, d);
            float      p   = dot(inc, vec3(0.2126, 0.7152, 0.0722));
            if (p > bestP)
            {
                bestP = p;
                bestL = L;
            }
        }
        vec3 proj = bestL - N * dot(bestL, N);
        if (dot(proj, proj) > 1e-4)
        {
            diffTangent = normalize(proj);
        }
        else
        {
            vec3 axis   = abs(N.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
            diffTangent = normalize(cross(axis, N));
        }
    }

    int  startStage = (hasTrans && traceFrontRefl) ? 0 : 1;
    int  endStage   = diffOnly ? 3 : (dispersive ? 4 : 2);
    vec3 diffAccum  = vec3(0.0);
    for (int stage = startStage; stage < endStage; ++stage)
    {
        bool           isFront       = hasTrans && stage == 0;
        bool           isDiffBack    = diffOnly;
        int            channel       = (!diffOnly && stage == 2) ? 0 : ((!diffOnly && stage == 3) ? 2 : 1);
        uint           maxSteps      = isDiffBack ? 2u : (isFront ? 6u : 14u);
        bool           exitedPrimary = true;
        float          coneRough     = isDiffBack ? 1.0 : s.roughness;
        RayMediumState media;
        BeginRayMedia(media);
        vec3  origin;
        vec3  direction;
        vec3  weight;
        if (isFront)
        {
            origin    = HybridTraceOrigin(inWorldPos, shadowN, 0.0);
            direction = reflect(-V, N);
            if (dot(direction, shadowN) < 1e-3)
            {
                direction = SafeNormalize(direction + shadowN * (1e-3 - dot(direction, shadowN)), shadowN);
            }
            weight = vec3(1.0);
        }
        else if (isDiffBack)
        {
            origin         = HybridTraceOrigin(inWorldPos, -shadowN, 0.0);
            float sideSign = stage == 1 ? 1.0 : -1.0;
            direction      = normalize(-N + sideSign * 0.85 * diffTangent);
            if (dot(direction, -shadowN) < 1e-3)
            {
                direction = SafeNormalize(direction - shadowN * (1e-3 - dot(direction, -shadowN)), -shadowN);
            }
            weight = vec3(1.0);
        }
        else
        {
            origin    = HybridTraceOrigin(inWorldPos, -shadowN, 0.0);
            direction = -V;
            weight    = s.diffuse;
            if (solid)
            {
                float spread = (max(s.ior, 1.0) - 1.0) * 0.025 * s.dispersion;
                float ior    = max(1.0, max(s.ior, 1.0) + float(channel - 1) * spread);
                vec3  mirrored;
                vec3  transmitted;
                RayInterfaceDirections(-V, N, shadowN, 1.0 / ior, mirrored, transmitted);
                direction          = SafeNormalize(transmitted, -V);
                media.depth        = 1u;
                media.materials[1] = uMaterialIndex;
                weight             = sqrt(max(s.diffuse, vec3(0.0)));
                exitedPrimary      = false;
            }
        }
        vec3           radiance          = vec3(0.0);
        vec3           prevPos           = origin;
        bool           diffHit           = false;
        bool           hasBranch         = false;
        vec3           branchOrigin      = vec3(0.0);
        vec3           branchDir         = vec3(0.0);
        vec3           branchWeight      = vec3(0.0);
        vec3           branchPrev        = vec3(0.0);
        float          branchRough       = 0.0;
        RayMediumState branchMedia;
        for (uint stepIndex = 0u; stepIndex < maxSteps; ++stepIndex)
        {
            if (all(lessThanEqual(weight, vec3(1e-4))))
            {
                if (kTraceSolidMedia && hasBranch)
                {
                    origin     = branchOrigin;
                    direction  = branchDir;
                    weight     = branchWeight;
                    prevPos    = branchPrev;
                    coneRough  = branchRough;
                    media      = branchMedia;
                    hasBranch  = false;
                    continue;
                }
                break;
            }
            HardwareRayHit hit = HardwareQuery(origin, direction, 1e20, true);
            if (!hit.ray.hit)
            {
                if (hit.ray.valid && !isDiffBack)
                {
                    radiance += weight * ForwardGlassSky(direction, coneRough);
                }
                if (kTraceSolidMedia && hasBranch)
                {
                    origin     = branchOrigin;
                    direction  = branchDir;
                    weight     = branchWeight;
                    prevPos    = branchPrev;
                    coneRough  = branchRough;
                    media      = branchMedia;
                    hasBranch  = false;
                    continue;
                }
                break;
            }
            if (isDiffBack)
            {
                diffHit = true;
                vec3  unusedCol;
                bool  sMatch;
                ivec2 sPx;
                uvec2 sVis;
                ForwardGlassTryOpaqueBuffer(hit, direction, 1.0, false, unusedCol, sMatch, sPx, sVis);
                bool usedShadowRay;
                radiance = ForwardGlassShadeOpaqueDirect(hit, direction, 1.0, sMatch, sPx, sVis, stepIndex + 1u < maxSteps,
                                                         usedShadowRay);
                break;
            }
            float segment = length(hit.ray.position - prevPos);
            if (kTraceSolidMedia)
            {
                weight *= RayMediumAttenuation(media.materials[media.depth], segment);
            }
            prevPos = hit.ray.position;

            uint matIndex = hit.material;
            vec4 surfProp = materialData[matIndex].surfaceProperties;
            vec4 matProp  = materialData[matIndex].materialProperties;
            float trans   = materialData[matIndex].sheenColorTransmission.w;
            if (!hit.frontFacing && matProp.z < 0.5 && trans <= 0.0
                && materialData[matIndex].diffuseTransmissionColorFactor.w <= 0.0)
            {
                origin = HybridTraceOrigin(hit.ray.position, -hit.ray.normal, 0.0);
                continue;
            }
            bool  specMode = surfProp.w > 0.5;
            vec2  sampling = materialData[matIndex].textureSampling.xy;
            uvec3 vi       = RayVertexIndices(hit.ray.triangle);
            vec3  weights  = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);
            vec4  albedo   = RaySampleBaseAlbedoIndex(matIndex, specMode, vi, hit.barycentrics);
            float coverage = surfProp.y == 2.0 ? clamp(albedo.a, 0.0, 1.0) : 1.0;
            if (trans > 0.0)
            {
                trans *= RaySampleBoundFeature(materialData[matIndex].featureTextures[9], sampling, vi, weights).r;
            }
            bool  terminate = !kTraceMaterialLayers || (coverage >= 0.999 && trans <= 1e-4);
            bool  blendOnly = !terminate && trans <= 1e-4;
            bool  hitSolid  = !terminate && !blendOnly && kTraceSolidMedia && coverage >= 0.999
                           && materialData[matIndex].volumeIridescence.x > 0.0;
            float shadeWeight = terminate ? 1.0 : (blendOnly ? coverage : (hitSolid ? 0.0 : coverage * (1.0 - trans)));
            if (shadeWeight > 1e-4)
            {
                vec3  opaqueCol;
                bool  sMatch;
                ivec2 sPx;
                uvec2 sVis;
                if (ForwardGlassTryOpaqueBuffer(hit, direction, coneRough, true, opaqueCol, sMatch, sPx, sVis))
                {
                    radiance += weight * shadeWeight * opaqueCol;
                }
                else
                {
                    bool usedShadowRay;
                    bool traceShadow  = terminate && stepIndex + 1u < maxSteps;
                    radiance         += weight * shadeWeight
                                      * ForwardGlassShadeOpaqueDirect(hit, direction, coneRough, sMatch, sPx, sVis, traceShadow,
                                                                      usedShadowRay);
                    // Charge the visibility query to the same bounded path budget.
                    stepIndex += uint(usedShadowRay);
                }
            }
            if (terminate)
            {
                if (hasBranch)
                {
                    origin     = branchOrigin;
                    direction  = branchDir;
                    weight     = branchWeight;
                    prevPos    = branchPrev;
                    coneRough  = branchRough;
                    media      = branchMedia;
                    hasBranch  = false;
                    continue;
                }
                break;
            }
            if (blendOnly)
            {
                weight *= (1.0 - coverage);
                origin  = HybridTraceOrigin(hit.ray.position, -hit.ray.normal, 0.0);
                continue;
            }
            float matRough = clamp(materialData[matIndex].roughnessFactor
                                       * RaySampleBoundSlot(materialData[matIndex].mrTexIndex, materialData[matIndex].mrTexSet,
                                                            materialData[matIndex].textureTransforms[1], sampling, vi, weights)
                                             .g,
                                   0.001, 1.0);
            coneRough      = max(coneRough, matRough);
            vec3  smoothN  = RayInterfaceNormal(hit.ray, direction);
            float cosI     = -dot(smoothN, direction);
            if (cosI <= 1e-4)
            {
                smoothN = hit.ray.normal;
                cosI    = clamp(-dot(smoothN, direction), 1e-4, 1.0);
            }
            vec3 hitDiffuse = albedo.rgb * (1.0 - RaySampleMetallicIndex(matIndex, specMode, vi, weights));
            if (!hitSolid)
            {
                vec3 F       = RayDielectricFresnelIndex(matIndex, vi, weights, cosI);
                vec3 optical = trans * hitDiffuse * (vec3(1.0) - F);
                weight      *= clamp(vec3(1.0 - coverage) + coverage * optical, vec3(0.0), vec3(1.0));
                origin       = HybridTraceOrigin(hit.ray.position, -hit.ray.normal, 0.0);
            }
            else
            {
                bool entering = hit.frontFacing;
                if (!entering && media.depth == 0u)
                {
                    weight *= RayMediumAttenuation(hit.material, segment);
                    if (media.depth < kRayContinuationLimit)
                    {
                        media.materials[++media.depth] = hit.material;
                    }
                }
                uint incident = media.materials[media.depth];
                uint leaving  = media.depth;
                if (!entering)
                {
                    while (leaving > 0u && media.materials[leaving] != hit.material)
                    {
                        --leaving;
                    }
                }
                uint  destination = entering ? hit.material : (leaving == media.depth ? media.materials[leaving - 1u] : incident);
                float etaI        = RayMediumIOR(incident, channel, dispersive);
                float etaT        = RayMediumIOR(destination, channel, dispersive);
                vec3  mirrored;
                vec3  transmitted;
                cosI    = RayInterfaceDirections(direction, smoothN, hit.ray.normal, etaI / etaT, mirrored, transmitted);
                float F = ForwardGlassFresnel(cosI, etaI, etaT);
                if (dot(transmitted, transmitted) == 0.0)
                {
                    direction = mirrored;
                    origin    = HybridTraceOrigin(hit.ray.position, hit.ray.normal, 0.0);
                }
                else
                {
                    if (!hasBranch && !isFront && F > 0.02 && any(greaterThan(weight * F, vec3(1e-3))))
                    {
                        branchOrigin = HybridTraceOrigin(hit.ray.position, hit.ray.normal, 0.0);
                        branchDir    = mirrored;
                        branchWeight = weight * F;
                        branchPrev   = hit.ray.position;
                        branchRough  = coneRough;
                        branchMedia  = media;
                        hasBranch    = true;
                    }
                    direction = normalize(transmitted);
                    origin    = HybridTraceOrigin(hit.ray.position, -hit.ray.normal, 0.0);
                    if (entering)
                    {
                        if (media.depth < kRayContinuationLimit)
                        {
                            media.materials[++media.depth] = destination;
                        }
                    }
                    else if (leaving != 0u)
                    {
                        for (uint j = leaving; j < media.depth; ++j)
                        {
                            media.materials[j] = media.materials[j + 1u];
                        }
                        --media.depth;
                    }
                    bool primaryExit = !entering && !exitedPrimary && hit.material == uMaterialIndex;
                    vec3 tintFactor  = primaryExit ? sqrt(max(hitDiffuse, vec3(0.0))) : sqrt(max(hitDiffuse * trans, vec3(0.0)));
                    exitedPrimary    = exitedPrimary || primaryExit;
                    weight          *= (1.0 - F) * tintFactor;
                }
            }
        }
        if (isDiffBack)
        {
            diffAccum += diffHit ? max(radiance, vec3(0.0)) : envBack;
        }
        else if (stage == 0)
        {
            frontRefl = max(radiance, vec3(0.0));
        }
        else if (stage == 1)
        {
            refraction = max(radiance, vec3(0.0));
        }
        else if (stage == 2)
        {
            refraction.r = max(radiance.r, 0.0);
        }
        else
        {
            refraction.b = max(radiance.b, 0.0);
        }
    }
    if (diffOnly)
    {
        backIrradiance = backField.rgb + max(1.0 - backField.a, 0.0) * 0.5 * diffAccum;
    }
}

#endif
