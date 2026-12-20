#include "RuntimeMemoryProfile.h"
#include "Graphics/RenderCore/RenderScene.h"
#include "ZenRender/Features/GI/VoxelGIRenderer.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "ZenRender/Runtime/StagingUploadQueue.h"
#include "ZenRender/Scene/SceneRayQuery.h"
#include "ZenRHI/RHICommandList.h"
#include "ZenRHI/RHICommandListExecutor.h"
#include "ZenRHI/RHIGPUMemoryStats.h"
#include "ZenRHI/RHIResource.h"
#include <algorithm>
#include <iterator>

#if defined(_WIN32)
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#    include <psapi.h>
#endif

namespace zen::runtime
{
namespace
{
struct ProcessWorkingSetSample
{
    bool     available{false};
    uint64_t workingSetBytes{0};
};

ProcessWorkingSetSample QueryProcessWorkingSet()
{
    ProcessWorkingSetSample sample{};
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)) != 0)
    {
        sample.available       = true;
        sample.workingSetBytes = static_cast<uint64_t>(counters.WorkingSetSize);
    }
#endif
    return sample;
}

void WriteCategoryStats(std::ostream& output, const char* name, const RHIGPUMemoryStats::CategoryStats& stats)
{
    output << " cat_" << name << "_logical_bytes=" << stats.logicalBytes << " cat_" << name
           << "_device_local_bytes=" << stats.deviceLocalAllocationBytes << " cat_" << name
           << "_other_bytes=" << stats.otherAllocationBytes << " cat_" << name
           << "_retiring_device_local_bytes=" << stats.retiringDeviceLocalBytes << " cat_" << name
           << "_retiring_other_bytes=" << stats.retiringOtherBytes << " cat_" << name
           << "_alloc_count=" << stats.allocationCount << " cat_" << name << "_retiring_count=" << stats.retiringCount
           << " cat_" << name << "_logical_unavailable_count=" << stats.logicalUnavailableCount;
}
} // namespace

void WriteMemoryFrame(std::ostream&            output,
                      uint64_t                 frame,
                      uint64_t                 graphExecution,
                      rc::RenderDevice&        device,
                      const RHIGPUMemoryStats& memory,
                      const RHIThreadMetrics&  threadMetrics)
{
    constexpr const char* kCategoryNames[] = {
        "other",         "material",  "geometry", "acceleration", "gi_history", "reflection_history",
        "render_target", "transient", "upload",   "lighting",
    };
    static_assert(std::size(kCategoryNames) == RHIGPUMemoryStats::kCategoryCount);

    const ProcessWorkingSetSample   processMemory = QueryProcessWorkingSet();
    const rc::StagingPoolStatistics staging       = device.GetStagingPoolStatistics();
    const rc::StagingUploadQueue*   uploadQueue   = device.GetUploadQueue();
    const uint64_t                  pendingBytes  = uploadQueue != nullptr ? uploadQueue->GetPendingBytes() : 0;
    const uint64_t                  stagedBytes   = device.GetStagedUploadBytes();
    const uint64_t                  frameWaitNS   = device.GetFrameSubmissionWaitNS();
    const RHICompletionSet          completed     = device.GetCachedCompletedSerials();
    const RHICompletionSet          submitted     = device.GetRHI().GetCachedSubmittedSerials();
    const uint32_t heapCount = std::min<uint32_t>(memory.heapCount, static_cast<uint32_t>(memory.heaps.size()));

    // Delayed GPU timestamp records can arrive after a different scene frame.
    output << "memory_frame=" << frame << " rdg_execution=" << graphExecution
           << " gpu_mem_available=" << (memory.available ? 1u : 0u) << " gpu_committed_bytes=" << memory.committedBytes
           << " gpu_peak_committed_bytes=" << memory.peakCommittedBytes << " gpu_device_local_bytes=" << memory.deviceLocalBytes
           << " gpu_peak_device_local_bytes=" << memory.peakDeviceLocalBytes
           << " gpu_host_upload_bytes=" << memory.hostUploadAllocationBytes
           << " gpu_peak_host_upload_bytes=" << memory.peakHostUploadAllocationBytes
           << " gpu_budget_available=" << (memory.budgetAvailable ? 1u : 0u) << " gpu_heap_count=" << heapCount;

    for (uint32_t i = 0; i < heapCount; ++i)
    {
        const RHIGPUMemoryStats::Heap& heap = memory.heaps[i];
        output << " gpu_heap_" << i << "_usage_bytes=" << heap.usageBytes << " gpu_heap_" << i
               << "_size_bytes=" << heap.sizeBytes << " gpu_heap_" << i << "_budget_bytes=" << heap.budgetBytes << " gpu_heap_"
               << i << "_device_local=" << (heap.deviceLocal ? 1u : 0u);
    }

    output << " cpu_working_set_available=" << (processMemory.available ? 1u : 0u)
           << " cpu_working_set_bytes=" << processMemory.workingSetBytes;

    WriteCategoryStats(output, "total", memory.liveAllocations);
    for (uint32_t i = 0; i < RHIGPUMemoryStats::kCategoryCount; ++i)
    {
        WriteCategoryStats(output, kCategoryNames[i], memory.categories[i]);
    }

    output << " staging_capacity_bytes=" << staging.capacityBytes << " staging_occupied_bytes=" << staging.occupiedBytes
           << " staging_staged_bytes=" << stagedBytes << " staging_pending_bytes=" << pendingBytes
           << " staging_wait_ns=" << staging.waitCPUTimeNS << " frame_submission_wait_ns=" << frameWaitNS
           << " frame_completion_wait_ns=" << device.GetFrameCompletionWaitNS()
           << " rhi_pending_batches=" << threadMetrics.pendingBatches << " rhi_queue_wait_us=" << threadMetrics.queueWaitUs
           << " rhi_submit_groups_wait_ns=" << threadMetrics.submitGroupsWaitNS;

    for (size_t i = 0; i < RHICompletionSet::kQueueCount; ++i)
    {
        const RHICommandContextType queue     = static_cast<RHICommandContextType>(i);
        const char*                 queueName = RHIQueueName(queue);
        output << " queue_" << queueName << "_completed_serial=" << completed.Get(queue) << " queue_" << queueName
               << "_submitted_serial=" << submitted.Get(queue);
    }

    output << '\n';
}

void WriteGeometryStreamingJson(std::ostream& output, const rc::RenderScene* scene)
{
    const rc::GeometryStreamingStats* active = scene ? scene->GetGeometryStreamingStats() : nullptr;
    const rc::GeometryStreamingStats  stats  = active ? *active : rc::GeometryStreamingStats{};
    output << "{\"active\":" << (active ? "true" : "false")
           << ",\"placedTriangles\":" << (scene ? scene->GetVoxelTriangleCount() : 0)
           << ",\"streamCapacityBytes\":" << stats.streamCapacityBytes << ",\"residentBytes\":" << stats.residentBytes
           << ",\"retiringBytes\":" << stats.retiringBytes << ",\"triangleBytes\":" << stats.triangleBytes
           << ",\"readBytes\":" << stats.readBytes << ",\"uploadedBytes\":" << stats.uploadedBytes
           << ",\"tracked\":" << stats.tracked << ",\"residentPages\":" << stats.residentPages
           << ",\"missingVisible\":" << stats.missingVisible << ",\"readJobs\":" << stats.readJobs
           << ",\"promotions\":" << stats.promotions << ",\"demotions\":" << stats.demotions
           << ",\"cancellations\":" << stats.cancellations << ",\"failures\":" << stats.failures
           << ",\"deferrals\":" << stats.deferrals << "}";
}

void WriteTextureStreamingJson(std::ostream& output, const rc::RenderDevice& device, const rc::RenderScene* scene)
{
    const rc::TextureStreaming*     streaming = scene ? scene->GetTextureStreaming() : nullptr;
    const rc::TextureStreamingStats stats     = streaming ? streaming->GetStats() : rc::TextureStreamingStats{};
    const rc::StagingPoolStatistics staging   = device.GetUploadQueue()->GetStreamingStatistics();
    output << "{\"active\":" << (streaming ? "true" : "false") << ",\"pendingUploadBytes\":" << stats.pendingUploadBytes
           << ",\"retiringBytes\":" << stats.retiringBytes << ",\"reservedBytes\":" << stats.reservedBytes
           << ",\"timeToDetailFrames\":" << stats.timeToDetailFrames
           << ",\"longestDetailWaitFrames\":" << stats.longestDetailWaitFrames
           << ",\"missingVisibleImages\":" << stats.missingVisibleImages << ",\"trackedImages\":" << stats.trackedImages
           << ",\"requestedDetailImages\":" << stats.requestedDetailImages
           << ",\"residentDetailImages\":" << stats.residentDetailImages
           << ",\"missingDetailImages\":" << stats.missingDetailImages << ",\"pendingReadJobs\":" << stats.pendingReadJobs
           << ",\"peakPendingReadJobs\":" << stats.peakPendingReadJobs << ",\"pendingStoredBytes\":" << stats.pendingStoredBytes
           << ",\"pendingDecodeBudgetBytes\":" << stats.pendingDecodeBudgetBytes
           << ",\"cumulativeStoredBytesRead\":" << stats.cumulativeStoredBytesRead
           << ",\"cumulativeDecodedBytes\":" << stats.cumulativeDecodedBytes
           << ",\"cumulativeUploadedBytes\":" << stats.cumulativeUploadedBytes << ",\"promotions\":" << stats.promotions
           << ",\"demotions\":" << stats.demotions << ",\"pressureEvictions\":" << stats.pressureEvictions
           << ",\"cancellations\":" << stats.cancellations << ",\"staleCompletions\":" << stats.staleCompletions
           << ",\"failures\":" << stats.failures << ",\"deferrals\":" << stats.deferrals
           << ",\"pressureCause\":" << stats.pressureCause << ",\"physicalBytes\":" << stats.physicalBytes
           << ",\"poolLimitBytes\":" << stats.poolLimitBytes << ",\"availableBytes\":" << stats.availableBytes
           << ",\"stagingPeakBytes\":" << staging.peakOccupiedBytes
           << ",\"stagingLimitBytes\":" << device.GetUploadQueue()->GetStreamingPoolSize()
           << ",\"stagingWaits\":" << staging.waitCalls << ",\"stagingWaitTimeNS\":" << staging.waitCPUTimeNS << '}';
}

void WriteProfileMemorySummaryJson(std::ostream& output, const rc::RenderScene* scene, const rc::VoxelGIRenderer* gi)
{
    const RHIBuffer* vertexBuffer    = scene != nullptr ? scene->GetVertexBuffer() : nullptr;
    const RHIBuffer* indexBuffer     = scene != nullptr ? scene->GetIndexBuffer() : nullptr;
    const RHIBuffer* uvBuffer        = scene != nullptr ? scene->GetUVBuffer() : nullptr;
    const uint64_t   vertexCount     = scene != nullptr ? static_cast<uint64_t>(scene->GetVertices().size()) : 0u;
    const uint64_t   indexCount      = scene != nullptr ? static_cast<uint64_t>(scene->GetIndices().size()) : 0u;
    const uint64_t   renderableCount = scene != nullptr ? scene->GetInstanceCount() : 0u;
    const rc::SceneRayQuery::StructureMemoryBreakdown rayQuery =
        gi != nullptr ? gi->GetSceneRayQuery().GetStructureMemoryBreakdown() : rc::SceneRayQuery::StructureMemoryBreakdown{};

    output << ",\"sceneVertexCount\":" << vertexCount << ",\"sceneIndexCount\":" << indexCount
           << ",\"sceneRenderableCount\":" << renderableCount
           << ",\"vertexBufferAllocationBytes\":" << (vertexBuffer != nullptr ? vertexBuffer->GetAllocationSize() : 0u)
           << ",\"indexBufferAllocationBytes\":" << (indexBuffer != nullptr ? indexBuffer->GetAllocationSize() : 0u)
           << ",\"uvBufferAllocationBytes\":" << (uvBuffer != nullptr ? uvBuffer->GetAllocationSize() : 0u)
           << ",\"rayQueryBlasCount\":" << rayQuery.blasCount << ",\"rayQueryTlasCount\":" << rayQuery.tlasCount
           << ",\"rayQueryBlasAllocationBytes\":" << rayQuery.blasAllocationBytes
           << ",\"rayQueryTlasAllocationBytes\":" << rayQuery.tlasAllocationBytes
           << ",\"rayQueryBlasLogicalBytes\":" << rayQuery.blasLogicalBytes
           << ",\"rayQueryTlasLogicalBytes\":" << rayQuery.tlasLogicalBytes;
}
} // namespace zen::runtime
