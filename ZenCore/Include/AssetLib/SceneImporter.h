#pragma once
#include "ZenFoundation/Templates/HeapVector.h"
#include "AssetLib/SceneAsset.h"
#include "ZenFoundation/Templates/VectorView.h"
#include "ZenFoundation/Utils/SharedPtr.h"
#include "ZenAsset/Format/Processing.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace zen
{
template <class FuncRetType, class... FuncArgs> class ThreadPool;
}

namespace zen::asset
{
enum class SceneImportStatus
{
    Success,
    InvalidRequest,
    UnsupportedFormat,
    SourceUnavailable,
    InvalidData,
    UnsupportedFeature,
    Cancelled,
    ResourceLimit,
    IOError
};

enum class SceneImportStage
{
    Queued,
    Reading,
    DecodingTextures,
    ProcessingMeshes,
    BakingAnimations,
    AssetReady,
    BuildingScene,
    Complete,
    Failed,
    Cancelled,
    CookingAssets,
    SavingCache,
    ReadingCache,
    ValidatingCache
};

enum class SceneDiagnosticSeverity
{
    Warning,
    Error
};

struct SceneImportDiagnostic
{
    SceneDiagnosticSeverity severity{SceneDiagnosticSeverity::Error};
    SceneImportStatus       status{SceneImportStatus::InvalidData};
    std::string             source;
    std::string             object;
    std::string             message;
};

struct SceneImportFileProgress
{
    uint64_t processedFiles{0};
    uint64_t totalFiles{0};
    bool     totalKnown{false};
};

struct SceneImportCookProgress
{
    uint32_t completedTextures{0};
    uint32_t totalTextures{0};
    double   elapsedSeconds{0};
    uint32_t currentMip{0};
    uint32_t totalMips{0};
    uint32_t normalCheck{0};
};

struct SceneImportCacheProgress
{
    uint64_t completedResources{0};
    uint64_t totalResources{0};
    uint64_t completedBytes{0};
    uint64_t totalBytes{0};
    uint64_t completedImages{0};
    uint64_t totalImages{0};
    bool     geometryComplete{false};
};

// One control per request. Cancellation is cooperative between stages and jobs;
// a source parser or image codec already executing must finish before teardown.
class SceneImportControl
{
public:
    void Cancel()
    {
        m_cancelled.store(true, std::memory_order_release);
    }

    bool IsCancelled() const
    {
        return m_cancelled.load(std::memory_order_acquire);
    }

    SceneImportStage GetStage() const
    {
        return m_stage.load(std::memory_order_acquire);
    }

    void SetStage(SceneImportStage stage)
    {
        m_stage.store(stage, std::memory_order_release);
    }

    SceneImportFileProgress GetFileProgress() const
    {
        const std::lock_guard<std::mutex> lock(m_fileProgressMutex);
        return m_fileProgress;
    }

    void SetFileProgress(SceneImportFileProgress progress)
    {
        const std::lock_guard<std::mutex> lock(m_fileProgressMutex);
        m_fileProgress = progress;
    }

    SceneImportCookProgress GetCookProgress() const
    {
        const std::lock_guard<std::mutex> lock(m_fileProgressMutex);
        return m_cookProgress;
    }

    void SetCookProgress(uint32_t completed, uint32_t total)
    {
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        const std::lock_guard<std::mutex>           lock(m_fileProgressMutex);
        if (completed == 0)
        {
            m_cookStart = now;
        }
        m_cookProgress = {completed, total, std::chrono::duration<double>(now - m_cookStart).count()};
    }

    void SetCookMipProgress(uint32_t mip, uint32_t total, uint32_t check)
    {
        const std::lock_guard<std::mutex> lock(m_fileProgressMutex);
        m_cookProgress.currentMip  = mip;
        m_cookProgress.totalMips   = total;
        m_cookProgress.normalCheck = check;
    }

    SceneImportCacheProgress GetCacheProgress() const
    {
        const std::lock_guard<std::mutex> lock(m_fileProgressMutex);
        return m_cacheProgress;
    }

    void SetCacheResources(uint64_t completed, uint64_t total)
    {
        const std::lock_guard<std::mutex> lock(m_fileProgressMutex);
        m_cacheProgress.completedResources = completed;
        m_cacheProgress.totalResources     = total;
    }
    void SetCacheTransfer(uint64_t bytes, uint64_t total, uint64_t images, uint64_t imageCount, bool geometry)
    {
        const std::lock_guard<std::mutex> lock(m_fileProgressMutex);
        m_cacheProgress.completedBytes   = bytes;
        m_cacheProgress.totalBytes       = total;
        m_cacheProgress.completedImages  = images;
        m_cacheProgress.totalImages      = imageCount;
        m_cacheProgress.geometryComplete = geometry;
    }
    void SetCacheProgress(SceneImportCacheProgress progress)
    {
        const std::lock_guard<std::mutex> lock(m_fileProgressMutex);
        m_cacheProgress = progress;
    }

private:
    std::atomic<bool>                     m_cancelled{false};
    std::atomic<SceneImportStage>         m_stage{SceneImportStage::Queued};
    mutable std::mutex                    m_fileProgressMutex;
    SceneImportFileProgress               m_fileProgress;
    std::chrono::steady_clock::time_point m_cookStart;
    SceneImportCookProgress               m_cookProgress;
    SceneImportCacheProgress              m_cacheProgress;
};

struct SceneImportSettings
{
    // UINT32_MAX selects the source's default scene. Explicit selections are
    // checked by the backend; formats without multiple scenes accept only zero.
    uint32_t sceneIndex{UINT32_MAX};
    // Used by source formats whose curves require conversion to engine tracks.
    AnimationBakeSettings animationBake;
    // Named UV sets in some FBX exports disagree with their material bindings.
    // Compatibility mode uses the mesh's first set with a diagnostic; strict
    // callers can reject such bindings. A mesh without UVs always fails.
    bool fallbackMissingNamedUVSets{true};
};

// Source loaders and the editor share a desktop cook. Leave the processor's
// quality limits and geometry settings intact, including per-image fallback.
inline constexpr zenasset::ProcessingSettings DefaultSourceProcessing{.textures = {.generateMipmaps      = true,
                                                                                   .compressBC7          = true,
                                                                                   .bc7Quality           = 2,
                                                                                   .compressBC5Normals   = true,
                                                                                   .compressBC4Occlusion = true}};

// The render frame is fixed for a world. The camera eye is in render units,
// the center is relative to the authored origin, and radii are in meters.
struct WorldLoadSettings
{
    Vec3     eye{0};
    Vec3     center{0};
    float    scale{1};
    double   radiusMeters{240};
    double   preloadMeters{0};
    double   hysteresisMeters{30};
    uint64_t readerBudgetBytes{2ull << 30};
    // Set to zero for a fixed-origin comparison.
    double rebaseMeters{1024};
    // Only reserved if the directory contains models outside the initial scene.
    uint64_t modelPoolBytes{128ull << 20};
};

struct SceneImportRequest
{
    std::string                                       path;
    SceneImportSettings                               settings;
    SharedPtr<SceneImportControl, MultiThreadCounter> control;
    // LoadSourceScene reuses a validated .zenasset cache when its inputs are unchanged,
    // and after a source import publishes one on a background writer (see
    // WaitForSceneAssetCacheWrites). ImportScene always runs the source importer.
    // An empty directory selects the engine tree's Cache/SceneAssets folder. After
    // each publication, least recently used caches beyond cacheBudgetBytes are removed.
    bool        useCache{true};
    std::string cacheDirectory;
    uint64_t    cacheBudgetBytes{64ull * 1024 * 1024 * 1024};
    // Source normalization is followed by the same cook used for packages.
    zenasset::ProcessingSettings processing{DefaultSourceProcessing};
    std::string                  profile{"desktop"};
    // Source tools bypass a cache hit and await this job's atomic publication.
    // Canonical tool opens keep background publication. Runtime-only opens await
    // publication and reload deferred images before publishing the scene. This intent is not
    // part of content identity. Cancellation after publication cannot undo it.
    bool forceRecook{false};
    // Native runtime hosts can transfer geometry instead of keeping a second
    // canonical asset. Tools retain the historical owning result by default.
    bool     retainCanonicalAsset{true};
    bool     directoryCache{false};
    uint32_t readWorkers{4};
    // Runtime-only native packages. Tools retain strict whole-payload checks.
    bool deferIndexedPayloads{false};
    // Optional native .zengeo files, named for their source model in this directory.
    std::string geometryPageDirectory;
    WorldLoadSettings world;

    void UseReferenceProfile()
    {
        profile    = "reference";
        processing = {};
    }
};

struct SceneImportContext
{
    ThreadPool<void, uint32_t>* processing{nullptr};
};

struct SceneImportReport
{
    std::string                       error;
    SceneImportStatus                 status{SceneImportStatus::InvalidData};
    HeapVector<SceneImportDiagnostic> diagnostics;
    std::string                       format;
    uint32_t                          importerVersion{0};
};

struct SceneImportResult : SceneImportReport
{
    SharedPtr<const SceneAsset, MultiThreadCounter> asset;
};

struct SceneLoadResult;

class ISceneImporter
{
public:
    virtual ~ISceneImporter() = default;

    // Returns owning, format-neutral CPU data. Runtime and GPU construction are separate.
    virtual SceneImportResult Import(const SceneImportRequest& request, const SceneImportContext& context) const = 0;
};

struct SceneFormatDescriptor
{
    std::string_view                   id;
    std::string_view                   displayName;
    VectorView<const std::string_view> extensions;
    uint32_t                           importerVersion{1};
};

// Source dispatch/discovery require linking ZenEngineAssetTools. Descriptors are
// immutable and shared by dispatch, discovery and UI. FindSceneFormat and failure
// helpers remain available in ZenCore for runtime-only package loading.
VectorView<const SceneFormatDescriptor> GetSceneImportFormats();
const SceneFormatDescriptor* FindSceneFormat(const std::string& path, VectorView<const SceneFormatDescriptor> formats);
const SceneFormatDescriptor* FindSceneImportFormat(const std::string& path);
SceneImportResult            ImportScene(const SceneImportRequest& request, const SceneImportContext& context = {});
void                         SetSceneImportFailure(SceneImportResult& result,
                                                   SceneImportStatus  status,
                                                   const std::string& source,
                                                   std::string        message,
                                                   std::string        object = {});
void                         SetSceneImportFailure(SceneLoadResult&   result,
                                                   SceneImportStatus  status,
                                                   const std::string& source,
                                                   std::string        message,
                                                   std::string        object = {});
} // namespace zen::asset
