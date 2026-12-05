#ifndef ZEN_SCENE_RAY_TRANSMITTANCE
#define ZEN_SCENE_RAY_TRANSMITTANCE

// The renderer specializes this to false for scenes with exclusively binary blockers.
layout(constant_id = 8) const bool kTraceMaterialLayers = true;
layout(constant_id = 9) const bool kTraceSolidMedia     = true;

// Shared physical material transmittance and interface evaluation for hardware ray tracing
// (inline rayQueryEXT, RT pipeline any-hit/closest-hit, and SER hit-object traversal).
// Matches Doc/HybridGI/MaterialPlaygroundContract.md.

vec4 RaySampleSlotTexture(Material material, int slot, int textureIndex, int set, uvec3 vertexIndices, vec3 weights)
{
    vec4 sampleValue = vec4(1.0);
    if (textureIndex >= 0)
    {
        vec2             uv          = RaySurfaceUV(vertexIndices, weights, set);
        TextureTransform transform   = material.textureTransforms[slot];
        vec2             transformed = vec2(dot(transform.row0.xyz, vec3(uv, 1.0)), dot(transform.row1.xyz, vec3(uv, 1.0)));
        sampleValue = MaterialBindingTextureLod0(textureIndex, transform, material.textureSampling.xy, transformed);
    }
    return sampleValue;
}

vec4 RaySampleBoundFeature(MaterialTextureData binding, vec2 sampling, uvec3 vertexIndices, vec3 weights)
{
    int  textureIdx  = int(binding.properties.x);
    vec4 sampleValue = vec4(1.0);
    if (textureIdx >= 0)
    {
        vec2 uv          = RaySurfaceUV(vertexIndices, weights, int(max(binding.properties.y, 0.0)));
        vec2 transformed = vec2(dot(binding.transform.row0.xyz, vec3(uv, 1.0)), dot(binding.transform.row1.xyz, vec3(uv, 1.0)));
        sampleValue      = MaterialBindingTextureLod0(textureIdx, binding.transform, sampling, transformed);
    }
    return sampleValue;
}

vec4 RaySampleFeatureTexture(Material material, int slot, uvec3 vertexIndices, vec3 weights)
{
    return RaySampleBoundFeature(material.featureTextures[slot], material.textureSampling.xy, vertexIndices, weights);
}

vec4 RaySampleBaseAlbedo(Material material, uvec3 vertexIndices, vec2 barycentric)
{
    vec3 weights = vec3(1.0 - barycentric.x - barycentric.y, barycentric);
    // Affine interpolation preserves constant vertex alpha exactly at mask cutoffs.
    vec4 colorA             = vertices[vertexIndices.x].color;
    vec4 color              = colorA + (vertices[vertexIndices.y].color - colorA) * barycentric.x
                            + (vertices[vertexIndices.z].color - colorA) * barycentric.y;
    bool specularGlossiness = material.surfaceProperties.w > 0.5;
    vec4 albedo             = (specularGlossiness ? material.diffuseFactor : material.baseColorFactor) * color;
    if (specularGlossiness)
    {
        albedo *= RaySampleFeatureTexture(material, 2, vertexIndices, weights);
    }
    else
    {
        albedo *= RaySampleSlotTexture(material, 0, material.bcTexIndex, material.bcTexSet, vertexIndices, weights);
    }
    return albedo;
}

float RaySampleMetallic(Material material, uvec3 vertexIndices, vec3 weights)
{
    float metal = 0.0;
    if (material.surfaceProperties.w <= 0.5)
    {
        float texMetal = RaySampleSlotTexture(material, 1, material.mrTexIndex, material.mrTexSet, vertexIndices, weights).b;
        metal          = clamp(material.metallicFactor * texMetal, 0.0, 1.0);
    }
    return metal;
}

vec3 RayDielectricFresnel(Material material, uvec3 vertexIndices, vec3 weights, float cosTheta)
{
    bool  infiniteIor    = material.specularColorIor.w == 0.0;
    float ior            = infiniteIor ? 1e6 : max(material.specularColorIor.w, 1.0);
    float dielectricF0   = infiniteIor ? 1.0 : ((ior - 1.0) / (ior + 1.0)) * ((ior - 1.0) / (ior + 1.0));
    float specularWeight = material.clearcoatSheenSpecular.w * RaySampleFeatureTexture(material, 0, vertexIndices, weights).a;
    vec3  specularColor  = material.specularColorIor.rgb * RaySampleFeatureTexture(material, 1, vertexIndices, weights).rgb;
    vec3  f0             = min(vec3(dielectricF0) * specularColor, vec3(1.0)) * specularWeight;
    vec3  f90            = infiniteIor ? min(specularColor, vec3(1.0)) * specularWeight : vec3(specularWeight);
    float grazing        = clamp(1.0 - cosTheta, 0.0, 1.0);
    float g2             = grazing * grazing;
    return f0 + (f90 - f0) * (g2 * g2 * grazing);
}

float RayClearcoatTransmission(Material material, uvec3 vertexIndices, vec3 weights, float cosTheta)
{
    float clearcoat = material.clearcoatSheenSpecular.x;
    float tCoat     = 1.0;
    if (clearcoat > 0.0)
    {
        clearcoat     *= RaySampleFeatureTexture(material, 4, vertexIndices, weights).r;
        float grazing  = clamp(1.0 - cosTheta, 0.0, 1.0);
        float g2       = grazing * grazing;
        float coatF    = 0.04 + 0.96 * (g2 * g2 * grazing);
        tCoat          = clamp(1.0 - clearcoat * coatF, 0.0, 1.0);
    }
    return tCoat;
}

// Whether a material is strictly hard-opaque (non-transmissive AlphaMode::Opaque) for LightOccluders.
bool RayCandidateHardOpaque(uvec4 triangle)
{
    Material material = materialData[triangle.z];
    return material.surfaceProperties.y == 0.0 && material.sheenColorTransmission.w <= 0.0
        && material.diffuseTransmissionColorFactor.w <= 0.0;
}

// Evaluate one shadow-ray candidate triangle and accumulate RGB transmittance & Beer-Lambert optical depth.
// Returns true iff the candidate is a hard opaque blocker (or exhausts transmittance to zero) so the ray
// should terminate immediately as occluded. Returns false to ignore the hit and continue traversal.
// Order-independent for closed volumes (thickness > 0) when NO_DUPLICATE_ANY_HIT_INVOCATION is enabled.
bool RayAccumulateShadowCandidate(uvec4      triangle,
                                  vec2       barycentric,
                                  vec3       rayDir,
                                  float      hitT,
                                  inout vec3 transmittance,
                                  inout vec3 opticalDepth,
                                  inout vec3 openSigma)
{
    Material material      = materialData[triangle.z];
    uvec3    vertexIndices = RayVertexIndices(triangle);
    vec3     weights       = vec3(1.0 - barycentric.x - barycentric.y, barycentric);
    vec4     albedo        = RaySampleBaseAlbedo(material, vertexIndices, barycentric);

    float coverage         = 1.0;
    if (material.surfaceProperties.y == 1.0)
    {
        if (albedo.a < material.surfaceProperties.x)
        {
            return false;
        }
    }
    else if (material.surfaceProperties.y == 2.0)
    {
        coverage = clamp(albedo.a, 0.0, 1.0);
        if (coverage <= 0.0)
        {
            return false;
        }
    }

    float transmission = material.sheenColorTransmission.w;
    if (transmission > 0.0)
    {
        transmission *= RaySampleFeatureTexture(material, 9, vertexIndices, weights).r;
    }

    if (transmission <= 0.0)
    {
        if (coverage >= 1.0)
        {
            transmittance = vec3(0.0);
            return true;
        }
        transmittance *= (1.0 - coverage);
        return all(lessThanEqual(transmittance, vec3(1e-6)));
    }

    float metal      = RaySampleMetallic(material, vertexIndices, weights);
    vec3  geomNormal = RayGeometricNormal(triangle);
    float nd         = dot(rayDir, geomNormal);
    float cosTheta   = clamp(abs(nd), 0.0, 1.0);
    vec3  fresnel    = RayDielectricFresnel(material, vertexIndices, weights, cosTheta);
    float tCoat      = RayClearcoatTransmission(material, vertexIndices, weights, cosTheta);

    if (!kTraceSolidMedia || material.volumeIridescence.x <= 0.0)
    {
        // Thin-walled single interface: (1 - F) * tCoat * baseColor * transmission * (1 - metal).
        vec3 optical   = transmission * (1.0 - metal) * albedo.rgb * (vec3(1.0) - fresnel) * tCoat;
        transmittance *= clamp(vec3(1.0 - coverage) + coverage * optical, vec3(0.0), vec3(1.0));
    }
    else
    {
        // Closed volume: entry (nd < 0) and exit (nd > 0) each apply one (1 - F) * tCoat interface;
        // sqrt surface tint ensures entry*exit == baseColor * transmission * (1 - metal) symmetrically.
        vec3 surfaceScale  = sqrt(max(vec3(transmission * (1.0 - metal)) * albedo.rgb, vec3(0.0)));
        vec3 optical       = surfaceScale * (vec3(1.0) - fresnel) * tCoat;
        transmittance     *= clamp(vec3(1.0 - coverage) + coverage * optical, vec3(0.0), vec3(1.0));
        if (material.volumeIridescence.y > 0.0)
        {
            vec3  sigma     = -log(max(material.attenuationColorDispersion.rgb, vec3(1e-6))) / material.volumeIridescence.y;
            float signTerm  = nd > 0.0 ? 1.0 : -1.0;
            opticalDepth   += sigma * (signTerm * hitT);
            openSigma      -= sigma * signTerm;
        }
    }
    return all(lessThanEqual(transmittance, vec3(1e-6)));
}

vec3 RayFinalizeTransmittance(vec3 transmittance, vec3 opticalDepth, vec3 openSigma, float rayEnd)
{
    vec3 depth = max(opticalDepth + max(openSigma, vec3(0.0)) * rayEnd, vec3(0.0));
    return clamp(transmittance * exp(-depth), vec3(0.0), vec3(1.0));
}

// Compute single-layer continuation transmittance for secondary GI/reflection rays hitting
// transmissive or partial-alpha-blend surfaces. Returns true when the ray should continue past this hit.
bool RayLayerContinuation(uvec4     triangle,
                          vec2      barycentric,
                          Material  material,
                          vec3      rayDir,
                          out float layerCoverage,
                          out vec3  layerTransmittance)
{
    if (!kTraceMaterialLayers || (material.surfaceProperties.y != 2.0 && material.sheenColorTransmission.w <= 0.0))
    {
        layerCoverage      = 1.0;
        layerTransmittance = vec3(0.0);
        return false;
    }
    uvec3 vertexIndices = RayVertexIndices(triangle);
    vec3  weights       = vec3(1.0 - barycentric.x - barycentric.y, barycentric);
    vec4  albedo        = RaySampleBaseAlbedo(material, vertexIndices, barycentric);
    layerCoverage       = material.surfaceProperties.y == 2.0 ? clamp(albedo.a, 0.0, 1.0) : 1.0;
    float transmission  = material.sheenColorTransmission.w;
    if (transmission > 0.0)
    {
        transmission *= RaySampleFeatureTexture(material, 9, vertexIndices, weights).r;
    }
    layerTransmittance = vec3(0.0);
    bool continues     = false;
    if (layerCoverage < 1.0 || transmission > 0.0)
    {
        vec3 optical = vec3(0.0);
        if (transmission > 0.0)
        {
            float metal      = RaySampleMetallic(material, vertexIndices, weights);
            vec3  geomNormal = RayGeometricNormal(triangle);
            float cosTheta   = clamp(abs(dot(rayDir, geomNormal)), 0.0, 1.0);
            vec3  fresnel    = RayDielectricFresnel(material, vertexIndices, weights, cosTheta);
            float tCoat      = RayClearcoatTransmission(material, vertexIndices, weights, cosTheta);
            if (!kTraceSolidMedia || material.volumeIridescence.x <= 0.0)
            {
                optical = transmission * (1.0 - metal) * albedo.rgb * (vec3(1.0) - fresnel) * tCoat;
            }
            else
            {
                vec3 surfaceScale = sqrt(max(vec3(transmission * (1.0 - metal)) * albedo.rgb, vec3(0.0)));
                optical           = surfaceScale * (vec3(1.0) - fresnel) * tCoat;
            }
        }
        layerTransmittance = clamp(vec3(1.0 - layerCoverage) + layerCoverage * optical, vec3(0.0), vec3(1.0));
        continues          = any(greaterThan(layerTransmittance, vec3(1e-4)));
    }
    return continues;
}
const uint kRadianceStraight = 1u;
const uint kRadianceEnter    = 2u;
const uint kRadianceExit     = 3u;
uint       RayLayerCrossing(bool continues, float coverage, Material material, uvec4 triangle, vec3 direction)
{
    uint crossing = continues ? kRadianceStraight : 0u;
    if (kTraceSolidMedia && continues && coverage == 1.0 && material.volumeIridescence.x > 0.0)
    {
        crossing = dot(RayGeometricNormal(triangle), direction) < 0.0 ? kRadianceEnter : kRadianceExit;
    }
    return crossing;
}
#endif
