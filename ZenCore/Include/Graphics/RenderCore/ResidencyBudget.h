#pragma once

#include "ZenFoundation/Templates/HashMap.h"
#include "ZenFoundation/Templates/HeapVector.h"
#include "ZenRHI/RHIGPUMemoryStats.h"
#include <array>
#include <cstdint>

namespace zen::rc
{
using ResidencyId                                = uint64_t;

inline constexpr ResidencyId kInvalidResidencyId = 0;

enum class ResidencyPool : uint8_t
{
    eTexture      = 0,
    eGeometry     = 1,
    eAcceleration = 2,
    eCount        = 3
};

inline constexpr uint32_t kResidencyPoolCount = static_cast<uint32_t>(ResidencyPool::eCount);

enum class ResidencyPriority : uint8_t
{
    eSpeculative = 0, // Prefetch or non-visible detail; cancellable and evictable.
    eVisible     = 1, // Actively visible detail; never evicted, can use protected headroom.
    ePinned      = 2  // Essential fallback; never evicted, can use protected headroom.
};

enum class ResidencyEntryState : uint8_t
{
    eReserved   = 0, // Pending unallocated reservation.
    eCancelling = 1, // Cancellation in flight; bytes remain charged until CompleteCancel.
    eResident   = 2, // Committed and published live resource.
    eRetiring   = 3  // Native retirement in flight; bytes remain charged until Reclaim.
};

enum class ResidencyRejectReason : uint8_t
{
    eNone                = 0,
    eInvalidRequest      = 1, // Zero bytes, invalid pool, or arithmetic/ID overflow.
    ePoolLimit           = 2, // Pool capacity limit would be exceeded.
    eGlobalCeiling       = 3, // Total engine ceiling would be exceeded.
    eDriverBudget        = 4, // Conservative device-local driver heap budget would be exceeded.
    eProtectedHeadroom   = 5, // Speculative request would intrude into protected visible headroom.
    eSpeculativeCooldown = 6  // Speculative work is cooling down after recent pressure.
};

enum class ResidencyCandidateAction : uint8_t
{
    eCancelPending = 0,
    eEvictResident = 1
};

enum class ResidencyCandidateReason : uint8_t
{
    ePoolPressure   = 0,
    eGlobalPressure = 1,
    eDriverPressure = 2,
    eVisibleRequest = 3
};

struct ResidencyPressureCause
{
    static constexpr uint32_t kNone          = 0u;
    static constexpr uint32_t kPoolCapacity  = 1u << 0;
    static constexpr uint32_t kGlobalCeiling = 1u << 1;
    static constexpr uint32_t kDriverBudget  = 1u << 2;
};

struct ResidencyBudgetConfig
{
    // Default pool limits: Texture 4 GiB, Geometry 2 GiB, Acceleration 1.5 GiB.
    // A value of 0 means an explicit zero-byte limit.
    std::array<uint64_t, kResidencyPoolCount> poolLimitBytes{4ull << 30, 2ull << 30, 1536ull << 20};
    uint64_t                                  totalCeilingBytes{12ull << 30};
    uint64_t                                  protectedVisibleHeadroomBytes{0};
    uint64_t                                  speculativeCooldownTicks{4};
    uint32_t                                  driverBudgetSafetyPercent{90};

    uint64_t GetPoolLimit(ResidencyPool pool) const
    {
        const uint32_t index = static_cast<uint32_t>(pool);
        return index < kResidencyPoolCount ? poolLimitBytes[index] : 0;
    }

    void SetPoolLimit(ResidencyPool pool, uint64_t bytes)
    {
        const uint32_t index = static_cast<uint32_t>(pool);
        if (index < kResidencyPoolCount)
        {
            poolLimitBytes[index] = bytes;
        }
    }
};

struct ResidencyReserveResult
{
    ResidencyId           id{kInvalidResidencyId};
    ResidencyRejectReason rejectReason{ResidencyRejectReason::eNone};

    bool Succeeded() const
    {
        return id != kInvalidResidencyId && rejectReason == ResidencyRejectReason::eNone;
    }
};

struct ResidencyCandidate
{
    ResidencyId              id{kInvalidResidencyId};
    uint64_t                 ownerKey{0};
    uint64_t                 bytes{0};
    ResidencyPool            pool{ResidencyPool::eTexture};
    ResidencyCandidateAction action{ResidencyCandidateAction::eCancelPending};
    ResidencyCandidateReason reason{ResidencyCandidateReason::ePoolPressure};
};

struct ResidencyPoolStats
{
    uint64_t limitBytes{0};
    uint64_t physicalBytes{0};
    uint64_t untrackedPersistentBytes{0};
    uint64_t nativeRetiringBytes{0};
    uint64_t trackedResidentBytes{0};
    uint64_t pendingBytes{0};
    uint64_t cancellingBytes{0};
    uint64_t retiringBytes{0};
    uint64_t occupiedBytes{0};
    uint64_t projectedBytes{0};
    uint64_t availableBytes{0};
    uint32_t residentCount{0};
    uint32_t pendingCount{0};
    uint32_t cancellingCount{0};
    uint32_t retiringCount{0};
    uint32_t pressureCause{ResidencyPressureCause::kNone};
    bool     speculativeInCooldown{false};
};

struct ResidencyBudgetCounters
{
    uint64_t reserveSucceededCount{0};
    uint64_t reserveRejectedCount{0};
    uint64_t reserveRejectedPoolLimitCount{0};
    uint64_t reserveRejectedGlobalCeilingCount{0};
    uint64_t reserveRejectedDriverBudgetCount{0};
    uint64_t reserveRejectedProtectedHeadroomCount{0};
    uint64_t reserveRejectedCooldownCount{0};
    uint64_t commitOversizeRejectedCount{0};
    uint64_t driverPressureTicks{0};
    uint64_t poolPressureTicks{0};
};

struct ResidencyBudgetStats : ResidencyBudgetCounters
{
    uint64_t                                            globalCeilingHeadroomBytes{0};
    uint64_t                                            globalCeilingDeficitBytes{0};
    uint64_t                                            driverBudgetDeficitBytes{0};
    uint64_t                                            effectiveGlobalHeadroomBytes{0};
    uint64_t                                            currentTick{0};
    uint64_t                                            totalCeilingBytes{0};
    uint64_t                                            physicalGlobalBytes{0};
    uint64_t                                            globalOccupiedBytes{0};
    uint64_t                                            globalPendingBytes{0};
    uint64_t                                            globalCancellingBytes{0};
    uint64_t                                            globalRetiringBytes{0};
    uint64_t                                            globalProjectedBytes{0};
    uint64_t                                            driverSafeHeadroomBytes{0};
    bool                                                driverBudgetAvailable{false};
    bool                                                driverPressure{false};
    uint32_t                                            globalPressureCause{ResidencyPressureCause::kNone};
    std::array<ResidencyPoolStats, kResidencyPoolCount> pools{};
};

// Single-render-thread residency budget policy for Texture, Geometry, and Acceleration streaming.
//
// Ownership and contract:
// - Pure policy and accounting owner; scheduling, I/O, and GPU allocation/destruction live outside.
// - No global state, locks, or threads. All calls must occur on the owning render thread.
// - Install physical snapshots on the render thread after reconciling native allocations
//   and retirements. A commit after a snapshot consumes room until the next sample.
//   External allocator changes require a fresh snapshot before another admission.
// - Lifecycle per non-reused 64-bit ResidencyId:
//     TryReserve -> [CancelReservation | BeginCancel -> CompleteCancel]
//     TryReserve -> CommitAllocation (<= reserved upper bound) -> Retire -> Reclaim
// - Oversize CommitAllocation is rejected safely; caller must free the native memory and cancel
//   the reservation. Replacements use separate IDs so overlap is charged accurately.
// - Planned retirements and in-flight cancellations are credited only toward eviction selection
//   (preventing cancellation cascades) and remain charged against admission until acknowledged.
class ResidencyBudget
{
public:
    explicit ResidencyBudget(const ResidencyBudgetConfig& config = {});
    ResidencyBudget(const ResidencyBudget&)            = delete;
    ResidencyBudget& operator=(const ResidencyBudget&) = delete;

    void                         SetConfig(const ResidencyBudgetConfig& config);
    const ResidencyBudgetConfig& GetConfig() const;

    // Advances the policy tick and installs a fresh synchronized memory telemetry snapshot.
    void BeginTick(uint64_t tickIndex, const RHIGPUMemoryStats& stats);

    // Updates telemetry at a decision boundary within the current tick without advancing tickIndex.
    void UpdateMemoryStats(const RHIGPUMemoryStats& stats);

    // Reserves an upper-bound byte budget before scheduling work.
    ResidencyReserveResult TryReserve(ResidencyPool     pool,
                                      uint64_t          bytes,
                                      ResidencyPriority priority,
                                      uint64_t          ownerKey      = 0,
                                      float             distanceScore = 0.0f);

    // Commits actual allocated bytes (must be > 0 and <= reserved upper bound).
    // Returns false without transitioning state if oversize or invalid/stale.
    bool CommitAllocation(ResidencyId id, uint64_t actualBytes);

    // Immediately cancels/fails an unallocated reservation that no longer consumes bytes.
    bool CancelReservation(ResidencyId id);

    // Marks an unallocated reservation as cancelling in flight; bytes stay charged until CompleteCancel.
    bool BeginCancel(ResidencyId id);

    // Acknowledges completion of an in-flight cancellation and releases its charged bytes.
    bool CompleteCancel(ResidencyId id);

    // Marks a resident resource as retiring; bytes stay charged until Reclaim.
    bool Retire(ResidencyId id);

    // Acknowledges final GPU retirement completion and releases the charged bytes.
    bool Reclaim(ResidencyId id);

    // Updates age/priority/distance metadata for an active (reserved or resident) entry.
    bool Touch(ResidencyId id, float distanceScore);
    bool SetPriority(ResidencyId id, ResidencyPriority priority);

    // Queries current entry state and owner retirement count.
    bool     TryGetEntryState(ResidencyId id, ResidencyEntryState& outState) const;
    uint32_t GetOwnerRetiringCount(uint64_t ownerKey) const;

    // Plan relief for this pool first. For a visible request also consider other
    // pools when needed to free global headroom. Zero means current pool pressure only.
    void SelectCandidates(ResidencyPool pool, uint64_t requiredBytes, HeapVector<ResidencyCandidate>& outCandidates) const;

    // Selects deterministic cancellation/eviction candidates across all pools to relieve
    // global ceiling or driver heap pressure. Never mutates entries.
    void SelectGlobalPressureCandidates(HeapVector<ResidencyCandidate>& outCandidates) const;

    ResidencyBudgetStats GetStats() const;

private:
    struct Entry
    {
        ResidencyId         id{kInvalidResidencyId};
        uint64_t            ownerKey{0};
        uint64_t            bytes{0};
        uint64_t            lastUsedTick{0};
        float               distanceScore{0.0f};
        ResidencyPool       pool{ResidencyPool::eTexture};
        ResidencyPriority   priority{ResidencyPriority::eSpeculative};
        ResidencyEntryState state{ResidencyEntryState::eReserved};
    };

    // Bytes already reflected in the most recent physical sample for each pool.
    std::array<uint64_t, kResidencyPoolCount> m_sampledTracked{};

    bool                      Remove(ResidencyId id, ResidencyEntryState expected);
    static bool               EarlierVictim(const Entry* a, const Entry* b);
    static ResidencyCandidate MakeCandidate(const Entry& entry, ResidencyCandidateReason reason);
    void                      SelectPressureRelief(ResidencyPool                   pool,
                                                   uint64_t                        poolNeed,
                                                   uint64_t                        globalNeed,
                                                   ResidencyCandidateReason        reason,
                                                   HeapVector<ResidencyCandidate>& out) const;

    static RHIGPUMemoryCategory ToMemoryCategory(ResidencyPool pool);
    static uint64_t             SaturatingAdd(uint64_t lhs, uint64_t rhs);
    static uint64_t             SaturatingSub(uint64_t lhs, uint64_t rhs);
    static uint64_t             ComputeSafeLimit(uint64_t budgetBytes, uint32_t safetyPercent);

    void RefreshCooldowns(const ResidencyBudgetStats& stats);
    void ArmPoolCooldown(ResidencyPool pool);
    void ArmGlobalCooldown();
    bool IsSpeculativeInCooldown(ResidencyPool pool) const;

    ResidencyBudgetConfig                               m_config{};
    RHIGPUMemoryStats                                   m_memoryStats{};
    uint64_t                                            m_currentTick{0};
    ResidencyId                                         m_nextId{1};
    HashMap<ResidencyId, Entry>                         m_entries;
    std::array<ResidencyPoolStats, kResidencyPoolCount> m_poolCounters{};
    std::array<uint64_t, kResidencyPoolCount>           m_poolCooldownUntilTick{};
    uint64_t                                            m_globalCooldownUntilTick{0};

    ResidencyBudgetCounters m_events{};
};
} // namespace zen::rc
