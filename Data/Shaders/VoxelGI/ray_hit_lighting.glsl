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
#    ifdef GLOSSY_RAY_QUERY
#        define RAY_WORLD_DIRECTION hitPayload.rayDirection
#        define RAY_HIT_T           hitPayload.hitDistance
#    else
#        define RAY_WORLD_DIRECTION gl_WorldRayDirectionEXT
#        define RAY_HIT_T           gl_HitTEXT
#    endif

// Ray hits use their own UV sets and transforms, never fragment derivatives or voxel-owner UVs.
vec4 RayHitTexture(HybridRayResult hit, int textureIndex, int set, TextureTransform transform, vec2 sampling)
{
#    ifdef HYBRID_ABLATE_MATERIAL
    return vec4(1);
#    else
    if (textureIndex < 0)
    {
        return vec4(1);
    }
    vec3 weights     = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);
    vec2 uv          = RaySurfaceUV(hit.triangle, weights, set);
    vec2 transformed = vec2(dot(transform.row0.xyz, vec3(uv, 1)), dot(transform.row1.xyz, vec3(uv, 1)));
    return MaterialBindingTextureLod0(textureIndex, transform, sampling, transformed);
#    endif
}

vec4 RayHitTexture(uvec3 vertexIndices, vec3 weights, MaterialTextureData tex, vec2 sampling)
{
#    ifdef HYBRID_ABLATE_MATERIAL
    return vec4(1);
#    else
    int textureIndex = int(tex.properties.x);
    if (textureIndex < 0)
    {
        return vec4(1);
    }
    vec2 uv          = RaySurfaceUV(vertexIndices, weights, int(tex.properties.y));
    vec2 transformed = vec2(dot(tex.transform.row0.xyz, vec3(uv, 1)), dot(tex.transform.row1.xyz, vec3(uv, 1)));
    return MaterialBindingTextureLod0(textureIndex, tex.transform, sampling, transformed);
#    endif
}

#    ifdef HYBRID_RESTIR
// Per-pixel ReSTIR traces shade diffuse-ray hits with the interpolated vertex normal: the
// normal map changed no gated quality metric there and cost 12% of the pass (HybridTraceProfile.md,
// stage 4). Reflection hits and every other ray-hit shader keep it.
bool hitSkipsNormalMap = false;
#    endif
vec3 RayHitNormal(HybridRayResult hit, vec3 weights)
{
    bool flipped;
    vec3 normal = RayHitVertexNormal(hit, weights, flipped);
#    if !defined(HYBRID_ABLATE_NORMAL) && !defined(HYBRID_ABLATE_MATERIAL)
    uint matIndex = hit.triangle.z;
#        ifdef HYBRID_RESTIR
    if (!hitSkipsNormalMap && LoadRayHitNormalTexIndex(matIndex) >= 0)
#        else
    if (LoadRayHitNormalTexIndex(matIndex) >= 0)
#        endif
    {
        MaterialTextureData normalTex  = LoadRayHitMaterialTexture(matIndex, 2u);
        uvec3               v          = RayVertexIndices(hit.triangle);
        vec4                tangent    = LoadRayHitVertexTangent(v.x) * weights.x + LoadRayHitVertexTangent(v.y) * weights.y
                                       + LoadRayHitVertexTangent(v.z) * weights.z;
        mat3                mModel     = mat3(nodesData[hit.triangle.y].modelMatrix);
        vec3                t          = mModel * tangent.xyz;
        t                             -= normal * dot(normal, t);
        float               handedness = tangent.w * sign(determinant(mModel));
        if (dot(t, t) < 1e-12 || abs(handedness) < 0.5)
        {
            int              normalSet     = int(normalTex.properties.y);
            vec2             uva           = RaySurfaceUV(v, vec3(1, 0, 0), normalSet);
            vec2             uvb           = RaySurfaceUV(v, vec3(0, 1, 0), normalSet);
            vec2             uvc           = RaySurfaceUV(v, vec3(0, 0, 1), normalSet);
            TextureTransform transform     = normalTex.transform;
            vec2             du            = vec2(dot(transform.row0.xy, uvb - uva), dot(transform.row1.xy, uvb - uva));
            vec2             dv            = vec2(dot(transform.row0.xy, uvc - uva), dot(transform.row1.xy, uvc - uva));
            float            determinantUV = du.x * dv.y - du.y * dv.x;
            if (abs(determinantUV) > 1e-12)
            {
                vec3 posA       = vertices[v.x].position.xyz;
                vec3 edgeB      = mModel * (vertices[v.y].position.xyz - posA);
                vec3 edgeC      = mModel * (vertices[v.z].position.xyz - posA);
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
        vec3 axis     = abs(normal.z) < 0.999 ? vec3(0, 0, 1) : vec3(0, 1, 0);
        t             = dot(t, t) > 1e-12 ? normalize(t) : normalize(cross(axis, normal));
        t             = flipped ? -t : t;
        mat3 basis    = mat3(t, cross(normal, t) * (handedness < 0.0 ? -1.0 : 1.0), normal);
        vec2 sampling = HIT_MAT_FIELD(matIndex, textureSampling).xy;
        vec3 mapped   = MaterialNormalVector(RayHitTexture(v, weights, normalTex, sampling).xyz,
                                             HIT_MAT_FIELD(matIndex, normalEncoding).x,
                                             HIT_MAT_FIELD(matIndex, surfaceProperties).z);
        vec3 shading  = basis * mapped;
        normal        = dot(shading, shading) > 1e-12 ? normalize(shading) : normal;
    }
#    endif
    return normal;
}

// Decode reflection lobes directly from MaterialBuffer or RayHitMaterials without copying Material to the local stack.
vec3 RayHitReflectance(HybridRayResult hit, float cosTheta1, out vec3 emission, out vec4 f0Roughness)
{
    uint  matIndex        = hit.triangle.z;
    uvec3 vertexIndices   = RayVertexIndices(hit.triangle);
    vec3  weights         = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);
    vec4  surfProp        = HIT_MAT_FIELD(matIndex, surfaceProperties);
    vec4  matProp         = HIT_MAT_FIELD(matIndex, materialProperties);
    vec4  textureSampling = HIT_MAT_FIELD(matIndex, textureSampling);
    vec2  sampling        = textureSampling.xy;
    bool  hasExtraTex     = RayHitHasExtraTextures(matIndex);

    vec4  clearcoatSheenSpecular = HIT_MAT_FIELD(matIndex, clearcoatSheenSpecular);
    vec4  specularColorIor       = HIT_MAT_FIELD(matIndex, specularColorIor);
    vec4  sheenColorTransmission = HIT_MAT_FIELD(matIndex, sheenColorTransmission);
    float iridFactor             = HIT_MAT_FIELD(matIndex, volumeIridescence).z;
    float aniso                  = HIT_MAT_FIELD(matIndex, iridescenceAnisotropy).z;
    vec4  diffuseTransmission    = HIT_MAT_FIELD(matIndex, diffuseTransmissionColorFactor);
    float retro                  = HIT_MAT_FIELD(matIndex, volumeScatterColorRetroreflection).w;
    float tWeight                = 1.0;

    // Sample the bound extension maps through one texture instruction. This keeps the
    // sampler/atlas arithmetic out of every individual material lobe.
    if (matProp.y <= 0.5 && hasExtraTex)
    {
        const uint reflectanceSlots = (1u << 0u) | (1u << 1u) | (1u << 4u) | (1u << 5u) | (1u << 7u) | (1u << 8u) | (1u << 9u)
                                    | (1u << 11u) | (1u << 12u) | (1u << 13u) | (1u << 14u) | (1u << 15u) | (1u << 16u);
        uint pendingTextures = reflectanceSlots;
        if (textureSampling.w >= 1.0)
        {
            pendingTextures &= uint(textureSampling.w) - 1u;
        }
        while (pendingTextures != 0u)
        {
            uint slot                   = uint(findLSB(pendingTextures));
            pendingTextures            &= pendingTextures - 1u;
            MaterialTextureData binding = materialData[matIndex].featureTextures[slot];
            vec4                texel   = RaySampleBoundFeature(binding, sampling, vertexIndices, weights);
            switch (slot)
            {
                case 0u: clearcoatSheenSpecular.w *= texel.a; break;
                case 1u: specularColorIor.rgb *= texel.rgb; break;
                case 4u: clearcoatSheenSpecular.x *= texel.r; break;
                case 5u: clearcoatSheenSpecular.y *= texel.g; break;
                case 7u: sheenColorTransmission.rgb *= texel.rgb; break;
                case 8u: clearcoatSheenSpecular.z *= texel.a; break;
                case 9u: sheenColorTransmission.w *= texel.r; break;
                case 11u: iridFactor *= texel.r; break;
                case 12u: tWeight *= texel.g; break;
                case 13u: aniso *= texel.b; break;
                case 14u: diffuseTransmission.w *= texel.a; break;
                case 15u: diffuseTransmission.rgb *= texel.rgb; break;
                case 16u: retro *= texel.r; break;
            }
        }
    }

    vec4 colorA = LoadRayHitVertexColor(vertexIndices.x);
    vec4 color  = colorA + (LoadRayHitVertexColor(vertexIndices.y) - colorA) * hit.barycentrics.x
                + (LoadRayHitVertexColor(vertexIndices.z) - colorA) * hit.barycentrics.y;
    vec3  albedo;
    vec3  f0;
    float roughness;
    float metal    = 0.0;
    bool  specMode = surfProp.w > 0.5;
    if (specMode)
    {
        albedo         = LoadRayHitBaseColorFactor(matIndex, true).rgb * color.rgb
                       * RayHitTexture(vertexIndices, weights, LoadRayHitMaterialTexture(matIndex, 0u), sampling).rgb;
        vec4 specGloss = RayHitTexture(vertexIndices, weights, LoadRayHitMaterialTexture(matIndex, 1u), sampling);
        vec4 specRough = MaterialSpecularRoughness(LoadRayHitSpecularGlossiness(matIndex), specGloss);
        f0             = specRough.rgb;
        roughness      = max(specRough.a, 0.04);
    }
    else
    {
        albedo        = LoadRayHitBaseColorFactor(matIndex, false).rgb * color.rgb
                      * RayHitTexture(vertexIndices, weights, LoadRayHitMaterialTexture(matIndex, 0u), sampling).rgb;
        vec2 mr       = RayHitTexture(vertexIndices, weights, LoadRayHitMaterialTexture(matIndex, 1u), sampling).gb;
        vec2 factors  = LoadRayHitMetallicRoughnessFactors(matIndex);
        metal         = clamp(factors.x * mr.y, 0.0, 1.0);
        roughness     = clamp(factors.y * mr.x, 0.04, 1.0);
        bool  infIor  = specularColorIor.w == 0.0;
        float ior     = infIor ? 1e6 : max(specularColorIor.w, 1.0);
        float dielF0  = infIor ? 1.0 : ((ior - 1.0) / (ior + 1.0)) * ((ior - 1.0) / (ior + 1.0));
        float specW   = clearcoatSheenSpecular.w;
        vec3  specCol = specularColorIor.rgb;
        vec3  baseF0  = min(vec3(dielF0) * specCol, vec3(1.0)) * specW;
        f0            = mix(baseF0, clamp(albedo, vec3(0.0), vec3(1.0)), metal);
    }

    // KHR_materials_unlit: self-illuminated base color with zero diffuse/specular reflection.
    if (matProp.y > 0.5)
    {
        bool frontFace = matProp.z > 0.5 || dot(RayGeometricNormal(hit.triangle), hit.normal) >= 0.0;
        emission       = frontFace ? albedo : vec3(0.0);
        f0Roughness    = vec4(0.0, 0.0, 0.0, 1.0);
        return vec3(0.0);
    }

    float transmission = sheenColorTransmission.w;

    float ao = 1.0;
    if (hasExtraTex && matProp.x > 0.0)
    {
        int occTexIndex = materialData[matIndex].occlusionTexIndex;
        if (occTexIndex >= 0)
        {
            float occSample = RaySampleBoundSlot(occTexIndex, materialData[matIndex].aoTexSet,
                                                 materialData[matIndex].textureTransforms[3], sampling, vertexIndices, weights)
                                  .r;
            ao = mix(1.0, occSample, matProp.x);
        }
    }

    // KHR_materials_iridescence: lightweight thin-film spectral interference for secondary ray hits.
    if (iridFactor > 0.0)
    {
        float iridIor   = max(HIT_MAT_FIELD(matIndex, volumeIridescence).w, 1.0);
        vec2  thickRange = HIT_MAT_FIELD(matIndex, iridescenceAnisotropy).xy;
        float thickness = mix(thickRange.x, thickRange.y, tWeight);
        if (thickness > 0.0)
        {
            float sinTheta2Sq = (1.0 - cosTheta1 * cosTheta1) / (iridIor * iridIor);
            float cosTheta2   = sqrt(max(1.0 - sinTheta2Sq, 0.0));
            float opd         = 2.0 * iridIor * thickness * cosTheta2;
            vec3  phase       = 2.0 * HYBRID_PI * opd / vec3(650.0, 530.0, 460.0);
            float r12         = ((iridIor - 1.0) / (iridIor + 1.0)) * ((iridIor - 1.0) / (iridIor + 1.0));
            vec3  iridF0 = clamp(vec3(r12) + (1.0 - r12) * (0.5 + 0.5 * cos(phase)) * max(f0, vec3(0.08)), vec3(0.0), vec3(1.0));
            f0           = mix(f0, iridF0, iridFactor);
        }
    }

    vec3 reflectance  = specMode ? albedo * (1.0 - max(max(f0.r, f0.g), f0.b)) : albedo * (vec3(1.0) - f0) * (1.0 - metal);
    reflectance *= 1.0 - diffuseTransmission.w;
    if (diffuseTransmission.w > 0.0)
    {
        vec3 scatter = HIT_MAT_FIELD(matIndex, volumeScatterColorRetroreflection).rgb;
        if (any(greaterThan(scatter, vec3(0.0))))
        {
            vec3 fresnel = RayDielectricFresnelIndex(matIndex, vertexIndices, weights, cosTheta1);
            reflectance += (vec3(1.0) - fresnel) * (1.0 - metal) * diffuseTransmission.rgb
                         * diffuseTransmission.w * MultiscatterToSingleScatter(scatter);
        }
    }
    reflectance *= (1.0 - transmission) * ao;

    // KHR_materials_sheen: energy-conserving Charlie hemispherical reflectance (Estevez & Kulla 2017).
    if (any(greaterThan(sheenColorTransmission.rgb, vec3(0.0))))
    {
        vec3  sheenCol = sheenColorTransmission.rgb;
        float sheenMax = max(max(sheenCol.r, sheenCol.g), sheenCol.b);
        if (sheenMax > 0.0)
        {
            float sheenRough  = clamp(clearcoatSheenSpecular.z, 0.04, 1.0);
            float sheenAlbedo = clamp(0.30 * sheenRough * (0.75 + 0.25 * sheenRough), 0.0, 0.30);
            reflectance       = reflectance * (1.0 - sheenMax * sheenAlbedo) + sheenCol * (sheenAlbedo * ao);
        }
    }

    // KHR_materials_anisotropy: widen effective bounce roughness slightly along the anisotropic spread.
    if (aniso > 0.0)
    {
        roughness = clamp(mix(roughness, sqrt(roughness), 0.35 * aniso), 0.04, 1.0);
    }

    // KHR_materials_clearcoat: top-coat attenuation of base + clearcoat specular energy.
    float coatAttenuation = 1.0;
    if (clearcoatSheenSpecular.x > 0.0)
    {
        float coat       = clearcoatSheenSpecular.x;
        float coatRough  = clamp(clearcoatSheenSpecular.y, 0.04, 1.0);
        coatAttenuation  = clamp(1.0 - coat * 0.04, 0.0, 1.0);
        reflectance     *= coatAttenuation;
        f0               = clamp(f0 * coatAttenuation + vec3(0.04 * coat), vec3(0.0), vec3(1.0));
        roughness        = mix(roughness, min(roughness, coatRough), coat * 0.5);
    }

    // KHR_materials_retroreflection: preserve directional reflection boost into bounce lobe.
    if (retro > 0.0)
    {
        f0 = mix(f0, min(f0 * 1.25 + vec3(0.04), vec3(1.0)), retro * 0.5);
    }

    f0Roughness = vec4(f0, roughness);
    emission    = vec3(0.0);
    if (gi.lighting.z != 0.0)
    {
        vec3 emissiveFactor = HIT_MAT_FIELD(matIndex, emissiveFactor).rgb;
        if (any(notEqual(emissiveFactor, vec3(0.0)))
            && (matProp.z > 0.5 || dot(RayGeometricNormal(hit.triangle), hit.normal) >= 0.0))
        {
            emission = emissiveFactor * gi.lighting.z * coatAttenuation
                     * RayHitTexture(vertexIndices, weights, LoadRayHitMaterialTexture(matIndex, 3u), sampling).rgb;
        }
    }
    return reflectance;
}

vec3 RayHitReflectance(HybridRayResult hit, out vec3 emission, out vec4 f0Roughness)
{
    return RayHitReflectance(hit, 1.0, emission, f0Roughness);
}

// Diffusely transmitted irradiance enters on the opposite side of the authored slab.
HybridRayResult RayDiffuseBackHit(HybridRayResult hit, float slabDepth)
{
    hit.normal = -hit.normal;
    hit.position += hit.normal * slabDepth;
    hit.cell = ivec3(floor((hit.position - gi.gridMinVoxelSize.xyz) / gi.gridMinVoxelSize.w));
    return hit;
}

// Diffuse-transmission weight (KHR_materials_diffuse_transmission + volume attenuation + volume scatter).
vec3 RayHitDiffuseTransmissionFactor(HybridRayResult hit, out float slabDepth)
{
    slabDepth = 0.0;
    vec3  factor   = vec3(0.0);
    uint  matIndex = hit.triangle.z;
    vec4  diffProp = HIT_MAT_FIELD(matIndex, diffuseTransmissionColorFactor);
    if (diffProp.w > 0.0 && HIT_MAT_FIELD(matIndex, materialProperties).y <= 0.5)
    {
        uvec3 vertexIndices = RayVertexIndices(hit.triangle);
        vec3  weights       = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);
        vec2  sampling      = HIT_MAT_FIELD(matIndex, textureSampling).xy;
        float diffTrans =
            diffProp.w * RaySampleBoundFeature(materialData[matIndex].featureTextures[14], sampling, vertexIndices, weights).a;
        if (diffTrans > 0.0)
        {
            vec3 diffColor =
                diffProp.rgb * RaySampleBoundFeature(materialData[matIndex].featureTextures[15], sampling, vertexIndices, weights).rgb;
            float transmission = HIT_MAT_FIELD(matIndex, sheenColorTransmission).w;
            if (transmission > 0.0)
            {
                transmission *=
                    RaySampleBoundFeature(materialData[matIndex].featureTextures[9], sampling, vertexIndices, weights).r;
            }
            bool  specMode = HIT_MAT_FIELD(matIndex, surfaceProperties).w > 0.5;
            float metal    = RaySampleMetallicIndex(matIndex, specMode, vertexIndices, weights);
            vec3  fresnel  = RayDielectricFresnelIndex(matIndex, vertexIndices, weights, 0.5);
            vec3  att      = vec3(1.0);
            vec4  volIrid  = HIT_MAT_FIELD(matIndex, volumeIridescence);
            float thick =
                volIrid.x * RaySampleBoundFeature(materialData[matIndex].featureTextures[10], sampling, vertexIndices, weights).g;
            if (thick > 0.0)
            {
                vec3  scale = nodesData[hit.triangle.y].surfaceScale.xyz;
                slabDepth = thick * (scale.x + scale.y + scale.z) / 3.0;
                if (volIrid.y > 0.0)
                {
                    att = pow(max(HIT_MAT_FIELD(matIndex, attenuationColorDispersion).rgb, vec3(1e-6)), vec3(slabDepth / volIrid.y));
                }
            }
            vec3 ss = MultiscatterToSingleScatter(HIT_MAT_FIELD(matIndex, volumeScatterColorRetroreflection).rgb);
            // The rear hemisphere supplies both the unscattered and the back-lit scattered terms.
            factor = (vec3(1.0) - fresnel) * (1.0 - metal) * (1.0 - transmission) * diffColor * diffTrans * att
                   * (vec3(1.0) - ss) * (vec3(1.0) + ss);
        }
    }
    return factor;
}
vec3 RayHitDiffuseTransmissionFactor(HybridRayResult hit)
{
    float slabDepth;
    return RayHitDiffuseTransmissionFactor(hit, slabDepth);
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
    vec3 weights = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);
    vec3 emission;
#        ifdef NATIVE_WORLD_CACHE_PIXEL
    vec3 normal, reflectance;
    vec4 cacheNormal;
    if (worldCache.lightCount.w != 0u)
    {
        // Match probe hits on conductors and glossy secondary surfaces as well as on diffuse ones.
        bool flipped;
        normal      = RayHitVertexNormal(hit, weights, flipped);
        reflectance = RayHitBounceReflectance(hit, normal, -RAY_WORLD_DIRECTION, emission, cacheNormal);
    }
    else
    {
        vec4 f0Roughness;
        normal = RayHitNormal(hit, weights);
#            if defined(HYBRID_CLOSEST_HIT) || defined(GLOSSY_RAY_QUERY)
        float cosTheta1 = clamp(dot(normal, -RAY_WORLD_DIRECTION), 0.0, 1.0);
#            else
        float cosTheta1 = 1.0;
#            endif
        reflectance = RayHitReflectance(hit, cosTheta1, emission, f0Roughness);
        cacheNormal = vec4(normal, 1.0);
    }
#        else
    vec4 f0Roughness;
    vec3 normal = RayHitNormal(hit, weights);
#            if defined(HYBRID_CLOSEST_HIT) || defined(GLOSSY_RAY_QUERY)
    float cosTheta1 = clamp(dot(normal, -RAY_WORLD_DIRECTION), 0.0, 1.0);
#            else
    float cosTheta1 = 1.0;
#            endif
    vec3 reflectance = RayHitReflectance(hit, cosTheta1, emission, f0Roughness);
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
        bool separateDirect =
            (hitPayload.skipNormalMap & (kGlossyPairedDirect | kGlossySampleLocalLights | kGlossyDirectCone)) != 0u;
        bool localResponse  = separateDirect && worldCache.lightCount.x != 0u && any(greaterThan(f0Roughness.rgb, vec3(0)));
        bool includeDirect  = !separateDirect || localResponse || any(greaterThan(reflectance, vec3(0)));
        uint worldSampledSlot;
        glossyIrradiance = WorldLookup(hit.position, hit.normal, normal, (hitPayload.skipNormalMap & 16u) != 0u,
                                       WorldFeedbackSelection(seed), includeDirect, worldFound, worldUsable, worldSampledSlot);
        if (includeDirect)
        {
            diffuse = worldUsable ? glossyIrradiance : WorldMissDiffuse(hit, normal, seed);
            bool found;
            // Diffuse shading can use cached direct irradiance. A blocked reflection ray
            // uses only indirect light here. The direct record has no specular lobe or light visibility for that ray.
            glossyIrradiance = WorldEvaluate(worldSampledSlot, hit.normal, normal, false, found);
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
    bool returnLobe          = (hitPayload.skipNormalMap & kGlossyReturnLobe) != 0u
                            && HIT_MAT_FIELD(hit.triangle.z, surfaceProperties).y != 2.0
                            && hitPayload.continuation == 0u;
    hitPayload.reflectedLobe = uvec2(0);
    radiance += GlossyHitLighting(hit, normal, seed, mirror ? reflectance : vec3(0), f0Roughness, returnLobe, glossyIrradiance,
                                  directIrradiance);
#            endif
#        else
    diffuse = SampledHitDiffuse(hit, normal, seed, true);
#        endif
    vec3 diffuseTransmission = vec3(0.0);
    float slabDepth;
    vec3 diffTransFactor     = RayHitDiffuseTransmissionFactor(hit, slabDepth);
    if (any(greaterThan(diffTransFactor, vec3(0.0))))
    {
        HybridRayResult backHit = RayDiffuseBackHit(hit, slabDepth);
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
