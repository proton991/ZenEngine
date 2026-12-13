#pragma once
#include "ZenRender/Scene/SceneData.h"
#include "ZenRender/Scene/Math.h"
#include "AssetLib/MaterialAsset.h"
#include "Texture.h"
#include <bit>

namespace zen::sg
{
using TextureTransform       = asset::TextureTransform;
using MaterialFeatureTexture = asset::MaterialFeatureTexture;
using MaterialTextureBinding = asset::MaterialTextureBindingT<Texture*>;
using MaterialFeatures       = asset::MaterialFeaturesT<Texture*>;

inline float GetAtlasPageSizeCode(const Texture* texture)
{
    float code = 0.0f;
    if (texture != nullptr && texture->GetAtlasRegion() != asset::ImageRegion{})
    {
        // The spatial profile requires power-of-two pages. Two five-bit exponents
        // fit exactly in a float and avoid bindless textureSize queries in shaders.
        // Invalid extents remain invalid; texture upload and material edits reject them.
        code = std::has_single_bit(texture->width) && std::has_single_bit(texture->height)
                 ? static_cast<float>(std::countr_zero(texture->width) | (std::countr_zero(texture->height) << 5))
                 : -1.0f;
    }
    return code;
}

inline TextureTransformData PublishTextureTransform(const TextureTransform& transform, const Texture* texture = nullptr)
{
    const asset::ImageRegion region = texture != nullptr ? texture->GetAtlasRegion() : asset::ImageRegion{};
    TextureTransformData     data{transform.row0, transform.row1, glm::uvec4(region.x, region.y, region.width, region.height)};
    data.row1.w = GetAtlasPageSizeCode(texture);
    return data;
}

// Vec4 fields deliberately match the std140 GPU representation.
} // namespace zen::sg
