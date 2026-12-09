#ifndef ZEN_RAY_HIT_LIGHTING
#define ZEN_RAY_HIT_LIGHTING
// Hit shading runs in closest-hit shaders, in ray-query passes, and in passes
// that shade hits recorded by an earlier trace (HYBRID_RECORDED_HIT_SHADING).
#if defined(HYBRID_HARDWARE_PROVIDER) \
    && (!defined(HYBRID_RAY_PIPELINE) || defined(HYBRID_CLOSEST_HIT) || defined(HYBRID_RECORDED_HIT_SHADING))
#    include "environment_sampling.glsl"
#    include "ray_hit_material.glsl"
#    ifdef NATIVE_WORLD_CACHE_PIXEL
#        include "gather_ray_intensity.glsl"
#    endif
#    ifdef NATIVE_WORLD_CACHE
#        include "world_cache.glsl"
#    endif

// Ray hits use their own UV sets and transforms, never fragment derivatives or voxel-owner UVs.
vec4 RayHitTexture(HybridRayResult hit, int textureIndex, int set, TextureTransform transform, vec2 sampling)
{
    vec3 weights     = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);
    vec2 uv          = RaySurfaceUV(hit.triangle, weights, set);
    vec2 transformed = vec2(dot(transform.row0.xyz, vec3(uv, 1)), dot(transform.row1.xyz, vec3(uv, 1)));
#    ifdef HYBRID_ABLATE_MATERIAL
    return vec4(1);
#    else
    return MaterialBindingTextureLod0(textureIndex, transform, sampling, transformed);
#    endif
}

#    ifdef HYBRID_RESTIR
// Per-pixel ReSTIR traces shade diffuse-ray hits with the interpolated vertex normal: the
// normal map changed no gated quality metric there and cost 12% of the pass (HybridTraceProfile.md,
// stage 4). Reflection hits and every other ray-hit shader keep it.
bool hitSkipsNormalMap = false;
#    endif
vec3 RayHitNormal(HybridRayResult hit, Material material, vec3 weights)
{
    bool flipped;
    vec3 normal = RayHitVertexNormal(hit, weights, flipped);
#    if !defined(HYBRID_ABLATE_NORMAL) && !defined(HYBRID_ABLATE_MATERIAL)
    Vertex   a    = LoadRayHitVertex(indices[hit.triangle.x]);
    Vertex   b    = LoadRayHitVertex(indices[hit.triangle.x + 1u]);
    Vertex   c    = LoadRayHitVertex(indices[hit.triangle.x + 2u]);
    NodeData node = nodesData[hit.triangle.y];
#    endif
#    if !defined(HYBRID_ABLATE_NORMAL) && !defined(HYBRID_ABLATE_MATERIAL)
#        ifdef HYBRID_RESTIR
    if (material.normalTexIndex >= 0 && !hitSkipsNormalMap)
#        else
    if (material.normalTexIndex >= 0)
#        endif
    {
        vec4 tangent      = a.tangent * weights.x + b.tangent * weights.y + c.tangent * weights.z;
        vec3 t            = mat3(node.modelMatrix) * tangent.xyz;
        t                -= normal * dot(normal, t);
        float handedness  = tangent.w * sign(determinant(mat3(node.modelMatrix)));
        if (dot(t, t) < 1e-12 || abs(handedness) < 0.5)
        {
            vec2             uva           = RaySurfaceUV(hit.triangle, vec3(1, 0, 0), material.normalTexSet);
            vec2             uvb           = RaySurfaceUV(hit.triangle, vec3(0, 1, 0), material.normalTexSet);
            vec2             uvc           = RaySurfaceUV(hit.triangle, vec3(0, 0, 1), material.normalTexSet);
            TextureTransform transform     = material.textureTransforms[2];
            vec2             du            = vec2(dot(transform.row0.xy, uvb - uva), dot(transform.row1.xy, uvb - uva));
            vec2             dv            = vec2(dot(transform.row0.xy, uvc - uva), dot(transform.row1.xy, uvc - uva));
            float            determinantUV = du.x * dv.y - du.y * dv.x;
            if (abs(determinantUV) > 1e-12)
            {
                vec3 edgeB      = mat3(node.modelMatrix) * (b.position.xyz - a.position.xyz);
                vec3 edgeC      = mat3(node.modelMatrix) * (c.position.xyz - a.position.xyz);
                t               = (edgeB * dv.y - edgeC * du.y) / determinantUV;
                vec3 bitangent  = (edgeC * du.x - edgeB * dv.x) / determinantUV;
                t              -= normal * dot(normal, t);
                handedness      = sign(dot(cross(normal, t), bitangent));
            }
        }
        else if (flipped)
        {
            handedness = -handedness;
        }
        vec3 axis    = abs(normal.z) < 0.999 ? vec3(0, 0, 1) : vec3(0, 1, 0);
        t            = dot(t, t) > 1e-12 ? normalize(t) : normalize(cross(axis, normal));
        t            = flipped ? -t : t;
        mat3 basis   = mat3(t, cross(normal, t) * (handedness < 0.0 ? -1.0 : 1.0), normal);
        vec3 mapped  = MaterialNormalVector(RayHitTexture(hit, material.normalTexIndex, material.normalTexSet,
                                                          material.textureTransforms[2], material.textureSampling.xy)
                                                .xyz,
                                            material.normalEncoding.x, material.surfaceProperties.z);
        vec3 shading = basis * mapped;
        normal       = dot(shading, shading) > 1e-12 ? normalize(shading) : normal;
    }
#    endif
    return normal;
}

// Decode reflection lobes from all supported material extensions (consistent across default MaterialBuffer
// and --hybrid-hit-stream via LoadRayHitMaterial).
vec3 RayHitReflectance(HybridRayResult hit, Material material, float cosTheta1, out vec3 emission, out vec4 f0Roughness)
{
    uvec3 vertexIndices = RayVertexIndices(hit.triangle);
    vec3  weights       = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);
    // Sample the bound extension maps through one texture instruction. This keeps the
    // sampler/atlas arithmetic out of every individual material lobe.
    const uint reflectanceSlots = (1u << 0u) | (1u << 1u) | (1u << 4u) | (1u << 5u) | (1u << 7u) | (1u << 8u) | (1u << 9u)
                                | (1u << 11u) | (1u << 12u) | (1u << 13u) | (1u << 14u) | (1u << 16u);
    uint       pendingTextures  = reflectanceSlots;
    if (material.textureSampling.w >= 1.0)
    {
        pendingTextures &= uint(material.textureSampling.w) - 1u;
    }
    float tWeight = 1.0;
    while (pendingTextures != 0u)
    {
        uint slot                    = uint(findLSB(pendingTextures));
        pendingTextures             &= pendingTextures - 1u;
        MaterialTextureData binding  = materialData[hit.triangle.z].featureTextures[slot];
        vec4                texel    = RaySampleBoundFeature(binding, material.textureSampling.xy, vertexIndices, weights);
        switch (slot)
        {
            case 0u: material.clearcoatSheenSpecular.w *= texel.a; break;
            case 1u: material.specularColorIor.rgb *= texel.rgb; break;
            case 4u: material.clearcoatSheenSpecular.x *= texel.r; break;
            case 5u: material.clearcoatSheenSpecular.y *= texel.g; break;
            case 7u: material.sheenColorTransmission.rgb *= texel.rgb; break;
            case 8u: material.clearcoatSheenSpecular.z *= texel.a; break;
            case 9u: material.sheenColorTransmission.w *= texel.r; break;
            case 11u: material.volumeIridescence.z *= texel.r; break;
            case 12u: tWeight *= texel.g; break;
            case 13u: material.iridescenceAnisotropy.z *= texel.b; break;
            case 14u: material.diffuseTransmissionColorFactor.w *= texel.a; break;
            case 16u: material.volumeScatterColorRetroreflection.w *= texel.r; break;
        }
    }
    vec4  colorA = LoadRayHitVertex(vertexIndices.x).color;
    vec4  color  = colorA + (LoadRayHitVertex(vertexIndices.y).color - colorA) * hit.barycentrics.x
                 + (LoadRayHitVertex(vertexIndices.z).color - colorA) * hit.barycentrics.y;
    vec3  albedo;
    vec3  f0;
    float roughness;
    float metal = 0.0;
    if (material.surfaceProperties.w > 0.5)
    {
        MaterialTextureData diffuse  = material.featureTextures[2];
        MaterialTextureData specular = material.featureTextures[3];
        albedo         = material.diffuseFactor.rgb * color.rgb
                       * RayHitTexture(hit, int(diffuse.properties.x), int(diffuse.properties.y), diffuse.transform,
                                       material.textureSampling.xy)
                             .rgb;
        vec4 specGloss = RayHitTexture(hit, int(specular.properties.x), int(specular.properties.y), specular.transform,
                                       material.textureSampling.xy);
        vec4 specRough = MaterialSpecularRoughness(material.specularGlossiness, specGloss);
        f0             = specRough.rgb;
        roughness      = max(specRough.a, 0.04);
    }
    else
    {
        albedo        = material.baseColorFactor.rgb * color.rgb
                      * RayHitTexture(hit, material.bcTexIndex, material.bcTexSet, material.textureTransforms[0],
                                      material.textureSampling.xy)
                            .rgb;
        vec2 mr       = RayHitTexture(hit, material.mrTexIndex, material.mrTexSet, material.textureTransforms[1],
                                      material.textureSampling.xy)
                            .gb;
        metal         = clamp(material.metallicFactor * mr.y, 0.0, 1.0);
        roughness     = clamp(material.roughnessFactor * mr.x, 0.04, 1.0);
        bool  infIor  = material.specularColorIor.w == 0.0;
        float ior     = infIor ? 1e6 : max(material.specularColorIor.w, 1.0);
        float dielF0  = infIor ? 1.0 : ((ior - 1.0) / (ior + 1.0)) * ((ior - 1.0) / (ior + 1.0));
        float specW   = material.clearcoatSheenSpecular.w;
        vec3  specCol = material.specularColorIor.rgb;
        vec3  baseF0  = min(vec3(dielF0) * specCol, vec3(1.0)) * specW;
        f0            = mix(baseF0, clamp(albedo, vec3(0.0), vec3(1.0)), metal);
    }

    bool frontFace = material.materialProperties.z > 0.5 || dot(RayGeometricNormal(hit.triangle), hit.normal) >= 0.0;
    // KHR_materials_unlit: self-illuminated base color with zero diffuse/specular reflection.
    if (material.materialProperties.y > 0.5)
    {
        emission    = frontFace ? albedo : vec3(0.0);
        f0Roughness = vec4(0.0, 0.0, 0.0, 1.0);
        return vec3(0.0);
    }

    float transmission = material.sheenColorTransmission.w;

    float diffTrans    = material.diffuseTransmissionColorFactor.w;


    float ao           = 1.0;
    if (material.occlusionTexIndex >= 0 && material.materialProperties.x > 0.0)
    {
        float occSample = RayHitTexture(hit, material.occlusionTexIndex, material.aoTexSet, material.textureTransforms[3],
                                        material.textureSampling.xy)
                              .r;
        ao              = mix(1.0, occSample, material.materialProperties.x);
    }

    // KHR_materials_iridescence: lightweight thin-film spectral interference for secondary ray hits.
    if (material.volumeIridescence.z > 0.0)
    {
        float iridFactor = material.volumeIridescence.z;
        float iridIor    = max(material.volumeIridescence.w, 1.0);
        float thickness  = mix(material.iridescenceAnisotropy.x, material.iridescenceAnisotropy.y, tWeight);
        if (iridFactor > 0.0 && thickness > 0.0)
        {
            float sinTheta2Sq = (1.0 - cosTheta1 * cosTheta1) / (iridIor * iridIor);
            float cosTheta2   = sqrt(max(1.0 - sinTheta2Sq, 0.0));
            float opd         = 2.0 * iridIor * thickness * cosTheta2;
            vec3  phase       = 2.0 * HYBRID_PI * opd / vec3(650.0, 530.0, 460.0);
            float r12         = ((iridIor - 1.0) / (iridIor + 1.0)) * ((iridIor - 1.0) / (iridIor + 1.0));
            vec3 iridF0 = clamp(vec3(r12) + (1.0 - r12) * (0.5 + 0.5 * cos(phase)) * max(f0, vec3(0.08)), vec3(0.0), vec3(1.0));
            f0          = mix(f0, iridF0, iridFactor);
        }
    }

    vec3 reflectance  = material.surfaceProperties.w > 0.5 ? albedo * (1.0 - max(max(f0.r, f0.g), f0.b))
                                                           : albedo * (vec3(1.0) - f0) * (1.0 - metal);
    reflectance      *= (1.0 - transmission) * (1.0 - diffTrans) * ao;

    // KHR_materials_sheen: energy-conserving Charlie hemispherical reflectance (Estevez & Kulla 2017).
    if (any(greaterThan(material.sheenColorTransmission.rgb, vec3(0.0))))
    {
        vec3  sheenCol = material.sheenColorTransmission.rgb;
        float sheenMax = max(max(sheenCol.r, sheenCol.g), sheenCol.b);
        if (sheenMax > 0.0)
        {
            float sheenRough  = clamp(material.clearcoatSheenSpecular.z, 0.04, 1.0);
            float sheenAlbedo = clamp(0.30 * sheenRough * (0.75 + 0.25 * sheenRough), 0.0, 0.30);
            reflectance       = reflectance * (1.0 - sheenMax * sheenAlbedo) + sheenCol * (sheenAlbedo * ao);
        }
    }

    // KHR_materials_anisotropy: widen effective bounce roughness slightly along the anisotropic spread.
    if (material.iridescenceAnisotropy.z > 0.0)
    {
        float aniso = material.iridescenceAnisotropy.z;
        roughness   = clamp(mix(roughness, sqrt(roughness), 0.35 * aniso), 0.04, 1.0);
    }

    // KHR_materials_clearcoat: top-coat attenuation of base + clearcoat specular energy.
    float coatAttenuation = 1.0;
    if (material.clearcoatSheenSpecular.x > 0.0)
    {
        float coat       = material.clearcoatSheenSpecular.x;
        float coatRough  = clamp(material.clearcoatSheenSpecular.y, 0.04, 1.0);
        coatAttenuation  = clamp(1.0 - coat * 0.04, 0.0, 1.0);
        reflectance     *= coatAttenuation;
        f0               = clamp(f0 * coatAttenuation + vec3(0.04 * coat), vec3(0.0), vec3(1.0));
        roughness        = mix(roughness, min(roughness, coatRough), coat * 0.5);
    }

    // KHR_materials_retroreflection: preserve directional reflection boost into bounce lobe.
    if (material.volumeScatterColorRetroreflection.w > 0.0)
    {
        float retro = material.volumeScatterColorRetroreflection.w;
        f0          = mix(f0, min(f0 * 1.25 + vec3(0.04), vec3(1.0)), retro * 0.5);
    }

    f0Roughness = vec4(f0, roughness);
    emission    = vec3(0.0);
    if (gi.lighting.z != 0.0 && any(notEqual(material.emissiveFactor.rgb, vec3(0.0)))
        && (material.materialProperties.z > 0.5 || dot(RayGeometricNormal(hit.triangle), hit.normal) >= 0.0))
    {
        emission = material.emissiveFactor.rgb * gi.lighting.z * coatAttenuation
                 * RayHitTexture(hit, material.emissiveTexIndex, material.emissiveTexSet, material.textureTransforms[4],
                                 material.textureSampling.xy)
                       .rgb;
    }
    return reflectance;
}

vec3 RayHitReflectance(HybridRayResult hit, Material material, out vec3 emission, out vec4 f0Roughness)
{
    return RayHitReflectance(hit, material, 1.0, emission, f0Roughness);
}

// Diffuse-transmission weight (KHR_materials_diffuse_transmission + volume attenuation + volume scatter).
vec3 RayHitDiffuseTransmissionFactor(HybridRayResult hit, Material material)
{
    vec3 factor = vec3(0.0);
    if (material.diffuseTransmissionColorFactor.w > 0.0 && material.materialProperties.y <= 0.5)
    {
        uvec3 vertexIndices = RayVertexIndices(hit.triangle);
        vec3  weights       = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);
        float diffTrans =
            material.diffuseTransmissionColorFactor.w * RaySampleFeatureTexture(material, 14, vertexIndices, weights).a;
        if (diffTrans > 0.0)
        {
            vec3 diffColor =
                material.diffuseTransmissionColorFactor.rgb * RaySampleFeatureTexture(material, 15, vertexIndices, weights).rgb;
            float transmission = material.sheenColorTransmission.w;
            if (transmission > 0.0)
            {
                transmission *= RaySampleFeatureTexture(material, 9, vertexIndices, weights).r;
            }
            float metal   = RaySampleMetallic(material, vertexIndices, weights);
            vec3  fresnel = RayDielectricFresnel(material, vertexIndices, weights, 0.5);
            vec3  att     = vec3(1.0);
            float thick   = material.volumeIridescence.x * RaySampleFeatureTexture(material, 10, vertexIndices, weights).g;
            if (thick > 0.0 && material.volumeIridescence.y > 0.0)
            {
                vec3  scale = nodesData[hit.triangle.y].surfaceScale.xyz;
                float slabD = thick * (scale.x + scale.y + scale.z) / 3.0;
                att = pow(max(material.attenuationColorDispersion.rgb, vec3(1e-6)), vec3(slabD / material.volumeIridescence.y));
            }
            vec3 ms = material.volumeScatterColorRetroreflection.rgb;
            vec3 ss = vec3(0.0);
            if (any(greaterThan(ms, vec3(0.0))))
            {
                vec3 tr = 4.09712 + 4.20863 * ms - sqrt(9.59217 + 41.6808 * ms + 17.7126 * ms * ms);
                ss      = clamp(vec3(1.0) - tr * tr, vec3(0.0), vec3(1.0));
            }
            factor =
                (vec3(1.0) - fresnel) * (1.0 - metal) * (1.0 - transmission) * diffColor * diffTrans * att * (vec3(1.0) - ss);
        }
    }
    return factor;
}
#    ifndef HYBRID_RECORDED_HIT_SHADING
#        ifdef NATIVE_WORLD_CACHE_PIXEL
#            include "ray_hit_bounce.glsl"
#        endif
#        include "sampled_hit_diffuse.glsl"
#        ifdef NATIVE_GLOSSY_CACHE
#            include "glossy_hit_lighting.glsl"
#        endif
// Evaluate the hit material for cache lookup or endpoint shading.
vec3 HardwareHitRadiance(HybridRayResult hit, uint seed)
{
    Material material = LoadRayHitMaterial(hit.triangle.z);
    vec3     weights  = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);
    vec3     emission;
#        ifdef NATIVE_WORLD_CACHE_PIXEL
    vec3 normal, reflectance;
    vec4 cacheNormal;
    if (worldCache.lightCount.w != 0u)
    {
        // Match probe hits on conductors and glossy secondary surfaces as well as on diffuse ones.
        bool flipped;
        normal      = RayHitVertexNormal(hit, weights, flipped);
        reflectance = RayHitBounceReflectance(hit, material, normal, -gl_WorldRayDirectionEXT, emission, cacheNormal);
    }
    else
    {
        vec4 f0Roughness;
        normal = RayHitNormal(hit, material, weights);
#            ifdef HYBRID_CLOSEST_HIT
        float cosTheta1 = clamp(dot(normal, -gl_WorldRayDirectionEXT), 0.0, 1.0);
#            else
        float cosTheta1 = 1.0;
#            endif
        reflectance = RayHitReflectance(hit, material, cosTheta1, emission, f0Roughness);
        cacheNormal = vec4(normal, 1.0);
    }
#        else
    vec4 f0Roughness;
    vec3 normal = RayHitNormal(hit, material, weights);
#            ifdef HYBRID_CLOSEST_HIT
    float cosTheta1 = clamp(dot(normal, -gl_WorldRayDirectionEXT), 0.0, 1.0);
#            else
    float cosTheta1 = 1.0;
#            endif
    vec3 reflectance = RayHitReflectance(hit, material, cosTheta1, emission, f0Roughness);
#            ifdef NATIVE_GLOSSY_CACHE
    if ((hitPayload.skipNormalMap & (kGlossyDirectCone | kGlossySampledRough | kGlossyMirrorEndpoint)) == kGlossyDirectCone)
    {
        return any(greaterThan(f0Roughness.rgb, vec3(0)))
                 ? SampledHitLights(hit, normal, seed, true, vec3(0), f0Roughness, vec3(0))
                 : vec3(0);
    }
#            endif
#        endif
#        ifdef HYBRID_COUNT_RAYS
    uint previousPurpose = issuedRayPurpose;
    issuedRayPurpose     = 1u;
#        endif
    vec3 radiance = emission;
    vec3 diffuse  = vec3(0);
#        if defined(NATIVE_WORLD_CACHE)
#            if defined(NATIVE_GLOSSY_CACHE)
    bool mirror = (hitPayload.skipNormalMap & kGlossyMirrorEndpoint) != 0u;
#            endif
    bool worldFound, worldUsable;
#            ifdef NATIVE_WORLD_CACHE_PIXEL
    diffuse                   = WorldLookup(hit.position, hit.normal, cacheNormal.xyz, worldFound, worldUsable) * cacheNormal.w;
    hitPayload.skipNormalMap |= worldUsable ? HYBRID_HIT_HAS_WORLD_ESTIMATE : 0u;
    if (!worldUsable)
    {
        diffuse = WorldMissDiffuse(hit, normal, seed);
    }
    if ((hitPayload.skipNormalMap & 7u) == 3u)
    {
        WorldCountProbe(seed, hit.position, hit.normal, worldFound, worldUsable);
    }
#            elif defined(NATIVE_GLOSSY_CACHE)
    vec3 glossyIrradiance = vec3(0), directIrradiance = vec3(0);
    if (!mirror)
    {
        bool separateDirect = (hitPayload.skipNormalMap & (kGlossySampleLocalLights | kGlossyDirectCone)) != 0u;
        bool localResponse  = separateDirect && worldCache.lightCount.x != 0u && any(greaterThan(f0Roughness.rgb, vec3(0)));
        bool includeDirect  = !separateDirect || localResponse || any(greaterThan(reflectance, vec3(0)));
        uint worldSampledSlot;
        glossyIrradiance = WorldLookup(hit.position, hit.normal, normal, (hitPayload.skipNormalMap & 16u) != 0u,
                                       WorldFeedbackSelection(seed), includeDirect, worldFound, worldUsable, worldSampledSlot);
        if (includeDirect)
        {
            diffuse = worldUsable ? glossyIrradiance : WorldMissDiffuse(hit, normal, seed);
            bool found;
            glossyIrradiance = separateDirect ? WorldEvaluate(worldSampledSlot, hit.normal, normal, false, found) : diffuse;
            if (localResponse)
            {
                directIrradiance = diffuse;
                if (worldUsable)
                {
                    directIrradiance = WorldEvaluateRecords(worldSampledSlot, hit.normal, normal, WORLD_DIRECT_RECORD,
                                                            WORLD_DIRECT_RECORD, found);
                    if (!found)
                    {
                        directIrradiance = WorldMissDiffuse(hit, normal, seed);
                    }
                }
            }
        }
        if ((hitPayload.skipNormalMap & 7u) == 3u)
        {
            WorldCountProbe(seed, hit.position, hit.normal, worldFound, worldUsable);
        }
    }
#            else
    diffuse = WorldLookup(hit.position, hit.normal, normal, (hitPayload.skipNormalMap & 16u) != 0u,
                          WorldFeedbackSelection(seed), worldFound, worldUsable);
#                if defined(NATIVE_CACHE_MISS_TRANSPORT)
    if (!worldUsable)
    {
        diffuse = WorldMissDiffuse(hit, normal, seed);
    }
#                endif
    if ((hitPayload.skipNormalMap & 7u) == 3u)
    {
        WorldCountProbe(seed, hit.position, hit.normal, worldFound, worldUsable);
    }
#            endif
#            if defined(NATIVE_GLOSSY_CACHE)
    bool returnLobe          = (hitPayload.skipNormalMap & kGlossyReturnLobe) != 0u && material.surfaceProperties.y != 2.0
                            && hitPayload.continuation == 0u;
    hitPayload.reflectedLobe = uvec2(0);
    radiance += GlossyHitLighting(hit, normal, seed, mirror ? reflectance : vec3(0), f0Roughness, returnLobe, glossyIrradiance,
                                  directIrradiance);
#            endif
#        else
    diffuse = SampledHitDiffuse(hit, normal, seed, true);
#        endif
    vec3 diffuseTransmission = vec3(0.0);
    vec3 diffTransFactor     = RayHitDiffuseTransmissionFactor(hit, material);
    if (any(greaterThan(diffTransFactor, vec3(0.0))))
    {
        HybridRayResult backHit = hit;
        backHit.normal          = -hit.normal;
#        ifdef NATIVE_GLOSSY_CACHE
        vec3 backDiffuse = mirror ? GlossyHitLighting(backHit, -normal, seed, vec3(1), vec4(0), false, vec3(0), vec3(0))
                                  : SampledHitDiffuse(backHit, -normal, seed ^ 0x51a7c3u, true);
#        else
        vec3 backDiffuse = SampledHitDiffuse(backHit, -normal, seed ^ 0x51a7c3u, true);
#        endif
        diffuseTransmission = diffTransFactor * backDiffuse;
    }
#        ifdef HYBRID_COUNT_RAYS
    issuedRayPurpose = previousPurpose;
#        endif
#        if defined(NATIVE_WORLD_CACHE) && !defined(NATIVE_WORLD_CACHE_PIXEL)
    return radiance + reflectance * diffuse + diffuseTransmission;
#        else
    return (radiance + reflectance * diffuse + diffuseTransmission) * gi.volume.w;
#        endif
}
#    endif
#endif

// Passes that only shade recorded hits or run as closest-hit stages trace nothing themselves.
#if !defined(HYBRID_RECORDED_HIT_SHADING) && !defined(HYBRID_CLOSEST_HIT)
#    ifdef HYBRID_HARDWARE_PROVIDER
#        include "ray_layer_transport.glsl"
#    endif
vec3 TraceHitRadiance(HybridRayResult hit, vec3 direction, vec3 origin, uint seed, out bool rejected)
{
    vec3 value;
#    ifdef HYBRID_HARDWARE_PROVIDER
#        if defined(HYBRID_RAY_PIPELINE) && !defined(HYBRID_CLOSEST_HIT)
    bool materialAvailable = hitPayload.material != 0xffffffffu;
#        else
    bool materialAvailable = hit.triangle.x != 0xffffffffu;
#        endif
    if (hit.hit && materialAvailable)
    {
        rejected       = false;
        RayLayer first = ReadRayLayer(hit, direction, seed, value);
        if (first.crossing != 0u)
        {
            float skyScale  = sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y * gi.volume.w;
            value          += TransmittedHitRadiance(first, direction, length(hit.position - origin), seed, skyScale);
        }
    }
    else
#    endif
    {
#    if defined(HYBRID_FIELD_WORLD_CACHE)
        value = NativeFieldRadiance(hit, seed, rejected) * gi.volume.w;
#    elif !defined(HYBRID_HARDWARE_PROVIDER) || defined(HYBRID_FIELD_TRAVERSAL)
        value = HitRadiance(hitRadiance, hitNormal, hit, direction, false, rejected);
#    else
        // A HW hit without surface metadata is unavailable, never a voxel-cache fallback.
        value    = vec3(0);
        rejected = hit.hit;
#    endif
    }
    return value;
}

void PrepareRayHitLighting(uint seed, bool diffuse, uint feature)
{
#    if defined(HYBRID_RAY_PIPELINE) && !defined(HYBRID_CLOSEST_HIT)
    rayShading = uvec3(seed, 0u, feature);
#        ifdef HYBRID_RESTIR
    rayShading.y = uint(diffuse);
#        endif
#    elif defined(HYBRID_RESTIR)
    hitSkipsNormalMap = diffuse;
#    endif
}
#endif
#endif
