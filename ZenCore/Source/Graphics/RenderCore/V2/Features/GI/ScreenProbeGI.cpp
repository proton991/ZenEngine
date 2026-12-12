#include "Math/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/Renderer/ScreenProbeGI.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/VoxelResourcePlanning.h"
#include "Graphics/Shared/EnvironmentSampling.h"

namespace zen::rc
{
uint64_t ScreenProbeGI::ProbeTraceBytesPerProbe(bool useSpecular)
{
    return ZEN_SCREEN_PROBE_RAYS * 8u * sizeof(float)
         + (useSpecular ? ZEN_SCREEN_PROBE_SPECULAR_RAYS * 6u * sizeof(float) : 0u);
}

uint32_t ScreenProbeGI::HitBatchesPerProbe(bool useSpecular)
{
    return useSpecular ? ZEN_SCREEN_PROBE_MAX_BATCHES : ZEN_SCREEN_PROBE_DIFFUSE_BATCHES;
}

ScreenProbeGI::ScreenProbeGI(RenderDevice* device) : m_device(device), m_glossy(device) {}
ScreenProbeGI::~ScreenProbeGI()
{
    Destroy();
}

void ScreenProbeGI::DestroyPixelHistory()
{
    for (PixelHistorySide& side : m_pixelHistory)
    {
        for (RHITexture*& signal : side.diffuse)
        {
            m_device->DestroyTexture(signal);
            signal = nullptr;
        }
        m_device->DestroyTexture(side.guide);
        m_device->DestroyTexture(side.reflectionColor);
        m_device->DestroyTexture(side.reflectionMeta);
        side.guide           = nullptr;
        side.reflectionColor = nullptr;
        side.reflectionMeta  = nullptr;
    }
}

void ScreenProbeGI::Destroy()
{
    m_glossy.Destroy();
    DestroyPixelHistory();
    m_linearSampler         = nullptr;
    m_gatheredNoise         = {};
    m_pixelHistoryRequested = false;
    for (uint32_t side = 0; side < ZEN_SCREEN_PROBE_HISTORY_FRAMES; ++side)
    {
        m_device->DestroyBuffer(m_probes[side]);
        m_device->DestroyBuffer(m_lighting[side]);
        m_device->DestroyBuffer(m_specular[side]);
        m_device->DestroyBuffer(m_cdf[side]);
        m_probes[side]   = nullptr;
        m_lighting[side] = nullptr;
        m_specular[side] = nullptr;
        m_cdf[side]      = nullptr;
    }
    m_device->DestroyBuffer(m_activeProbeReset);
    m_activeProbeReset     = nullptr;
    m_useSpecular          = false;
    m_extent               = glm::uvec2(0);
    m_uniforms.grid        = glm::uvec4(0);
    m_uniforms.gatherFlags = 0;
    m_sourceVisibility     = {};
    m_sourceLights         = {};
    m_recordedResidual     = false;
    m_needsClear           = true;
    m_validHistory         = 0;
    m_current              = 0;
    m_recorded             = false;
}

bool ScreenProbeGI::AllocatePixelHistory(glm::uvec2 extent, bool useSpecular)
{
    TextureFormat format;
    format.dimension          = TextureDimension::e2D;
    format.width              = extent.x;
    format.height             = extent.y;
    format.depth              = 1;
    format.format             = DataFormat::eR16G16B16A16SFloat;
    TextureFormat uint4Format = format;
    uint4Format.format        = DataFormat::eR32G32B32A32UInt;
    bool ready                = true;
    for (PixelHistorySide& side : m_pixelHistory)
    {
        if (ready)
        {
            side.diffuse[0] = m_device->CreateTextureStorage(format, {}, "ScreenProbeHistorySky");
            side.diffuse[1] = m_device->CreateTextureStorage(format, {}, "ScreenProbeHistoryBounce");
            side.guide      = m_device->CreateTextureStorage(uint4Format, {}, "ScreenProbeHistoryGuide");
            ready           = side.diffuse[0] != nullptr && side.diffuse[1] != nullptr && side.guide != nullptr;
        }
    }
    if (ready && useSpecular)
    {
        TextureFormat uint2Format = format;
        uint2Format.format        = DataFormat::eR32G32UInt;
        bool allocated            = true;
        for (PixelHistorySide& side : m_pixelHistory)
        {
            if (allocated)
            {
                side.reflectionColor = m_device->CreateTextureStorage(format, {}, "ScreenProbeReflectionColor");
                side.reflectionMeta  = m_device->CreateTextureStorage(uint2Format, {}, "ScreenProbeReflectionMeta");
                allocated            = side.reflectionColor != nullptr && side.reflectionMeta != nullptr;
            }
        }
        if (!allocated)
        {
            for (PixelHistorySide& side : m_pixelHistory)
            {
                m_device->DestroyTexture(side.reflectionColor);
                m_device->DestroyTexture(side.reflectionMeta);
                side.reflectionColor = nullptr;
                side.reflectionMeta  = nullptr;
            }
            LOGW("Screen-probe reflection history unavailable at {}x{}", extent.x, extent.y);
        }
    }
    return ready;
}

bool ScreenProbeGI::Prepare(glm::uvec2 extent, bool useSpecular, bool hardwareTracing, bool temporal)
{
    const uint32_t proposalStride = ZEN_SCREEN_PROBE_PROPOSAL_WORDS;
    const uint32_t lightingStride = ZEN_SCREEN_PROBE_LIGHTING_VECTORS;
    // Spend the diffuse-only memory headroom on uncovered surfaces within each base tile.
    const uint32_t    spacing       = ZEN_SCREEN_PROBE_SPACING;
    const uint32_t    adaptiveTiles = useSpecular ? ZEN_SCREEN_PROBE_ADAPTIVE_TILES : 1u;
    const glm::uvec2  tiles         = (extent + glm::uvec2(spacing - 1u)) / spacing;
    const uint64_t    base          = uint64_t(tiles.x) * tiles.y;
    const uint64_t    count         = base + (base + adaptiveTiles - 1u) / adaptiveTiles;
    const RHIGPUInfo& info          = m_device->GetGPUInfo();
    const uint64_t    hitBytes      = hardwareTracing ? HitBatchesPerProbe(useSpecular) * ZEN_SCREEN_PROBE_RAYS
                                                            * ZEN_SCREEN_PROBE_HIT_WORDS * sizeof(uint32_t)
                                                      : 0;
    const uint64_t    bytesPerProbe = std::max(ProbeTraceBytesPerProbe(useSpecular && !hardwareTracing), hitBytes);
    uint64_t          guideBytes    = 0;
    const bool        pixelHistory  = temporal
                                   && ValidateGIStorageBuffer(uint64_t(extent.x) * extent.y, kPixelGuideBytes, info, guideBytes)
                                          == GIResourceStatus::eSuccess;
    bool ready = count != 0 && count <= uint64_t(info.maxComputeWorkGroupCount[0]) * info.maxComputeWorkGroupCount[1]
              && (base + 63u) / 64u <= uint64_t(info.maxComputeWorkGroupCount[0])
              && count <= info.maxStorageBufferRange / bytesPerProbe;
    if (ready
        && (m_extent != extent || m_useSpecular != useSpecular || m_uniforms.layoutInfo.x != lightingStride
            || m_uniforms.layoutInfo.z != proposalStride || pixelHistory != m_pixelHistoryRequested))
    {
        Destroy();
        for (uint32_t side = 0; side < ZEN_SCREEN_PROBE_HISTORY_FRAMES && ready; ++side)
        {
            m_probes[side] = m_device->CreateStorageBuffer(uint32_t(count * 48u), nullptr, "ScreenProbes");
            m_lighting[side] =
                m_device->CreateStorageBuffer(uint32_t(count * lightingStride * sizeof(Vec4)), nullptr, "ScreenProbeLighting");
            if (useSpecular)
            {
                m_specular[side] = m_device->CreateStorageBuffer(uint32_t(count * ZEN_SCREEN_PROBE_ATLAS_CELLS * 8u), nullptr,
                                                                 "ScreenProbeSpecular");
            }
            m_cdf[side] =
                m_device->CreateStorageBuffer(uint32_t(count * proposalStride * sizeof(uint32_t)), nullptr, "ScreenProbeCDF");
            ready = m_probes[side] != nullptr && m_lighting[side] != nullptr && (!useSpecular || m_specular[side] != nullptr)
                 && m_cdf[side] != nullptr;
        }
        if (ready && useSpecular)
        {
            ready = m_glossy.Prepare(extent);
        }
        // The pixel history only reduces motion noise. Without memory for it, the probes still gather.
        if (ready && pixelHistory && !AllocatePixelHistory(extent, useSpecular))
        {
            DestroyPixelHistory();
            LOGW("Screen-probe pixel history unavailable at {}x{}; gathering without it", extent.x, extent.y);
        }
        if (ready && m_linearSampler == nullptr)
        {
            RHISamplerCreateInfo linearInfo = RHISamplerCreateInfo::CreateLinearRepeat();
            linearInfo.repeatU              = RHISamplerRepeatMode::eClampToEdge;
            linearInfo.repeatV              = RHISamplerRepeatMode::eClampToEdge;
            m_linearSampler                 = m_device->CreateSampler(linearInfo);
            ready                           = m_linearSampler != nullptr;
        }
        if (ready && m_activeProbeReset == nullptr)
        {
            const glm::uvec4 initialArgs[4] = {
                glm::uvec4(0u, 1u, 1u, 0u),
                glm::uvec4(0u, 1u, 1u, 0u),
                glm::uvec4(0u, 1u, 1u, 0u),
                glm::uvec4(uint32_t(ZEN_SCREEN_PROBE_RAYS), 0u, 1u, 0u),
            };
            RHIBufferCreateInfo resetInfo{};
            resetInfo.size         = sizeof(initialArgs);
            resetInfo.tag          = "ScreenProbeActiveReset";
            resetInfo.allocateType = RHIBufferAllocateType::eGPU;
            resetInfo.usageFlags.SetFlags(RHIBufferUsageFlagBits::eTransferSrcBuffer,
                                          RHIBufferUsageFlagBits::eTransferDstBuffer);
            m_activeProbeReset = m_device->CreateBuffer(resetInfo);
            ready              = m_activeProbeReset != nullptr
                              && m_device->UpdateBuffer(m_activeProbeReset, sizeof(initialArgs),
                                                        reinterpret_cast<const uint8_t*>(initialArgs));
        }
        if (ready)
        {
            m_pixelHistoryRequested  = pixelHistory;
            m_uniforms.layoutInfo    = glm::uvec4(lightingStride, 0, proposalStride, 0);
            m_useSpecular            = useSpecular;
            m_extent                 = extent;
            m_uniforms.grid          = glm::uvec4(tiles, uint32_t(base), uint32_t(count));
            m_uniforms.spacing       = spacing;
            m_uniforms.adaptiveTiles = adaptiveTiles;
        }
    }
    if (!ready)
    {
        Destroy();
        LOGE("Unable to allocate screen probes for {}x{}", extent.x, extent.y);
    }
    return ready;
}

void ScreenProbeGI::Bind(RDGPassDescBase& pass, const HybridReceivers& receiver, RDGContentGuarantee probes) const
{
    receiver.Bind(pass);
    pass.BindValue("uScreenProbeData", m_uniforms);
    RHIBuffer* previousProbes[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
    RHIBuffer* previousLighting[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
    for (uint32_t history = 0; history < ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1; ++history)
    {
        const uint32_t side = (m_current + ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1u - history) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
        previousProbes[history]   = m_probes[side];
        previousLighting[history] = m_lighting[side];
    }
    pass.BindStorageBuffer("ScreenProbes", m_probes[m_current], probes);
    pass.BindStorageBuffer("PreviousScreenProbes", MakeVecView(previousProbes));
    pass.BindStorageBuffer("ScreenProbeLighting", m_lighting[m_current]);
    pass.BindStorageBuffer("PreviousScreenProbeLighting", MakeVecView(previousLighting));
}

void ScreenProbeGI::BindHistory(RDGPassDescBase& pass,
                                const char*      currentName,
                                const char*      previousName,
                                RHIBuffer* const (&buffers)[ZEN_SCREEN_PROBE_HISTORY_FRAMES],
                                bool             initialize) const
{
    RHIBuffer* previous[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
    for (uint32_t history = 0; history < ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1; ++history)
    {
        const uint32_t side = (m_current + ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1u - history) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
        previous[history]   = buffers[side];
    }
    if (currentName != nullptr)
    {
        pass.BindStorageBuffer(currentName, buffers[m_current], RDGContentGuarantee::eFullWrite);
    }
    pass.BindStorageBuffer(previousName, MakeVecView(previous),
                           initialize ? RDGContentGuarantee::eFullWrite : RDGContentGuarantee::eNone);
}

void ScreenProbeGI::Dispatch(RenderGraph& graph, RDGComputePassDesc&& pass, uint32_t groups) const
{
    const uint32_t   width = std::min(groups, 256u);
    const glm::uvec2 extent(width, (groups + width - 1u) / width);
    graph.AddComputePass(std::move(pass)).RecordPassCommands([extent](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(extent.x, extent.y, 1);
    });
}

void ScreenProbeGI::RecordClear(RenderGraph& graph) const
{
    RDGComputePassDesc clear;
    clear.SetShaderProgramName(m_useSpecular ? "ScreenProbeClearSP" : "ScreenProbeClearDiffuseSP");
    clear.SetPassTag("ScreenProbeInitialize");
    clear.BindValue("uScreenProbeData", m_uniforms);
    BindHistory(clear, "ScreenProbes", "PreviousScreenProbes", m_probes, true);
    BindHistory(clear, "ScreenProbeLighting", "PreviousScreenProbeLighting", m_lighting, true);
    BindHistory(clear, "ScreenProbeCDF", "PreviousScreenProbeCDF", m_cdf, true);
    if (m_useSpecular)
    {
        BindHistory(clear, "ScreenProbeSpecular", "PreviousScreenProbeSpecular", m_specular, true);
    }
    Dispatch(graph, std::move(clear), GetProbeCount());
    if (m_useSpecular)
    {
        m_glossy.RecordClear(graph);
    }
}

bool ScreenProbeGI::InitializeHistories(RenderGraph& graph)
{
    bool ready = true;
    if (m_needsClear && GetProbeCount() != 0)
    {
        ready = graph.Begin();
        if (ready)
        {
            RecordClear(graph);
            ready        = graph.End() && m_device->ExecuteRenderGraph(graph);
            m_needsClear = !ready;
        }
    }
    return ready;
}

void ScreenProbeGI::OnRenderGraphExecuted(RenderFrameResult result)
{
    if (m_useSpecular)
    {
        m_glossy.OnRenderGraphExecuted(result);
    }
    if (m_recorded && result == RenderFrameResult::eSubmitted)
    {
        m_validHistory         = std::min(uint32_t(m_uniforms.control.y) + 1u, uint32_t(ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1));
        m_pixelHistoryResidual = m_recordedResidual;
        m_reflectionSources    = m_recordedReflectionSources;
        m_needsClear           = false;
        m_current              = (m_current + 1u) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
    }
    else if (result != RenderFrameResult::eDeclined && result != RenderFrameResult::eSubmitted)
    {
        Destroy();
    }
    m_recorded = false;
}
} // namespace zen::rc
