#ifndef ZEN_HARDWARE_VISIBILITY
#define ZEN_HARDWARE_VISIBILITY
#include "hardware_ray_interval.glsl"
vec3 HardwareRayTransmittance(vec3 origin, vec3 direction, float maximumDistance);
bool HardwareOccluded(vec3 origin, vec3 direction, float maximumDistance);
// Local rays start at the light so enclosing opaque fixtures terminate traversal early.
// Closed-volume entry/exit tracking is direction-symmetric so both orientations produce identical RGB transmittance.
vec3 HardwareLightRayOrigin(vec3 position, vec3 normal, SceneLight light, inout vec3 direction, inout float distanceToLight)
{
    vec3 origin = HybridTraceOrigin(position, dot(normal, direction) >= 0.0 ? normal : -normal, 0.0);
    if (int(light.directionType.w) != 0)
    {
        vec3 delta      = origin - light.positionRange.xyz;
        distanceToLight = length(delta);
        direction       = delta / max(distanceToLight, 1e-20);
        distanceToLight = uintBitsToFloat(floatBitsToUint(distanceToLight) - uint(distanceToLight > 0.0));
        origin          = light.positionRange.xyz;
    }
    return origin;
}

vec3 HardwareLightTransmittance(vec3 position, vec3 normal, SceneLight light)
{
    vec3  direction;
    float distanceToLight;
    EvaluateLight(light, position, direction, distanceToLight);
    vec3 origin = HardwareLightRayOrigin(position, normal, light, direction, distanceToLight);
    return distanceToLight > 0.0 ? HardwareRayTransmittance(origin, direction, distanceToLight) : vec3(1.0);
}

float HardwareLightVisibility(vec3 position, vec3 normal, SceneLight light)
{
    return dot(HardwareLightTransmittance(position, normal, light), vec3(0.2126, 0.7152, 0.0722));
}
#endif
