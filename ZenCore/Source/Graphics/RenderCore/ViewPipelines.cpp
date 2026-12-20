#include "Graphics/RenderCore/ViewPipelines.h"
#if defined(ZENRENDER_ENABLE_ASYNC_PIPELINES)
#    include "ZenRender/Renderer/RendererServer.h"
#    include "ZenRender/Renderer/ScenePipelineWarmup.h"
#    include "ZenRender/Runtime/RenderDevice.h"
#    include "ZenRender/Features/GI/VoxelGIRenderer.h"
#    include "Utils/Errors.h"
#    include "Runtime/RuntimeLaunchSettings.h"
#    include <fstream>

namespace zen::rc
{
namespace
{
// The cold editor trace is dominated by the two glossy query programs,
// then world cache shading. Keep original admission order available for A/B.
uint32_t CompileRank(std::string_view name)
{
    const bool glossy = name.starts_with("GlossyBounceQuery") || name.starts_with("GlossyUncoveredQuery");
    return glossy ? 0 : name.starts_with("WorldCacheShade") ? 1 : name.starts_with("ForwardHardwareShadows") ? 2 : 3;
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

void ViewPipelines::ResolveRecords(RenderDevice& device, RendererServer& server)
{
    const RHIGPUInfo&     gpu           = device.GetGPUInfo();
    const VoxelGISettings settings      = server.GetEffectiveVoxelGISettings().cone;
    size_t                configuration = 1;
    util::HashCombine(configuration, gpu.vendorID);
    util::HashCombine(configuration, gpu.deviceID);
    util::HashCombine(configuration, uint32_t(server.GetRequestedRenderOption()));
    util::HashCombine(configuration, settings.GetHardwareFeatureMask());
    util::HashCombine(configuration, settings.screenProbeGI);
    util::HashCombine(configuration, settings.perPixelDiffuse);
    util::HashCombine(configuration, settings.worldRadianceCache);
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
                {bytes.data(), bytes.size()}, {shaders.data(), shaders.size()}, configuration, &m_batch);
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
        m_active = m_failed = m_readyReported = false;
    }
}

void ViewPipelines::Update(RenderDevice&     device,
                           RendererServer&   server,
                           Generation        generation,
                           const RenderView* view,
                           bool              rebuilding)
{
    if (!m_active || generation != m_generation)
    {
        Cancel(device);
        m_fullReady  = false;
        m_active     = true;
        m_generation = generation;
        if (view)
        {
            Timeline("view_prepare");
            m_failed = !server.PrecacheSceneView(*view, nullptr, nullptr, &m_batch);
        }
        if (!m_records.empty() && m_workers > 1 && !rebuilding)
        {
            ResolveRecords(device, server);
        }
        const bool gi = server.GetRequestedRenderOption() == RenderOption::eVoxelGI;
        if (gi && (m_full || (rebuilding && !view)))
        {
            const HeapVector<ScenePipelineWarmup> stock =
                GetScenePipelineWarmups(device, server.GetEffectiveVoxelGISettings().cone);
            m_batch.MarkStock();
            for (const ScenePipelineWarmup& request : stock)
            {
                const PipelinePreparationResult result  = request.TryPrepare(device, &m_batch);
                m_failed                               |= m_full && result.status == PipelinePreparationStatus::eFailed;
            }
        }
        else if (gi)
        {
            LOGI("Pipeline stock list deferred, active view keys tracked separately");
        }
        m_batch.Prioritize(m_originalOrder ? nullptr : CompileRank);
        if (m_full || view || rebuilding || !m_records.empty())
        {
            Timeline("admission");
        }
    }
    if (!m_failed && (!m_readyReported || m_progress.ready + m_progress.failed < m_progress.total))
    {
        // During normal use leave worker capacity for an open or changed view.
        const size_t background = m_full || rebuilding ? 32 : std::min(4u, m_workers / 2);
        m_progress              = m_batch.Poll(device.GetRDGContext(), background, m_workers ? 32 : 1);
        m_failed                = m_full && m_progress.stock != 27;
        if (!m_failed && !m_readyReported && m_progress.RequiredReady())
        {
            m_readyReported = true;
            if (view)
            {
                Timeline("required_ready");
            }
        }
        if (!m_fullReady && m_progress.stockReady == 27)
        {
            m_fullReady = true;
            Timeline("full_ready");
            LOGI("Editor startup pipelines ready: 27/27");
        }
    }
    if (m_failed)
    {
        m_progress.error = "Cannot prepare view or required stock pipeline list";
    }
}
} // namespace zen::rc
#endif
