#include "ZenRender/Scene/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/RenderScene.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "ZenRender/Features/RendererUtils.h"
#include "SceneGraph/Texture.h"
#include "SceneGraph/Camera.h"
#include "SceneGraph/Light.h"
#include "Graphics/RenderCore/RenderingSettings.h"
#include "AssetLib/SurfaceGeometry.h"
#include "SceneGraph/SceneAnimation.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>

namespace zen::rc
{
namespace
{
// Scene defaults are identity samples in their material slots. Publish the
// existing absent-texture sentinel so all lighting paths can skip the fetch.
int MaterialMapIndex(int index, const sg::Texture* fallback)
{
    return index >= 0 && fallback != nullptr && static_cast<uint32_t>(index) == fallback->index ? -1 : index;
}

std::string EnvironmentPath(const std::string& file)
{
    const std::filesystem::path path = std::filesystem::u8path(ZEN_TEXTURE_PATH) / std::filesystem::u8path(file);
    const std::u8string         utf8 = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

void GenerateMissingSmoothTangents(const sg::Scene&            scene,
                                   const HeapVector<uint32_t>& indices,
                                   HeapVector<asset::Vertex>&  vertices)
{
    bool anyMissingTangent = false;
    for (const asset::Vertex& vertex : vertices)
    {
        if (!asset::HasAuthoredTangent(vertex))
        {
            anyMissingTangent = true;
            break;
        }
    }
    if (anyMissingTangent)
    {
        const HeapVector<sg::VertexTextureCoordinates>& extraUVs = scene.GetAssetData().vertexTexCoords;
        HeapVector<Vec2>                                uvScratch;
        int32_t                                         cachedTexSet = -1;
        for (const sg::Mesh* mesh : scene.GetComponents<sg::Mesh>())
        {
            for (const sg::SubMesh* subMesh : mesh->GetSubMeshes())
            {
                if (subMesh != nullptr && subMesh->topology == sg::MeshTopology::Triangles && subMesh->GetIndexCount() >= 3u
                    && subMesh->GetMaterial() != nullptr)
                {
                    const sg::MaterialData& mat      = subMesh->GetMaterial()->data;
                    const bool              needsTan = mat.normalTexIndex >= 0 || mat.featureTextures[6].properties.x >= 0.0f
                                                    || mat.iridescenceAnisotropy.z > 0.0f;
                    if (needsTan)
                    {
                        const int32_t             texSet = mat.normalTexIndex >= 0 ? mat.normalTexSet : mat.bcTexSet;
                        asset::TangentUVTransform uvTransform;
                        if (mat.normalTexIndex >= 0)
                        {
                            uvTransform.row0 = mat.textureTransforms[2].row0;
                            uvTransform.row1 = mat.textureTransforms[2].row1;
                        }
                        VectorView<const Vec2> uvView;
                        if (texSet > 0)
                        {
                            if (cachedTexSet != texSet)
                            {
                                uvScratch.resize(vertices.size());
                                for (size_t vertex = 0; vertex < vertices.size(); ++vertex)
                                {
                                    Vec2 uv = texSet == 1 ? vertices[vertex].uv1 : vertices[vertex].uv0;
                                    if (texSet >= 2 && vertex < extraUVs.size()
                                        && static_cast<size_t>(texSet) < extraUVs[vertex].size())
                                    {
                                        uv = extraUVs[vertex][static_cast<size_t>(texSet)];
                                    }
                                    uvScratch[vertex] = uv;
                                }
                                cachedTexSet = texSet;
                            }
                            uvView = MakeVecView(uvScratch);
                        }
                        asset::GenerateSmoothTangents(vertices, indices, subMesh->GetFirstIndex(), subMesh->GetIndexCount(),
                                                      uvView, uvTransform);
                    }
                }
            }
        }
    }
}
} // namespace

RenderScene::RenderScene(RenderDevice* pRenderDevice, const SceneData& sceneData) :
    m_pRenderDevice(pRenderDevice),
    m_textures(pRenderDevice, pRenderDevice->GetUploadQueue()),
    m_pScene(sceneData.pScene),
    m_pCamera(sceneData.pCamera),
    m_envTextureName(sceneData.envTextureName.empty() ? "papermill.ktx" : sceneData.envTextureName),
    m_environmentOverride(sceneData.environmentOverride)
{
    static std::atomic<uint64_t> nextIdentity{1};
    m_identity = nextIdentity.fetch_add(1, std::memory_order_relaxed);

    // Stop before changing the scene or allocating anything if the global heaps cannot bind it.
    const std::string capacityError = GetSceneBindlessCapacityError(m_pRenderDevice->GetGPUInfo().bindlessHeapCapacities,
                                                                    m_pScene->GetComponents<sg::Texture>().size(),
                                                                    m_pScene->GetComponents<sg::Sampler>().size());

    VERIFY_EXPR_MSG_F(capacityError.empty(), "{}", capacityError);

    m_sceneUnitScale = m_pScene->GetAssetData().unitScale;

    m_vertices = sceneData.ownedVertices != nullptr ? std::move(*sceneData.ownedVertices)
                                                    : HeapVector<asset::Vertex>(sceneData.pVertices, sceneData.numVertices);

    m_indices  = sceneData.ownedIndices != nullptr ? std::move(*sceneData.ownedIndices)
                                                   : HeapVector<uint32_t>(sceneData.pIndices, sceneData.numIndices);

    // Static scenes already supply their final vertices. Retaining another bind
    // copy and reapplying an empty deformation list duplicates large assemblies.
    if (!m_pScene->GetAssetData().deformations.empty())
    {
        m_bindVertices = m_pScene->GetAssetData().bindVertices.empty() ? m_vertices : m_pScene->GetAssetData().bindVertices;
        GenerateMissingSmoothTangents(*m_pScene, m_indices, m_bindVertices);
        if (!sg::ApplySceneDeformations(*m_pScene, MakeVecView(m_bindVertices), m_vertices))
        {
            VERIFY_EXPR_MSG_F(false, "Invalid scene deformation payload");
        }
    }
    else
    {
        GenerateMissingSmoothTangents(*m_pScene, m_indices, m_vertices);
        m_pScene->UpdateAABB();
    }

    const HeapVector<SceneLight> lights  = BuildSceneLights(*m_pScene);
    const HeapVector<sg::Light*> sources = m_pScene->GetComponents<sg::Light>();
    for (size_t index = 0; index < sources.size(); ++index)
    {
        const LightId id = m_lights.Add(lights[index]);
        m_importedLightIds.push_back(id);
        const sg::Light* light = sources[index];
        if (light->enclosure.x != UINT32_MAX)
        {
            for (const sg::Node* node : m_pScene->GetRenderableNodes())
            {
                if (node->GetIndex() == light->enclosure.x)
                {
                    m_importedEnclosures.push_back({id, {node->GetRenderableIndex(), light->enclosure.y}});
                    break;
                }
            }
        }
    }

    BuildMeshVertexIndices();

    const bool animated    = !m_pScene->GetAssetData().animations.empty();

    m_instanceClasses      = HeapVector<uint32_t>(m_pScene->GetRenderableCount(), animated ? GI_DYNAMIC : GI_STATIC);

    m_instanceEnabled      = HeapVector<uint32_t>(m_pScene->GetRenderableCount(), 1);

    m_authoredVisibility   = HeapVector<uint32_t>(m_pScene->GetRenderableCount(), 1);

    m_dirtyShadowInstances = HeapVector<uint8_t>(m_pScene->GetRenderableCount(), 0);

    m_dirtyShadowVertices  = HeapVector<uint8_t>(m_vertices.size(), 0);

    for (const sg::Node* node : m_pScene->GetRenderableNodes())
    {
        m_authoredVisibility[node->GetRenderableIndex()] = node->IsVisible() ? 1 : 0;
    }

    m_animation     = animated ? 0 : -1;

    size_t uvStride = 2;

    for (const sg::VertexTextureCoordinates& sets : m_pScene->GetAssetData().vertexTexCoords)
    {
        uvStride = std::max(uvStride, sets.size());
    }

    m_uvCoordinates      = HeapVector<Vec2>(1 + m_vertices.size() * uvStride, Vec2(0));

    m_uvCoordinates[0].x = static_cast<float>(uvStride);

    for (size_t vertex = 0; vertex < m_vertices.size(); ++vertex)
    {
        m_uvCoordinates[1 + vertex * uvStride] = m_vertices[vertex].uv0;

        m_uvCoordinates[2 + vertex * uvStride] = m_vertices[vertex].uv1;

        if (vertex < m_pScene->GetAssetData().vertexTexCoords.size())
        {
            const sg::VertexTextureCoordinates& sets = m_pScene->GetAssetData().vertexTexCoords[vertex];

            for (size_t set = 0; set < sets.size(); ++set)
            {
                m_uvCoordinates[1 + vertex * uvStride + set] = sets[set];
            }
        }
    }

    m_uvBuffers.Update(*m_pRenderDevice, m_uvCoordinates.data(), static_cast<uint32_t>(sizeof(Vec2) * m_uvCoordinates.size()),
                       "scene_uv_coordinates");

    m_nodesData.reserve(m_pScene->GetRenderableCount());

    for (const sg::Node* pNode : m_pScene->GetRenderableNodes())
    {
        m_nodesData.emplace_back(pNode->GetData());
    }

    m_voxelBounds = m_pScene->GetAABB();

    sg::AABB bounds;

    HeapVector<ShadowCaster> shadowCasters;
    SubMeshWorldBounds       subMeshBounds;

    m_geometryReady = ComputeGeometryBounds(bounds, shadowCasters, subMeshBounds);

    if (m_geometryReady)
    {
        m_shadowCasters      = std::move(shadowCasters);
        m_subMeshWorldBounds = std::move(subMeshBounds);
    }

    const uint32_t fixtures = MarkLightFixtures();
    BuildRayMeshVariants();
    if (fixtures != 0)
    {
        LOGI("Light fixtures: {} emissive surfaces around imported lights cast no shadows", fixtures);
    }

    const asset::Vertex emptyVertex{};

    const uint32_t emptyIndex = 0;

    m_vertexBuffers.Update(*m_pRenderDevice, m_vertices.empty() ? &emptyVertex : m_vertices.data(),
                           std::max(sceneData.numVertices, 1u) * sizeof(asset::Vertex), "scene_vertices", true);

    m_pIndexBuffer = m_pRenderDevice->CreateIndexBuffer(
        std::max(sceneData.numIndices, 1u) * sizeof(uint32_t),
        reinterpret_cast<const uint8_t*>(m_indices.empty() ? &emptyIndex : m_indices.data()));
}

bool RenderScene::Init(const SceneTextureVisitor& visitTexture)
{
    bool valid = true;
    for (const sg::Texture* texture : m_pScene->GetComponents<sg::Texture>())
    {
        if (texture->GetAtlasRegion() != asset::ImageRegion{})
        {
            valid = m_textures.QualifySpatialTextureSampling();
            break;
        }
    }
    if (valid)
    {
        LoadSceneMaterials();
        LoadSceneTextures(visitTexture);
        RefreshTransparency();
        if (m_geometryReady)
        {
            m_hasBlendCandidates = FindRestingDecals(m_subMeshWorldBounds, m_restingDecals);
            BuildRayMeshVariants();
        }
        PrepareBuffers();
        valid = HasRequiredResources();
    }
    return valid;
}

void RenderScene::LoadSceneMaterials()
{
    const zen::HeapVector<sg::Material*> sgMaterials = m_pScene->GetComponents<sg::Material>();

    m_materialsData.clear();
    m_normalMapBindings.clear();

    m_materialsData.reserve(sgMaterials.size());
    m_normalMapBindings.resize(sgMaterials.size());
    m_materialRevisions = HeapVector<uint64_t>(sgMaterials.size(), m_surfaceRevision);

    for (const sg::Material* pMat : sgMaterials)
    {
        m_materialsData.emplace_back(pMat->data);
        StoreMaterialBindings(m_materialsData.size() - 1, pMat->data, m_materialsData.back());
        m_materialsData.back().textureSampling = MaterialTextureSampling(pMat->data);

        const double attenuationDistance       = static_cast<double>(pMat->data.volumeIridescence.y) * m_sceneUnitScale;

        m_materialsData.back().volumeIridescence.y =
            attenuationDistance > std::numeric_limits<float>::max() ? 0.0f : static_cast<float>(attenuationDistance);
    }
}

// Encode the feature textures referenced by this material. Zero is reserved for
// externally supplied GPU records that lack this optional acceleration data.
Vec4 RenderScene::MaterialTextureSampling(const sg::MaterialData& material) const
{
    uint32_t mask = 0;
    for (uint32_t slot = 0; slot < std::size(material.featureTextures); ++slot)
    {
        if (material.featureTextures[slot].properties.x >= 0.0f)
        {
            mask |= 1u << slot;
        }
    }
    Vec4 sampling = m_textures.GetTextureSamplingParameters();
    sampling.w    = static_cast<float>(mask + 1u);
    return sampling;
}

void RenderScene::LoadSceneTextures(const SceneTextureVisitor& visitTexture)
{
    m_textureContentHashes.clear();
    m_textureAlphaStatistics.clear();
    m_transparencyDirty = true;
    for (const sg::Sampler* source : m_pScene->GetComponents<sg::Sampler>())
    {
        RHISamplerCreateInfo info = RHISamplerCreateInfo::CreateLinearRepeat();

        info.minFilter            = static_cast<RHISamplerFilter>(source->minFilter);

        info.magFilter            = static_cast<RHISamplerFilter>(source->magFilter);

        info.mipFilter            = static_cast<RHISamplerFilter>(source->mipFilter);

        info.repeatU              = static_cast<RHISamplerRepeatMode>(source->wrapS);

        info.repeatV              = static_cast<RHISamplerRepeatMode>(source->wrapT);

        info.maxLod               = source->useMipmaps ? 1e20f : 0.0f;

        m_sceneSamplers.push_back(m_pRenderDevice->CreateSampler(info));
    }

    m_textures.LoadSceneTextures(m_pScene, m_sceneTextures, visitTexture);

    // environment texture
    const sg::SceneAssetData& data = m_pScene->GetAssetData();

    if (m_environmentOverride.empty() && data.imageBasedLight >= 0
        && static_cast<size_t>(data.imageBasedLight) < data.imageBasedLights.size())
    {
        LOGI("Scene environment source: package");
        m_textures.LoadSceneEnvironment(m_pScene, m_envTexture.Get());

        UpdateAuthoredEnvironment();
    }
    else
    {
        m_textures.LoadTextureEnv(EnvironmentPath(m_environmentOverride.empty() ? m_envTextureName : m_environmentOverride),
                                  m_envTexture.Get(), m_environmentOverride.empty());
    }
}

bool RenderScene::SetEnvironmentTexture(const std::string& path, std::string& error)
{
    error.clear();

    UniquePtr<EnvTexture> candidate = MakeUnique<EnvTexture>();

    bool valid                      = m_pRenderDevice->PrepareForResourceReconfiguration();

    if (valid)
    {
        const sg::SceneAssetData& data = m_pScene->GetAssetData();

        if (path.empty() && data.imageBasedLight >= 0
            && static_cast<size_t>(data.imageBasedLight) < data.imageBasedLights.size())
        {
            m_textures.LoadSceneEnvironment(m_pScene, candidate.Get());
        }
        else
        {
            m_textures.LoadTextureEnv(EnvironmentPath(path.empty() ? m_envTextureName : path), candidate.Get(), false);
        }

        valid = candidate->IsComplete();
    }

    // Drain candidate uploads even on partial failure. Reset bindings only when
    // publishing a complete replacement; no frame can observe mixed resources.
    const bool drained =
        valid ? m_pRenderDevice->PrepareForSceneReplacement() : m_pRenderDevice->PrepareForResourceReconfiguration();

    valid = valid && drained;

    if (valid)
    {
        m_envTexture.Swap(candidate);

        m_environmentOverride                      = path;

        m_authoredEnvironmentIntensity             = 1.0f;

        m_sceneUniformData.environment.x           = m_environmentIntensity;

        m_sceneUniformData.environmentOrientation  = Vec4(0, 0, 0, 1);

        m_sceneUniformData.environmentProperties.x = 0.0f;

        UpdateAuthoredEnvironment();

        ++m_environmentTextureRevision;
        ++m_environmentRevision;
    }
    else
    {
        error =
            "Could not load the environment. Use a 2:1 HDR panorama (up to 8K), or an RGBA16F/32F KTX/DDS cubemap. The previous environment remains active.";
    }

    m_textures.ReleaseSceneEnvironment(candidate.Get());

    return valid;
}

void RenderScene::UpdateAuthoredEnvironment()
{
    const sg::SceneAssetData& data = m_pScene->GetAssetData();

    if (m_environmentOverride.empty() && data.imageBasedLight >= 0
        && static_cast<size_t>(data.imageBasedLight) < data.imageBasedLights.size())
    {
        const sg::ImageBasedLightAsset& light = data.imageBasedLights[data.imageBasedLight];

        const Quat rotation                   = glm::conjugate(glm::normalize(light.rotation));

        const Vec4 orientation(rotation.x, rotation.y, rotation.z, rotation.w);

        const float intensity = m_environmentIntensity * light.intensity;

        if (m_sceneUniformData.environment.x != intensity || m_sceneUniformData.environmentOrientation != orientation)
        {
            ++m_environmentRevision;
        }

        m_authoredEnvironmentIntensity             = light.intensity;

        m_sceneUniformData.environment.x           = intensity;

        m_sceneUniformData.environmentOrientation  = orientation;

        m_sceneUniformData.environmentProperties.x = 1.0f;
    }
}

void RenderScene::PrepareBuffers()
{
    HeapVector<InstanceTriangleRange> ranges;
    HeapVector<uint32_t>              materialTriangles;
    const HeapVector<glm::uvec4>      voxelTriangles = BuildTriangleRecords(ranges, materialTriangles, m_restingDecals);

    m_pRenderDevice->DestroyBuffer(m_pVoxelTriangleBuffer);

    m_pVoxelTriangleBuffer = nullptr;

    m_voxelTriangleCount   = static_cast<uint32_t>(voxelTriangles.size());

    if (!voxelTriangles.empty())
    {
        m_pVoxelTriangleBuffer =
            m_pRenderDevice->CreateStorageBuffer(static_cast<uint32_t>(sizeof(glm::uvec4) * voxelTriangles.size()),
                                                 reinterpret_cast<const uint8_t*>(voxelTriangles.data()), "voxel_triangles");
    }

    m_triangleRecordsDirty = !voxelTriangles.empty() && m_pVoxelTriangleBuffer == nullptr;

    const sg::NodeData emptyNode{};

    const sg::MaterialData emptyMaterial{};

    const uint32_t nodeBytes = static_cast<uint32_t>(sizeof(sg::NodeData) * std::max(m_nodesData.size(), size_t(1)));
    const uint32_t materialBytes =
        static_cast<uint32_t>(sizeof(sg::MaterialData) * std::max(m_materialsData.size(), size_t(1)));
    m_nodeBuffers.MarkDirty(0, nodeBytes);
    m_materialBuffers.MarkDirty(0, materialBytes);
    // Init runs this on empty rings: a failed allocation leaves no buffer, which
    // HasRequiredResources reports.
    const bool nodesReady = m_nodeBuffers.Update(*m_pRenderDevice, m_nodesData.empty() ? &emptyNode : m_nodesData.data(),
                                                 nodeBytes, "node_data_ssbo");
    const bool materialsReady =
        m_materialBuffers.Update(*m_pRenderDevice, m_materialsData.empty() ? &emptyMaterial : m_materialsData.data(),
                                 materialBytes, "material_data_ssbo");
    if (m_geometryReady && !m_triangleRecordsDirty && nodesReady && materialsReady && GetVertexBuffer() != nullptr
        && m_pIndexBuffer != nullptr && GetUVBuffer() != nullptr)
    {
        m_instanceTriangleRanges = std::move(ranges);
        m_materialTriangleCounts = std::move(materialTriangles);
    }
}

glm::uvec2 RenderScene::GetImportedLightEnclosure(LightId id) const
{
    glm::uvec2 surface(UINT32_MAX);
    for (const ImportedEnclosure& enclosure : m_importedEnclosures)
    {
        if (id != 0 && enclosure.lightId == id)
        {
            surface = enclosure.surface;
            break;
        }
    }
    return surface;
}

bool RenderScene::IsGIEnclosureDisabled(uint32_t instance, uint32_t material) const
{
    return std::find(m_disabledGIEnclosures.begin(), m_disabledGIEnclosures.end(), glm::uvec2(instance, material))
        != m_disabledGIEnclosures.end();
}

bool RenderScene::IsRestingDecal(uint32_t instance, uint32_t subMeshIndex) const
{
    return std::find(m_restingDecals.begin(), m_restingDecals.end(), glm::uvec2(instance, subMeshIndex))
        != m_restingDecals.end();
}

bool RenderScene::IsLightFixture(uint32_t instance, uint32_t subMeshIndex) const
{
    return std::find(m_lightFixtures.begin(), m_lightFixtures.end(), glm::uvec2(instance, subMeshIndex))
        != m_lightFixtures.end();
}

bool RenderScene::SubMeshCastsShadows(uint32_t instance, uint32_t subMeshIndex, const sg::SubMesh& subMesh) const
{
    return subMesh.castsShadows && !IsLightFixture(instance, subMeshIndex);
}

uint32_t RenderScene::GetRayMeshVariant(uint32_t instance) const
{
    return instance < m_rayMeshVariants.size() ? m_rayMeshVariants[instance] : UINT32_MAX;
}

void RenderScene::BuildRayMeshVariants()
{
    // The representative instance supplies the primitive selection to both BLAS builds.
    // Transforms and visibility masks still belong to individual TLAS instances.
    const uint32_t count = m_pScene->GetRenderableCount();
    m_rayMeshVariants.resize(count);
    std::fill(m_rayMeshVariants.begin(), m_rayMeshVariants.end(), UINT32_MAX);
    for (const glm::uvec2& surface : m_disabledGIEnclosures)
    {
        m_rayMeshVariants[surface.x] = surface.x;
    }
    for (const glm::uvec2& decal : m_restingDecals)
    {
        m_rayMeshVariants[decal.x] = decal.x;
    }
    for (const glm::uvec2& fixture : m_lightFixtures)
    {
        m_rayMeshVariants[fixture.x] = fixture.x;
    }
    struct Variant
    {
        uint32_t            instance;
        HeapVector<uint8_t> selection;
    };
    HashMap<const sg::Mesh*, HeapVector<Variant>> representatives;
    for (const sg::Node* node : m_pScene->GetRenderableNodes())
    {
        const uint32_t instance = node->GetRenderableIndex();
        if (m_rayMeshVariants[instance] != UINT32_MAX)
        {
            const sg::Mesh*                 mesh       = node->GetComponent<sg::Mesh>();
            const HeapVector<sg::SubMesh*>& primitives = mesh->GetSubMeshes();
            HeapVector<uint8_t>             selection;
            bool                            differs = false;
            for (uint32_t i = 0; i < primitives.size(); ++i)
            {
                const sg::SubMesh& primitive = *primitives[i];
                if (primitive.topology == sg::MeshTopology::Triangles && primitive.GetIndexCount() != 0)
                {
                    // The two BLAS contain fixture and shadow-caster primitives. Excluded enclosures and
                    // resting coplanar decals belong to neither.
                    const uint8_t group =
                        (IsGIEnclosureDisabled(instance, primitive.GetMaterial()->index) || IsRestingDecal(instance, i))
                            ? 2u
                            : uint8_t(SubMeshCastsShadows(instance, i, primitive));
                    selection.push_back(group);
                    differs |= group != uint8_t(primitive.castsShadows);
                }
            }
            m_rayMeshVariants[instance] = UINT32_MAX;
            if (differs)
            {
                HeapVector<Variant>& variants = representatives[mesh];
                for (const Variant& other : variants)
                {
                    if (std::equal(selection.begin(), selection.end(), other.selection.begin(), other.selection.end()))
                    {
                        m_rayMeshVariants[instance] = other.instance;
                        break;
                    }
                }
                if (m_rayMeshVariants[instance] == UINT32_MAX)
                {
                    m_rayMeshVariants[instance] = instance;
                    variants.push_back({instance, std::move(selection)});
                }
            }
        }
    }
}

void RenderScene::SetGIEnclosures(const HeapVector<RenderingLight>& lights, bool includeLampShades)
{
    HeapVector<glm::uvec2> disabled;
    for (const ImportedEnclosure& enclosure : m_importedEnclosures)
    {
        const bool exclude =
            !includeLampShades || std::any_of(lights.begin(), lights.end(), [&enclosure](const RenderingLight& entry) {
                return entry.id == enclosure.lightId && entry.origin == LightOrigin::eImported
                    && entry.light.type != SceneLightType::eDirectional && !entry.light.includeEnclosureInGI;
            });
        if (exclude && std::find(disabled.begin(), disabled.end(), enclosure.surface) == disabled.end())
        {
            disabled.push_back(enclosure.surface);
        }
    }
    for (const ImportedEnclosure& enclosure : m_importedEnclosures)
    {
        const glm::uvec2 surface = enclosure.surface;
        if (IsGIEnclosureDisabled(surface.x, surface.y)
            != (std::find(disabled.begin(), disabled.end(), surface) != disabled.end()))
        {
            m_dirtyShadowInstances[surface.x] |= ShadowVisibilityDirty;
            m_dirtyClasses                    |= m_instanceClasses[surface.x];
            m_dirtySurfaceClasses             |= m_instanceClasses[surface.x];
            m_triangleRecordsDirty             = true;
        }
    }
    if (!std::equal(disabled.begin(), disabled.end(), m_disabledGIEnclosures.begin(), m_disabledGIEnclosures.end()))
    {
        m_disabledGIEnclosures = std::move(disabled);
        BuildRayMeshVariants();
    }
}

HeapVector<glm::uvec4> RenderScene::BuildTriangleRecords() const
{
    HeapVector<InstanceTriangleRange> ranges;
    HeapVector<uint32_t>              materialTriangles;
    return BuildTriangleRecords(ranges, materialTriangles, m_restingDecals);
}

HeapVector<glm::uvec4> RenderScene::BuildTriangleRecords(HeapVector<InstanceTriangleRange>& ranges,
                                                         HeapVector<uint32_t>&              materialTriangles,
                                                         const HeapVector<glm::uvec2>&      decals) const
{
    HeapVector<glm::uvec4> voxelTriangles;
    ranges.clear();
    ranges.resize(m_instanceClasses.size());
    materialTriangles.clear();
    materialTriangles.resize(m_materialsData.size());

    for (const sg::Node* pNode : m_pScene->GetRenderableNodes())
    {
        const uint32_t         instance = pNode->GetRenderableIndex();
        InstanceTriangleRange& range    = ranges[instance];
        range.firstTriangle             = static_cast<uint32_t>(voxelTriangles.size());
        range.committedMask             = GetInstanceMask(instance);
        glm::dvec4                      triangleSums(0.0);
        const HeapVector<sg::SubMesh*>& subMeshes = pNode->GetComponent<sg::Mesh>()->GetSubMeshes();
        for (uint32_t subMeshIndex = 0; subMeshIndex < subMeshes.size(); ++subMeshIndex)
        {
            const sg::SubMesh* pMesh    = subMeshes[subMeshIndex];
            const uint32_t     material = pMesh->GetMaterial()->index;
            const uint32_t     mask =
                (IsGIEnclosureDisabled(instance, material)
                 || std::find(decals.begin(), decals.end(), glm::uvec2(instance, subMeshIndex)) != decals.end())
                    ? 0u
                    : range.committedMask;
            // Preserve triangle offsets shared with the raster draw list.
            for (uint32_t i = 0; pMesh->topology == sg::MeshTopology::Triangles && i + 2 < pMesh->GetIndexCount(); i += 3)
            {
                const uint32_t first = pMesh->GetFirstIndex() + i;
                voxelTriangles.push_back(glm::uvec4(first, instance, material, mask));
                if (material < materialTriangles.size())
                {
                    ++materialTriangles[material];
                }
                if (first + 2 < m_indices.size())
                {
                    const Vec3   a(m_vertices[m_indices[first]].pos);
                    const Vec3   b(m_vertices[m_indices[first + 1]].pos);
                    const Vec3   c(m_vertices[m_indices[first + 2]].pos);
                    const double diagonal  = glm::length(glm::max(a, glm::max(b, c)) - glm::min(a, glm::min(b, c)));
                    const double area      = 0.5 * glm::length(glm::cross(b - a, c - a));
                    triangleSums          += glm::dvec4(diagonal, diagonal * diagonal, diagonal * diagonal * diagonal, area);
                }
            }
        }
        range.triangleCount = static_cast<uint32_t>(voxelTriangles.size()) - range.firstTriangle;
        range.triangleSums  = Vec4(triangleSums);
    }

    return voxelTriangles;
}

bool RenderScene::Update()
{
    const bool ready = CommitGeometryUpdates();

    m_lights.WriteUniforms(m_sceneUniformData);

    const sg::CameraUniformData& camera = *reinterpret_cast<const sg::CameraUniformData*>(m_pCamera->GetUniformData());

    const bool orthographic             = camera.proj[3][3] > 0.5f;

    m_sceneUniformData.viewPos          = Vec4(m_pCamera->GetPos(), orthographic ? 0.0f : 1.0f);

    const Vec3 backward(camera.view[0][2], camera.view[1][2], camera.view[2][2]);

    GPULight ball;

    ball.positionRange       = Vec4(CameraLightPosition(m_cameraLight, m_pCamera->GetPos(), -backward), m_cameraLight.range);

    ball.directionType       = Vec4(0, -1, 0, static_cast<float>(SceneLightType::ePoint));

    ball.colorIntensity      = Vec4(m_cameraLight.color, m_cameraLight.enabled ? m_cameraLight.intensity : 0.0f);

    ball.coneShadow          = Vec4(0, 0, 1, m_cameraLight.radius);

    const GPULight& previous = m_sceneUniformData.cameraLight;

    if ((ball.colorIntensity.w > 0.0f || previous.colorIntensity.w > 0.0f)
        && (ball.positionRange != previous.positionRange || ball.colorIntensity != previous.colorIntensity))
    {
        ++m_cameraLightRevision;
    }

    m_sceneUniformData.cameraLight = ball;

    m_sceneUniformData.lightInfo.y = backward.x;

    m_sceneUniformData.lightInfo.z = backward.y;

    m_sceneUniformData.lightInfo.w = backward.z;

    // Environment setters write only the direct copy, and the frame graph is built right after this update.
    m_indirectSceneUniformData = m_sceneUniformData;

    m_lights.WriteIndirectUniforms(m_indirectSceneUniformData);

    return ready;
}

bool RenderScene::SetAnimation(uint32_t animation, bool loop)
{
    const bool valid = animation < m_pScene->GetAssetData().animations.size();

    if (valid)
    {
        m_animation     = static_cast<int32_t>(animation);

        m_animationTime = 0.0f;

        m_animationLoop = loop;
    }

    return valid;
}

bool RenderScene::AdvanceAnimation(float elapsedSeconds)
{
    bool valid = std::isfinite(elapsedSeconds) && elapsedSeconds >= 0.0f;

    if (valid && m_animation >= 0)
    {
        const sg::SceneCamera* selectedCamera = m_pScene->GetSelectedCamera();

        sg::SceneCamera previousCamera("animation snapshot");

        if (selectedCamera != nullptr)
        {
            const sg::SceneCamera& camera = *selectedCamera;

            previousCamera.worldMatrix    = camera.worldMatrix;

            previousCamera.aspect         = camera.aspect;

            previousCamera.verticalFov    = camera.verticalFov;

            previousCamera.nearPlane      = camera.nearPlane;

            previousCamera.farPlane       = camera.farPlane;

            previousCamera.xmag           = camera.xmag;

            previousCamera.ymag           = camera.ymag;

            previousCamera.fixedAspect    = camera.fixedAspect;

            previousCamera.infiniteFar    = camera.infiniteFar;
        }

        const float nextTime = m_animationTime + elapsedSeconds;

        valid                = std::isfinite(nextTime)
                            && sg::EvaluateSceneAnimation(*m_pScene, static_cast<uint32_t>(m_animation), nextTime, m_animationLoop);

        HeapVector<asset::Vertex> vertices;

        if (valid && !m_pScene->GetAssetData().deformations.empty())
        {
            valid = sg::ApplySceneDeformations(*m_pScene, MakeVecView(m_bindVertices), vertices);
        }

        if (valid)
        {
            m_animationTime = nextTime;

            UpdateAuthoredEnvironment();

            for (const sg::Node* node : m_pScene->GetRenderableNodes())
            {
                const uint32_t index   = node->GetRenderableIndex();

                const uint32_t visible = node->IsVisible() ? 1 : 0;

                if (m_authoredVisibility[index] != visible)
                {
                    m_authoredVisibility[index]    = visible;

                    m_dirtyShadowInstances[index]  = ShadowVisibilityDirty;

                    m_triangleRecordsDirty         = true;

                    m_dirtyClasses                |= m_instanceClasses[index];
                }

                if (std::memcmp(&m_nodesData[index], &node->GetData(), sizeof(sg::NodeData)) != 0)
                {
                    m_nodesData[index]            = node->GetData();

                    m_dirtyShadowInstances[index] = ShadowVisibilityDirty;

                    m_nodeBuffers.MarkDirty(index * sizeof(sg::NodeData), sizeof(sg::NodeData));

                    m_dirtyClasses |= m_instanceClasses[index];
                }
            }

            if (vertices.size() == m_vertices.size() && !vertices.empty()
                && std::memcmp(vertices.data(), m_vertices.data(), vertices.size() * sizeof(asset::Vertex)) != 0)
            {
                MarkVertexChanges(MakeVecView(vertices), 0);

                m_vertices             = std::move(vertices);

                m_verticesDirty        = true;

                m_dirtyClasses        |= GI_DYNAMIC;

                m_dirtySurfaceClasses |= GI_DYNAMIC;
            }

            const HeapVector<sg::VertexTextureCoordinates>& coordinates = m_pScene->GetAssetData().vertexTexCoords;

            const size_t stride                                         = static_cast<size_t>(m_uvCoordinates[0].x);

            for (size_t vertex = 0; vertex < coordinates.size(); ++vertex)
            {
                for (size_t set = 0; set < coordinates[vertex].size() && set < stride; ++set)
                {
                    const size_t offset = 1 + vertex * stride + set;

                    if (offset < m_uvCoordinates.size() && Vec2(m_uvCoordinates[offset]) != coordinates[vertex][set])
                    {
                        m_uvCoordinates[offset]       = coordinates[vertex][set];

                        m_dirtyShadowVertices[vertex] = 1;

                        m_uvBuffers.MarkDirty(static_cast<uint32_t>(offset * sizeof(Vec2)), sizeof(Vec2));

                        m_verticesDirty        = true;

                        m_dirtyClasses        |= GI_DYNAMIC;

                        m_dirtySurfaceClasses |= GI_DYNAMIC;
                    }
                }
            }

            if (m_pScene->HasComponent(typeid(sg::Light)))
            {
                const HeapVector<SceneLight> lights = BuildSceneLights(*m_pScene);

                for (size_t index = 0; index < lights.size() && index < m_importedLightIds.size(); ++index)
                {
                    if (m_importedLightIds[index] != 0)
                    {
                        valid &= m_lights.Update(m_importedLightIds[index], lights[index]);
                    }
                }
            }

            const zen::HeapVector<sg::Material*> materials = m_pScene->GetComponents<sg::Material>();

            for (const sg::Material* material : materials)
            {
                valid &= UpdateMaterial(material->index, material->data);
            }

            if (selectedCamera != nullptr && m_pCamera != nullptr)
            {
                const sg::SceneCamera& camera = *selectedCamera;

                if (camera.worldMatrix != previousCamera.worldMatrix || camera.aspect != previousCamera.aspect
                    || camera.verticalFov != previousCamera.verticalFov || camera.nearPlane != previousCamera.nearPlane
                    || camera.farPlane != previousCamera.farPlane || camera.xmag != previousCamera.xmag
                    || camera.ymag != previousCamera.ymag || camera.fixedAspect != previousCamera.fixedAspect
                    || camera.infiniteFar != previousCamera.infiniteFar)
                {
                    m_pCamera->SetupFromSceneCamera(camera, m_pCamera->GetAspect());
                }
            }
        }
    }

    return valid;
}

bool RenderScene::SetMaterialVariant(int32_t variant)
{
    const bool valid = m_pScene->SetMaterialVariant(variant);

    if (valid)
    {
        m_dirtyClasses |= GI_ALL;

        std::fill(m_dirtyShadowInstances.begin(), m_dirtyShadowInstances.end(), ShadowVisibilityDirty);

        m_dirtySurfaceClasses |= GI_ALL;

        std::fill(m_materialRevisions.begin(), m_materialRevisions.end(), m_surfaceRevision + 1);
        m_materialsDirty = true;

        m_materialBuffers.MarkDirty(0, static_cast<uint32_t>(m_materialsData.size() * sizeof(sg::MaterialData)));

        m_triangleRecordsDirty = true;
        m_restingDecalsDirty   = true;
    }

    return valid;
}

void RenderScene::StoreMaterialBindings(size_t material, const sg::MaterialData& source, sg::MaterialData& uploaded)
{
    const sg::Scene::DefaultTextures defaults = m_pScene->GetDefaultTextures();
    uploaded.bcTexIndex                       = MaterialMapIndex(source.bcTexIndex, defaults.pBaseColor);
    uploaded.mrTexIndex                       = MaterialMapIndex(source.mrTexIndex, defaults.pMetallicRoughness);
    uploaded.emissiveTexIndex                 = MaterialMapIndex(source.emissiveTexIndex, defaults.pEmissive);
    uploaded.occlusionTexIndex                = MaterialMapIndex(source.occlusionTexIndex, defaults.pOcclusion);
    m_normalMapBindings[material]             = {source.normalTexIndex, source.featureTextures[6].properties.x};
    ApplyNormalMapBindings(material, uploaded);
}

void RenderScene::ApplyNormalMapBindings(size_t material, sg::MaterialData& uploaded) const
{
    uploaded.normalTexIndex                  = m_normalMapsEnabled ? m_normalMapBindings[material].base : -1;
    uploaded.featureTextures[6].properties.x = m_normalMapsEnabled ? m_normalMapBindings[material].clearcoat : -1.0f;
}

void RenderScene::SetNormalMapsEnabled(bool enabled)
{
    if (m_normalMapsEnabled != enabled)
    {
        m_normalMapsEnabled = enabled;
        for (size_t index = 0; index < m_materialsData.size(); ++index)
        {
            if (m_normalMapBindings[index].base >= 0 || m_normalMapBindings[index].clearcoat >= 0)
            {
                ApplyNormalMapBindings(index, m_materialsData[index]);
                m_materialRevisions[index] = m_surfaceRevision + 1;
            }
        }
        m_materialsDirty = true;
        m_materialBuffers.MarkDirty(0, static_cast<uint32_t>(m_materialsData.size() * sizeof(sg::MaterialData)));
        m_dirtyClasses        |= GI_ALL;
        m_dirtySurfaceClasses |= GI_ALL;
    }
}

const sg::Camera* RenderScene::GetCamera() const
{
    return m_pCamera;
}

const uint8_t* RenderScene::GetCameraUniformData() const
{
    return m_pCamera->GetUniformData();
}

const uint8_t* RenderScene::GetSceneUniformData() const
{
    return reinterpret_cast<const uint8_t*>(&m_sceneUniformData);
}

const uint8_t* RenderScene::GetIndirectSceneUniformData() const
{
    return reinterpret_cast<const uint8_t*>(&m_indirectSceneUniformData);
}
} // namespace zen::rc
