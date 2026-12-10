#define NATIVE_WORLD_CACHE
#define NATIVE_GLOSSY_CACHE
#define WRC_LIGHTING_WRITE
#define HYBRID_HARDWARE_PROVIDER
#define HYBRID_RECORDED_HIT_SHADING
#define GLOSSY_RAY_QUERY
#include "glossy_reflection.glsl"
#include "hybrid_provider.glsl"
#include "../ShadowMapping/light_occluders.glsl"
#include "ray_radiance_payload.glsl"

layout(local_size_x = 64) in;

struct GlossyQueryPayload
{
    uint  skipNormalMap;
    uint  seed;
    vec3  rayDirection;
    float hitDistance;
};
GlossyQueryPayload hitPayload;

layout(set = 1, binding = 7) uniform samplerCube coneEnvironmentMap;
#include "hybrid_environment_specular.glsl"
#include "environment_sampling.glsl"
#include "screen_probe_source_lights.glsl"
#include "ray_hit_lighting.glsl"
#include "sampled_hit_diffuse.glsl"
layout(set = 1, binding = 128) uniform sampler2D secondaryBRDFMap;

struct GlossyEdgeShadeItem
{
    vec4  posRough;
    uvec4 meta;
    uvec4 hit;
};
layout(std430, set = 1, binding = 171) readonly buffer GlossyEdgeShadeArgs
{
    uvec4 edgeShadeArgs;
};
layout(std430, set = 1, binding = 172) readonly buffer GlossyEdgeShadeItems
{
    GlossyEdgeShadeItem edgeShadeItems[];
};
layout(std430, set = 1, binding = 173) writeonly buffer GlossyEdgeShadeOut
{
    vec4 edgeShadeOut[];
};
layout(std430, set = 1, binding = 176) buffer GlossyEdgeBounceArgs
{
    uvec4 edgeBounceArgs;
};
layout(std430, set = 1, binding = 177) writeonly buffer GlossyEdgeBounceList
{
    uint edgeBounceList[];
};

bool GlossyEdgeHitMayContinue(uint matIndex)
{
    if (!kTraceMaterialLayers)
    {
        return false;
    }
    return HIT_MAT_FIELD(matIndex, surfaceProperties).y == 2.0 || HIT_MAT_FIELD(matIndex, sheenColorTransmission).w > 0.0;
}

float GlossyEdgeDirectSkyVisibility(vec3 origin, vec3 direction)
{
    float       visible = 1.0;
    rayQueryEXT query;
    if (HardwareTraverse(query, origin, direction, 1e20, false, ZEN_RAY_MASK_ALL))
    {
        visible = float(rayQueryGetIntersectionTypeEXT(query, true) != gl_RayQueryCommittedIntersectionTriangleEXT);
    }
    return visible;
}

// Fast compute shading for recorded mirror-edge primary hits: shades opaque diffuse hits directly
// with zero RT continuation-stack spills, and compacts ONLY secondary reflective / partial-cache /
// transmissive hits to GlossyEdgeBounce (RT pipeline).
void main()
{
    uint slot        = gl_GlobalInvocationID.x;
    bool inRange     = slot < min(edgeShadeArgs.w, uint(edgeShadeItems.length()));
    bool needsBounce = false;

    if (inRange)
    {
        GlossyEdgeShadeItem item    = edgeShadeItems[slot];
        float               hitGain = hybrid.reflection.x != 0u ? gi.volume.w : 0.0;
        if (item.hit.x == ~0u || hybrid.reflection.x == 0u)
        {
            needsBounce = true;
        }
        else
        {
            uvec2 p        = uvec2(item.meta.x & 0x3fffu, (item.meta.x >> 14u) & 0x3fffu);
            uint  cov      = (item.meta.x >> 28u) + 1u;
            vec3  pos      = item.posRough.xyz;
            float rough    = item.posRough.w;
            vec3  surfNorm = DecodeGBufferNormal(unpackUnorm2x16(item.meta.y));
            vec3  geomNorm = DecodeGBufferNormal(unpackUnorm2x16(item.meta.z));
            vec3  dir      = HybridClampReflectionDirection(reflect(-DenoiseView(pos), surfNorm), geomNorm);
            uvec4 triangle = RayTriangle(item.hit.x, item.hit.y, item.hit.z);
            vec2  bary     = unpackUnorm2x16(item.hit.w);

            if (GlossyEdgeHitMayContinue(triangle.z))
            {
                float layerCov;
                vec3  layerTrans;
                if (RayLayerContinuation(triangle, bary, dir, layerCov, layerTrans))
                {
                    needsBounce = true;
                }
            }

            if (!needsBounce)
            {
                HybridRayResult hit = MakeHybridRayResult(true, vec3(0), vec3(0), ivec3(-1), true);
                hit.triangle        = triangle;
                hit.barycentrics    = bary;
                RaySurfaceGeometry(triangle, RayVertexIndices(triangle), bary, hit.position, hit.normal);
                if (dot(hit.normal, dir) >= 0.0)
                {
                    hit.normal = -hit.normal;
                }
                hit.cell = ivec3(floor((hit.position - gi.gridMinVoxelSize.xyz) / gi.gridMinVoxelSize.w));

                if (kTraceMaterialLayers && any(greaterThan(RayHitDiffuseTransmissionFactor(hit), vec3(0.0))))
                {
                    needsBounce = true;
                }
                else
                {
                    vec3  weights   = vec3(1.0 - bary.x - bary.y, bary);
                    vec3  normal    = RayHitNormal(hit, weights);
                    float cosTheta1 = clamp(dot(normal, -dir), 0.0, 1.0);
                    vec3  emission;
                    vec4  f0Roughness;
                    vec3  diffuseWeight = RayHitReflectance(hit, cosTheta1, emission, f0Roughness);
                    bool  hasSpec       = any(greaterThan(f0Roughness.rgb, vec3(0.0)));
                    bool  hasDiffuse    = any(greaterThan(diffuseWeight, vec3(0.0)));

                    if (hasSpec)
                    {
                        vec3  view = -dir;
                        float nv   = dot(normal, view);
                        if (nv < 1e-3)
                        {
                            nv = 1e-3;
                        }
                        vec2  brdf        = textureLod(secondaryBRDFMap, vec2(min(nv, 1.0), f0Roughness.a), 0.0).rg;
                        vec3  single      = f0Roughness.rgb * brdf.x + brdf.y;
                        float escaped     = max(1.0 - brdf.x - brdf.y, 0.0);
                        vec3  average     = f0Roughness.rgb + (vec3(1.0) - f0Roughness.rgb) / 21.0;
                        vec3  response    = clamp(single + escaped * single * average
                                                      / max(vec3(1.0) - average * escaped, vec3(1e-6)),
                                                  vec3(0.0), vec3(1.0));
                        float maxResponse = max(response.r, max(response.g, response.b));
                        if (HIT_MAT_FIELD(hit.triangle.z, surfaceProperties).y != 2.0
                            && (f0Roughness.a < 0.4 || maxResponse >= 0.15))
                        {
                            needsBounce = true;
                        }
                        else if (hasDiffuse)
                        {
                            diffuseWeight += response;
                        }
                    }

                    if (!needsBounce)
                    {
                        uint  seed       = HybridHash(HybridMorton(p));
                        uint  footprint  = packUnorm4x8(vec4(0.0, 0.0, rough, 0.0));
                        uint  stageFlags = kGlossyMirrorEndpoint | kGlossyReturnLobe | footprint
                                         | ((glossy.extent.z & 4u) != 0u ? kGlossyResidualSky : 0u);
                        hitPayload.skipNormalMap = stageFlags;
                        hitPayload.seed          = seed;
                        hitPayload.rayDirection  = dir;
                        hitPayload.hitDistance   = length(hit.position - pos);

                        vec3  indirectRad   = vec3(0.0);
                        if (hasDiffuse)
                        {
                            vec4  source       = (stageFlags & kGlossyResidualSky) != 0u ? sourceLights[0] : vec4(0.0);
                            float sourceCosine = WORLD_HAS_SKY_SOURCE && source.w > 0.0 ? max(dot(normal, source.xyz), 0.0) : 0.0;
                            vec4  indirect     = WorldLookupFilteredIndirect(hit.position, hit.normal, normal, true, sourceCosine);
                            if (indirect.a < 0.85)
                            {
                                needsBounce = true;
                            }
                            else
                            {
                                vec3 indirectIrr = indirect.rgb / indirect.a;
                                if (sourceCosine > 0.0 && dot(hit.normal, source.xyz) > 0.0)
                                {
                                    vec3  origin     = HybridTraceOrigin(hit.position, hit.normal, 0.0);
                                    float visibility = GlossyEdgeDirectSkyVisibility(origin, source.xyz);
                                    indirectIrr     += visibility * sourceLights[1].rgb * (sourceCosine / HYBRID_PI);
                                }
                                indirectRad = diffuseWeight * indirectIrr;
                            }
                        }

                        if (!needsBounce)
                        {
                            vec3 directRad =
                                SampledHitLights(hit, normal, seed, true, diffuseWeight, f0Roughness, vec3(0.0));
                            vec3 radiance      = (emission + directRad + indirectRad) * hitGain;
                            edgeShadeOut[slot] = vec4((0.25 * float(cov)) * radiance, 0.0);
                        }
                    }
                }
            }
        }
    }

    uvec4 bounceBallot = subgroupBallot(needsBounce);
    uint  bounceCount  = subgroupBallotBitCount(bounceBallot);
    if (bounceCount > 0u)
    {
        uint bounceBase = 0u;
        uint maxBounce  = uint(edgeBounceList.length());
        if (subgroupElect())
        {
            bounceBase         = atomicAdd(edgeBounceArgs.w, bounceCount);
            uint clampedBounce = min(bounceBase + bounceCount, maxBounce);
            atomicMax(edgeBounceArgs.x, (clampedBounce + 31u) >> 5u);
        }
        bounceBase = subgroupBroadcastFirst(bounceBase);
        if (needsBounce)
        {
            uint bSlot = bounceBase + subgroupBallotExclusiveBitCount(bounceBallot);
            if (bSlot < maxBounce)
            {
                edgeBounceList[bSlot] = slot;
            }
        }
    }
}
