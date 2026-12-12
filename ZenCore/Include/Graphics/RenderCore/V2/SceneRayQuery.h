#pragma once
#include "Math/Math.h"
#include "ZenRHI/RHIAccelerationStructure.h"
#include "Graphics/RenderCore/V2/RenderCoreDefs.h"
#include "ZenRender/RDG/RDGPass.h"
#include "ZenRender/RDG/ResourceRetirement.h"
#include "Graphics/RenderCore/V2/RenderFrameState.h"
#include "Graphics/RenderCore/V2/SceneOpacityMicromap.h"
#include "Graphics/RenderCore/V2/FrameBufferRing.h"

namespace zen::sg
{
class Mesh;
struct MaterialData;
} // namespace zen::sg
namespace zen::rc
{
class RenderScene;
class RenderDevice;
class RenderGraph;

void BindSceneRayGeometry(RDGPassDescBase& pass, RenderDevice& device, RenderScene& scene, bool forwardMaterialBound);

// Whether a surface with this material and largest vertex alpha can ever block a ray.
// RayCandidateAccepted compares the alpha factor times the interpolated vertex alpha times the
// texture alpha (at most one) against the cutoff, or 0.5 for blend. Surfaces that cannot are left
// out of both ray scenes rather than sending every crossing ray to the coverage test.
bool MaterialIsTransmissive(const sg::MaterialData& material);
bool MaterialIsOpaqueRayGeometry(const sg::MaterialData& material);
bool MaterialMayOcclude(const sg::MaterialData& material, float vertexAlpha);

// One full-scene query snapshot. Builds and shader consumers use the same raster
// buffers; publication follows successful graph execution, never command recording.
class SceneRayQuery
{
public:
    // Consecutive in-place refits before a BLAS is rebuilt, bounding BVH quality loss.
    static constexpr uint32_t kMaxRefits = 16;

    explicit SceneRayQuery(RenderDevice* device) : m_device(device) {}

    bool BuildRenderGraph(RenderGraph& graph, RenderScene& scene, uint64_t budgetBytes = 0);
    void BindInputs(RDGPassDescBase& pass, RenderScene& scene, bool forwardMaterialBound = false) const;
    void OnRenderGraphExecuted(RenderFrameResult result);
    void Destroy();

    bool        IsReady() const;
    bool        HasNonOpaqueShadowCasters() const;
    bool        HasNonOpaqueGeometries() const;
    uint64_t    GetGeneration() const;
    uint64_t    GetMemoryBytes() const;
    const char* GetReason() const
    {
        return m_reason;
    }

    // BLAS work recorded by the most recent BuildRenderGraph call.
    struct BuildStatistics
    {
        uint32_t built{0};   // Full builds, including periodic rebuilds of refit structures.
        uint32_t updated{0}; // In-place refits of deformed meshes.
        uint32_t reused{0};  // Unchanged meshes sharing the previous structure.
    };
    const BuildStatistics& GetBuildStatistics() const
    {
        return m_statistics;
    }

private:
    struct MeshBuild
    {
        const sg::Mesh* mesh{nullptr};
        // A mesh's light-fixture primitives get a structure of their own, so their instances
        // can carry ZEN_RAY_MASK_LIGHT_FIXTURE instead of the shadow-caster bit.
        uint32_t                                     enclosureVariant{UINT32_MAX};
        bool                                         lightFixtures{false};
        HeapVector<RHIAccelerationStructureGeometry> geometries;
        HeapVector<SharedPtr<SceneOpacityMicromap>>  micromaps;
        RHIAccelerationStructureBuildSizes           sizes;
        RHIAccelerationStructure*                    structure{nullptr};
        uint32_t                                     metadataOffset{0};
        // Referenced vertex range and a hash of its committed positions. Buffer
        // identity alone cannot detect deformation of persistent scene storage.
        uint32_t vertexBegin{0};
        uint32_t vertexEnd{0};
        uint64_t positionHash{0};
        uint32_t refits{0};
        bool     needsBuild{true};
        bool     update{false}; // In-place refit of `structure`; otherwise a full build.
        bool     hasNonOpaque{false};
    };

    struct Generation
    {
        HeapVector<MeshBuild>                        meshes;
        RHIAccelerationStructure*                    tlas{nullptr};
        HeapVector<RHIAccelerationStructureInstance> instances;
        RHIBuffer*                                   geometryMetadata{nullptr};
        RHIBuffer*                                   instanceMetadata{nullptr};
        uint64_t                                     geometryRevision{0};
        uint64_t                                     surfaceRevision{0};
        uint64_t                                     vertexIdentity{0};
        uint64_t                                     vertexGeneration{0};
        uint64_t                                     indexIdentity{0};
        uint64_t                                     generation{0};
        uint32_t                                     slot{0};
        bool                                         hasNonOpaqueShadowCasters{false};
        bool                                         hasNonOpaqueGeometries{false};
        HeapVector<uint8_t>                          geometryMetadataPayload;
        HeapVector<uint8_t>                          instanceMetadataPayload;
    };

    struct RetiredMemory
    {
        uint64_t           bytes{0};
        ResourceRetirement retirement;
    };

    bool Prepare(RenderScene& scene, uint64_t budgetBytes);
    bool PrepareHitShading(RenderScene& scene, uint64_t budgetBytes);
    bool PrepareMeshes(RenderScene& scene, HeapVector<glm::uvec4>& metadata);
    bool PrepareMesh(RenderScene&            scene,
                     const sg::Mesh&         mesh,
                     uint32_t                variant,
                     bool                    lightFixtures,
                     HeapVector<glm::uvec4>& metadata);
    bool UpdateInput(RHIBuffer*& buffer, HeapVector<uint8_t>& payload, NameID name, uint32_t size, const void* data);
    void RecordBuilds(RenderGraph& graph, RenderScene& scene);
    // Callers bracket releases with GetMemoryBytes()/RetireReleasedMemory().
    void              Release(Generation& generation);
    void              ReleaseGenerations();
    void              Cache(Generation& generation);
    void              RetireReleasedMemory(uint64_t previousBytes);
    const Generation& Current() const;

    RenderDevice* m_device;
    RenderScene*  m_scene{nullptr};
    Generation    m_active;
    Generation    m_pending;
    // An inactive snapshot per frame slot. At least two slots keep preparation
    // from uploading over the committed snapshot, including after a declined frame.
    Generation                m_cached[RenderFrameState::kMaxFramesInFlight];
    HeapVector<RetiredMemory> m_retired;
    // Grow-only build scratch shared by generations; the graph orders its reuse.
    RHIBuffer*      m_scratch{nullptr};
    uint64_t        m_scratchBytes{0};
    uint64_t        m_pendingInstanceBytes{0};
    BuildStatistics m_statistics;
    bool            m_recorded{false};
    const char*     m_reason{"scene_not_ready"};
    FrameBufferRing m_hitVertices;
    FrameBufferRing m_hitMaterials;
    uint64_t        m_hitVertexGeneration{0};
    uint64_t        m_hitSurfaceRevision{0};
    bool            m_hitStreamReady{false};
};
} // namespace zen::rc
