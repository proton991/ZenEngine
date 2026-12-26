#pragma once
#if defined(ZENRENDER_ENABLE_ASYNC_PIPELINES)
#    include "ZenRender/Pipeline/PipelineBatch.h"
#    include "ZenRender/Scene/RenderView.h"
#    include <filesystem>

namespace zen::rc
{
class RenderDevice;
class RendererServer;

// A host supplies the generation of the scene and its applied settings.
// Keep this object on the render owner and cancel it before device teardown.
class ViewPipelines
{
public:
    struct Generation
    {
        uint64_t scene{};
        uint64_t settings{};
        uint64_t target{};
        uint64_t shaders{};
        uint64_t surfaces{};
        bool     operator==(const Generation&) const = default;
    };

    void Start(RenderDevice& device, uint32_t workers, bool full, bool originalOrder, const std::filesystem::path& records);
    void SaveRecords(RenderDevice& device);
    void Update(RenderDevice& device, RendererServer& server, Generation generation, const RenderView* view, bool rebuilding);
    void Cancel(RenderDevice& device);
    const PipelineProgress& Progress() const
    {
        return m_progress;
    }
    bool Ready() const
    {
        return m_active && !m_failed && m_progress.RequiredReady();
    }
    bool FullReady() const
    {
        return m_fullReady;
    }

private:
    void                  ResolveRecords(RenderDevice& device, RendererServer& server, PipelineBatch& batch);
    PipelineBatch         m_batch;
    std::filesystem::path m_records;
    uint64_t              m_configuration{};
    PipelineProgress      m_progress;
    Generation            m_generation;
    uint32_t              m_workers{};
    bool                  m_active{};
    bool                  m_hasView{};
    bool                  m_full{};
    bool                  m_originalOrder{};
    bool                  m_fullReady{};
    bool                  m_failed{};
    bool                  m_readyReported{};
};
} // namespace zen::rc
#endif
