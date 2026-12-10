#ifndef ZEN_RAY_LAYER_TRANSPORT
#define ZEN_RAY_LAYER_TRANSPORT
#include "../Common/gbuffer.glsl"
struct RayLayer
{
    vec3 position;
    vec3 normal;
    vec3 opticalNormal;
    vec3 transmission;
    uint material;
    uint crossing;
};
RayLayer ReadRayLayer(HybridRayResult hit, vec3 direction, uint seed, out vec3 radiance)
{
#ifdef HYBRID_RAY_PIPELINE
    radiance     = hitPayload.radiance;
    vec3 optical = hitPayload.continuation >= kRadianceEnter ? DecodeGBufferNormal(unpackUnorm2x16(hitPayload.reflectedLobe.x))
                                                             : hit.normal;
    return RayLayer(hit.position, hit.normal, optical, hitPayload.continuationTransmittance, hitPayload.material,
                    hitPayload.continuation);
#else
    float coverage;
    vec3  transmittance;
    bool  continues = RayLayerContinuation(hit.triangle, hit.barycentrics, direction, coverage, transmittance);
    uint  crossing  = RayLayerCrossing(continues, coverage, hit.triangle, direction);
#    ifdef GLOSSY_RAY_QUERY
    hitPayload.continuation              = crossing;
    hitPayload.continuationTransmittance = crossing == 0u ? vec3(0.0) : transmittance;
#    endif
    radiance        = HardwareHitRadiance(hit, seed) * coverage;
    vec3 optical    = crossing >= kRadianceEnter ? RayInterfaceNormal(hit, direction) : hit.normal;
    return RayLayer(hit.position, hit.normal, optical, transmittance, hit.triangle.z, crossing);
#endif
}
#include "ray_optical_interface.glsl"
// Continue from the common first intersection. Thin panes and alpha coverage keep their
// straight transmitted ray. A fully covered solid interface changes the optical medium.
vec3 TraceOpticalLayers(RayLayer layer,
                        vec3     direction,
                        float    firstDistance,
                        uint     seed,
                        float    surfaceScale,
                        float    skyScale,
                        float    skyLod,
                        bool     residualSky,
                        int      channel,
                        out bool dispersive)
{
    vec3           radiance = vec3(0);
    vec3           weight   = vec3(1);
    RayMediumState media;
    if (kTraceSolidMedia)
    {
        BeginRayMedia(media);
    }
    dispersive = false;
#ifdef ZEN_GLOSSY_REFLECTION
    float travelled = firstDistance;
#endif
    for (uint i = 0u; i < kRayContinuationLimit; ++i)
    {
        bool reflected =
            AdvanceRayInterface(layer.crossing, layer.material, layer.opticalNormal, layer.normal, layer.transmission,
                                i == 0u ? firstDistance : 0.0, channel, media, direction, weight, dispersive);
        if (all(lessThanEqual(weight, vec3(1e-4))))
        {
            break;
        }
        vec3 origin   = HybridTraceOrigin(layer.position, reflected ? layer.normal : -layer.normal, 0.0);
        uint nextSeed = seed ^ ((i + 1u) * 0x9e3779b9u);
#if defined(HYBRID_RAY_PIPELINE) || defined(GLOSSY_RAY_QUERY)
#    ifdef ZEN_GLOSSY_REFLECTION
        bool directConeOnly = (rayShading.y & (kGlossyDirectCone | kGlossySampledRough)) == kGlossyDirectCone;
        rayShading.x        = directConeOnly ? floatBitsToUint(travelled) : nextSeed;
#    else
        rayShading.x = nextSeed;
#    endif
#endif
#ifdef GLOSSY_RAY_QUERY
        HybridRayResult hit = GlossyQueryTrace(origin, direction);
#else
        HybridRayResult hit = HardwareTraceRay(origin, direction, 1e20, true);
#endif
        if (!hit.hit)
        {
            if (hit.valid && skyScale > 0.0)
            {
                vec3 cubeDirection = EnvironmentDirection(direction);
#ifdef ZEN_ENVIRONMENT_SAMPLING
                if (!residualSky || !EnvironmentCubeDirectionIsSource(cubeDirection))
#endif
                {
                    radiance += weight * textureLod(coneEnvironmentMap, cubeDirection, skyLod).rgb * skyScale;
                }
            }
            break;
        }
        float segment = length(hit.position - layer.position);
#ifdef ZEN_GLOSSY_REFLECTION
        travelled += segment;
#endif
        if (kTraceSolidMedia)
        {
            weight *= RayMediumAttenuation(media.materials[media.depth], segment);
        }
        vec3 nextRadiance;
        layer     = ReadRayLayer(hit, direction, nextSeed, nextRadiance);
        radiance += weight * nextRadiance * surfaceScale;
        if (layer.crossing == 0u)
        {
            break;
        }
    }
    return radiance;
}

vec3 TransmittedHitRadiance(RayLayer first,
                            vec3     direction,
                            float    firstDistance,
                            uint     seed,
                            float    surfaceScale,
                            float    skyScale,
                            float    skyLod,
                            bool     residualSky)
{
#if defined(HYBRID_RAY_PIPELINE) || defined(GLOSSY_RAY_QUERY)
    uint firstFlags = hitPayload.skipNormalMap;
    uint firstSeed  = rayShading.x;
#endif
    bool dispersive;
    vec3 result =
        TraceOpticalLayers(first, direction, firstDistance, seed, surfaceScale, skyScale, skyLod, residualSky, 1, dispersive);
    if (kTraceSolidMedia && dispersive)
    {
        // All wavelengths share the first hit. Only dispersive paths require separate continuations.
        for (int pass = 0; pass < 2; ++pass)
        {
            bool unused;
            vec3 ch = TraceOpticalLayers(first, direction, firstDistance, seed, surfaceScale, skyScale, skyLod, residualSky,
                                         pass == 0 ? 0 : 2, unused);
            if (pass == 0)
            {
                result.r = ch.r;
            }
            else
            {
                result.b = ch.b;
            }
        }
    }
#if defined(HYBRID_RAY_PIPELINE) || defined(GLOSSY_RAY_QUERY)
    hitPayload.skipNormalMap = firstFlags;
    rayShading.x             = firstSeed;
#endif
    return result;
}

vec3 TransmittedHitRadiance(RayLayer first, vec3 direction, float firstDistance, uint seed, float skyScale)
{
    return TransmittedHitRadiance(first, direction, firstDistance, seed, 1.0, skyScale, 0.0, false);
}
#endif
