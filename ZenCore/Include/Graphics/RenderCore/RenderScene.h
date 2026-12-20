#pragma once
#include "ZenRender/Scene/SceneResources.h"
#include "ZenRender/Scene/Math.h"
#include "Graphics/RenderCore/TextureManager.h"
#include "ZenRender/Runtime/FrameBufferRing.h"
#include "SceneGraph/Scene.h"
#include "SceneLighting.h"
#include "TransparencySettings.h"
#include "AssetLib/Types.h"
#include "ZenRender/Features/Shared/VoxelGI.h"

namespace zen::sg
{
class Scene;
class Camera;
} // namespace zen::sg

namespace zen::asset
{
struct Vertex;
} // namespace zen::asset

namespace zen::rc
{
struct RenderingLight;

struct SceneData
{
    sg::Scene*           pScene;
    const asset::Vertex* pVertices;
    const uint32_t*      pIndices;
    uint32_t             numVertices;
    uint32_t             numIndices;
    sg::Camera*          pCamera;
    std::string          envTextureName;
    // Empty honors a glTF-authored environment, then envTextureName.
    std::string environmentOverride;
    // Optional transfer from an unpublished LoadedScene. Raw-pointer callers keep copy semantics.
    HeapVector<asset::Vertex>* ownedVertices{nullptr};
    HeapVector<uint32_t>*      ownedIndices{nullptr};
    // other scene data
};

class RenderScene : public SceneResources
{
public:
    uint32_t GetRenderableIndex(uint32_t slot) const override
    {
        return GetRenderableNodes()[slot]->GetRenderableIndex();
    }
    uint32_t GetInstanceCount() const override
    {
        return static_cast<uint32_t>(GetRenderableNodes().size());
    }
    const sg::NodeData& GetInstanceData(uint32_t index) const override
    {
        return GetRenderableNodes()[index]->GetData();
    }
    const void* GetMeshIdentity(uint32_t index) const override
    {
        return GetRenderableNodes()[index]->GetComponent<sg::Mesh>();
    }
    uint32_t GetPrimitiveCount(uint32_t index) const override
    {
        return static_cast<uint32_t>(GetRenderableNodes()[index]->GetComponent<sg::Mesh>()->GetSubMeshes().size());
    }
    ScenePrimitive GetPrimitive(uint32_t index, uint32_t part) const override
    {
        const sg::SubMesh& mesh = *GetRenderableNodes()[index]->GetComponent<sg::Mesh>()->GetSubMeshes()[part];
        return {mesh.topology,
                mesh.GetFirstIndex(),
                mesh.GetIndexCount(),
                mesh.GetMaterial()->index,
                &mesh.GetMaterial()->data,
                mesh.castsShadows,
                mesh.GetAABB().GetCenter()};
    }
    bool GetOpacityBakeInfo(uint64_t& digest, std::string& cache) const override;

    // Check loaded content before narrowing counts or constructing GPU resources.
    // Geometry/index/deformation validity remains the asset loader's contract.
    static std::string GetResourceError(const RHIGPUInfo& gpu, const sg::Scene& scene, uint64_t vertices, uint64_t indices);

    RenderScene(RenderDevice* pRenderDevice, const SceneData& sceneData);

    // Unlike an address, this identity is not reused when a replacement scene occupies
    // the same allocation. Geometry and lighting revisions are local to this identity.
    uint64_t GetIdentity() const override
    {
        return m_identity;
    }

    // False leaves a partially initialized scene that must be destroyed, never published.
    bool Init(const SceneTextureVisitor& visitTexture = {});

    // Allocation and upload admission only; RenderDevice drains uploads before publication.
    bool HasRequiredResources() const;

    // Explicit scene teardown while the device is live, after frame work has drained.
    // Rebind renderers before retiring a scene. Repeated calls are harmless.
    void Destroy();

    void LoadSceneMaterials();

    void LoadSceneTextures(const SceneTextureVisitor& visitTexture = {});

    void PrepareBuffers();

    bool Update() override;
    float    GetWorldUnitsPerMeter() const override
    {
        return m_sceneUnitScale;
    }

    bool SetAnimation(uint32_t animation, bool loop = true);

    bool AdvanceAnimation(float elapsedSeconds);

    bool SetMaterialVariant(int32_t variant);
    void SetNormalMapsEnabled(bool enabled);

    // Scene storage buffers are the newest generation of their FrameBufferRing.
    RHIBuffer* GetUVBuffer() const override;
    uint32_t   GetUVSetCount() const override;
    Vec2       GetVertexUV(uint32_t vertex, uint32_t set) const override;
    // Immutable base-level pixels of the logical texture view, resolved only on demand.
    bool GetTextureContentHash(uint32_t texture, uint64_t& hash) override;

    const Mat4& GetInstanceTransform(uint32_t instance) const override
    {
        return m_nodesData[instance].modelMatrix;
    }

    // The same orientation sign consumed by the raster shaders, including runtime transforms.
    float GetInstanceOrientation(uint32_t instance) const override;

    // Call from the render/main thread between frame recordings. Setters stage one
    // generation; Update commits it before any raster, shadow, or voxel passes.
    // IDs are renderable slots assigned at load; disabling/promoting never compacts them.
    bool SetInstanceClass(uint32_t instance, uint32_t objectClass);

    bool SetInstanceEnabled(uint32_t instance, bool enabled);

    bool SetInstanceTransform(uint32_t instance, const Mat4& worldTransform);

    bool UpdateVertices(uint32_t first, VectorView<const asset::Vertex> vertices);

    // Update factors/UV selection or refer to an already loaded scene texture.
    bool UpdateMaterial(uint32_t material, const sg::MaterialData& data);
    bool SetTransparencySettings(const TransparencySettings& settings);

    // Explicit renderer-world bounds; voxelizers make this box cubic and add one cell of padding.
    bool SetVoxelBounds(const sg::AABB& bounds);

    const sg::AABB& GetVoxelSceneBounds() const override
    {
        return m_voxelBounds;
    }

    // Use for discontinuous transforms/deformation; ordinary animation keeps GI history.

    bool CommitGeometryUpdates();

    uint32_t GetInstanceMask(uint32_t instance) const override;

    // Committed world bounds and shadow-content revisions, indexed by renderable slot.
    // Empty bounds mean disabled or empty geometry. Consumers retain their own last
    // submitted snapshot so skipped or failed frames do not lose previous bounds.
    const HeapVector<ShadowCaster>& GetShadowCasters() const override;

    // Committed bounds in Mesh::GetSubMeshes() order. Stale or missing authored
    // primitive bounds fall back to the committed instance bounds. Staged
    // transforms/deformation cannot change these until geometry uploads commit.
    sg::AABB GetSubMeshWorldBounds(uint32_t instance, uint32_t subMeshIndex) const override;

    // Committed ranges in GetVoxelTriangleBuffer(), indexed by renderable slot.
    // Disabled instances retain their records with mask zero; non-triangle/empty
    // instances have zero count. Material alpha remains a GPU coverage decision.
    const HeapVector<InstanceTriangleRange>& GetInstanceTriangleRanges() const override
    {
        return m_instanceTriangleRanges;
    }

    // Committed triangles per material index, whatever its alpha mode.
    const HeapVector<uint32_t>& GetMaterialTriangleCounts() const override
    {
        return m_materialTriangleCounts;
    }

    uint64_t GetGeometryRevision(uint32_t mask = GI_ALL) const override
    {
        return mask == GI_STATIC ? m_staticRevision : mask == GI_DYNAMIC ? m_dynamicRevision : m_geometryRevision;
    }

    const HeapVector<uint64_t>& GetMaterialRevisions() const
    {
        return m_materialRevisions;
    }

    uint64_t GetSurfaceRevision(uint32_t mask = GI_ALL) const override
    {
        return mask == GI_STATIC ? m_staticSurfaceRevision : mask == GI_DYNAMIC ? m_dynamicSurfaceRevision : m_surfaceRevision;
    }

    const HeapVector<asset::Vertex>& GetVertices() const override
    {
        return m_vertices;
    }

    // True while GetVertices() holds edits not yet committed to GetVertexBuffer().
    bool HasUncommittedVertices() const override
    {
        return m_verticesDirty;
    }

    bool HasUncommittedMaterials() const override
    {
        return m_materialsDirty;
    }

    const HeapVector<uint32_t>& GetIndices() const override
    {
        return m_indices;
    }

    uint64_t GetEnvironmentTextureRevision() const override
    {
        return m_environmentTextureRevision;
    }

    uint64_t GetEnvironmentRevision() const override
    {
        return m_environmentRevision;
    }
    // Engine thread only, between frames. A failed replacement preserves the active
    // environment. Empty restores the scene-authored or engine default environment.
    bool SetEnvironmentTexture(const std::string& path, std::string& error);

    bool SetEnvironmentLighting(float intensity, float rotationDegrees, bool enabled, bool visible);

    bool ValidateEnvironmentLighting(float intensity, float rotationDegrees) const;

    glm::uvec2 GetImportedLightEnclosure(LightId id) const;
    bool       HasLampShades() const
    {
        return !m_importedEnclosures.empty();
    }
    void     SetGIEnclosures(const HeapVector<RenderingLight>& lights, bool includeLampShades);
    bool     IsGIEnclosureDisabled(uint32_t instance, uint32_t material) const override;
    bool     IsRestingDecal(uint32_t instance, uint32_t subMeshIndex) const override;
    bool     IsLightFixture(uint32_t instance, uint32_t subMeshIndex) const override;
    bool     SubMeshCastsShadows(uint32_t instance, uint32_t subMeshIndex, const sg::SubMesh& subMesh) const;
    uint32_t GetRayMeshVariant(uint32_t instance) const override;

    bool ReplaceLights(HeapVector<LightEntry>& entries);

    const CameraLightSettings& GetCameraLight() const override
    {
        return m_cameraLight;
    }
    bool SetCameraLight(const CameraLightSettings& settings);

    uint64_t GetLightingRevision() const override
    {
        return m_lights.GetRevision() + m_cameraLightRevision;
    }

    SceneLights& GetLights()
    {
        return m_lights;
    }

    const SceneLights& GetLights() const override
    {
        return m_lights;
    }

    // Lights imported with the scene; they replace the environment light by default.
    bool HasImportedLights() const
    {
        return !m_importedLightIds.empty();
    }

    RHIBuffer* GetVertexBuffer() const override;

    uint64_t GetVertexGeneration() const override;

    bool HasVertexGeneration(const RHIBuffer* buffer, uint64_t generation) const override;

    RHIBuffer* GetIndexBuffer() const override
    {
        return m_pIndexBuffer;
    }

    // Full-scene triangle records shared by voxelization and software ray queries.
    HeapVector<glm::uvec4> BuildTriangleRecords() const;

    RHIBuffer* GetVoxelTriangleBuffer() const override
    {
        return m_pVoxelTriangleBuffer;
    }

    uint32_t GetVoxelTriangleCount() const override
    {
        return m_voxelTriangleCount;
    }

    RHIBuffer* GetNodesDataSSBO() const override;

    RHIBuffer* GetMaterialsDataSSBO() const override;

    const EnvTexture& GetEnvTexture() const override
    {
        return *m_envTexture;
    }

    const HeapVector<RHITextureView*>& GetSceneTextureViews() const override
    {
        return m_sceneTextures;
    }

    const HeapVector<RHISampler*>& GetSceneSamplers() const override
    {
        return m_sceneSamplers;
    }

    const zen::HeapVector<sg::Node*>& GetRenderableNodes() const
    {
        return m_pScene->GetRenderableNodes();
    }

    const sg::AABB& GetAABB() const override
    {
        return m_pScene->GetAABB();
    }

    const sg::Camera* GetCamera() const;

    const uint8_t* GetCameraUniformData() const override;

    const uint8_t* GetSceneUniformData() const override;

    // The scene data GI and reflection passes bind: each light's intensity is scaled by its indirect intensity
    // (SceneLight::indirectIntensity). Direct lighting binds GetSceneUniformData. Both follow the last Update.
    const uint8_t* GetIndirectSceneUniformData() const override;

    RayTransmissionMode GetRayTransmissionMode() const override;

    const HeapVector<sg::MaterialData>& GetMaterialsData() const override
    {
        return m_materialsData;
    }

private:
    Vec4 MaterialTextureSampling(const sg::MaterialData& material) const;

    bool m_normalMapsEnabled{true};
    // The base and clearcoat normal textures of each material's last source data. Uploaded data
    // drops them while normal maps are disabled; UpdateMaterial callers need not be scene materials.
    struct NormalMapBindings
    {
        int32_t base{-1};
        float   clearcoat{-1};
    };
    HeapVector<NormalMapBindings> m_normalMapBindings;
    // Records the source bindings and applies the normal-map setting. Every write of uploaded
    // material data from source data goes through here.
    void StoreMaterialBindings(size_t material, const sg::MaterialData& source, sg::MaterialData& uploaded);
    void ApplyNormalMapBindings(size_t material, sg::MaterialData& uploaded) const;
    void RefreshTransparency();
    const HeapVector<asset::AlphaMipStatistics>& TextureAlphaStatistics(uint32_t texture, const sg::Texture& source);
    bool HasAreaMask(const sg::MaterialData& material, const HeapVector<sg::Texture*>& sources);
    bool IsNearlyBinaryTexture(uint32_t texture, const sg::TextureTransformData& transform);

    void UpdateAuthoredEnvironment();


    void BuildMeshVertexIndices();

    void MarkVertexChanges(VectorView<const asset::Vertex> vertices, uint32_t first);

    bool RefreshUVCoordinates();

    // Packed so a commit allocates once rather than once per instance.
    struct SubMeshWorldBounds
    {
        HeapVector<sg::AABB>   bounds;
        HeapVector<glm::uvec2> ranges; // First bound and count, indexed by renderable slot.
    };

    struct SubMeshBoundsCheck
    {
        sg::AABB bounds; // The authored bounds this result examined.
        bool     contained{false};
    };

    // Containment depends on vertices and authored bounds, never on poses, so
    // transform-only commits reuse the result instead of walking the indices.
    bool IsSubMeshBoundsValid(const sg::SubMesh& subMesh);

    // glTF has no per-primitive shadow flag, so a lamp's emitting surface is inferred per instance,
    // once per scene: an emissive triangle primitive whose world AABB lies within a tight Euclidean
    // bulb margin of an imported point or spot light. Engines leave such bulb meshes out of shadow
    // casting because the punctual light stands in for them; otherwise a light placed inside its bulb
    // is fully blocked. Records per-(instance, subMeshIndex) entries in m_lightFixtures without
    // mutating shared sg::SubMesh::castsShadows, and returns the fixture instances found.
    uint32_t MarkLightFixtures();
    bool     FindRestingDecals(const SubMeshWorldBounds& bounds, HeapVector<glm::uvec2>& detected) const;
    void     BuildRayMeshVariants();

    bool ComputeGeometryBounds(sg::AABB& bounds, HeapVector<ShadowCaster>& shadowCasters, SubMeshWorldBounds& subMeshBounds);

    HeapVector<glm::uvec4> BuildTriangleRecords(HeapVector<InstanceTriangleRange>& ranges,
                                                HeapVector<uint32_t>&              materialTriangles,
                                                const HeapVector<glm::uvec2>&      decals) const;

    HeapVector<asset::Vertex> m_vertices;

    HeapVector<asset::Vertex> m_bindVertices;

    HeapVector<Vec2> m_uvCoordinates;

    FrameBufferRing m_vertexBuffers;
    FrameBufferRing m_uvBuffers;
    FrameBufferRing m_nodeBuffers;
    FrameBufferRing m_materialBuffers;

    int32_t m_animation{-1};

    float m_animationTime{0.0f};

    bool m_animationLoop{true};

    HeapVector<LightId> m_importedLightIds;
    struct ImportedEnclosure
    {
        LightId    lightId;
        glm::uvec2 surface; // Renderable instance and material.
    };
    HeapVector<ImportedEnclosure> m_importedEnclosures;
    HeapVector<glm::uvec2>        m_disabledGIEnclosures;
    HeapVector<glm::uvec2>        m_restingDecals; // (renderable instance, sub-mesh index).
    HeapVector<uint32_t>          m_rayMeshVariants;
    HeapVector<glm::uvec2>        m_lightFixtures; // (renderable instance, sub-mesh index).
    bool                          m_restingDecalsDirty{false};
    bool                          m_hasBlendCandidates{false};
    HeapVector<uint32_t>          m_indices;
    // Loaded topology is immutable; shared instances reuse one unique vertex list.
    HashMap<const sg::Mesh*, HeapVector<uint32_t>>  m_meshVertexIndices;
    HeapVector<uint32_t>                            m_instanceClasses;
    HeapVector<uint32_t>                            m_instanceEnabled;
    HeapVector<uint32_t>                            m_authoredVisibility;
    HeapVector<ShadowCaster>                        m_shadowCasters;
    SubMeshWorldBounds                              m_subMeshWorldBounds;
    HashMap<const sg::SubMesh*, SubMeshBoundsCheck> m_subMeshBoundsChecks;
    HeapVector<InstanceTriangleRange>               m_instanceTriangleRanges;
    HeapVector<uint32_t>                            m_materialTriangleCounts;
    static constexpr uint8_t                        ShadowVisibilityDirty = 1u;
    static constexpr uint8_t                        ShadowAppearanceDirty = 2u;
    HeapVector<uint8_t>                             m_dirtyShadowInstances;
    HeapVector<uint8_t>                             m_dirtyShadowVertices;
    uint32_t                                        m_dirtyClasses{0};
    uint32_t                                        m_dirtySurfaceClasses{0};
    bool                                            m_materialsDirty{false};
    bool                                            m_verticesDirty{false};
    // Triangle indices, material assignments and instance masks; independent of poses.
    bool           m_triangleRecordsDirty{false};
    bool           m_geometryReady{true};
    uint64_t       m_identity{0};
    uint64_t       m_geometryRevision{1};
    uint64_t       m_staticRevision{1};
    uint64_t       m_dynamicRevision{1};
    uint64_t       m_surfaceRevision{1};
    uint64_t       m_staticSurfaceRevision{1};
    uint64_t       m_dynamicSurfaceRevision{1};
    sg::AABB       m_voxelBounds;
    RenderDevice*  m_pRenderDevice{nullptr};
    TextureManager m_textures;
    sg::Scene*     m_pScene{nullptr};
    sg::Camera*    m_pCamera{nullptr};

    HeapVector<sg::NodeData> m_nodesData;

    HeapVector<uint64_t>         m_materialRevisions;
    HeapVector<sg::MaterialData> m_materialsData;

    SceneUniformData    m_sceneUniformData{};
    SceneUniformData    m_indirectSceneUniformData{};
    SceneLights         m_lights;
    CameraLightSettings m_cameraLight;
    uint64_t            m_cameraLightRevision{0};
    uint64_t            m_environmentRevision{1};
    uint64_t            m_environmentTextureRevision{1};
    float               m_authoredEnvironmentIntensity{1.0f};
    float               m_environmentIntensity{1.0f};
    float               m_sceneUnitScale{1.0f};

    RHIBuffer* m_pIndexBuffer{nullptr};

    RHIBuffer* m_pVoxelTriangleBuffer{nullptr};
    uint32_t   m_voxelTriangleCount{0};

    // Borrowed views; scene destruction retires each unique base image once.
    HeapVector<RHITextureView*>                              m_sceneTextures;
    HeapVector<RHISampler*>                                  m_sceneSamplers;
    HashMap<uint32_t, uint64_t>                              m_textureContentHashes;
    HashMap<uint32_t, HeapVector<asset::AlphaMipStatistics>> m_textureAlphaStatistics;
    TransparencySettings                                     m_transparency;
    bool                                                     m_transparencyDirty{true};
    std::string                                              m_envTextureName;
    std::string                                              m_environmentOverride;
    // Preprocessing jobs retain this address until execution or cancellation.
    UniquePtr<EnvTexture> m_envTexture{MakeUnique<EnvTexture>()};
};
} // namespace zen::rc
