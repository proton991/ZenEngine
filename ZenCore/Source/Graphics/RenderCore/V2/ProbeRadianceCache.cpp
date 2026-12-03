#include "Math/Math.h"
#include "Graphics/RenderCore/V2/Renderer/ProbeRadianceCache.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/Shared/ScreenProbeGI.h"
#include <cstring>

namespace zen::rc
{
namespace
{
constexpr uint32_t    kReadbackBytes = (ZEN_PROBE_CACHE_PREFETCH_COUNT_WORD + 1u) * sizeof(uint32_t);
constexpr const char* kBufferNames[] = {"ProbeCacheGrid",  "ProbeCacheSlots", "ProbeCacheWork",
                                        "ProbeCacheAtlas", "ScreenProbeHits", "ProbeCacheDispatch"};
} // namespace
ProbeRadianceCache::ProbeRadianceCache(RenderDevice* device) : m_device(device) {}
ProbeRadianceCache::~ProbeRadianceCache()
{
    Destroy();
}

void ProbeRadianceCache::ReleaseBuffers()
{
    for (RHIBuffer*& buffer : m_buffers)
    {
        m_device->DestroyBuffer(buffer);
        buffer = nullptr;
    }
    m_capacity = 0;
    m_frame    = 0;
}

void ProbeRadianceCache::Destroy()
{
    ReleaseBuffers();
    m_device->DestroyBuffer(m_readback);
    m_readback        = nullptr;
    m_budgetCountdown = 0;
    m_recorded        = false;
    m_readyCounts     = false;
    m_copiedCounts    = false;
}

uint64_t ProbeRadianceCache::GetRequiredBytes() const
{
    uint64_t total = 0;
    for (RHIBuffer* buffer : m_buffers)
    {
        if (buffer != nullptr)
        {
            total += buffer->GetRequiredSize();
        }
    }
    return total;
}

bool ProbeRadianceCache::Allocate(uint32_t capacity)
{
    const uint32_t sizes[] = {ZEN_PROBE_CACHE_GRID_CELLS * 4u,
                              capacity * 16u,
                              ZEN_PROBE_CACHE_WORK_WORDS(capacity) * 4u,
                              capacity * 256u * 8u,
                              ZEN_PROBE_CACHE_RAYS_PER_CHUNK * ZEN_SCREEN_PROBE_HIT_WORDS * 4u,
                              ZEN_PROBE_CACHE_DISPATCH_WORDS * 4u};
    static_assert(std::size(kBufferNames) == BufferCount && std::size(sizes) == BufferCount);
    bool ready = true;
    for (uint32_t index = 0; index < BufferCount && ready; ++index)
    {
        RHIBufferCreateInfo info{};
        info.tag          = kBufferNames[index];
        info.size         = sizes[index];
        info.allocateType = RHIBufferAllocateType::eGPU;
        info.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
        if (index == Work)
        {
            info.usageFlags.SetFlag(RHIBufferUsageFlagBits::eTransferSrcBuffer);
        }
        if (index == Dispatch)
        {
            info.usageFlags.SetFlag(RHIBufferUsageFlagBits::eIndirectBuffer);
            if (m_device->GetGPUInfo().rayTracing.indirect)
            {
                info.usageFlags.SetFlag(RHIBufferUsageFlagBits::eDeviceAddress);
            }
        }
        if (info.size <= m_device->GetGPUInfo().maxStorageBufferRange)
        {
            m_buffers[index] = m_device->CreateBuffer(info);
        }
        ready = m_buffers[index] != nullptr;
    }
    if (ready)
    {
        m_capacity = capacity;
        LOGI("Screen probe radiance cache: {} slots, {} bytes", m_capacity, GetRequiredBytes());
    }
    else
    {
        ReleaseBuffers();
    }
    return ready;
}

bool ProbeRadianceCache::Prepare(bool enabled, const Vec4& camera, float cellSize, uint64_t geometry, uint32_t mode)
{
    if (!enabled || !(cellSize > 0.0f))
    {
        if (m_capacity != 0 || m_budgetCountdown != 0)
        {
            Destroy();
        }
    }
    else
    {
        if (m_budgetCountdown == 0)
        {
            m_budgetCountdown   = 32;
            const bool pressure = m_device->GetGPUMemoryStats().IsUnderPressure();
            uint32_t   desired  = m_capacity == 0 ? ZEN_PROBE_CACHE_MAX_CAPACITY : m_capacity;
            if (pressure)
            {
                desired = m_capacity / 2u;
            }
            if (desired != m_capacity)
            {
                ReleaseBuffers();
                while (desired >= 4096u && !Allocate(desired))
                {
                    desired /= 2u;
                }
            }
        }
        --m_budgetCountdown;
        if (m_capacity != 0)
        {
            const bool reset      = m_frame == 0 || m_uniforms.previousCamera.w != cellSize || geometry != m_geometry;
            m_uniforms.cameraCell = Vec4(Vec3(camera), cellSize);
            m_uniforms.control    = glm::uvec4(m_frame + 1u, m_capacity, uint32_t(reset), mode);
            m_recordedGeometry    = geometry;
            m_recorded            = true;
        }
    }
    return m_recorded;
}

void ProbeRadianceCache::BindGrid(RDGPassDescBase& pass) const
{
    pass.BindValue("uProbeCacheData", m_uniforms);
    for (Buffer buffer : {Grid, Slots, Work})
    {
        pass.BindStorageBuffer(kBufferNames[buffer], m_buffers[buffer]);
    }
}

void ProbeRadianceCache::BindLookup(RDGPassDescBase& pass) const
{
    BindGrid(pass);
    pass.BindStorageBuffer(kBufferNames[Atlas], m_buffers[Atlas]);
}

void ProbeRadianceCache::BindUpdate(RDGPassDescBase& pass, uint32_t chunk, bool integrate) const
{
    if (integrate)
    {
        BindLookup(pass);
    }
    else
    {
        BindGrid(pass);
    }
    const glm::uvec4 offset(chunk * ZEN_PROBE_CACHE_RAYS_PER_CHUNK, 0, 0, 0);
    pass.BindValue("uProbeCacheChunk", offset);
    pass.BindStorageBuffer(kBufferNames[Hits], m_buffers[Hits]);
}

void ProbeRadianceCache::RecordSchedule(RDGComputePassDesc&& mark,
                                        uint32_t             probes,
                                        RDGComputePassDesc*  prefetch,
                                        bool                 lumenBudget)
{
    RenderGraph& graph = *m_device->GetCurrentFrameRDG();
    if (m_frame == 0)
    {
        RDGComputePassDesc initialize;
        initialize.SetShaderProgramName("ProbeCacheInitializeSP");
        initialize.SetPassTag("ProbeCacheInitialize");
        for (Buffer buffer : {Grid, Slots, Work, Atlas, Hits})
        {
            initialize.BindStorageBuffer(kBufferNames[buffer], m_buffers[buffer], RDGContentGuarantee::eFullWrite);
        }
        graph.AddComputePass(std::move(initialize)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(256, 1, 1);
        });
    }
    const uint32_t slots = m_capacity / 64u, cells = (ZEN_PROBE_CACHE_GRID_CELLS + 63u) / 64u;
    const uint32_t groups[] = {cells, (probes + 63u) / 64u, slots, cells, 1u, slots, 1u, slots};
    const char*    names[]  = {"Clear", "Mark", "Remap", "Requests", "Partition", "Allocate", "Budget", "Schedule"};
    for (uint32_t stage = 0; stage < std::size(groups); ++stage)
    {
        RDGComputePassDesc pass = stage == 1 ? std::move(mark) : RDGComputePassDesc{};
        const std::string  tag  = fmt::format("ProbeCache{}", names[stage]);
        pass.SetPassTag(NameID(tag));
        if (stage != 1)
        {
            // The budget and schedule stages have Lumen variants; the pass keeps its tag.
            const bool lumen = lumenBudget && stage >= 6;
            pass.SetShaderProgramName(NameID(std::string(lumen ? "Lumen" : "") + tag + "SP"));
        }
        BindGrid(pass);
        if (stage == 6)
        {
            pass.BindStorageBuffer(kBufferNames[Dispatch], m_buffers[Dispatch], RDGContentGuarantee::eFullWrite);
        }
        const uint32_t width = groups[stage];
        graph.AddComputePass(std::move(pass)).RecordPassCommands([width](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(width, 1, 1);
        });
    }
    if (prefetch != nullptr)
    {
        BindGrid(*prefetch);
        prefetch->BindStorageBuffer(kBufferNames[Dispatch], m_buffers[Dispatch], RDGContentGuarantee::eFullWrite);
        graph.AddComputePass(std::move(*prefetch)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(1, 1, 1);
        });
    }
    if (m_requestCounts)
    {
        if (m_readback == nullptr)
        {
            RHIBufferCreateInfo info{};
            info.size         = kReadbackBytes;
            info.tag          = "ProbeCacheCounts";
            info.allocateType = RHIBufferAllocateType::eCPURead;
            info.usageFlags.SetFlag(RHIBufferUsageFlagBits::eTransferDstBuffer);
            m_readback = m_device->CreateBuffer(info);
        }
        if (m_readback != nullptr)
        {
            graph.AddTransferPass("ReadProbeCacheCounts").CopyBuffer(m_buffers[Work], m_readback, {0, 0, kReadbackBytes});
            m_copiedCounts = true;
        }
    }
}

void ProbeRadianceCache::OnRenderGraphExecuted(RenderFrameResult result)
{
    m_readyCounts   = m_copiedCounts && result == RenderFrameResult::eSubmitted;
    m_requestCounts = false;
    m_copiedCounts  = false;
    if (m_recorded && result == RenderFrameResult::eSubmitted)
    {
        m_uniforms.previousCamera = m_uniforms.cameraCell;
        m_geometry                = m_recordedGeometry;
        ++m_frame;
    }
    else if (m_recorded)
    {
        m_frame = 0;
    }
    m_recorded = false;
}

glm::uvec4 ProbeRadianceCache::ReadCounts(uint32_t& prefetched) const
{
    prefetched = 0u;
    glm::uvec4 counts{};
    if (m_readyCounts && m_readback != nullptr)
    {
        m_device->WaitForIdle();
        const uint8_t* data = m_readback->Map();
        if (data != nullptr)
        {
            std::memcpy(&counts, data, sizeof(counts));
            std::memcpy(&prefetched, data + ZEN_PROBE_CACHE_PREFETCH_COUNT_WORD * sizeof(uint32_t), sizeof(prefetched));
            m_readback->Unmap();
        }
    }
    return counts;
}
} // namespace zen::rc
