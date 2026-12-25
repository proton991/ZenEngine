#include "ZenAsset/Processor/Import.h"
#include "SceneAssetCache.h"
#include "AssetLib/SceneAssetIOInternal.h"
#include "AssetLib/ProcessedSceneIO.h"
#include "ProcessedSourceImport.h"
#include "ZenAsset/Format/Version.h"
#include "ZenAsset/Processor/Write.h"
#include "AssetLib/SceneAssetIO.h"
#include "AssetLib/AssetHash.h"
#include "AssetLib/AssetPaths.h"
#include "ZenFoundation/Utils/ConditionVariable.h"
#include "Utils/Errors.h"
#include "ZenFoundation/Utils/Mutex.h"
#include "ZenFoundation/Utils/ThreadPool.h"
#include <algorithm>
#include <chrono>
#include <filesystem>

namespace zen::asset
{
namespace
{
zenasset::CompressionSettings CacheCompression(bool directory)
{
    return {zenasset::TransportCodec::Zstandard, directory ? 1 : 3, true};
}
zenasset::SceneWriteOptions CacheWriteOptions(bool directory)
{
    zenasset::SceneWriteOptions options;
    options.limits.maxStringBytes = SceneAssetReadLimits{}.maxStringBytes;
    options.compression           = CacheCompression(directory);
    options.directoryLayout       = directory;
    if (directory)
    {
        options.maxImageWorkers = DirectoryImageWorkers;
    }
    return options;
}
std::string CacheKey(const SceneAssetFileMetadata& metadata)
{
    return zenasset::SourceSceneCacheKey(MakeProcessedMetadata(metadata));
}

std::filesystem::path CacheDirectory(const SceneImportRequest& request)
{
    std::filesystem::path directory =
        std::filesystem::u8path(request.cacheDirectory.empty() ? std::string(ZEN_SCENE_CACHE_PATH) : request.cacheDirectory);
    return directory;
}

bool InputCurrent(const SceneAssetFileInput& input, SceneImportControl* control)
{
    AssetFileStamp  stamp;
    AssetDigest     digest  = 0;
    const bool      present = StampAssetFile(input.path, stamp);
    std::error_code error;
    const bool      valid = input.exists ? present && stamp.size == input.size && HashAssetFile(input.path, digest, control)
                                               && digest == input.contentHash
                                         : !present && !std::filesystem::exists(std::filesystem::u8path(input.path), error);
    return valid;
}

// Content decides validity, so edits that keep a file's size and write time are
// still detected. A size change rejects without reading; the remaining files are
// hashed in parallel on the processing pool when one is available.
bool InputsCurrent(const HeapVector<SceneAssetFileInput>& inputs, SceneImportControl* control, ThreadPool<void, uint32_t>* pool)
{
    bool valid = !inputs.empty();
    for (const SceneAssetFileInput& input : inputs)
    {
        AssetFileStamp stamp;
        valid = valid && (!input.exists || (StampAssetFile(input.path, stamp) && stamp.size == input.size));
    }
    HeapVector<std::future<bool>> pending;
    for (size_t index = 0; valid && pool != nullptr && index < inputs.size(); ++index)
    {
        pending.push_back(pool->Push(&InputCurrent, std::cref(inputs[index]), control));
    }
    for (size_t index = 0; valid && pool == nullptr && index < inputs.size(); ++index)
    {
        valid = InputCurrent(inputs[index], control);
    }
    for (std::future<bool>& current : pending)
    {
        valid &= current.get();
    }
    return valid;
}

bool SameLookup(const SceneAssetFileMetadata& metadata, const SceneAssetFileMetadata& lookup)
{
    bool same = !metadata.inputs.empty() && metadata.inputs.front().path == lookup.inputs.front().path;
    if (same)
    {
        SceneAssetFileMetadata identity;
        identity.sourceFormat     = metadata.sourceFormat;
        identity.importerVersion  = metadata.importerVersion;
        identity.processorVersion = metadata.processorVersion;
        identity.settings         = metadata.settings;
        identity.profile          = metadata.profile;
        identity.processing       = metadata.processing;
        identity.inputs           = lookup.inputs;
        same                      = CacheKey(identity) == CacheKey(lookup);
    }
    return same;
}

bool ValidCacheKey(const SceneAssetFileMetadata& metadata)
{
    // Old v3 records included the producer fingerprint and input timestamps.
    // Verify those records with their own stored provenance, never the current build's.
    return !metadata.cacheKey.empty()
        && (metadata.cacheKey == CacheKey(metadata)
            || (zenasset::PackageSchemaVersion == 3 && metadata.cacheKey == SceneAssetCacheKeyForVersion(metadata, 3)));
}

// Older builds used an opaque build-dependent filename. Search only on a missing
// stable entry, inside this model's directory or the flat cache root. The normal
// load path still verifies input hashes and the full package before accepting it.
std::string CacheReadPath(const std::string&            destination,
                          const SceneAssetFileMetadata& lookup,
                          bool                          directory,
                          SceneImportControl*           control)
{
    std::string                 path   = destination;
    const std::filesystem::path target = std::filesystem::u8path(destination);
    std::error_code             error;
    if (!std::filesystem::exists(target, error) && !error)
    {
        const std::string               prefix = directory ? lookup.profile + "-" : "";
        std::filesystem::file_time_type newest = std::filesystem::file_time_type::min();
        for (std::filesystem::directory_iterator it(target.parent_path(), error), end;
             !error && it != end && (!control || !control->IsCancelled()); it.increment(error))
        {
            const std::filesystem::path& file = it->path();
            const std::string            stem = PathToUtf8(file.stem());
            std::error_code              entryError;
            if (file.extension() == ".zenasset" && stem.starts_with(prefix) && stem.size() == prefix.size() + 16
                && stem.find_first_not_of("0123456789abcdef", prefix.size()) == std::string::npos
                && std::filesystem::is_regular_file(it->symlink_status(entryError)))
            {
                const std::filesystem::file_time_type time = it->last_write_time(entryError);
                if (!entryError && time > newest)
                {
                    const SceneAssetFileResult header = ReadSceneAssetMetadata(PathToUtf8(file), control);
                    if (header.status == SceneImportStatus::Success && SameLookup(header.metadata, lookup)
                        && ValidCacheKey(header.metadata))
                    {
                        newest = time;
                        path   = PathToUtf8(file);
                    }
                }
            }
        }
    }
    return path;
}

struct CachePublication
{
    std::string                                       path;
    SceneAssetFileMetadata                            metadata;
    std::shared_ptr<const zenasset::Scene>            asset;
    uint64_t                                          budget{0};
    SharedPtr<SceneImportControl, MultiThreadCounter> control;
    bool                                              forceRecook{false};
    bool                                              directoryLayout{false};
    bool                                              trimAfterReleasingImport{false};
};

struct PublicationControl
{
    SceneImportControl* shutdown;
    SceneImportControl* request;
};

bool PublicationCancelled(void* user)
{
    const PublicationControl& control = *static_cast<const PublicationControl*>(user);
    return control.shutdown->IsCancelled() || (control.request != nullptr && control.request->IsCancelled());
}

zenasset::Status CheckPublicationInputs(SceneAssetFileMetadata& metadata, PublicationControl& control, bool fillHashes)
{
    zenasset::Status status;
    for (SceneAssetFileInput& input : metadata.inputs)
    {
        if (status.Succeeded() && PublicationCancelled(&control))
        {
            status = {zenasset::StatusCode::Cancelled, "Scene cache publication cancelled"};
        }
        if (status.Succeeded())
        {
            bool current = false;
            if (input.exists)
            {
                AssetFileStamp before;
                AssetFileStamp after;
                AssetDigest    digest = 0;
                current               = StampAssetFile(input.path, before) && before.size == input.size
                                     && (!fillHashes || before.modified == input.modified)
                                     && HashAssetFile(input.path, digest, control.shutdown, control.request)
                                     && StampAssetFile(input.path, after) && after == before && (fillHashes || digest == input.contentHash);
                if (current && fillHashes)
                {
                    input.contentHash = digest;
                }
            }
            else
            {
                std::error_code error;
                const bool      exists = std::filesystem::exists(std::filesystem::u8path(input.path), error);
                current                = !error && !exists;
            }
            if (!current || PublicationCancelled(&control))
            {
                status =
                    PublicationCancelled(&control)
                        ? zenasset::Status{zenasset::StatusCode::Cancelled, "Scene cache publication cancelled"}
                        : zenasset::Status{zenasset::StatusCode::SourceUnavailable,
                                           "Scene input changed or cannot be checked before cache publication; recook again: "
                                               + input.path};
            }
        }
    }
    return status;
}

struct PublicationInputs
{
    SceneAssetFileMetadata* metadata;
    PublicationControl*     control;
};

zenasset::Status BeforeCachePublication(void* user)
{
    PublicationInputs& inputs = *static_cast<PublicationInputs*>(user);
    return CheckPublicationInputs(*inputs.metadata, *inputs.control, false);
}

void TrimPublishedCache(const std::string& manifest, bool directory, uint64_t budget)
{
    const std::filesystem::path parent = std::filesystem::u8path(manifest).parent_path();
    const zenasset::Status      cleanup =
        zenasset::TrimSceneDirectoryCache(PathToUtf8(directory ? parent.parent_path() : parent), budget, manifest);
    if (!cleanup.Succeeded())
    {
        LOGW("{}", cleanup.message);
    }
}

// Canonical tool opens publish after loading. Runtime loads and explicit recooks
// await only their own publication. Shutdown cancels pending writes.
class CacheWriter
{
public:
    static CacheWriter& Get()
    {
        static CacheWriter writer;
        return writer;
    }

    ~CacheWriter()
    {
        m_shutdown.Cancel();
    }

    std::future<SceneImportReport> Publish(CachePublication publication)
    {
        {
            LockAuto lock(&m_mutex);
            ++m_pending;
        }
        return m_worker.Push([this, publication = std::move(publication)](uint32_t) mutable { return Run(publication); });
    }

    HeapVector<SceneImportDiagnostic> Wait()
    {
        HeapVector<SceneImportDiagnostic> failures;
        LockAuto                          lock(&m_mutex);
        m_idle.Wait(&m_mutex, [this] { return m_pending == 0; });
        failures = std::move(m_failures);
        return failures;
    }

private:
    SceneImportReport Run(CachePublication& publication)
    {
        const std::chrono::steady_clock::time_point started  = std::chrono::steady_clock::now();
        SceneAssetFileMetadata                      metadata = publication.metadata;
        PublicationControl                          control{&m_shutdown, publication.control.Get()};
        // Directory imports captured the consumed bytes. The package writer checks those
        // hashes immediately before replacing the manifest. Flat imports still need hashes.
        const zenasset::Status freshness =
            publication.directoryLayout ? zenasset::Status{} : CheckPublicationInputs(metadata, control, true);
        const bool             current   = freshness.Succeeded();
        SceneImportReport      written;
        written.status = AdaptProcessedStatus(freshness.code);
        written.error  = freshness.message;
        if (current)
        {
            std::error_code             error;
            const std::filesystem::path path = std::filesystem::u8path(publication.path);
            std::filesystem::create_directories(path.parent_path(), error);
            zenasset::SceneWriteOptions options = CacheWriteOptions(publication.directoryLayout);
            options.metadata                    = MakeProcessedMetadata(metadata);
            options.metadata.cacheKey           = zenasset::SourceSceneCacheKey(options.metadata);
            options.progressUser               = publication.control.Get();
            options.resourceProgress           = &TrackCacheResources;
            options.partProgress               = publication.control ? &TrackCacheTransfer : nullptr;
            PublicationInputs publicationInputs{&metadata, &control};
            if (publication.forceRecook && !publication.directoryLayout)
            {
                // Explicit recooks also validate content after serialization,
                // immediately before the writer replaces the previous package.
                options.publicationUser = &publicationInputs;
                options.beforePublish   = &BeforeCachePublication;
            }
            const zenasset::Cancellation cancellation(&PublicationCancelled, &control);
            const zenasset::Status status = zenasset::WriteScene(publication.path, *publication.asset, options, &cancellation);
            publication.asset.reset();
            written.status                = AdaptProcessedStatus(status.code);
            written.error                 = status.message;
            if (written.status == SceneImportStatus::Success)
            {
                if (!publication.trimAfterReleasingImport)
                {
                    TrimPublishedCache(publication.path, publication.directoryLayout, publication.budget);
                }
                LOGI("Scene cache published: {} ({:.3f} s)", publication.path,
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
            }
        }
        LockAuto lock(&m_mutex);
        if (written.status != SceneImportStatus::Success && written.status != SceneImportStatus::Cancelled)
        {
            const std::string message = "Scene cache could not be saved: " + written.error;
            written.diagnostics.push_back(
                {SceneDiagnosticSeverity::Warning, written.status, metadata.inputs.front().path, publication.path, message});
            if (current)
            {
                LOGW("{}", message);
                if (!publication.forceRecook)
                {
                    m_failures.push_back(written.diagnostics.back());
                }
            }
        }
        --m_pending;
        m_idle.NotifyAll();
        return written;
    }

    SceneImportControl                m_shutdown;
    Mutex                             m_mutex;
    ConditionVariable                 m_idle;
    uint32_t                          m_pending{0};
    HeapVector<SceneImportDiagnostic> m_failures;
    // Declared last: destroyed first, joining the worker before the state above.
    ThreadPool<void, uint32_t> m_worker{1};
};
} // namespace

SceneImportResult ImportSceneWithCache(const SceneImportRequest&                  request,
                                       const SceneImportContext&                  context,
                                       bool&                                      cacheHit,
                                       SharedPtr<SceneAsset, MultiThreadCounter>* runtimeOwner)
{
    SceneImportResult result;
    if (runtimeOwner != nullptr)
    {
        runtimeOwner->Reset();
    }
    cacheHit                            = false;
    const SceneFormatDescriptor* format = FindSceneImportFormat(request.path);
    SceneAssetFileMetadata       lookup;
    std::string                  cachePath;
    AssetFileStamp               sourceStamp;
    std::shared_ptr<const zenasset::Package> previous;
    SceneAssetReadLimits                     readLimits;
    readLimits.readWorkers                  = request.readWorkers;
    const zenasset::Status       validation = ValidateSourceProcessing(request);
    if (!validation.Succeeded())
    {
        SetSceneImportFailure(result, AdaptProcessedStatus(validation.code), request.path, validation.message);
        if (request.control)
        {
            request.control->SetStage(SceneImportStage::Failed);
        }
    }
    if (validation.Succeeded() && request.useCache && format != nullptr
        && (!request.control || !request.control->IsCancelled()))
    {
        if (request.control)
        {
            request.control->SetStage(SceneImportStage::Reading);
        }
        const std::string           source    = AbsoluteUtf8Path(std::filesystem::u8path(request.path));
        const std::filesystem::path directory = CacheDirectory(request);
        if (!source.empty() && !directory.empty() && StampAssetFile(request.path, sourceStamp))
        {
            lookup.sourceFormat    = std::string(format->id);
            lookup.importerVersion = format->importerVersion;
            lookup.processorVersion = zenasset::ProcessorVersion;
            lookup.settings         = request.settings;
            lookup.profile          = request.profile;
            lookup.processing       = request.processing;
            lookup.inputs.push_back({source});
            cachePath = PathToUtf8(directory / (CacheKey(lookup) + ".zenasset"));
            std::string                              readPath = cachePath;
            std::shared_ptr<const zenasset::Package> package;
            if (request.directoryCache)
            {
                const std::string      flatPath = cachePath;
                const zenasset::Status resolved = zenasset::SceneDirectoryManifest(
                    PathToUtf8(directory), source, MakeProcessedMetadata(lookup), CacheCompression(true), cachePath);
                if (!resolved.Succeeded())
                {
                    cachePath.clear();
                    LOGW("Cannot claim scene cache directory: {}", resolved.message);
                }
                else
                {
                    readPath = request.forceRecook ? cachePath : CacheReadPath(cachePath, lookup, true, request.control.Get());
                    const zenasset::SceneReadLimits packageLimits = ProcessedLimits(readLimits);
                    const zenasset::Cancellation  cancellation(&ProcessedOperationCancelled, request.control.Get());
                    const zenasset::PackageResult   current =
                        zenasset::OpenPackage(readPath, packageLimits.package, &cancellation);
                    package = current.package;
                    if (!request.forceRecook && current.status.code == zenasset::StatusCode::SourceUnavailable)
                    {
                        const std::string       flatReadPath = CacheReadPath(flatPath, lookup, false, request.control.Get());
                        zenasset::PackageResult flat =
                            zenasset::OpenPackage(flatReadPath, packageLimits.package, &cancellation);
                        if (flat.status.Succeeded())
                        {
                            const zenasset::SceneMetadataResult old =
                                zenasset::ReadSceneMetadata(*flat.package, {}, &cancellation);
                            const SceneAssetFileMetadata metadata = AdaptProcessedMetadata(old.metadata);
                            if (old.status.Succeeded() && SameLookup(metadata, lookup) && ValidCacheKey(metadata)
                                && InputsCurrent(metadata.inputs, request.control.Get(), context.processing))
                            {
                                zenasset::SceneWriteOptions options;
                                options.directoryLayout = true;
                                options.metadata        = old.metadata;
                                options.compression     = old.metadata.compression;
                                options.limits          = packageLimits;
                                const zenasset::Status migrated =
                                    zenasset::MigrateSceneDirectory(cachePath, flat.package, options, &cancellation);
                                if (migrated.Succeeded())
                                {
                                    flat.package.reset();
                                    const zenasset::Status cleanup = zenasset::TrimSceneDirectoryCache(
                                        PathToUtf8(directory), request.cacheBudgetBytes, cachePath);
                                    if (!cleanup.Succeeded())
                                    {
                                        LOGW("{}", cleanup.message);
                                    }
                                    readPath = cachePath;
                                    package  = zenasset::OpenPackage(readPath, packageLimits.package, &cancellation).package;
                                }
                                else
                                {
                                    LOGW("Scene cache migration failed: {}", migrated.message);
                                }
                            }
                        }
                    }
                }
            }
            else if (!request.forceRecook)
            {
                readPath = CacheReadPath(cachePath, lookup, false, request.control.Get());
            }
            // Metadata inspection avoids allocating stale bulk data. The full
            // reader validates checksum, budgets and semantics before a cache hit.
            SceneAssetFileResult header;
            const bool           canReuseImages = package && !zenasset::HasProcessingOperations(request.processing);
            if ((!request.forceRecook || canReuseImages) && (package || !request.directoryCache))
            {
                header = ReadScenePackage(readPath, readLimits, request.control.Get(), true, nullptr, package);
            }
            const bool compatible = header.status == SceneImportStatus::Success && SameLookup(header.metadata, lookup);
            if (canReuseImages && compatible && !zenasset::HasProcessingOperations(header.metadata.processing))
            {
                previous = package;
            }
            if (!request.forceRecook && compatible && ValidCacheKey(header.metadata)
                && InputsCurrent(header.metadata.inputs, request.control.Get(), context.processing))
            {
                SceneAssetFileResult cached =
                    ReadScenePackage(readPath, readLimits, request.control.Get(), false, runtimeOwner, package);
                if (cached.asset && cached.metadata.cacheKey == header.metadata.cacheKey)
                {
                    result                 = std::move(static_cast<SceneImportResult&>(cached));
                    result.format          = std::string(format->id);
                    result.importerVersion = format->importerVersion;
                    cacheHit               = true;
                    LOGI("Scene source cache hit: {}", request.path);
                    // Eviction removes the least recently used files first.
                    std::error_code touchError;
                    std::filesystem::last_write_time(std::filesystem::u8path(readPath),
                                                     std::filesystem::file_time_type::clock::now(), touchError);
                }
            }
        }
    }
    if (validation.Succeeded() && !cacheHit)
    {
        LOGI("Scene source import: {}", request.path);
        zenasset::SceneWriteOptions options = CacheWriteOptions(request.directoryCache);
        options.metadata                    = MakeProcessedMetadata(lookup);
        options.progressUser                = request.control.Get();
        options.partProgress                = request.control ? &TrackCacheTransfer : nullptr;
        const zenasset::SceneImportImageCache target{cachePath, options};
        const bool streamImages = runtimeOwner && request.directoryCache && !cachePath.empty() && format->id == "gltf"
                               && !zenasset::HasProcessingOperations(request.processing);
        // On a first publication the staged images already pin the final content-addressed parts.
        // Replacing a generation still releases the staged leases for orphan collection before reopening.
        std::error_code manifestError;
        const bool      newStreamedCache =
            streamImages && !std::filesystem::exists(std::filesystem::u8path(cachePath), manifestError) && !manifestError;
        ProcessedSourceResult imported =
            ImportProcessedSource(request, context, std::move(previous), streamImages ? &target : nullptr);
        result                         = std::move(imported.imported);
        if (runtimeOwner != nullptr)
        {
            *runtimeOwner = std::move(imported.runtimeOwner);
        }
        if (result.asset && !cachePath.empty() && (!request.control || !request.control->IsCancelled()))
        {
            SceneAssetFileMetadata metadata  = lookup;
            metadata.inputs.front().size     = sourceStamp.size;
            metadata.inputs.front().modified = sourceStamp.modified;
            metadata.inputs.front().contentHash = imported.processed->sourceContentHash;
            for (const SceneDependency& dependency : result.asset->dependencies)
            {
                metadata.inputs.push_back(dependency);
            }
            metadata.diagnostics   = result.diagnostics;
            const bool runtimeLoad = runtimeOwner != nullptr;
            if ((request.forceRecook || runtimeLoad) && request.control)
            {
                request.control->SetStage(SceneImportStage::SavingCache);
            }
            std::future<SceneImportReport> publication = CacheWriter::Get().Publish(
                {cachePath, std::move(metadata), std::move(imported.processed), request.cacheBudgetBytes, request.control,
                 request.forceRecook, request.directoryCache, streamImages && !newStreamedCache});
            if (request.forceRecook || runtimeLoad)
            {
                const SceneImportReport written = publication.get();
                if (written.status == SceneImportStatus::Success && runtimeLoad && !newStreamedCache)
                {
                    // Release source image leases and importer geometry before reading the
                    // cache. Runtime scenes retain package descriptors, not the full source
                    // texture set or the background writer's imported scene.
                    result = {};
                    runtimeOwner->Reset();
                    if (streamImages)
                    {
                        TrimPublishedCache(cachePath, true, request.cacheBudgetBytes);
                    }
                    SceneAssetFileResult cached =
                        ReadSceneAssetFile(cachePath, readLimits, request.control.Get(), runtimeOwner);
                    result                      = std::move(static_cast<SceneImportResult&>(cached));
                    result.format               = std::string(format->id);
                    result.importerVersion      = format->importerVersion;
                }
                else if (written.status != SceneImportStatus::Success && request.forceRecook)
                {
                    SetSceneImportFailure(result, written.status, request.path, written.error);
                    for (const SceneImportDiagnostic& diagnostic : written.diagnostics)
                    {
                        result.diagnostics.push_back(diagnostic);
                    }
                }
            }
        }
        else if (result.asset && request.forceRecook && (!request.control || !request.control->IsCancelled()))
        {
            SetSceneImportFailure(result, SceneImportStatus::IOError, request.path,
                                  "Cannot determine a cache destination for recooking");
        }
    }
    if (request.control && request.control->IsCancelled())
    {
        SetSceneImportFailure(result, SceneImportStatus::Cancelled, request.path, "Scene load cancelled");
        cacheHit = false;
    }
    if (!result.asset && runtimeOwner != nullptr)
    {
        runtimeOwner->Reset();
    }
    return result;
}

HeapVector<SceneImportDiagnostic> WaitForSceneAssetCacheWrites()
{
    return CacheWriter::Get().Wait();
}
} // namespace zen::asset
