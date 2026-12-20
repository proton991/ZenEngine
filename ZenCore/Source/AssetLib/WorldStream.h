#pragma once
#include "AssetLib/WorldPartition.h"
#include "AssetLib/SceneLoader.h"
#include "AssetLib/SceneAssembly.h"
#include "AssetLib/WorldLanding.h"
#include "ZenAsset/Reader/World.h"
#include "ZenFoundation/Utils/ThreadPool.h"
#include "ZenFoundation/Templates/HashMap.h"
#include <chrono>

namespace zen::asset
{
struct ResidentCell
{
    std::shared_ptr<const zenasset::SceneAssembly> assembly;
    uint64_t                                       bytes{0};
};

struct ResidentModel
{
    std::shared_ptr<const zenasset::Scene>   scene;
    std::shared_ptr<const zenasset::Package> package;
    uint64_t                                 bytes{0};
    uint32_t                                 references{0};
    bool                                     render{false};
    // Borrowed from one of this snapshot's cell assemblies. Rebound on every transition.
    const zenasset::AssemblyModel* definition{nullptr};
};

struct WorldModelUpload
{
    uint32_t               model;
    UniquePtr<LoadedScene> source;
};

struct WorldSnapshot
{
    uint8_t                          Uses(uint32_t cell) const;
    WorldLanding                     landing;
    uint64_t                         generation{0};
    HeapVector<WorldActivation>      selection;
    HashMap<uint32_t, ResidentCell>  cells;
    HashMap<uint32_t, ResidentModel> models;
    uint64_t                         retainedBytes{0};
    uint64_t                         addedBytes{0};
    uint64_t                         addedManifestBytes{0};
    uint32_t                         openedModels{0};
    uint32_t                         openedCells{0};
};

// Single owner. Open once, then update interest on the owner thread. A worker
// only observes the immutable directory and active snapshot until Poll consumes
// its future. Each candidate remains private until all consumers accept it.
class WorldStream
{
public:
    ~WorldStream();
    sys::WorldActors& Actors()
    {
        return m_actors;
    }
    zenasset::Status Open(const std::string& path, uint64_t readerBudget, bool deferIndexedImages = true);
    // Startup only, before any asynchronous request. The host can call this from its load worker.
    zenasset::Status Prime(const WorldInterest& view, const zenasset::Cancellation& cancellation);
    // The initial assembly is complete before the first worker request.
    bool StoreStartupImages(CookedImageCache&& cache)
    {
        const bool startup = m_generation == 1 && !m_baseModels.empty() && !m_read.valid() && !m_ready;
        if (startup)
        {
            m_startupImages = std::move(cache);
        }
        return startup;
    }
    zenasset::Status Request(std::span<const WorldInterest> interests);
    zenasset::Status Poll();
    // After Prime, a newly visible model is prepared exactly once per
    // transition. Take ownership before accepting the matching generation.
    HeapVector<WorldModelUpload> TakeUploads(uint64_t generation);
    // Report a capacity or data failure before rejecting a prepared
    // snapshot. Submission rejection alone remains immediately retryable.
    void DeferFailedRequest();
    bool Resolve(uint64_t generation, bool accepted);

    const zenasset::WorldIndex* Directory() const
    {
        return m_index.world.get();
    }
    const WorldSnapshot& Active() const
    {
        return m_active;
    }
    const WorldSnapshot* Prepared() const
    {
        return m_ready ? &m_prepared : nullptr;
    }
    bool Loading() const
    {
        return m_read.valid();
    }
    uint64_t DirectoryBytes() const
    {
        return m_index.retainedBytes;
    }

private:
    CookedImageCache m_startupImages;
    struct Read
    {
        zenasset::Status status;
        WorldSnapshot    snapshot;
        HeapVector<WorldModelUpload> uploads;
    };
    void Schedule();
    Read LoadRequested(uint64_t generation, const HeapVector<WorldActivation>& selection, sys::WorldTravel travel) const;
    HeapVector<WorldModelUpload> m_uploads;
    HeapVector<uint8_t>          m_baseModels;
    sys::WorldActors          m_actors;
    sys::WorldTravel          m_requestedTravel;
    HeapVector<WorldInterest> m_interests;
    Read                      Load(uint64_t                           generation,
                                   const HeapVector<WorldActivation>& selection,
                                   const zenasset::Cancellation&      cancellation,
                                   sys::WorldTravel                   travel = {}) const;

    std::string                             m_path;
    zenasset::WorldReadResult               m_index;
    zenasset::SceneReadLimits               m_limits;
    WorldSnapshot                           m_active, m_prepared;
    HeapVector<WorldActivation>             m_requested, m_scratch, m_extension;
    std::chrono::steady_clock::time_point   m_retryAfter{};
    std::chrono::milliseconds               m_retryDelay{0};
    bool                                    m_ready{false};
    uint64_t                                m_generation{0};
    std::unique_ptr<SceneImportControl>     m_cancel;
    std::future<Read>                       m_read;
    ThreadPool<void, uint32_t>              m_workers{1};
};
} // namespace zen::asset
