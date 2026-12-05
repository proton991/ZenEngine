#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/Renderer/RendererServer.h"
#include "Graphics/RenderCore/V2/Renderer/RenderOverlay.h"
#include "Graphics/RenderCore/V2/Renderer/VoxelGIRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/SceneShadowRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/SkyboxRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/DeferredLightingRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/ComputeVoxelizer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/ShaderProgram.h"
#include "Graphics/RenderCore/V2/RenderConfig.h"

namespace zen::rc
{
RendererServer::RendererServer(RenderDevice* pRenderDevice, RHIViewport* presentationViewport) :
    m_pRenderDevice(pRenderDevice), m_pPresentationViewport(presentationViewport)
{}

void RendererServer::Init(const RenderingSettings* initialSettings)
{
    VoxelGIRuntimeSettings settings;

    if (initialSettings != nullptr)
    {
        settings = initialSettings->gi;
    }
    else if (!LoadVoxelGIRuntimeSettings(platform::ConfigLoader::GetInstance(), settings))
    {
        LOGW("Using GI defaults after rejected configuration");

        ApplyVoxelGIPreset(VoxelGIPreset::Optimal, settings);
    }

    const bool automatic =
        IsOptimalVoxelGIConfiguration(settings) || settings.cone.rayProvider == VoxelGISettings::RayProvider::Auto;
    m_giRequested          = settings;
    m_giSelectionReason    = ResolveVoxelGIAutomaticProvider(settings, m_pRenderDevice->GetGPUInfo());
    m_giAutomaticTier      = automatic;
    const uint32_t divisor = settings.cone.screenProbeGI ? 1u : settings.cone.pixelResolutionDivisor;
    LOGI("GI preset {}: {}; method={} tracing={} resolution_divisor={} denoiser={} shadows={}",
         GetVoxelGIPresetName(GetVoxelGIPreset(settings)), m_giSelectionReason, GetGIMethodName(GetGIMethod(settings.cone)),
         GetGITracingName(GetGITracing(settings.cone)), divisor == 0 ? std::string("auto") : std::to_string(divisor),
         GetGIDenoiserName(GetGIDenoiser(settings.cone)), GetGIShadowsName(GetGIShadows(settings.cone)));
    m_giSettings                = settings;

    m_giSettings.asyncCompute   = m_pRenderDevice->GetAsyncComputeMode();

    m_pDeferredLightingRenderer = ZEN_NEW() DeferredLightingRenderer(m_pRenderDevice);

    if (initialSettings != nullptr)
    {
        m_pDeferredLightingRenderer->Init(initialSettings->lightMarkers, initialSettings->lightMarkerSize);
    }
    else
    {
        m_pDeferredLightingRenderer->Init();
    }

    m_pSkyboxRenderer = ZEN_NEW() SkyboxRenderer(m_pRenderDevice);

    m_pSkyboxRenderer->Init();

    CreateVoxelGIResources();

    m_pSceneShadows = ZEN_NEW() SceneShadowRenderer(m_pRenderDevice, m_giSettings.shadowMapResolution);

    m_pSceneShadows->SetResolution(m_giSettings.shadowMapResolution);

    // Warm the supported programs registered for it before frames are queued; driver compilation
    // would otherwise stall the later frames that first use them. Unsupported programs are never
    // registered, so this compiles nothing the device cannot run.
    for (NameID name : ShaderProgramManager::GetInstance().GetInitializationWarmups())
    {
        ShaderProgram* program = ShaderProgramManager::GetInstance().RequestShaderProgram(name);

        if (program != nullptr && program->GetShader() != nullptr
            && m_pRenderDevice->GetOrCreateComputePipeline(program->GetShader()) == nullptr)
        {
            LOGW("Pipeline warmup failed for '{}'", name.CStr());
        }
    }
}

void RendererServer::Destroy()
{
    DestroyVoxelGIResources();

    m_pSceneShadows->Destroy();

    ZEN_DELETE(m_pSceneShadows);

    m_pDeferredLightingRenderer->Destroy();

    ZEN_DELETE(m_pDeferredLightingRenderer);

    m_pSkyboxRenderer->Destroy();

    ZEN_DELETE(m_pSkyboxRenderer);
}

void RendererServer::CreateVoxelGIResources()
{
    m_pVoxelizer = ZEN_NEW() ComputeVoxelizer(m_pRenderDevice);
    m_pVoxelizer->Init(m_giSettings.resolution);
    m_pVoxelizer->Configure(m_giSettings.resolution, m_giSettings.averagedReflectance, m_giSettings.reflectanceBudgetBytes);
    m_pVoxelizer->SetRenderScene(m_pScene);
    m_pVoxelGI = ZEN_NEW() VoxelGIRenderer(m_pRenderDevice, m_pVoxelizer, &m_giSettings.cone);
    m_pVoxelGI->SetSettings(m_giSettings.cone);
    m_pVoxelGI->SetAutomaticTier(m_giAutomaticTier);
    m_pVoxelGI->SetRenderScene(m_pScene);
}

bool RendererServer::PrecacheSceneView(const RenderView& view, RenderOverlay* overlay, RHIViewport* presentation)
{
    bool ready = m_pScene != nullptr && m_pSkyboxRenderer->PrepareEnvironment(m_pScene->GetEnvTexture());
    if (ready && m_renderOption == RenderOption::eVoxelGI && m_giSettings.cone.GetHardwareFeatureMask() != 0
        && GetHardwareTierUnavailableReason(m_giSettings.cone, m_pRenderDevice->GetGPUInfo()) == nullptr && m_pVoxelGI->Init())
    {
        // Build static acceleration structures while loading. The first scene frame uses the
        // same committed geometry generation, including any changes made after preparation.
        RenderGraph& graph = *m_pRenderDevice->GetCurrentFrameRDG();
        ready              = m_pScene->Update() && graph.Begin();
        if (ready)
        {
            // A tier fallback can still record visibility preparation. The actual frame rechecks readiness.
            m_pVoxelGI->BuildRayQueryGraph();
            ready = graph.End() && m_pRenderDevice->ExecuteRenderGraph(graph);
            m_pVoxelGI->OnVisibilityGraphExecuted(ready ? RenderFrameResult::eSubmitted : RenderFrameResult::eFailed);
        }
    }
    if (ready)
    {
        // Compiling the view leaves temporal histories at their pre-frame generation.
        const RenderFrameResult result = PrepareOrDispatchView(view, overlay, true, presentation, nullptr, true);
        ready                          = result == RenderFrameResult::eDeclined || result == RenderFrameResult::eSuspended;
    }
    HybridGIRenderer* hybrid = m_pDeferredLightingRenderer->GetHybridGI();
    if (ready && hybrid != nullptr && hybrid->GetScreenProbeCount() != 0)
    {
        ready = hybrid->InitializeScreenProbeHistories();
    }
    ready = ready && m_pRenderDevice->PrepareForResourceReconfiguration();
    return ready;
}

RenderFrameResult RendererServer::DispatchRenderWorkloads(const RenderView& requestedView,
                                                          RenderOverlay*    overlay,
                                                          bool              drawScene,
                                                          RHIViewport*      presentation,
                                                          RDGDebugSnapshot* capture)
{
    return PrepareOrDispatchView(requestedView, overlay, drawScene, presentation, capture, false);
}

RenderFrameResult RendererServer::PrepareOrDispatchView(const RenderView& requestedView,
                                                        RenderOverlay*    overlay,
                                                        bool              drawScene,
                                                        RHIViewport*      presentation,
                                                        RDGDebugSnapshot* capture,
                                                        bool              precache)
{
    presentation                = presentation != nullptr ? presentation : m_pPresentationViewport;
    RenderView view             = requestedView;

    const bool presentationView = presentation != nullptr && view.color == presentation->GetColorBackBuffer();

    m_pRenderDevice->PrepareFrame(presentation);

    if (presentationView)
    {
        // Recreation can replace the native attachments after the caller captured its view.
        view.color  = presentation->GetColorBackBuffer();

        view.depth  = presentation->GetDepthStencilBackBuffer();

        view.width  = presentation->GetWidth();

        view.height = presentation->GetHeight();
    }

    const bool presentationReady = presentation == nullptr || presentation->GetColorBackBuffer() != nullptr;

    RenderFrameResult result     = presentationReady ? RenderFrameResult::eFailed : RenderFrameResult::eDeclined;

    const bool renderScene =
        drawScene && m_pScene != nullptr && view.color != nullptr && view.depth != nullptr && view.width > 0 && view.height > 0;

    m_frameShadows      = false;
    m_frameGI           = false;
    m_frameVisibility   = false;
    m_status.gpuCulling = {};
    if (renderScene)
    {
        if (IsPreparingGI())
        {
            // Field construction continues on PBR frames; its temporary status is not a resource failure.
            m_status.fallbackReason.clear();
        }
        m_status.requested  = m_renderOption == RenderOption::eVoxelGI ? RenderAlgorithm::eVoxelGI : RenderAlgorithm::ePBR;
        m_frameRenderOption = m_status.fallbackReason.empty() ? m_renderOption : RenderOption::ePBR;
        m_debugDescription  = {};
        m_debugDescription.output = m_debug.output;
    }

    bool succeeded = presentationReady && !m_pRenderDevice->AreSubmissionsBlocked() && (!renderScene || m_pScene->Update());

    RenderGraph* pFrameRDG = m_pRenderDevice->GetCurrentFrameRDG();

    VERIFY_EXPR(pFrameRDG != nullptr);

    if (succeeded)
    {
        succeeded = pFrameRDG->Begin();
        pFrameRDG->SetSceneDispatch(renderScene);

        if (succeeded && presentation != nullptr && (!renderScene || view.color != presentation->GetColorBackBuffer()))
        {
            pFrameRDG->AddTransferPass("WorkspaceClear")
                .ClearTexture(presentation->GetColorBackBuffer(), Color(0.055f, 0.06f, 0.075f, 1.0f));
        }

        if (succeeded && renderScene)
        {
            const bool hybridDebug = m_debug.output >= DebugOutput::eGIRawSky && m_debug.output <= DebugOutput::eGICache;
            const bool diagnostic =
                m_debug.output != DebugOutput::eFinal && m_debug.output != DebugOutput::eDepth && !hybridDebug;

            if (m_frameRenderOption == RenderOption::eVoxelGI && !m_pVoxelGI->Init())
            {
                m_frameRenderOption     = RenderOption::ePBR;

                m_status.fallbackReason = "Voxelizer or GI resource initialization failed.";
            }

            if (m_frameRenderOption == RenderOption::eVoxelGI)
            {
                const bool visibilityReady = m_pVoxelGI->BuildRayQueryGraph();
                m_frameGI                  = visibilityReady && !diagnostic;
                m_frameVisibility          = true;
                if (!visibilityReady)
                {
                    m_frameRenderOption = RenderOption::ePBR;
                    const char* tier    = m_pVoxelGI->GetTierFallbackReason();
                    if (!m_pVoxelGI->IsPreparingField())
                    {
                        m_status.fallbackReason =
                            std::string("Scene visibility preparation failed (") + m_pVoxelGI->GetProviderReason() + ").";
                    }
                    else if (tier != nullptr)
                    {
                        m_status.fallbackReason = std::string("HW RT unavailable (") + tier
                                                + "); preparing Compute GI distance field; using PBR and environment lighting.";
                    }
                    else
                    {
                        m_status.fallbackReason = "Preparing Compute GI distance field; using PBR and environment lighting.";
                    }
                }
            }

            if (diagnostic)
            {
                BuildDiagnosticFrame(view);
            }
            else
            {
                // Shadow maps serve map-shadowed lighting and near-light visibility of field GI hits.
                const bool shadowMaps = !m_pVoxelGI->UsesRayShadows() || m_pVoxelGI->UsesFieldTraversal();
                if (m_frameRenderOption == RenderOption::eVoxelGI && shadowMaps
                    && !m_pSceneShadows->Prepare(*m_pScene, m_pVoxelGI->GetSettings().shadows, false))
                {
                    m_frameRenderOption     = RenderOption::ePBR;

                    m_status.fallbackReason = "Shadow memory preflight or allocation failed.";
                }

                m_pSkyboxRenderer->BuildRenderGraph(view);

                if (m_frameRenderOption == RenderOption::eVoxelGI)
                {
                    // Pixel GI starts only after visibility is ready.
                    m_pDeferredLightingRenderer->BuildGBufferGraph(view, true);
                    m_status.gpuCulling = m_pDeferredLightingRenderer->GetGPUCullingStatus();

                    if (m_pVoxelGI->UsesVoxelLighting())
                    {
                        m_pVoxelizer->BuildVoxelizationGraph();
                    }

                    if (!shadowMaps)
                    {
                        m_pSceneShadows->Destroy();
                    }
                    else
                    {
                        m_pSceneShadows->BuildRenderGraph(*m_pScene);
                        m_frameShadows = true;
                    }

                    m_pVoxelGI->BuildRenderGraph(m_frameShadows ? m_pSceneShadows : nullptr);

                    m_pDeferredLightingRenderer->BuildCompositionGraph(
                        view, m_frameRenderOption == RenderOption::eVoxelGI ? m_pVoxelGI : nullptr, m_pSceneShadows);

                    const HybridGIRenderer* hybrid = m_pDeferredLightingRenderer->GetHybridGI();
                    if (m_frameRenderOption == RenderOption::eVoxelGI && hybrid != nullptr && !hybrid->IsActive())
                    {
                        const char* reason  = hybrid->GetFailureReason();
                        m_frameRenderOption = RenderOption::ePBR;
                        m_status.fallbackReason =
                            std::string("Hybrid GI unavailable (") + (reason != nullptr ? reason : "no GI was recorded") + ").";
                    }
                }
                else
                {
                    m_pDeferredLightingRenderer->BuildRenderGraph(view);
                    m_status.gpuCulling = m_pDeferredLightingRenderer->GetGPUCullingStatus();
                }

                m_debugDescription.available = true;

                m_debugDescription.reason.clear();

                m_debugDescription.width          = view.width;

                m_debugDescription.height         = view.height;

                m_debugDescription.format         = view.color->GetFormat();

                m_debugDescription.interpretation = "Final SDR color.";

                if (m_debug.output == DebugOutput::eDepth)
                {
                    m_debugDescription = m_pDeferredLightingRenderer->BuildDebugView(view, m_debug);
                }
                else if (hybridDebug)
                {
                    HybridGIRenderer* hybrid = m_pDeferredLightingRenderer->GetHybridGI();
                    if (m_frameRenderOption == RenderOption::eVoxelGI && hybrid != nullptr)
                    {
                        m_debugDescription = hybrid->BuildDebugView(view, m_debug);
                    }
                    else
                    {
                        m_debugDescription.available = false;
                        m_debugDescription.reason    = "Select Voxel GI to inspect hybrid lighting.";
                    }
                }
            }

            if (!m_debugDescription.available)
            {
                pFrameRDG->AddTransferPass("UnavailableDebugOutput").ClearTexture(view.color, Color(0.04f, 0.02f, 0.04f, 1.0f));
            }
        }

        if (succeeded && overlay != nullptr)
        {
            succeeded = presentation != nullptr && overlay->BuildRenderGraph(*pFrameRDG, *presentation);
        }

        succeeded = succeeded && pFrameRDG->End();

        if (succeeded && precache)
        {
            result = m_pRenderDevice->PrecacheFrameGraph() ? RenderFrameResult::eDeclined : RenderFrameResult::eFailed;
        }
        else if (succeeded)
        {
            result = presentation != nullptr
                       ? m_pRenderDevice->ExecuteRenderGraph(presentation, renderScene ? capture : nullptr)
                   : m_pRenderDevice->ExecuteRenderGraph(*pFrameRDG) ? RenderFrameResult::eSubmitted
                                                                     : RenderFrameResult::eFailed;
        }
    }

    if (m_pRenderDevice->AreSubmissionsBlocked())
    {
        result = RenderFrameResult::eBlocked;
    }

    if (renderScene)
    {
        if (m_pVoxelizer != nullptr)
        {
            m_pVoxelizer->OnRenderGraphExecuted(result);
        }
        m_pSkyboxRenderer->OnRenderGraphExecuted(result);
        m_pDeferredLightingRenderer->OnRenderGraphExecuted(result);
    }

    // Visibility preparation records work on PBR fallback frames as well.
    if (m_frameVisibility)
    {
        m_pVoxelGI->OnVisibilityGraphExecuted(result);
    }

    if (m_frameGI)
    {
        m_pVoxelGI->OnRenderGraphExecuted(result);
    }

    if (m_frameShadows)
    {
        m_pSceneShadows->OnRenderGraphExecuted(result);
    }

    if (renderScene && !precache && result != RenderFrameResult::eSubmitted)
    {
        m_debugDescription.available = false;

        m_debugDescription.reason =
            result == RenderFrameResult::eDeclined ? "Waiting for swapchain recreation." : "Frame submission failed.";
    }

    if (renderScene)
    {
        m_status.effective = m_frameRenderOption == RenderOption::eVoxelGI ? RenderAlgorithm::eVoxelGI : RenderAlgorithm::ePBR;
    }

    // Frame owners above retain state as for any declined frame. Callers see the suspension,
    // which lasts until the surface returns and does not spend their decline budget.
    return result == RenderFrameResult::eDeclined && !presentationReady ? RenderFrameResult::eSuspended : result;
}

void RendererServer::SetRenderingSelection(RenderAlgorithm algorithm, const DebugSelection& selection)
{
    const RenderOption option = algorithm == RenderAlgorithm::eVoxelGI ? RenderOption::eVoxelGI : RenderOption::ePBR;

    if (m_renderOption != option || m_debug.output != selection.output)
    {
        ResetRenderingFailure();

        m_pSceneShadows->OnRenderGraphExecuted(RenderFrameResult::eFailed);
    }

    m_renderOption            = option;

    m_debug                   = selection;

    m_debugDescription        = {};

    m_debugDescription.output = selection.output;

    m_debugDescription.reason = "Waiting for the next rendered frame.";
}

void RendererServer::BuildDiagnosticFrame(const RenderView& view)
{
    if (m_debug.output == DebugOutput::eAlbedo || m_debug.output == DebugOutput::eNormal)
    {
        m_pDeferredLightingRenderer->BuildGBufferGraph(view);
        m_status.gpuCulling = m_pDeferredLightingRenderer->GetGPUCullingStatus();

        m_debugDescription  = m_pDeferredLightingRenderer->BuildDebugView(view, m_debug);
    }
    else if (m_debug.output == DebugOutput::eShadow)
    {
        if (m_pSceneShadows->Prepare(*m_pScene, true, false))
        {
            m_pSceneShadows->BuildRenderGraph(*m_pScene);

            m_frameShadows     = true;

            m_debugDescription = m_pSceneShadows->BuildDebugView(*m_pScene, view, m_debug);
        }
        else
        {
            m_debugDescription.reason = "Shadow memory preflight or allocation failed.";
        }
    }
    else
    {
        if (m_debug.output == DebugOutput::eVoxels)
        {
            m_pSkyboxRenderer->BuildRenderGraph(view);
        }

        m_debugDescription = m_pVoxelizer->BuildDebugView(view, m_debug);
    }
}

void RendererServer::ResetRenderingFailure()
{
    m_status.fallbackReason.clear();
}

const char* RendererServer::GetGISelectionReason() const
{
    return GetGITierFallbackReason() != nullptr ? "hardware_failed_compute_fallback" : m_giSelectionReason;
}

const char* RendererServer::GetGITierFallbackReason() const
{
    return m_pVoxelGI != nullptr ? m_pVoxelGI->GetTierFallbackReason() : nullptr;
}

bool RendererServer::IsPreparingGI() const
{
    return m_renderOption == RenderOption::eVoxelGI && m_pVoxelGI != nullptr && m_pVoxelGI->IsPreparingField();
}

bool RendererServer::IsRefiningGI() const
{
    return m_renderOption == RenderOption::eVoxelGI && m_pVoxelGI != nullptr && m_pVoxelGI->IsRefiningField();
}

void RendererServer::SetRenderScene(RenderScene* pScene)
{
    ResetRenderingFailure();

    m_pScene                  = pScene;

    m_debugDescription        = {};

    m_debugDescription.output = m_debug.output;

    m_pSceneShadows->OnRenderGraphExecuted(RenderFrameResult::eFailed);

    m_pSkyboxRenderer->SetRenderScene(pScene);

    m_pDeferredLightingRenderer->SetRenderScene(pScene);

    if (m_pVoxelizer != nullptr)
    {
        m_pVoxelizer->SetRenderScene(pScene);
    }

    m_pVoxelGI->SetRenderScene(pScene);
}

} // namespace zen::rc
