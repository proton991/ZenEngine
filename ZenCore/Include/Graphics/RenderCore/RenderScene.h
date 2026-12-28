#pragma once
#include "ZenRender/Scene/SceneResources.h"
#include "ZenRender/Scene/Math.h"
#include "Graphics/RenderCore/TextureManager.h"
#include "Graphics/RenderCore/TextureDemand.h"
#include "ZenRender/Runtime/FrameBufferRing.h"
#include "SceneGraph/Scene.h"
#include "SceneLighting.h"
#include "TransparencySettings.h"
#include "AssetLib/Types.h"
#include "ZenRender/Features/Shared/GI.h"

namespace zen::sg
{
class Scene;
class Camera;
} // namespace zen::sg

namespace zen::asset
{
struct Vertex;
struct SceneGeometryPages;
struct LoadedScene;
} // namespace zen::asset

namespace zen::rc
{
struct RenderingLight;
class GeometryStreaming;
class WorldStreaming;

struct WorldStreamingStats
{
    uint64_t   generation{0}, directoryBytes{0}, activeBytes{0}, peakOverlapBytes{0}, manifestReadBytes{0};
    uint32_t   activeCells{0}, activeModels{0}, openedCells{0}, openedModels{0};
    uint32_t   accepted{0}, rejected{0}, failed{0}, queued{0};
    uint32_t   protectedFrames{0}, addedSlots{0}, reusedSlots{0};
    uint32_t   uploadedModels{0}, releasedModels{0};
    uint64_t   modelPoolBytes{0}, modelUsedBytes{0}, modelRetiringBytes{0};
    double     readyMS{0};
    uint64_t   originRevision{0};
    glm::dvec3 renderOriginMeters{0};
};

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
    HeapVector<asset::Vertex>*                                     ownedVertices{nullptr};
    HeapVector<uint32_t>*                                          ownedIndices{nullptr};
    SharedPtr<const asset::SceneGeometryPages, MultiThreadCounter> geometryPages;
    uint64_t                                                       geometryPoolBytes{0};
    // Defer the triangle records until a distance-field build needs them.
    bool                      deferTriangleRecords{false};
    const asset::LoadedScene* worldSource{nullptr};
};

struct GeometryStreamingStats
{
    uint64_t streamCapacityBytes{0};
    uint64_t residentBytes{0};
    uint64_t retiringBytes{0};
    uint64_t triangleBytes{0};
    uint64_t readBytes{0};
    uint64_t uploadedBytes{0};
    uint32_t tracked{0};
    uint32_t residentPages{0};
    uint32_t missingVisible{0};
    uint32_t readJobs{0};
    uint32_t promotions{0};
    uint32_t demotions{0};
    uint32_t cancellations{0};
    uint32_t failures{0};
    uint32_t deferrals{0};
};

struct SceneMipChange
{
    uint32_t                                                logicalIndex{UINT32_MAX};
    uint32_t                                                targetFirstLevel{0};
    SharedPtr<const asset::ImagePixels, MultiThreadCounter> missingLevels;
    uint64_t                                                maxAllocationBytes{UINT64_MAX};
    MaterialMipTransitionResult                             result;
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
    uint64_t GetMeshRevision(uint32_t slot) const override
    {
        return m_meshRevisions.empty() ? 0 : m_meshRevisions[GetRenderableIndex(slot)];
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
    ~RenderScene() override;

    // Unlike an address, this identity is not reused when a replacement scene occupies
    // the same allocation. Geometry and lighting revisions are local to this identity.
    uint64_t GetIdentity() const override
    {
        return m_identity;
    }

    // False leaves a partially initialized scene that must be destroyed, never published.
    bool Init(const SceneTextureVisitor& visitTexture = {}, uint32_t materialMipSkip = 0, bool streamIndexed = false);

    // Allocation and upload admission only; RenderDevice drains uploads before publication.
    bool HasRequiredResources() const;

    // Explicit scene teardown while the device is live, after frame work has drained.
    // Rebind renderers before retiring a scene. Repeated calls are harmless.
    void Destroy();

    void LoadSceneMaterials();

    void LoadSceneTextures(const SceneTextureVisitor& visitTexture    = {},
                           uint32_t                   materialMipSkip = 0,
                           bool                       streamIndexed   = false);

    const HeapVector<uint32_t>& GetStreamableTextureIndices() const
    {
        return m_streamableTextureIndices;
    }

    const MaterialMipSkipStats& GetMaterialMipSkipStats() const
    {
        return m_textures.GetLastMaterialMipSkipStats();
    }

    void PrepareBuffers();

    bool                       Update() override;
    void                       OnViewDispatched(bool submitted, const RHISubmissionTicket& ticket) override;
    const WorldStreamingStats* GetWorldStreamingStats() const;
    // Submit before PrepareViewResources. Extra frusta are consumed once per
    // view tick and never move the current camera or select a player.
    void PrefetchWorldView(const sg::Camera& destination);
    // Override the setup-relative eye with absolute meters for the next
    // world update. The active camera supplies orientation and lens.
    bool     SetWorldEye(const glm::dvec3& meters);
    float    GetWorldUnitsPerMeter() const override
    {
        return m_sceneUnitScale;
    }
    uint64_t GetOriginRevision() const override
    {
        return m_originRevision;
    }
    bool                          PrepareViewResources(uint32_t width, uint32_t height) override;
    bool                          StartTextureStreaming();
    void                          SetTexturePoolBytes(uint64_t bytes);
    bool                          SetGeometryErrorPixels(float pixels);
    const GeometryStreamingStats* GetGeometryStreamingStats() const;
    const TextureStreaming*       GetTextureStreaming() const
    {
        return m_streaming.Get();
    }

    bool SetAnimation(uint32_t animation, bool loop = true);

    bool AdvanceAnimation(float elapsedSeconds);

    bool SetMaterialVariant(int32_t variant);
    void SetNormalMapsEnabled(bool enabled);
    void SetAnisotropicFiltering(bool enabled);

    void SetToneMapping(const ToneMappingSettings& settings)
    {
        m_sceneUniformData.environmentProperties.y = settings.exposureEV;
        m_sceneUniformData.environmentProperties.z = settings.contrast;
        m_sceneUniformData.environmentProperties.w = settings.filmic ? 1.0f : 0.0f;
    }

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
    // generation; Update commits it before raster, shadow and ray tracing passes.
    // IDs are renderable slots assigned at load; disabling/promoting never compacts them.
    bool SetInstanceClass(uint32_t instance, uint32_t objectClass);

    bool SetInstanceEnabled(uint32_t instance, bool enabled);

    bool SetInstanceTransform(uint32_t instance, const Mat4& worldTransform);

    bool UpdateVertices(uint32_t first, VectorView<const asset::Vertex> vertices);

    // Update factors/UV selection or refer to an already loaded scene texture.
    bool UpdateMaterial(uint32_t material, const sg::MaterialData& data);
    bool SetTransparencySettings(const TransparencySettings& settings);

    // Explicit bounds in renderer world space, also used for streaming scale.
    bool SetSceneBounds(const sg::AABB& bounds);

    const sg::AABB& GetSceneBounds() const override
    {
        return m_sceneBounds;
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

    // Committed ranges in GetTriangleRecordBuffer(), indexed by renderable slot.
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
        return m_lights.GetRevision() + m_cameraLightRevision + m_originRevision;
    }

    SceneLights& GetLights()
    {
        return m_lights;
    }

    const SceneLights& GetLights() const override
    {
        return m_frameLights ? *m_frameLights : m_lights;
    }

    // Lights imported with the scene; they replace the environment light by default.
    bool HasImportedLights() const
    {
        return !m_importedLightIds.empty();
    }

    RHIBuffer* GetVertexBuffer() const override;

    uint64_t GetVertexGeneration() const override;

    bool HasVertexGeneration(const RHIBuffer* buffer, uint64_t generation) const override;

    bool RecyclesIndexRanges() const override
    {
        return !m_meshRevisions.empty();
    }
    RHIBuffer* GetIndexBuffer() const override;

    // Full-scene triangle records for distance-field construction.
    HeapVector<glm::uvec4> BuildTriangleRecords() const;

    bool PrepareTriangleRecords() override;

    RHIBuffer* GetTriangleRecordBuffer() const override
    {
        return m_pTriangleRecordBuffer;
    }

    uint32_t GetTriangleRecordCount() const override
    {
        return m_triangleRecordCount;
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

    SceneTextureSlots GetSceneTextureSlots() const override
    {
        return m_sceneTextureSlots;
    }

    // Publishes a new scene-texture view array and explicit physical bindless slot map
    // before frame recording on a loaded scene. Preserves logical indices in m_materialsData.
    // Rejected once texture version ownership is active.
    bool PublishTextureBindings(const HeapVector<RHITextureView*>& views, SceneTextureSlots slots);

    // Opt-in texture version ownership after scene commit on a clean descriptor heap,
    // before the first frame. Called at most once per scene; atomic on failure.
    bool ActivateTextureVersions();

    // Independently prepare disjoint alias groups before frame update. Publish
    // successful changes through one material snapshot per device frame.
    void                        TransitionTextureMips(VectorView<SceneMipChange> changes);
    MaterialMipTransitionResult TransitionTextureMips(
        uint32_t                                                logicalIndex,
        uint32_t                                                targetFirstLevel,
        SharedPtr<const asset::ImagePixels, MultiThreadCounter> missingLevels      = {},
        uint64_t                                                maxAllocationBytes = UINT64_MAX);

    // Releases retired physical texture versions whose snapshots have all been dropped.
    // Safe to call each frame on the render owner thread even when no updates occurred.
    void CollectTextureVersions();

    // Returns true while a retired physical texture with stableId is still retained by RenderScene.
    bool IsTextureVersionRetained(uint64_t stableId) const;

    const HeapVector<RHISampler*>& GetSceneSamplers() const override
    {
        return m_sceneSamplers;
    }

    VectorView<RHISampler* const> GetRasterSamplers() const override
    {
        return m_rasterSamplers;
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
    friend class GeometryStreaming;
    friend class WorldStreaming;
    static bool                 ValidateInstanceTransform(const Mat4& worldTransform, Mat4& normalMatrix);
    UniquePtr<WorldStreaming>   m_worldStreaming;
    HeapVector<uint8_t>         m_worldVisibility;
    void                        MarkVisibilityDirty(uint32_t instance);
    UniquePtr<TextureStreaming> m_streaming;
    UniquePtr<TextureDemand>    m_textureDemand;
    uint64_t                    m_lastDemandFrame{UINT64_MAX};

    struct TextureVersionRecord;
    struct TextureVersionTable;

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
    bool UploadMaterialBuffer(NameID name, const HeapVector<uint32_t>* slots, bool fullUpload = false);
    bool PublishTextureBindingsInternal(const HeapVector<RHITextureView*>& views, SceneTextureSlots slots);
    MaterialMipTransitionResult PrepareTextureChange(SceneMipChange& change);
    bool StageTextureVersion(SceneMipChange& change, TextureVersionTable& table, HeapVector<RHITextureView*>& views);
    void DiscardTextureChange(MaterialMipTransitionResult& result);
    void ReleaseTextureVersions();
    bool AppendModelTextures(sg::Scene& model);
    void RemoveModelTextures(sg::Scene& model);
    const sg::Texture*                           TextureSource(uint32_t index) const;
    HeapVector<sg::Texture*>                     m_textureSources;
    void                                         RefreshTransparency();
    const HeapVector<asset::AlphaMipStatistics>& TextureAlphaStatistics(uint32_t texture, const sg::Texture& source);
    bool HasAreaMask(const sg::MaterialData& material, const HeapVector<sg::Texture*>& sources);
    bool IsNearlyBinaryTexture(uint32_t texture, const sg::TextureTransformData& transform);

    void UpdateAuthoredEnvironment();


    bool        CommitGeometryUpdates(bool pagesOnly);
    void        BuildMeshVertexIndices(const sg::Scene& source, uint32_t firstVertex);
    static void GenerateMissingSmoothTangents(const sg::Scene&            scene,
                                              const HeapVector<uint32_t>& indices,
                                              HeapVector<asset::Vertex>&  vertices);
    bool        StageGeometryRange(uint32_t                         vertex,
                                   uint32_t                         first,
                                   const HeapVector<asset::Vertex>& vertices,
                                   const HeapVector<uint32_t>&      indices,
                                   const HeapVector<Vec2>&          uv);
    void        AppendMaterial(const sg::MaterialData& material);
    RHISampler* SceneSampler(const sg::Sampler& source);
    void        PrepareRasterSamplers();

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
    void     WriteEnclosureRadii(SceneUniformData& indirect) const;
    bool     FindRestingDecals(const SubMeshWorldBounds& bounds, HeapVector<glm::uvec2>& detected) const;
    void     BuildRayMeshVariants();

    bool ComputeGeometryBounds(sg::AABB& bounds, HeapVector<ShadowCaster>& shadowCasters, SubMeshWorldBounds& subMeshBounds);

    bool                   BuildTriangleLayout(HeapVector<InstanceTriangleRange>& ranges,
                                               HeapVector<uint32_t>&              materialTriangles,
                                               uint32_t&                          count,
                                               bool                               pageUpdate = false) const;
    HeapVector<glm::uvec4> BuildTriangleRecords(const HeapVector<glm::uvec2>& decals, uint32_t count) const;
    RHIBuffer*             UploadTriangleRecords(const HeapVector<glm::uvec2>& decals, uint32_t count);

    HeapVector<asset::Vertex> m_vertices;

    HeapVector<asset::Vertex> m_bindVertices;

    HeapVector<Vec2> m_uvCoordinates;

    UniquePtr<GeometryStreaming> m_geometryStreaming;
    HeapVector<uint64_t>         m_meshRevisions;
    uint64_t                     m_pageGeneration{1};
    float                        m_geometryErrorPixels{1.0f};
    FrameBufferRing              m_indexBuffers{true};
    FrameBufferRing              m_vertexBuffers;
    FrameBufferRing              m_uvBuffers{RHIGPUMemoryCategory::eGeometry};
    FrameBufferRing              m_nodeBuffers{RHIGPUMemoryCategory::eGeometry};
    FrameBufferRing              m_materialBuffers;

    int32_t m_animation{-1};

    float m_animationTime{0.0f};

    bool m_animationLoop{true};

    HeapVector<LightId> m_importedLightIds;
    struct ImportedEnclosure
    {
        LightId              lightId;
        glm::uvec2           surface; // Renderable instance and material.
        HeapVector<uint32_t> subMeshes;
    };
    HeapVector<ImportedEnclosure> m_importedEnclosures;
    HeapVector<glm::uvec2>        m_disabledGIEnclosures;
    HeapVector<glm::uvec2>        m_restingDecals; // (renderable instance, sub-mesh index).
    HeapVector<uint32_t>          m_rayMeshVariants;
    HeapVector<glm::uvec2>        m_lightFixtures; // (renderable instance, sub-mesh index).
    bool                          m_restingDecalsDirty{false};
    bool                          m_hasBlendCandidates{false};
    HeapVector<uint32_t>          m_indices;
    // Shared per mesh. Paged scenes retain the fixed prefix list and extend
    // caster bounds with the union of all page levels on transform changes.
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
    sg::AABB       m_sceneBounds;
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
    const SceneLights*  m_frameLights{nullptr};
    uint64_t            m_originRevision{0};
    bool                SetRenderTransform(uint32_t instance, const Mat4& worldTransform);
    CameraLightSettings m_cameraLight;
    uint64_t            m_cameraLightRevision{0};
    uint64_t            m_environmentRevision{1};
    uint64_t            m_environmentTextureRevision{1};
    float               m_authoredEnvironmentIntensity{1.0f};
    float               m_environmentIntensity{1.0f};
    float               m_sceneUnitScale{1.0f};

    bool       m_deferTriangleRecords{false};
    RHIBuffer* m_pTriangleRecordBuffer{nullptr};
    uint32_t   m_triangleRecordCount{0};

    // Borrowed views; scene destruction retires each unique base image once.
    HeapVector<RHITextureView*>                                     m_sceneTextures;
    HeapVector<uint32_t>                                            m_streamableTextureIndices;
    bool                                                            m_streamIndexedTextures{false};
    SceneTextureSlots                                               m_sceneTextureSlots;
    SharedPtr<TextureVersionTable, MultiThreadCounter>              m_textureVersionTable;
    HeapVector<SharedPtr<TextureVersionRecord, MultiThreadCounter>> m_retiredTextureVersions;
    uint64_t                                                        m_lastTextureTransitionFrame{0};
    bool                                                            m_hasTextureTransitionFrame{false};
    HeapVector<RHISampler*>                                         m_sceneSamplers;
    HeapVector<RHISampler*>                                         m_rasterSamplers;
    HashMap<uint32_t, uint64_t>                                     m_textureContentHashes;
    HashMap<uint32_t, HeapVector<asset::AlphaMipStatistics>>        m_textureAlphaStatistics;
    HashMap<int32_t, Vec2>                                          m_constantMetallicRoughness;
    TransparencySettings                                            m_transparency;
    bool                                                            m_transparencyDirty{true};
    std::string                                                     m_envTextureName;
    std::string                                                     m_environmentOverride;
    // Preprocessing jobs retain this address until execution or cancellation.
    UniquePtr<EnvTexture> m_envTexture{MakeUnique<EnvTexture>()};
};
} // namespace zen::rc
