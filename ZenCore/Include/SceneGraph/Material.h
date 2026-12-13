#pragma once
#include "ZenRender/Scene/SceneData.h"
#include "ZenRender/Scene/Math.h"
#include "Component.h"
#include "Utils/Errors.h"
#include "ZenFoundation/Utils/UniquePtr.h"
#include "Texture.h"
#include "MaterialFeatures.h"
#include <cmath>

namespace zen::sg
{
using AlphaMode = asset::AlphaMode;

class Material : public Component, public asset::MaterialParametersT<Texture*>
{
public:
    static UniquePtr<Material> CreateDefaultUnique()
    {
        return MakeUnique<Material>("DefaultMaterial");
    }

    Material(std::string name) : Component(std::move(name)) {}

    virtual TypeId GetTypeId() const override
    {
        return typeid(Material);
    }

    void SetData()
    {
        VERIFY_EXPR(m_pBaseColorTexture != nullptr);
        VERIFY_EXPR(m_pMetallicRoughnessTexture != nullptr);
        VERIFY_EXPR(m_pNormalTexture != nullptr);
        VERIFY_EXPR(m_pOcclusionTexture != nullptr);
        VERIFY_EXPR(m_pEmissiveTexture != nullptr);

        data.bcTexSet             = texCoordSets.baseColor;
        data.mrTexSet             = texCoordSets.metallicRoughness;
        data.normalTexSet         = texCoordSets.normal;
        data.aoTexSet             = texCoordSets.occlusion;
        data.emissiveTexSet       = texCoordSets.emissive;

        data.bcTexIndex           = static_cast<int>(m_pBaseColorTexture->index);
        data.mrTexIndex           = static_cast<int>(m_pMetallicRoughnessTexture->index);
        data.normalTexIndex       = m_pNormalTexture->flatNormal ? -1 : static_cast<int>(m_pNormalTexture->index);
        data.occlusionTexIndex    = static_cast<int>(m_pOcclusionTexture->index);
        data.emissiveTexIndex     = static_cast<int>(m_pEmissiveTexture->index);

        data.metallicFactor       = metallicFactor;
        data.roughnessFactor      = roughnessFactor;
        data.baseColorFactor      = baseColorFactor;
        data.emissiveFactor       = emissiveFactor * emissiveStrength;
        data.surfaceProperties    = Vec4(alphaCutoff, static_cast<float>(alphaMode), normalScale, 0.0f);
        data.materialProperties   = Vec4(occlusionStrength, unlit ? 1.0f : 0.0f, doubleSided ? 1.0f : 0.0f, 0.0f);

        const Texture* textures[] = {m_pBaseColorTexture, m_pMetallicRoughnessTexture, m_pNormalTexture, m_pOcclusionTexture,
                                     m_pEmissiveTexture};
        for (uint32_t index = 0; index < 5; ++index)
        {
            data.textureTransforms[index] = PublishTextureTransform(
                textureTransforms[index], index == 2 && m_pNormalTexture->flatNormal ? nullptr : textures[index]);
        }

        data.surfaceProperties.w = pbrWorkflows.specularGlossiness ? 1.0f : 0.0f;
        data.specularColorIor    = Vec4(features.specularColor, features.ior);
        data.specularGlossiness  = Vec4(extension.specularFactor, features.glossiness);
        data.diffuseFactor       = extension.diffuseFactor;
        data.clearcoatSheenSpecular =
            Vec4(features.clearcoat, features.clearcoatRoughness, features.sheenRoughness, features.specular);
        data.sheenColorTransmission = Vec4(features.sheenColor, features.transmission);
        data.volumeIridescence =
            Vec4(features.thickness, std::isfinite(features.attenuationDistance) ? features.attenuationDistance : 0.0f,
                 features.iridescence, features.iridescenceIor);
        data.attenuationColorDispersion        = Vec4(features.attenuationColor, features.dispersion);
        data.iridescenceAnisotropy             = Vec4(features.iridescenceThicknessMin, features.iridescenceThicknessMax,
                                                      features.anisotropy, features.anisotropyRotation);
        data.diffuseTransmissionColorFactor    = Vec4(features.diffuseTransmissionColor, features.diffuseTransmission);
        data.volumeScatterColorRetroreflection = Vec4(features.multiscatterColor, features.retroreflection);

        for (uint32_t index = 0; index < static_cast<uint32_t>(MaterialFeatureTexture::Count); ++index)
        {
            const MaterialTextureBinding& binding = features.*MaterialFeatures::textureMembers[index];

            data.featureTextures[index].properties =
                Vec4(binding.texture == nullptr ? -1.0f : static_cast<float>(binding.texture->index),
                     static_cast<float>(binding.texCoord), binding.scale, 0.0f);
            data.featureTextures[index].transform = PublishTextureTransform(binding.transform, binding.texture);
        }

        data.materialProperties.w = features == MaterialFeatures{} && !pbrWorkflows.specularGlossiness ? 0.0f : 1.0f;
        data.normalEncoding       = glm::uvec4(0);
        data.normalEncoding.x =
            !m_pNormalTexture->flatNormal && m_pNormalTexture->interpretation == asset::TextureInterpretation::NormalXYPositiveZ
                ? 1u
                : 0u;
        data.normalEncoding.y = features.clearcoatNormalTexture.texture != nullptr
                                     && features.clearcoatNormalTexture.texture->interpretation
                                            == asset::TextureInterpretation::NormalXYPositiveZ
                                  ? 1u
                                  : 0u;

        if (pbrWorkflows.specularGlossiness)
        {
            data.baseColorFactor = extension.diffuseFactor;
            data.bcTexIndex =
                features.diffuseTexture.texture == nullptr ? -1 : static_cast<int>(features.diffuseTexture.texture->index);
            data.bcTexSet = static_cast<int>(features.diffuseTexture.texCoord);
            data.textureTransforms[0] =
                PublishTextureTransform(features.diffuseTexture.transform, features.diffuseTexture.texture);
        }
    }

    uint32_t index{0};

    MaterialData data;
};

inline bool EqualMaterialTexture(const Texture* left, const Texture* right)
{
    return left == right || (left != nullptr && right != nullptr && *left == *right);
}

inline bool operator==(const Material& lhs, const Material& rhs)
{
    return lhs.GetName() == rhs.GetName() && lhs.alphaMode == rhs.alphaMode && lhs.doubleSided == rhs.doubleSided
        && lhs.alphaCutoff == rhs.alphaCutoff && lhs.metallicFactor == rhs.metallicFactor
        && lhs.roughnessFactor == rhs.roughnessFactor && lhs.normalScale == rhs.normalScale
        && lhs.occlusionStrength == rhs.occlusionStrength && lhs.features == rhs.features
        && lhs.textureTransforms[0] == rhs.textureTransforms[0] && lhs.textureTransforms[1] == rhs.textureTransforms[1]
        && lhs.textureTransforms[2] == rhs.textureTransforms[2] && lhs.textureTransforms[3] == rhs.textureTransforms[3]
        && lhs.textureTransforms[4] == rhs.textureTransforms[4] && lhs.baseColorFactor == rhs.baseColorFactor
        && lhs.emissiveFactor == rhs.emissiveFactor && EqualMaterialTexture(lhs.m_pBaseColorTexture, rhs.m_pBaseColorTexture)
        && EqualMaterialTexture(lhs.m_pMetallicRoughnessTexture, rhs.m_pMetallicRoughnessTexture)
        && EqualMaterialTexture(lhs.m_pNormalTexture, rhs.m_pNormalTexture)
        && EqualMaterialTexture(lhs.m_pOcclusionTexture, rhs.m_pOcclusionTexture)
        && EqualMaterialTexture(lhs.m_pEmissiveTexture, rhs.m_pEmissiveTexture)
        && lhs.texCoordSets.baseColor == rhs.texCoordSets.baseColor
        && lhs.texCoordSets.metallicRoughness == rhs.texCoordSets.metallicRoughness
        && lhs.texCoordSets.specularGlossiness == rhs.texCoordSets.specularGlossiness
        && lhs.texCoordSets.normal == rhs.texCoordSets.normal && lhs.texCoordSets.occlusion == rhs.texCoordSets.occlusion
        && lhs.texCoordSets.emissive == rhs.texCoordSets.emissive
        && lhs.extension.pSpecularGlossinessTexture == rhs.extension.pSpecularGlossinessTexture
        && lhs.extension.pDiffuseTexture == rhs.extension.pDiffuseTexture
        && lhs.extension.diffuseFactor == rhs.extension.diffuseFactor
        && lhs.extension.specularFactor == rhs.extension.specularFactor
        && lhs.pbrWorkflows.metallicRoughness == rhs.pbrWorkflows.metallicRoughness
        && lhs.pbrWorkflows.specularGlossiness == rhs.pbrWorkflows.specularGlossiness && lhs.index == rhs.index
        && lhs.unlit == rhs.unlit && lhs.emissiveStrength == rhs.emissiveStrength;
}

inline bool operator!=(const Material& lhs, const Material& rhs)
{
    return !(lhs == rhs);
}
} // namespace zen::sg
