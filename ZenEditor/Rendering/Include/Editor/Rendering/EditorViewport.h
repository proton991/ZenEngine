#pragma once
#include "ZenRender/Scene/Math.h"
#include "Editor/Model/EditorSelection.h"
#include "Editor/Model/EditorEnvironment.h"
#include "Graphics/RenderCore/SceneRendering.h"
#include "Graphics/RenderCore/ScenePresentation.h"
#include "ZenRender/Renderer/RendererServer.h"
#include "ZenRender/RDG/RDGMetrics.h"

namespace zen::editor
{
struct EditorRenderSnapshot
{
    RHIGPUMemoryStats              memory;
    rc::VoxelGIRuntimeSettings     settings; // As requested (RendererServer::GetRequestedVoxelGISettings).
    rc::RenderOption               requestedMode{rc::RenderOption::ePBR};
    rc::RenderOption               renderedMode{rc::RenderOption::ePBR};
    rc::RenderingStatus            status;
    rc::DebugOutputDescription     debug;
    bool                           lightMarkers{false};
    float                          lightMarkerSize{0.02f};
    bool                           hardwareQueries{false};
    std::string                    rayQueryReason;
    bool                           rayQueriesSupported{false}; // Device capability for the GI tracing tiers.
    bool                           rayTracingPipelineSupported{false};
    bool                           temporalAA{false};
    bool                           temporalAAResolved{false};
    bool                           gpuTimingsEnabled{false};
    HeapVector<rc::RDGNodeMetrics> giPassTimings;
    rc::VoxelGIRuntimeSettings     effectiveSettings; // With the optimal configuration and provider resolved.
};

// A completed GPU surface pick. The stamp is the one supplied with the request; the
// caller decides whether the result still applies.
struct PickResult
{
    NodeId    node;
    PickStamp stamp;
};

// GPU publication of the open scene, its offscreen image, selection overlay, surface
// picking and asset previews. Reads the model and never changes it.
class EditorViewport
{
public:
    EditorViewport(rc::RenderDevice& device, const EditorScene& scene, const EditorSelection& selection, EditorCamera& camera);

    // The application must initialize the device's RendererServer before this service.
    bool Init();

    void Destroy();

    // Scene replacement is a transaction run by the caller: prepare GPU data for a parsed
    // candidate, commit it immediately before the model replaces its scene, then refresh
    // the per-scene resources. Rendering the current scene between prepare and commit is
    // allowed. A failed preparation/commit leaves it active; discard the pending scene
    // before releasing the candidate's CPU data.
    bool PrepareScene(LoadedScene&               candidate,
                      std::string&               error,
                      bool                       streamIndexed = false,
                      const rc::SceneAppearance* appearance    = nullptr);

    bool CommitScene(std::string& error);

    void DiscardScene();

    // Rebuilds previews and cancels picks for the model's current scene.
    void RefreshSceneResources();

    bool Resize(uint32_t width, uint32_t height, bool quantize = true);

    rc::SceneRendering& GetSceneRendering()
    {
        return m_sceneRendering;
    }
    rc::SceneRenderTarget& GetSceneTarget()
    {
        return m_target;
    }

    // Borrowed offscreen scene targets, independent of the native presentation window.
    const rc::RenderView& GetRenderView() const;

    bool HasScene() const;
    bool HasCompletedImage() const
    {
        return m_target.HasCompletedImage();
    }

    // The open scene's GPU data, or null when it has no renderable geometry.
    const rc::RenderScene* GetRenderScene() const;

    // Session settings. Opening a scene fixes how its image sources are leased.
    // Pool changes take effect on the next rendered frame without a reload.
    bool streamTexturesOnOpen{false};
    bool showTextureResidency{false};
    int  GetTexturePoolMiB() const
    {
        return m_texturePoolMiB;
    }
    void SetTexturePoolMiB(int value);

    EditorRenderSnapshot GetSnapshot() const;

    void SetTemporalAAEnabled(bool enabled);

    void SetGPUTimingsEnabled(bool enabled);

    void SetRenderMode(rc::RenderOption mode);

    // Between frames. GI settings apply only when they change or retryResources is set,
    // which also retries latched GPU allocation failures.
    bool ApplyRenderingSettings(const rc::RenderingSettings& settings, bool retryResources, std::string& error);

    const EditorEnvironment& GetEnvironment() const;
    bool                     SetEnvironmentTexture(const std::string& path, std::string& error);

    bool SetEnvironmentLighting(float intensity, float rotationDegrees, bool lighting, bool skybox);

    RHISampler* GetImageSampler() const;

    uint64_t GetTargetRevision() const;

    // Queued requests must still match their scene, camera, target and selection at recording.
    void RequestPick(Vec2 normalized, const PickStamp& stamp);

    // Returns the latest requested result once its readback completes; never waits for the GPU.
    // A newer queued request discards an older in-flight result.
    bool TakePickResult(PickResult& result);

    void BuildOverlays(rc::RenderGraph& graph);

    void OnSubmitted(bool succeeded);

    bool IsPickPending() const;

    // Encoded RGBA8 thumbnail of a listed texture, created when its scene opens.
    // Null for stale IDs and for formats without a CPU preview.
    RHITexture* GetAssetPreview(SceneAssetId id) const;

private:
    void UpdateGPUTimings(const rc::RDGMetricsSnapshot& timings);

    void BuildPick(rc::RenderGraph& graph);

    void BuildBounds(rc::RenderGraph& graph);

    void ReleasePreviews();

    void CreatePreviews();

    rc::RenderDevice&                           m_device;
    bool                                        m_gpuTimingsEnabled{false};
    rc::RDGMetricsOptions                       m_previousMetricsOptions;
    HeapVector<rc::RDGNodeMetrics>              m_giPassTimings;
    const EditorScene&                          m_editorScene;
    const EditorSelection&                      m_selection;
    EditorCamera&                               m_camera;
    int                                         m_texturePoolMiB{4096};
    rc::SceneRendering                          m_sceneRendering;
    rc::SceneRenderTarget                       m_target;
    HeapVector<RHIBuffer*>                      m_boundsBuffers;
    RHISampler*                                 m_pickSampler{nullptr};
    RHISampler*                                 m_materialSampler{nullptr};
    RHISampler*                                 m_imageSampler{nullptr};
    RHIBuffer*                                  m_pickOutput{nullptr};
    RHIBuffer*                                  m_pickReadback{nullptr};
    bool                                        m_pickRequested{false};
    bool                                        m_pickRecorded{false};
    bool                                        m_pickInFlight{false};
    Vec2                                        m_pickPosition{0.0f};
    PickStamp                                   m_requestedStamp;
    PickStamp                                   m_recordedStamp;
    rc::ResourceRetirement                      m_pickRetirement;
    HeapVector<NodeId>                          m_pickNodes;
    HashMap<const sg::Texture*, TexturePreview> m_pendingPreviews;
    HeapVector<RHITexture*>        m_previews;
    uint64_t                       m_previewGeneration{0};
};
} // namespace zen::editor
