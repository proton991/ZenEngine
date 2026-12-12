#include "Math/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/Renderer/GlossyReflections.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/Shared/ScreenProbeGI.h"

namespace zen::rc
{
GlossyReflections::GlossyReflections(RenderDevice* device) : m_device(device) {}
GlossyReflections::~GlossyReflections()
{
    Destroy();
}
void GlossyReflections::Destroy()
{
    for (uint32_t side = 0; side < 2; ++side)
    {
        m_device->DestroyBuffer(m_history[side]);
        m_history[side]             = nullptr;
        m_residualEnvironment[side] = false;
    }
    m_device->DestroyBuffer(m_indirectReset);
    m_indirectReset        = nullptr;
    m_extent               = glm::uvec2(0);
    m_stationaryFrames     = 0;
    m_nextStationaryFrames = 0;
    m_valid                = false;
    m_recorded             = false;
}
uint64_t GlossyReflections::GetHistoryBytes() const
{
    return uint64_t(m_extent.x) * m_extent.y * 80u * 2u;
}
bool GlossyReflections::Prepare(glm::uvec2 extent)
{
    constexpr uint32_t spacing = ZEN_GLOSSY_RECEIVER_SPACING;
    const glm::uvec2   grid    = (extent + glm::uvec2(spacing - 1u)) / spacing;
    bool               ready   = true;
    if (m_extent != grid)
    {
        Destroy();
        const uint64_t bytes = uint64_t(grid.x) * grid.y * 80u;
        ready                = bytes != 0 && bytes <= m_device->GetGPUInfo().maxStorageBufferRange;
        for (uint32_t side = 0; side < 2 && ready; ++side)
        {
            m_history[side] = m_device->CreateStorageBuffer(uint32_t(bytes), nullptr, "GlossyHistory");
            ready           = m_history[side] != nullptr;
        }
        if (ready)
        {
            const glm::uvec4    initialArgs(0u, 1u, 1u, 0u);
            RHIBufferCreateInfo resetInfo{};
            resetInfo.size         = sizeof(glm::uvec4);
            resetInfo.tag          = "GlossyIndirectReset";
            resetInfo.allocateType = RHIBufferAllocateType::eGPU;
            resetInfo.usageFlags.SetFlags(RHIBufferUsageFlagBits::eTransferSrcBuffer,
                                          RHIBufferUsageFlagBits::eTransferDstBuffer);
            m_indirectReset = m_device->CreateBuffer(resetInfo);
            ready =
                m_indirectReset != nullptr
                && m_device->UpdateBuffer(m_indirectReset, sizeof(initialArgs), reinterpret_cast<const uint8_t*>(&initialArgs));
        }
        if (ready)
        {
            m_extent = grid;
        }
        else
        {
            Destroy();
            LOGE("Unable to allocate glossy reflection history for {}x{}", extent.x, extent.y);
        }
    }
    return ready;
}
void GlossyReflections::RecordClear(RenderGraph& graph) const
{
    RDGComputePassDesc clear;
    clear.SetShaderProgramName("GlossyClearSP");
    clear.SetPassTag("GlossyInitialize");
    Uniforms uniforms{};
    uniforms.extent = glm::uvec4(m_extent, 0u, 0u);
    clear.BindValue("uGlossyData", uniforms);
    clear.BindStorageBuffer("GlossyCurrent", m_history[m_current], RDGContentGuarantee::eFullWrite);
    clear.BindStorageBuffer("GlossyPrevious", m_history[1u - m_current], RDGContentGuarantee::eFullWrite);
    const uint32_t groups = (m_extent.x * m_extent.y + 255u) / 256u;
    graph.AddComputePass(std::move(clear)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(groups, 1, 1);
    });
}

void GlossyReflections::OnRenderGraphExecuted(RenderFrameResult result)
{
    if (m_recorded && result == RenderFrameResult::eSubmitted)
    {
        m_valid            = true;
        m_stationaryFrames = m_nextStationaryFrames;
        m_current          = 1u - m_current;
    }
    else if (result != RenderFrameResult::eSubmitted && result != RenderFrameResult::eDeclined)
    {
        Destroy();
    }
    m_recorded = false;
}
} // namespace zen::rc
