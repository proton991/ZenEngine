#include "../Common/gbuffer.glsl"
#include "../VoxelGI/gi_common.glsl"
#include "../VoxelGI/ray_shadow.glsl"
#include "../VoxelGI/gi_ray_totals.glsl"
#include "light_occluders.glsl"
#include "Graphics/Shared/ReceiverVisibility.h"
layout(set = 1, binding = 0) uniform sampler2D receiverPosition;
layout(set = 1, binding = 1) uniform sampler2D receiverNormal;
layout(set = 1, binding = 2) uniform usampler2D receiverSurface;
layout(set = 1, binding = 3) uniform sampler2D receiverDepth;
layout(set = 1, binding = 4) uniform sampler2D receiverAlbedo;
#ifdef RECEIVER_VISIBILITY_REFINE
layout(std430, set = 1, binding = 6) readonly buffer ReceiverBlockers
{
    uvec2 tileBlockers[];
};
#endif
// Per-light 2-bit encoding in (x, y) for scene lights 0..31:
//   (0, 0): not eligible / zero contribution
//   (1, 0): exact binary occluded (0)
//   (1, 1): exact binary unobstructed (1)
//   (0, 1): fractional/chromatic transmittance (skip coarse reuse; deferred evaluates exact RGB)
// With fewer than 32 scene lights, bit 31 of (x, y) carries the camera light with the same 2-bit code.
// With 32 scene lights (WIDE), z carries: 0 = exact 0, 1 = exact 1, 2 = fractional RGB.
#ifdef RECEIVER_VISIBILITY_WIDE
layout(set = 1, binding = 5, rgba32ui) uniform writeonly uimage2D receiverVisibility;
#else
layout(set = 1, binding = 5, rg32ui) uniform writeonly uimage2D receiverVisibility;
#endif
void main()
{
    ivec2 p          = ivec2(gl_LaunchIDEXT.xy);
    uvec4 visibility = uvec4(0);
    if (texelFetch(receiverDepth, p, 0).r < 1.0 && texelFetch(receiverAlbedo, p, 0).a >= 0.1)
    {
        vec3 position      = texelFetch(receiverPosition, p, 0).xyz;
        vec3 normal        = DecodeGBufferNormal(texelFetch(receiverNormal, p, 0).rg);
        vec3 surfaceNormal = DecodeGBufferNormal(unpackUnorm2x16(texelFetch(receiverSurface, p, 0).r));
        uint lightCount    = uint(sceneUbo.lightInfo.x);
#ifdef RECEIVER_VISIBILITY_REFINE
        uvec2 tiles = (gl_LaunchSizeEXT.xy + ZEN_RECEIVER_VISIBILITY_STRIDE - 1u) / ZEN_RECEIVER_VISIBILITY_STRIDE;
        uvec2 tile  = uvec2(p) / ZEN_RECEIVER_VISIBILITY_STRIDE;
        uint  base  = tile.y * tiles.x + tile.x;
#endif
        for (uint slot = 0u; slot <= lightCount; ++slot)
        {
            int        index = slot == lightCount ? MAX_SCENE_LIGHTS : int(slot);
            SceneLight light = index == MAX_SCENE_LIGHTS ? sceneUbo.cameraLight : sceneUbo.lights[index];
            vec3       direction;
            float      distanceToLight;
            vec3       incoming = EvaluateLight(light, position, direction, distanceToLight);
            if (dot(normal, direction) > 0.0 && any(greaterThan(incoming, vec3(0))))
            {
                bool exactBinary = true;
                bool visible     = true;
                if (gi.limits.z > 0.5 && (index == MAX_SCENE_LIGHTS || light.coneShadow.z > 0.0))
                {
                    vec3 transmittance = vec3(0);
                    if (!CachedLightOccluded(index, position, surfaceNormal, light))
                    {
                        transmittance = vec3(1);
                        vec3  origin  = HardwareLightRayOrigin(position, surfaceNormal, light, direction, distanceToLight);
                        float end;
                        if (distanceToLight > 0.0 && HardwareRayInterval(origin, direction, distanceToLight, end))
                        {
                            bool blocked = false;
#ifdef RECEIVER_VISIBILITY_REFINE
                            uvec2 triangle = tileBlockers[slot * (tiles.x * tiles.y) + base];
                            blocked =
                                triangle.x != 0xffffffffu
                                && SegmentHitsOccluder(LightOccluderTriangle(uvec4(triangle, 0, 0)), origin, direction * end);
#endif
                            transmittance = blocked ? vec3(0) : TraceHardwareRayTransmittance(origin, direction, end);
                        }
                    }
                    bool exactZero = all(lessThanEqual(transmittance, vec3(0)));
                    bool exactOne  = all(greaterThanEqual(transmittance, vec3(1)));
                    exactBinary    = exactZero || exactOne;
                    visible        = exactOne || !exactBinary;
                }
                if (index == MAX_SCENE_LIGHTS)
                {
#ifdef RECEIVER_VISIBILITY_WIDE
                    visibility.z = exactBinary ? uint(visible) : 2u;
#else
                    visibility.xy |= uvec2(uint(exactBinary), uint(visible)) << 31u;
#endif
                }
                else
                {
                    visibility.xy |= uvec2(uint(exactBinary), uint(visible)) << uint(index);
                }
            }
        }
    }
    imageStore(receiverVisibility, p, visibility);
#ifdef GI_COUNT_RAY_SLOT
    RecordGIRays();
#endif
}
