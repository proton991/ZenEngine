#include "../Common/opacity_micromap.glsl"
#include "../Common/gbuffer.glsl"
#define HYBRID_HARDWARE_PROVIDER
#include "../VoxelGI/hybrid_provider.glsl"
#include "light_occluders.glsl"
#include "Graphics/Shared/ReceiverVisibility.h"
layout(local_size_x = ZEN_RECEIVER_VISIBILITY_STRIDE, local_size_y = ZEN_RECEIVER_VISIBILITY_STRIDE) in;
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
shared LightOccluder sTileBlockers[MAX_SCENE_LIGHTS + 1];
#endif
shared uint sTileMinP[3];
shared uint sTileMaxP[3];
shared uint sTileMinN[3];
shared uint sTileMaxN[3];
shared uint sTileHasReceiver;
shared uint sTileInsideAABB;
shared uint sTileActiveMask[2];
shared uint sTileOccludedMask[2];
// Per-light 2-bit encoding in (x, y) for scene lights 0..31:
//   (0, 0): not eligible / zero contribution
//   (1, 0): exact binary occluded (0)
//   (1, 1): exact binary unobstructed (1)
//   (0, 1): fractional/chromatic transmittance (deferred evaluates exact RGB)
// With fewer than 32 scene lights, bit 31 of (x, y) carries the camera light with the same 2-bit code.
// With 32 scene lights (WIDE), z carries: 0 = exact 0, 1 = exact 1, 2 = fractional RGB.
#ifdef RECEIVER_VISIBILITY_WIDE
layout(set = 1, binding = 5, rgba32ui) uniform writeonly uimage2D receiverVisibility;
#else
layout(set = 1, binding = 5, rg32ui) uniform writeonly uimage2D receiverVisibility;
#endif

uint FloatToOrderedUint(float f)
{
    uint u = floatBitsToUint(f);
    return (u & 0x80000000u) != 0u ? ~u : (u | 0x80000000u);
}

float OrderedUintToFloat(uint u)
{
    return uintBitsToFloat((u & 0x80000000u) != 0u ? (u & 0x7fffffffu) : ~u);
}

bool BoxFullyOccludedLocal(LightOccluder occluder, vec3 lightPos, vec3 boxMin, vec3 boxMax, float maxCoord)
{
    if (occluder.edge2.w <= 0.0)
    {
        return false;
    }
    vec3  nearest    = clamp(lightPos, boxMin, boxMax);
    float minBoxDist = length(nearest - lightPos);
    if (minBoxDist <= 1e-4)
    {
        return false;
    }
    float tileEps = 1e-5 * maxCoord / minBoxDist;
    if (tileEps >= 0.49)
    {
        return false;
    }
    for (uint c = 0u; c < 8u; ++c)
    {
        vec3 corner = vec3((c & 1u) != 0u ? boxMax.x : boxMin.x,
                           (c & 2u) != 0u ? boxMax.y : boxMin.y,
                           (c & 4u) != 0u ? boxMax.z : boxMin.z);
        vec3  delta = corner - lightPos;
        float len   = length(delta);
        float det   = dot(delta, occluder.origin.xyz);
        float scale = len * occluder.edge1.w;
        if (abs(det) <= max(scale * 1e-6, 1e-20))
        {
            return false;
        }
        float invDet = 1.0 / det;
        float u      = dot(delta, occluder.edge1.xyz) * invDet;
        float v      = dot(delta, occluder.edge2.xyz) * invDet;
        float t      = occluder.origin.w * invDet;
        if (!(u > 1e-4 && v > 1e-4 && u + v < 1.0 - 1e-4 && t > tileEps && t < 1.0 - tileEps))
        {
            return false;
        }
    }
    return true;
}

bool BoxFullyOccludedDirectional(LightOccluder occluder, vec3 dir, vec3 boxMin, vec3 boxMax)
{
    if (occluder.origin.w <= 0.0)
    {
        return false;
    }
    for (uint c = 0u; c < 8u; ++c)
    {
        vec3 corner = vec3((c & 1u) != 0u ? boxMax.x : boxMin.x,
                           (c & 2u) != 0u ? boxMax.y : boxMin.y,
                           (c & 4u) != 0u ? boxMax.z : boxMin.z);
        float end;
        if (!HardwareRayInterval(corner, dir, 1e20, end) || !SegmentHitsOccluder(occluder, corner, dir * end))
        {
            return false;
        }
    }
    return true;
}

void main()
{
    ivec2 extent     = imageSize(receiverVisibility);
    ivec2 p          = ivec2(gl_GlobalInvocationID.xy);
    bool  inBounds   = all(lessThan(p, extent));
    uint  lightCount = uint(sceneUbo.lightInfo.x);
    uint  lightSlots = lightCount + 1u;
    uint  lane       = gl_LocalInvocationIndex;

    if (lane < 3u)
    {
        sTileMinP[lane] = 0xffffffffu;
        sTileMaxP[lane] = 0u;
        sTileMinN[lane] = 0xffffffffu;
        sTileMaxN[lane] = 0u;
    }
    if (lane < 2u)
    {
        sTileActiveMask[lane]   = 0u;
        sTileOccludedMask[lane] = 0u;
    }
    if (lane == 0u)
    {
        sTileHasReceiver = 0u;
        sTileInsideAABB  = 1u;
    }
    barrier();

    bool hasReceiver   = inBounds && texelFetch(receiverDepth, p, 0).r < 1.0 && texelFetch(receiverAlbedo, p, 0).a >= 0.1;
    vec3 position      = vec3(0.0);
    vec3 normal        = vec3(0.0);
    vec3 surfaceNormal = vec3(0.0);
    {
        vec3 loP = vec3(1e30);
        vec3 hiP = vec3(-1e30);
        vec3 loN = vec3(1e30);
        vec3 hiN = vec3(-1e30);
        bool inBox = true;
        if (hasReceiver)
        {
            position      = texelFetch(receiverPosition, p, 0).xyz;
            normal        = DecodeGBufferNormal(texelFetch(receiverNormal, p, 0).rg);
            surfaceNormal = DecodeGBufferNormal(unpackUnorm2x16(texelFetch(receiverSurface, p, 0).r));
            vec3 oFront   = HybridTraceOrigin(position, surfaceNormal, 0.0);
            vec3 oBack    = HybridTraceOrigin(position, -surfaceNormal, 0.0);
            loP           = min(oFront, oBack);
            hiP           = max(oFront, oBack);
            loN           = normal;
            hiN           = normal;
            inBox         = all(greaterThanEqual(loP, rayScene.minimum.xyz))
                         && all(lessThanEqual(hiP, rayScene.maximum.xyz));
        }
        bool anyRx    = subgroupBallot(hasReceiver) != uvec4(0u);
        bool anyOut   = subgroupBallot(!inBox) != uvec4(0u);
        vec3 sgMinP   = subgroupMin(loP);
        vec3 sgMaxP   = subgroupMax(hiP);
        vec3 sgMinN   = subgroupMin(loN);
        vec3 sgMaxN   = subgroupMax(hiN);
        if (subgroupElect())
        {
            if (anyRx)
            {
                atomicOr(sTileHasReceiver, 1u);
                atomicMin(sTileMinP[0], FloatToOrderedUint(sgMinP.x));
                atomicMin(sTileMinP[1], FloatToOrderedUint(sgMinP.y));
                atomicMin(sTileMinP[2], FloatToOrderedUint(sgMinP.z));
                atomicMax(sTileMaxP[0], FloatToOrderedUint(sgMaxP.x));
                atomicMax(sTileMaxP[1], FloatToOrderedUint(sgMaxP.y));
                atomicMax(sTileMaxP[2], FloatToOrderedUint(sgMaxP.z));
                atomicMin(sTileMinN[0], FloatToOrderedUint(sgMinN.x));
                atomicMin(sTileMinN[1], FloatToOrderedUint(sgMinN.y));
                atomicMin(sTileMinN[2], FloatToOrderedUint(sgMinN.z));
                atomicMax(sTileMaxN[0], FloatToOrderedUint(sgMaxN.x));
                atomicMax(sTileMaxN[1], FloatToOrderedUint(sgMaxN.y));
                atomicMax(sTileMaxN[2], FloatToOrderedUint(sgMaxN.z));
            }
            if (anyOut)
            {
                atomicAnd(sTileInsideAABB, 0u);
            }
        }
    }
    barrier();

    if (sTileHasReceiver == 0u)
    {
        if (inBounds)
        {
            imageStore(receiverVisibility, p, uvec4(0u));
        }
        return;
    }

    if (lane < lightSlots)
    {
        uint       slot  = lane;
        SceneLight light = slot == lightCount ? sceneUbo.cameraLight : sceneUbo.lights[slot];
        if (light.colorIntensity.w > 0.0 && any(greaterThan(light.colorIntensity.rgb, vec3(0.0))))
        {
            vec3 tileMinP = vec3(OrderedUintToFloat(sTileMinP[0]), OrderedUintToFloat(sTileMinP[1]), OrderedUintToFloat(sTileMinP[2]));
            vec3 tileMaxP = vec3(OrderedUintToFloat(sTileMaxP[0]), OrderedUintToFloat(sTileMaxP[1]), OrderedUintToFloat(sTileMaxP[2]));
            vec3 tileMinN = vec3(OrderedUintToFloat(sTileMinN[0]), OrderedUintToFloat(sTileMinN[1]), OrderedUintToFloat(sTileMinN[2]));
            vec3 tileMaxN = vec3(OrderedUintToFloat(sTileMaxN[0]), OrderedUintToFloat(sTileMaxN[1]), OrderedUintToFloat(sTileMaxN[2]));
            int  type        = int(light.directionType.w);
            bool local       = type != 0;
            bool lightActive = true;
            if (!local)
            {
                vec3 dir    = -light.directionType.xyz;
                vec3 bestN  = mix(tileMinN, tileMaxN, greaterThan(dir, vec3(0.0)));
                lightActive = dot(bestN, dir) > 0.0;
            }
            else
            {
                vec3  L       = light.positionRange.xyz;
                float range   = light.positionRange.w;
                vec3  nearest = clamp(L, tileMinP, tileMaxP);
                vec3  toNear  = L - nearest;
                if (range > 0.0 && dot(toNear, toNear) >= range * range)
                {
                    lightActive = false;
                }
                else
                {
                    vec3 dMin    = L - tileMaxP;
                    vec3 dMax    = L - tileMinP;
                    vec3 maxProd = max(max(tileMinN * dMin, tileMinN * dMax), max(tileMaxN * dMin, tileMaxN * dMax));
                    lightActive  = (maxProd.x + maxProd.y + maxProd.z) > 0.0;
                }
            }

            if (lightActive)
            {
                uint word = slot >> 5u;
                uint bit  = 1u << (slot & 31u);
                atomicOr(sTileActiveMask[word], bit);
                bool hasShadows = gi.limits.z > 0.5 && (slot == lightCount || light.coneShadow.z > 0.0);
#ifdef RECEIVER_VISIBILITY_REFINE
                LightOccluder blocker = LightOccluder(vec4(0), vec4(0), vec4(0));
                if (hasShadows)
                {
                    uvec2 tiles     = (uvec2(extent) + ZEN_RECEIVER_VISIBILITY_STRIDE - 1u) / ZEN_RECEIVER_VISIBILITY_STRIDE;
                    uint  tileBase  = gl_WorkGroupID.y * tiles.x + gl_WorkGroupID.x;
                    uint  tileCount = tiles.x * tiles.y;
                    uvec2 triangle  = tileBlockers[slot * tileCount + tileBase];
                    if (triangle.x == 0xffffffffu)
                    {
                        const ivec2 neighborOffsets[4] = {ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1)};
                        for (int n = 0; n < 4 && triangle.x == 0xffffffffu; ++n)
                        {
                            ivec2 nt = ivec2(gl_WorkGroupID.xy) + neighborOffsets[n];
                            if (all(greaterThanEqual(nt, ivec2(0))) && all(lessThan(nt, ivec2(tiles))))
                            {
                                triangle = tileBlockers[slot * tileCount + uint(nt.y) * tiles.x + uint(nt.x)];
                            }
                        }
                    }
                    if (triangle.x != 0xffffffffu)
                    {
                        blocker = local ? LocalLightOccluderTriangle(uvec4(triangle, 0u, 0u), light.positionRange.xyz)
                                        : LightOccluderTriangle(uvec4(triangle, 0u, 0u));
                    }
                    else if (local && slot < lightCount)
                    {
                        vec3  centerDelta = 0.5 * (tileMinP + tileMaxP) - light.positionRange.xyz;
                        vec3  mag         = abs(centerDelta);
                        int   axis        = mag.x >= mag.y && mag.x >= mag.z ? 0 : (mag.y >= mag.z ? 1 : 2);
                        int   face        = axis * 2 + int(centerDelta[axis] < 0.0);
                        ivec2 axes        = LightOccluderAxes(axis);
                        vec2  uv          = vec2(centerDelta[axes.x], centerDelta[axes.y]) / max(mag[axis], 1e-30);
                        ivec2 cpix = clamp(ivec2((uv * 0.5 + 0.5) * float(LIGHT_OCCLUDER_SIZE)), ivec2(0),
                                           ivec2(LIGHT_OCCLUDER_SIZE - 1));
                        blocker = lightOccluders[LightOccluderIndex(int(slot), face, cpix)];
                    }
                    sTileBlockers[slot] = blocker;

                    bool fullOccluded = false;
                    if (local)
                    {
                        vec3 L = light.positionRange.xyz;
                        bool lightInBox = all(greaterThanEqual(L, rayScene.minimum.xyz))
                                       && all(lessThanEqual(L, rayScene.maximum.xyz));
                        if (sTileInsideAABB != 0u && lightInBox)
                        {
                            float maxCoord = max(max(length(max(abs(tileMinP), abs(tileMaxP))), length(L)), 1.0);
                            fullOccluded   = BoxFullyOccludedLocal(blocker, L, tileMinP, tileMaxP, maxCoord);
                        }
                    }
                    else
                    {
                        fullOccluded = BoxFullyOccludedDirectional(blocker, -light.directionType.xyz, tileMinP, tileMaxP);
                    }
                    if (fullOccluded)
                    {
                        atomicOr(sTileOccludedMask[word], bit);
                    }
                }
                else
                {
                    sTileBlockers[slot] = blocker;
                }
#endif
            }
        }
    }
    barrier();

    if (inBounds)
    {
        uvec4 visibility = uvec4(0u);
        if (hasReceiver)
        {
            for (uint word = 0u; word < 2u; ++word)
            {
                uint activeMask   = sTileActiveMask[word];
                uint occludedMask = sTileOccludedMask[word];
                while (activeMask != 0u)
                {
                    uint       slot  = (word << 5u) + uint(findLSB(activeMask));
                    uint       bit   = 1u << (slot & 31u);
                    activeMask      &= activeMask - 1u;
                    int        index = slot == lightCount ? MAX_SCENE_LIGHTS : int(slot);
                    SceneLight light = index == MAX_SCENE_LIGHTS ? sceneUbo.cameraLight : sceneUbo.lights[index];
                    int        type  = int(light.directionType.w);
                    bool       local = type != 0;
                    vec3       direction;
                    if (!local)
                    {
                        direction = -light.directionType.xyz;
                        if (dot(normal, direction) <= 0.0)
                        {
                            continue;
                        }
                    }
                    else
                    {
                        vec3 toLight = light.positionRange.xyz - position;
                        if (dot(normal, toLight) <= 0.0)
                        {
                            continue;
                        }
                        float distSq = dot(toLight, toLight);
                        float range  = light.positionRange.w;
                        if (range > 0.0 && distSq >= range * range)
                        {
                            continue;
                        }
                        if (type == 2)
                        {
                            float spotDot  = dot(-toLight, light.directionType.xyz);
                            float cosOuter = light.coneShadow.y;
                            if (spotDot <= 0.0 && cosOuter >= 0.0)
                            {
                                continue;
                            }
                            if (spotDot * inversesqrt(max(distSq, 1e-12)) <= cosOuter)
                            {
                                continue;
                            }
                        }
                        direction = toLight;
                    }

                    bool exactBinary = true;
                    bool visible     = true;
                    if (gi.limits.z > 0.5 && (index == MAX_SCENE_LIGHTS || light.coneShadow.z > 0.0))
                    {
                        if ((occludedMask & bit) != 0u)
                        {
                            visible = false;
                        }
                        else
                        {
                            float distanceToLight = 1e20;
                            vec3  rayOrigin       = HardwareLightRayOrigin(position, surfaceNormal, light, direction, distanceToLight);
                            float end;
                            if (HardwareRayInterval(rayOrigin, direction, distanceToLight, end))
                            {
                                vec3 transmittance = vec3(0.0);
                                bool blocked       = false;
                                if (local)
                                {
                                    vec3  delta    = direction * end;
                                    float maxCoord = max(max(length(rayOrigin + delta), length(rayOrigin)), 1.0);
#ifdef RECEIVER_VISIBILITY_REFINE
                                    blocked = SegmentHitsLocalOccluder(sTileBlockers[slot], delta, end, maxCoord);
#endif
                                    if (!blocked)
                                    {
                                        blocked = CachedLightOccludedSegment(index, delta, end, maxCoord);
                                    }
                                }
                                else
                                {
#ifdef RECEIVER_VISIBILITY_REFINE
                                    LightOccluder tileBlocker = sTileBlockers[slot];
                                    blocked = tileBlocker.origin.w > 0.0 && SegmentHitsOccluder(tileBlocker, rayOrigin, direction * end);
#endif
                                }
                                if (!blocked)
                                {
                                    transmittance = HardwareRayTransmittanceInterval(rayOrigin, direction, end);
                                }
                                bool exactZero = all(lessThanEqual(transmittance, vec3(0.0)));
                                bool exactOne  = all(greaterThanEqual(transmittance, vec3(1.0)));
                                exactBinary    = exactZero || exactOne;
                                visible        = exactOne || !exactBinary;
                            }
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
        imageStore(receiverVisibility, p, visibility);
    }
}
