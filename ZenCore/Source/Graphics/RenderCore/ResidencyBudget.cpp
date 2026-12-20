#include "Graphics/RenderCore/ResidencyBudget.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace zen::rc
{
ResidencyBudget::ResidencyBudget(const ResidencyBudgetConfig& config) : m_config(config) {}

void ResidencyBudget::SetConfig(const ResidencyBudgetConfig& config)
{
    m_config                            = config;
    const ResidencyBudgetStats snapshot = GetStats();
    RefreshCooldowns(snapshot);
}

const ResidencyBudgetConfig& ResidencyBudget::GetConfig() const
{
    return m_config;
}

void ResidencyBudget::BeginTick(uint64_t tickIndex, const RHIGPUMemoryStats& stats)
{
    m_currentTick = std::max(m_currentTick, tickIndex);
    UpdateMemoryStats(stats);
    const ResidencyBudgetStats snapshot = GetStats();
    if (snapshot.driverPressure)
    {
        ++m_events.driverPressureTicks;
    }

    bool anyPoolCapacityPressure = false;
    for (uint32_t i = 0; i < kResidencyPoolCount; ++i)
    {
        if ((snapshot.pools[i].pressureCause & ResidencyPressureCause::kPoolCapacity) != 0u)
        {
            anyPoolCapacityPressure = true;
        }
    }
    if (anyPoolCapacityPressure)
    {
        ++m_events.poolPressureTicks;
    }
}

void ResidencyBudget::UpdateMemoryStats(const RHIGPUMemoryStats& stats)
{
    m_memoryStats = stats;
    for (uint32_t i = 0; i < kResidencyPoolCount; ++i)
    {
        const ResidencyPoolStats& totals = m_poolCounters[i];
        m_sampledTracked[i]              = totals.trackedResidentBytes + totals.retiringBytes;
    }
    const ResidencyBudgetStats snapshot = GetStats();
    RefreshCooldowns(snapshot);
}

ResidencyReserveResult ResidencyBudget::TryReserve(ResidencyPool     pool,
                                                   uint64_t          bytes,
                                                   ResidencyPriority priority,
                                                   uint64_t          ownerKey,
                                                   float             distanceScore)
{
    ResidencyReserveResult result{};
    const uint32_t         poolIndex       = static_cast<uint32_t>(pool);

    const ResidencyBudgetStats snapshot    = GetStats();
    const bool                 speculative = priority == ResidencyPriority::eSpeculative;
    if (poolIndex >= kResidencyPoolCount || bytes == 0 || m_nextId == 0 || priority > ResidencyPriority::ePinned
        || !std::isfinite(distanceScore) || distanceScore < 0 || bytes > UINT64_MAX - snapshot.globalPendingBytes)
    {
        result.rejectReason = ResidencyRejectReason::eInvalidRequest;
    }
    else if (speculative && IsSpeculativeInCooldown(pool))
    {
        result.rejectReason = ResidencyRejectReason::eSpeculativeCooldown;
        ++m_events.reserveRejectedCooldownCount;
    }
    else if (bytes > snapshot.pools[poolIndex].availableBytes)
    {
        result.rejectReason = ResidencyRejectReason::ePoolLimit;
        ++m_events.reserveRejectedPoolLimitCount;
        ArmPoolCooldown(pool);
    }
    else if (snapshot.driverBudgetAvailable && bytes > snapshot.driverSafeHeadroomBytes)
    {
        result.rejectReason = ResidencyRejectReason::eDriverBudget;
        ++m_events.reserveRejectedDriverBudgetCount;
        ArmGlobalCooldown();
    }
    else if (bytes > snapshot.globalCeilingHeadroomBytes)
    {
        result.rejectReason = ResidencyRejectReason::eGlobalCeiling;
        ++m_events.reserveRejectedGlobalCeilingCount;
        ArmGlobalCooldown();
    }
    else if (speculative
             && bytes > SaturatingSub(snapshot.effectiveGlobalHeadroomBytes, m_config.protectedVisibleHeadroomBytes))
    {
        result.rejectReason = ResidencyRejectReason::eProtectedHeadroom;
        ++m_events.reserveRejectedProtectedHeadroomCount;
        ArmGlobalCooldown();
    }
    else
    {
        // Unsigned wrap permanently disables admission when IDs are exhausted.
        result.id = m_nextId++;
        Entry entry{};
        entry.id            = result.id;
        entry.ownerKey      = ownerKey;
        entry.bytes         = bytes;
        entry.lastUsedTick  = m_currentTick;
        entry.distanceScore = distanceScore;
        entry.pool          = pool;
        entry.priority      = priority;
        m_entries.emplace(result.id, entry);
        m_poolCounters[poolIndex].pendingBytes += bytes;
        ++m_poolCounters[poolIndex].pendingCount;
        ++m_events.reserveSucceededCount;
    }
    if (!result.Succeeded())
    {
        ++m_events.reserveRejectedCount;
    }
    return result;
}

bool ResidencyBudget::CommitAllocation(ResidencyId id, uint64_t actualBytes)
{
    const auto it        = m_entries.find(id);
    bool       committed = it != m_entries.end() && it->second.state == ResidencyEntryState::eReserved && actualBytes != 0;
    if (committed && actualBytes > it->second.bytes)
    {
        ++m_events.commitOversizeRejectedCount;
        committed = false;
    }
    if (committed)
    {
        Entry&              entry   = it->second;
        ResidencyPoolStats& counts  = m_poolCounters[static_cast<uint32_t>(entry.pool)];
        counts.pendingBytes        -= entry.bytes;
        --counts.pendingCount;
        counts.trackedResidentBytes += actualBytes;
        ++counts.residentCount;
        entry.bytes        = actualBytes;
        entry.lastUsedTick = m_currentTick;
        entry.state        = ResidencyEntryState::eResident;
    }
    return committed;
}

bool ResidencyBudget::Remove(ResidencyId id, ResidencyEntryState expected)
{
    const auto it      = m_entries.find(id);
    const bool removed = it != m_entries.end() && it->second.state == expected;
    if (removed)
    {
        const Entry&        entry  = it->second;
        ResidencyPoolStats& counts = m_poolCounters[static_cast<uint32_t>(entry.pool)];
        if (expected == ResidencyEntryState::eReserved)
        {
            counts.pendingBytes -= entry.bytes;
            --counts.pendingCount;
        }
        else if (expected == ResidencyEntryState::eCancelling)
        {
            counts.cancellingBytes -= entry.bytes;
            --counts.cancellingCount;
        }
        else
        {
            counts.retiringBytes -= entry.bytes;
            --counts.retiringCount;
        }
        m_entries.erase(it);
    }
    return removed;
}

bool ResidencyBudget::CancelReservation(ResidencyId id)
{
    return Remove(id, ResidencyEntryState::eReserved);
}

bool ResidencyBudget::BeginCancel(ResidencyId id)
{
    const auto it      = m_entries.find(id);
    const bool started = it != m_entries.end() && it->second.state == ResidencyEntryState::eReserved;
    if (started)
    {
        Entry&              entry   = it->second;
        ResidencyPoolStats& counts  = m_poolCounters[static_cast<uint32_t>(entry.pool)];
        counts.pendingBytes        -= entry.bytes;
        --counts.pendingCount;
        counts.cancellingBytes += entry.bytes;
        ++counts.cancellingCount;
        entry.state = ResidencyEntryState::eCancelling;
    }
    return started;
}

bool ResidencyBudget::CompleteCancel(ResidencyId id)
{
    return Remove(id, ResidencyEntryState::eCancelling);
}

bool ResidencyBudget::Retire(ResidencyId id)
{
    const auto it      = m_entries.find(id);
    const bool retired = it != m_entries.end() && it->second.state == ResidencyEntryState::eResident;
    if (retired)
    {
        Entry&              entry    = it->second;
        ResidencyPoolStats& counts   = m_poolCounters[static_cast<uint32_t>(entry.pool)];
        counts.trackedResidentBytes -= entry.bytes;
        --counts.residentCount;
        counts.retiringBytes += entry.bytes;
        ++counts.retiringCount;
        entry.state = ResidencyEntryState::eRetiring;
    }
    return retired;
}

bool ResidencyBudget::Reclaim(ResidencyId id)
{
    return Remove(id, ResidencyEntryState::eRetiring);
}

bool ResidencyBudget::Touch(ResidencyId id, float distanceScore)
{
    bool updated = false;
    auto it      = m_entries.find(id);
    if (it != m_entries.end() && std::isfinite(distanceScore) && distanceScore >= 0)
    {
        Entry& entry = it->second;
        if (entry.state == ResidencyEntryState::eReserved || entry.state == ResidencyEntryState::eResident)
        {
            entry.lastUsedTick  = m_currentTick;
            entry.distanceScore = distanceScore;
            updated             = true;
        }
    }

    return updated;
}

bool ResidencyBudget::SetPriority(ResidencyId id, ResidencyPriority priority)
{
    bool updated = false;
    auto it      = m_entries.find(id);
    if (it != m_entries.end() && priority <= ResidencyPriority::ePinned)
    {
        Entry& entry = it->second;
        if (entry.state == ResidencyEntryState::eReserved || entry.state == ResidencyEntryState::eResident)
        {
            entry.priority = priority;
            updated        = true;
        }
    }

    return updated;
}

bool ResidencyBudget::TryGetEntryState(ResidencyId id, ResidencyEntryState& outState) const
{
    bool found = false;
    auto it    = m_entries.find(id);
    if (it != m_entries.end())
    {
        outState = it->second.state;
        found    = true;
    }

    return found;
}

uint32_t ResidencyBudget::GetOwnerRetiringCount(uint64_t ownerKey) const
{
    uint32_t count = 0;
    for (const HashMap<ResidencyId, Entry>::value_type& item : m_entries)
    {
        count += item.second.ownerKey == ownerKey && item.second.state == ResidencyEntryState::eRetiring;
    }
    return count;
}

void ResidencyBudget::SelectCandidates(ResidencyPool                   pool,
                                       uint64_t                        requiredBytes,
                                       HeapVector<ResidencyCandidate>& outCandidates) const
{
    outCandidates.clear();
    const uint32_t             index    = static_cast<uint32_t>(pool);
    const ResidencyBudgetStats snapshot = GetStats();
    if (index < kResidencyPoolCount && requiredBytes <= m_config.totalCeilingBytes
        && requiredBytes <= snapshot.pools[index].limitBytes)
    {
        const ResidencyPoolStats& stats    = snapshot.pools[index];
        const uint64_t            over     = SaturatingSub(stats.projectedBytes, stats.limitBytes);
        const uint64_t            poolNeed = SaturatingAdd(over, SaturatingSub(requiredBytes, stats.availableBytes));
        const uint64_t planned = SaturatingAdd(std::max(stats.nativeRetiringBytes, stats.retiringBytes), stats.cancellingBytes);
        const uint64_t globalNeed =
            requiredBytes == 0 ? 0
                               : SaturatingAdd(std::max(snapshot.globalCeilingDeficitBytes, snapshot.driverBudgetDeficitBytes),
                                               SaturatingSub(requiredBytes, snapshot.effectiveGlobalHeadroomBytes));
        const uint64_t globalPlanned = SaturatingAdd(snapshot.globalCancellingBytes, snapshot.globalRetiringBytes);
        const ResidencyCandidateReason reason =
            requiredBytes == 0 ? ResidencyCandidateReason::ePoolPressure : ResidencyCandidateReason::eVisibleRequest;
        SelectPressureRelief(pool, SaturatingSub(poolNeed, planned), SaturatingSub(globalNeed, globalPlanned), reason,
                             outCandidates);
    }
}

void ResidencyBudget::SelectGlobalPressureCandidates(HeapVector<ResidencyCandidate>& outCandidates) const
{
    outCandidates.clear();
    const ResidencyBudgetStats     snapshot = GetStats();
    const uint64_t                 over     = std::max(snapshot.globalCeilingDeficitBytes, snapshot.driverBudgetDeficitBytes);
    const uint64_t                 planned  = SaturatingAdd(snapshot.globalRetiringBytes, snapshot.globalCancellingBytes);
    const ResidencyCandidateReason reason   = snapshot.driverBudgetDeficitBytes > snapshot.globalCeilingDeficitBytes
                                                ? ResidencyCandidateReason::eDriverPressure
                                                : ResidencyCandidateReason::eGlobalPressure;
    SelectPressureRelief(ResidencyPool::eCount, 0, SaturatingSub(over, planned), reason, outCandidates);
}

RHIGPUMemoryCategory ResidencyBudget::ToMemoryCategory(ResidencyPool pool)
{
    RHIGPUMemoryCategory category = RHIGPUMemoryCategory::eOther;
    switch (pool)
    {
        case ResidencyPool::eTexture: category = RHIGPUMemoryCategory::eMaterialTexture; break;
        case ResidencyPool::eGeometry: category = RHIGPUMemoryCategory::eGeometry; break;
        case ResidencyPool::eAcceleration: category = RHIGPUMemoryCategory::eAccelerationStructure; break;
        default: break;
    }
    return category;
}

uint64_t ResidencyBudget::SaturatingAdd(uint64_t lhs, uint64_t rhs)
{
    const uint64_t maxU64 = std::numeric_limits<uint64_t>::max();
    return rhs > (maxU64 - lhs) ? maxU64 : (lhs + rhs);
}

uint64_t ResidencyBudget::SaturatingSub(uint64_t lhs, uint64_t rhs)
{
    return lhs > rhs ? (lhs - rhs) : 0;
}

uint64_t ResidencyBudget::ComputeSafeLimit(uint64_t budgetBytes, uint32_t safetyPercent)
{
    const uint32_t clampedPercent = std::clamp(safetyPercent, 1u, 100u);
    const uint64_t wholePart      = (budgetBytes / 100u) * clampedPercent;
    const uint64_t remainderPart  = ((budgetBytes % 100u) * clampedPercent) / 100u;
    return SaturatingAdd(wholePart, remainderPart);
}

ResidencyBudgetStats ResidencyBudget::GetStats() const
{
    ResidencyBudgetStats snapshot{};
    static_cast<ResidencyBudgetCounters&>(snapshot) = m_events;
    snapshot.currentTick                            = m_currentTick;
    snapshot.totalCeilingBytes                      = m_config.totalCeilingBytes;
    uint64_t sumOccupiedPools                       = 0;
    uint64_t unsampled                              = 0;
    for (uint32_t i = 0; i < kResidencyPoolCount; ++i)
    {
        const ResidencyPool pool  = static_cast<ResidencyPool>(i);
        ResidencyPoolStats& stats = snapshot.pools[i];
        stats                     = m_poolCounters[i];
        const uint64_t tracked    = stats.trackedResidentBytes + stats.retiringBytes;
        if (m_memoryStats.available)
        {
            const RHIGPUMemoryStats::CategoryStats& cat = m_memoryStats.GetCategory(ToMemoryCategory(pool));
            stats.nativeRetiringBytes                   = cat.retiringDeviceLocalBytes;
            stats.physicalBytes                         = std::max(cat.deviceLocalAllocationBytes, stats.nativeRetiringBytes);
            // Sampling a new allocation folds it into the native totals exactly once.
            const uint64_t afterSample     = SaturatingSub(tracked, m_sampledTracked[i]);
            unsampled                      = SaturatingAdd(unsampled, afterSample);
            stats.untrackedPersistentBytes = SaturatingSub(
                stats.physicalBytes,
                SaturatingAdd(m_sampledTracked[i], SaturatingSub(stats.nativeRetiringBytes, stats.retiringBytes)));
            stats.occupiedBytes = std::max(tracked, SaturatingAdd(stats.physicalBytes, afterSample));
        }
        else
        {
            stats.occupiedBytes = tracked;
        }
        stats.limitBytes     = m_config.poolLimitBytes[i];
        stats.projectedBytes = SaturatingAdd(stats.occupiedBytes, SaturatingAdd(stats.pendingBytes, stats.cancellingBytes));
        stats.availableBytes = SaturatingSub(stats.limitBytes, stats.projectedBytes);
        stats.speculativeInCooldown = IsSpeculativeInCooldown(pool);
        if (stats.projectedBytes > stats.limitBytes)
        {
            stats.pressureCause |= ResidencyPressureCause::kPoolCapacity;
        }
        sumOccupiedPools               = SaturatingAdd(sumOccupiedPools, stats.occupiedBytes);
        snapshot.globalPendingBytes    = SaturatingAdd(snapshot.globalPendingBytes, stats.pendingBytes);
        snapshot.globalCancellingBytes = SaturatingAdd(snapshot.globalCancellingBytes, stats.cancellingBytes);
        snapshot.globalRetiringBytes =
            SaturatingAdd(snapshot.globalRetiringBytes, std::max(stats.nativeRetiringBytes, stats.retiringBytes));
    }
    snapshot.physicalGlobalBytes         = m_memoryStats.available ? m_memoryStats.deviceLocalBytes : 0;
    snapshot.globalOccupiedBytes         = std::max(SaturatingAdd(snapshot.physicalGlobalBytes, unsampled), sumOccupiedPools);
    const uint64_t pending               = SaturatingAdd(snapshot.globalPendingBytes, snapshot.globalCancellingBytes);
    snapshot.globalProjectedBytes        = SaturatingAdd(snapshot.globalOccupiedBytes, pending);
    const uint64_t globalInFlightPending = SaturatingAdd(pending, unsampled);
    snapshot.globalCeilingHeadroomBytes  = SaturatingSub(m_config.totalCeilingBytes, snapshot.globalProjectedBytes);
    snapshot.globalCeilingDeficitBytes   = SaturatingSub(snapshot.globalProjectedBytes, m_config.totalCeilingBytes);

    if (snapshot.globalCeilingDeficitBytes > 0)
    {
        snapshot.globalPressureCause |= ResidencyPressureCause::kGlobalCeiling;
    }

    // Evaluate driver device-local heap budgets conservatively: never sum separate heap headrooms
    // because the target heap for a future allocation is unknown.
    if (m_memoryStats.available && m_memoryStats.budgetAvailable)
    {
        const uint32_t heapCount = std::min(m_memoryStats.heapCount, static_cast<uint32_t>(m_memoryStats.heaps.size()));
        bool           hasDeviceLocalBudget = false;
        uint64_t       minHeapHeadroom      = std::numeric_limits<uint64_t>::max();
        uint64_t       maxHeapDeficit       = 0;

        for (uint32_t i = 0; i < heapCount; ++i)
        {
            const RHIGPUMemoryStats::Heap& heap = m_memoryStats.heaps[i];
            if (heap.deviceLocal && heap.budgetBytes > 0)
            {
                hasDeviceLocalBudget     = true;
                const uint64_t safeLimit = ComputeSafeLimit(heap.budgetBytes, m_config.driverBudgetSafetyPercent);
                if (heap.usageBytes >= safeLimit)
                {
                    snapshot.driverPressure = true;
                    minHeapHeadroom         = 0;
                    maxHeapDeficit          = std::max(maxHeapDeficit, heap.usageBytes - safeLimit);
                }
                else
                {
                    const uint64_t heapHeadroom = safeLimit - heap.usageBytes;
                    minHeapHeadroom             = std::min(minHeapHeadroom, heapHeadroom);
                }
            }
        }

        if (hasDeviceLocalBudget)
        {
            snapshot.driverBudgetAvailable    = true;
            snapshot.driverSafeHeadroomBytes  = SaturatingSub(minHeapHeadroom, globalInFlightPending);
            const uint64_t pendingOverflow    = SaturatingSub(globalInFlightPending, minHeapHeadroom);
            snapshot.driverBudgetDeficitBytes = SaturatingAdd(maxHeapDeficit, pendingOverflow);
            if (snapshot.driverBudgetDeficitBytes > 0)
            {
                snapshot.driverPressure = true;
            }
        }
    }

    if (snapshot.driverPressure)
    {
        snapshot.globalPressureCause |= ResidencyPressureCause::kDriverBudget;
    }

    snapshot.effectiveGlobalHeadroomBytes = snapshot.driverBudgetAvailable
                                              ? std::min(snapshot.globalCeilingHeadroomBytes, snapshot.driverSafeHeadroomBytes)
                                              : snapshot.globalCeilingHeadroomBytes;

    for (uint32_t i = 0; i < kResidencyPoolCount; ++i)
    {
        snapshot.pools[i].pressureCause |= snapshot.globalPressureCause;
    }

    return snapshot;
}

void ResidencyBudget::RefreshCooldowns(const ResidencyBudgetStats& snapshot)
{
    if (snapshot.globalPressureCause != ResidencyPressureCause::kNone)
    {
        ArmGlobalCooldown();
    }

    for (uint32_t i = 0; i < kResidencyPoolCount; ++i)
    {
        if ((snapshot.pools[i].pressureCause & ResidencyPressureCause::kPoolCapacity) != 0u)
        {
            ArmPoolCooldown(static_cast<ResidencyPool>(i));
        }
    }
}

void ResidencyBudget::ArmPoolCooldown(ResidencyPool pool)
{
    const uint32_t poolIndex = static_cast<uint32_t>(pool);
    if (poolIndex < kResidencyPoolCount && m_config.speculativeCooldownTicks > 0)
    {
        const uint64_t untilTick           = SaturatingAdd(m_currentTick, m_config.speculativeCooldownTicks);
        m_poolCooldownUntilTick[poolIndex] = std::max(m_poolCooldownUntilTick[poolIndex], untilTick);
    }
}

void ResidencyBudget::ArmGlobalCooldown()
{
    if (m_config.speculativeCooldownTicks > 0)
    {
        const uint64_t untilTick  = SaturatingAdd(m_currentTick, m_config.speculativeCooldownTicks);
        m_globalCooldownUntilTick = std::max(m_globalCooldownUntilTick, untilTick);
    }
}

bool ResidencyBudget::IsSpeculativeInCooldown(ResidencyPool pool) const
{
    const uint32_t poolIndex  = static_cast<uint32_t>(pool);
    bool           inCooldown = false;
    if (m_config.speculativeCooldownTicks > 0)
    {
        inCooldown = m_currentTick < m_globalCooldownUntilTick;
        if (!inCooldown && poolIndex < kResidencyPoolCount)
        {
            inCooldown = m_currentTick < m_poolCooldownUntilTick[poolIndex];
        }
    }
    return inCooldown;
}

bool ResidencyBudget::EarlierVictim(const Entry* a, const Entry* b)
{
    bool earlier = a->state == ResidencyEntryState::eReserved;
    if (a->state == b->state)
    {
        if (a->state == ResidencyEntryState::eResident && a->lastUsedTick != b->lastUsedTick)
        {
            earlier = a->lastUsedTick < b->lastUsedTick;
        }
        else if (a->distanceScore != b->distanceScore)
        {
            earlier = a->distanceScore > b->distanceScore;
        }
        else
        {
            earlier = a->state == ResidencyEntryState::eReserved ? a->id > b->id : a->id < b->id;
        }
    }
    return earlier;
}

ResidencyCandidate ResidencyBudget::MakeCandidate(const Entry& entry, ResidencyCandidateReason reason)
{
    const ResidencyCandidateAction action = entry.state == ResidencyEntryState::eReserved
                                              ? ResidencyCandidateAction::eCancelPending
                                              : ResidencyCandidateAction::eEvictResident;
    return {entry.id, entry.ownerKey, entry.bytes, entry.pool, action, reason};
}

void ResidencyBudget::SelectPressureRelief(ResidencyPool                   pool,
                                           uint64_t                        poolNeed,
                                           uint64_t                        globalNeed,
                                           ResidencyCandidateReason        reason,
                                           HeapVector<ResidencyCandidate>& out) const
{
    if (poolNeed != 0 || globalNeed != 0)
    {
        // Entries are stable throughout this read-only selection. A local release
        // also relieves global pressure, so spend its credit before considering other pools.
        HeapVector<const Entry*> eligible;
        for (const HashMap<ResidencyId, Entry>::value_type& item : m_entries)
        {
            const Entry& entry = item.second;
            if ((globalNeed != 0 || pool == entry.pool) && entry.priority == ResidencyPriority::eSpeculative
                && (entry.state == ResidencyEntryState::eReserved || entry.state == ResidencyEntryState::eResident))
            {
                eligible.push_back(&entry);
            }
        }
        std::sort(eligible.begin(), eligible.end(), EarlierVictim);
        size_t remaining = 0;
        for (const Entry* entry : eligible)
        {
            if (poolNeed > 0 && entry->pool == pool)
            {
                out.push_back(MakeCandidate(*entry, reason));
                poolNeed   = SaturatingSub(poolNeed, entry->bytes);
                globalNeed = SaturatingSub(globalNeed, entry->bytes);
            }
            else
            {
                eligible[remaining++] = entry;
            }
        }
        for (size_t i = 0; i < remaining && globalNeed > 0; ++i)
        {
            out.push_back(MakeCandidate(*eligible[i], reason));
            globalNeed = SaturatingSub(globalNeed, eligible[i]->bytes);
        }
        // Local victims were chosen first to avoid unnecessary cross-pool evictions.
        // Execute cancellation requests before releasing any published detail.
        if (remaining != 0 && reason == ResidencyCandidateReason::eVisibleRequest)
        {
            std::stable_partition(out.begin(), out.end(), [](const ResidencyCandidate& candidate) {
                return candidate.action == ResidencyCandidateAction::eCancelPending;
            });
        }
        // A request that cannot fit even after eviction must not displace useful work.
        if (reason == ResidencyCandidateReason::eVisibleRequest && (poolNeed != 0 || globalNeed != 0))
        {
            out.clear();
        }
    }
}
} // namespace zen::rc
