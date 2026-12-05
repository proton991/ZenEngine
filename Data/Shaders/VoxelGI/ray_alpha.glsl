#include "gi_common.glsl"
#include "scene_ray_inputs.glsl"
#if defined(RAY_ALPHA_RADIANCE) || defined(RAY_ALPHA_RADIANCE_COUNTS)
#    include "ray_radiance_payload.glsl"
layout(location = 0) rayPayloadInEXT HybridRadiancePayload hitPayload;
#elif defined(RAY_ALPHA_TRIANGLE)
layout(location = 0) rayPayloadInEXT uvec4 occluderTriangle;
#else
#    include "ray_shadow_payload.glsl"
layout(location = 1) rayPayloadInEXT RayShadowPayload shadowPayload;
#endif
hitAttributeEXT vec2 barycentrics;
void                 main()
{
    uvec4 triangle = RayTriangle(gl_InstanceCustomIndexEXT, gl_GeometryIndexEXT, gl_PrimitiveID);
#if defined(RAY_ALPHA_RADIANCE) || defined(RAY_ALPHA_RADIANCE_COUNTS)
#    ifdef RAY_ALPHA_RADIANCE_COUNTS
    ++hitPayload.candidates[hitPayload.primaryFeature];
#    endif
    if (!RayCandidateAccepted(triangle, barycentrics))
    {
        ignoreIntersectionEXT;
    }
#elif defined(RAY_ALPHA_TRIANGLE)
    if (!RayCandidateHardOpaque(triangle))
    {
        ignoreIntersectionEXT;
    }
#else
#    ifdef RAY_ALPHA_SHADOW_COUNTS
    shadowPayload.state += 2u;
#    endif
    if (RayAccumulateShadowCandidate(triangle, barycentrics, gl_WorldRayDirectionEXT, gl_HitTEXT, shadowPayload.transmittance,
                                     shadowPayload.opticalDepth, shadowPayload.openSigma))
    {
        terminateRayEXT;
    }
    ignoreIntersectionEXT;
#endif
}
