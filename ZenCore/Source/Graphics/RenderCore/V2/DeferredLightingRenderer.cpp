#include "Math/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/Renderer/DeferredLightingRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Platform/ConfigLoader.h"
#include <cmath>

namespace zen::rc
{
DeferredLightingRenderer::DeferredLightingRenderer(RenderDevice* pRenderDevice) : m_pRenderDevice(pRenderDevice) {}

void DeferredLightingRenderer::Init()
{
    const platform::ConfigLoader& config = platform::ConfigLoader::GetInstance();

    bool markersEnabled                  = false;

    float markerSize                     = 0.02f;

    const bool valid                     = config.ReadBool("light_markers.enabled", markersEnabled)
                                        && config.ReadNumber("light_markers.size", markerSize) && std::isfinite(markerSize) && markerSize > 0.0f;

    Init(valid && markersEnabled, valid ? markerSize : 0.02f);

    if (!valid)
    {
        LOGW("Invalid light_markers configuration; markers disabled");
    }
}

void DeferredLightingRenderer::Init(bool markersEnabled, float markerSize)
{
    PrepareSamplers();
    SetLightMarkers(markersEnabled, markerSize);
}

void DeferredLightingRenderer::Destroy()
{
    for (const HybridView& view : m_hybridViews)
    {
        view.renderer->Destroy();
        ZEN_DELETE(view.renderer);
    }
    m_hybridViews.clear();
    m_hybrid = nullptr;
    if (m_pRenderDevice != nullptr)
    {
        m_sortedBlendIndices.Destroy(*m_pRenderDevice);
        m_forwardGPUDraws.Destroy(*m_pRenderDevice);
        m_gbufferDrawData.Destroy(*m_pRenderDevice);
    }
    m_forwardDraws.Clear();
}

void DeferredLightingRenderer::InvalidateScene()
{
    for (const HybridView& view : m_hybridViews)
    {
        view.renderer->Destroy();
    }
    m_hybrid = nullptr;
}

void DeferredLightingRenderer::PrepareHybrid(RenderScene& scene, const RenderView& view, bool enabled)
{
    HybridGIRenderer* renderer = nullptr;
    for (const HybridView& entry : m_hybridViews)
    {
        if (entry.id == view.historyId)
        {
            renderer = entry.renderer;
            break;
        }
    }
    if (enabled)
    {
        if (renderer == nullptr)
        {
            renderer = ZEN_NEW() HybridGIRenderer(m_pRenderDevice);
            m_hybridViews.push_back({view.historyId, renderer});
        }
        renderer->SetDeterministicGuideCapture(m_deterministicGuideCapture);
        renderer->Prepare(view, scene);
        renderer->SetCapture(m_hybridCaptureOutput, m_hybridCaptureReadback);
    }
    else if (renderer != nullptr)
    {
        renderer->InvalidateHistory("inactive");
    }
    m_hybrid = enabled ? renderer : nullptr;
}

void DeferredLightingRenderer::OnRenderGraphExecuted(RenderFrameResult result)
{
    m_forwardGPUDraws.OnExecuted(result == RenderFrameResult::eSubmitted);
    if (m_hybrid != nullptr)
    {
        m_hybrid->OnRenderGraphExecuted(result);
    }
}

bool DeferredLightingRenderer::SetLightMarkers(bool enabled, float size)
{
    const bool valid = std::isfinite(size) && size > 0.0f;

    if (valid)
    {
        m_lightMarkersEnabled = enabled;

        m_lightMarkerSize     = size;
    }

    return valid;
}

void DeferredLightingRenderer::PrepareSamplers()
{
    {
        RHISamplerCreateInfo samplerInfo{};

        samplerInfo.borderColor = RHISamplerBorderColor::eFloatOpaqueWhite;

        m_pDepthSampler         = m_pRenderDevice->CreateSampler(samplerInfo);
    }

    const RHISamplerCreateInfo colorSamplerInfo  = RHISamplerCreateInfo::CreateLinearRepeat();

    m_pColorSampler                              = m_pRenderDevice->CreateSampler(colorSamplerInfo);

    RHISamplerCreateInfo transmissionSamplerInfo = RHISamplerCreateInfo::CreateLinearRepeat();

    transmissionSamplerInfo.repeatU              = RHISamplerRepeatMode::eClampToEdge;

    transmissionSamplerInfo.repeatV              = RHISamplerRepeatMode::eClampToEdge;

    m_pTransmissionSampler                       = m_pRenderDevice->CreateSampler(transmissionSamplerInfo);
}

} // namespace zen::rc
