#ifndef ZEN_RAY_SHADOW
#define ZEN_RAY_SHADOW
#include "hybrid_ray_counts.glsl"
#include "scene_ray_inputs.glsl"
#include "hardware_visibility.glsl"
#include "ray_shadow_payload.glsl"
#include "Graphics/Shared/RayMasks.h"
// Plain tracing clears the low state bit on a miss. Hit-object traversal reads the hit directly;
// both paths accumulate RGB transmittance across non-opaque any-hit invocations identically.
layout(location = 1) rayPayloadEXT RayShadowPayload shadowPayload;
#ifndef RAY_SHADOW_MISS
#    define RAY_SHADOW_MISS 0u
#endif
#ifndef RAY_SHADOW_HIT
#    define RAY_SHADOW_HIT 0u
#endif
// Trace a finite segment already clipped by HardwareRayInterval.
vec3 TraceHardwareRayTransmittance(vec3 origin, vec3 direction, float end)
{
#ifdef HYBRID_COUNT_RAYS
    ++issuedHardwareRays[issuedRayFeature];
    ++traceBreakdown[issuedRayPurpose != 0u ? issuedRayPurpose : (issuedRayFeature == 3u ? 3u : 0u)];
#endif
    shadowPayload.transmittance = vec3(1.0);
    shadowPayload.opticalDepth  = vec3(0.0);
    shadowPayload.openSigma     = vec3(0.0);
    shadowPayload.state         = 1u;
    bool occluded               = false;
    // Light fixtures (sg::SubMesh::castsShadows) never block visibility.
#if defined(ZEN_INVOCATION_REORDER_EXT) || defined(ZEN_INVOCATION_REORDER_NV)
    // Visibility needs no closest-hit or miss shader execution.
    ZenHitObject hit;
    ZenTraceHit(hit, sceneAccelerationStructure, gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsSkipClosestHitShaderEXT,
                ZEN_RAY_MASK_SHADOW_CASTER, RAY_SHADOW_HIT, 0u, RAY_SHADOW_MISS, origin, 0.0, direction, end, 1);
#    ifdef ZEN_REORDER_VISIBILITY
    // ReSTIR's reservoir processing benefits from coherent visibility results.
    ZenReorderHit(hit);
#    endif
    occluded = ZenHitIsHit(hit);
#else
    ZenTraceRay(sceneAccelerationStructure, gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsSkipClosestHitShaderEXT,
                ZEN_RAY_MASK_SHADOW_CASTER, RAY_SHADOW_HIT, 0u, RAY_SHADOW_MISS, origin, 0.0, direction, end, 1);
    occluded = (shadowPayload.state & 1u) != 0u;
#endif
#ifdef HYBRID_COUNT_RAYS
    hardwareCandidates[issuedRayFeature] += shadowPayload.state >> 1u;
#endif
    return occluded
             ? vec3(0.0)
             : RayFinalizeTransmittance(shadowPayload.transmittance, shadowPayload.opticalDepth, shadowPayload.openSigma, end);
}

vec3 HardwareRayTransmittance(vec3 origin, vec3 direction, float maximumDistance)
{
    float end;
    vec3  transmittance = vec3(1.0);
    if (HardwareRayInterval(origin, direction, maximumDistance, end))
    {
        transmittance = TraceHardwareRayTransmittance(origin, direction, end);
    }
    return transmittance;
}

bool HardwareOccluded(vec3 origin, vec3 direction, float maximumDistance)
{
    return all(lessThanEqual(HardwareRayTransmittance(origin, direction, maximumDistance), vec3(0.0)));
}
#endif
