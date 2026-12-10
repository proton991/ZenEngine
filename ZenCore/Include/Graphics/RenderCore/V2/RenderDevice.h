#pragma once
#include "Math/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/SpatialTextureSampling.h"
#include "ZenRHI/RHICommon.h"
#include "ZenRHI/RHIFrameState.h"
#include "ZenRHI/RHIResource.h"
#include "Graphics/RenderCore/V2/RenderFrameState.h"
#include "Graphics/RenderCore/V2/PipelineCacheMetrics.h"
#include "Graphics/RenderCore/V2/RenderGraph/RDGPassCompiler.h"
#include "Graphics/RenderCore/V2/StagingUploadQueue.h"
#include "ZenFoundation/Templates/HashMap.h"
#include "ZenFoundation/Templates/HeapVector.h"
#include "ZenFoundation/Templates/LRUCache.h"
#include "ZenFoundation/Templates/SmallVector.h"
#include "ZenFoundation/Templates/ObjectPool.h"
#include "ZenFoundation/Templates/Queue.h"
#include "ZenFoundation/Templates/VectorView.h"
#include "ZenRHI/RHICommandList.h"
#include "RenderGraph/RenderGraph.h"
#include "RenderCoreDefs.h"
#include "ZenFoundation/Utils/UniquePtr.h"
#include "ZenRHI/RHICommandListExecutor.h"
#include "RenderConfig.h"
#include "RenderSubmissionHistory.h"
#include "ResourceRetirement.h"
#include <mutex>
#include <functional>

// The engine's RHI device: RenderDevice publishes its executor here. ZenRHI keeps no process-wide device.
extern zen::DynamicRHI* GDynamicRHI;

namespace zen::sg
{
class Scene;
class Texture;
}

namespace zen::rc
{
// Receives a source binding and its temporary resident view during texture upload.
using SceneTextureVisitor = std::function<void(const sg::Texture&, const sg::Texture&)>;

class RenderDevice;
class RenderGraph;
class RendererServer;
struct RenderingSettings;
class TextureManager;
class SkyboxRenderer;

template <RHICommandContextType Context> struct CommandListPoolPolicy
{
    static RHICommandList* Create()
    {
        return RHICommandList::Create(GDynamicRHI->GetCommandContext(Context));
    }

    static void Reset(RHICommandList* list)
    {
        list->Reset();
    }

    static void Destroy(RHICommandList* list)
    {
        list->Reset();
        ZEN_DELETE(list);
    }
};

struct RenderFrame
{
    HeapVector<RHIBuffer*>   buffersPendingFree;
    HeapVector<RHITexture*>  texturesPendingFree;
    HeapVector<RHIPipeline*> pipelinesPendingFree;
    HeapVector<RHIResource*> resourcesPendingRelease;
    ResourceRetirement       retirement;
    RHISubmissionTicket      submission;
};

struct RenderDeviceFeatures
{
    bool geometryShader{false};
};

// VERIFY_EXPR* entry checks enforce programmer preconditions and abort in Release too.
// Validate asset/user input before calling: initialization, resource identity, buffer sizes
// (including alignment padding), upload ranges and texture-view ranges are caller contracts.
// Null/false/status results describe supported allocation/submission failures; they do not
// make unchecked content valid. Keep content rejection in the loader or renderer boundary.
class RenderDevice : private RHIDestructionListener
{
public:
    explicit RenderDevice(RHIAPIType       APIType,
                          uint32_t         numFrames,
                          RHIExecutionMode executionMode    = RenderConfig::GetInstance().rhiExecutionMode,
                          AsyncComputeMode asyncComputeMode = RenderConfig::GetInstance().asyncComputeMode);

    // Initializes device/graph infrastructure; scene rendering is a separate opt-in.
    void Init(RHIViewport* pMainViewport);

    // Call once during setup, after Init() and shader registration, with or without a native viewport.
    void InitializeRendererServer(const RenderingSettings* initialSettings = nullptr);

    void Destroy();

    // Executes the RDG on the render thread. In threaded mode, success means the RHI executor
    // accepted the recorded frame; poll/flush confirms native submission.
    RenderFrameResult ExecuteRenderGraph(RHIViewport* pViewport, RDGDebugSnapshot* capture = nullptr);

    // Poll ready submissions and recreate pending swapchains before scene update and graph
    // declaration. A presentation viewport without backbuffers joins the pending viewports.
    void PrepareFrame(RHIViewport* presentation = nullptr);
    bool PrecacheFrameGraph();

    bool PollFrameSubmissions(bool wait = false);

    void FlushRHIThread();

    RHIThreadMetrics GetRHIThreadMetrics() const;

    // Render-thread cumulative observations. Poll duration includes confirmation/retirement work.
    uint64_t GetFrameSubmissionWaitNS() const
    {
        return m_frameSubmissionWaitNS;
    }

    uint64_t GetStagedUploadBytes() const
    {
        return m_pUploadQueue != nullptr ? m_pUploadQueue->GetStagedBytes() : 0;
    }

    StagingPoolStatistics GetStagingPoolStatistics() const
    {
        return m_stagingBufferManager.GetStatistics();
    }

    void ResetStagingPoolStatistics()
    {
        m_stagingBufferManager.ResetStatistics();
    }

    const RHIQueueCapabilities& GetQueueCapabilities() const
    {
        return m_queueCapabilities;
    }

    AsyncComputeStatus GetAsyncComputeStatus() const
    {
        return m_asyncComputeStatus;
    }

    AsyncComputeMode GetAsyncComputeMode() const
    {
        return m_asyncComputeMode;
    }

    // Render/main thread only, between frame recordings.
    bool SetAsyncComputeMode(AsyncComputeMode mode);

    bool CanReconfigureResources() const;

    // Drain submissions and release the previous frame graph's borrowed resources.
    bool PrepareForResourceReconfiguration();

    // Drain submissions and immediately free all pooled transient frame-graph allocations.
    bool ReleaseFrameGraphPool();

    // Drain scene users and make the fixed texture/sampler heap slots reusable.
    bool PrepareForSceneReplacement();

    RDGAsyncComputeEligibility ResolveAsyncComputeEligibility(const RenderGraph& graph, const RDGPassNode& node) const;

    // A retirement output permits queued standalone handoff on threaded, timeline-capable backends.
    // Without it, standalone execution waits for native acceptance as before.
    bool ExecuteRenderGraph(RenderGraph& rdg, ResourceRetirement* retirement = nullptr);

    // The caller owns the initial resource reference; no persistent device owner.
    RHIBuffer* CreateBuffer(const RHIBufferCreateInfo& info);

    uint64_t GetBufferAllocationSize(const RHIBufferCreateInfo& info);

    RHITexture* CreateTexture(const RHITextureCreateInfo& info);

    RHICompletionSet GetSubmittedSerials() const;

    // Published completion only; collection and frame boundaries request progress polling.
    RHICompletionSet GetCachedCompletedSerials() const;

    ResourceRetirement CaptureResourceRetirement();

    bool IsResourceRetired(const ResourceRetirement& requirement) const;

    // Copy declarations precede graph compilation/device binding. Use the active
    // RenderDevice's RHI facade for capability validation at declaration time.
    static RHIQueueCopyCapabilities GetQueueCopyCapabilities(RHICommandContextType queue);

    static RHITextureCopyCapabilities GetTextureCopyCapabilities(DataFormat format);

    bool AreSubmissionsBlocked() const
    {
        return m_submissionBlocked || (m_pRHIExecutor != nullptr && m_pRHIExecutor->AreSubmissionsBlocked());
    }

    void InvalidateRDGPassCompilerForResize();

    RenderGraph* GetCurrentFrameRDG() const
    {
        return m_frameRDG.Get();
    }

    void InvalidateExternalTextureState(RHITexture* pTexture);

    void InvalidateExternalBufferState(RHIBuffer* pBuffer);

    RHIRenderingLayout* AcquireRenderingLayout();

    void ReleaseRenderingLayout(RHIRenderingLayout* pLayout);

    void DestroyRenderingLayout(RHIRenderingLayout* pLayout);

    RHITexture* CreateTextureColorRT(const TextureFormat& texFormat, TextureUsageHint usageHint, NameID texName);

    RHITexture* CreateTextureDepthStencilRT(const TextureFormat& texFormat, TextureUsageHint usageHint, NameID texName);

    RHITexture* CreateTextureStorage(const TextureFormat& texFormat, TextureUsageHint usageHint, NameID texName);

    RHITexture* CreateTextureSampled(const TextureFormat& texFormat, TextureUsageHint usageHint, NameID texName);

    RHITexture* CreateTextureDummy(const TextureFormat& texFormat, TextureUsageHint usageHint, NameID texName);

    // Requires a non-null texture and nonempty layer/mip ranges inside its allocation.
    RHITextureView* CreateTextureView(RHITexture* pTexture, const TextureViewFormat& viewFormat, NameID texViewName);

    // RHITexture* GetTextureRDFromHandle(const RHITexture* handle);

    void DestroyTexture(RHITexture* pTexture);

    // Copies the payload into the engine staging queue; graph execution submits it.
    void UpdateTexture(RHITexture*                            texture,
                       VectorView<RHIBufferTextureCopyRegion> regions,
                       uint32_t                               dataSize,
                       const uint8_t*                         data);

    // RHITexture* CreateTexture(const TextureInfo& textureInfo);
    //
    // RHITexture* CreateTextureProxy(const RHITexture* baseTexture,
    //                                       const TextureProxyInfo& proxyInfo);

    // RHITexture* GetBaseTextureForProxy(const RHITexture* handle) const;

    // bool IsProxyTexture(const RHITexture* handle) const;

    RHIBuffer* CreateVertexBuffer(uint32_t dataSize, const uint8_t* pData);

    RHIBuffer* CreateIndexBuffer(uint32_t dataSize, const uint8_t* pData);

    RHIBuffer* CreateUniformBuffer(uint32_t dataSize, const uint8_t* pData, NameID bufferName);

    RHIBuffer* CreateStorageBuffer(uint32_t dataSize, const uint8_t* pData, NameID bufferName);

    RHIBuffer* CreateIndirectBuffer(uint32_t dataSize, const uint8_t* pData, NameID bufferName);

    bool UpdateBuffer(RHIBuffer* pBufferHandle, uint32_t dataSize, const uint8_t* pData, uint32_t offset = 0);

    void DestroyBuffer(RHIBuffer* pBufferHandle);

    bool ResolveStagingFlushAction(StagingFlushAction action, StagingBufferManager* manager = nullptr);

    RHIPipeline* GetOrCreateGfxPipeline(const RHIGfxPipelineStates&                            PSO,
                                        RHIShader*                                             pShader,
                                        const RHIRenderingLayout*                              pRenderingLayout,
                                        const HashMap<uint32_t, RHIShaderSpecializationValue>& specializationConstants);

    RHIPipeline* GetOrCreateComputePipeline(RHIShader* pShader);

    RHIPipeline* GetOrCreateRayTracingPipeline(const RHIRayTracingPipelineCreateInfo& info);

    const PipelineCacheMetrics& GetPipelineCacheMetrics() const
    {
        return m_pipelineMetrics;
    }

    RDGPassCompiler& GetRDGPassCompiler(RHIPipeline* pPipeline)
    {
        return m_rdgPassCompiler;
    }

    RDGMetrics& GetRDGMetrics()
    {
        return m_rdgExecutor.GetMetrics();
    }

    void DeferDestroyPipeline(RHIPipeline* pPipeline);

    // Retire one already-owned reference after submitted work on both queues completes.
    void DeferReleaseResource(RHIResource* resource);

    // Nonblocking retirement sweep, also usable when no new frame is being started.
    void CollectCompletedResources();

    RHIViewport* CreateViewport(zen::RHIWindowHandle pWindow, uint32_t width, uint32_t height, bool enableVSync = true);

    void DestroyViewport(RHIViewport* pViewport);

    void ResizeViewport(RHIViewport* pViewport, uint32_t width, uint32_t height);

    // RHITexture* LoadTexture2D(const std::string& file, bool requireMipmap = false);

    RHITexture* LoadTexture2D(const std::string& file, bool requireMipmap = false);

    void LoadSceneTextures(const sg::Scene*             pScene,
                           HeapVector<RHITextureView*>& outTextures,
                           const SceneTextureVisitor&   visitTexture = {});

    // Main-thread resource setup only. Successful qualification is cached for this
    // device; failed attempts publish no parameters and may be retried.
    bool QualifySpatialTextureSampling();

    Vec4 GetTextureSamplingParameters() const;

    bool LoadTextureEnv(const std::string& file, EnvTexture* pTexture, bool fallbackToBlack = true);

    void LoadSceneEnvironment(const sg::Scene* scene, EnvTexture* environment);

    bool ReleaseSceneTexture(RHITexture* texture);

    void ReleaseSceneEnvironment(EnvTexture* environment);

    RHISampler* CreateSampler(const RHISamplerCreateInfo& samplerInfo);

    // RHITextureSubresourceRange GetTextureSubResourceRange(RHITexture* handle);

    // RHICommandList* GetCurrentCmdList() const
    // {
    //     return m_frames[m_currentFrame].pGfxCmdList;
    // }

    // RHICommandList* GetCurrentDrawCmdList() const
    // {
    //     return m_frames[m_currentFrame].drawCmdList;
    // }

    // Borrowed instance; null until InitializeRendererServer(). Never initializes resources.
    RendererServer* GetRendererServer() const
    {
        return m_pRendererServer;
    }

    void ProcessViewportResize(uint32_t width, uint32_t height);

    void WaitForPreviousFrames();

    void NextFrame();

    void WaitForIdle() const
    {
        GDynamicRHI->WaitDeviceIdle();
    }

    const RHIGPUInfo& GetGPUInfo() const
    {
        return GDynamicRHI->QueryGPUInfo();
    }

    RHIGPUMemoryStats GetGPUMemoryStats() const
    {
        return GDynamicRHI->GetGPUMemoryStats();
    }

private:
    struct PendingSubmission
    {
        RHISubmissionTicket ticket;
        // Selected from GRenderFrameState at dispatch; this frame storage never moves.
        RenderFrame*                      frame{nullptr};
        RHIViewport*                      viewport{nullptr};
        HeapVector<RDGDeferredExtraction> extractions;
        NameID                            graphName;
        uint32_t                          computePassCount{0};
    };

    // Without a pending frame, a viewport is presented synchronously and pPresented, when
    // supplied, receives the outcome.
    RHISubmissionResult SubmitRecordedGraph(RenderGraph&        graph,
                                            RHICommandList&     commands,
                                            RHIViewport*        viewport,
                                            PendingSubmission*  pending,
                                            bool*               pPresented,
                                            ResourceRetirement* retirement);

    bool ExecuteScheduledGraph(RDGExecutor::ExecutionPlan& plan,
                               RHIViewport*                viewport   = nullptr,
                               PendingSubmission*          pending    = nullptr,
                               ResourceRetirement*         retirement = nullptr);

    RHISubmissionResult SubmitRecordedGroups(RenderGraph&                graph,
                                             const RDGSchedule&          schedule,
                                             RenderSubmissionUpdate&     update,
                                             VectorView<RHICommandList*> lists,
                                             RHIViewport*                viewport,
                                             PendingSubmission*          pending,
                                             bool*                       pPresented,
                                             ResourceRetirement*         retirement);

    bool PrepareGraphSubmission(const RenderGraph& graph, RHICommandList& commands, RenderSubmissionUpdate& update);

    bool PrepareScheduledSubmissionHistory(const RenderGraph&      graph,
                                           const RDGSchedule&      schedule,
                                           RenderSubmissionUpdate& update,
                                           bool                    serializeReads = false);

    void LogTransferSubmission(const RenderGraph& graph, RHICommandContextType queue, uint64_t serial);

    void LogAsyncComputeSubmission(NameID graphName, uint32_t computePassCount, const RHIBatchResult& result);

    void CompleteSubmission(PendingSubmission& pending, const RHIBatchResult& result);

    void CollectDestroyedResourceHistory();

    // Runs where the release's cleanup runs (the RHI worker in threaded mode); CollectDestroyedResourceHistory applies
    // the IDs on the render thread.
    void OnResourceDestroyed(uint64_t stableId) override;

    void ProcessDeferredViewportResize();

    bool IsViewportRecreationPending(const RHIViewport* viewport) const;

    void SetViewportRecreationPending(RHIViewport* viewport, bool pending);

    uint32_t GetCurrentFrameSlot() const
    {
        return ToIndex(GRenderFrameState.GetFrameSlot());
    }

    void BeginFrame();

    void EndFrame();

    void AcquireScheduledCmdLists(const RDGSchedule& schedule, HeapVector<RHICommandList*>& lists);

    void ReleaseScheduledCmdLists(VectorView<RHICommandList*> lists);

    void ProcessPendingFreeResources(RenderFrameSlot frameSlot, bool ignoreCompletionGate = false);

    // Waits for the GPU work and retirement of the frame that last used this slot.
    bool WaitForFrameSlot(RenderFrameSlot frameSlot);

    bool ConfigureFrameGraphPool(uint32_t framesInFlight);

    void StampOutgoingFrameSerials();

    bool IsViewportResource(const RHIResource* resource) const;

    RHIBuffer* CreateInitializedBuffer(const RHIBufferCreateInfo& info, uint32_t dataSize, const uint8_t* data, bool padData);

    bool InitializeBufferData(RHIBuffer* buffer, uint32_t dataSize, const uint8_t* data);

    bool UpdateBufferInternal(RHIBuffer* pBufferHandle, uint32_t offset, uint32_t dataSize, const uint8_t* pData);

    // void UpdateTextureOneTime(RHITexture* pTextureHandle,
    //                           const RHIOffset3D& textureSize,
    //                           uint32_t dataSize,
    //                           const uint8_t* pData);

    // void UpdateTextureBatch(RHITexture* pTextureHandle,
    //                         const RHIOffset3D& textureSize,
    //                         const uint8_t* pData);

    // Canonical field values, never raw struct padding or a hash used as identity.
    // Inline storage covers all graphics state plus common specialization overrides.
    struct PipelineKey
    {
        SmallVector<uint32_t, 64 + 20 * MAX_NUM_COLOR_ATTACHMENTS> words;
        size_t                                                     hash{0};

        void AddWord(uint32_t value);

        template <typename T> void Add(T value);

        void AddStencil(const RHIStencilOpState& op);

        void AddAttachment(const RHIRenderTarget& target);

        bool operator==(const PipelineKey& other) const
        {
            return words.size() == other.words.size() && std::equal(words.begin(), words.end(), other.words.begin());
        }
    };
    struct PipelineKeyHasher
    {
        size_t operator()(const PipelineKey& key) const
        {
            return key.hash;
        }
    };
    using PipelineCache = LRUCache<PipelineKey, RHIPipeline*, PipelineKeyHasher>;

    // Consecutive creation failures of one key. The first failure retries on the next request;
    // later ones double a frame delay, so a persistent rejection is not recompiled every frame.
    struct PipelineFailure
    {
        uint32_t consecutive{0};
        uint64_t retryFrame{0};
    };
    using PipelineFailureCache = LRUCache<PipelineKey, PipelineFailure, PipelineKeyHasher>;

    bool IsPipelineRetryDeferred(const PipelineKey& key);

    void RecordPipelineFailure(const PipelineKey& key);

    static PipelineKey MakePipelineKey(RHIShader*                                             shader,
                                       const RHIGfxPipelineStates*                            states    = nullptr,
                                       const RHIRenderingLayout*                              layout    = nullptr,
                                       const HashMap<uint32_t, RHIShaderSpecializationValue>& constants = {});

    static PipelineKey MakePipelineKey(const RHIRayTracingPipelineCreateInfo& info);

    friend struct PipelineCacheTestAccess;
    friend struct RDGSubmissionTestAccess;
    friend struct RDGExecutionPlanTestAccess;

    // The compiler uses its own executor's timing option, including standalone executors.
    RHIPipeline* GetOrCreateGfxPipeline(const RHIGfxPipelineStates&                            states,
                                        RHIShader*                                             shader,
                                        const RHIRenderingLayout*                              layout,
                                        const HashMap<uint32_t, RHIShaderSpecializationValue>& constants,
                                        bool                                                   timed);

    RHIPipeline* GetOrCreateComputePipeline(RHIShader* shader, bool timed);

    RHIPipeline* GetOrCreateRayTracingPipeline(const RHIRayTracingPipelineCreateInfo& info, bool timed);

    template <typename CreateInfo> RHIPipeline* GetOrCreateDispatchPipeline(const CreateInfo& info, bool timed);

    static size_t CalcSamplerHash(const RHISamplerCreateInfo& info);

    size_t PadUniformBufferSize(size_t originalSize);

    size_t PadStorageBufferSize(size_t originalSize);

    const RHIAPIType              m_APIType;
    const uint32_t                m_numFrames;
    const RHIExecutionMode        m_executionMode;
    AsyncComputeMode              m_asyncComputeMode;
    RHIQueueCapabilities          m_queueCapabilities;
    AsyncComputeStatus            m_asyncComputeStatus{AsyncComputeStatus::eDisabled};
    RHICommandListExecutor*       m_pRHIExecutor{nullptr};
    HeapVector<PendingSubmission> m_pendingSubmissions;
    // Render-thread submission history; the graph never queries backend queue progress.
    RenderSubmissionHistory m_submissionHistory;
    std::vector<uint64_t>   m_destroyedResourceIds;
    std::mutex              m_pendingDestroyedMutex;
    std::vector<uint64_t>   m_pendingDestroyedResourceIds;
    // Each viewport waits on its own surface; the others keep presenting.
    HeapVector<RHIViewport*> m_recreateViewports;

#if defined(ZEN_DEBUG)
    uint32_t m_forceRecreationInterval{0};
    uint32_t m_framesSinceRecreation{0};
#endif

    HeapVector<RenderFrame> m_frames;


    ObjectPool<RHICommandList, CommandListPoolPolicy<RHICommandContextType::eGraphics>>     m_graphicsCmdListPool;
    ObjectPool<RHICommandList, CommandListPoolPolicy<RHICommandContextType::eAsyncCompute>> m_computeCmdListPool;
    ObjectPool<RHICommandList, CommandListPoolPolicy<RHICommandContextType::eTransfer>>     m_transferCmdListPool;
    RHICommandList* m_pImmediateTransferCmdList{nullptr};
    bool            m_loggedTransferSubmission{false};
    bool            m_loggedGraphicsTransferSubmission{false};
    bool            m_loggedAsyncComputeSubmission{false};

    StagingBufferManager m_stagingBufferManager;

    StagingUploadQueue* m_pUploadQueue{nullptr};

    RDGExecutor            m_rdgExecutor;
    uint64_t               m_frameSubmissionWaitNS{0};
    RDGPassCompiler        m_rdgPassCompiler;
    UniquePtr<RenderGraph> m_frameRDG;

    RendererServer* m_pRendererServer{nullptr};
    TextureManager* m_pTextureManager{nullptr};

    SpatialTextureRounding m_spatialTextureRounding{SpatialTextureRounding::eUnqualified};

    DeletionQueue m_deletionQueue;

    static constexpr size_t kPipelineCacheCapacity = 256;
    PipelineCache           m_pipelineCache;
    PipelineCacheMetrics    m_pipelineMetrics;

    static constexpr size_t   kFailedPipelineCapacity = 64;
    static constexpr uint32_t kMaxPipelineRetryShift  = 8;
    PipelineFailureCache      m_failedPipelines{kFailedPipelineCapacity};

    HashMap<size_t, RHISampler*> m_samplerCache;

    // HashMap<RHITexture*, RHITexture*> m_textureMap;
    HeapVector<RHIBuffer*> m_buffers;

    HeapVector<RHIViewport*> m_viewports;
    RHIViewport*             m_pMainViewport{nullptr};

    HeapVector<RHIRenderingLayout*> m_renderingLayoutPool;
    HeapVector<GraphicsPass*>       m_gfxPassPool;

    bool m_resolvingStagingFlush{false};
    bool m_frameActive{false};
    bool m_frameWaitFailed{false};
    bool m_submissionBlocked{false};
    // Set on the first device-memory pressure; frames then keep one fewer frame in flight.
    bool m_memoryLimitedFrames{false};

    friend class RDGPassCompiler;
};
} // namespace zen::rc
