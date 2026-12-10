#ifndef ZEN_SAMPLED_HIT_DIFFUSE
#define ZEN_SAMPLED_HIT_DIFFUSE
#include "world_record_bound.glsl"
bool HitLightOccluded(HybridRayResult hit, SceneLight light, int index)
{
#if defined(ZEN_LIGHT_OCCLUDERS) && !defined(HYBRID_ABLATE_SHADOW)
    return CachedLightOccluded(index == int(sceneUbo.lightInfo.x) ? MAX_SCENE_LIGHTS : index, hit.position, hit.normal, light);
#else
    return false;
#endif
}
vec3 HitDiffuseVisibility(HybridRayResult hit, SceneLight light, int index)
{
    vec3 visibility = vec3(1.0);
#ifndef HYBRID_ABLATE_SHADOW
    bool occluded = HitLightOccluded(hit, light, index);
#    ifdef HYBRID_FIELD_TRAVERSAL
    visibility = occluded ? vec3(0.0) : vec3(NativeFieldVisibility(hit.position, hit.normal, light));
#    else
    visibility = occluded ? vec3(0.0) : HardwareLightTransmittance(hit.position, hit.normal, light);
#    endif
#endif
    return visibility;
}
#ifdef NATIVE_GLOSSY_CACHE
#    define M_PI HYBRID_PI
#    include "../Common/gltf_brdf.glsl"
#    undef M_PI
#    include "screen_probe_source_lights.glsl"
// The projected GGX slope density is a cosine hemisphere after scaling the two
// transverse axes by the lobe width. The cosine solid-angle integral over a triangle
// is the projected sum of its three oriented great-circle edges divided by 2*pi.
float GlossyProjectedEdge(vec3 a, vec3 b, vec3 axis)
{
    vec3 edge = cross(a, b);
    float sine = length(edge);
    return dot(edge, axis) * atan(sine, dot(a, b)) / max(sine, 1e-20);
}

float GlossyLocalConeSupport(HybridRayResult hit, vec3 direction, float radius)
{
    uvec3 vi = RayVertexIndices(hit.triangle);
    mat3 transform = mat3(nodesData[hit.triangle.y].modelMatrix);
    vec3 ab = transform * (vertices[vi.y].position.xyz - vertices[vi.x].position.xyz);
    vec3 ac = transform * (vertices[vi.z].position.xyz - vertices[vi.x].position.xyz);
    ab -= direction * dot(ab, direction);
    ac -= direction * dot(ac, direction);
    vec3 v = radius * direction - hit.barycentrics.x * ab - hit.barycentrics.y * ac;
    if (radius <= 0.0)
    {
        return 1.0;
    }
    vec3 a = normalize(v), b = normalize(v + ab), c = normalize(v + ac);
    float integral = GlossyProjectedEdge(a, b, direction) + GlossyProjectedEdge(b, c, direction)
                   + GlossyProjectedEdge(c, a, direction);
    return clamp(abs(integral) / (2.0 * HYBRID_PI), 0.0, 1.0);
}

struct GlossyLightFootprint
{
    float alpha;
    float travel;
    float support;
    bool  center;
    bool  paired;
};

vec3 GlossyHitLightBRDF(vec3                 normal,
                        vec4                 specular,
                        vec3                 direction,
                        float                cosine,
                        float                distanceToLight,
                        bool                 localLight,
                        GlossyLightFootprint footprint)
{
    vec3  view         = -RAY_WORLD_DIRECTION;
    float nv           = dot(normal, view);
    uint  flags        = hitPayload.skipNormalMap;
    bool  sampledLocal = footprint.paired || (flags & kGlossySampleLocalLights) != 0u;
    vec3  brdf         = vec3(0.0);
    if ((!sampledLocal || localLight) && nv > 0.0 && any(greaterThan(specular.rgb, vec3(0.0))))
    {
        vec3  halfVector = normalize(view + direction);
        float hitAlpha   = specular.a * specular.a;
        float alpha      = hitAlpha;
        float share      = 1.0;
        if (sampledLocal || (flags & (kGlossyDirectCone | kGlossyMirrorEndpoint)) != 0u)
        {
            // The sampled direction represents one angular observation within the receiver
            // lobe. Its endpoint footprint also changes the incoming direction to a finite source.
            float angularRadius   = footprint.alpha * footprint.travel / max(distanceToLight, 1e-6);
            float sampleRoughness = unpackUnorm4x8(flags).w;
            float coneAlpha       = angularRadius + (sampledLocal ? sampleRoughness * sampleRoughness : footprint.alpha);
            alpha                 = min(length(vec2(hitAlpha, coneAlpha)), 1.0);
            if (localLight && (footprint.center || footprint.paired))
            {
                // Outgoing and incoming angular variances scale with inverse squared path length.
                float d2       = distanceToLight * distanceToLight;
                float t2       = footprint.travel * footprint.travel;
                float coverage = footprint.support * d2 / max(d2 + t2, 1e-20);
                // At equal energy, the squared integral of a normalized GGX slope
                // density scales as 1/alpha^2. Balance the two estimates by their
                // angular areas as well as coverage. A sharp secondary reflection
                // can otherwise put a finite share of a point light into a rare VNDF hit.
                float centerWidth  = angularRadius + footprint.alpha;
                float centerArea   = min(hitAlpha * hitAlpha + centerWidth * centerWidth, 1.0);
                float sampledArea  = min(hitAlpha * hitAlpha + angularRadius * angularRadius, 1.0);
                float centerWeight = coverage * centerArea;
                float centerShare  = centerWeight / max(centerWeight + (1.0 - coverage) * sampledArea, 1e-20);
                share              = footprint.center ? centerShare : 1.0 - centerShare;
                if (footprint.center)
                {
                    // Mean cosine-weighted inverse-square irradiance over the projected disk.
                    float radiusOverDistance  = 2.0 * angularRadius;
                    float h                   = sqrt(1.0 + radiusOverDistance * radiusOverDistance);
                    share                    *= 2.0 / (h * (h + 1.0));
                }
            }
        }
        brdf = share * F_Schlick(specular.rgb, 1.0, dot(view, halfVector))
             * BRDF_specularGGX(alpha, cosine, nv, clamp(dot(normal, halfVector), 0.0, 1.0));
    }
    return brdf;
}
#endif
vec3 SampledHitLights(HybridRayResult hit,
                      vec3            normal,
                      uint            seed,
                      bool            exactLights,
                      vec3            diffuseWeight,
                      vec4            specular,
                      vec3            cachedDirect)
{
    vec3 result       = vec3(0);
    bool resolveLocal = false;
    bool coneVisibility = false;
#ifdef NATIVE_GLOSSY_CACHE
    uint flags        = hitPayload.skipNormalMap;
    bool pairedLocal  = (flags & kGlossyPairedDirect) != 0u;
    bool sampledRough = (flags & kGlossySampledRough) != 0u;
    bool centerCone   = !sampledRough && (flags & kGlossyDirectCone) != 0u;
    resolveLocal      = exactLights && sampledRough && worldCache.lightCount.x != 0u && any(greaterThan(specular.rgb, vec3(0)));
    float roughness      = unpackUnorm4x8(flags).z;
    float receiverAlpha  = roughness * roughness;
    float travelled      = RAY_HIT_T + (centerCone ? uintBitsToFloat(hitPayload.seed) : 0.0);
    float coupledSupport = 0.0;
    if ((pairedLocal || centerCone) && worldCache.lightCount.x != 0u && any(greaterThan(specular.rgb, vec3(0.0))))
    {
        coupledSupport = GlossyLocalConeSupport(hit, RAY_WORLD_DIRECTION, 2.0 * receiverAlpha * travelled);
    }
    GlossyLightFootprint footprint = GlossyLightFootprint(receiverAlpha, travelled, coupledSupport, centerCone, pairedLocal);
    vec3 irradiance = vec3(0), localSpecular = vec3(0);
    vec3 chosenIncident = vec3(0), chosenLocal = vec3(0);
#endif
    // One importance-sampled visibility ray corrects the direct cone's unoccluded sum
    // across all point and spot lights.
    uint  stream         = HybridHash(seed ^ 0x2c1b3c6du);
#ifdef NATIVE_GLOSSY_CACHE
    coneVisibility = centerCone;
    if (centerCone)
    {
        stream ^= HybridHash(worldCache.schedule.x ^ hit.triangle.x ^ packUnorm2x16(hit.barycentrics));
    }
#endif
    float shadowedWeight = 0.0, chosenWeight = 0.0;
    int   chosen         = -1;
    vec3  chosenRadiance = vec3(0);
    uint  exactLightMask = 0u;
    bool  exactCamera    = false;
    int   sceneLights    = int(sceneUbo.lightInfo.x);
    int   lightCount     = (sceneLights + 1) * int(gi.lighting.x);
#ifdef HYBRID_ABLATE_LIGHTS
    lightCount = min(lightCount, 1);
#endif
    for (int i = 0; i < lightCount; ++i)
    {
        SceneLight light = i == sceneLights ? sceneUbo.cameraLight : sceneUbo.lights[i];
        if (light.colorIntensity.w <= 0.0)
        {
            continue;
        }
        bool localLight = int(light.directionType.w) != 0;
        // Backface and range fast-reject before EvaluateLight and GGX BRDF evaluation.
        if (localLight)
        {
            vec3 toLight = light.positionRange.xyz - hit.position;
            if (dot(normal, toLight) <= 0.0 || dot(hit.normal, toLight) <= 0.0)
            {
                continue;
            }
            float range = light.positionRange.w;
            if (range > 0.0 && dot(toLight, toLight) >= range * range)
            {
                continue;
            }
        }
        else
        {
            vec3 dir = -light.directionType.xyz;
            if (dot(normal, dir) <= 0.0 || dot(hit.normal, dir) <= 0.0)
            {
                continue;
            }
        }
        vec3  direction;
        float distanceToLight;
        vec3  incoming = EvaluateLight(light, hit.position, direction, distanceToLight);
        float cosine   = max(dot(normal, direction), 0.0);
        if (cosine > 0.0 && dot(hit.normal, direction) > 0.0 && any(greaterThan(incoming, vec3(0))))
        {
            bool shadowed = gi.limits.z > 0.5 && (i == sceneLights || light.coneShadow.z > 0.0);
            // Certified opaque occluder rejects zero-contribution lights BEFORE GGX BRDF evaluation.
            if (shadowed && (resolveLocal || exactLights) && HitLightOccluded(hit, light, i))
            {
                continue;
            }
            vec3 response = diffuseWeight / HYBRID_PI;
#ifdef NATIVE_GLOSSY_CACHE
            vec3 brdf = GlossyHitLightBRDF(normal, specular, direction, cosine, distanceToLight, localLight, footprint);
            vec3 localResponse = vec3(0.0);
            if (resolveLocal && localLight)
            {
                localResponse = brdf;
            }
            else
            {
                response += brdf;
            }
#endif
            vec3 incident = incoming * cosine;
            vec3 radiance = incident * response;
#ifdef NATIVE_GLOSSY_CACHE
            if (resolveLocal)
            {
                irradiance    += incident / HYBRID_PI;
                localSpecular += incident * localResponse;
                result        += radiance;
            }
#endif
            if (shadowed)
            {
                float weight = dot(resolveLocal ? incident : radiance, vec3(0.2126, 0.7152, 0.0722));
                bool sampleConeLight = coneVisibility && localLight;
                if (exactLights && !resolveLocal && !sampleConeLight)
                {
                    // Skip shadow queries for distant negligible lights below display precision.
                    if (weight > 1e-4)
                    {
                        if (i == sceneLights)
                        {
                            exactCamera = true;
                        }
                        else
                        {
                            exactLightMask |= 1u << uint(i);
                        }
                    }
                }
                else
                {
                    if (sampleConeLight)
                    {
                        result += radiance;
                    }
                    float u         = float(HybridHash(stream + uint(i)) >> 8) / 16777216.0;
                    shadowedWeight += weight;
                    if (weight > 0.0 && u * shadowedWeight < weight)
                    {
                        chosen         = i;
                        chosenWeight   = weight;
                        chosenRadiance = radiance;
#ifdef NATIVE_GLOSSY_CACHE
                        chosenIncident = incident;
                        chosenLocal    = localResponse;
#endif
                    }
                }
            }
            else if (!resolveLocal)
            {
                result += radiance;
            }
        }
    }
#ifdef NATIVE_GLOSSY_CACHE
    // Factor outgoing radiance into the shared direct irradiance and its directional BRDF.
    // The unoccluded weighted mean is a control variate. A single visibility sample corrects
    // only the BRDF residual, which vanishes when one incident direction carries all the light.
    vec3 meanResponse = localSpecular / max(irradiance, vec3(1e-20));
    if (resolveLocal)
    {
        result += cachedDirect * meanResponse;
    }
#endif
    vec3 unoccluded = vec3(0);
    if (chosen >= 0)
    {
#ifdef NATIVE_GLOSSY_CACHE
        if (resolveLocal)
        {
            chosenRadiance += chosenIncident * (chosenLocal - meanResponse / HYBRID_PI);
        }
        if (resolveLocal || coneVisibility)
        {
            unoccluded = vec3(1);
        }
#endif
    }

    // Single lexical visibility-ray trace site for exact scene lights, reservoir-chosen lights,
    // and compact environment sources (reduces inlined rayQueryEXT loops from 3 to 1).
    bool traceChosen = chosen >= 0 && any(notEqual(chosenRadiance, vec3(0)));
    if (traceChosen && !resolveLocal && !coneVisibility)
    {
        SceneLight cl = chosen == sceneLights ? sceneUbo.cameraLight : sceneUbo.lights[chosen];
        if (HitLightOccluded(hit, cl, chosen))
        {
            traceChosen = false;
        }
    }
    bool wantSources = false;
#ifdef NATIVE_GLOSSY_CACHE
    vec3  srcView        = -RAY_WORLD_DIRECTION;
    float srcNV          = dot(normal, srcView);
    float srcBaseAlphaSq = 0.0;
    if ((hitPayload.skipNormalMap & (kGlossyDirectCone | kGlossyResidualSky)) == (kGlossyDirectCone | kGlossyResidualSky)
        && gi.lighting.y > 0.0 && srcNV > 0.0 && any(greaterThan(specular.rgb, vec3(0))))
    {
        float receiverRoughness = unpackUnorm4x8(hitPayload.skipNormalMap).z;
        float hitAlpha          = specular.a * specular.a;
        float coneAlpha         = receiverRoughness * receiverRoughness;
        srcBaseAlphaSq          = hitAlpha * hitAlpha + coneAlpha * coneAlpha;
        wantSources             = true;
    }
#endif
    int sourceIdx = 0;
    while (traceChosen || exactLightMask != 0u || exactCamera || wantSources)
    {
        bool  isSource   = false;
        int   traceIdx   = -1;
        vec3  traceRad   = vec3(0.0);
        vec3  traceUnocc = vec3(0.0);
        vec3  rayOrigin  = vec3(0.0);
        vec3  rayDir     = vec3(0.0);
        float rayDist    = 0.0;
        bool  doTrace    = false;

        if (traceChosen)
        {
            traceChosen = false;
            traceIdx    = chosen;
            traceRad    = chosenRadiance * (shadowedWeight / chosenWeight);
            traceUnocc  = unoccluded;
            doTrace     = true;
        }
        else if (exactLightMask != 0u || exactCamera)
        {
            if (exactLightMask != 0u)
            {
                traceIdx        = findLSB(exactLightMask);
                exactLightMask &= exactLightMask - 1u;
            }
            else
            {
                traceIdx    = sceneLights;
                exactCamera = false;
            }
            SceneLight light = traceIdx == sceneLights ? sceneUbo.cameraLight : sceneUbo.lights[traceIdx];
            vec3       direction;
            float      distanceToLight;
            vec3       incoming = EvaluateLight(light, hit.position, direction, distanceToLight);
            float      cosine   = max(dot(normal, direction), 0.0);
            vec3       response = diffuseWeight / HYBRID_PI;
#ifdef NATIVE_GLOSSY_CACHE
            bool localLight = int(light.directionType.w) != 0;
            response += GlossyHitLightBRDF(normal, specular, direction, cosine, distanceToLight, localLight, footprint);
#endif
            traceRad = incoming * cosine * response;
            doTrace  = true;
        }
#ifdef NATIVE_GLOSSY_CACHE
        else if (wantSources)
        {
            if (sourceIdx >= int(ZEN_ENVIRONMENT_MAX_SOURCES))
            {
                wantSources = false;
            }
            else
            {
                vec4 srcDir = sourceLights[2 * sourceIdx];
                if (srcDir.w <= 0.0)
                {
                    wantSources = false;
                }
                else
                {
                    vec4  srcEnergy   = sourceLights[2 * sourceIdx + 1];
                    vec3  direction   = srcDir.xyz;
                    vec3  incoming    = srcEnergy.rgb;
                    float sourceAlpha = srcEnergy.w;
                    ++sourceIdx;
                    float cosine = max(dot(normal, direction), 0.0);
                    if (cosine > 0.0 && dot(hit.normal, direction) > 0.0 && any(greaterThan(incoming, vec3(0))))
                    {
                        float alpha      = min(sqrt(srcBaseAlphaSq + sourceAlpha * sourceAlpha), 1.0);
                        vec3  halfVector = normalize(srcView + direction);
                        vec3  response   = F_Schlick(specular.rgb, 1.0, dot(srcView, halfVector))
                                         * BRDF_specularGGX(alpha, cosine, srcNV, clamp(dot(normal, halfVector), 0.0, 1.0));
                        vec3 radiance = incoming * cosine * response;
                        if (dot(radiance, vec3(0.2126, 0.7152, 0.0722)) > 1e-4)
                        {
                            isSource  = true;
                            traceRad  = radiance;
                            rayOrigin = HybridTraceOrigin(hit.position, hit.normal, 0.0);
                            rayDir    = direction;
                            rayDist   = 1e20;
                            doTrace   = true;
                        }
                    }
                }
            }
        }
#endif
        if (doTrace)
        {
            vec3 visibility = vec3(1.0);
#ifdef HYBRID_FIELD_TRAVERSAL
#    ifndef HYBRID_ABLATE_SHADOW
            if (!isSource)
            {
                SceneLight light = traceIdx == sceneLights ? sceneUbo.cameraLight : sceneUbo.lights[traceIdx];
                visibility       = vec3(NativeFieldVisibility(hit.position, hit.normal, light));
            }
#    endif
#else
            bool runRay = isSource;
#    ifndef HYBRID_ABLATE_SHADOW
            if (!isSource)
            {
                SceneLight light = traceIdx == sceneLights ? sceneUbo.cameraLight : sceneUbo.lights[traceIdx];
                vec3       lDir;
                float      lDist;
                EvaluateLight(light, hit.position, lDir, lDist);
                rayOrigin = HardwareLightRayOrigin(hit.position, hit.normal, light, lDir, lDist);
                rayDir    = lDir;
                rayDist   = lDist;
                runRay    = rayDist > 0.0;
            }
#    endif
            if (runRay)
            {
                visibility = HardwareRayTransmittance(rayOrigin, rayDir, rayDist);
            }
#endif
            result += traceRad * (visibility - traceUnocc);
        }
    }
    return result;
}
// Irradiance/pi from analytic lights and, at a path endpoint, visible sky.
vec3 SampledHitDiffuse(HybridRayResult hit, vec3 normal, uint seed, bool includeSky)
{
    vec3 diffuse = SampledHitLights(hit, normal, seed, false, vec3(1), vec4(0), vec3(0));
#ifndef HYBRID_NO_GUIDE
#    ifdef HYBRID_COUNT_RAYS
    issuedRayPurpose = 2u;
#    endif
    float skyScale = sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y;
    if (includeSky && skyScale > 0.0)
    {
        // Independent counter dimensions avoid correlating the secondary light direction with
        // the primary bounce direction. The seed changes for each ray and successful frame.
        vec3 u =
            vec3(uvec3(HybridHash(seed ^ 0xa511e9b3u), HybridHash(seed ^ 0x63d83595u), HybridHash(seed ^ 0x9e3779b9u)) >> 8)
            / 16777216.0;
        float pdf;
#    ifdef HYBRID_FIELD_TRAVERSAL
        vec3 direction = HybridCosineSample(normal, u.xy, pdf);
#    else
        vec3 direction = HybridSkySample(normal, u.xy, u.z < HYBRID_ENVIRONMENT_SHARE, pdf);
#    endif
        float cosine = max(dot(normal, direction), 0.0);
        if (cosine > 0.0 && dot(hit.normal, direction) > 0.0 && pdf > 0.0)
        {
            vec3 origin = HybridTraceOrigin(hit.position, hit.normal, 0.0);
#    ifdef HYBRID_FIELD_TRAVERSAL
            HybridRayResult skyHit           = NativeTraceRay(hit.position, hit.normal, direction, 1e20, false);
            vec3            skyTransmittance = skyHit.valid && !skyHit.hit ? vec3(1.0) : vec3(0.0);
#    else
            vec3 skyTransmittance = HardwareRayTransmittance(origin, direction, 1e20);
#    endif
            if (any(greaterThan(skyTransmittance, vec3(0.0))))
            {
                diffuse += textureLod(coneEnvironmentMap, EnvironmentDirection(direction), 0).rgb * skyTransmittance
                         * (skyScale * cosine / (HYBRID_PI * pdf));
            }
        }
    }
#endif
    return diffuse;
}
// Lighting at a world-cache miss, which stands in for the cell's records and takes their bound.
vec3 WorldMissDiffuse(HybridRayResult hit, vec3 normal, uint seed)
{
    return WorldBoundRecord(SampledHitDiffuse(hit, normal, seed, false));
}
#endif
