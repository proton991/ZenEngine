#include "ZenRender/Scene/Math.h"
#include "Utils/Errors.h"
#include "ZenRender/RDG/RenderGraph.h"
#include "Graphics/RenderCore/TextureManager.h"
#include "ZenRender/Renderer/RendererServer.h"
#include "ZenRender/Features/SkyboxRenderer.h"
#include "SceneGraph/Scene.h"
#include "SceneGraph/Material.h"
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
    uint32_t                     group{0};
    asset::Format                format{asset::Format::UNDEFINED};
    asset::TextureInterpretation interpretation{asset::TextureInterpretation::Default};
    bool                         mixedFormats{false};
    bool                         mixedInterpretations{false};
    bool                         hasAtlasRegion{false};
    bool                         usesOpacity{false};
    bool                         canStream{false};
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
            const bool isAtlas = texture.GetAtlasRegion() != asset::ImageRegion{};
            const HashMap<const asset::ImagePixels*, SceneImageUse>::iterator use = uses.find(texture.pixels.Get());
            if (use == uses.end())
            {
                uses[texture.pixels.Get()] = {.group          = next,
                                              .format         = texture.format,
                                              .interpretation = texture.interpretation,
                                              .hasAtlasRegion = isAtlas};
                groups[index]              = next++;
            }
            else
            {
                use->second.mixedFormats = use->second.mixedFormats || use->second.format != texture.format;
                use->second.mixedInterpretations =
                    use->second.mixedInterpretations || use->second.interpretation != texture.interpretation;
                use->second.hasAtlasRegion = use->second.hasAtlasRegion || isAtlas;
                groups[index]              = use->second.group;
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

void MarkOpacityTexture(const sg::Texture*                                 color,
                        HashMap<const asset::ImagePixels*, SceneImageUse>& uses,
                        HeapVector<const sg::Texture*>&                    standalone)
{
    if (color != nullptr)
    {
        if (color->UsesSharedPixels())
        {
            uses[color->pixels.Get()].usesOpacity = true;
        }
        else
        {
            standalone.push_back(color);
        }
    }
}

// Coverage statistics and ray opacity caches describe source level zero. Preserve
// its physical storage for every view when any layer supplies material coverage.
void ProtectOpacityImages(const sg::Scene&                                   scene,
                          const HeapVector<sg::Texture*>&                    textures,
                          HashMap<const asset::ImagePixels*, SceneImageUse>& uses,
                          HeapVector<const sg::Texture*>&                    standalone)
{
    for (const sg::Material* material : scene.GetComponents<sg::Material>())
    {
        const sg::MaterialData& data = material->data;
        if (material->alphaMode != sg::AlphaMode::Opaque || data.surfaceProperties.y != 0.0f)
        {
            const bool         specGloss = material->pbrWorkflows.specularGlossiness || data.surfaceProperties.w > 0.5f;
            const sg::Texture* color = specGloss ? material->features.diffuseTexture.texture : material->m_pBaseColorTexture;
            MarkOpacityTexture(color, uses, standalone);
            const double index =
                specGloss ? static_cast<double>(data.featureTextures[2].properties.x) : static_cast<double>(data.bcTexIndex);
            if (std::isfinite(index) && index >= 0 && index < static_cast<double>(textures.size())
                && std::floor(index) == index)
            {
                const sg::Texture* indexedColor = textures[static_cast<size_t>(index)];
                if (indexedColor != color)
                {
                    MarkOpacityTexture(indexedColor, uses, standalone);
                }
            }
        }
    }
    std::sort(standalone.begin(), standalone.end(), std::less<const sg::Texture*>());
}

using ImageLease = SharedPtr<const asset::ImagePixels, MultiThreadCounter>;

constexpr uint64_t kMaxSelectiveReadWorkspaceBytes = 1024ull << 20;

enum class SceneImageReadMode : uint8_t
{
    Resolve,
    BoundedWhole,
    IndexedSuffix
};

struct SceneImageReadJob
{
    const sg::Texture* texture{nullptr};
    uint32_t           firstLevel{0};
    uint32_t           levelCount{0};
    uint64_t           maxBytes{UINT64_MAX};
    SceneImageReadMode mode{SceneImageReadMode::Resolve};
};

uint64_t EstimateSceneImageReadBytes(const asset::ImagePixels&      image,
                                     uint32_t                       firstLevel,
                                     uint32_t                       levelCount,
                                     const asset::ImagePayloadCost& cost,
                                     bool                           hasCost)
{
    uint64_t estimated = UINT64_MAX;
    if (levelCount > 0u)
    {
        uint64_t suffixBytes = 0;
        if (GetTextureLogicalByteSize(static_cast<DataFormat>(image.format), std::max(1u, image.width >> firstLevel),
                                      std::max(1u, image.height >> firstLevel), 1u, image.arrayLayers, levelCount,
                                      SampleCount::e1, suffixBytes))
        {
            estimated = suffixBytes;
        }
    }
    else if (hasCost && cost.canonicalBytes > 0u)
    {
        estimated = cost.canonicalBytes;
    }
    else
    {
        uint64_t base = 0;
        if (GetTextureFormatLevelSize(static_cast<DataFormat>(image.format), image.width, image.height, image.arrayLayers,
                                      base))
        {
            estimated = base;
        }
    }
    if (hasCost)
    {
        // Leave space for the encoded input, temporary decode and final lease.
        // The actual native reader enforces the per-slot bound, including scratch.
        constexpr uint64_t scratch = 32ull << 20;
        estimated                  = estimated <= (UINT64_MAX - scratch) / 3 ? 3 * estimated + scratch : UINT64_MAX;
    }
    return std::max<uint64_t>(1u, estimated);
}

bool IsSupportedMaterialTextureFormat(DataFormat format)
{
    return format == DataFormat::eR8G8B8A8UNORM || format == DataFormat::eR8G8B8A8SRGB || format == DataFormat::eBC7UNORMBlock
        || format == DataFormat::eBC7SRGBBlock || format == DataFormat::eBC4UNORMBlock || format == DataFormat::eBC5UNORMBlock;
}

bool IsStreamableDeferredImage(const asset::ImagePixels& image,
                               const SceneImageUse&      use,
                               const DynamicRHI&         rhi,
                               uint64_t                  streamingPoolCap)
{
    const DataFormat viewFormat        = static_cast<DataFormat>(use.format);
    const DataFormat imageFormat       = static_cast<DataFormat>(image.format);
    uint64_t         largestLevelBytes = 0;
    const size_t     totalLevels       = image.mips.size();
    bool valid = image.payloadSource && totalLevels > 1u && image.arrayLayers == 1u && !use.hasAtlasRegion && !use.usesOpacity
              && !use.mixedFormats && !use.mixedInterpretations && IsSupportedMaterialTextureFormat(viewFormat)
              && AreTextureColorViewFormatsCompatible(viewFormat, imageFormat)
              && use.interpretation <= asset::TextureInterpretation::NormalXYPositiveZ
              && ((use.interpretation == asset::TextureInterpretation::NormalXYPositiveZ)
                  == (viewFormat == DataFormat::eBC5UNORMBlock))
              && image.width > 0u && image.height > 0u
              && totalLevels <= RHITexture::CalculateTextureMipLevels(image.width, image.height)
              && GetTextureFormatLevelSize(viewFormat, image.width, image.height, 1u, largestLevelBytes)
              && largestLevelBytes > 0u && largestLevelBytes <= streamingPoolCap;
    if (valid)
    {
        const RHITextureCopyCapabilities caps = rhi.GetTextureCopyCapabilities(viewFormat);
        valid                                 = caps.transferSrc && caps.transferDst && caps.linearFilter;
    }
    return valid;
}

SceneImageReadJob PlanSceneImageRead(const sg::Texture*                                       texture,
                                     const HashMap<const asset::ImagePixels*, SceneImageUse>& uses,
                                     uint32_t                                                 clampedSkip,
                                     bool                                                     selectiveReads,
                                     bool                                                     streamingMode,
                                     uint64_t&                                                estimatedBytes)
{
    SceneImageReadJob job;
    job.texture                     = texture;
    const asset::ImagePixels& image = *texture->pixels;
    asset::ImagePayloadCost   cost{};
    bool                      hasCost = false;
    if (selectiveReads)
    {
        hasCost = image.payloadSource->GetCost(cost);
        if (hasCost)
        {
            const HashMap<const asset::ImagePixels*, SceneImageUse>::const_iterator useIt = uses.find(&image);
            const bool     hasAtlasRegion = useIt != uses.end() && useIt->second.hasAtlasRegion;
            const bool     usesOpacity    = useIt != uses.end() && useIt->second.usesOpacity;
            const uint32_t totalLevels    = static_cast<uint32_t>(image.mips.size());
            const bool     eligible = streamingMode ? (cost.indexed && useIt != uses.end() && useIt->second.canStream)
                                                    : (cost.indexed && totalLevels > 1u && !hasAtlasRegion && !usesOpacity);
            if (eligible)
            {
                job.firstLevel = std::min(clampedSkip, totalLevels - 1u);
                job.levelCount = totalLevels - job.firstLevel;
                job.mode       = SceneImageReadMode::IndexedSuffix;
            }
            else
            {
                job.mode = SceneImageReadMode::BoundedWhole;
            }
        }
    }
    estimatedBytes = EstimateSceneImageReadBytes(image, job.firstLevel, job.levelCount, cost, hasCost);
    return job;
}

asset::ImageReadResult ReadSceneImage(SceneImageReadJob job)
{
    asset::ImageReadResult    result;
    const asset::ImagePixels& descriptor = *job.texture->pixels;
    if (job.mode == SceneImageReadMode::Resolve)
    {
        asset::ResolveImagePixels(job.texture->pixels, result.pixels, &result.error);
    }
    else
    {
        result                      = descriptor.payloadSource->ReadLevels({job.firstLevel, job.levelCount, job.maxBytes});
        const size_t expectedLevels = descriptor.mips.size() - job.firstLevel;
        if (result.pixels
            && (result.pixels->payloadSource || result.pixels->format != descriptor.format
                || result.pixels->arrayLayers != descriptor.arrayLayers || result.pixels->mips.size() != expectedLevels
                || result.pixels->width != std::max(1u, descriptor.width >> job.firstLevel)
                || result.pixels->height != std::max(1u, descriptor.height >> job.firstLevel)))
        {
            result.pixels.Reset();
            result.error = "Mip payload disagrees with the source layout";
        }
    }
    if (!result.pixels)
    {
        LOGE("Cannot read texture '{}': {}", job.texture->GetName(), result.error);
    }
    return result;
}

// Read independent package parts while the render thread stages the preceding images.
// Limit the lookahead for large textures and never hold a decoded copy for each view.
class SceneImagePrefetch
{
public:
    SceneImagePrefetch(const HeapVector<sg::Texture*>&                          textures,
                       const HeapVector<uint32_t>&                              order,
                       const HashMap<const asset::ImagePixels*, SceneImageUse>& uses,
                       uint32_t                                                 clampedSkip,
                       bool                                                     selectiveReads,
                       bool                                                     streamingMode)
    {
        const asset::ImagePixels* previous = nullptr;
        uint64_t                  largest  = 1;
        for (uint32_t index : order)
        {
            const sg::Texture* texture = textures[index];
            if (texture->UsesSharedPixels() && texture->pixels->payloadSource && previous != texture->pixels.Get())
            {
                previous                = texture->pixels.Get();
                uint64_t estimatedBytes = 1;
                m_jobs.push_back(PlanSceneImageRead(texture, uses, clampedSkip, selectiveReads, streamingMode, estimatedBytes));
                largest = std::max(largest, estimatedBytes);
            }
        }
        size_t slots = 0;
        if (selectiveReads)
        {
            m_maxReadBytes             = kMaxSelectiveReadWorkspaceBytes;
            const uint64_t budgetSlots = largest <= m_maxReadBytes ? m_maxReadBytes / largest : 0u;
            const size_t   maxSlots    = std::min<uint64_t>({m_jobs.size(), 6u, std::thread::hardware_concurrency()});
            // Reserve one slot for the caller's active lease so retired slots never overlap beyond the cap.
            slots = budgetSlots > 2u ? std::min<size_t>(maxSlots, static_cast<size_t>(budgetSlots - 1u)) : 0u;
            const uint64_t perSlotMaxBytes = slots > 1u ? m_maxReadBytes / (slots + 1u) : m_maxReadBytes;
            for (SceneImageReadJob& job : m_jobs)
            {
                job.maxBytes = perSlotMaxBytes;
            }
        }
        else
        {
            // Budget base levels across the read-ahead jobs; mip storage and codec scratch are additional.
            constexpr uint64_t lookaheadBaseBytes = 384ull << 20;
            slots = std::min<uint64_t>({m_jobs.size(), 6u, std::thread::hardware_concurrency(), lookaheadBaseBytes / largest});
        }
        if (slots > 1)
        {
            m_workers.Resize(static_cast<uint32_t>(slots));
            for (size_t index = 0; index < slots; ++index)
            {
                m_reads.push_back(m_workers.Push(&ReadSceneImage, m_jobs[index]));
            }
        }
    }

    uint64_t GetMaxReadBytes() const
    {
        return m_maxReadBytes;
    }

    ImageLease Next(MaterialMipSkipStats& stats, uint32_t& firstLevel)
    {
        const SceneImageReadJob& job = m_jobs[m_next];
        asset::ImageReadResult   result;
        if (m_reads.empty())
        {
            result = ReadSceneImage(job);
        }
        else
        {
            std::future<asset::ImageReadResult>& slot = m_reads[m_next % m_reads.size()];
            result                                    = slot.get();
            const size_t lookahead                    = m_next + m_reads.size();
            if (lookahead < m_jobs.size())
            {
                slot = m_workers.Push(&ReadSceneImage, m_jobs[lookahead]);
            }
        }
        ++m_next;
        firstLevel = job.firstLevel;
        if (result.pixels && job.mode == SceneImageReadMode::IndexedSuffix)
        {
            ++stats.indexedReads;
            stats.indexedStoredBytes  += result.storedBytesRead;
            stats.indexedDecodedBytes += result.decodedBytes;
        }
        else if (result.pixels && job.mode == SceneImageReadMode::BoundedWhole)
        {
            ++stats.wholeReads;
            stats.wholeStoredBytes  += result.storedBytesRead;
            stats.wholeDecodedBytes += result.decodedBytes;
        }
        return std::move(result.pixels);
    }

private:
    HeapVector<SceneImageReadJob>                   m_jobs;
    ThreadPool<void, uint32_t>                      m_workers;
    HeapVector<std::future<asset::ImageReadResult>> m_reads;
    size_t                                          m_next{0};
    uint64_t                                        m_maxReadBytes{0};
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
    bool             valid      = IsSupportedMaterialTextureFormat(format);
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

// A sampled swizzle reconstructs absent R and A exactly. Authored levels may
// contain different constants, so inspect the whole chain before choosing storage.
DataFormat MaterialChannelFormat(const sg::Texture& texture)
{
    DataFormat   format     = DataFormat::eR8G8B8A8UNORM;
    bool         compatible = true;
    bool         blue       = false;
    const size_t count      = std::max<size_t>(1, texture.GetMipBytes().size());
    for (uint32_t level = 0; compatible && level < count; ++level)
    {
        const VectorView<const uint8_t> source = texture.GetLayerMipBytes(level);
        compatible                             = !source.empty() && source.size() % 4 == 0;
        for (size_t i = 0; compatible && i < source.size(); i += 4)
        {
            compatible  = source[i] == 0 && source[i + 3] == 255;
            blue       |= source[i + 2] != 0;
        }
    }
    if (compatible)
    {
        format = blue ? DataFormat::eR8G8UNORM : DataFormat::eR8UNORM;
    }
    return format;
}

DataFormat MaterialStorageFormat(const DynamicRHI& rhi, const sg::Texture& texture)
{
    DataFormat format = MaterialChannelFormat(texture);
    if (format != DataFormat::eR8G8B8A8UNORM)
    {
        const RHITextureCopyCapabilities caps = rhi.GetTextureCopyCapabilities(format);
        if (!caps.transferSrc || !caps.transferDst || !caps.blitSrc || !caps.blitDst || !caps.linearFilter)
        {
            format = DataFormat::eR8G8B8A8UNORM;
        }
    }
    return format;
}

uint32_t ChannelDivisor(DataFormat format)
{
    return format == DataFormat::eR8UNORM ? 4u : format == DataFormat::eR8G8UNORM ? 2u : 1u;
}

void CopyMaterialLevel(VectorView<const uint8_t> source, DataFormat format, uint8_t* dest)
{
    if (format == DataFormat::eR8UNORM)
    {
        for (size_t i = 0; i < source.size() / 4; ++i)
        {
            dest[i] = source[4 * i + 1];
        }
    }
    else if (format == DataFormat::eR8G8UNORM)
    {
        for (size_t i = 0; i < source.size() / 4; ++i)
        {
            dest[2 * i]     = source[4 * i + 1];
            dest[2 * i + 1] = source[4 * i + 2];
        }
    }
    else
    {
        std::memcpy(dest, source.data(), source.size());
    }
}

void PackAuthoredMipUpload(const HeapVector<HeapVector<uint8_t>>&  mips,
                           uint32_t                                firstSourceLevel,
                           uint32_t                                levelCount,
                           uint32_t                                baseWidth,
                           uint32_t                                baseHeight,
                           uint32_t                                arrayLayers,
                           DataFormat                              storageFormat,
                           HeapVector<RHIBufferTextureCopyRegion>& regions,
                           HeapVector<uint8_t>&                    packedPixels)
{
    regions.clear();
    regions.reserve(levelCount);
    const uint32_t divisor     = ChannelDivisor(storageFormat);
    uint32_t       packedBytes = 0;
    for (uint32_t level = 0; level < levelCount; ++level)
    {
        packedBytes += static_cast<uint32_t>(mips[firstSourceLevel + level].size()) / divisor;
    }
    packedPixels.resize(packedBytes);
    uint32_t offset = 0;
    for (uint32_t level = 0; level < levelCount; ++level)
    {
        RHIBufferTextureCopyRegion region{};
        region.textureSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);
        region.textureSubresources.mipmap     = level;
        region.textureSubresources.layerCount = arrayLayers;
        region.textureSize                    = {std::max(1u, baseWidth >> level), std::max(1u, baseHeight >> level), 1u};
        region.bufferOffset                   = offset;
        regions.push_back(region);

        const HeapVector<uint8_t>& mip = mips[firstSourceLevel + level];
        CopyMaterialLevel({mip.data(), mip.size()}, storageFormat, packedPixels.data() + offset);
        offset += static_cast<uint32_t>(mip.size()) / divisor;
    }
}

RHITextureView* CreateMaterialTextureView(RenderDevice& renderDevice,
                                          RHITexture*   texture,
                                          DataFormat    viewFormat,
                                          uint32_t      mipmaps,
                                          uint32_t      arrayLayers,
                                          uint32_t      baseArrayLayer,
                                          NameID        name)
{
    RHITextureView* view = nullptr;
    if (texture != nullptr)
    {
        if (ChannelDivisor(viewFormat) == 1u && arrayLayers == 1u && texture->GetFormat() == viewFormat)
        {
            view = texture->GetDefaultView();
        }
        else
        {
            TextureViewFormat format;
            format.format = viewFormat;
            if (ChannelDivisor(viewFormat) != 1u)
            {
                // Absent B and A components of R8 and RG8 sample as zero and one.
                using Channel     = RHIComponentSwizzle;
                format.components = {Channel::eB, Channel::eR, Channel::eG, Channel::eA};
            }
            format.dimension      = TextureDimension::e2D;
            format.mipmaps        = mipmaps;
            format.baseArrayLayer = baseArrayLayer;
            view                  = renderDevice.CreateTextureView(texture, format, name);
        }
    }
    return view;
}

std::array<float, 256> BuildSrgbToLinearTable()
{
    std::array<float, 256> table{};
    for (uint32_t index = 0; index < 256u; ++index)
    {
        const float srgb = static_cast<float>(index) / 255.0f;
        table[index]     = srgb <= 0.04045f ? srgb / 12.92f : std::pow((srgb + 0.055f) / 1.055f, 2.4f);
    }
    return table;
}

const std::array<float, 256>& GetSrgbToLinearTable()
{
    static const std::array<float, 256> table = BuildSrgbToLinearTable();
    return table;
}

uint8_t LinearToSrgbByte(float linear)
{
    const float clamped = std::clamp(linear, 0.0f, 1.0f);
    const float srgb    = clamped <= 0.0031308f ? clamped * 12.92f : 1.055f * std::pow(clamped, 1.0f / 2.4f) - 0.055f;
    return static_cast<uint8_t>(std::lround(std::clamp(srgb, 0.0f, 1.0f) * 255.0f));
}

struct BilinearAxisSample
{
    uint32_t i0{0};
    uint32_t i1{0};
    float    weight{0.0f};
};

void BuildBilinearAxisSamples(uint32_t srcExtent, uint32_t dstExtent, HeapVector<BilinearAxisSample>& samples)
{
    samples.resize(dstExtent);
    const double  scale    = static_cast<double>(srcExtent) / static_cast<double>(dstExtent);
    const int64_t maxIndex = static_cast<int64_t>(srcExtent) - 1;
    for (uint32_t dst = 0; dst < dstExtent; ++dst)
    {
        const double  coord      = (static_cast<double>(dst) + 0.5) * scale - 0.5;
        const double  floorCoord = std::floor(coord);
        const int64_t i0         = std::clamp<int64_t>(static_cast<int64_t>(floorCoord), 0, maxIndex);
        const int64_t i1         = std::clamp<int64_t>(static_cast<int64_t>(floorCoord) + 1, 0, maxIndex);
        samples[dst] = {static_cast<uint32_t>(i0), static_cast<uint32_t>(i1), static_cast<float>(coord - floorCoord)};
    }
}

// Matches Vulkan vkCmdBlitImage(VK_FILTER_LINEAR) mip halving for uncompressed 8-bit formats,
// including odd extents, single-axis clamping, and sRGB RGB linear-light filtering with linear alpha.
void ReduceMipLevelBilinear(VectorView<const uint8_t> src,
                            uint32_t                  srcWidth,
                            uint32_t                  srcHeight,
                            uint32_t                  channels,
                            bool                      srgbRgb,
                            HeapVector<uint8_t>&      dst,
                            uint32_t&                 dstWidth,
                            uint32_t&                 dstHeight)
{
    dstWidth  = std::max(1u, srcWidth >> 1);
    dstHeight = std::max(1u, srcHeight >> 1);
    dst.resize(static_cast<size_t>(dstWidth) * dstHeight * channels);
    HeapVector<BilinearAxisSample> xSamples;
    HeapVector<BilinearAxisSample> ySamples;
    BuildBilinearAxisSamples(srcWidth, dstWidth, xSamples);
    BuildBilinearAxisSamples(srcHeight, dstHeight, ySamples);
    const std::array<float, 256>& srgbLut   = GetSrgbToLinearTable();
    const size_t                  srcStride = static_cast<size_t>(srcWidth) * channels;
    for (uint32_t dy = 0; dy < dstHeight; ++dy)
    {
        const BilinearAxisSample& ys     = ySamples[dy];
        const uint8_t* const      row0   = src.data() + static_cast<size_t>(ys.i0) * srcStride;
        const uint8_t* const      row1   = src.data() + static_cast<size_t>(ys.i1) * srcStride;
        uint8_t* const            outRow = dst.data() + static_cast<size_t>(dy) * dstWidth * channels;
        const float               wy0    = 1.0f - ys.weight;
        const float               wy1    = ys.weight;
        for (uint32_t dx = 0; dx < dstWidth; ++dx)
        {
            const BilinearAxisSample& xs  = xSamples[dx];
            const float               wx0 = 1.0f - xs.weight;
            const float               wx1 = xs.weight;
            const float               w00 = wx0 * wy0;
            const float               w10 = wx1 * wy0;
            const float               w01 = wx0 * wy1;
            const float               w11 = wx1 * wy1;
            const uint8_t* const      p00 = row0 + static_cast<size_t>(xs.i0) * channels;
            const uint8_t* const      p10 = row0 + static_cast<size_t>(xs.i1) * channels;
            const uint8_t* const      p01 = row1 + static_cast<size_t>(xs.i0) * channels;
            const uint8_t* const      p11 = row1 + static_cast<size_t>(xs.i1) * channels;
            uint8_t* const            out = outRow + static_cast<size_t>(dx) * channels;
            for (uint32_t c = 0; c < channels; ++c)
            {
                if (srgbRgb && c < 3u)
                {
                    const float linear =
                        w00 * srgbLut[p00[c]] + w10 * srgbLut[p10[c]] + w01 * srgbLut[p01[c]] + w11 * srgbLut[p11[c]];
                    out[c] = LinearToSrgbByte(linear);
                }
                else
                {
                    const float filtered = w00 * static_cast<float>(p00[c]) + w10 * static_cast<float>(p10[c])
                                         + w01 * static_cast<float>(p01[c]) + w11 * static_cast<float>(p11[c]);
                    out[c]               = static_cast<uint8_t>(std::lround(std::clamp(filtered, 0.0f, 255.0f)));
                }
            }
        }
    }
}

void ReduceBaseMipBilinear(VectorView<const uint8_t> source,
                           uint32_t                  sourceWidth,
                           uint32_t                  sourceHeight,
                           DataFormat                format,
                           uint32_t                  steps,
                           HeapVector<uint8_t>&      outPixels)
{
    const uint32_t            channels = format == DataFormat::eR8UNORM ? 1u : format == DataFormat::eR8G8UNORM ? 2u : 4u;
    const bool                srgbRgb  = format == DataFormat::eR8G8B8A8SRGB;
    HeapVector<uint8_t>       scratch;
    VectorView<const uint8_t> current        = source;
    uint32_t                  width          = sourceWidth;
    uint32_t                  height         = sourceHeight;
    uint32_t                  completedSteps = 0;
    outPixels.clear();
    for (uint32_t step = 0; step < steps && (width > 1u || height > 1u); ++step)
    {
        uint32_t             nextWidth  = 0;
        uint32_t             nextHeight = 0;
        HeapVector<uint8_t>& target     = (step % 2u == 0u) ? outPixels : scratch;
        ReduceMipLevelBilinear(current, width, height, channels, srgbRgb, target, nextWidth, nextHeight);
        current = VectorView<const uint8_t>(target.data(), target.size());
        width   = nextWidth;
        height  = nextHeight;
        ++completedSteps;
    }
    if (completedSteps > 0u && completedSteps % 2u == 0u)
    {
        outPixels = std::move(scratch);
    }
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
                                       const SceneTextureVisitor&   visitTexture,
                                       uint32_t                     materialMipSkip,
                                       HeapVector<uint32_t>*        outStreamableImages)
{
    const HeapVector<sg::Texture*> sources = pScene ? pScene->GetComponents<sg::Texture>() : HeapVector<sg::Texture*>{};
    LoadTextureSet(pScene, outTextures, visitTexture, materialMipSkip, outStreamableImages, sources);
}

void TextureManager::LoadModelTextures(const sg::Scene&                model,
                                       const HeapVector<sg::Texture*>& sources,
                                       HeapVector<RHITextureView*>&    views)
{
    const MaterialMipSkipStats startup = m_lastMaterialMipSkipStats;
    LoadTextureSet(&model, views, {}, 0, nullptr, sources);
    m_lastMaterialMipSkipStats = startup;
}

void TextureManager::LoadTextureSet(const sg::Scene*                pScene,
                                    HeapVector<RHITextureView*>&    outTextures,
                                    const SceneTextureVisitor&      visitTexture,
                                    uint32_t                        materialMipSkip,
                                    HeapVector<uint32_t>*           outStreamableImages,
                                    const HeapVector<sg::Texture*>& textures)
{
    if (outStreamableImages != nullptr)
    {
        outStreamableImages->clear();
    }
    const bool     streamingMode             = outStreamableImages != nullptr;
    const uint32_t clampedSkip               = std::min(materialMipSkip, 31u);
    m_lastMaterialMipSkipStats               = {};
    m_lastMaterialMipSkipStats.requestedSkip = clampedSkip;
    if (pScene == nullptr)
    {
        LOGE("Cannot load textures from a null scene");
    }
    else
    {
        HeapVector<uint32_t>                              order;
        HashMap<const asset::ImagePixels*, SceneImageUse> uses;
        GroupSceneImages(textures, order, uses);
        HeapVector<const sg::Texture*> standaloneOpacity;
        if (clampedSkip != 0)
        {
            ProtectOpacityImages(*pScene, textures, uses, standaloneOpacity);
        }
        const bool selectiveReads = clampedSkip > 0u && (streamingMode || !visitTexture);
        if (streamingMode && selectiveReads && m_pUploadQueue)
        {
            for (HashMap<const asset::ImagePixels*, SceneImageUse>::value_type& use : uses)
            {
                use.second.canStream = IsStreamableDeferredImage(*use.first, use.second, m_pRenderDevice->GetRHI(),
                                                                 m_pUploadQueue->GetStreamingPoolSize());
            }
        }
        HashMap<const asset::ImagePixels*, HashMap<uint32_t, SceneImagePage>> images;
        SceneImagePrefetch prefetch(textures, order, uses, clampedSkip, selectiveReads, streamingMode);
        m_lastMaterialMipSkipStats.maxReadBytes                                     = prefetch.GetMaxReadBytes();
        const size_t                                                          first = outTextures.size();
        outTextures.resize(first + textures.size());
        SharedPtr<const asset::ImagePixels, MultiThreadCounter> lease;
        uint32_t                                                firstLevel = 0;
        const asset::ImagePixels*                               leased   = nullptr;
        bool                                                    resolved = true;
        HeapVector<uint8_t>                                     packed;
        HeapVector<uint8_t>                                     reducedBase;
        for (uint32_t textureIndex : order)
        {
            const sg::Texture*        source   = textures[textureIndex];
            const asset::ImagePixels* image    = source->UsesSharedPixels() ? source->pixels.Get() : nullptr;
            const bool                deferred = image != nullptr && image->payloadSource;
            if (image != leased)
            {
                lease.Reset();
                firstLevel = 0;
                leased     = image;
                if (deferred)
                {
                    lease = prefetch.Next(m_lastMaterialMipSkipStats, firstLevel);
                }
                resolved = !deferred || bool(lease);
            }
            const bool  indexedPartial = firstLevel > 0 && resolved;
            sg::Texture resident(*source, lease);
            if (indexedPartial)
            {
                resident.width  = lease->width;
                resident.height = lease->height;
            }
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
            const bool hasAuthoredMips = indexedPartial || !pSgTexture->GetMipBytes().empty();
            // Authored levels share one texture across its views; only a second view format needs mutability.
            texFormat.mutableFormat =
                pSgTexture->UsesSharedPixels() && hasAuthoredMips && uses[image].mixedFormats
                && (texFormat.format == DataFormat::eR8G8B8A8UNORM || texFormat.format == DataFormat::eR8G8B8A8SRGB
                    || texFormat.format == DataFormat::eBC7UNORMBlock || texFormat.format == DataFormat::eBC7SRGBBlock);

            const bool     compressed     = GetTextureFormatBlockInfo(texFormat.format).width > 1;
            const uint32_t originalWidth  = source->width;
            const uint32_t originalHeight = source->height;
            const uint32_t originalMipLevels =
                indexedPartial
                    ? static_cast<uint32_t>(image->mips.size())
                    : (hasAuthoredMips
                           ? static_cast<uint32_t>(pSgTexture->GetMipBytes().size())
                           : (compressed ? 1u : RHITexture::CalculateTextureMipLevels(pSgTexture->width, pSgTexture->height)));
            texFormat.mipmaps = indexedPartial ? static_cast<uint32_t>(pSgTexture->GetMipBytes().size()) : originalMipLevels;

            uint32_t   payloadSize = 0;
            const bool payloadFits = resolved
                                  && (!indexedPartial || (source->width == image->width && source->height == image->height))
                                  && ValidSceneTexturePayload(*pSgTexture, payloadSize)
                                  && ValidSceneAtlasRegion(*pSgTexture, *pScene, m_pRenderDevice->GetGPUInfo());
            const bool isSpatialAtlas =
                pSgTexture->GetAtlasRegion() != asset::ImageRegion{} || (image != nullptr && uses[image].hasAtlasRegion);
            const bool usesOpacity   = clampedSkip != 0
                                    && (image != nullptr ? uses[image].usesOpacity
                                                         : std::binary_search(standaloneOpacity.begin(), standaloneOpacity.end(),
                                                                              source, std::less<const sg::Texture*>()));
            uint32_t   effectiveSkip = firstLevel;
            uint32_t   uploadSkip    = 0u;
            if (!streamingMode && !indexedPartial && clampedSkip > 0u && payloadFits && !isSpatialAtlas && !usesOpacity
                && originalMipLevels > 1u)
            {
                effectiveSkip     = std::min(clampedSkip, originalMipLevels - 1u);
                uploadSkip        = effectiveSkip;
                texFormat.width   = std::max(1u, pSgTexture->width >> effectiveSkip);
                texFormat.height  = std::max(1u, pSgTexture->height >> effectiveSkip);
                texFormat.mipmaps = originalMipLevels - effectiveSkip;
            }
            const asset::ImagePixels* owner = payloadFits ? image : nullptr;
            // Generated mip values depend on the color interpretation. Authored
            // levels can share storage across compatible linear/sRGB views.
            const uint32_t                                    storageKey = hasAuthoredMips ? 0u : uint32_t(texFormat.format);
            HashMap<uint32_t, SceneImagePage>& pages      = images[owner];
            const HashMap<uint32_t, SceneImagePage>::iterator page     = pages.find(storageKey);
            const bool                                        fresh    = page == pages.end();
            RHITexture*                                       pTexture = fresh ? nullptr : page->second.texture;
            RHITextureView*                                   view     = nullptr;
            const uint64_t viewKey = (uint64_t(pSgTexture->GetArrayLayer()) << 32) | uint32_t(texFormat.format);
            if (payloadFits)
            {
                packed.clear();
                reducedBase.clear();
                if (fresh)
                {
                    if (texFormat.format == DataFormat::eR8G8B8A8UNORM && !isSpatialAtlas && texFormat.arrayLayers == 1
                        && (image == nullptr || !uses[image].mixedFormats) && !(streamingMode && indexedPartial))
                    {
                        texFormat.format = MaterialStorageFormat(m_pRenderDevice->GetRHI(), *pSgTexture);
                    }
                    pTexture = m_pRenderDevice->CreateTextureSampled(
                        texFormat, {.copyUsage = true, .memoryCategory = RHIGPUMemoryCategory::eMaterialTexture},
                        pSgTexture->GetName());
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
                    view = CreateMaterialTextureView(*m_pRenderDevice, pTexture, texFormat.format, texFormat.mipmaps,
                                                     texFormat.arrayLayers, pSgTexture->GetArrayLayer(), pSgTexture->GetName());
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

            uint64_t originalUploadBytes = 0;
            uint64_t actualUploadBytes   = 0;
            if (pTexture != nullptr && view != nullptr && fresh)
            {
                if (!hasAuthoredMips)
                {
                    const uint32_t divisor = ChannelDivisor(texFormat.format);
                    if (divisor > 1)
                    {
                        packed.resize(payloadSize / divisor);
                        CopyMaterialLevel(pSgTexture->GetBytes(), texFormat.format, packed.data());
                    }
                    const VectorView<const uint8_t> basePixels =
                        !packed.empty() ? VectorView<const uint8_t>(packed.data(), packed.size()) : pSgTexture->GetBytes();
                    originalUploadBytes                    = basePixels.size();
                    VectorView<const uint8_t> uploadPixels = basePixels;
                    if (effectiveSkip > 0u)
                    {
                        ReduceBaseMipBilinear(basePixels, pSgTexture->width, pSgTexture->height, texFormat.format,
                                              effectiveSkip, reducedBase);
                        uploadPixels = VectorView<const uint8_t>(reducedBase.data(), reducedBase.size());
                    }
                    actualUploadBytes = uploadPixels.size();
                    UpdateTexture(pTexture, static_cast<uint32_t>(uploadPixels.size()), uploadPixels.data(),
                                  texFormat.mipmaps > 1);
                }
                else
                {
                    HeapVector<RHIBufferTextureCopyRegion> regions;
                    HeapVector<uint8_t>                    pixels;
                    const uint32_t                         divisor = ChannelDivisor(texFormat.format);
                    PackAuthoredMipUpload(pSgTexture->GetMipBytes(), uploadSkip, texFormat.mipmaps, texFormat.width,
                                          texFormat.height, texFormat.arrayLayers, texFormat.format, regions, pixels);
                    originalUploadBytes = payloadSize / divisor;
                    actualUploadBytes   = pixels.size();
                    UpdateTextureCube(pTexture, regions, static_cast<uint32_t>(pixels.size()), pixels.data());
                }
            }

            if (pTexture == nullptr)
            {
                view = nullptr;
            }
            if (fresh)
            {
                if (pTexture != nullptr && view != nullptr)
                {
                    if (streamingMode && indexedPartial)
                    {
                        outStreamableImages->push_back(textureIndex);
                    }
                    ++m_lastMaterialMipSkipStats.uniqueImages;
                    uint64_t   originalImageBytes = 0;
                    uint64_t   actualImageBytes   = 0;
                    const bool known =
                        GetTextureLogicalByteSize(texFormat.format, originalWidth, originalHeight, 1, texFormat.arrayLayers,
                                                  originalMipLevels, SampleCount::e1, originalImageBytes)
                        && GetTextureLogicalByteSize(texFormat.format, texFormat.width, texFormat.height, 1,
                                                     texFormat.arrayLayers, texFormat.mipmaps, SampleCount::e1,
                                                     actualImageBytes);
                    ZEN_VERIFY(known);
                    m_lastMaterialMipSkipStats.allocationBytes     += pTexture->GetAllocationSize();
                    m_lastMaterialMipSkipStats.originalImageBytes  += originalImageBytes;
                    m_lastMaterialMipSkipStats.actualImageBytes    += actualImageBytes;
                    m_lastMaterialMipSkipStats.originalUploadBytes += indexedPartial ? originalImageBytes : originalUploadBytes;
                    m_lastMaterialMipSkipStats.actualUploadBytes   += actualUploadBytes;
                    if (effectiveSkip > 0u)
                    {
                        ++m_lastMaterialMipSkipStats.reducedImages;
                        if (hasAuthoredMips)
                        {
                            ++m_lastMaterialMipSkipStats.reducedAuthoredImages;
                        }
                        else
                        {
                            ++m_lastMaterialMipSkipStats.reducedGeneratedImages;
                        }
                    }
                    else if (clampedSkip != 0u && isSpatialAtlas)
                    {
                        ++m_lastMaterialMipSkipStats.excludedSpatialAtlasImages;
                    }
                    else if (usesOpacity && originalMipLevels > 1u)
                    {
                        ++m_lastMaterialMipSkipStats.excludedOpacityImages;
                    }
                    else if (clampedSkip != 0u && compressed)
                    {
                        ++m_lastMaterialMipSkipStats.excludedSingleLevelBCImages;
                    }
                    else if (clampedSkip != 0u)
                    {
                        ++m_lastMaterialMipSkipStats.excludedSingleLevelImages;
                    }
                }
                else
                {
                    ++m_lastMaterialMipSkipStats.excludedInvalidImages;
                }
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
        if (clampedSkip > 0u)
        {
            const MaterialMipSkipStats& stats = m_lastMaterialMipSkipStats;
            LOGI("Material mip skip diagnostic (skip={}): unique_images={}, reduced={} (authored={}, generated={}), "
                 "excluded=[spatial_atlas={}, opacity={}, single_level_bc={}, single_level_other={}, invalid_or_failed={}], "
                 "logical_bytes={}->{}, upload_bytes={}->{}, allocation_bytes={}",
                 stats.requestedSkip, stats.uniqueImages, stats.reducedImages, stats.reducedAuthoredImages,
                 stats.reducedGeneratedImages, stats.excludedSpatialAtlasImages, stats.excludedOpacityImages,
                 stats.excludedSingleLevelBCImages, stats.excludedSingleLevelImages, stats.excludedInvalidImages,
                 stats.originalImageBytes, stats.actualImageBytes, stats.originalUploadBytes, stats.actualUploadBytes,
                 stats.allocationBytes);
        }
    }
}

namespace
{
bool MatchesResidentMipChain(const MaterialMipTransitionRequest& request, uint32_t totalLevels)
{
    const sg::Texture*                       source                = request.source;
    RHITextureView*                          currentView           = request.currentView;
    const RHITexture*                        currentTexture        = currentView->GetTexture();
    const RHITextureCreateInfo&              currentInfo           = currentTexture->GetBaseInfo();
    const RHITextureSubresourceRange&        viewRange             = currentView->GetSubResourceRange();
    const uint32_t                           expectedCurrentWidth  = std::max(1u, source->width >> request.currentFirstLevel);
    const uint32_t                           expectedCurrentHeight = std::max(1u, source->height >> request.currentFirstLevel);
    const uint32_t                           expectedCurrentMips   = totalLevels - request.currentFirstLevel;
    const RHIFlags<RHITextureAspectFlagBits> colorAspect(RHITextureAspectFlagBits::eColor);
    return currentInfo.type == RHITextureType::e2D && currentView->GetTextureType() == RHITextureType::e2D
        && currentInfo.depth == 1u && currentInfo.samples == SampleCount::e1 && currentInfo.arrayLayers == 1u
        && currentInfo.usageFlags.HasFlag(RHITextureUsageFlagBits::eSampled)
        && currentInfo.usageFlags.HasFlag(RHITextureUsageFlagBits::eTransferSrc) && currentInfo.width == expectedCurrentWidth
        && currentInfo.height == expectedCurrentHeight && currentInfo.mipmaps == expectedCurrentMips
        && viewRange.aspect == colorAspect && viewRange.baseMipLevel == 0u && viewRange.levelCount == currentInfo.mipmaps
        && viewRange.baseArrayLayer == 0u && viewRange.layerCount == 1u;
}

bool ValidateTransitionLevels(const MaterialMipTransitionRequest& request,
                              const TextureFormat&                format,
                              MaterialMipTransitionResult&        result)
{
    bool valid = false;
    if (request.targetFirstLevel > request.currentFirstLevel)
    {
        valid = !request.missingLevels;
    }
    else if (request.missingLevels && !request.missingLevels->payloadSource)
    {
        sg::Texture fine(*request.source, request.missingLevels);
        fine.width           = format.width;
        fine.height          = format.height;
        uint32_t payloadSize = 0;
        valid                = fine.GetArrayLayers() == 1 && fine.pixels->format == request.source->pixels->format
                            && fine.GetMipBytes().size() == request.currentFirstLevel - request.targetFirstLevel
                            && ValidSceneTexturePayload(fine, payloadSize);
        if (valid && ChannelDivisor(format.format) > 1u)
        {
            // A coarse level can be constant in a channel that varies at finer resolutions.
            // Reuse requires that the old storage can represent every incoming texel.
            valid = ChannelDivisor(MaterialChannelFormat(fine)) >= ChannelDivisor(format.format);
            if (!valid)
            {
                result.status = MaterialMipTransitionStatus::eUnsupportedStorage;
                result.reason = "Missing mip levels cannot preserve packed material channel storage";
            }
        }
    }
    if (!valid && result.reason.empty())
    {
        result.reason = "Mip payload does not match the missing level range or format";
    }
    return valid;
}

bool SubmitMipCopies(RenderDevice&                       device,
                     const MaterialMipTransitionRequest& request,
                     RHITexture*                         newTexture,
                     uint32_t                            totalLevels,
                     ResourceRetirement&                 retirement)
{
    const sg::Texture*               source            = request.source;
    RHITexture*                      currentTexture    = request.currentView->GetTexture();
    const uint32_t                   overlapFirstLevel = std::max(request.currentFirstLevel, request.targetFirstLevel);
    const uint32_t                   copiedLevelCount  = totalLevels - overlapFirstLevel;
    HeapVector<RHITextureCopyRegion> copyRegions;
    copyRegions.reserve(copiedLevelCount);
    for (uint32_t index = 0; index < copiedLevelCount; ++index)
    {
        const uint32_t       sourceLevel = overlapFirstLevel + index;
        RHITextureCopyRegion region{};
        region.size = {std::max(1u, source->width >> sourceLevel), std::max(1u, source->height >> sourceLevel), 1u};
        region.srcSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);
        region.srcSubresources.mipmap         = sourceLevel - request.currentFirstLevel;
        region.srcSubresources.baseArrayLayer = 0u;
        region.srcSubresources.layerCount     = 1u;
        region.dstSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);
        region.dstSubresources.mipmap         = sourceLevel - request.targetFirstLevel;
        region.dstSubresources.baseArrayLayer = 0u;
        region.dstSubresources.layerCount     = 1u;
        copyRegions.push_back(region);
    }

    RenderGraph copyGraph(device.GetRDGContext(), "MaterialMipTransition");

    bool submitted = copyGraph.Begin();
    if (submitted)
    {
        copyGraph.AddTransferPass("MaterialMipTransitionCopy").CopyTexture(currentTexture, newTexture, copyRegions);
        submitted = copyGraph.End();
    }
    if (submitted)
    {
        submitted = device.ExecuteRenderGraph(copyGraph, &retirement);
    }



    return submitted;
}
} // namespace

MaterialMipTransitionResult TextureManager::TransitionMaterialTextureMips(const MaterialMipTransitionRequest& request)
{
    MaterialMipTransitionResult result{};
    const sg::Texture*          source  = request.source;
    const asset::ImagePixels*   image   = source && source->UsesSharedPixels() ? source->pixels.Get() : nullptr;
    RHITexture*                 current = request.currentView ? request.currentView->GetTexture() : nullptr;
    asset::ImagePayloadCost     cost{};
    bool valid                 = m_pRenderDevice && m_pUploadQueue && m_pUploadQueue == m_pRenderDevice->GetUploadQueue()
                              && !m_pRenderDevice->AreSubmissionsBlocked() && current
                              && m_ownedTextures.find(current->GetStableId()) != m_ownedTextures.end() && image && image->payloadSource
                              && image->payloadSource->GetCost(cost) && cost.indexed && source->GetAtlasRegion() == asset::ImageRegion{}
                              && source->GetArrayLayers() == 1 && source->GetArrayLayer() == 0 && source->width && source->height
                              && source->width <= INT32_MAX && source->height <= INT32_MAX && source->width == image->width
                              && source->height == image->height
                              && image->mips.size() <= RHITexture::CalculateTextureMipLevels(source->width, source->height)
                              && request.currentFirstLevel < image->mips.size() && request.targetFirstLevel < image->mips.size()
                              && request.targetFirstLevel != request.currentFirstLevel;
    const uint32_t totalLevels = valid ? static_cast<uint32_t>(image->mips.size()) : 0;
    valid                      = valid && MatchesResidentMipChain(request, totalLevels);
    TextureFormat format{};
    if (!valid)
    {
        result.reason = "Invalid indexed image, resident mip chain or target level";
    }
    else
    {
        const DataFormat sourceFormat         = static_cast<DataFormat>(source->format);
        format.format                         = current->GetFormat();
        format.width                          = std::max(1u, source->width >> request.targetFirstLevel);
        format.height                         = std::max(1u, source->height >> request.targetFirstLevel);
        format.depth                          = 1;
        format.mipmaps                        = totalLevels - request.targetFirstLevel;
        const RHITextureCopyCapabilities caps = m_pRenderDevice->GetRHI().GetTextureCopyCapabilities(format.format);
        valid = caps.transferSrc && caps.transferDst && caps.linearFilter && IsSupportedMaterialTextureFormat(sourceFormat)
             && AreTextureColorViewFormatsCompatible(sourceFormat, static_cast<DataFormat>(image->format))
             && source->interpretation <= asset::TextureInterpretation::NormalXYPositiveZ
             && ((source->interpretation == asset::TextureInterpretation::NormalXYPositiveZ)
                 == (sourceFormat == DataFormat::eBC5UNORMBlock))
             && request.currentView->GetFormat() == format.format
             && (format.format == sourceFormat
                 || (sourceFormat == DataFormat::eR8G8B8A8UNORM && ChannelDivisor(format.format) != 1));
        if (!valid)
        {
            result.status = MaterialMipTransitionStatus::eUnsupportedStorage;
            result.reason = "Incompatible image storage, interpretation or copy capabilities";
        }
        valid = valid && ValidateTransitionLevels(request, format, result);
    }
    RHITexture*     newTexture = nullptr;
    RHITextureView* newView    = nullptr;
    if (valid)
    {
        newTexture = m_pRenderDevice->CreateTextureSampled(
            format, {.copyUsage = true, .memoryCategory = RHIGPUMemoryCategory::eMaterialTexture}, source->GetName());
        newView =
            CreateMaterialTextureView(*m_pRenderDevice, newTexture, format.format, format.mipmaps, 1, 0, source->GetName());
        valid =
            newView && newTexture->GetAllocationSize() != 0 && newTexture->GetAllocationSize() <= request.maxAllocationBytes;
        if (!valid)
        {
            result.status = MaterialMipTransitionStatus::eAllocationFailed;
            result.reason = "Failed to allocate the destination image within its reservation";
        }
    }
    uint64_t uploadedBytes = 0;
    if (valid && request.missingLevels)
    {
        const uint32_t                         missingCount = request.currentFirstLevel - request.targetFirstLevel;
        HeapVector<RHIBufferTextureCopyRegion> uploadRegions;
        HeapVector<uint8_t>                    packedPixels;
        PackAuthoredMipUpload(request.missingLevels->mips, 0u, missingCount, format.width, format.height, 1u, format.format,
                              uploadRegions, packedPixels);
        uploadedBytes = packedPixels.size();
        valid = m_pUploadQueue->TryEnqueueStreamingTexture(newTexture, uploadRegions,
                                                           static_cast<uint32_t>(packedPixels.size()), packedPixels.data());

        if (!valid)
        {
            result.status = MaterialMipTransitionStatus::eUploadFailed;
            result.reason = "Streaming staging pool refused missing mip levels";
        }
    }
    if (valid)
    {
        valid = SubmitMipCopies(*m_pRenderDevice, request, newTexture, totalLevels, result.retirement);
        if (!valid)
        {
            result.status = MaterialMipTransitionStatus::eSubmissionFailed;
            result.reason = "Failed to submit material mip transition copy graph";
        }
    }
    if (valid)
    {
        OwnTexture(newTexture);
        result.status           = MaterialMipTransitionStatus::eSucceeded;
        result.view             = newView;
        result.copiedLevelCount = totalLevels - std::max(request.currentFirstLevel, request.targetFirstLevel);
        result.uploadedBytes    = uploadedBytes;
        result.allocationBytes  = newTexture->GetAllocationSize();
    }
    else if (newTexture)
    {
        m_pRenderDevice->DestroyTexture(newTexture);
    }
    return result;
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

            RHITexture* pTexture  = m_pRenderDevice->CreateTextureSampled(
                texFormat, {.copyUsage = true, .memoryCategory = RHIGPUMemoryCategory::eShadowLighting}, "env_skybox");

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
        texture                      = m_pRenderDevice->CreateTextureSampled(
            format, {.copyUsage = true, .memoryCategory = RHIGPUMemoryCategory::eShadowLighting}, name);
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
