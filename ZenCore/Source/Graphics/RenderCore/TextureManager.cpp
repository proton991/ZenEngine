#include "ZenRender/Scene/Math.h"
#include "Utils/Errors.h"
#include "ZenRender/RDG/RenderGraph.h"
#include "Graphics/RenderCore/TextureManager.h"
#include "ZenRender/Renderer/RendererServer.h"
#include "ZenRender/Features/SkyboxRenderer.h"
#include "SceneGraph/Scene.h"
#include "AssetLib/TextureLoader.h"

#include "ZenFoundation/Utils/ThreadPool.h"
#include <gli/gli.hpp>
#include <glm/packing.hpp>
#include <filesystem>
#include <cmath>
#include <algorithm>
#include <fstream>
#include <cctype>
#include <cstring>
#include <limits>
#include <bit>

namespace zen::rc
{
namespace
{
struct SceneImagePage
{
    RHITexture*                        texture{nullptr};
    HashMap<uint64_t, RHITextureView*> views;
};

struct SceneImageUse
{
    uint32_t      group{0};
    asset::Format format{asset::Format::UNDEFINED};
    bool          mixedFormats{false};
};

// Orders textures so the views of one shared image are adjacent, keeping first-use order,
// and records whether an image is viewed with more than one format.
void GroupSceneImages(const HeapVector<sg::Texture*>&                    textures,
                      HeapVector<uint32_t>&                              order,
                      HashMap<const asset::ImagePixels*, SceneImageUse>& uses)
{
    HeapVector<uint32_t> groups(textures.size());
    uint32_t             next = 0;
    for (uint32_t index = 0; index < textures.size(); ++index)
    {
        const sg::Texture& texture = *textures[index];
        if (texture.UsesSharedPixels())
        {
            const HashMap<const asset::ImagePixels*, SceneImageUse>::iterator use = uses.find(texture.pixels.Get());
            if (use == uses.end())
            {
                uses[texture.pixels.Get()] = {next, texture.format, false};
                groups[index]              = next++;
            }
            else
            {
                use->second.mixedFormats = use->second.mixedFormats || use->second.format != texture.format;
                groups[index]            = use->second.group;
            }
        }
        else
        {
            groups[index] = next++;
        }
    }
    order.resize(textures.size());
    for (uint32_t index = 0; index < textures.size(); ++index)
    {
        order[index] = index;
    }
    std::stable_sort(order.begin(), order.end(),
                     [&groups](uint32_t left, uint32_t right) { return groups[left] < groups[right]; });
}

using ImageLease = SharedPtr<const asset::ImagePixels, MultiThreadCounter>;

ImageLease ReadSceneImage(const sg::Texture* texture)
{
    ImageLease  lease;
    std::string error;
    if (!asset::ResolveImagePixels(texture->pixels, lease, &error))
    {
        LOGE("Cannot read texture '{}': {}", texture->GetName(), error);
    }
    return lease;
}

// Read independent package parts while the render thread stages the preceding images.
// Limit the lookahead for large textures and never hold a decoded copy for each view.
class SceneImagePrefetch
{
public:
    SceneImagePrefetch(const HeapVector<sg::Texture*>& textures, const HeapVector<uint32_t>& order)
    {
        const asset::ImagePixels* previous = nullptr;
        uint64_t                  largest  = 1;
        for (uint32_t index : order)
        {
            const sg::Texture* texture = textures[index];
            if (texture->UsesSharedPixels() && texture->pixels->payloadSource && previous != texture->pixels.Get())
            {
                m_images.push_back(texture);
                previous      = texture->pixels.Get();
                uint64_t base = 0;
                if (GetTextureFormatLevelSize(static_cast<DataFormat>(previous->format), previous->width, previous->height,
                                              previous->arrayLayers, base))
                {
                    largest = std::max(largest, base);
                }
                else
                {
                    largest = UINT64_MAX;
                }
            }
        }
        // Budget base levels across the read-ahead jobs; mip storage and codec scratch are additional.
        constexpr uint64_t lookaheadBaseBytes = 384ull << 20;
        const size_t       slots =
            std::min<uint64_t>({m_images.size(), 6u, std::thread::hardware_concurrency(), lookaheadBaseBytes / largest});
        if (slots > 1)
        {
            m_workers.Resize(static_cast<uint32_t>(slots));
            for (size_t index = 0; index < slots; ++index)
            {
                m_reads.push_back(m_workers.Push(&ReadSceneImage, m_images[index]));
            }
        }
    }

    ImageLease Next(const sg::Texture* texture)
    {
        ImageLease lease;
        if (m_reads.empty())
        {
            lease = ReadSceneImage(texture);
        }
        else
        {
            std::future<ImageLease>& slot = m_reads[m_next % m_reads.size()];
            lease                         = slot.get();
            const size_t lookahead        = m_next + m_reads.size();
            if (lookahead < m_images.size())
            {
                slot = m_workers.Push(&ReadSceneImage, m_images[lookahead]);
            }
            ++m_next;
        }
        return lease;
    }

private:
    HeapVector<const sg::Texture*>      m_images;
    ThreadPool<void, uint32_t>          m_workers;
    HeapVector<std::future<ImageLease>> m_reads;
    size_t                              m_next{0};
};

bool ValidSceneAtlasRegion(const sg::Texture& texture, const sg::Scene& scene, const RHIGPUInfo& gpu)
{
    const asset::ImageRegion region = texture.GetAtlasRegion();
    bool                     valid  = true;
    if (region != asset::ImageRegion{})
    {
        const HeapVector<sg::Sampler*>& samplers = scene.GetComponents<sg::Sampler>();
        valid                                    = gpu.subTexelPrecisionBits > 0 && gpu.subTexelPrecisionBits <= 23
                                                && (texture.format == asset::Format::R8G8B8A8_UNORM || texture.format == asset::Format::R8G8B8A8_SRGB)
                                                && texture.GetArrayLayers() == 1 && texture.GetArrayLayer() == 0 && texture.GetMipBytes().size() == 1
                                                && texture.width <= 16384 && texture.height <= 16384 && std::has_single_bit(texture.width)
                                                && std::has_single_bit(texture.height) && std::has_single_bit(region.width) && std::has_single_bit(region.height)
                                                && region.x >= 4 && region.y >= 4 && region.x % 4 == 0 && region.y % 4 == 0 && region.x <= texture.width
                                                && region.y <= texture.height && region.width <= texture.width - region.x
                                                && region.height <= texture.height - region.y && texture.width - region.x - region.width >= 4
                                                && texture.height - region.y - region.height >= 4 && texture.samplerIndex >= 0
                                                && static_cast<size_t>(texture.samplerIndex) < samplers.size();
        if (valid)
        {
            const sg::Sampler& sampler = *samplers[texture.samplerIndex];
            valid = sampler.minFilter == asset::TextureFilter::Linear && sampler.magFilter == asset::TextureFilter::Linear
                 && sampler.mipFilter == asset::TextureFilter::Linear && sampler.wrapS == asset::SamplerAddressMode::ClampToEdge
                 && sampler.wrapT == asset::SamplerAddressMode::ClampToEdge;
        }
    }
    return valid;
}

bool ValidSceneTexturePayload(const sg::Texture& texture, uint32_t& payloadSize)
{
    const DataFormat format     = static_cast<DataFormat>(texture.format);
    const uint32_t   layers     = texture.GetArrayLayers();
    bool             valid      = format == DataFormat::eR8G8B8A8UNORM || format == DataFormat::eR8G8B8A8SRGB
                               || format == DataFormat::eBC7UNORMBlock || format == DataFormat::eBC7SRGBBlock
                               || format == DataFormat::eBC4UNORMBlock || format == DataFormat::eBC5UNORMBlock;
    uint64_t         levelBytes = 0;
    payloadSize                 = 0;
    valid = valid && layers > 0 && texture.GetArrayLayer() < layers && (layers == 1 || !texture.GetMipBytes().empty())
         && (!texture.UsesSharedPixels()
             || (texture.width == texture.pixels->width && texture.height == texture.pixels->height
                 && AreTextureColorViewFormatsCompatible(format, static_cast<DataFormat>(texture.pixels->format))))
         && texture.interpretation <= asset::TextureInterpretation::NormalXYPositiveZ
         && ((texture.interpretation == asset::TextureInterpretation::NormalXYPositiveZ)
             == (format == DataFormat::eBC5UNORMBlock))
         && GetTextureFormatLevelSize(format, texture.width, texture.height, 1, levelBytes) && levelBytes <= UINT32_MAX / layers
         && levelBytes * layers == texture.GetBytes().size()
         && texture.GetMipBytes().size() <= RHITexture::CalculateTextureMipLevels(texture.width, texture.height)
         && (texture.GetMipBytes().empty()
             || std::equal(texture.GetMipBytes()[0].begin(), texture.GetMipBytes()[0].end(), texture.GetBytes().begin(),
                           texture.GetBytes().end()));
    if (valid && texture.GetMipBytes().empty())
    {
        payloadSize = static_cast<uint32_t>(levelBytes * layers);
    }
    for (size_t level = 0; valid && level < texture.GetMipBytes().size(); ++level)
    {
        valid = GetTextureFormatLevelSize(format, std::max(1u, texture.width >> level), std::max(1u, texture.height >> level),
                                          1, levelBytes)
             && levelBytes <= (UINT32_MAX - payloadSize) / layers && levelBytes * layers == texture.GetMipBytes()[level].size();
        if (valid)
        {
            payloadSize += static_cast<uint32_t>(levelBytes * layers);
        }
    }
    return valid;
}

// Uncompressed material maps often contain only G (roughness) and B (metalness).
// Check every texel before discarding constant channels. Filtering and mip generation
// preserve these constants, so a sampled view can reconstruct the original RGBA.
DataFormat PackMaterialChannels(const DynamicRHI& rhi, VectorView<const uint8_t> source, HeapVector<uint8_t>& packed)
{
    DataFormat format     = DataFormat::eR8G8B8A8UNORM;
    bool       compatible = !source.empty() && source.size() % 4 == 0;
    bool       blue       = false;
    for (size_t i = 0; compatible && i < source.size(); i += 4)
    {
        compatible  = source[i] == 0 && source[i + 3] == 255;
        blue       |= source[i + 2] != 0;
    }
    if (compatible)
    {
        const DataFormat                 candidate = blue ? DataFormat::eR8G8UNORM : DataFormat::eR8UNORM;
        const RHITextureCopyCapabilities caps      = rhi.GetTextureCopyCapabilities(candidate);
        if (caps.transferSrc && caps.transferDst && caps.blitSrc && caps.blitDst && caps.linearFilter)
        {
            format              = candidate;
            const size_t pixels = source.size() / 4;
            packed.resize(pixels * (blue ? 2u : 1u));
            for (size_t i = 0; i < pixels; ++i)
            {
                if (blue)
                {
                    packed[2 * i]     = source[4 * i + 1];
                    packed[2 * i + 1] = source[4 * i + 2];
                }
                else
                {
                    packed[i] = source[4 * i + 1];
                }
            }
        }
    }
    return format;
}

uint32_t ReadContainerWord(const HeapVector<char>& bytes, size_t offset)
{
    uint32_t value = 0;

    if (offset <= bytes.size() && bytes.size() - offset >= 4)
    {
        // Both accepted container encodings use little-endian 32-bit words.
        for (uint32_t byte = 0; byte < 4; ++byte)
        {
            value |= uint32_t(static_cast<unsigned char>(bytes[offset + byte])) << (byte * 8);
        }
    }

    return value;
}

bool ValidCubeExtent(uint32_t width, uint32_t height, uint32_t levels)
{
    uint32_t maxLevels = 0;

    for (uint32_t extent = width; extent > 0; extent >>= 1)
    {
        ++maxLevels;
    }

    return width > 0 && width <= 4096 && height == width && levels > 0 && levels <= maxLevels;
}

// GLI assumes valid headers/payloads and asserts or reads past truncated input.
// Admit only the floating-point, non-array cubes this loader actually supports.
bool ValidKTXEnvironment(const HeapVector<char>& bytes)
{
    constexpr unsigned char signature[] = {0xab, 'K', 'T', 'X', ' ', '1', '1', 0xbb, 13, 10, 26, 10};

    bool valid                          = bytes.size() >= 64 && std::memcmp(bytes.data(), signature, sizeof(signature)) == 0;

    if (valid)
    {
        const uint32_t width  = ReadContainerWord(bytes, 36);

        const uint32_t levels = std::max(1u, ReadContainerWord(bytes, 56));

        // Accept GLI's legacy writer too: it stores texel size instead of component size.
        const uint32_t typeSize = ReadContainerWord(bytes, 20);

        const bool half         = ReadContainerWord(bytes, 16) == 0x140b && (typeSize == 2 || typeSize == 8)
                               && ReadContainerWord(bytes, 28) == 0x881a;

        const bool full         = ReadContainerWord(bytes, 16) == 0x1406 && (typeSize == 4 || typeSize == 16)
                               && ReadContainerWord(bytes, 28) == 0x8814;

        valid         = ReadContainerWord(bytes, 12) == 0x04030201 && (half || full) && ReadContainerWord(bytes, 24) == 0x1908
                     && ReadContainerWord(bytes, 32) == 0x1908 && ValidCubeExtent(width, ReadContainerWord(bytes, 40), levels)
                     && ReadContainerWord(bytes, 44) == 0 && ReadContainerWord(bytes, 48) == 0 && ReadContainerWord(bytes, 52) == 6;

        size_t offset = size_t(64) + ReadContainerWord(bytes, 60);

        for (uint32_t level = 0; valid && level < levels; ++level)
        {
            const size_t extent       = std::max(1u, width >> level);

            const size_t faceBytes    = extent * extent * (half ? 8 : 16);

            const uint32_t imageBytes = ReadContainerWord(bytes, offset);

            // Standard KTX stores one face size; GLI's writer stores the six-face sum.
            valid   = offset <= bytes.size() && bytes.size() - offset >= 4
                   && (imageBytes == faceBytes || imageBytes == faceBytes * 6);

            offset += 4;

            valid   = valid && offset <= bytes.size() && bytes.size() - offset >= faceBytes * 6;

            offset += faceBytes * 6;
        }
    }

    return valid;
}

bool ValidDDSEnvironment(const HeapVector<char>& bytes)
{
    bool valid = bytes.size() >= 128 && std::memcmp(bytes.data(), "DDS ", 4) == 0 && ReadContainerWord(bytes, 4) == 124
              && ReadContainerWord(bytes, 76) == 32 && ReadContainerWord(bytes, 80) == 4
              && (ReadContainerWord(bytes, 112) & 0x200000) == 0;

    if (valid)
    {
        const uint32_t width  = ReadContainerWord(bytes, 16);

        const uint32_t levels = (ReadContainerWord(bytes, 8) & 0x20000) != 0 ? ReadContainerWord(bytes, 28) : 1;

        const uint32_t fourCC = ReadContainerWord(bytes, 84);

        const uint32_t caps   = ReadContainerWord(bytes, 112);

        bool cube             = (caps & 0xfe00) == 0xfe00;

        size_t pixelBytes     = fourCC == 113 ? 8 : fourCC == 116 ? 16 : 0;

        size_t offset         = 128;

        if (fourCC == 0x30315844) // DX10 header
        {
            const uint32_t format = ReadContainerWord(bytes, 128);

            pixelBytes            = format == 10 ? 8 : format == 2 ? 16 : 0;

            // A legacy cube flag takes precedence in GLI; require all its faces.
            cube   = (caps & 0x200) != 0 ? cube : (ReadContainerWord(bytes, 136) & 4) != 0;

            valid  = bytes.size() >= 148 && ReadContainerWord(bytes, 132) == 3 && ReadContainerWord(bytes, 140) == 1;

            offset = 148;
        }

        valid = valid && cube && pixelBytes != 0 && ValidCubeExtent(width, ReadContainerWord(bytes, 12), levels);

        for (uint32_t level = 0; valid && level < levels; ++level)
        {
            const size_t extent  = std::max(1u, width >> level);

            offset              += extent * extent * pixelBytes * 6;
        }

        valid = valid && offset == bytes.size();
    }

    return valid;
}

Vec4 ReadEnvironmentCubeTexel(const uint8_t* data, size_t index, bool isHalf)
{
    Vec4 value(0.0f);
    if (isHalf)
    {
        glm::uvec2 packed(0u);
        std::memcpy(&packed, data + index * sizeof(glm::uvec2), sizeof(glm::uvec2));
        const Vec2 rg = glm::unpackHalf2x16(packed.x);
        const Vec2 ba = glm::unpackHalf2x16(packed.y);
        value         = Vec4(rg.x, rg.y, ba.x, ba.y);
    }
    else
    {
        std::memcpy(&value, data + index * sizeof(Vec4), sizeof(Vec4));
    }
    return value;
}

void WriteEnvironmentCubeTexel(uint8_t* data, size_t index, const Vec4& value, bool isHalf)
{
    if (isHalf)
    {
        const glm::uvec2 packed(glm::packHalf2x16(Vec2(value.x, value.y)), glm::packHalf2x16(Vec2(value.z, value.w)));
        std::memcpy(data + index * sizeof(glm::uvec2), &packed, sizeof(glm::uvec2));
    }
    else
    {
        std::memcpy(data + index * sizeof(Vec4), &value, sizeof(Vec4));
    }
}

gli::texture_cube BuildEnvironmentCubeMipChain(const gli::texture_cube& source)
{
    gli::texture_cube result  = source;
    const bool        isHalf  = source.format() == gli::FORMAT_RGBA16_SFLOAT_PACK16;
    const bool        isFloat = source.format() == gli::FORMAT_RGBA32_SFLOAT_PACK32;
    const uint32_t    width   = static_cast<uint32_t>(source.extent().x);
    const uint32_t    height  = static_cast<uint32_t>(source.extent().y);
    if ((isHalf || isFloat) && source.levels() == 1 && width > 1 && height > 1)
    {
        const uint32_t    fullLevels = RHITexture::CalculateTextureMipLevels(width, height);
        gli::texture_cube mipmapped(source.format(), source.extent(), fullLevels);
        for (uint32_t face = 0; face < 6; ++face)
        {
            std::memcpy(mipmapped.data(0, face, 0), source.data(0, face, 0), source.size(0));
            for (uint32_t level = 1; level < fullLevels; ++level)
            {
                const uint32_t       srcWidth  = static_cast<uint32_t>(mipmapped.extent(level - 1).x);
                const uint32_t       srcHeight = static_cast<uint32_t>(mipmapped.extent(level - 1).y);
                const uint32_t       dstWidth  = static_cast<uint32_t>(mipmapped.extent(level).x);
                const uint32_t       dstHeight = static_cast<uint32_t>(mipmapped.extent(level).y);
                const uint8_t* const srcData   = static_cast<const uint8_t*>(mipmapped.data(0, face, level - 1));
                uint8_t* const       dstData   = static_cast<uint8_t*>(mipmapped.data(0, face, level));
                for (uint32_t y = 0; y < dstHeight; ++y)
                {
                    // Express both texel grids in integer units so odd extents share boundary texels exactly.
                    const uint32_t top    = y * srcHeight;
                    const uint32_t bottom = top + srcHeight;
                    for (uint32_t x = 0; x < dstWidth; ++x)
                    {
                        const uint32_t left  = x * srcWidth;
                        const uint32_t right = left + srcWidth;
                        Vec4           sum(0.0f);
                        for (uint32_t sy = top / dstHeight; sy <= (bottom - 1u) / dstHeight; ++sy)
                        {
                            const uint32_t dy = std::min(bottom, (sy + 1u) * dstHeight) - std::max(top, sy * dstHeight);
                            for (uint32_t sx = left / dstWidth; sx <= (right - 1u) / dstWidth; ++sx)
                            {
                                const uint32_t dx = std::min(right, (sx + 1u) * dstWidth) - std::max(left, sx * dstWidth);
                                sum += ReadEnvironmentCubeTexel(srcData, static_cast<size_t>(sy) * srcWidth + sx, isHalf)
                                     * (static_cast<float>(dx * dy) / static_cast<float>(srcWidth * srcHeight));
                            }
                        }
                        WriteEnvironmentCubeTexel(dstData, static_cast<size_t>(y) * dstWidth + x, sum, isHalf);
                    }
                }
            }
        }
        result = std::move(mipmapped);
    }
    return result;
}
} // namespace

void TextureManager::Destroy()
{
    m_pUploadQueue->Flush();

    for (HashMap<uint64_t, RHITexture*>::value_type& owned : m_ownedTextures)
    {
        m_pRenderDevice->DestroyTexture(owned.second);
    }

    m_textureCache.clear();

    m_ownedTextures.clear();
}

void TextureManager::OwnTexture(RHITexture*& texture)
{
    if (texture != nullptr)
    {
        m_ownedTextures.try_emplace(texture->GetStableId(), texture);
    }
}

bool TextureManager::ReleaseSceneTexture(RHITexture* texture)
{
    bool released = false;

    if (texture != nullptr)
    {
        bool shared = false;

        for (const HashMap<NameID, std::array<RHITexture*, 2>>::value_type& cached : m_textureCache)
        {
            shared |= cached.second[0] == texture || cached.second[1] == texture;
        }

        const HashMap<uint64_t, RHITexture*>::iterator owned = m_ownedTextures.find(texture->GetStableId());

        if (!shared && owned != m_ownedTextures.end())
        {
            m_ownedTextures.erase(owned);

            m_pRenderDevice->DestroyTexture(texture);

            released = true;
        }
    }

    return released;
}

void TextureManager::OwnEnvironmentTextures(EnvTexture* environment)
{
    OwnTexture(environment->pSkybox);

    OwnTexture(environment->pIrradiance);

    OwnTexture(environment->pPrefiltered);

    OwnTexture(environment->pLutBRDF);
}

void TextureManager::ReleaseSceneEnvironment(EnvTexture* environment)
{
    if (environment != nullptr)
    {
        RendererServer* server = m_pRenderDevice->GetRendererServer();

        if (server != nullptr && server->RequestSkyboxRenderer() != nullptr)
        {
            server->RequestSkyboxRenderer()->CancelEnvironmentPreprocessing(environment);
        }

        RHITexture* textures[] = {environment->pSkybox, environment->pIrradiance, environment->pPrefiltered,
                                  environment->pLutBRDF};

        for (size_t index = 0; index < std::size(textures); ++index)
        {
            if (std::find(textures, textures + index, textures[index]) == textures + index)
            {
                ReleaseSceneTexture(textures[index]);
            }
        }

        *environment = {};
    }
}

RHITexture* TextureManager::LoadTexture2D(const std::string& file, bool requireMipmap)
{
    RHITexture* result{};

    const NameID key(std::filesystem::path(file).lexically_normal().generic_string());

    if (HashMap<NameID, std::array<RHITexture*, 2>>::iterator it = m_textureCache.find(key);
        it != m_textureCache.end() && it->second[requireMipmap] != nullptr)
    {
        result = it->second[requireMipmap];
    }
    else
    {
        asset::TextureInfo rawTextureInfo{};

        asset::TextureLoader::LoadTexture2DFromFile(file, &rawTextureInfo);

        if (rawTextureInfo.width == 0 || rawTextureInfo.height == 0 || rawTextureInfo.data.empty())
        {
            LOGE("Failed to load texture '{}'", file);

            result = nullptr;
        }
        else
        {
            TextureFormat texFormat{};

            texFormat.format      = DataFormat::eR8G8B8A8SRGB;

            texFormat.sampleCount = SampleCount::e1;

            texFormat.dimension   = TextureDimension::e2D;

            texFormat.width       = rawTextureInfo.width;

            texFormat.height      = rawTextureInfo.height;

            texFormat.depth       = 1;

            texFormat.arrayLayers = 1;

            texFormat.mipmaps =
                requireMipmap ? RHITexture::CalculateTextureMipLevels(rawTextureInfo.width, rawTextureInfo.height) : 1;

            RHITexture* pTexture = m_pRenderDevice->CreateTextureSampled(texFormat, {.copyUsage = true}, file);

            if (pTexture == nullptr)
            {
                result = nullptr;
            }
            else
            {
                OwnTexture(pTexture);

                UpdateTexture(pTexture, rawTextureInfo.data.size(), rawTextureInfo.data.data(), requireMipmap);

                m_textureCache[key][requireMipmap] = pTexture;

                result                             = pTexture;
            }
        }
    }

    return result;
}

void TextureManager::LoadSceneTextures(const sg::Scene*             pScene,
                                       HeapVector<RHITextureView*>& outTextures,
                                       const SceneTextureVisitor&   visitTexture)
{
    if (pScene == nullptr)
    {
        LOGE("Cannot load textures from a null scene");
    }
    else
    {
        const HeapVector<sg::Texture*>&                   textures = pScene->GetComponents<sg::Texture>();
        HeapVector<uint32_t>                              order;
        HashMap<const asset::ImagePixels*, SceneImageUse> uses;
        GroupSceneImages(textures, order, uses);
        HashMap<const asset::ImagePixels*, HashMap<uint32_t, SceneImagePage>> images;
        SceneImagePrefetch                                                    prefetch(textures, order);
        const size_t                                                          first = outTextures.size();
        outTextures.resize(first + textures.size());
        SharedPtr<const asset::ImagePixels, MultiThreadCounter> lease;
        const asset::ImagePixels*                               leased   = nullptr;
        bool                                                    resolved = true;
        HeapVector<uint8_t>                                     packed;
        for (uint32_t textureIndex : order)
        {
            const sg::Texture*        source   = textures[textureIndex];
            const asset::ImagePixels* image    = source->UsesSharedPixels() ? source->pixels.Get() : nullptr;
            const bool                deferred = image != nullptr && image->payloadSource;
            if (image != leased)
            {
                lease.Reset();
                leased   = image;
                resolved = true;
                if (deferred)
                {
                    lease    = prefetch.Next(source);
                    resolved = bool(lease);
                }
            }
            const sg::Texture  resident(*source, lease);
            const sg::Texture* pSgTexture = deferred ? &resident : source;
            TextureFormat      texFormat{};

            // Both format enums use Vulkan values. Preserve linear material data and sRGB color.
            texFormat.format      = static_cast<DataFormat>(pSgTexture->format);

            texFormat.sampleCount = SampleCount::e1;

            texFormat.dimension   = TextureDimension::e2D;

            texFormat.width       = pSgTexture->width;

            texFormat.height      = pSgTexture->height;

            texFormat.depth       = 1;

            texFormat.arrayLayers = pSgTexture->GetArrayLayers();
            // Authored levels share one texture across its views; only a second view format needs mutability.
            texFormat.mutableFormat =
                pSgTexture->UsesSharedPixels() && !pSgTexture->GetMipBytes().empty() && uses[image].mixedFormats
                && (texFormat.format == DataFormat::eR8G8B8A8UNORM || texFormat.format == DataFormat::eR8G8B8A8SRGB
                    || texFormat.format == DataFormat::eBC7UNORMBlock || texFormat.format == DataFormat::eBC7SRGBBlock);

            const bool compressed = GetTextureFormatBlockInfo(texFormat.format).width > 1;
            texFormat.mipmaps =
                pSgTexture->GetMipBytes().empty()
                    ? (compressed ? 1u : RHITexture::CalculateTextureMipLevels(pSgTexture->width, pSgTexture->height))
                    : static_cast<uint32_t>(pSgTexture->GetMipBytes().size());

            uint32_t                  payloadSize = 0;
            const bool                payloadFits = resolved && ValidSceneTexturePayload(*pSgTexture, payloadSize)
                                                 && ValidSceneAtlasRegion(*pSgTexture, *pScene, m_pRenderDevice->GetGPUInfo());
            const asset::ImagePixels* owner       = payloadFits ? image : nullptr;
            // Generated mip values depend on the color interpretation. Authored
            // levels can share storage across compatible linear/sRGB views.
            const uint32_t                     storageKey = pSgTexture->GetMipBytes().empty() ? uint32_t(texFormat.format) : 0;
            HashMap<uint32_t, SceneImagePage>& pages      = images[owner];
            const HashMap<uint32_t, SceneImagePage>::iterator page     = pages.find(storageKey);
            const bool                                        fresh    = page == pages.end();
            RHITexture*                                       pTexture = fresh ? nullptr : page->second.texture;
            RHITextureView*                                   view     = nullptr;
            const uint64_t viewKey = (uint64_t(pSgTexture->GetArrayLayer()) << 32) | uint32_t(texFormat.format);
            if (payloadFits)
            {
                packed.clear();
                if (fresh)
                {
                    if (texFormat.format == DataFormat::eR8G8B8A8UNORM && pSgTexture->GetMipBytes().empty()
                        && texFormat.arrayLayers == 1 && (image == nullptr || !uses[image].mixedFormats))
                    {
                        texFormat.format = PackMaterialChannels(m_pRenderDevice->GetRHI(), pSgTexture->GetBytes(), packed);
                    }
                    pTexture = m_pRenderDevice->CreateTextureSampled(texFormat, {.copyUsage = true}, pSgTexture->GetName());
                    OwnTexture(pTexture);
                }
                else
                {
                    const HashMap<uint64_t, RHITextureView*>::iterator existing = page->second.views.find(viewKey);
                    if (existing != page->second.views.end())
                    {
                        view = existing->second;
                    }
                }
                if (pTexture != nullptr && view == nullptr)
                {
                    if (packed.empty() && texFormat.arrayLayers == 1 && pTexture->GetFormat() == texFormat.format)
                    {
                        view = pTexture->GetDefaultView();
                    }
                    else
                    {
                        TextureViewFormat format;
                        format.format         = texFormat.format;
                        if (!packed.empty())
                        {
                            // Absent B and A components of R8 and RG8 sample as zero and one.
                            using Channel     = RHIComponentSwizzle;
                            format.components = {Channel::eB, Channel::eR, Channel::eG, Channel::eA};
                        }
                        format.dimension      = TextureDimension::e2D;
                        format.mipmaps        = texFormat.mipmaps;
                        format.baseArrayLayer = pSgTexture->GetArrayLayer();
                        view                  = m_pRenderDevice->CreateTextureView(pTexture, format, pSgTexture->GetName());
                    }
                    if (view == nullptr && fresh)
                    {
                        ReleaseSceneTexture(pTexture);
                        pTexture = nullptr;
                    }
                }
            }
            else if (resolved && pSgTexture->GetAtlasRegion() != asset::ImageRegion{})
            {
                LOGE("Scene texture '{}' has an invalid spatial region, sampler or unsupported sampling precision",
                     pSgTexture->GetName());
            }
            else if (resolved)
            {
                LOGE(
                    "Scene texture '{}' has an unsupported format/array view, invalid mip payload or exceeds the upload size limit",
                    pSgTexture->GetName());
            }

            if (pTexture != nullptr && view != nullptr && fresh)
            {
                if (pSgTexture->GetMipBytes().empty())
                {
                    const VectorView<const uint8_t> pixels =
                        packed.empty() ? pSgTexture->GetBytes() : VectorView<const uint8_t>(packed.data(), packed.size());
                    UpdateTexture(pTexture, pixels.size(), pixels.data(), texFormat.mipmaps > 1);
                }
                else
                {
                    HeapVector<RHIBufferTextureCopyRegion> regions;

                    HeapVector<uint8_t> pixels;

                    regions.reserve(texFormat.mipmaps);

                    pixels.resize(payloadSize);

                    uint32_t offset = 0;

                    for (uint32_t level = 0; level < texFormat.mipmaps; ++level)
                    {
                        RHIBufferTextureCopyRegion region{};

                        region.textureSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);

                        region.textureSubresources.mipmap     = level;

                        region.textureSubresources.layerCount = texFormat.arrayLayers;

                        region.textureSize  = {std::max(1u, texFormat.width >> level), std::max(1u, texFormat.height >> level),
                                               1};

                        region.bufferOffset = offset;

                        regions.push_back(region);

                        const HeapVector<uint8_t>& mip = pSgTexture->GetMipBytes()[level];

                        if (!mip.empty())
                        {
                            std::memcpy(pixels.data() + offset, mip.data(), mip.size());
                        }

                        offset += static_cast<uint32_t>(mip.size());
                    }

                    UpdateTextureCube(pTexture, regions, static_cast<uint32_t>(pixels.size()), pixels.data());
                }
            }

            if (pTexture == nullptr)
            {
                view = nullptr;
            }
            if (view != nullptr && owner != nullptr)
            {
                SceneImagePage& stored = pages[storageKey];
                stored.texture         = pTexture;
                stored.views.try_emplace(viewKey, view);
            }
            if (visitTexture && resolved)
            {
                visitTexture(*source, *pSgTexture);
            }
            outTextures[first + textureIndex] = view;
        }
    }
}

bool TextureManager::LoadTextureEnv(const std::string& file, EnvTexture* pOutTexture, bool fallbackToBlack)
{
    RendererServer* server = m_pRenderDevice->GetRendererServer();

    if (pOutTexture == nullptr || server == nullptr || server->RequestSkyboxRenderer() == nullptr)
    {
        LOGE("Environment loading requires an output and skybox renderer");
    }
    else
    {
        gli::texture_cube texCube;

        std::string extension = std::filesystem::u8path(file).extension().string();

        for (char& character : extension)
        {
            character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
        }

        if (extension == ".hdr")
        {
            uint32_t size = 0;

            HeapVector<Vec4> pixels;

            std::string error;

            if (asset::TextureLoader::LoadHDRCubemap(file, size, pixels, error))
            {
                texCube = gli::texture_cube(gli::FORMAT_RGBA32_SFLOAT_PACK32, gli::texture_cube::extent_type(size), 1);

                std::memcpy(texCube.data(), pixels.data(), pixels.size() * sizeof(Vec4));
            }
            else
            {
                LOGW("Environment '{}': {}", file, error);
            }
        }
        else if (extension == ".ktx" || extension == ".dds")
        {
            std::ifstream stream(std::filesystem::u8path(file), std::ios::binary | std::ios::ate);

            const std::streamoff length = stream ? static_cast<std::streamoff>(stream.tellg()) : 0;

            if (length > 0 && length <= 256 * 1024 * 1024)
            {
                HeapVector<char> bytes(static_cast<size_t>(length));

                stream.seekg(0);

                stream.read(bytes.data(), length);

                gli::texture loaded;

                if (stream && extension == ".ktx" && ValidKTXEnvironment(bytes))
                {
                    loaded = gli::load_ktx(bytes.data(), bytes.size());
                }
                else if (stream && extension == ".dds" && ValidDDSEnvironment(bytes))
                {
                    loaded = gli::load_dds(bytes.data(), bytes.size());
                }

                if (!loaded.empty() && loaded.target() == gli::TARGET_CUBE
                    && (loaded.format() == gli::FORMAT_RGBA16_SFLOAT_PACK16
                        || loaded.format() == gli::FORMAT_RGBA32_SFLOAT_PACK32))
                {
                    texCube = gli::texture_cube(loaded);
                }
            }
        }

        if (!texCube.empty())
        {
            LOGI("Scene environment source: file={}", file);
        }
        else if (!fallbackToBlack)
        {
            LOGW("Scene environment source: unavailable={}", file);
        }
        if (texCube.empty() && fallbackToBlack)
        {
            LOGW("Scene environment source: black (missing or unsupported file: {})", file);

            texCube = gli::texture_cube(gli::FORMAT_RGBA16_SFLOAT_PACK16, gli::texture_cube::extent_type(1), 1);

            std::memset(texCube.data(), 0, texCube.size());
        }

        if (!texCube.empty())
        {
            texCube            = BuildEnvironmentCubeMipChain(texCube);

            uint32_t width     = static_cast<uint32_t>(texCube.extent().x);

            uint32_t height    = static_cast<uint32_t>(texCube.extent().y);

            uint32_t mipLevels = static_cast<uint32_t>(texCube.levels());

            TextureFormat texFormat{};

            texFormat.format      = texCube.format() == gli::FORMAT_RGBA32_SFLOAT_PACK32 ? DataFormat::eR32G32B32A32SFloat
                                                                                         : DataFormat::eR16G16B16A16SFloat;

            texFormat.dimension   = TextureDimension::eCube;

            texFormat.width       = width;

            texFormat.height      = height;

            texFormat.depth       = 1;

            texFormat.arrayLayers = 6;

            texFormat.mipmaps     = mipLevels;

            RHITexture* pTexture  = m_pRenderDevice->CreateTextureSampled(texFormat, {.copyUsage = true}, "env_skybox");

            if (pTexture != nullptr)
            {
                pOutTexture->pSkybox = pTexture;

                OwnTexture(pOutTexture->pSkybox);

                HeapVector<RHIBufferTextureCopyRegion> regions;

                regions.reserve(6 * mipLevels);

                uint32_t offset = 0;

                for (uint32_t face = 0; face < 6; face++)
                {
                    for (uint32_t level = 0; level < mipLevels; level++)
                    {
                        RHIBufferTextureCopyRegion region{};

                        region.textureSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);

                        region.textureSubresources.mipmap         = level;

                        region.textureSubresources.baseArrayLayer = face;

                        region.textureSubresources.layerCount     = 1;

                        region.textureSize  = {texCube[face][level].extent().x, texCube[face][level].extent().y, 1};

                        region.bufferOffset = offset;

                        regions.push_back(region);

                        offset += texCube[face][level].size();
                    }
                }

                UpdateTextureCube(pOutTexture->pSkybox, regions, texCube.size(), static_cast<const uint8_t*>(texCube.data()));

                if (pOutTexture->pSkybox != nullptr)
                {
                    SkyboxRenderer* pSkyboxRenderer = m_pRenderDevice->GetRendererServer()->RequestSkyboxRenderer();

                    pSkyboxRenderer->PreprocessEnvTexture(pOutTexture);

                    OwnEnvironmentTextures(pOutTexture);
                }
            }
        }
    }

    return pOutTexture != nullptr && pOutTexture->IsComplete();
}

void TextureManager::UploadEnvironmentCube(uint32_t                               size,
                                           uint32_t                               mipLevels,
                                           DataFormat                             storageFormat,
                                           const HeapVector<HeapVector<Vec4>>&    faces,
                                           const HeapVector<HeapVector<uint8_t>>& blockFaces,
                                           const char*                            name,
                                           RHITexture*&                           texture)
{
    const bool compressed = storageFormat == DataFormat::eBC6HUFloatBlock;
    bool       valid      = size > 0 && mipLevels > 0 && mipLevels <= RHITexture::CalculateTextureMipLevels(size, size)
                         && (compressed ? faces.empty() && uint64_t(mipLevels) * 6 == blockFaces.size()
                                        : storageFormat == DataFormat::eR32G32B32A32SFloat && blockFaces.empty()
                                              && uint64_t(mipLevels) * 6 == faces.size());
    uint64_t   totalBytes = 0;
    for (uint32_t face = 0; valid && face < mipLevels * 6; ++face)
    {
        const uint32_t extent    = std::max(1u, size >> (face / 6));
        uint64_t       faceBytes = 0;
        valid = GetTextureFormatLevelSize(storageFormat, extent, extent, 1, faceBytes) && faceBytes <= UINT32_MAX - totalBytes
             && (compressed ? blockFaces[face].size() == faceBytes : faces[face].size() == faceBytes / sizeof(Vec4));
        if (valid)
        {
            totalBytes += faceBytes;
        }
    }
    texture = nullptr;
    if (valid)
    {
        TextureFormat format{};
        format.format    = storageFormat;
        format.dimension = TextureDimension::eCube;
        format.width = format.height = size;
        format.depth                 = 1;
        format.arrayLayers           = 6;
        format.mipmaps               = mipLevels;
        texture                      = m_pRenderDevice->CreateTextureSampled(format, {.copyUsage = true}, name);
        if (texture != nullptr)
        {
            OwnTexture(texture);
            HeapVector<RHIBufferTextureCopyRegion> regions;
            regions.reserve(size_t(mipLevels) * 6);
            HeapVector<uint8_t> payload(static_cast<size_t>(totalBytes));
            uint32_t            offset = 0;
            for (uint32_t level = 0; level < mipLevels; ++level)
            {
                for (uint32_t face = 0; face < 6; ++face)
                {
                    const uint32_t             index  = level * 6 + face;
                    const uint32_t             extent = std::max(1u, size >> level);
                    RHIBufferTextureCopyRegion region{};
                    region.textureSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);
                    region.textureSubresources.mipmap         = level;
                    region.textureSubresources.baseArrayLayer = face;
                    region.textureSubresources.layerCount     = 1;
                    region.textureSize                        = {extent, extent, 1};
                    region.bufferOffset                       = offset;
                    regions.push_back(region);
                    const uint8_t* source =
                        compressed ? blockFaces[index].data() : reinterpret_cast<const uint8_t*>(faces[index].data());
                    const uint32_t bytes =
                        static_cast<uint32_t>(compressed ? blockFaces[index].size() : faces[index].size() * sizeof(Vec4));
                    std::memcpy(payload.data() + offset, source, bytes);
                    offset += bytes;
                }
            }
            UpdateTextureCube(texture, regions, static_cast<uint32_t>(totalBytes), payload.data());
        }
    }
}

static Vec3 CubeDirection(uint32_t face, float u, float v)
{
    Vec3 direction(0);

    switch (face)
    {
        case 0: direction = Vec3(1, -v, -u); break;
        case 1: direction = Vec3(-1, -v, u); break;
        case 2: direction = Vec3(u, 1, v); break;
        case 3: direction = Vec3(u, -1, -v); break;
        case 4: direction = Vec3(u, -v, 1); break;
        case 5: direction = Vec3(-u, -v, -1); break;
        default: break;
    }

    return glm::normalize(direction);
}

static Vec3 EvaluateIrradiance(const HeapVector<Vec3>& coefficients, const Vec3& direction)
{
    const float x       = direction.x;

    const float y       = direction.y;

    const float z       = direction.z;

    const float basis[] = {0.2820947918f,
                           -0.4886025119f * y,
                           0.4886025119f * z,
                           -0.4886025119f * x,
                           1.0925484306f * x * y,
                           -1.0925484306f * y * z,
                           0.3153915653f * (3 * z * z - 1),
                           -1.0925484306f * x * z,
                           0.5462742153f * (x * x - y * y)};

    Vec3 value(0);

    for (uint32_t index = 0; index < 9 && index < coefficients.size(); ++index)
    {
        value += coefficients[index] * basis[index];
    }

    // The shading texture stores irradiance divided by pi (unit Lambertian response).
    return glm::max(value / glm::pi<float>(), Vec3(0));
}

void TextureManager::LoadSceneEnvironment(const sg::Scene* scene, EnvTexture* environment)
{
    const sg::SceneAssetData& data        = scene->GetAssetData();

    const sg::ImageBasedLightAsset& light = data.imageBasedLights[data.imageBasedLight];

    environment->authoredCubemaps         = true;

    const HeapVector<HeapVector<uint8_t>> emptyBlocks;
    UploadEnvironmentCube(light.size, light.mipLevels, static_cast<DataFormat>(light.specularFormat), light.specularMipFaces,
                          light.specularBlockMipFaces ? *light.specularBlockMipFaces : emptyBlocks, "gltf_environment_specular",
                          environment->pSkybox);

    if (environment->pSkybox != nullptr)
    {
        environment->pPrefiltered         = environment->pSkybox;

        constexpr uint32_t irradianceSize = 64;

        HeapVector<HeapVector<Vec4>> irradiance(6);

        for (uint32_t face = 0; face < 6; ++face)
        {
            irradiance[face].reserve(irradianceSize * irradianceSize);

            for (uint32_t y = 0; y < irradianceSize; ++y)
            {
                for (uint32_t x = 0; x < irradianceSize; ++x)
                {
                    const Vec3 direction =
                        CubeDirection(face, 2 * (x + 0.5f) / irradianceSize - 1, 2 * (y + 0.5f) / irradianceSize - 1);

                    irradiance[face].push_back(Vec4(EvaluateIrradiance(light.irradianceCoefficients, direction), 1));
                }
            }
        }

        UploadEnvironmentCube(irradianceSize, 1, DataFormat::eR32G32B32A32SFloat, irradiance, {}, "gltf_environment_irradiance",
                              environment->pIrradiance);

        RHISamplerCreateInfo sampler     = RHISamplerCreateInfo::CreateLinearRepeat();

        sampler.repeatU                  = RHISamplerRepeatMode::eClampToEdge;

        sampler.repeatV                  = RHISamplerRepeatMode::eClampToEdge;

        sampler.repeatW                  = RHISamplerRepeatMode::eClampToEdge;

        sampler.maxLod                   = static_cast<float>(light.mipLevels - 1);

        environment->pPrefilteredSampler = m_pRenderDevice->CreateSampler(sampler);

        sampler.maxLod                   = 0;

        environment->pIrradianceSampler  = m_pRenderDevice->CreateSampler(sampler);

        m_pRenderDevice->GetRendererServer()->RequestSkyboxRenderer()->PreprocessEnvTexture(environment);

        OwnEnvironmentTextures(environment);
    }
}

void TextureManager::UpdateTexture(RHITexture*& texture, uint32_t dataSize, const uint8_t* data, bool generateMipmaps)
{
    RHIBufferTextureCopyRegion region{};

    region.textureSubresources.aspect     = texture->GetSubResourceRange().aspect;

    region.textureSubresources.layerCount = texture->GetArrayLayers();

    region.textureSize                    = {texture->GetWidth(), texture->GetHeight(), texture->GetDepth()};

    if (!m_pUploadQueue->EnqueueTexture(texture, MakeVecView(&region, 1), dataSize, data, generateMipmaps))
    {
        ReleaseSceneTexture(texture);

        texture = nullptr;
    }
}

void TextureManager::UpdateTextureCube(RHITexture*&                                  texture,
                                       const HeapVector<RHIBufferTextureCopyRegion>& regions,
                                       uint32_t                                      dataSize,
                                       const uint8_t*                                data)
{
    HeapVector<RHIBufferTextureCopyRegion> copy = regions;

    if (!m_pUploadQueue->EnqueueTexture(texture, copy, dataSize, data))
    {
        ReleaseSceneTexture(texture);

        texture = nullptr;
    }
}
} // namespace zen::rc
