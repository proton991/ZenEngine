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
#ifdef NATIVE_GLOSSY_CACHE
    uint flags        = hitPayload.skipNormalMap;
    bool sampledLocal = (flags & kGlossySampleLocalLights) != 0u;
    bool sampledRough = (flags & kGlossySampledRough) != 0u;
    bool centerCone   = !sampledRough && (flags & kGlossyDirectCone) != 0u;
    resolveLocal      = exactLights && sampledRough && worldCache.lightCount.x != 0u && any(greaterThan(specular.rgb, vec3(0)));
    vec3 irradiance = vec3(0), localSpecular = vec3(0);
    vec3 chosenIncident = vec3(0), chosenLocal = vec3(0);
#endif
    // A single visibility reservoir serves diffuse hits and the local-light control variate.
    // The deterministic direct cone evaluates its requested shadowed lights individually.
    uint  stream         = HybridHash(seed ^ 0x2c1b3c6du);
    float shadowedWeight = 0.0, chosenWeight = 0.0;
    int   chosen         = -1;
    vec3  chosenRadiance = vec3(0);
    int   lightCount     = (int(sceneUbo.lightInfo.x) + 1) * int(gi.lighting.x);
#ifdef HYBRID_ABLATE_LIGHTS
    lightCount = min(lightCount, 1);
#endif
    for (int i = 0; i < lightCount; ++i)
    {
        SceneLight light = i == int(sceneUbo.lightInfo.x) ? sceneUbo.cameraLight : sceneUbo.lights[i];
        vec3       direction;
        float      distanceToLight;
        vec3       incoming = EvaluateLight(light, hit.position, direction, distanceToLight);
        float      cosine   = max(dot(normal, direction), 0.0);
        if (cosine > 0.0 && dot(hit.normal, direction) > 0.0 && any(greaterThan(incoming, vec3(0))))
        {
            vec3 response = diffuseWeight / HYBRID_PI;
#ifdef NATIVE_GLOSSY_CACHE
            vec3  localResponse = vec3(0);
            vec3  view          = -gl_WorldRayDirectionEXT;
            float nv            = dot(normal, view);
            bool  localLight    = int(light.directionType.w) != 0;
            if ((!sampledLocal || localLight) && (!centerCone || !localLight) && nv > 0.0
                && any(greaterThan(specular.rgb, vec3(0))))
            {
                vec3  halfVector = normalize(view + direction);
                float alpha      = specular.a * specular.a;
                if (sampledLocal || (flags & (kGlossyDirectCone | kGlossyMirrorEndpoint)) != 0u)
                {
                    float roughness     = unpackUnorm4x8(flags).z;
                    float travelled     = gl_HitTEXT + (centerCone ? uintBitsToFloat(hitPayload.seed) : 0.0);
                    float receiverAlpha = roughness * roughness;
                    // The VNDF sample already integrates the receiver lobe. At a finite
                    // source the secondary half-vector also varies across its projected footprint.
                    float coneAlpha =
                        (sampledLocal ? 0.0 : receiverAlpha) + receiverAlpha * travelled / max(distanceToLight, 1e-6);
                    alpha = min(length(vec2(alpha, coneAlpha)), 1.0);
                }
                vec3 brdf = F_Schlick(specular.rgb, 1.0, dot(view, halfVector))
                          * BRDF_specularGGX(alpha, cosine, nv, clamp(dot(normal, halfVector), 0.0, 1.0));
                if (resolveLocal && localLight)
                {
                    localResponse = brdf;
                }
                else
                {
                    response += brdf;
                }
            }
#endif
            vec3 incident = incoming * cosine;
            vec3 radiance = incident * response;
            bool shadowed = gi.limits.z > 0.5 && (i == int(sceneUbo.lightInfo.x) || light.coneShadow.z > 0.0);
#ifdef NATIVE_GLOSSY_CACHE
            if (resolveLocal)
            {
                // A certified opaque blocker has zero weight in both integrals.
                if (shadowed && HitLightOccluded(hit, light, i))
                {
                    continue;
                }
                irradiance    += incident / HYBRID_PI;
                localSpecular += incident * localResponse;
                result        += radiance;
            }
#endif
            if (shadowed)
            {
                float weight = dot(resolveLocal ? incident : radiance, vec3(0.2126, 0.7152, 0.0722));
                if (exactLights && !resolveLocal)
                {
                    // Skip shadow queries for distant negligible lights below display precision.
                    if (weight > 1e-4)
                    {
                        result += radiance * HitDiffuseVisibility(hit, light, i);
                    }
                }
                else
                {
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
    if (chosen >= 0)
    {
        SceneLight light      = chosen == int(sceneUbo.lightInfo.x) ? sceneUbo.cameraLight : sceneUbo.lights[chosen];
        vec3       unoccluded = vec3(0);
#ifdef NATIVE_GLOSSY_CACHE
        if (resolveLocal)
        {
            chosenRadiance += chosenIncident * (chosenLocal - meanResponse / HYBRID_PI);
            unoccluded      = vec3(1);
        }
#endif
        if (any(notEqual(chosenRadiance, vec3(0))))
        {
            vec3 visibility  = HitDiffuseVisibility(hit, light, chosen);
            result          += chosenRadiance * (shadowedWeight / chosenWeight) * (visibility - unoccluded);
        }
    }
#ifdef NATIVE_GLOSSY_CACHE
    // Separated compact HDR environment sources (e.g. sun) act as distant directional lights on the
    // deterministic secondary direct cone so rough glossy receivers reflect them without 1-spp caustics.
    if ((hitPayload.skipNormalMap & (kGlossyDirectCone | kGlossyResidualSky)) == (kGlossyDirectCone | kGlossyResidualSky)
        && gi.lighting.y > 0.0 && any(greaterThan(specular.rgb, vec3(0))))
    {
        vec3  view = -gl_WorldRayDirectionEXT;
        float nv   = dot(normal, view);
        if (nv > 0.0)
        {
            float receiverRoughness = unpackUnorm4x8(hitPayload.skipNormalMap).z;
            float hitAlpha          = specular.a * specular.a;
            float coneAlpha         = receiverRoughness * receiverRoughness;
            float baseAlphaSq       = hitAlpha * hitAlpha + coneAlpha * coneAlpha;
            for (int source = 0; source < int(ZEN_ENVIRONMENT_MAX_SOURCES); ++source)
            {
                vec4 srcDir = sourceLights[2 * source];
                if (srcDir.w <= 0.0)
                {
                    break;
                }
                vec4  srcEnergy   = sourceLights[2 * source + 1];
                vec3  direction   = srcDir.xyz;
                vec3  incoming    = srcEnergy.rgb;
                float sourceAlpha = srcEnergy.w;
                float cosine      = max(dot(normal, direction), 0.0);
                if (cosine > 0.0 && dot(hit.normal, direction) > 0.0 && any(greaterThan(incoming, vec3(0))))
                {
                    float alpha      = min(sqrt(baseAlphaSq + sourceAlpha * sourceAlpha), 1.0);
                    vec3  halfVector = normalize(view + direction);
                    vec3  response   = F_Schlick(specular.rgb, 1.0, dot(view, halfVector))
                                     * BRDF_specularGGX(alpha, cosine, nv, clamp(dot(normal, halfVector), 0.0, 1.0));
                    vec3 radiance = incoming * cosine * response;
                    if (dot(radiance, vec3(0.2126, 0.7152, 0.0722)) > 1e-4)
                    {
                        vec3 origin = HybridTraceOrigin(hit.position, hit.normal, 0.0);
                        result     += radiance * HardwareRayTransmittance(origin, direction, 1e20);
                    }
                }
            }
        }
    }
#endif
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
