#include "AssetLib/SceneLoader.h"
#include "AssetLib/SceneRuntimeBuilder.h"
#include "AssetLib/SceneAssetIO.h"
#include "AssetLib/SceneLoadCompletion.h"
#include "AssetLib/SceneRuntimeBuilderInternal.h"
#include "AssetLib/SceneAssembly.h"
#include "AssetLib/WorldStream.h"
#include "AssetLib/SceneGeometryPages.h"
#include "AssetLib/ProcessedSceneIO.h"
#include "ZenAsset/Format/Version.h"
#include <algorithm>
#include <cmath>
#include <thread>

namespace zen::asset
{
sys::WorldActors* LoadedScene::Actors()
{
    return world ? &world->Actors() : nullptr;
}

static HeapVector<SceneFormatDescriptor> LoadFormats()
{
    HeapVector<SceneFormatDescriptor> formats;
    static constexpr std::string_view extensions[]{".zenasset"};
    formats.push_back(
        {"zenasset", "ZenEngine scenes", VectorView<const std::string_view>(extensions), zenasset::PackageSchemaVersion});
    static constexpr std::string_view assemblyExtensions[]{".zenscene"};
    formats.push_back({"zenscene", "ZenEngine assemblies", VectorView<const std::string_view>(assemblyExtensions),
                       zenasset::PackageSchemaVersion});
    static constexpr std::string_view worldExtensions[]{".zenworld"};
    formats.push_back(
        {"zenworld", "ZenEngine worlds", VectorView<const std::string_view>(worldExtensions), zenasset::PackageSchemaVersion});
    return formats;
}

VectorView<const SceneFormatDescriptor> GetSceneLoadFormats()
{
    static const HeapVector<SceneFormatDescriptor> formats = LoadFormats();
    return VectorView<const SceneFormatDescriptor>(formats.data(), formats.size());
}

const SceneFormatDescriptor* FindSceneLoadFormat(const std::string& path)
{
    return FindSceneFormat(path, GetSceneLoadFormats());
}

std::string GetSceneFileFilterExtensions()
{
    return GetSceneFileFilterExtensions(GetSceneLoadFormats());
}

std::string GetSceneFileFilterExtensions(VectorView<const SceneFormatDescriptor> formats)
{
    std::string result;
    for (const SceneFormatDescriptor& format : formats)
    {
        for (std::string_view extension : format.extensions)
        {
            if (!result.empty())
            {
                result += ';';
            }
            result += extension.substr(1);
        }
    }
    return result;
}

SceneLoadResult LoadScene(const std::string& path, ThreadPool<void, uint32_t>* processing)
{
    return LoadScene(SceneImportRequest{path}, processing);
}

SceneLoadResult LoadScene(const SceneImportRequest& request, ThreadPool<void, uint32_t>*)
{
    SharedPtr<SceneGeometryPages, MultiThreadCounter> pages;
    SharedPtr<WorldStream, MultiThreadCounter>        world;
    const SceneFormatDescriptor*               format = FindSceneLoadFormat(request.path);
    SceneImportResult                          imported;
    SharedPtr<SceneAsset, MultiThreadCounter>  runtimeOwner;
    SharedPtr<SceneAsset, MultiThreadCounter>* handoff = request.retainCanonicalAsset ? nullptr : &runtimeOwner;
    if (request.control && request.control->IsCancelled())
    {
        SetSceneImportFailure(imported, SceneImportStatus::Cancelled, request.path, "Scene load cancelled");
    }
    else if (request.path.empty())
    {
        SetSceneImportFailure(imported, SceneImportStatus::InvalidRequest, request.path, "A scene package path is required");
    }
    else if (format != nullptr)
    {
        SceneAssetReadLimits limits;
        limits.readWorkers          = request.readWorkers;
        limits.deferIndexedPayloads = !request.retainCanonicalAsset && request.deferIndexedPayloads;
        if (!request.geometryPageDirectory.empty())
        {
            pages            = MakeShared<SceneGeometryPages, MultiThreadCounter>();
            pages->directory = request.geometryPageDirectory;
        }
        if (format->id == "zenworld")
        {
            const WorldLoadSettings&     frame = request.world;
            const zenasset::Cancellation cancellation(&ProcessedOperationCancelled, request.control.Get());
            world                   = MakeShared<WorldStream, MultiThreadCounter>();
            zenasset::Status status = world->Open(request.path, frame.readerBudgetBytes, limits.deferIndexedPayloads);
            if (status.Succeeded()
                && (!std::isfinite(frame.scale) || frame.scale <= 0 || !std::isfinite(frame.rebaseMeters)
                    || frame.rebaseMeters < 0 || !std::isfinite(frame.radiusMeters) || frame.radiusMeters < 0
                    || !std::isfinite(frame.preloadMeters) || frame.preloadMeters < 0 || !std::isfinite(frame.hysteresisMeters)
                    || frame.hysteresisMeters < 0 || !std::isfinite(frame.hysteresisMeters + frame.radiusMeters)))
            {
                status = {zenasset::StatusCode::InvalidArgument, "Invalid world scale or activation distances"};
            }
            if (status.Succeeded())
            {
                const glm::dvec3 eye =
                    WorldOrigin(*world->Directory()) + glm::dvec3(frame.center) + glm::dvec3(frame.eye) / double(frame.scale);
                const double initial = std::max(frame.radiusMeters, frame.preloadMeters);
                status               = world->Prime({eye, initial, initial}, cancellation);
            }
            if (status.Succeeded())
            {
                imported =
                    ReadSceneAssemblyAsset(request.path, limits, request.control.Get(), handoff, pages.Get(), world.Get());
            }
            else
            {
                SetSceneImportFailure(imported, AdaptProcessedStatus(status.code), request.path, status.message);
            }
        }
        else if (format->id == "zenscene")
        {
            imported = ReadSceneAssemblyAsset(request.path, limits, request.control.Get(), handoff, pages.Get());
        }
        else if (pages)
        {
            const zenasset::Cancellation    cancellation(&ProcessedOperationCancelled, request.control.Get());
            const zenasset::SceneReadLimits readLimits = ProcessedLimits(limits);
            const zenasset::PackageResult   model      = zenasset::OpenPackage(request.path, readLimits.package, &cancellation);
            zenasset::Status                status     = model.status;
            if (status.Succeeded())
            {
                imported = ReadScenePackage(request.path, limits, request.control.Get(), false, handoff, model.package);
                if (imported.asset)
                {
                    status =
                        pages->AddModel(request.path, model.package->Identity(), *imported.asset, readLimits, cancellation);
                }
            }
            if (!status.Succeeded())
            {
                runtimeOwner.Reset();
                imported.asset.Reset();
                SetSceneImportFailure(imported, AdaptProcessedStatus(status.code), request.path, status.message);
            }
        }
        else
        {
            imported = ReadSceneAssetFile(request.path, limits, request.control.Get(), handoff);
        }
    }
    else
    {
        SetSceneImportFailure(
            imported, SceneImportStatus::UnsupportedFormat, request.path,
            "Runtime loading requires a .zenasset package, .zenscene assembly or .zenworld directory. Source processing is available through AssetTools");
    }
    SceneLoadResult result = CompleteSceneLoad(request, std::move(imported), false, std::move(runtimeOwner));
    if (result.scene && world)
    {
        result.scene->worldSettings       = request.world;
        result.scene->world               = std::move(world);
        result.scene->normalizationScale  = request.world.scale;
        result.scene->normalizationCenter = request.world.center;
    }
    if (result.scene && pages)
    {
        const zenasset::Cancellation cancellation(&ProcessedOperationCancelled, request.control.Get());
        const zenasset::Status status = pages->PrepareFallbacks(*result.scene,cancellation);
        if (status.Succeeded())
        {
            result.scene->geometryPages = std::move(pages);
        }
        else
        {
            result.scene.Reset();
            result.asset.Reset();
            SetSceneImportFailure(result,AdaptProcessedStatus(status.code),request.path,status.message);
        }
    }
    return result;
}

SceneLoadResult CompleteSceneLoad(const SceneImportRequest&                 request,
                                  SceneImportResult                         imported,
                                  bool                                      cacheHit,
                                  SharedPtr<SceneAsset, MultiThreadCounter> runtimeOwner)
{
    SceneLoadResult result;
    if (imported.asset)
    {
        // ImportScene and the internal reader validate before returning an asset.
        if (runtimeOwner)
        {
            imported.asset.Reset();
            result = BuildConsumedSceneRuntime(std::move(runtimeOwner), request.control.Get());
        }
        else
        {
            result = BuildValidatedSceneRuntime(imported.asset, request.control.Get());
        }
        // Failed and cancelled builds return neither a scene nor its asset.
        if (result.scene && request.retainCanonicalAsset)
        {
            result.asset = std::move(imported.asset);
        }
        result.format          = std::move(imported.format);
        result.importerVersion = imported.importerVersion;
        for (SceneImportDiagnostic& diagnostic : imported.diagnostics)
        {
            result.diagnostics.push_back(std::move(diagnostic));
        }
    }
    else
    {
        static_cast<SceneImportReport&>(result) = std::move(static_cast<SceneImportReport&>(imported));
    }
    if (request.control && request.control->IsCancelled() && result.status != SceneImportStatus::Cancelled)
    {
        SetSceneImportFailure(result, SceneImportStatus::Cancelled, request.path, "Scene load cancelled");
    }
    if (request.control)
    {
        request.control->SetStage(result.status == SceneImportStatus::Success     ? SceneImportStage::Complete
                                  : result.status == SceneImportStatus::Cancelled ? SceneImportStage::Cancelled
                                                                                  : SceneImportStage::Failed);
    }
    if (result.scene)
    {
        result.cacheHit    = cacheHit;
        result.scene->path = request.path;
        const float extent = result.scene->scene->GetAABB().GetMaxExtent();
        if (std::isfinite(extent) && extent > 1e-6f)
        {
            result.scene->normalizationCenter = result.scene->scene->GetAABB().GetCenter();
            result.scene->normalizationScale  = 1.0f / extent;
        }
    }
    return result;
}

SceneLoader::SceneLoader(uint32_t concurrentLoads, uint32_t processingThreads) :
    m_processing(processingThreads == 0 ? std::max(1u, std::thread::hardware_concurrency()) : processingThreads),
    m_imports(std::max(1u, concurrentLoads))
{}

std::future<SceneLoadResult> SceneLoader::LoadAsync(std::string path)
{
    return LoadAsync(SceneImportRequest{std::move(path)});
}

std::future<SceneLoadResult> SceneLoader::LoadAsync(SceneImportRequest request)
{
    SceneLoadResult (*load)(const SceneImportRequest&, ThreadPool<void, uint32_t>*) = &LoadScene;
    return m_imports.Push(load, std::move(request), &m_processing);
}
} // namespace zen::asset
