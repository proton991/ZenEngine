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
    // The terminal diffuse hit uses the same two cosine/sky strata as the preceding diffuse bounce.
    const uint count      = 2u;
    bool       hasSources = environmentSourceCount > 0u && environmentRows[ZEN_ENVIRONMENT_IMPORTANCE_ROWS] > 0.0;
    uint       skyCount   = hasSources ? count / 2u : 0u;
    float      skyShare   = float(skyCount) / float(count);
    for (uint i = 0u; i < count; ++i)
    {
        bool  environment = i < skyCount;
        uint  j           = environment ? i : i - skyCount;
        vec2  u = vec2((float(j) + 0.5) / float(environment ? skyCount : count - skyCount), fract(float(j) * 0.618034 + 0.25));
        float pdf;
        vec3  direction;
        if (environment)
        {
            direction = SampleEnvironment(u, pdf);
            pdf       = skyShare * pdf + (1.0 - skyShare) * max(dot(normal, direction), 0.0) / HYBRID_PI;
        }
        else
        {
            direction = HybridCosineSample(normal, u, pdf);
            if (skyShare > 0.0)
            {
                pdf = (1.0 - skyShare) * pdf + skyShare * EnvironmentPDF(direction);
            }
        }
        float cosine = dot(normal, direction);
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
// Match the cache's first-segment sky event, including alpha masks. A path that
// meets a dielectric belongs to the cached multi-interface transport.
float GlossyDirectSkyVisibility(vec3 origin, vec3 direction)
{
    float visible = 1.0;
#ifdef GLOSSY_RAY_QUERY
    rayQueryEXT query;
    if (HardwareTraverse(query, origin, direction, 1e20, false, ZEN_RAY_MASK_ALL))
    {
        visible = float(rayQueryGetIntersectionTypeEXT(query, true) != gl_RayQueryCommittedIntersectionTriangleEXT);
    }
#else
    float end;
    if (HardwareRayInterval(origin, direction, 1e20, end))
    {
        shadowPayload.state = 1u;
        // Use the radiance any-hit group for surface acceptance, and the
        // visibility miss group to report escape without shading an endpoint.
        traceRayEXT(sceneAccelerationStructure, gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsSkipClosestHitShaderEXT,
                    ZEN_RAY_MASK_ALL, 0u, 0u, RAY_SHADOW_MISS, origin, 0.0, direction, end, 1);
        visible = float((shadowPayload.state & 1u) == 0u);
    }
#endif
    return visible;
}
vec3 GlossyHitLighting(HybridRayResult hit,
                       vec3            normal,
                       uint            seed,
                       vec3            diffuseWeight,
                       vec4            specular,
                       bool            returnLobe,
                       vec3            cachedDiffuse,
                       vec3            cachedDirect)
{
    bool sampledRough = (hitPayload.skipNormalMap & kGlossySampledRough) != 0u;
    // The paired cone integrates distant sources and the supported part of finite highlights.
    // The sampled endpoint supplies the complementary local-light contribution.
    bool  evaluateLights = !sampledRough || (hitPayload.skipNormalMap & kGlossyDirectCone) != 0u
                        || ((hitPayload.skipNormalMap & (kGlossySampleLocalLights | kGlossyPairedDirect)) != 0u && worldCache.lightCount.x != 0u);
    vec3  result  = evaluateLights ? SampledHitLights(hit, normal, seed, true, diffuseWeight, specular, cachedDirect) : vec3(0);
    float sky     = sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y;
    bool  diffuse = any(greaterThan(diffuseWeight, vec3(0)));
    vec3  view = -RAY_WORLD_DIRECTION;
    float nv   = dot(normal, view);
    if (any(greaterThan(specular.rgb, vec3(0))))
    {
        vec3 specNormal = normal;
        if (nv < 1e-3)
        {
            vec3  lifted = normal + view * (1e-3 - nv);
            float lenSq  = dot(lifted, lifted);
            specNormal   = lenSq > 1e-12 ? lifted * inversesqrt(lenSq) : hit.normal;
            nv           = 1e-3;
        }
        vec2  brdf    = textureLod(secondaryBRDFMap, vec2(min(nv, 1.0), specular.a), 0.0).rg;
        vec3  single  = specular.rgb * brdf.x + brdf.y;
        float escaped = max(1.0 - brdf.x - brdf.y, 0.0);
        vec3  average = specular.rgb + (vec3(1.0) - specular.rgb) / 21.0;
        vec3  response =
            clamp(single + escaped * single * average / max(vec3(1.0) - average * escaped, vec3(1e-6)), vec3(0.0), vec3(1.0));
        float maxResponse       = max(response.r, max(response.g, response.b));
        float maxF0             = max(specular.r, max(specular.g, specular.b));
        bool  deferMirrorBounce = returnLobe && !sampledRough;
        bool  deferRoughBounce  = returnLobe && sampledRough && specular.a < 0.35 && maxResponse >= 0.15;
        if (deferMirrorBounce)
        {
            // Evaluate smooth and metallic responses with their own lobe. Broad dielectric
            // specular shares the diffuse quadrature at the same secondary hit.
            if (specular.a < 0.4 || maxResponse >= 0.15)
            {
                hitPayload.reflectedLobe =
                    uvec2(packUnorm2x16(EncodeGBufferNormal(specNormal)), packUnorm4x8(vec4(response, specular.a)));
            }
            else if (diffuse)
            {
                diffuseWeight += response;
            }
        }
        else if (deferRoughBounce)
        {
            // Rough receivers run a single convolved second-bounce ray in GlossyReflectedRough so
            // occluded glossy-on-glossy bounces (e.g. metal spheres in rough tiles) see true hit radiance.
            hitPayload.reflectedLobe =
                uvec2(packUnorm2x16(EncodeGBufferNormal(specNormal)), packUnorm4x8(vec4(response, specular.a)));
        }
        else if (sampledRough && specular.a >= 0.5 && maxF0 < 0.1)
        {
            // Match UE5 Lumen's rough-hit specular approximation: rough matte dielectrics reuse the
            // hemisphere-integrated world-cache irradiance instead of tracing an extra env visibility ray.
            result += response * cachedDiffuse;
        }
        else
        {
            bool residualSky = sampledRough && (hitPayload.skipNormalMap & kGlossyResidualSky) != 0u;
            vec3 direction;
            if (residualSky && specular.a >= 0.06)
            {
                vec2 u    = vec2(uvec2(HybridHash(seed ^ 0x68bc21ebu), HybridHash(seed ^ 0x02e5be93u)) >> 8) / 16777216.0;
                direction = HybridGGXSample(specNormal, view, specular.a, u);
                float nl  = dot(specNormal, direction);
                if (nl <= 0.0)
                {
                    direction -= 2.0 * nl * specNormal;
                }
                direction = HybridClampReflectionDirection(direction, hit.normal);
            }
            else
            {
                direction = HybridClampReflectionDirection(reflect(-view, specNormal), hit.normal);
            }
            vec3 envSpec      = vec3(0.0);
            bool inSourceTile = false;
            if (residualSky)
            {
                vec3 cubeDirection = EnvironmentDirection(direction);
                inSourceTile       = EnvironmentCubeDirectionIsSource(cubeDirection);
                if (!inSourceTile && sky > 0.0)
                {
                    float receiverRoughness = unpackUnorm4x8(hitPayload.skipNormalMap).z;
                    float safeRough         = GlossyResidualSkySafeRoughness(direction, receiverRoughness);
                    float safeLod           = safeRough * float(textureQueryLevels(coneEnvironmentMap) - 1);
                    envSpec                 = response * sky * textureLod(coneEnvironmentMap, cubeDirection, safeLod).rgb;
                }
            }
            else if (sky > 0.0)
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
                envSpec = response * sky * MaterialEnvironment(direction, envRoughness);
            }
            vec3 skyT = vec3(0);
            if (dot(envSpec, vec3(0.2126, 0.7152, 0.0722)) > 1e-4
                || (inSourceTile && any(greaterThan(cachedDiffuse, vec3(1e-4)))))
            {
                vec3 origin  = HybridTraceOrigin(hit.position, hit.normal, 0.0);
                skyT         = HardwareRayTransmittance(origin, direction, 1e20);
                result      += envSpec * skyT;
            }
            vec3 occluded = max(vec3(1.0) - skyT, vec3(0.0));
            if (sampledRough && any(greaterThan(occluded, vec3(0.0))))
            {
                result += response * occluded * cachedDiffuse;
            }
        }
    }
    if (diffuse)
    {
        vec4  source       = (hitPayload.skipNormalMap & kGlossyResidualSky) != 0u ? sourceLights[0] : vec4(0);
        float sourceCosine = WORLD_HAS_SKY_SOURCE && source.w > 0.0 ? max(dot(normal, source.xyz), 0.0) : 0.0;
        vec4  indirect     = WorldLookupFilteredIndirect(hit.position, hit.normal, normal, true, sourceCosine);
        if (sourceCosine > 0.0 && indirect.a > 0.0 && dot(hit.normal, source.xyz) > 0.0)
        {
            vec3  origin      = HybridTraceOrigin(hit.position, hit.normal, 0.0);
            float visibility  = GlossyDirectSkyVisibility(origin, source.xyz);
            indirect.rgb     += indirect.a * visibility * sourceLights[1].rgb * (sourceCosine / HYBRID_PI);
        }
        result              += diffuseWeight * indirect.rgb;
        vec3 residualWeight  = diffuseWeight * max(1.0 - indirect.a, 0.0);
        if (returnLobe)
        {
            hitPayload.continuationTransmittance = residualWeight;
            if (hitPayload.reflectedLobe.y == 0u)
            {
                hitPayload.reflectedLobe.x = packUnorm2x16(EncodeGBufferNormal(normal));
            }
        }
        else if (sky > 0.0)
        {
            vec3 origin  = HybridTraceOrigin(hit.position, hit.normal, 0.0);
            result      += residualWeight * sky * GlossyHitDiffuseSky(hit, normal, origin);
        }
    }
    return result;
}
