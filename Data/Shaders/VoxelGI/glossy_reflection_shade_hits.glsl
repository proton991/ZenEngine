#define GLOSSY_RAW_WRITE
#define GLOSSY_HITS_READ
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

// One fully packed warp (32 active rough/glossy hit cells) per CTA via DispatchIndirect.
// Empty/rough-skipped/missed/mirror cells never launch a GlossyShadeHits thread.
layout(local_size_x = 32, local_size_y = 1) in;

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

bool GlossyHitMayContinue(uint matIndex)
{
    if (!kTraceMaterialLayers)
    {
        return false;
    }
    return HIT_MAT_FIELD(matIndex, surfaceProperties).y == 2.0 || HIT_MAT_FIELD(matIndex, sheenColorTransmission).w > 0.0;
}

void main()
{
    uint  item        = gl_GlobalInvocationID.x;
    bool  needsBounce = false;
    ivec2 p           = ivec2(0);
    if (item < glossyShadeArgs.w)
    {
        uint packed = glossyShadeList[item];
        p           = ivec2(int(packed & 0xffffu), int(packed >> 16u));
        uint index  = GlossyIndex(p);
        GlossyPrimaryHitRecord rec = glossyPrimaryHits[index];
        uint flags  = rec.a.x & 0xffu;
        {
            {
                bool  hasPrimary           = (flags & kGlossyHitPrimary) != 0u;
                bool  hasDirect            = (flags & kGlossyHitDirect) != 0u;
                bool  residualSky          = (flags & kGlossyHitResidualSky) != 0u;
                float hitGain              = hybrid.reflection.x != 0u ? gi.volume.w : 0.0;

                ivec2          pixel       = GlossyPixel(p);
                GIDenoiseGuide guide       = GlossyGuide(pixel);
                vec3           tangent, bitangent;
                float          aniso =
                    DecodeGBufferAnisotropy(texelFetch(receiverRoughness, pixel, 0), guide.normal, tangent, bitangent);
                uint           seed  = HybridHash(HybridMorton(uvec2(p)) ^ HybridHash(hybrid.sampling.x));

                vec3  primRadiance   = vec3(0.0);
                vec3  glint          = vec3(0.0);
                float distance       = 0.0;
                float directDistance = (flags & kGlossyHitDirectMissed) != 0u ? 0.0 : -1.0;

                // Single shading loop for primary (pass 0) and direct-cone (pass 1) hits so
                // RayHitNormal + RayHitReflectance + SampledHitLights are inlined ONLY ONCE.
                for (uint pass = 0u; pass < 2u; ++pass)
                {
                    if ((pass == 0u && !hasPrimary) || (pass == 1u && !hasDirect) || needsBounce)
                    {
                        continue;
                    }
                    uvec4 triangle;
                    vec2  bary;
                    vec3  rayDir;
                    float hitT;
                    if (pass == 0u)
                    {
                        triangle = RayTriangle(rec.a.y, rec.a.x >> 8u, rec.a.z);
                        bary     = unpackUnorm2x16(rec.a.w);
                        rayDir   = DecodeGBufferNormal(unpackUnorm2x16(rec.b.x));
                        hitT     = uintBitsToFloat(rec.b.y);
                    }
                    else
                    {
                        uvec4 dRec = glossyDirectHits[index];
                        triangle   = RayTriangle(dRec.y, dRec.x, dRec.z);
                        bary       = unpackUnorm2x16(dRec.w);
                        rayDir     = DecodeGBufferNormal(unpackUnorm2x16(rec.b.z));
                        hitT       = uintBitsToFloat(rec.b.w);
                    }

                    if (GlossyHitMayContinue(triangle.z))
                    {
                        float layerCov;
                        vec3  layerTrans;
                        if (RayLayerContinuation(triangle, bary, rayDir, layerCov, layerTrans))
                        {
                            needsBounce = true;
                            break;
                        }
                    }

                    HybridRayResult hit = MakeHybridRayResult(true, vec3(0), vec3(0), ivec3(-1), true);
                    hit.triangle        = triangle;
                    hit.barycentrics    = bary;
                    RaySurfaceGeometry(triangle, RayVertexIndices(triangle), bary, hit.position, hit.normal);
                    if (dot(hit.normal, rayDir) >= 0.0)
                    {
                        hit.normal = -hit.normal;
                    }
                    hit.cell = ivec3(floor((hit.position - gi.gridMinVoxelSize.xyz) / gi.gridMinVoxelSize.w));

                    if (pass == 0u)
                    {
                        distance = length(hit.position - guide.position);
                        if (hitGain <= 0.0)
                        {
                            primRadiance = vec3(0.0);
                            continue;
                        }
                    }
                    else
                    {
                        directDistance = hitT;
                    }

                    hitPayload.rayDirection = rayDir;
                    hitPayload.hitDistance  = hitT;
                    vec3  weights           = vec3(1.0 - bary.x - bary.y, bary);
                    vec3  normal            = RayHitNormal(hit, weights);
                    float cosTheta1         = clamp(dot(normal, -rayDir), 0.0, 1.0);
                    vec3  emission;
                    vec4  f0Roughness;
                    vec3  reflectance = RayHitReflectance(hit, cosTheta1, emission, f0Roughness);
                    bool  hasSpec     = any(greaterThan(f0Roughness.rgb, vec3(0.0)));

                    bool  evalLights       = false;
                    uint  lightSeed        = 0u;
                    vec3  cachedDirect     = vec3(0.0);
                    vec3  diffuse          = vec3(0.0);
                    vec3  glossyIrradiance = vec3(0.0);
                    vec3  specResponse     = vec3(0.0);
                    vec3  specNormal       = normal;

                    if (pass == 0u)
                    {
                        if (kTraceMaterialLayers && any(greaterThan(RayHitDiffuseTransmissionFactor(hit), vec3(0.0))))
                        {
                            needsBounce = true;
                            break;
                        }

                        float effRough    = GlossyEffectiveRoughness(guide.roughness, aniso);
                        float sampleRough = GlossyObservationRoughness(guide, rayDir, aniso, tangent, bitangent);
                        uint  footprint   = packUnorm4x8(vec4(0, 0, effRough, sampleRough));
                        uint  lightFlags  = GlossyReceiver(guide, aniso) ? kGlossyPairedDirect : kGlossySampleLocalLights;
                        uint roughFlags = kGlossySampledRough | lightFlags | footprint | (residualSky ? kGlossyResidualSky : 0u)
                                        | (guide.roughness < glossy.control.z ? kGlossyReturnLobe : 0u);
                        hitPayload.skipNormalMap = roughFlags;
                        hitPayload.seed          = seed;

                        if (hasSpec)
                        {
                            vec3  view = -rayDir;
                            float nv   = dot(normal, view);
                            if (nv < 1e-3)
                            {
                                vec3  lifted = normal + view * (1e-3 - nv);
                                float lenSq  = dot(lifted, lifted);
                                specNormal   = lenSq > 1e-12 ? lifted * inversesqrt(lenSq) : hit.normal;
                                nv           = 1e-3;
                            }
                            vec2  brdf        = textureLod(secondaryBRDFMap, vec2(min(nv, 1.0), f0Roughness.a), 0.0).rg;
                            vec3  single      = f0Roughness.rgb * brdf.x + brdf.y;
                            float escaped     = max(1.0 - brdf.x - brdf.y, 0.0);
                            vec3  average     = f0Roughness.rgb + (vec3(1.0) - f0Roughness.rgb) / 21.0;
                            specResponse      = clamp(single + escaped * single * average
                                                          / max(vec3(1.0) - average * escaped, vec3(1e-6)),
                                                      vec3(0.0), vec3(1.0));
                            float maxResponse = max(specResponse.r, max(specResponse.g, specResponse.b));
                            bool  returnLobe  = (roughFlags & kGlossyReturnLobe) != 0u
                                             && HIT_MAT_FIELD(hit.triangle.z, surfaceProperties).y != 2.0;
                            if (returnLobe && f0Roughness.a < 0.35 && maxResponse >= 0.15)
                            {
                                needsBounce = true;
                                break;
                            }
                        }

                        bool localResponse = worldCache.lightCount.x != 0u && hasSpec;
                        bool includeDirect = localResponse || any(greaterThan(reflectance, vec3(0.0)));
                        uint worldSampledSlot;
                        bool worldFound, worldUsable;
                        glossyIrradiance =
                            WorldLookup(hit.position, hit.normal, normal, false, WorldFeedbackSelection(seed), includeDirect,
                                        worldFound, worldUsable, worldSampledSlot);
                        if (includeDirect)
                        {
                            if (!worldUsable)
                            {
                                needsBounce = true;
                                break;
                            }
                            diffuse = glossyIrradiance;
                            bool found;
                            glossyIrradiance = WorldEvaluate(worldSampledSlot, hit.normal, normal, false, found);
                            if (localResponse)
                            {
                                cachedDirect = WorldEvaluateRecords(worldSampledSlot, hit.normal, normal, WORLD_DIRECT_RECORD,
                                                                    WORLD_DIRECT_RECORD, found);
                                if (!found)
                                {
                                    needsBounce = true;
                                    break;
                                }
                            }
                        }

                        evalLights = localResponse;
                        lightSeed  = seed;
                    }
                    else
                    {
                        float effRough           = GlossyEffectiveRoughness(guide.roughness, aniso);
                        uint  footprint          = packUnorm4x8(vec4(0, 0, effRough, 0));
                        hitPayload.skipNormalMap = kGlossyDirectCone | (residualSky ? kGlossyResidualSky : 0u) | footprint;
                        hitPayload.seed          = 0u;
                        evalLights               = hasSpec;
                        lightSeed                = 0u;
                    }

                    vec3 lightRes = vec3(0.0);
                    if (evalLights)
                    {
                        lightRes = SampledHitLights(hit, normal, lightSeed, true, vec3(0.0), f0Roughness, cachedDirect);
                    }

                    if (pass == 1u)
                    {
                        glint = lightRes * gi.volume.w;
                    }
                    else
                    {
                        vec3 radiance = emission + lightRes + reflectance * diffuse;
                        if (hasSpec)
                        {
                            float maxF0 = max(f0Roughness.r, max(f0Roughness.g, f0Roughness.b));
                            if (f0Roughness.a >= 0.5 && maxF0 < 0.1)
                            {
                                radiance += specResponse * glossyIrradiance;
                            }
                            else
                            {
                                float sky  = sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y;
                                vec3  view = -rayDir;
                                vec3  direction;
                                if (residualSky && f0Roughness.a >= 0.06)
                                {
                                    vec2 u    = vec2(uvec2(HybridHash(seed ^ 0x68bc21ebu), HybridHash(seed ^ 0x02e5be93u)) >> 8)
                                              / 16777216.0;
                                    direction = HybridGGXSample(specNormal, view, f0Roughness.a, u);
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
                                        float safeRough = GlossyResidualSkySafeRoughness(direction, guide.roughness);
                                        float safeLod   = safeRough * float(textureQueryLevels(coneEnvironmentMap) - 1);
                                        envSpec         = specResponse * sky
                                                        * textureLod(coneEnvironmentMap, cubeDirection, safeLod).rgb;
                                    }
                                }
                                else if (sky > 0.0)
                                {
                                    float hitAlpha     = f0Roughness.a * f0Roughness.a;
                                    float coneAlpha    = guide.roughness * guide.roughness;
                                    float envRoughness = sqrt(min(sqrt(hitAlpha * hitAlpha + coneAlpha * coneAlpha), 1.0));
                                    envSpec            = specResponse * sky * MaterialEnvironment(direction, envRoughness);
                                }
                                vec3 skyT = vec3(0.0);
                                if (dot(envSpec, vec3(0.2126, 0.7152, 0.0722)) > 1e-4
                                    || (inSourceTile && any(greaterThan(glossyIrradiance, vec3(1e-4)))))
                                {
                                    vec3 origin = HybridTraceOrigin(hit.position, hit.normal, 0.0);
                                    skyT        = HardwareRayTransmittance(origin, direction, 1e20);
                                    radiance   += envSpec * skyT;
                                }
                                vec3 occluded = max(vec3(1.0) - skyT, vec3(0.0));
                                if (any(greaterThan(occluded, vec3(0.0))))
                                {
                                    radiance += specResponse * occluded * glossyIrradiance;
                                }
                            }
                        }
                        primRadiance = hitGain * radiance;
                    }
                }

                if (!needsBounce)
                {
                    if (hasPrimary)
                    {
                        glossyRaw[index * 2u] = vec4(primRadiance, 0.0);
                    }
                    float packedDist =
                        uintBitsToFloat(packHalf2x16(vec2(min(distance, 65000.0), min(directDistance, 65000.0))));
                    glossyRaw[index * 2u + 1u] = vec4(packedDist, glint);
                }
            }
        }
    }

    // Compact rare mirror / second-bounce / cache-miss / transmissive cells with subgroup ballot (zero barriers).
    uvec4 bounceBallot = subgroupBallot(needsBounce);
    uint  bounceCount  = subgroupBallotBitCount(bounceBallot);
    if (bounceCount > 0u)
    {
        uint bounceBase = 0u;
        if (subgroupElect())
        {
            bounceBase    = atomicAdd(glossyBounceArgs.w, bounceCount);
            uint newTotal = bounceBase + bounceCount;
            if (glossy.projection.w > 0.5)
            {
                atomicMax(glossyBounceArgs.x, (newTotal + 31u) >> 5u);
            }
            else
            {
                atomicMax(glossyBounceArgs.x, min(newTotal, 256u));
                atomicMax(glossyBounceArgs.y, (newTotal + 255u) >> 8u);
            }
        }
        bounceBase = subgroupBroadcastFirst(bounceBase);
        if (needsBounce)
        {
            uint slot              = bounceBase + subgroupBallotExclusiveBitCount(bounceBallot);
            glossyBounceList[slot] = uint(p.x) | (uint(p.y) << 16u);
        }
    }
}
