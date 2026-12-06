#ifndef ZEN_SAMPLED_HIT_DIFFUSE
#define ZEN_SAMPLED_HIT_DIFFUSE
#include "world_record_bound.glsl"
vec3 HitDiffuseVisibility(HybridRayResult hit, SceneLight light, int index)
{
    vec3 visibility = vec3(1.0);
#ifndef HYBRID_ABLATE_SHADOW
    bool occluded = false;
#    ifdef ZEN_LIGHT_OCCLUDERS
    occluded =
        CachedLightOccluded(index == int(sceneUbo.lightInfo.x) ? MAX_SCENE_LIGHTS : index, hit.position, hit.normal, light);
#    endif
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
#endif
vec3 SampledHitLights(HybridRayResult hit, vec3 normal, uint seed, bool exactLights, vec3 diffuseWeight, vec4 specular)
{
    vec3 result = vec3(0);
    // Lights without a visibility query are summed exactly. Lights that need one share a single
    // RT shadow query: a weighted reservoir picks one in proportion to its unshadowed luminance,
    // and its visible contribution is divided by that probability. The estimate is unbiased,
    // costs one query whatever the light count, and is exact when a single light reaches the hit.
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
            vec3  view = -gl_WorldRayDirectionEXT;
            float nv   = dot(normal, view);
            if (nv > 0.0 && any(greaterThan(specular.rgb, vec3(0))))
            {
                vec3  halfVector = normalize(view + direction);
                float alpha      = specular.a * specular.a;
                if ((hitPayload.skipNormalMap & kGlossyDirectCone) != 0u)
                {
                    float roughness = unpackUnorm4x8(hitPayload.skipNormalMap).z;
                    float prior     = (hitPayload.skipNormalMap & kGlossySampledRough) == 0u ? uintBitsToFloat(hitPayload.seed) : 0.0;
                    float travelled = gl_HitTEXT + prior;
                    float coneAlpha = roughness * roughness * (1.0 + travelled / max(distanceToLight, 1e-6));
                    // Combine the angular widths of the receiver and secondary GGX
                    // distribution. At a local light the footprint grows with path length.
                    alpha = min(sqrt(alpha * alpha + coneAlpha * coneAlpha), 1.0);
                }
                response += F_Schlick(specular.rgb, 1.0, dot(view, halfVector))
                          * BRDF_specularGGX(alpha, cosine, nv, clamp(dot(normal, halfVector), 0.0, 1.0));
            }
#endif
            vec3 radiance = incoming * cosine * response;
            if (gi.limits.z > 0.5 && (i == int(sceneUbo.lightInfo.x) || light.coneShadow.z > 0.0))
            {
                float weight = dot(radiance, vec3(0.2126, 0.7152, 0.0722));
                if (exactLights)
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
                    }
                }
            }
            else
            {
                result += radiance;
            }
        }
    }
    if (chosen >= 0)
    {
        SceneLight light  = chosen == int(sceneUbo.lightInfo.x) ? sceneUbo.cameraLight : sceneUbo.lights[chosen];
        result           += chosenRadiance * (shadowedWeight / chosenWeight) * HitDiffuseVisibility(hit, light, chosen);
    }
    return result;
}
// Irradiance/pi from analytic lights and, at a path endpoint, visible sky.
vec3 SampledHitDiffuse(HybridRayResult hit, vec3 normal, uint seed, bool includeSky)
{
    vec3 diffuse = SampledHitLights(hit, normal, seed, false, vec3(1), vec4(0));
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
