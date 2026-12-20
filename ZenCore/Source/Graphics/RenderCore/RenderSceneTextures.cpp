#include "Graphics/RenderCore/RenderScene.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "SceneGraph/Texture.h"
#include <algorithm>
#include <limits>

namespace zen::rc
{
namespace
{
constexpr uint32_t kMaxExactFloatTextureSlot = 1u << 24;

bool IsValidTextureSlot(uint32_t slot, uint32_t capacity)
{
    return slot < capacity && slot <= kMaxExactFloatTextureSlot
        && slot <= static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
}

bool SameImageView(const sg::Texture& source, const sg::Texture& first)
{
    return source.UsesSharedPixels() && source.pixels.Get() == first.pixels.Get() && source.format == first.format
        && source.interpretation == first.interpretation && source.GetAtlasRegion() == first.GetAtlasRegion()
        && source.GetArrayLayer() == first.GetArrayLayer();
}

bool IsValidSceneTextureView(const RHITextureView* view)
{
    return view != nullptr && view->GetTexture() != nullptr && view->GetTextureType() == RHITextureType::e2D
        && view->GetSubResourceRange().layerCount == 1u;
}
} // namespace

struct RenderScene::TextureVersionRecord
{
    RHITexture* texture{nullptr};
    // Borrowed from TextureManager; pinned for opted-in streamable images until Destroy.
    RHITextureView* fallback{nullptr};
    // Source components and logical membership are immutable for this loaded scene.
    // Null source marks an image with incompatible aliases or no indexed source.
    const sg::Texture*            source{nullptr};
    HeapVector<uint32_t>          aliases;
    HeapVector<RHIBindlessHandle> handles;

    void Unregister(DynamicRHI& rhi)
    {
        for (const RHIBindlessHandle& handle : handles)
        {
            // The last scene switch may already have reset the heap.
            rhi.UnregisterBindlessResource(handle);
        }
        handles.clear();
    }
};

struct RenderScene::TextureVersionTable
{
    HeapVector<uint32_t>                                            indices;
    HeapVector<SharedPtr<TextureVersionRecord, MultiThreadCounter>> records;
};

bool RenderScene::PublishTextureBindings(const HeapVector<RHITextureView*>& views, SceneTextureSlots slots)
{
    return !m_textureVersionTable && PublishTextureBindingsInternal(views, std::move(slots));
}

bool RenderScene::PublishTextureBindingsInternal(const HeapVector<RHITextureView*>& views, SceneTextureSlots slots)
{
    bool valid = m_pRenderDevice != nullptr && m_pScene != nullptr && !m_pRenderDevice->AreSubmissionsBlocked()
              && static_cast<bool>(slots) && views.size() == m_sceneTextures.size() && slots->size() == m_sceneTextures.size();

    if (valid)
    {
        for (RHITextureView* view : views)
        {
            valid = IsValidSceneTextureView(view);
            if (!valid)
            {
                break;
            }
        }
    }

    if (valid)
    {
        const uint32_t textureCapacity =
            m_pRenderDevice->GetGPUInfo().bindlessHeapCapacities.Get(RHIBindlessHeapType::eTexture2D);
        valid = slots->size() <= textureCapacity;
        if (valid && !slots->empty())
        {
            HeapVector<uint32_t> sortedSlots(*slots);
            std::sort(sortedSlots.begin(), sortedSlots.end());
            valid = IsValidTextureSlot(sortedSlots.back(), textureCapacity)
                 && std::adjacent_find(sortedSlots.begin(), sortedSlots.end()) == sortedSlots.end();
        }
    }

    if (valid)
    {
        valid = UploadMaterialBuffer("scene_materials", slots.Get(), true);
    }

    if (valid)
    {
        if (&views != &m_sceneTextures)
        {
            m_sceneTextures = views;
        }
        m_sceneTextureSlots = std::move(slots);
    }

    return valid;
}

bool RenderScene::ActivateTextureVersions()
{
    const HeapVector<sg::Texture*> sources = m_pScene ? m_pScene->GetComponents<sg::Texture>() : HeapVector<sg::Texture*>{};
    bool valid = m_pRenderDevice && m_pScene && !m_pRenderDevice->AreSubmissionsBlocked() && !m_sceneTextureSlots
              && !m_textureVersionTable && m_sceneTextures.size() == sources.size();

    if (valid)
    {
        const uint32_t textureCapacity =
            m_pRenderDevice->GetGPUInfo().bindlessHeapCapacities.Get(RHIBindlessHeapType::eTexture2D);
        valid = m_sceneTextures.size() <= textureCapacity
             && (m_sceneTextures.empty()
                 || IsValidTextureSlot(static_cast<uint32_t>(m_sceneTextures.size() - 1u), textureCapacity));
        for (RHITextureView* view : m_sceneTextures)
        {
            valid = valid && IsValidSceneTextureView(view);
            if (!valid)
            {
                break;
            }
        }
    }

    SharedPtr<TextureVersionTable, MultiThreadCounter> table;
    HeapVector<RHIBindlessHandle>                      createdHandles;
    if (valid)
    {
        table = MakeShared<TextureVersionTable, MultiThreadCounter>();
        table->indices.resize(m_sceneTextures.size());
        table->records.resize(m_sceneTextures.size());
        createdHandles.reserve(m_sceneTextures.size());

        HashMap<RHITexture*, SharedPtr<TextureVersionRecord, MultiThreadCounter>> recordsByTexture;
        for (uint32_t index = 0; valid && index < m_sceneTextures.size(); ++index)
        {
            RHITextureView* const   view   = m_sceneTextures[index];
            const RHIBindlessHandle handle = m_pRenderDevice->GetRHI().RegisterBindlessResource(view, index);
            if (handle.IsValid())
            {
                createdHandles.push_back(handle);
            }
            valid = handle.IsValid() && handle.heapType == RHIBindlessHeapType::eTexture2D && handle.slotIndex == index;
            if (valid)
            {
                table->indices[index]                                        = index;
                RHITexture* const                                    texture = view->GetTexture();
                const sg::Texture*                                   source  = sources[index];
                SharedPtr<TextureVersionRecord, MultiThreadCounter>& record  = recordsByTexture[texture];
                if (!record)
                {
                    record          = MakeShared<TextureVersionRecord, MultiThreadCounter>();
                    record->texture = texture;
                    record->source  = source && source->UsesSharedPixels() && source->pixels->payloadSource ? source : nullptr;
                }
                else if (record->source)
                {
                    const sg::Texture& first = *record->source;
                    if (view != m_sceneTextures[record->aliases.front()] || !source || !SameImageView(*source, first))
                    {
                        record->source = nullptr;
                    }
                }
                record->aliases.push_back(index);
                record->handles.push_back(handle);
                table->records[index] = record;
            }
        }
    }

    if (valid && m_streamIndexedTextures)
    {
        for (uint32_t representative : m_streamableTextureIndices)
        {
            if (representative >= table->records.size())
            {
                valid = false;
                break;
            }
            SharedPtr<TextureVersionRecord, MultiThreadCounter>& record = table->records[representative];
            if (!record || !record->source || record->fallback != nullptr)
            {
                valid = false;
                break;
            }
            record->fallback = m_sceneTextures[representative];
        }
    }

    if (valid)
    {
        m_textureSources      = sources;
        m_textureVersionTable = table;
        m_sceneTextureSlots   = SceneTextureSlots(table, &table->indices);
    }
    else if (m_pRenderDevice != nullptr)
    {
        for (const RHIBindlessHandle& handle : createdHandles)
        {
            m_pRenderDevice->GetRHI().UnregisterBindlessResource(handle);
        }
    }

    return valid;
}

const sg::Texture* RenderScene::TextureSource(uint32_t index) const
{
    const sg::Texture* result = nullptr;
    if (m_textureVersionTable)
    {
        result = index < m_textureSources.size() ? m_textureSources[index] : nullptr;
    }
    else
    {
        const HeapVector<sg::Texture*> sources = m_pScene->GetComponents<sg::Texture>();
        result                                 = index < sources.size() ? sources[index] : nullptr;
    }
    return result;
}

bool RenderScene::AppendModelTextures(sg::Scene& model)
{
    const sg::Scene::DefaultTextures fallback = m_pScene->GetDefaultTextures();
    const sg::Scene::DefaultTextures local    = model.GetDefaultTextures();
    const HeapVector<sg::Texture*>   authored = model.GetComponents<sg::Texture>();
    const uint32_t capacity = m_pRenderDevice->GetGPUInfo().bindlessHeapCapacities.Get(RHIBindlessHeapType::eTexture2D);
    bool valid = m_textureVersionTable && fallback.pBaseColor && local.pBaseColor && local.pBaseColor->index <= authored.size()
              && fallback.pBaseColor->index <= m_textureSources.size() && !m_pRenderDevice->AreSubmissionsBlocked();
    HeapVector<sg::Texture*> sources;
    if (valid)
    {
        // The assembly reader verifies common storage or identical bytes before
        // sharing a pixel owner. Only startup views are pinned for this scene.
        HashMap<const asset::ImagePixels*, HeapVector<uint32_t>> base;
        for (uint32_t i = 0; i < fallback.pBaseColor->index; ++i)
        {
            base[m_textureSources[i]->pixels.Get()].push_back(i);
        }
        HashMap<const sg::Texture*, bool> opacity;
        for (const sg::Material* material : model.GetComponents<sg::Material>())
        {
            if (material->alphaMode != sg::AlphaMode::Opaque)
            {
                opacity.try_emplace(material->m_pBaseColorTexture, true);
                opacity.try_emplace(material->features.diffuseTexture.texture, true);
            }
        }
        for (uint32_t i = 0; i < local.pBaseColor->index; ++i)
        {
            sg::Texture* source     = authored[i];
            const auto   candidates = base.find(source->pixels.Get());
            bool         shared     = false;
            if (candidates != base.end())
            {
                for (uint32_t index : candidates->second)
                {
                    if (SameImageView(*source, *m_textureSources[index])
                        && (!m_textureVersionTable->records[index]->fallback || !opacity.contains(source)))
                    {
                        source->index = index;
                        shared        = true;
                        break;
                    }
                }
            }
            if (!shared)
            {
                sources.push_back(source);
            }
        }
    }
    const size_t count = sources.size();
    valid              = valid && m_sceneTextures.size() + count <= capacity;
    if (valid && count)
    {
        // An image can back multiple layers and view formats. Keep one
        // lifetime record per physical image, including during unwind.
        HeapVector<RHITextureView*> views;
        m_textures.LoadModelTextures(model, sources, views);
        SharedPtr<TextureVersionTable, MultiThreadCounter> table =
            MakeShared<TextureVersionTable, MultiThreadCounter>(*m_textureVersionTable);
        HashMap<RHITexture*, SharedPtr<TextureVersionRecord, MultiThreadCounter>> records;
        valid = views.size() == count && !m_pRenderDevice->AreSubmissionsBlocked();
        for (RHITextureView* view : views)
        {
            if (!IsValidSceneTextureView(view))
            {
                valid = false;
                continue;
            }
            RHITexture*                                          texture = view->GetTexture();
            SharedPtr<TextureVersionRecord, MultiThreadCounter>& record  = records[texture];
            if (!record)
            {
                record          = MakeShared<TextureVersionRecord, MultiThreadCounter>();
                record->texture = texture;
            }
            if (valid)
            {
                const RHIBindlessHandle handle =
                    m_pRenderDevice->GetRHI().RegisterBindlessResource(view, kInvalidBindlessSlotIndex);
                if (handle.IsValid())
                {
                    record->handles.push_back(handle);
                }
                valid = handle.IsValid() && handle.heapType == RHIBindlessHeapType::eTexture2D
                     && IsValidTextureSlot(handle.slotIndex, capacity);
                table->indices.push_back(handle.slotIndex);
                table->records.push_back(record);
            }
        }
        if (valid)
        {
            for (uint32_t i = 0; i < count; ++i)
            {
                sources[i]->index = static_cast<uint32_t>(m_sceneTextures.size());
                m_textureSources.push_back(sources[i]);
                m_sceneTextures.push_back(views[i]);
            }
            m_textureVersionTable = table;
            m_sceneTextureSlots   = SceneTextureSlots(table, &table->indices);
        }
        else
        {
            for (const std::pair<RHITexture* const, SharedPtr<TextureVersionRecord, MultiThreadCounter>>& entry : records)
            {
                entry.second->Unregister(m_pRenderDevice->GetRHI());
                m_textures.ReleaseSceneTexture(entry.first);
            }
        }
    }
    if (valid)
    {
        local.pBaseColor->index         = fallback.pBaseColor->index;
        local.pNormal->index            = fallback.pNormal->index;
        local.pMetallicRoughness->index = fallback.pMetallicRoughness->index;
        local.pEmissive->index          = fallback.pEmissive->index;
        local.pOcclusion->index         = fallback.pOcclusion->index;
    }
    return valid;
}

void RenderScene::RemoveModelTextures(sg::Scene& model)
{
    const HeapVector<sg::Texture*> sources = model.GetComponents<sg::Texture>();
    uint32_t                       first   = UINT32_MAX;
    size_t                         count   = 0;
    for (const sg::Texture* source : sources)
    {
        if (source == model.GetDefaultTextures().pBaseColor)
        {
            break;
        }
        // Reused startup views are owned by a different source component.
        if (source->index < m_textureSources.size() && m_textureSources[source->index] == source)
        {
            first = std::min(first, source->index);
            ++count;
        }
    }
    if (count)
    {
        // Compact logical IDs only. Previously recorded frames hold their
        // immutable slot table and material buffer until the last use.
        const size_t                                       end   = first + count;
        SharedPtr<TextureVersionTable, MultiThreadCounter> table =
            MakeShared<TextureVersionTable, MultiThreadCounter>(*m_textureVersionTable);
        HashMap<RHITexture*, bool> retired;
        for (size_t i = first; i < end; ++i)
        {
            const SharedPtr<TextureVersionRecord, MultiThreadCounter>& record = table->records[i];
            if (retired.try_emplace(record->texture, true).second)
            {
                m_retiredTextureVersions.push_back(record);
            }
        }
        for (size_t i = first; i < m_sceneTextures.size(); ++i)
        {
            m_textureAlphaStatistics.erase(static_cast<uint32_t>(i));
            m_textureContentHashes.erase(static_cast<uint32_t>(i));
        }
        table->records.erase(table->records.begin() + first, table->records.begin() + end);
        table->indices.erase(table->indices.begin() + first, table->indices.begin() + end);
        m_sceneTextures.erase(m_sceneTextures.begin() + first, m_sceneTextures.begin() + end);
        m_textureSources.erase(m_textureSources.begin() + first, m_textureSources.begin() + end);
        for (size_t i = first; i < m_textureSources.size(); ++i)
        {
            m_textureSources[i]->index = static_cast<uint32_t>(i);
        }
        m_textureVersionTable = table;
        m_sceneTextureSlots   = SceneTextureSlots(table, &table->indices);
    }
}

bool RenderScene::StageTextureVersion(SceneMipChange& change, TextureVersionTable& table, HeapVector<RHITextureView*>& views)
{
    const SharedPtr<TextureVersionRecord, MultiThreadCounter>& oldRecord = m_textureVersionTable->records[change.logicalIndex];
    MaterialMipTransitionResult&                               result    = change.result;
    RHITextureView* const                                      newView   = result.view;
    SharedPtr<TextureVersionRecord, MultiThreadCounter> newRecord = MakeShared<TextureVersionRecord, MultiThreadCounter>();
    newRecord->texture                                            = newView->GetTexture();
    newRecord->fallback                                           = oldRecord->fallback;
    newRecord->source                                             = oldRecord->source;
    newRecord->aliases                                            = oldRecord->aliases;
    newRecord->handles.reserve(newRecord->aliases.size());

    bool valid = true;
    for (size_t i = 0; i < newRecord->aliases.size() && valid; ++i)
    {
        const RHIBindlessHandle handle = m_pRenderDevice->GetRHI().RegisterBindlessResource(newView, kInvalidBindlessSlotIndex);
        if (handle.IsValid())
        {
            newRecord->handles.push_back(handle);
        }
        if (!handle.IsValid() || handle.heapType != RHIBindlessHeapType::eTexture2D)
        {
            valid         = false;
            result.status = MaterialMipTransitionStatus::eAllocationFailed;
            result.reason = "Failed to allocate a fresh bindless slot for the transitioned texture";
            break;
        }
    }
    if (valid)
    {
        for (size_t i = 0; i < newRecord->aliases.size(); ++i)
        {
            const uint32_t alias = newRecord->aliases[i];
            table.indices[alias] = newRecord->handles[i].slotIndex;
            table.records[alias] = newRecord;
            views[alias]         = newView;
        }
    }
    else
    {
        newRecord->Unregister(m_pRenderDevice->GetRHI());
    }
    return valid;
}

MaterialMipTransitionResult RenderScene::TransitionTextureMips(
    uint32_t                                                logicalIndex,
    uint32_t                                                targetFirstLevel,
    SharedPtr<const asset::ImagePixels, MultiThreadCounter> missingLevels,
    uint64_t                                                maxAllocationBytes)
{
    SceneMipChange change{logicalIndex, targetFirstLevel, std::move(missingLevels), maxAllocationBytes, {}};
    TransitionTextureMips(VectorView<SceneMipChange>(&change, 1));
    return std::move(change.result);
}

void RenderScene::TransitionTextureMips(VectorView<SceneMipChange> changes)
{
    const bool     active = m_pRenderDevice && m_pScene && !m_pRenderDevice->AreSubmissionsBlocked() && m_textureVersionTable
                         && m_sceneTextureSlots;
    const uint64_t frame  = active ? m_pRenderDevice->GetFrameNumber() : 0;
    const bool     canPublish = active && (!m_hasTextureTransitionFrame || m_lastTextureTransitionFrame != frame);
    SharedPtr<TextureVersionTable, MultiThreadCounter> candidate;
    HeapVector<RHITextureView*>                        views;
    bool                                               staged = false;
    for (SceneMipChange& change : changes)
    {
        const uint32_t index = change.logicalIndex;
        if (!canPublish || m_pRenderDevice->AreSubmissionsBlocked() || index >= m_sceneTextures.size()
            || (candidate && candidate->records[index].Get() != m_textureVersionTable->records[index].Get()))
        {
            change.result        = {};
            change.result.reason = "Cannot publish this logical texture at the current frame boundary";
        }
        else
        {
            change.result = PrepareTextureChange(change);
            if (change.result.status == MaterialMipTransitionStatus::eSucceeded)
            {
                if (!candidate)
                {
                    candidate = MakeShared<TextureVersionTable, MultiThreadCounter>(*m_textureVersionTable);
                    views     = m_sceneTextures;
                }
                staged |= StageTextureVersion(change, *candidate, views);
            }
            if (change.result.status != MaterialMipTransitionStatus::eSucceeded)
            {
                DiscardTextureChange(change.result);
            }
        }
    }

    if (staged)
    {
        const bool published = PublishTextureBindingsInternal(views, SceneTextureSlots(candidate, &candidate->indices));
        for (SceneMipChange& change : changes)
        {
            if (change.result.status == MaterialMipTransitionStatus::eSucceeded)
            {
                if (published)
                {
                    m_retiredTextureVersions.push_back(m_textureVersionTable->records[change.logicalIndex]);
                }
                else
                {
                    candidate->records[change.logicalIndex]->Unregister(m_pRenderDevice->GetRHI());
                    change.result.status = MaterialMipTransitionStatus::eSubmissionFailed;
                    change.result.reason = "Failed to publish transitioned texture bindings";
                    DiscardTextureChange(change.result);
                }
            }
        }
        if (published)
        {
            m_textureVersionTable        = std::move(candidate);
            m_hasTextureTransitionFrame  = true;
            m_lastTextureTransitionFrame = frame;
        }
    }
}

MaterialMipTransitionResult RenderScene::PrepareTextureChange(SceneMipChange& change)
{
    MaterialMipTransitionResult                                    result{};
    const uint32_t                                                 logicalIndex     = change.logicalIndex;
    const uint32_t                                                 targetFirstLevel = change.targetFirstLevel;
    const SharedPtr<const asset::ImagePixels, MultiThreadCounter>& missingLevels    = change.missingLevels;
    const TextureVersionRecord* oldRecord          = m_textureVersionTable->records[logicalIndex].Get();
    const sg::Texture*          source             = oldRecord->source;
    RHITextureView*             currentView        = m_sceneTextures[logicalIndex];
    uint32_t                    currentFirstLevel  = 0;
    uint32_t                    fallbackFirstLevel = 0;
    bool valid = source && oldRecord->texture == currentView->GetTexture() && source->pixels->mips.size() <= 32u
              && oldRecord->texture->GetNumMipmaps() <= source->pixels->mips.size();
    if (valid)
    {
        currentFirstLevel = static_cast<uint32_t>(source->pixels->mips.size()) - oldRecord->texture->GetNumMipmaps();
    }
    else
    {
        result.reason = "Invalid resident image or incompatible aliases";
    }

    if (valid && m_streamIndexedTextures)
    {
        const uint32_t totalLevels = static_cast<uint32_t>(source->pixels->mips.size());
        valid                      = oldRecord->fallback != nullptr && oldRecord->fallback->GetTexture() != nullptr
                                  && oldRecord->fallback->GetTexture()->GetNumMipmaps() > 0u
                                  && oldRecord->fallback->GetTexture()->GetNumMipmaps() <= totalLevels;
        if (valid)
        {
            fallbackFirstLevel = totalLevels - oldRecord->fallback->GetTexture()->GetNumMipmaps();
            if (targetFirstLevel > fallbackFirstLevel)
            {
                valid         = false;
                result.status = MaterialMipTransitionStatus::eInvalidRequest;
                result.reason = "Target mip level is coarser than the pinned fallback image";
            }
        }
        else
        {
            result.status = MaterialMipTransitionStatus::eInvalidRequest;
            result.reason = "Texture is not opted into indexed streaming";
        }
    }

    if (valid)
    {
        if (oldRecord->fallback != nullptr && targetFirstLevel == fallbackFirstLevel)
        {
            if (currentFirstLevel < targetFirstLevel && !missingLevels)
            {
                result.status         = MaterialMipTransitionStatus::eSucceeded;
                result.view           = oldRecord->fallback;
                result.reusedFallback = true;
            }
            else
            {
                valid         = false;
                result.status = MaterialMipTransitionStatus::eInvalidRequest;
                result.reason = "Fallback restoration requires a finer resident image and no missing levels";
            }
        }
        else
        {
            MaterialMipTransitionRequest request{};
            request.source             = source;
            request.currentView        = currentView;
            request.currentFirstLevel  = currentFirstLevel;
            request.targetFirstLevel   = targetFirstLevel;
            request.missingLevels      = missingLevels;
            request.maxAllocationBytes = change.maxAllocationBytes;

            result                     = m_textures.TransitionMaterialTextureMips(request);
            valid                      = result.status == MaterialMipTransitionStatus::eSucceeded && result.view != nullptr
                                      && result.view->GetTexture() != nullptr && !m_pRenderDevice->AreSubmissionsBlocked();
            if (!valid && result.status == MaterialMipTransitionStatus::eSucceeded)
            {
                result.status = MaterialMipTransitionStatus::eSubmissionFailed;
                result.reason = "Device submissions became blocked after mip transition handoff";
            }
        }
    }

    return result;
}

void RenderScene::DiscardTextureChange(MaterialMipTransitionResult& result)
{
    if (result.view != nullptr)
    {
        if (!result.reusedFallback && result.view->GetTexture())
        {
            m_textures.ReleaseSceneTexture(result.view->GetTexture());
        }
        result.view             = nullptr;
        result.copiedLevelCount = 0u;
        result.uploadedBytes    = 0u;
        result.allocationBytes  = 0u;
        result.reusedFallback   = false;
        result.retirement       = {};
    }
}

void RenderScene::CollectTextureVersions()
{
    if (m_pRenderDevice != nullptr && !m_retiredTextureVersions.empty())
    {
        size_t writeIndex = 0u;
        for (size_t readIndex = 0u; readIndex < m_retiredTextureVersions.size(); ++readIndex)
        {
            SharedPtr<TextureVersionRecord, MultiThreadCounter>& record = m_retiredTextureVersions[readIndex];
            if (record && record.Unique())
            {
                record->Unregister(m_pRenderDevice->GetRHI());
                RHITexture* const fallbackTexture = record->fallback != nullptr ? record->fallback->GetTexture() : nullptr;
                if (record->texture != nullptr && record->texture != fallbackTexture)
                {
                    m_textures.ReleaseSceneTexture(record->texture);
                }
            }
            else if (record)
            {
                if (writeIndex != readIndex)
                {
                    m_retiredTextureVersions[writeIndex] = std::move(record);
                }
                ++writeIndex;
            }
        }
        m_retiredTextureVersions.resize(writeIndex);
    }
}

bool RenderScene::IsTextureVersionRetained(uint64_t stableId) const
{
    bool retained = false;
    for (const SharedPtr<TextureVersionRecord, MultiThreadCounter>& record : m_retiredTextureVersions)
    {
        if (record && record->texture != nullptr && record->texture->GetStableId() == stableId)
        {
            retained = true;
            break;
        }
    }
    return retained;
}

void RenderScene::ReleaseTextureVersions()
{
    if (m_pRenderDevice != nullptr)
    {
        if (m_textureVersionTable)
        {
            for (const SharedPtr<TextureVersionRecord, MultiThreadCounter>& record : m_textureVersionTable->records)
            {
                record->Unregister(m_pRenderDevice->GetRHI());
            }
        }
        for (const SharedPtr<TextureVersionRecord, MultiThreadCounter>& record : m_retiredTextureVersions)
        {
            record->Unregister(m_pRenderDevice->GetRHI());
        }
    }
    m_textureSources.clear();
    m_textureVersionTable.Reset();
    m_retiredTextureVersions.clear();
    m_hasTextureTransitionFrame  = false;
    m_lastTextureTransitionFrame = 0u;
}
} // namespace zen::rc
