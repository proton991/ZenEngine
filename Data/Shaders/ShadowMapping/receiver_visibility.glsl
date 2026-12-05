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
layout(set = 1, binding = 6) uniform usampler2D coarseVisibility;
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
    ivec2 outputPixel = ivec2(gl_LaunchIDEXT.xy);
    ivec2 p           = outputPixel;
#ifdef RECEIVER_VISIBILITY_COARSE
    p = min(p * ZEN_RECEIVER_VISIBILITY_STRIDE + ZEN_RECEIVER_VISIBILITY_STRIDE / 2, textureSize(receiverDepth, 0) - 1);
#endif
    uvec4 visibility = uvec4(0);
    if (texelFetch(receiverDepth, p, 0).r < 1.0 && texelFetch(receiverAlbedo, p, 0).a >= 0.1)
    {
        vec3 position      = texelFetch(receiverPosition, p, 0).xyz;
        vec3 normal        = DecodeGBufferNormal(texelFetch(receiverNormal, p, 0).rg);
        vec3 surfaceNormal = DecodeGBufferNormal(unpackUnorm2x16(texelFetch(receiverSurface, p, 0).r));
        uint sceneMask     = sceneUbo.lightInfo.x >= 32.0 ? 0xffffffffu : (1u << uint(sceneUbo.lightInfo.x)) - 1u;
#ifdef RECEIVER_VISIBILITY_REFINE
        uvec4 allVisible = uvec4(0xffffffffu), anyVisible = uvec4(0);
        bool  support          = true;
        bool  cameraFractional = false;
        uint  fractionalMask   = 0u;
        ivec2 base =
            ivec2(floor((vec2(p) - float(ZEN_RECEIVER_VISIBILITY_STRIDE / 2)) / float(ZEN_RECEIVER_VISIBILITY_STRIDE)));
        bool exact = all(equal(p % ZEN_RECEIVER_VISIBILITY_STRIDE, ivec2(ZEN_RECEIVER_VISIBILITY_STRIDE / 2)));
        for (uint tap = 0u; tap < (exact ? 1u : 4u); ++tap)
        {
            ivec2 q = clamp(base + ivec2(tap & 1u, tap >> 1u), ivec2(0), textureSize(coarseVisibility, 0) - 1);
            ivec2 samplePixel =
                min(q * ZEN_RECEIVER_VISIBILITY_STRIDE + ZEN_RECEIVER_VISIBILITY_STRIDE / 2, textureSize(receiverDepth, 0) - 1);
            uvec2 surface      = texelFetch(receiverSurface, samplePixel, 0).rg;
            vec3  otherNormal  = DecodeGBufferNormal(unpackUnorm2x16(surface.r));
            vec3  delta        = texelFetch(receiverPosition, samplePixel, 0).xyz - position;
            float limit        = max(1e-6, length(delta) * .02);
            support            = support && surface.g == texelFetch(receiverSurface, p, 0).g
                              && texelFetch(receiverDepth, samplePixel, 0).r < 1.0 && dot(surfaceNormal, otherNormal) > .995
                              && max(abs(dot(delta, surfaceNormal)), abs(dot(delta, otherNormal))) <= limit;
            uvec4 bits         = texelFetch(coarseVisibility, q, 0);
            allVisible        &= bits;
            anyVisible        |= bits;
            fractionalMask    |= bits.y & ~bits.x & sceneMask;
#    ifdef RECEIVER_VISIBILITY_WIDE
            cameraFractional = cameraFractional || bits.z == 2u;
#    else
            cameraFractional = cameraFractional || (((bits.y & ~bits.x) & 0x80000000u) != 0u);
#    endif
        }
        // Small fixtures close to a point light can cast sub-grid shadows even when all
        // four samples agree. Keep exact visibility on these bright nearby receivers.
        uint closeCandidates = anyVisible.y & sceneMask;
        while (support && !exact && closeCandidates != 0u)
        {
            int lightIndex    = findLSB(closeCandidates);
            closeCandidates  &= closeCandidates - 1u;
            SceneLight light  = sceneUbo.lights[lightIndex];
            support =
                light.directionType.w == 0.0 || length(light.positionRange.xyz - position) >= .025 / max(gi.volume.y, 1e-20);
        }
        // Never coarsen across fractional/transmissive coarse taps.
        bool copy = support && fractionalMask == 0u && !cameraFractional && (exact || all(equal(allVisible, anyVisible)));
        if (copy)
        {
            visibility = allVisible;
        }
        else
#endif
        {
            uint pending       = sceneMask;
            bool cameraPending = true;
#ifdef RECEIVER_VISIBILITY_REFINE
            if (support)
            {
                visibility    = allVisible;
                pending      &= (allVisible.x ^ anyVisible.x) | (allVisible.y ^ anyVisible.y) | fractionalMask;
                visibility.x &= ~pending;
                visibility.y &= ~pending;
#    ifdef RECEIVER_VISIBILITY_WIDE
                cameraPending = allVisible.z != anyVisible.z || cameraFractional;
                if (cameraPending)
                {
                    visibility.z = 0u;
                }
#    else
                cameraPending =
                    (((allVisible.x ^ anyVisible.x) | (allVisible.y ^ anyVisible.y)) & 0x80000000u) != 0u || cameraFractional;
                if (cameraPending)
                {
                    visibility.x &= ~0x80000000u;
                    visibility.y &= ~0x80000000u;
                }
#    endif
            }
            // The bitmask cannot store RGB. Ask the consumer to trace each ambiguous
            // light once at the shaded receiver instead of tracing and discarding its color here.
            uint deferred  = support ? pending & fractionalMask : 0u;
            visibility.x  &= ~deferred;
            visibility.y  |= deferred;
            pending       &= ~deferred;
            if (support && cameraPending && cameraFractional)
            {
#    ifdef RECEIVER_VISIBILITY_WIDE
                visibility.z = 2u;
#    else
                visibility.x &= 0x7fffffffu;
                visibility.y |= 0x80000000u;
#    endif
                cameraPending = false;
            }
#endif
            while (pending != 0u || cameraPending)
            {
                int index = pending != 0u ? findLSB(pending) : MAX_SCENE_LIGHTS;
                if (index == MAX_SCENE_LIGHTS)
                {
                    cameraPending = false;
                }
                else
                {
                    pending &= pending - 1u;
                }
                SceneLight light = index == MAX_SCENE_LIGHTS ? sceneUbo.cameraLight : sceneUbo.lights[index];
                vec3       direction;
                float      distanceToLight;
                vec3       incoming = EvaluateLight(light, position, direction, distanceToLight);
                // Coarse masks describe geometric visibility independently of the normal map.
                // Each shaded pixel still evaluates its own BRDF and light attenuation.
#ifdef RECEIVER_VISIBILITY_COARSE
                if (any(greaterThan(incoming, vec3(0))))
#else
                if (dot(normal, direction) > 0.0 && any(greaterThan(incoming, vec3(0))))
#endif
                {
                    bool exactBinary = true;
                    bool visible     = true;
                    if (gi.limits.z > 0.5 && (index == MAX_SCENE_LIGHTS || light.coneShadow.z > 0.0))
                    {
#ifdef RECEIVER_VISIBILITY_REFINE
                        uint bit    = 1u << uint(min(index, 31));
                        bool agreed = support && (allVisible.x & bit) != 0u && ((allVisible.y ^ anyVisible.y) & bit) == 0u
                                   && (fractionalMask & bit) == 0u;
                        bool reused = (allVisible.y & bit) != 0u;
                        if (index == MAX_SCENE_LIGHTS)
                        {
                            // Camera-light eligibility has no separate coarse agreement bit; retain exact query.
                            agreed = false;
                        }
                        if (agreed)
                        {
                            visible = reused;
                        }
                        else
#endif
                        {
                            vec3 transmittance = CachedLightOccluded(index, position, surfaceNormal, light)
                                                   ? vec3(0.0)
                                                   : HardwareLightTransmittance(position, surfaceNormal, light);
                            bool exactZero     = all(lessThanEqual(transmittance, vec3(0.0)));
                            bool exactOne      = all(greaterThanEqual(transmittance, vec3(1.0)));
                            exactBinary        = exactZero || exactOne;
                            visible            = exactOne || !exactBinary;
                        }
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
    }
    imageStore(receiverVisibility, outputPixel, visibility);
#ifdef GI_COUNT_RAY_SLOT
    RecordGIRays();
#endif
}
