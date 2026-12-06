#include "../Common/gbuffer.glsl"
#include "Graphics/Shared/ScreenProbeGI.h"
#include "hybrid_environment_specular.glsl"
layout(set = 1, binding = 6) uniform samplerCube envIrradianceMap;
layout(set = 1, binding = 128) uniform sampler2D secondaryBRDFMap;

// Keep the quadrature attached to the lighting and the hit normal. Changing the mirror pixel
// or frame must not change the apparent lighting on the reflected surface.
vec3 GlossyHitDiffuseSky(HybridRayResult hit, vec3 normal, vec3 origin)
{
    vec3  total = vec3(0), visible = vec3(0);
    vec3  visibleWeight = vec3(0);
    float totalWeight   = 0.0;
    // Stratified 3:1 sky/cosine quadrature (12 primary mirror rays, 4 second-bounce rays).
    uint count    = (hitPayload.skipNormalMap & kGlossyReturnLobe) != 0u ? 12u : 4u;
    uint skyCount = 3u * count / 4u;
    for (uint i = 0u; i < count; ++i)
    {
        // Stratify each proposal separately, keeping HybridSkySample's 3:1 mixture.
        bool  environment = i < skyCount;
        uint  j           = environment ? i : i - skyCount;
        vec2  u = vec2((float(j) + 0.5) / float(environment ? skyCount : count - skyCount), fract(float(j) * 0.618034 + 0.25));
        float pdf;
        vec3  direction = HybridSkySample(normal, u, environment, pdf);
        float cosine    = dot(normal, direction);
        if (cosine > 0.0 && pdf > 0.0)
        {
            vec3 weight  = textureLod(coneEnvironmentMap, EnvironmentDirection(direction), 0.0).rgb * (cosine / pdf);
            total       += weight;
            totalWeight += cosine / pdf;
            if (dot(hit.normal, direction) > 0.0)
            {
                vec3 transmittance  = HardwareRayTransmittance(origin, direction, 1e20);
                visible            += weight * transmittance;
                visibleWeight      += (cosine / pdf) * transmittance;
            }
        }
    }
    // The irradiance map contains the full sky integral. The rays estimate only its visible fraction per channel.
    vec3 visibility =
        mix(visibleWeight / max(totalWeight, 1e-20), visible / max(total, vec3(1e-20)), greaterThan(total, vec3(0)));
    return textureLod(envIrradianceMap, EnvironmentDirection(normal), 0.0).rgb * visibility;
}
vec3 GlossyHitLighting(HybridRayResult hit,
                       vec3            normal,
                       uint            seed,
                       vec3            diffuseWeight,
                       vec4            specular,
                       bool            returnLobe,
                       vec3            cachedDiffuse)
{
    bool sampledRough = (hitPayload.skipNormalMap & kGlossySampledRough) != 0u;
    bool directCone   = (hitPayload.skipNormalMap & kGlossyDirectCone) != 0u;
    // Rough stochastic rays get diffuse from the cache; the direct cone supplies secondary analytic
    // specular outside history. Uncovered rough rays set both flags to evaluate it on the same hit.
    vec3  result = (!sampledRough || directCone) ? SampledHitLights(hit, normal, seed, true, diffuseWeight, specular) : vec3(0);
    float sky    = sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y;
    vec3  skyDiffuse    = vec3(0);
    bool  hasSkyDiffuse = false;
    if (sky > 0.0 && any(greaterThan(diffuseWeight, vec3(0))))
    {
        vec3 origin    = HybridTraceOrigin(hit.position, hit.normal, 0.0);
        skyDiffuse     = GlossyHitDiffuseSky(hit, normal, origin);
        hasSkyDiffuse  = true;
        result        += diffuseWeight * sky * skyDiffuse;
    }
    vec3  view = -gl_WorldRayDirectionEXT;
    float nv   = dot(normal, view);
    if (nv > 0.0 && (returnLobe || sky > 0.0) && any(greaterThan(specular.rgb, vec3(0))))
    {
        vec2  brdf        = textureLod(secondaryBRDFMap, vec2(min(nv, 1.0), specular.a), 0.0).rg;
        vec3  response    = clamp(specular.rgb * brdf.x + brdf.y, vec3(0), vec3(1));
        float maxResponse = max(response.r, max(response.g, response.b));
        float maxF0       = max(specular.r, max(specular.g, specular.b));
        if (returnLobe)
        {
            // Only launch a recursive second-bounce trace for smooth or metallic hits; rough matte
            // dielectrics reuse the hit's diffuse sky estimate instead of launching 4 secondary rays.
            if (specular.a < float(ZEN_GLOSSY_ROUGHNESS_LIMIT) || maxResponse >= 0.15)
            {
                hitPayload.reflectedLobe =
                    uvec2(packUnorm2x16(EncodeGBufferNormal(normal)), packUnorm4x8(vec4(response, specular.a)));
            }
            else if (sky > 0.0 && hasSkyDiffuse)
            {
                result += response * sky * skyDiffuse;
            }
        }
        else if (sampledRough && specular.a >= 0.5 && maxF0 < 0.1)
        {
            // Match UE5 Lumen's rough-hit specular approximation: rough matte dielectrics reuse the
            // hemisphere-integrated world-cache irradiance instead of tracing an extra env visibility ray.
            result += response * cachedDiffuse;
        }
        else
        {
            vec3 direction = reflect(-view, normal);
            if (dot(hit.normal, direction) > 0.0)
            {
                float envRoughness = specular.a;
                if (sampledRough)
                {
                    float receiverRoughness = unpackUnorm4x8(hitPayload.skipNormalMap).z;
                    float hitAlpha          = specular.a * specular.a;
                    float coneAlpha         = receiverRoughness * receiverRoughness;
                    // Convolve the hit's specular lobe with the receiver's GGX footprint, matching
                    // the distant-light limit of SampledHitLights's direct cone.
                    envRoughness = sqrt(min(sqrt(hitAlpha * hitAlpha + coneAlpha * coneAlpha), 1.0));
                }
                vec3 envSpec = response * sky * MaterialEnvironment(direction, envRoughness);
                if (dot(envSpec, vec3(0.2126, 0.7152, 0.0722)) > 1e-4)
                {
                    vec3 origin  = HybridTraceOrigin(hit.position, hit.normal, 0.0);
                    result      += envSpec * HardwareRayTransmittance(origin, direction, 1e20);
                }
            }
        }
    }
    return result;
}
