#include "Graphics/RenderCore/TextureStreaming.h"
#include "Graphics/RenderCore/RenderScene.h"
#include "SceneGraph/Scene.h"
#include "SceneGraph/Texture.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "ZenRHI/RHIFormat.h"
#include <algorithm>
#include <chrono>
#include <cmath>

namespace zen::rc
{
namespace
{
asset::ImageReadResult ReadImageLevelsWorker(SharedPtr<const asset::ImagePayloadSource, MultiThreadCounter> payloadSource,
                                             uint32_t                                                       firstLevel,
                                             uint32_t                                                       levelCount,
                                             uint64_t                                                       maxBytes,
                                             SharedPtr<std::atomic<bool>, MultiThreadCounter>               cancelFlag)
{
    asset::ImageReadResult result{};
    if (payloadSource)
    {
        const asset::ImageReadRequest request{firstLevel, levelCount, maxBytes, cancelFlag ? cancelFlag.Get() : nullptr};
        result = payloadSource->ReadLevels(request);
    }
    else
    {
        result.error = "Missing image payload source";
    }
    return result;
}

float SanitizeDistance(float distance)
{
    const bool valid = std::isfinite(distance) && distance >= 0.0f;
    return valid ? distance : std::numeric_limits<float>::max();
}
} // namespace

TextureStreaming::TextureStreaming(RenderDevice&    device,
                                   RenderScene&     scene,
                                   const sg::Scene& sourceScene,
                                   uint64_t         uploadBytesPerFrame) :
    m_uploadBytesPerFrame(uploadBytesPerFrame), m_device(device), m_scene(scene)
{
    const HeapVector<uint32_t>&        streamableIndices = m_scene.GetStreamableTextureIndices();
    const HeapVector<RHITextureView*>& sceneViews        = m_scene.GetSceneTextureViews();
    const HeapVector<sg::Texture*>     sourceTextures    = sourceScene.GetComponents<sg::Texture>();

    m_images.reserve(streamableIndices.size());
    m_statuses.reserve(streamableIndices.size());
    m_priorityOrder.reserve(streamableIndices.size());

    for (uint32_t logicalIndex : streamableIndices)
    {
        const bool               inBounds = logicalIndex < sceneViews.size() && logicalIndex < sourceTextures.size();
        RHITextureView* const    view     = inBounds ? sceneViews[logicalIndex] : nullptr;
        const sg::Texture* const source   = inBounds ? sourceTextures[logicalIndex] : nullptr;
        RHITexture* const        texture  = view != nullptr ? view->GetTexture() : nullptr;

        asset::ImagePayloadCost cost{};
        const bool valid = texture != nullptr && source != nullptr && source->UsesSharedPixels()
                        && static_cast<bool>(source->pixels->payloadSource) && source->pixels->payloadSource->GetCost(cost)
                        && cost.indexed && !source->pixels->mips.empty() && source->pixels->mips.size() <= kMaxMipLevels
                        && texture->GetNumMipmaps() > 0u && texture->GetNumMipmaps() <= source->pixels->mips.size();
        if (valid)
        {
            const uint32_t totalLevels        = static_cast<uint32_t>(source->pixels->mips.size());
            const uint32_t fallbackFirstLevel = totalLevels - texture->GetNumMipmaps();

            ImageEntry entry{};
            entry.descriptor  = source->pixels;
            entry.storedBytes = cost.storedBytes;
            m_images.push_back(std::move(entry));

            TextureStreamingImageStatus status{};
            status.logicalIndex        = logicalIndex;
            status.requestedFirstLevel = fallbackFirstLevel;
            status.residentFirstLevel  = fallbackFirstLevel;
            status.fallbackFirstLevel  = fallbackFirstLevel;
            m_statuses.push_back(status);
        }
    }

    if (m_images.size() != streamableIndices.size())
    {
        LOGW("Cannot initialize streaming for an invalid indexed scene");
        m_images.clear();
        m_statuses.clear();
        ++m_stats.failures;
    }
    if (!m_images.empty())
    {
        m_workers.Resize(std::min(kMaxJobs, static_cast<uint32_t>(m_images.size())));
    }
    m_budget.UpdateMemoryStats(m_device.GetGPUMemoryStats());
    RefreshStats();
}

TextureStreaming::~TextureStreaming()
{
    for (ReadJobSlot& slot : m_jobs)
    {
        if (slot.Active())
        {
            slot.cancelFlag->store(true, std::memory_order_relaxed);
        }
    }
    m_workers.Stop(true);
}

void TextureStreaming::SetPoolBytes(uint64_t poolBytes)
{
    ResidencyBudgetConfig config = m_budget.GetConfig();
    config.SetPoolLimit(ResidencyPool::eTexture, poolBytes);
    m_budget.SetConfig(config);
    RefreshStats();
}

void TextureStreaming::Tick(const HeapVector<TextureMipDemand>& demands)
{
    const uint64_t frame   = m_device.GetFrameNumber();
    const bool     canTick = demands.size() == m_images.size() && !m_device.AreSubmissionsBlocked()
                          && (!m_hasTickedFrame || m_lastTickFrame != frame);
    if (canTick)
    {
        m_hasTickedFrame = true;
        m_lastTickFrame  = frame;

        ReclaimRetirements();
        m_budget.BeginTick(frame, m_device.GetGPUMemoryStats());

        UpdateDemands(demands);
        PollWorkers();
        if (!HandlePressure())
        {
            const bool transitioned = CommitReadyPromotions() || ProcessHysteresisDemotion();
            if (!m_device.AreSubmissionsBlocked())
            {
                SchedulePromotionReads(transitioned);
            }
        }
        RefreshStats();
        m_stats.timeToDetailFrames      = m_stats.missingVisibleImages ? m_stats.timeToDetailFrames + 1 : 0;
        m_stats.longestDetailWaitFrames = std::max(m_stats.longestDetailWaitFrames, m_stats.timeToDetailFrames);
    }
}

void TextureStreaming::ReclaimRetirements()
{
    m_scene.CollectTextureVersions();

    size_t writeIndex = 0u;
    for (size_t readIndex = 0u; readIndex < m_retiring.size(); ++readIndex)
    {
        RetiringEntry& entry     = m_retiring[readIndex];
        bool           reclaimed = false;
        if (!m_scene.IsTextureVersionRetained(entry.stableId))
        {
            if (!entry.hasRetirement)
            {
                entry.retirement    = m_device.CaptureResourceRetirement();
                entry.hasRetirement = true;
            }
            if (m_device.IsResourceRetired(entry.retirement))
            {
                m_budget.Reclaim(entry.residencyId);
                reclaimed = true;
            }
        }
        if (!reclaimed)
        {
            if (writeIndex != readIndex)
            {
                m_retiring[writeIndex] = entry;
            }
            ++writeIndex;
        }
    }
    m_retiring.resize(writeIndex);
}

void TextureStreaming::UpdateDemands(const HeapVector<TextureMipDemand>& demands)
{
    for (uint32_t i = 0u; i < m_images.size(); ++i)
    {
        const TextureMipDemand&      demand = demands[i];
        ImageEntry&                  entry  = m_images[i];
        TextureStreamingImageStatus& status = m_statuses[i];

        status.requestedFirstLevel          = std::min(demand.firstLevel, status.fallbackFirstLevel);
        entry.visible                       = demand.visible;
        entry.distance                      = SanitizeDistance(demand.distance);

        if (status.requestedFirstLevel > status.residentFirstLevel)
        {
            entry.coarserTicks = std::min(kDemotionHysteresisTicks, entry.coarserTicks + 1u);
        }
        else
        {
            entry.coarserTicks = 0u;
        }

        if (entry.errorBackoffTicks > 0u)
        {
            --entry.errorBackoffTicks;
        }

        const ResidencyPriority priority = entry.visible ? ResidencyPriority::eVisible : ResidencyPriority::eSpeculative;
        if (entry.residencyId != kInvalidResidencyId)
        {
            m_budget.SetPriority(entry.residencyId, priority);
            m_budget.Touch(entry.residencyId, entry.distance);
        }
    }
}

void TextureStreaming::Fail(uint32_t imageIndex, const std::string& reason)
{
    ++m_stats.failures;
    m_images[imageIndex].errorBackoffTicks = kErrorBackoffTicks;
    LOGW("Streaming texture {} retained its previous level: {}", m_statuses[imageIndex].logicalIndex, reason);
}

void TextureStreaming::CancelRead(ReadJobSlot& slot)
{
    if (slot.Active() && !slot.cancelFlag->exchange(true))
    {
        ++m_images[slot.imageIndex].generation;
        ++m_stats.cancellations;
        if (slot.Ready())
        {
            ++m_stats.staleCompletions;
            m_budget.CancelReservation(slot.reservationId);
            slot = {};
        }
        else
        {
            m_budget.BeginCancel(slot.reservationId);
        }
    }
}

void TextureStreaming::PollWorkers()
{
    for (ReadJobSlot& slot : m_jobs)
    {
        if (!slot.Active())
        {
            continue;
        }
        const TextureStreamingImageStatus& status = m_statuses[slot.imageIndex];
        const ImageEntry&                  entry  = m_images[slot.imageIndex];
        // A finer request still needs this range. In particular a 4K RGBA top
        // level can occupy the whole staging pool and needs a separate read.
        if (status.requestedFirstLevel > slot.targetFirstLevel || status.residentFirstLevel != slot.readFromFirstLevel)
        {
            CancelRead(slot);
        }
        if (slot.future.valid() && slot.future.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            slot.result                        = slot.future.get();
            m_stats.cumulativeStoredBytesRead += slot.result.storedBytesRead;
            m_stats.cumulativeDecodedBytes    += slot.result.decodedBytes;
            if (slot.cancelFlag->load() || slot.generation != entry.generation)
            {
                ++m_stats.staleCompletions;
                m_budget.CompleteCancel(slot.reservationId);
                slot = {};
            }
            else if (!slot.Ready() || slot.result.storedBytesRead > entry.storedBytes
                     || slot.result.decodedBytes > kMaxReadCpuBytes)
            {
                Fail(slot.imageIndex, slot.result.error.empty() ? "Invalid payload size" : slot.result.error);
                m_budget.CancelReservation(slot.reservationId);
                slot = {};
            }
        }
    }
}

bool TextureStreaming::HandlePressure()
{
    const ResidencyBudgetStats before    = m_budget.GetStats();
    const bool                 pressured = (before.pools[0].pressureCause | before.globalPressureCause) != 0;
    if (pressured)
    {
        for (ReadJobSlot& slot : m_jobs)
        {
            CancelRead(slot);
        }
        // Never credit in-flight frees towards admission. Let cancellation and
        // retirement settle before requesting additional relief.
        const ResidencyBudgetStats after = m_budget.GetStats();
        if (m_retiring.empty() && after.pools[0].cancellingCount == 0
            && (after.pools[0].pressureCause | after.globalPressureCause) != 0)
        {
            const uint32_t victim = SelectVictim();
            if (victim != UINT32_MAX)
            {
                Publish(Publication{victim, m_statuses[victim].fallbackFirstLevel, kInvalidResidencyId, nullptr, true});
            }
        }
    }
    return pressured;
}

bool TextureStreaming::HigherPriority(uint32_t lhs, uint32_t rhs) const
{
    const ImageEntry& a = m_images[lhs];
    const ImageEntry& b = m_images[rhs];
    return a.visible != b.visible ? a.visible : a.distance != b.distance ? a.distance < b.distance : lhs < rhs;
}

void TextureStreaming::Publish(VectorView<const Publication> batch)
{
    std::array<SceneMipChange, kMaxJobs> changes{};
    std::array<uint64_t, kMaxJobs>       previous{};
    for (size_t i = 0; i < batch.size(); ++i)
    {
        const Publication& item   = batch[i];
        SceneMipChange&    change = changes[i];
        change.logicalIndex       = m_statuses[item.imageIndex].logicalIndex;
        previous[i]               = m_scene.GetSceneTextureViews()[change.logicalIndex]->GetTexture()->GetStableId();
        change.targetFirstLevel   = item.target;
        change.maxAllocationBytes =
            item.reservation != kInvalidResidencyId ? m_images[item.imageIndex].cachedAllocBytes[item.target] : 0;
        if (item.read)
        {
            change.missingLevels = item.read->result.pixels;
        }
    }
    m_scene.TransitionTextureMips(VectorView<SceneMipChange>(changes.data(), batch.size()));
    for (size_t i = 0; i < batch.size(); ++i)
    {
        FinishPublication(batch[i], previous[i], changes[i].result);
    }
    m_budget.UpdateMemoryStats(m_device.GetGPUMemoryStats());
}

void TextureStreaming::FinishPublication(const Publication&                 item,
                                         uint64_t                           oldStableId,
                                         const MaterialMipTransitionResult& result)
{
    const uint32_t               imageIndex  = item.imageIndex;
    const ResidencyId            reservation = item.reservation;
    ReadJobSlot* const           read        = item.read;
    ImageEntry&                  image       = m_images[imageIndex];
    TextureStreamingImageStatus& status      = m_statuses[imageIndex];
    const bool                   retry       = read && result.status == MaterialMipTransitionStatus::eUploadFailed;
    if (result.status == MaterialMipTransitionStatus::eSucceeded)
    {
        if (reservation != kInvalidResidencyId)
        {
            ZEN_VERIFY_MSG(m_budget.CommitAllocation(reservation, result.allocationBytes), "Missing texture reservation");
        }
        if (image.residencyId != kInvalidResidencyId)
        {
            ZEN_VERIFY_MSG(m_budget.Retire(image.residencyId), "Missing resident image");
            m_retiring.push_back({image.residencyId, oldStableId});
        }
        image.residencyId                = reservation;
        image.coarserTicks               = 0;
        status.residentFirstLevel        = item.target;
        m_stats.cumulativeUploadedBytes += result.uploadedBytes;
        m_stats.pressureEvictions       += item.pressure;
        m_stats.promotions              += read != nullptr;
        m_stats.demotions               += read == nullptr;
    }
    else if (retry)
    {
        ++m_stats.deferrals;
    }
    else
    {
        Fail(imageIndex, result.reason);
        if (reservation != kInvalidResidencyId)
        {
            m_budget.CancelReservation(reservation);
        }
    }
    if (read && !retry)
    {
        *read = {};
    }
}

bool TextureStreaming::CommitReadyPromotions()
{
    const StagingUploadQueue&         queue     = *m_device.GetUploadQueue();
    const uint64_t                    occupied  = queue.GetStreamingStatistics().occupiedBytes;
    const uint64_t                    capacity  = queue.GetStreamingPoolSize();
    uint64_t                          remaining = std::min(m_uploadBytesPerFrame, capacity - std::min(capacity, occupied));
    std::array<Publication, kMaxJobs> batch{};
    size_t                            count = 0;
    bool                              found = false;
    // PollWorkers leaves only complete, current reads here. Preserve priority
    // when two images are ready but their combined upload exceeds this frame.
    for (ReadJobSlot& slot : m_jobs)
    {
        if (slot.Ready())
        {
            found          = true;
            batch[count++] = {slot.imageIndex, slot.targetFirstLevel, slot.reservationId, &slot};
        }
    }
    if (count)
    {
        std::sort(batch.begin(), batch.begin() + count,
                  [this](const Publication& a, const Publication& b) { return HigherPriority(a.imageIndex, b.imageIndex); });
        size_t accepted = 0;
        for (size_t i = 0; i < count; ++i)
        {
            const Publication& item  = batch[i];
            const uint64_t     bytes = UploadBytes(item.imageIndex, item.target, item.read->readFromFirstLevel);
            if (bytes > remaining)
            {
                m_stats.deferrals += count - i;
                break;
            }
            remaining -= bytes;
            ++accepted;
        }
        if (accepted)
        {
            Publish(VectorView<const Publication>(batch.data(), accepted));
        }
    }
    return found;
}

bool TextureStreaming::ProcessHysteresisDemotion()
{
    uint32_t victim = UINT32_MAX;
    for (uint32_t i = 0; i < m_images.size(); ++i)
    {
        if (m_images[i].coarserTicks >= kDemotionHysteresisTicks && !m_images[i].errorBackoffTicks && !HasJob(i)
            && (victim == UINT32_MAX || HigherPriority(victim, i)))
        {
            victim = i;
        }
    }
    if (victim != UINT32_MAX)
    {
        const TextureStreamingImageStatus& status = m_statuses[victim];
        const ImageEntry&                  entry  = m_images[victim];
        ResidencyReserveResult             reserve{};
        if (status.requestedFirstLevel < status.fallbackFirstLevel)
        {
            const uint64_t          bytes    = GetEstimatedAllocationBytes(victim, status.requestedFirstLevel);
            const ResidencyPriority priority = entry.visible ? ResidencyPriority::eVisible : ResidencyPriority::eSpeculative;
            reserve = m_budget.TryReserve(ResidencyPool::eTexture, bytes, priority, status.logicalIndex, entry.distance);
        }
        Publish(Publication{victim, reserve.Succeeded() ? status.requestedFirstLevel : status.fallbackFirstLevel, reserve.id});
    }
    return victim != UINT32_MAX;
}

bool TextureStreaming::HasJob(uint32_t imageIndex) const
{
    return std::any_of(m_jobs.begin(), m_jobs.end(),
                       [imageIndex](const ReadJobSlot& job) { return job.Active() && job.imageIndex == imageIndex; });
}

uint32_t TextureStreaming::SelectVictim(uint32_t requester, uint64_t required) const
{
    uint32_t victim = UINT32_MAX;
    for (uint32_t i = 0; i < m_images.size(); ++i)
    {
        const ImageEntry& image = m_images[i];
        if (image.residencyId == kInvalidResidencyId || image.errorBackoffTicks || HasJob(i))
        {
            continue;
        }
        if (requester != UINT32_MAX)
        {
            const ImageEntry& request = m_images[requester];
            // Avoid swapping similarly distant objects on successive frames.
            if (!request.visible || (image.visible && request.distance >= image.distance * 0.8f))
            {
                continue;
            }
        }
        const uint64_t bytes  = image.cachedAllocBytes[m_statuses[i].residentFirstLevel];
        required             -= std::min(required, bytes);
        if (victim == UINT32_MAX || HigherPriority(victim, i))
        {
            victim = i;
        }
    }
    return required == 0 ? victim : UINT32_MAX;
}

bool TextureStreaming::TrySchedule(uint32_t imageIndex, ReadJobSlot& slot, bool canEvict)
{
    ImageEntry&                        image  = m_images[imageIndex];
    const TextureStreamingImageStatus& status = m_statuses[imageIndex];
    uint32_t target = ResolveUploadCappedTarget(imageIndex, status.requestedFirstLevel, status.residentFirstLevel);
    const ResidencyPriority priority = image.visible ? ResidencyPriority::eVisible : ResidencyPriority::eSpeculative;
    bool                    evicted  = false;
    // A partial promotion may fit where a full version does not. Always
    // include the old image in the charge until its GPU retirement completes.
    while (target < status.residentFirstLevel)
    {
        const uint64_t bytes = GetEstimatedAllocationBytes(imageIndex, target);
        if (!bytes)
        {
            Fail(imageIndex, "Cannot query the native image size");
            break;
        }
        const ResidencyBudgetStats budget    = m_budget.GetStats();
        const uint64_t             available = std::min(budget.pools[0].availableBytes, budget.effectiveGlobalHeadroomBytes);
        if (bytes <= available)
        {
            const ResidencyReserveResult reserve =
                m_budget.TryReserve(ResidencyPool::eTexture, bytes, priority, status.logicalIndex, image.distance);
            if (reserve.Succeeded())
            {
                slot.imageIndex         = imageIndex;
                slot.targetFirstLevel   = target;
                slot.readFromFirstLevel = status.residentFirstLevel;
                slot.generation         = ++image.generation;
                slot.reservationId      = reserve.id;
                slot.cancelFlag         = MakeShared<std::atomic<bool>, MultiThreadCounter>(false);
                slot.future             = m_workers.Push(&ReadImageLevelsWorker, image.descriptor->payloadSource, target,
                                                         status.residentFirstLevel - target, kMaxReadCpuBytes, slot.cancelFlag);
            }
            break;
        }
        if (canEvict && image.visible && m_retiring.empty() && budget.globalPendingBytes == 0
            && budget.globalCancellingBytes == 0)
        {
            const uint32_t victim = SelectVictim(imageIndex, bytes - available);
            if (victim != UINT32_MAX)
            {
                Publish(Publication{victim, m_statuses[victim].fallbackFirstLevel, kInvalidResidencyId, nullptr, true});
                evicted = true;
                break;
            }
        }
        ++target;
    }
    return evicted;
}

void TextureStreaming::SchedulePromotionReads(bool transitioned)
{
    uint64_t pendingBytes = 0;
    uint32_t freeCount    = 0;
    for (const ReadJobSlot& job : m_jobs)
    {
        if (job.Active())
        {
            pendingBytes += m_images[job.imageIndex].storedBytes;
        }
        else
        {
            ++freeCount;
        }
    }
    if (freeCount)
    {
        m_priorityOrder.clear();
        for (uint32_t i = 0; i < m_images.size(); ++i)
        {
            const TextureStreamingImageStatus& status = m_statuses[i];
            if (status.requestedFirstLevel < status.residentFirstLevel && !m_images[i].errorBackoffTicks && !HasJob(i))
            {
                m_priorityOrder.push_back(i);
            }
        }
        std::sort(m_priorityOrder.begin(), m_priorityOrder.end(),
                  [this](uint32_t a, uint32_t b) { return HigherPriority(a, b); });
        for (uint32_t index : m_priorityOrder)
        {
            const uint64_t bytes = m_images[index].storedBytes;
            if (bytes > kMaxPendingStoredBytes - pendingBytes)
            {
                ++m_stats.deferrals;
                continue;
            }
            ReadJobSlot& slot =
                *std::find_if(m_jobs.begin(), m_jobs.end(), [](const ReadJobSlot& job) { return !job.Active(); });
            if (TrySchedule(index, slot, !transitioned))
            {
                break;
            }
            if (slot.Active())
            {
                pendingBytes += bytes;
                if (--freeCount == 0)
                {
                    break;
                }
            }
            else
            {
                ++m_stats.deferrals;
            }
        }
    }
}

uint64_t TextureStreaming::UploadBytes(uint32_t imageIndex, uint32_t first, uint32_t end) const
{
    const asset::ImagePixels& descriptor = *m_images[imageIndex].descriptor;
    uint64_t                  size       = 0;
    const bool                valid =
        first < end && end <= kMaxMipLevels
        && GetTextureLogicalByteSize(static_cast<DataFormat>(descriptor.format), std::max(1u, descriptor.width >> first),
                                     std::max(1u, descriptor.height >> first), 1, 1, end - first, SampleCount::e1, size);
    return valid && size ? size : UINT64_MAX;
}

uint32_t TextureStreaming::ResolveUploadCappedTarget(uint32_t imageIndex,
                                                     uint32_t requestedFirstLevel,
                                                     uint32_t residentFirstLevel) const
{
    uint32_t                  resolved    = residentFirstLevel;
    const StagingUploadQueue* uploadQueue = m_device.GetUploadQueue();
    const uint64_t poolCapBytes = uploadQueue ? std::min(m_uploadBytesPerFrame, uploadQueue->GetStreamingPoolSize()) : 0u;
    for (uint32_t candidate = requestedFirstLevel; candidate < residentFirstLevel; ++candidate)
    {
        if (UploadBytes(imageIndex, candidate, residentFirstLevel) <= poolCapBytes)
        {
            resolved = candidate;
            break;
        }
    }
    return resolved;
}

uint64_t TextureStreaming::GetEstimatedAllocationBytes(uint32_t imageIndex, uint32_t targetFirstLevel)
{
    uint64_t    estimated = 0u;
    ImageEntry& entry     = m_images[imageIndex];
    if (targetFirstLevel < kMaxMipLevels)
    {
        estimated = entry.cachedAllocBytes[targetFirstLevel];
        if (estimated == 0u)
        {
            const TextureStreamingImageStatus& status  = m_statuses[imageIndex];
            RHITextureView* const              view    = m_scene.GetSceneTextureViews()[status.logicalIndex];
            RHITexture* const                  texture = view != nullptr ? view->GetTexture() : nullptr;
            if (texture != nullptr && entry.descriptor)
            {
                RHITextureCreateInfo info = texture->GetBaseInfo();
                info.width                = std::max(1u, entry.descriptor->width >> targetFirstLevel);
                info.height               = std::max(1u, entry.descriptor->height >> targetFirstLevel);
                info.mipmaps              = static_cast<uint32_t>(entry.descriptor->mips.size()) - targetFirstLevel;
                estimated                 = m_device.GetRHI().GetTextureAllocationSize(info);
                if (estimated > 0u)
                {
                    entry.cachedAllocBytes[targetFirstLevel] = estimated;
                }
            }
        }
    }
    return estimated;
}

void TextureStreaming::RefreshStats()
{
    m_stats.trackedImages         = static_cast<uint32_t>(m_images.size());
    m_stats.requestedDetailImages = 0u;
    m_stats.residentDetailImages  = 0u;
    m_stats.missingDetailImages   = 0u;

    m_stats.missingVisibleImages  = 0;
    for (size_t i = 0; i < m_statuses.size(); ++i)
    {
        const TextureStreamingImageStatus& status  = m_statuses[i];
        m_stats.requestedDetailImages             += status.requestedFirstLevel < status.fallbackFirstLevel;
        m_stats.residentDetailImages              += status.residentFirstLevel < status.fallbackFirstLevel;
        if (status.requestedFirstLevel < status.residentFirstLevel)
        {
            ++m_stats.missingDetailImages;
            m_stats.missingVisibleImages += m_images[i].visible;
        }
    }

    m_stats.pendingReadJobs    = 0;
    m_stats.pendingStoredBytes = 0;
    m_stats.pendingUploadBytes = 0;
    for (const ReadJobSlot& slot : m_jobs)
    {
        if (slot.Active())
        {
            ++m_stats.pendingReadJobs;
            m_stats.pendingStoredBytes += m_images[slot.imageIndex].storedBytes;
            m_stats.pendingUploadBytes += slot.result.decodedBytes;
        }
    }
    m_stats.pendingDecodeBudgetBytes       = kMaxReadCpuBytes * m_stats.pendingReadJobs;
    m_stats.peakPendingReadJobs            = std::max(m_stats.peakPendingReadJobs, m_stats.pendingReadJobs);

    const ResidencyBudgetStats budgetStats = m_budget.GetStats();
    const ResidencyPoolStats&  texPool     = budgetStats.pools[static_cast<uint32_t>(ResidencyPool::eTexture)];
    m_stats.retiringBytes                  = std::max(texPool.retiringBytes, texPool.nativeRetiringBytes);
    m_stats.reservedBytes                  = texPool.pendingBytes + texPool.cancellingBytes;
    m_stats.pressureCause                  = texPool.pressureCause | budgetStats.globalPressureCause;
    m_stats.physicalBytes                  = texPool.physicalBytes;
    m_stats.poolLimitBytes                 = texPool.limitBytes;
    m_stats.availableBytes                 = texPool.availableBytes;
}

} // namespace zen::rc
