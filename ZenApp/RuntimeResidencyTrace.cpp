#include "RuntimeResidencyTrace.h"
#include "AssetLib/AssetHash.h"
#include "Graphics/RenderCore/RenderScene.h"
#include "SceneGraph/Texture.h"
#include "ZenRHI/RHIFormat.h"
#include "ZenRHI/RHIResource.h"
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <string_view>

namespace zen::runtime
{
namespace
{
uint32_t GetSourceMipCount(const sg::Texture& resident)
{
    const HeapVector<HeapVector<uint8_t>>& mips  = resident.GetMipBytes();
    uint32_t                               count = static_cast<uint32_t>(mips.size());
    if (count == 0u && !resident.GetBytes().empty())
    {
        count = 1u;
    }
    return count;
}

VectorView<const uint8_t> GetSourceMipBytes(const sg::Texture& resident, uint32_t level)
{
    VectorView<const uint8_t>              bytes;
    const HeapVector<HeapVector<uint8_t>>& mips = resident.GetMipBytes();
    if (level < mips.size())
    {
        bytes = VectorView<const uint8_t>(mips[level].data(), mips[level].size());
    }
    else if (level == 0u && mips.empty())
    {
        bytes = resident.GetBytes();
    }
    return bytes;
}

uint64_t HashSourcePayload(const sg::Texture& resident, uint32_t mipCount, uint64_t& totalBytes)
{
    asset::AssetHash hash;
    const uint32_t   header[4] = {resident.width, resident.height, resident.GetArrayLayers(), mipCount};
    hash.Update(header, sizeof(header));
    totalBytes = 0;
    for (uint32_t level = 0u; level < mipCount; ++level)
    {
        const VectorView<const uint8_t> levelBytes = GetSourceMipBytes(resident, level);
        const uint64_t                  levelSize  = static_cast<uint64_t>(levelBytes.size());
        hash.Update(&levelSize, sizeof(levelSize));
        if (!levelBytes.empty())
        {
            hash.Update(levelBytes.data(), levelBytes.size());
        }
        totalBytes += levelSize;
    }
    return hash.Finish();
}

bool ArePayloadsByteEqual(const sg::Texture& left, const sg::Texture& right)
{
    const uint32_t leftMips  = GetSourceMipCount(left);
    const uint32_t rightMips = GetSourceMipCount(right);
    bool equal = left.width == right.width && left.height == right.height && left.GetArrayLayers() == right.GetArrayLayers()
              && leftMips == rightMips;
    for (uint32_t level = 0u; equal && level < leftMips; ++level)
    {
        const VectorView<const uint8_t> leftBytes  = GetSourceMipBytes(left, level);
        const VectorView<const uint8_t> rightBytes = GetSourceMipBytes(right, level);
        equal                                      = leftBytes.size() == rightBytes.size()
                                                  && (leftBytes.empty() || std::memcmp(leftBytes.data(), rightBytes.data(), leftBytes.size()) == 0);
    }
    return equal;
}

bool ResolveAndComparePayload(const sg::Texture& currentResident, const sg::Texture& representativeSource, std::string& error)
{
    bool                                                    equal = false;
    SharedPtr<const asset::ImagePixels, MultiThreadCounter> lease;
    const bool deferred = representativeSource.UsesSharedPixels() && representativeSource.pixels->payloadSource;
    const bool resolved = !deferred || asset::ResolveImagePixels(representativeSource.pixels, lease, &error);
    if (resolved)
    {
        const sg::Texture  representativeResident(representativeSource, lease);
        const sg::Texture& representative = deferred ? representativeResident : representativeSource;
        equal                             = ArePayloadsByteEqual(currentResident, representative);
    }
    else
    {
        error = "Cannot compare residency payload for '" + representativeSource.GetName() + "': " + error;
    }
    return equal;
}

void WriteJsonString(std::ostream& output, std::string_view text)
{
    constexpr char kHexDigits[] = "0123456789abcdef";
    output.put('"');
    for (char ch : text)
    {
        const uint8_t byte = static_cast<uint8_t>(ch);
        switch (byte)
        {
            case '"': output << "\\\""; break;
            case '\\': output << "\\\\"; break;
            case '\b': output << "\\b"; break;
            case '\f': output << "\\f"; break;
            case '\n': output << "\\n"; break;
            case '\r': output << "\\r"; break;
            case '\t': output << "\\t"; break;
            default:
                if (byte < 0x20u)
                {
                    output << "\\u00" << kHexDigits[(byte >> 4) & 0x0fu] << kHexDigits[byte & 0x0fu];
                }
                else
                {
                    output.put(ch);
                }
                break;
        }
    }
    output.put('"');
}

} // namespace

ResidencyTraceCollector::ResidencyTraceCollector(size_t expectedTextureCount)
{
    m_records.resize(expectedTextureCount);
}

uint32_t ResidencyTraceCollector::FindOrCreateContentGroup(uint64_t           hash,
                                                           const sg::Texture& source,
                                                           const sg::Texture& resident)
{
    HeapVector<uint32_t>& candidates = m_buckets[hash];
    uint32_t              groupId    = UINT32_MAX;
    for (uint32_t candidate : candidates)
    {
        if (ResolveAndComparePayload(resident, *m_groupRepresentatives[candidate], m_captureError))
        {
            groupId = candidate;
            break;
        }
        if (!m_captureError.empty())
        {
            break;
        }
    }
    if (groupId == UINT32_MAX && m_captureError.empty())
    {
        groupId = static_cast<uint32_t>(m_groupRepresentatives.size());
        m_groupRepresentatives.push_back(&source);
        candidates.push_back(groupId);
    }
    return groupId;
}

void ResidencyTraceCollector::Visit(const sg::Texture& source, const sg::Texture& resident)
{
    if (m_captureError.empty())
    {
        if (source.index >= m_records.size())
        {
            m_captureError = "Residency trace encountered out-of-range texture index " + std::to_string(source.index);
        }
        else if (m_records[source.index].captured)
        {
            m_captureError = "Residency trace encountered duplicate texture index " + std::to_string(source.index);
        }
        else
        {
            const bool     shared   = source.UsesSharedPixels();
            const bool     deferred = shared && source.pixels->payloadSource;
            TextureRecord& record   = m_records[source.index];
            OwnerSummary&  summary  = record.owner;
            const auto     owner    = shared ? m_owners.find(source.pixels.Get()) : m_owners.end();
            if (owner != m_owners.end())
            {
                summary = owner->second;
            }
            else
            {
                summary.ordinal         = m_nextOwner++;
                summary.mipCount        = GetSourceMipCount(resident);
                summary.hasAuthoredMips = !resident.GetMipBytes().empty();
                summary.contentHash     = HashSourcePayload(resident, summary.mipCount, summary.totalBytes);
                summary.contentGroup    = FindOrCreateContentGroup(summary.contentHash, source, resident);
                if (shared)
                {
                    m_owners.emplace(source.pixels.Get(), summary);
                }
            }

            record.captured          = true;
            record.index             = source.index;
            record.name              = source.GetName();
            record.sharedPixels      = shared;
            record.deferred          = deferred;
            record.samplerIndex      = source.samplerIndex;
            record.sourceWidth       = source.width;
            record.sourceHeight      = source.height;
            record.sourceArrayLayers = source.GetArrayLayers();
            record.arrayLayer        = source.GetArrayLayer();
            record.atlasRegion       = source.GetAtlasRegion();
            record.sourceFormat      = source.format;
            record.interpretation    = source.interpretation;
        }
    }
}

void ResidencyTraceCollector::ClearTransientReferences()
{
    m_owners.clear();
    m_buckets.clear();
    m_groupRepresentatives.clear();
}

bool ResidencyTraceCollector::WriteJsonl(const std::string& path, const rc::RenderScene& scene, std::string& error) const
{
    bool valid = m_captureError.empty();
    if (!valid)
    {
        error = m_captureError;
    }
    const HeapVector<RHITextureView*>& views = scene.GetSceneTextureViews();
    if (valid && views.size() != m_records.size())
    {
        error = "Residency trace source and GPU view counts do not match";
        valid = false;
    }
    for (size_t index = 0; valid && index < m_records.size(); ++index)
    {
        const TextureRecord&  record = m_records[index];
        const RHITextureView* view   = views[index];
        if (!record.captured || record.index != index || view == nullptr || view->GetTexture() == nullptr)
        {
            error = "Residency trace missing captured source or GPU view for texture index " + std::to_string(index);
            valid = false;
        }
    }
    if (valid)
    {
        std::ofstream output(std::filesystem::u8path(path), std::ios::out | std::ios::trunc | std::ios::binary);
        valid = output.is_open() && output.good();
        if (!valid)
        {
            error = "Cannot open residency trace output: " + path;
        }
        for (size_t index = 0; valid && index < m_records.size(); ++index)
        {
            const TextureRecord&              record  = m_records[index];
            const RHITextureView*             view    = views[index];
            const RHITexture*                 texture = view->GetTexture();
            const RHITextureSubresourceRange& range   = view->GetSubResourceRange();
            output << "{\"index\":" << record.index << ",\"name\":";
            WriteJsonString(output, record.name);
            output << ",\"sourceOwnerOrdinal\":" << record.owner.ordinal
                   << ",\"sharedPixels\":" << (record.sharedPixels ? "true" : "false")
                   << ",\"deferred\":" << (record.deferred ? "true" : "false") << ",\"samplerIndex\":" << record.samplerIndex
                   << ",\"sourceWidth\":" << record.sourceWidth << ",\"sourceHeight\":" << record.sourceHeight
                   << ",\"sourceArrayLayers\":" << record.sourceArrayLayers << ",\"sourceMipCount\":" << record.owner.mipCount
                   << ",\"hasAuthoredMips\":" << (record.owner.hasAuthoredMips ? "true" : "false")
                   << ",\"arrayLayer\":" << record.arrayLayer << ",\"atlas\":{\"x\":" << record.atlasRegion.x
                   << ",\"y\":" << record.atlasRegion.y << ",\"width\":" << record.atlasRegion.width
                   << ",\"height\":" << record.atlasRegion.height << "},\"sourceFormat\":";
            output << static_cast<uint32_t>(record.sourceFormat);
            output << ",\"interpretation\":";
            output << static_cast<uint32_t>(record.interpretation);
            output << ",\"sourceBytes\":" << record.owner.totalBytes << ",\"contentHash\":";
            WriteJsonString(output, asset::DigestText(record.owner.contentHash));
            output << ",\"contentGroup\":" << record.owner.contentGroup << ",\"gpuTextureId\":" << texture->GetStableId()
                   << ",\"gpuViewId\":" << view->GetStableId() << ",\"gpuAllocationBytes\":" << texture->GetAllocationSize()
                   << ",\"gpuFormat\":";
            output << static_cast<uint32_t>(texture->GetFormat());
            output << ",\"gpuWidth\":" << texture->GetWidth() << ",\"gpuHeight\":" << texture->GetHeight()
                   << ",\"gpuDepth\":" << texture->GetDepth() << ",\"gpuArrayLayers\":" << texture->GetArrayLayers()
                   << ",\"gpuMipLevels\":" << texture->GetNumMipmaps() << ",\"gpuViewFormat\":";
            output << static_cast<uint32_t>(view->GetFormat());
            output << ",\"gpuViewBaseArrayLayer\":" << range.baseArrayLayer << ",\"gpuViewLayerCount\":" << range.layerCount
                   << ",\"gpuViewBaseMipLevel\":" << range.baseMipLevel << ",\"gpuViewLevelCount\":" << range.levelCount
                   << "}\n";
            valid = output.good();
        }
        output.flush();
        output.close();
        valid = valid && output.good();
        if (!valid && error.empty())
        {
            error = "Cannot write residency trace output: " + path;
        }
    }
    return valid;
}
} // namespace zen::runtime
