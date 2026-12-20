#pragma once

#include "AssetLib/ImageAsset.h"
#include "Graphics/RenderCore/ResidencyBudget.h"
#include "ZenFoundation/Templates/HeapVector.h"
#include "ZenFoundation/Templates/VectorView.h"
#include "ZenFoundation/Utils/SharedPtr.h"
#include "ZenFoundation/Utils/ThreadPool.h"
#include "ZenRender/RDG/ResourceRetirement.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <future>
#include <limits>

namespace zen::sg
{
class Scene;
} // namespace zen::sg

namespace zen::rc
{
class RenderDevice;
class RenderScene;
struct MaterialMipTransitionResult;

struct TextureMipDemand
{
    uint32_t firstLevel{UINT32_MAX}; // UINT32_MAX selects fallback; clamped to fallbackFirstLevel.
    bool     visible{false};
    float    distance{std::numeric_limits<float>::infinity()}; // Smaller = higher priority.
};

struct TextureStreamingImageStatus
{
    uint32_t logicalIndex{0};
    uint32_t requestedFirstLevel{0};
    uint32_t residentFirstLevel{0};
    uint32_t fallbackFirstLevel{0};
};

struct TextureStreamingStats
{
    uint64_t pendingUploadBytes{0};
    uint64_t retiringBytes{0};
    uint64_t reservedBytes{0};
    uint64_t timeToDetailFrames{0};
    uint64_t longestDetailWaitFrames{0};
    uint32_t missingVisibleImages{0};
    uint32_t trackedImages{0};
    uint32_t requestedDetailImages{0};
    uint32_t residentDetailImages{0};
    uint32_t missingDetailImages{0};
    uint32_t pendingReadJobs{0};
    uint32_t peakPendingReadJobs{0};
    uint64_t pendingStoredBytes{0};
    uint64_t pendingDecodeBudgetBytes{0};
    uint64_t cumulativeStoredBytesRead{0};
    uint64_t cumulativeDecodedBytes{0};
    uint64_t cumulativeUploadedBytes{0};
    uint64_t promotions{0};
    uint64_t demotions{0};
    uint64_t pressureEvictions{0};
    uint64_t cancellations{0};
    uint64_t staleCompletions{0};
    uint64_t failures{0};
    uint64_t deferrals{0};
    uint32_t pressureCause{ResidencyPressureCause::kNone};
    uint64_t physicalBytes{0};
    uint64_t poolLimitBytes{0};
    uint64_t availableBytes{0};
};

// Single-render-owner asynchronous texture streamer with explicit per-image demand.
// Must be constructed after RenderScene::ActivateTextureVersions() on a streaming load,
// and destroyed before the borrowed RenderDevice or RenderScene.
class TextureStreaming
{
public:
    static constexpr uint32_t kMaxJobs                 = 2u;
    static constexpr uint64_t kMaxReadCpuBytes         = 256ull << 20;
    static constexpr uint64_t kMaxPendingStoredBytes   = 256ull << 20;
    static constexpr uint32_t kDemotionHysteresisTicks = 30u;
    static constexpr uint32_t kErrorBackoffTicks       = 120u;
    static constexpr uint32_t kMaxMipLevels            = 32u;

    TextureStreaming(RenderDevice&    device,
                     RenderScene&     scene,
                     const sg::Scene& sourceScene,
                     uint64_t         uploadBytesPerFrame = UINT64_MAX);
    ~TextureStreaming();

    TextureStreaming(const TextureStreaming&)            = delete;
    TextureStreaming& operator=(const TextureStreaming&) = delete;

    void SetPoolBytes(uint64_t poolBytes);

    // Advances streaming at most once per RenderDevice frame number.
    // demands must match scene.GetStreamableTextureIndices() order and size.
    void Tick(const HeapVector<TextureMipDemand>& demands);

    const TextureStreamingStats& GetStats() const
    {
        return m_stats;
    }

    const HeapVector<TextureStreamingImageStatus>& GetImageStatuses() const
    {
        return m_statuses;
    }

private:
    struct ImageEntry
    {
        SharedPtr<const asset::ImagePixels, MultiThreadCounter> descriptor;
        uint64_t                                                storedBytes{0};
        uint64_t                                                generation{0};
        ResidencyId                                             residencyId{kInvalidResidencyId};
        uint32_t                                                coarserTicks{0};
        uint32_t                                                errorBackoffTicks{0};
        float                                                   distance{std::numeric_limits<float>::infinity()};
        bool                                                    visible{false};
        std::array<uint64_t, kMaxMipLevels>                     cachedAllocBytes{};
    };

    struct ReadJobSlot
    {
        uint32_t                                         imageIndex{UINT32_MAX};
        uint32_t                                         targetFirstLevel{0};
        uint32_t                                         readFromFirstLevel{0};
        uint64_t                                         generation{0};
        ResidencyId                                      reservationId{kInvalidResidencyId};
        SharedPtr<std::atomic<bool>, MultiThreadCounter> cancelFlag;
        std::future<asset::ImageReadResult>              future;
        asset::ImageReadResult                           result{};
        bool                                             Active() const
        {
            return reservationId != kInvalidResidencyId;
        }
        bool Ready() const
        {
            return static_cast<bool>(result.pixels);
        }
    };

    struct RetiringEntry
    {
        ResidencyId        residencyId{kInvalidResidencyId};
        uint64_t           stableId{0};
        bool               hasRetirement{false};
        ResourceRetirement retirement{};
    };

    void ReclaimRetirements();
    void UpdateDemands(const HeapVector<TextureMipDemand>& demands);
    void PollWorkers();
    void CancelRead(ReadJobSlot& slot);
    bool HandlePressure();
    bool CommitReadyPromotions();
    bool ProcessHysteresisDemotion();
    void SchedulePromotionReads(bool transitioned);
    bool TrySchedule(uint32_t imageIndex, ReadJobSlot& slot, bool canEvict);
    struct Publication
    {
        uint32_t     imageIndex;
        uint32_t     target;
        ResidencyId  reservation;
        ReadJobSlot* read{nullptr};
        bool         pressure{false};
    };

    void     Publish(VectorView<const Publication> batch);
    void     FinishPublication(const Publication& item, uint64_t oldStableId, const MaterialMipTransitionResult& result);
    uint64_t UploadBytes(uint32_t imageIndex, uint32_t first, uint32_t end) const;
    bool     HasJob(uint32_t imageIndex) const;
    bool     HigherPriority(uint32_t lhs, uint32_t rhs) const;
    uint32_t SelectVictim(uint32_t requester = UINT32_MAX, uint64_t required = 0) const;
    uint32_t ResolveUploadCappedTarget(uint32_t imageIndex, uint32_t requestedFirstLevel, uint32_t residentFirstLevel) const;
    uint64_t GetEstimatedAllocationBytes(uint32_t imageIndex, uint32_t targetFirstLevel);
    void     RefreshStats();
    void     Fail(uint32_t imageIndex, const std::string& reason);

    const uint64_t                          m_uploadBytesPerFrame;
    RenderDevice&                           m_device;
    RenderScene&                            m_scene;
    ResidencyBudget                         m_budget;
    ThreadPool<void, uint32_t>              m_workers;
    HeapVector<ImageEntry>                  m_images;
    HeapVector<TextureStreamingImageStatus> m_statuses;
    HeapVector<uint32_t>                    m_priorityOrder;
    HeapVector<RetiringEntry>               m_retiring;
    std::array<ReadJobSlot, kMaxJobs>       m_jobs{};
    TextureStreamingStats                   m_stats{};
    uint64_t                                m_lastTickFrame{0};
    bool                                    m_hasTickedFrame{false};
};
} // namespace zen::rc
