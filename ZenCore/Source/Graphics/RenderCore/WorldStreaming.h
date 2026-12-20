#pragma once
#include "Graphics/RenderCore/RenderScene.h"
#include "AssetLib/WorldStream.h"
#include "Graphics/RenderCore/StreamingView.h"
#include "Graphics/RenderCore/GeometryPagePool.h"
#include "AssetLib/SceneLoader.h"
#include "ZenRHI/RHICommandListExecutor.h"
#include <chrono>
#include <optional>

namespace zen::rc
{
// All mutations are on the render owner. Until native acceptance the previous
// cell snapshot remains published to other consumers and owns its leases.
class WorldStreaming
{
public:
    WorldStreaming(const asset::LoadedScene& source, RenderScene& scene, asset::GeometryRange prefix, GeometryCapacity room);
    bool BeginView(RenderScene& scene);
    bool SetEye(const glm::dvec3& meters);
    void RecordPosition(uint32_t slot, const Vec3& local)
    {
        m_positions[slot] = m_frame.Absolute(local);
    }
    Vec3 ViewEye(const Vec3& fallback) const
    {
        return m_hasView ? m_eyePosition : fallback;
    }
    const uint8_t* ViewCamera(const uint8_t* fallback) const
    {
        return m_hasView ? reinterpret_cast<const uint8_t*>(&m_cameraData) : fallback;
    }
    Vec3 FromReference(const Vec3& position) const
    {
        return Vec3(glm::dvec3(position) + (m_frame.reference - m_frame.origin) * m_frame.scale);
    }
    ~WorldStreaming()
    {
        m_scene.GetRenderableNodes().resize(m_initialCount);
    }
    bool                       Tick(RenderScene& scene, const StreamingView& view, const Vec3& eye);
    void                       Dispatched(RenderScene& scene, bool submitted, const RHISubmissionTicket& handoff);
    void                       Prefetch(const Mat4& view, const Mat4& projection)
    {
        m_previews.emplace_back(view, projection, 0, 0);
    }
    const WorldStreamingStats& Stats() const
    {
        return m_stats;
    }

private:
    sg::CameraUniformData     m_cameraData;
    Vec3                      m_eyePosition{0};
    bool                      m_hasView{false};
    HeapVector<StreamingView> m_previews;
    GeometryPagePool m_pool;
    asset::WorldFrame         m_frame{};
    HeapVector<glm::dvec3>    m_positions;
    std::optional<glm::dvec3> m_requestedEye;
    sg::AABB                  m_baseBounds;
    SceneLights               m_lights;
    uint64_t                  m_lightRevision{UINT64_MAX};
    bool                      Rebase(RenderScene& scene, const asset::WorldFrame& next);
    struct CellSlots
    {
        HeapVector<uint32_t> indices;
        bool                 published{false};
        bool                 visible{false};
    };
    // The prototype array is immutable after admission. Borrowers are
    // detached before the owning model or its part array can be released.
    struct Part
    {
        const sg::Node*      node;
        uint32_t             source;
        glm::dmat4 local;
        uint64_t             revision{0};
        uint32_t             uses{0};
        HeapVector<uint32_t> free;
    };
    struct AddedNode
    {
        Part*               part;
        UniquePtr<sg::Node> node;
    };
    struct Placement
    {
        uint32_t cell;
        Part*    part;
        Mat4     matrix;
        glm::dvec3 absolute;
    };
    struct Model
    {
        uint32_t             id;
        UniquePtr<sg::Scene> owner;
        GeometryLease        lease;
    };
    bool                                              Admit(RenderScene& scene, asset::WorldModelUpload& upload);
    void                                              ReleaseModels(RenderScene& scene);
    void                                              UpdateMaterials(RenderScene& scene);
    HeapVector<Model>                                 m_models;
    uint32_t                                          m_baseMaterials{UINT32_MAX};
    sg::Mesh                                          m_emptyMesh{"unbound"};
    HeapVector<uint32_t>                              m_emptySlots;
    bool                                              Bind(RenderScene& scene, const asset::WorldSnapshot& snapshot);
    void                                              AddSlot(RenderScene& scene, const Placement& placement);
    sg::Scene&                                        m_scene;
    uint32_t                                          m_initialCount;
    HashMap<std::string, HeapVector<Part>>            m_parts;
    HeapVector<AddedNode>                             m_added;
    void                                              Demand(const StreamingView& view, const Vec3& eye);
    HeapVector<uint8_t>                               m_required;
    Vec3                                              m_previousEye{0}, m_previousForward{0};
    bool Apply(RenderScene& scene, const asset::WorldSnapshot& snapshot, bool provisional);
    void                                              Resolve(RenderScene& scene, bool accepted);
    void                                              RecordSnapshot();
    SharedPtr<asset::WorldStream, MultiThreadCounter> m_stream;
    asset::WorldLoadSettings                          m_view;
    HashMap<uint32_t, CellSlots>                      m_slots;
    uint64_t                                          m_staged{0};
    RHISubmissionTicket                               m_ticket;
    WorldStreamingStats                               m_stats;
    std::chrono::steady_clock::time_point             m_started;
};
} // namespace zen::rc
