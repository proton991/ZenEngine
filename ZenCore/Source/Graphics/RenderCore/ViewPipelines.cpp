#include "Graphics/RenderCore/ViewPipelines.h"
#if defined(ZENRENDER_ENABLE_ASYNC_PIPELINES)
#    include "ZenRender/Renderer/RendererServer.h"
#    include "ZenRender/Renderer/ScenePipelineWarmup.h"
#    include "ZenRender/Runtime/RenderDevice.h"
#    include "ZenRender/Features/GI/GIRenderer.h"
#    include "Utils/Errors.h"
#    include "Runtime/RuntimeLaunchSettings.h"
#    include <fstream>

namespace zen::rc
{
namespace
{
// The full material cache update has the longest cold compile. Start it
// alongside the other cache variants before per-pixel and forward shading.
uint32_t CompileRank(std::string_view name)
{
    return name.starts_with("DiffuseCacheUpdateSP")   ? 0
         : name.starts_with("DiffuseCacheUpdate")     ? 1
         : name.starts_with("PerPixel")               ? 2
         : name.starts_with("ForwardHardwareShadows") ? 3
                                                      : 4;
}

void Timeline(const char* event)
{
    LOGI("Editor timeline {} us={}", event,
         std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
} // namespace

void ViewPipelines::Start(RenderDevice&                device,
                          uint32_t                     workers,
                          bool                         full,
                          bool                         originalOrder,
                          const std::filesystem::path& records)
{
    m_records       = records;
    m_workers       = device.GetRHI().StartPipelineWorkers(workers);
    m_full          = full;
    m_originalOrder = originalOrder;
    LOGI("Pipeline workers={} full={} original_order={}", m_workers, m_full, m_originalOrder);
}

void ViewPipelines::ResolveRecords(RenderDevice& device, RendererServer& server, PipelineBatch& batch)
{
    const RHIGPUInfo&     gpu           = device.GetGPUInfo();
    const GISettings      settings      = server.GetEffectiveGISettings().lighting;
    size_t                configuration = 1;
    util::HashCombine(configuration, gpu.vendorID);
    util::HashCombine(configuration, gpu.deviceID);
    util::HashCombine(configuration, uint32_t(server.GetRequestedRenderOption()));
    util::HashCombine(configuration, settings.GetHardwareFeatureMask());
    util::HashCombine(configuration, settings.UsesReceiverReuse());
    util::HashCombine(configuration, settings.restirSpatial);
    util::HashCombine(configuration, settings.reblur);
    util::HashCombine(configuration, settings.rtShadows);
    RDGContext& context = device.GetRDGContext();
    if (m_configuration != configuration)
    {
        m_configuration = configuration;
        context.SetPipelineWarmupCollection(true, configuration);
    }
    std::ifstream        file(m_records, std::ios::binary | std::ios::ate);
    const std::streamoff length = file ? std::streamoff(file.tellg()) : 0;
    if (length > 0 && length <= kMaxPipelineWarmupBytes)
    {
        HeapVector<uint8_t> bytes(size_t(length), uint8_t(0));
        if (file.seekg(0).read(reinterpret_cast<char*>(bytes.data()), length))
        {
            HeapVector<RHIShader*> shaders;
            for (const HashMap<NameID, ShaderProgram*>::value_type& entry : device.GetShaderProgramManager().GetPrograms())
            {
                shaders.push_back(entry.second->GetShader());
            }
            const PipelineWarmupResult result = context.ImportPipelineWarmup(
                {bytes.data(), bytes.size()}, {shaders.data(), shaders.size()}, configuration, &batch);
            LOGI("Pipeline records status={} resolved={} missing={} unsupported={}", int(result.status), result.resolved,
                 result.missingShaders, result.unsupported);
        }
    }
}

void ViewPipelines::SaveRecords(RenderDevice& device)
{
    HeapVector<uint8_t> bytes;
    if (!m_records.empty() && device.GetRDGContext().ExportPipelineWarmup(bytes) == PipelineWarmupStatus::eSuccess)
    {
        const bool written =
            runtime::WriteRuntimeFileAtomically(m_records, {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
        LOGI("Pipeline records bytes={} saved={}", bytes.size(), written);
    }
}

void ViewPipelines::Cancel(RenderDevice& device)
{
    if (m_active)
    {
        const size_t cancelled = m_batch.Cancel(device.GetRDGContext());
        LOGI("Pipeline batch ready={} outstanding={} failed={} cancelled={} stock={}/{}", m_progress.ready,
             m_progress.total - m_progress.ready - m_progress.failed - cancelled, m_progress.failed, cancelled,
             m_progress.stockReady, m_progress.stock);
        m_progress = {};
        m_active = m_failed = m_readyReported = m_fullReady = false;
    }
}

void ViewPipelines::Update(RenderDevice&     device,
                           RendererServer&   server,
                           Generation        generation,
                           const RenderView* view,
                           bool              rebuilding)
{
    if (!m_active || generation != m_generation || m_hasView != (view != nullptr))
    {
        PipelineBatch next;
        m_progress      = {};
        m_fullReady     = false;
        m_readyReported = false;
        m_failed        = false;
        m_active        = true;
        m_hasView       = view != nullptr;
        m_generation    = generation;
        if (view)
        {
            Timeline("view_prepare");
            m_failed = !server.PrecacheSceneView(*view, nullptr, nullptr, &next);
        }
        if (!m_records.empty() && m_workers > 1 && !rebuilding)
        {
            ResolveRecords(device, server, next);
        }
        const bool gi = server.GetRequestedRenderOption() == RenderOption::eRayTracedGI;
        if (gi)
        {
            const HeapVector<ScenePipelineWarmup> stock =
                GetScenePipelineWarmups(device, server.GetEffectiveGISettings().lighting);
            next.MarkStock();
            for (const ScenePipelineWarmup& request : stock)
            {
                const PipelinePreparationResult result  = request.TryPrepare(device, &next);
                m_failed                               |= m_full && result.status == PipelinePreparationStatus::eFailed;
            }
        }
        next.Prioritize(m_originalOrder ? nullptr : CompileRank);
        m_batch.Replace(device.GetRDGContext(), std::move(next));
        if (gi || view || !m_records.empty())
        {
            Timeline("admission");
        }
    }
    if (!m_failed && (!m_readyReported || m_progress.ready + m_progress.failed < m_progress.total))
    {
        // Fill the workers during startup. Once a view exists, give its
        // required requests priority. The ordered path admits one at a time.
        const size_t background = m_full ? 32u : std::max(1u, view ? std::min(4u, m_workers / 2) : m_workers);
        m_progress              = m_batch.Poll(device.GetRDGContext(), background, m_workers ? 32 : 1);
        m_failed                = m_full && m_progress.stock == 0;
        // A failed background variant must not abort a scripted scene load.
        // Report it for retry once the required view is ready.
        if (!m_full && !m_progress.requiredFailed && !m_progress.RequiredReady())
        {
            m_progress.error.clear();
        }
        if (!m_failed && !m_readyReported && m_progress.RequiredReady())
        {
            m_readyReported = true;
            if (view)
            {
                Timeline("required_ready");
            }
        }
        if (!m_fullReady && m_progress.stock > 0 && m_progress.stockReady == m_progress.stock)
        {
            m_fullReady = true;
            Timeline("full_ready");
            LOGI("Editor startup pipelines ready: {}/{}", m_progress.stockReady, m_progress.stock);
        }
    }
    if (m_failed)
    {
        m_progress.error = "Cannot prepare view or required stock pipeline list";
    }
}
} // namespace zen::rc
#endif
