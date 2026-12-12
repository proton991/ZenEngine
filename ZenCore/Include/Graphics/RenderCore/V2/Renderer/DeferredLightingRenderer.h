#pragma once
#include "Math/Math.h"
#include "Graphics/RenderCore/V2/RenderView.h"
#include "Graphics/RenderCore/V2/FrameBufferRing.h"
#include "Graphics/RenderCore/V2/Renderer/SceneCulling.h"
#include "Graphics/RenderCore/V2/Renderer/GBuffer.h"
#include "Graphics/RenderCore/V2/Renderer/ForwardDrawCache.h"
#include "Graphics/RenderCore/V2/Renderer/ForwardGPUDraws.h"

namespace zen::rc
{
class RenderScene;
class RenderDevice;
class HybridGIRenderer;

// The host retains the device resources and resolves each recording after submission.
// Features exchange the current graph's handles through their typed ports.
class DeferredLightingRenderer
{
public:
    explicit DeferredLightingRenderer(RenderDevice* pRenderDevice);

    void Init();
    void Init(bool markersEnabled, float markerSize);

    void              InvalidateScene();
    void              OnRenderGraphExecuted(RenderFrameResult result);
    HybridGIRenderer* GetHybridGI() const
    {
        return m_hybrid;
    }
    void SetHybridCapture(RHIBuffer* output, RHIBuffer* readback)
    {
        m_hybridCaptureOutput   = output;
        m_hybridCaptureReadback = readback;
    }
    // Opt in before capture. Exact guide accumulation costs more shared memory
    // and invalidates each view's history on change; normal rendering stays off.
    void SetDeterministicGuideCapture(bool enabled)
    {
        m_deterministicGuideCapture = enabled;
    }

    void Destroy();

    bool SetLightMarkers(bool enabled, float size);

    bool GetLightMarkersEnabled() const
    {
        return m_lightMarkersEnabled;
    }

    float GetLightMarkerSize() const
    {
        return m_lightMarkerSize;
    }

    // Opt-in diagnostic buffers owned by the caller through GPU completion.
    void SetLightingCapture(RHIBuffer* output, RHIBuffer* readback)
    {
        m_captureOutput   = output;

        m_captureReadback = readback;

        m_captureRecorded = false;
    }

    void SetLuminanceCapture(RHIBuffer* readback, bool captureRGB = false)
    {
        m_luminanceReadback   = readback;
        m_luminanceCaptureRGB = captureRGB;
        m_luminanceRecorded   = false;
    }
    bool WasLuminanceRecorded() const
    {
        return m_luminanceRecorded;
    }

    bool WasLightingCaptureRecorded() const
    {
        return m_captureRecorded;
    }

    // The G-buffer is sized to the supplied view. Zero when the last build declared none: forward
    // materials or a suspended (zero-sized) view.
    glm::uvec2 GetGBufferExtent() const
    {
        return m_gbufferExtent;
    }

    void SetGPUCullingEnabled(bool enabled)
    {
        m_gpuCullingEnabled = enabled;
    }

    const SceneCullingResult& GetGPUCullingStatus() const
    {
        return m_gpuCullingStatus;
    }

private:
    friend struct SceneCullingFeature;
    friend struct GBufferFeature;
    friend struct LightingFeature;
    friend struct ForwardFeature;
    friend struct ToneMappingFeature;

    void PrepareHybrid(RenderScene& scene, const RenderView& view, bool enabled);
    void PrepareSamplers();

    float m_lightMarkerSize{0.02f};
    bool  m_lightMarkersEnabled{false};

    struct HybridView
    {
        uint64_t          id;
        HybridGIRenderer* renderer;
    };
    HeapVector<HybridView> m_hybridViews;
    HybridGIRenderer*      m_hybrid{nullptr};
    RHIBuffer*             m_hybridCaptureOutput{nullptr};
    RHIBuffer*             m_hybridCaptureReadback{nullptr};
    bool                   m_deterministicGuideCapture{false};
    RenderDevice*          m_pRenderDevice{nullptr};

    RHISampler* m_pColorSampler{nullptr};
    RHISampler* m_pDepthSampler{nullptr};
    RHISampler* m_pTransmissionSampler{nullptr};
    RHIBuffer*  m_captureOutput{nullptr};
    RHIBuffer*  m_captureReadback{nullptr};
    bool        m_captureRecorded{false};
    RHIBuffer*  m_luminanceReadback{nullptr};
    bool        m_luminanceCaptureRGB{false};
    bool        m_luminanceRecorded{false};
    glm::uvec2  m_gbufferExtent{0, 0};
    // Upload the back-to-front blend indices only when the order changes.
    // Each run of triangles from one node and material becomes a single draw.
    // RendererServer builds one view per frame, so the ring is updated at most once per frame.
    FrameBufferRing       m_sortedBlendIndices{true};
    ForwardDrawCache      m_forwardDraws;
    ForwardGPUDraws       m_forwardGPUDraws;
    SceneCullingDrawCache m_gbufferDrawData;
    SceneCullingResult    m_gpuCullingStatus;
    bool                  m_gpuCullingEnabled{true};
};
} // namespace zen::rc
