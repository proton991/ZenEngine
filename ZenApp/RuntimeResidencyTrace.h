#pragma once

#include "AssetLib/ImageAsset.h"
#include "ZenFoundation/Templates/HeapVector.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include "ZenFoundation/Templates/HashMap.h"

namespace zen
{
namespace sg
{
class Texture;
}

namespace rc
{
class RenderScene;
}

namespace runtime
{
// Opt-in texture residency and payload-sharing audit (--trace-residency).
// Captures source metadata and exact byte-equal content groups while decoded
// pixels are leased during PrepareScene, then clears transient source pointers
// before matching each texture index to its GPU view and writing JSONL once.
class ResidencyTraceCollector
{
public:
    explicit ResidencyTraceCollector(size_t expectedTextureCount);

    void Visit(const sg::Texture& source, const sg::Texture& resident);
    void ClearTransientReferences();
    bool WriteJsonl(const std::string& path, const rc::RenderScene& scene, std::string& error) const;

private:
    struct OwnerSummary
    {
        uint32_t ordinal{0};
        uint32_t mipCount{0};
        bool     hasAuthoredMips{false};
        uint64_t totalBytes{0};
        uint64_t contentHash{0};
        uint32_t contentGroup{0};
    };

    struct TextureRecord
    {
        OwnerSummary                 owner;
        bool                         captured{false};
        uint32_t                     index{0};
        std::string                  name;
        bool                         sharedPixels{false};
        bool                         deferred{false};
        int                          samplerIndex{-1};
        uint32_t                     sourceWidth{0};
        uint32_t                     sourceHeight{0};
        uint32_t                     sourceArrayLayers{1};
        uint32_t                     arrayLayer{0};
        asset::ImageRegion           atlasRegion;
        asset::Format                sourceFormat{asset::Format::UNDEFINED};
        asset::TextureInterpretation interpretation{asset::TextureInterpretation::Default};
    };

    uint32_t FindOrCreateContentGroup(uint64_t hash, const sg::Texture& source, const sg::Texture& resident);

    HeapVector<TextureRecord>                        m_records;
    uint32_t                                         m_nextOwner{0};
    std::string                                      m_captureError;
    HashMap<const asset::ImagePixels*, OwnerSummary> m_owners;
    HashMap<uint64_t, HeapVector<uint32_t>>          m_buckets;
    HeapVector<const sg::Texture*>                   m_groupRepresentatives;
};
} // namespace runtime
} // namespace zen
