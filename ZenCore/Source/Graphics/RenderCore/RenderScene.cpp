#include "ZenRender/Scene/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/RenderScene.h"
#include "Graphics/RenderCore/GeometryStreaming.h"
#include "Graphics/RenderCore/WorldStreaming.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "ZenRender/Features/RendererUtils.h"
#include "ZenRender/Features/Shared/MaterialSampling.h"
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

// The linear view may share its image with other layers or a different color
// interpretation. Only G and B of this view contribute to metallic-roughness.
bool ConstantMetallicRoughness(const sg::Texture& texture, Vec2& factors)
{
    const size_t levels    = std::max(size_t(1), texture.GetMipBytes().size());
    bool         constant  = texture.format == asset::Format::R8G8B8A8_UNORM
                          && texture.interpretation == asset::TextureInterpretation::Default
                          && texture.GetAtlasRegion() == asset::ImageRegion{} && levels <= 32;
    uint8_t      roughness = 0;
    uint8_t      metallic  = 0;
    for (uint32_t level = 0; constant && level < levels; ++level)
    {
        const VectorView<const uint8_t> bytes = texture.GetLayerMipBytes(level);
        constant                              = !bytes.empty() && bytes.size() % 4 == 0;
        if (constant && level == 0)
        {
            roughness = bytes[1];
            metallic  = bytes[2];
        }
        for (size_t i = 0; constant && i < bytes.size(); i += 4)
        {
            constant = bytes[i + 1] == roughness && bytes[i + 2] == metallic;
        }
    }
    if (constant)
    {
        factors = Vec2(metallic, roughness) * (1.0f / 255.0f);
    }
    return constant;
}

std::string EnvironmentPath(const std::string& file)
{
    const std::filesystem::path path = std::filesystem::u8path(ZEN_TEXTURE_PATH) / std::filesystem::u8path(file);
    const std::u8string         utf8 = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

} // namespace

void RenderScene::GenerateMissingSmoothTangents(const sg::Scene&            scene,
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
                    const TangentMapping tangent(subMesh->GetMaterial()->data);
                    if (tangent.set >= 0)
                    {
                        const int32_t          texSet = tangent.set;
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
                                                      uvView, tangent.transform);
                    }
                }
            }
        }
    }
}

namespace
{
GeometryCapacity PlanGeometryCapacity(const SceneData& data, uint32_t uvStride, const RHIGPUInfo& gpu)
{
    GeometryCapacity capacity;
    if (data.geometryPages && data.geometryPoolBytes)
    {
        uint64_t vertices = 0, indices = 0, records = 0;
        for (const asset::GeometrySection& section : data.geometryPages->sections)
        {
            if (!section.placements.empty())
            {
                const std::span<const zenasset::GeometryLevel> levels  = data.geometryPages->Levels(section);
                vertices                                              += levels.front().vertexCount;
                indices                                               += levels.front().indexCount;
                records += (levels.front().indexCount - levels.back().indexCount) / 3 * section.placements.size();
            }
        }
        capacity.vertices      = static_cast<uint32_t>(std::min<uint64_t>(vertices, UINT32_MAX));
        capacity.indices       = static_cast<uint32_t>(std::min<uint64_t>(indices, UINT32_MAX));
        capacity.triangleBytes = std::min<uint64_t>(records, UINT32_MAX) * sizeof(glm::uvec4);
        capacity.Fit({data.numVertices, data.numIndices}, uvStride, data.geometryPoolBytes, gpu.maxStorageBufferRange);
        LOGI("Geometry detail capacity {} vertices, {} indices, {} stream bytes and {} placed triangle bytes",
             capacity.vertices, capacity.indices, capacity.StreamBytes(uvStride), capacity.triangleBytes);
    }
    return capacity;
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
    m_deferTriangleRecords = sceneData.deferTriangleRecords;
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
                    ImportedEnclosure               enclosure{id, {node->GetRenderableIndex(), light->enclosure.y}, {}};
                    const HeapVector<sg::SubMesh*>& parts = node->GetComponent<sg::Mesh>()->GetSubMeshes();
                    for (uint32_t part = 0; part < parts.size(); ++part)
                    {
                        if (parts[part]->GetMaterial()->index == enclosure.surface.y)
                        {
                            enclosure.subMeshes.push_back(part);
                        }
                    }
                    m_importedEnclosures.push_back(std::move(enclosure));
                    break;
                }
            }
        }
    }

    BuildMeshVertexIndices(*m_pScene, 0);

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

    const GeometryCapacity capacity =
        PlanGeometryCapacity(sceneData, static_cast<uint32_t>(uvStride), m_pRenderDevice->GetGPUInfo());
    const uint32_t vertexCapacity = sceneData.numVertices + capacity.vertices;
    const uint32_t   indexCapacity  = sceneData.numIndices + capacity.indices;
    GeometryCapacity worldRoom;
    if (sceneData.worldSource)
    {
        const asset::LoadedScene& source = *sceneData.worldSource;
        if (source.world->Active().models.size() < source.world->Directory()->models.size())
        {
            // The immutable prefix and detail pages precede the incoming model pool.
            // Six indices per vertex is the regular triangle grid upper estimate.
            const uint32_t maxVertices = static_cast<uint32_t>(
                std::min<uint64_t>(source.worldSettings.modelPoolBytes / sizeof(SceneVertex), UINT32_MAX / 6));
            worldRoom = {maxVertices, maxVertices * 6, 0};
            worldRoom.Fit({vertexCapacity, indexCapacity}, static_cast<uint32_t>(uvStride), source.worldSettings.modelPoolBytes,
                          m_pRenderDevice->GetGPUInfo().maxStorageBufferRange);
        }
    }
    m_uvBuffers.Update(*m_pRenderDevice, m_uvCoordinates.data(), static_cast<uint32_t>(sizeof(Vec2) * m_uvCoordinates.size()),
                       "scene_uv_coordinates", false, nullptr,
                       static_cast<uint32_t>((1 + (vertexCapacity + worldRoom.vertices) * uvStride) * sizeof(Vec2)));

    m_nodesData.reserve(m_pScene->GetRenderableCount());

    for (const sg::Node* pNode : m_pScene->GetRenderableNodes())
    {
        m_nodesData.emplace_back(pNode->GetData());
    }

    m_sceneBounds = m_pScene->GetAABB();

    sg::AABB bounds;

    HeapVector<ShadowCaster> shadowCasters;
    SubMeshWorldBounds       subMeshBounds;

    if (capacity.vertices || worldRoom.vertices)
    {
        m_meshRevisions = HeapVector<uint64_t>(m_pScene->GetRenderableCount(), m_pageGeneration);
    }
    if (sceneData.worldSource)
    {
        m_worldStreaming = MakeUnique<WorldStreaming>(*sceneData.worldSource, *this,
                                                      asset::GeometryRange{vertexCapacity, indexCapacity}, worldRoom);
    }
    m_geometryReady = m_geometryReady && ComputeGeometryBounds(bounds, shadowCasters, subMeshBounds);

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

    const uint32_t emptyIndex = 0;

    m_vertexBuffers.Update(*m_pRenderDevice, SceneVertexSource(m_vertices),
                           std::max(sceneData.numVertices, 1u) * sizeof(SceneVertex), "scene_vertices", true, nullptr,
                           static_cast<uint32_t>((vertexCapacity + worldRoom.vertices) * sizeof(SceneVertex)));
    m_indexBuffers.Update(*m_pRenderDevice, m_indices.empty() ? &emptyIndex : m_indices.data(),
                          std::max(sceneData.numIndices, 1u) * sizeof(uint32_t), "scene_indices", false, nullptr,
                          static_cast<uint32_t>((indexCapacity + worldRoom.indices) * sizeof(uint32_t)));
    if (capacity.vertices && GetVertexBuffer() && GetUVBuffer() && GetIndexBuffer())
    {
        m_vertices.resize(vertexCapacity);
        m_indices.resize(indexCapacity);
        m_uvCoordinates.resize(1 + vertexCapacity * uvStride);
        m_dirtyShadowVertices = HeapVector<uint8_t>(vertexCapacity, 0);
        m_geometryStreaming   = MakeUnique<GeometryStreaming>(
            sceneData.geometryPages, asset::GeometryRange{sceneData.numVertices, sceneData.numIndices}, capacity);
    }
}

bool RenderScene::Init(const SceneTextureVisitor& visitTexture, uint32_t materialMipSkip, bool streamIndexed)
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
        LoadSceneTextures(visitTexture, materialMipSkip, streamIndexed);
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
    m_normalMapBindings.reserve(sgMaterials.size());
    m_materialRevisions.clear();
    m_materialRevisions.reserve(sgMaterials.size());
    for (const sg::Material* material : sgMaterials)
    {
        AppendMaterial(material->data);
    }
}

void RenderScene::AppendMaterial(const sg::MaterialData& material)
{
    m_materialsData.push_back(material);
    m_normalMapBindings.emplace_back();
    m_materialRevisions.push_back(m_surfaceRevision);
    sg::MaterialData& uploaded = m_materialsData.back();
    StoreMaterialBindings(m_materialsData.size() - 1, material, uploaded);
    uploaded.textureSampling         = MaterialTextureSampling(material);
    const double attenuationDistance = static_cast<double>(material.volumeIridescence.y) * m_sceneUnitScale;
    uploaded.volumeIridescence.y =
        attenuationDistance > std::numeric_limits<float>::max() ? 0.0f : static_cast<float>(attenuationDistance);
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
    // Recheck the actual coefficients on edits. RayHitReflectance substitutes the default dielectric only for this class.
    static_assert(ZEN_MATERIAL_STANDARD_HIT > ZEN_MATERIAL_AREA_MASK
                  && ZEN_MATERIAL_STANDARD_HIT < (1u << std::numeric_limits<float>::digits));
    const bool standard = mask == 0u && material.surfaceProperties.w == 0.0f && !material.HasExtensionLobeFactors()
                       && material.specularColorIor == Vec4(1.0f, 1.0f, 1.0f, 1.5f)
                       && material.clearcoatSheenSpecular.w == 1.0f;
    Vec4       sampling = m_textures.GetTextureSamplingParameters();
    sampling.w          = static_cast<float>((mask + 1u) | (standard ? ZEN_MATERIAL_STANDARD_HIT : 0u));
    return sampling;
}

RHISampler* RenderScene::SceneSampler(const sg::Sampler& source)
{
    RHISamplerCreateInfo info = RHISamplerCreateInfo::CreateLinearRepeat();
    // MaxEnum is a valid absent field in a package, never a backend enum.
    if (source.minFilter != asset::TextureFilter::MaxEnum)
    {
        info.minFilter = static_cast<RHISamplerFilter>(source.minFilter);
    }
    if (source.magFilter != asset::TextureFilter::MaxEnum)
    {
        info.magFilter = static_cast<RHISamplerFilter>(source.magFilter);
    }
    if (source.mipFilter != asset::TextureFilter::MaxEnum)
    {
        info.mipFilter = static_cast<RHISamplerFilter>(source.mipFilter);
    }
    if (source.wrapS != asset::SamplerAddressMode::MaxEnum)
    {
        info.repeatU = static_cast<RHISamplerRepeatMode>(source.wrapS);
    }
    if (source.wrapT != asset::SamplerAddressMode::MaxEnum)
    {
        info.repeatV = static_cast<RHISamplerRepeatMode>(source.wrapT);
    }
    info.maxLod = source.useMipmaps ? 1e20f : 0.0f;
    return m_pRenderDevice->CreateSampler(info);
}

void RenderScene::SetAnisotropicFiltering(bool enabled)
{
    const bool wasEnabled = !m_rasterSamplers.empty();
    if (enabled && !wasEnabled)
    {
        PrepareRasterSamplers();
    }
    else if (!enabled)
    {
        m_rasterSamplers.clear();
    }
    if (wasEnabled != !m_rasterSamplers.empty())
    {
        m_dirtyClasses        |= GI_ALL;
        m_dirtySurfaceClasses |= GI_ALL;
    }
}

void RenderScene::PrepareRasterSamplers()
{
    // The bindless heap is shared across passes. Keep the original samplers for ray
    // coverage and explicit LOD reads. Streaming worlds can grow the original bank.
    const size_t   count = m_sceneSamplers.size() + 1;
    const uint32_t slots = m_pRenderDevice->GetGPUInfo().bindlessHeapCapacities.Get(RHIBindlessHeapType::eSampler);
    if (!m_worldStreaming && m_pRenderDevice->GetGPUInfo().supportSamplerAnisotropy && count <= slots / 2)
    {
        m_rasterSamplers.reserve(count);
        for (size_t index = 0; index < count; ++index)
        {
            RHISampler* sampler = index == 0 ? m_pRenderDevice->CreateSampler(RHISamplerCreateInfo::CreateLinearRepeat())
                                             : m_sceneSamplers[index - 1];
            if (!sampler)
            {
                m_rasterSamplers.clear();
                break;
            }
            RHISamplerCreateInfo info = sampler->GetCreateInfo();
            if (info.maxLod > 0.0f && info.minFilter == RHISamplerFilter::eLinear && info.magFilter == RHISamplerFilter::eLinear
                && info.mipFilter == RHISamplerFilter::eLinear)
            {
                info.useAnisotropy = true;
                info.maxAnisotropy = 16.0f; // Capped at the device limit by the backend.
                if (RHISampler* filtered = m_pRenderDevice->CreateSampler(info))
                {
                    sampler = filtered;
                }
            }
            m_rasterSamplers.push_back(sampler);
        }
    }
}

void RenderScene::LoadSceneTextures(const SceneTextureVisitor& visitTexture, uint32_t materialMipSkip, bool streamIndexed)
{
    m_textureContentHashes.clear();
    m_textureAlphaStatistics.clear();
    m_streamableTextureIndices.clear();
    m_streamIndexedTextures = streamIndexed;
    m_transparencyDirty     = true;
    for (const sg::Sampler* source : m_pScene->GetComponents<sg::Sampler>())
    {
        m_sceneSamplers.push_back(SceneSampler(*source));
    }
    const uint32_t initialMipSkip = streamIndexed && materialMipSkip == 0u ? 4u : materialMipSkip;
    // Inspect only material views that are loaded at full resolution. The
    // synchronous visitor borrows the upload lease without another file read.
    m_constantMetallicRoughness.clear();
    HashMap<const sg::Texture*, int32_t> maps;
    if (!streamIndexed && initialMipSkip == 0 && m_sceneTextures.empty())
    {
        const HeapVector<sg::Texture*> sources = m_pScene->GetComponents<sg::Texture>();
        for (const sg::MaterialData& material : m_materialsData)
        {
            const int32_t index = material.mrTexIndex;
            if (index >= 0 && static_cast<size_t>(index) < sources.size())
            {
                maps.try_emplace(sources[index], index);
            }
        }
    }
    const SceneTextureVisitor inspect = [&](const sg::Texture& source, const sg::Texture& resident) {
        const auto found = maps.find(&source);
        Vec2       factors(0.0f);
        if (found != maps.end() && ConstantMetallicRoughness(resident, factors))
        {
            m_constantMetallicRoughness.emplace(found->second, factors);
        }
        if (visitTexture)
        {
            visitTexture(source, resident);
        }
    };
    m_textures.LoadSceneTextures(m_pScene, m_sceneTextures, maps.empty() ? visitTexture : inspect, initialMipSkip,
                                 streamIndexed ? &m_streamableTextureIndices : nullptr);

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
    // publishing a complete replacement on a non-versioned scene; environments
    // are separately sampled and versioned scenes keep their active heap slots.
    const bool drained = (valid && !static_cast<bool>(m_textureVersionTable))
                           ? m_pRenderDevice->PrepareForSceneReplacement()
                           : m_pRenderDevice->PrepareForResourceReconfiguration();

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
    m_pRenderDevice->DestroyBuffer(m_pTriangleRecordBuffer);
    m_pTriangleRecordBuffer = nullptr;
    m_triangleRecordsDirty  = !BuildTriangleLayout(ranges, materialTriangles, m_triangleRecordCount);
    if (!m_triangleRecordsDirty && !m_deferTriangleRecords)
    {
        m_triangleRecordsDirty = !PrepareTriangleRecords();
    }

    const sg::NodeData emptyNode{};

    const uint32_t nodeBytes = static_cast<uint32_t>(sizeof(sg::NodeData) * std::max(m_nodesData.size(), size_t(1)));
    m_nodeBuffers.MarkDirty(0, nodeBytes);
    // Init runs this on empty rings: a failed allocation leaves no buffer, which
    // HasRequiredResources reports.
    const bool nodesReady     = m_nodeBuffers.Update(*m_pRenderDevice, m_nodesData.empty() ? &emptyNode : m_nodesData.data(),
                                                     nodeBytes, "node_data_ssbo");
    const bool materialsReady = UploadMaterialBuffer("material_data_ssbo", m_sceneTextureSlots.Get(), true);
    if (m_geometryReady && !m_triangleRecordsDirty && nodesReady && materialsReady && GetVertexBuffer() != nullptr
        && GetIndexBuffer() != nullptr && GetUVBuffer() != nullptr)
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

bool RenderScene::BuildTriangleLayout(HeapVector<InstanceTriangleRange>& ranges,
                                      HeapVector<uint32_t>&              materialTriangles,
                                      uint32_t&                          count,
                                      bool                               pageUpdate) const
{
    count      = 0;
    bool valid = true;
    ranges.clear();
    ranges.resize(m_instanceClasses.size());
    materialTriangles.clear();
    materialTriangles.resize(m_materialsData.size());

    for (const sg::Node* pNode : m_pScene->GetRenderableNodes())
    {
        const uint32_t         instance = pNode->GetRenderableIndex();
        InstanceTriangleRange& range    = ranges[instance];
        range.firstTriangle             = count;
        range.committedMask             = GetInstanceMask(instance);
        // A recycled world slot can name a different mesh at the same
        // vertex/index offsets. Its distance-field sizing data is stale.
        const bool                      reuse = instance < m_instanceTriangleRanges.size() && !m_verticesDirty
                                             && (!(pageUpdate || m_worldStreaming) || !m_dirtyShadowInstances[instance]);
        glm::dvec4                      triangleSums(0.0);
        const HeapVector<sg::SubMesh*>& subMeshes = pNode->GetComponent<sg::Mesh>()->GetSubMeshes();
        for (uint32_t subMeshIndex = 0; subMeshIndex < subMeshes.size(); ++subMeshIndex)
        {
            const sg::SubMesh* pMesh    = subMeshes[subMeshIndex];
            const uint32_t     material = pMesh->GetMaterial()->index;
            const uint32_t triangles = pMesh->topology == sg::MeshTopology::Triangles ? pMesh->GetIndexCount() / 3 : 0;
            if (triangles > UINT32_MAX / sizeof(glm::uvec4) - count)
            {
                valid = false;
                break;
            }
            count += triangles;
            if (material < materialTriangles.size())
            {
                materialTriangles[material] += triangles;
            }
            if (!reuse)
            {
                for (uint32_t i = 0; i < triangles; ++i)
                {
                    const uint32_t first = pMesh->GetFirstIndex() + 3 * i;
                    if (first + 2 >= m_indices.size())
                    {
                        break;
                    }
                    const Vec3   a(m_vertices[m_indices[first]].pos);
                    const Vec3   b(m_vertices[m_indices[first + 1]].pos);
                    const Vec3   c(m_vertices[m_indices[first + 2]].pos);
                    const double diagonal  = glm::length(glm::max(a, glm::max(b, c)) - glm::min(a, glm::min(b, c)));
                    const double area      = 0.5 * glm::length(glm::cross(b - a, c - a));
                    triangleSums          += glm::dvec4(diagonal, diagonal * diagonal, diagonal * diagonal * diagonal, area);
                }
            }
        }
        if (!valid)
        {
            break;
        }
        range.triangleCount = count - range.firstTriangle;
        range.triangleSums  = reuse ? m_instanceTriangleRanges[instance].triangleSums : Vec4(triangleSums);
    }

    return valid;
}

HeapVector<glm::uvec4> RenderScene::BuildTriangleRecords() const
{
    return BuildTriangleRecords(m_restingDecals, m_triangleRecordCount);
}

HeapVector<glm::uvec4> RenderScene::BuildTriangleRecords(const HeapVector<glm::uvec2>& decals, uint32_t count) const
{
    HeapVector<glm::uvec4> records;
    records.reserve(count);
    // Preserve submesh order and offsets shared with the raster draw list.
    for (const sg::Node* node : m_pScene->GetRenderableNodes())
    {
        const uint32_t                  instance     = node->GetRenderableIndex();
        const uint32_t                  instanceMask = GetInstanceMask(instance);
        const HeapVector<sg::SubMesh*>& parts        = node->GetComponent<sg::Mesh>()->GetSubMeshes();
        for (uint32_t part = 0; part < parts.size(); ++part)
        {
            const sg::SubMesh& mesh = *parts[part];
            if (mesh.topology == sg::MeshTopology::Triangles)
            {
                const uint32_t material = mesh.GetMaterial()->index;
                const uint32_t mask = (IsGIEnclosureDisabled(instance, material)
                                       || std::find(decals.begin(), decals.end(), glm::uvec2(instance, part)) != decals.end())
                                        ? 0u
                                        : instanceMask;
                for (uint32_t i = 0; i < mesh.GetIndexCount() / 3; ++i)
                {
                    records.emplace_back(mesh.GetFirstIndex() + 3 * i, instance, material, mask);
                }
            }
        }
    }
    return records;
}

RHIBuffer* RenderScene::UploadTriangleRecords(const HeapVector<glm::uvec2>& decals, uint32_t count)
{
    RHIBuffer* buffer = nullptr;
    if (count != 0)
    {
        const HeapVector<glm::uvec4> records = BuildTriangleRecords(decals, count);
        if (records.size() == count)
        {
            buffer = m_pRenderDevice->CreateStorageBuffer(static_cast<uint32_t>(sizeof(glm::uvec4) * count),
                                                          reinterpret_cast<const uint8_t*>(records.data()), "scene_triangle_records",
                                                          RHIGPUMemoryCategory::eGeometry);
        }
    }
    return buffer;
}

bool RenderScene::PrepareTriangleRecords()
{
    if (!m_triangleRecordsDirty && !m_pTriangleRecordBuffer && m_triangleRecordCount)
    {
        m_pTriangleRecordBuffer = UploadTriangleRecords(m_restingDecals, m_triangleRecordCount);
    }
    return !m_triangleRecordsDirty && (m_triangleRecordCount == 0 || m_pTriangleRecordBuffer != nullptr);
}

bool RenderScene::StartTextureStreaming()
{
    bool valid = !m_streamIndexedTextures || m_streamableTextureIndices.empty();
    if (valid && m_worldStreaming && !m_textureVersionTable)
    {
        valid = ActivateTextureVersions();
    }
    else if (!valid && !m_streaming && ActivateTextureVersions())
    {
        m_streaming     = MakeUnique<TextureStreaming>(*m_pRenderDevice, *this, *m_pScene);
        m_textureDemand = MakeUnique<TextureDemand>(*this, *m_pScene);
        valid           = m_streaming->GetImageStatuses().size() == m_streamableTextureIndices.size();
    }
    return valid;
}

bool RenderScene::SetGeometryErrorPixels(float pixels)
{
    const bool valid = std::isfinite(pixels) && pixels >= 0;
    if (valid)
    {
        m_geometryErrorPixels = pixels;
    }
    return valid;
}

void RenderScene::SetTexturePoolBytes(uint64_t bytes)
{
    if (m_streaming)
    {
        m_streaming->SetPoolBytes(bytes);
    }
}

const GeometryStreamingStats* RenderScene::GetGeometryStreamingStats() const
{
    return m_geometryStreaming ? &m_geometryStreaming->Stats() : nullptr;
}

bool RenderScene::PrepareViewResources(uint32_t width, uint32_t height)
{
    bool valid = true;
    if ((m_worldStreaming || m_streaming || m_geometryStreaming) && width && height
        && m_lastDemandFrame != m_pRenderDevice->GetFrameNumber())
    {
        // Bounds, UVs and material IDs must describe the same committed scene.
        // Publish before this view records any consumers of the slot snapshot.
        m_lastDemandFrame = m_pRenderDevice->GetFrameNumber();
        const sg::CameraUniformData& frame = *reinterpret_cast<const sg::CameraUniformData*>(GetCameraUniformData());
        const Vec3          eye = m_worldStreaming ? m_worldStreaming->ViewEye(m_pCamera->GetPos()) : m_pCamera->GetPos();
        const StreamingView view(frame.view, frame.proj, width, height);
        if (m_worldStreaming)
        {
            valid = m_worldStreaming->Tick(*this, view, eye);
        }
        if (valid && m_geometryStreaming)
        {
            m_geometryStreaming->Tick(*this, view, eye);
        }
        if (valid && m_streaming && !m_pRenderDevice->AreSubmissionsBlocked())
        {
            m_streaming->Tick(m_textureDemand->Evaluate(frame.view, frame.proj, eye, width, height));
        }
        valid = valid && !m_pRenderDevice->AreSubmissionsBlocked();
    }
    return valid;
}

bool RenderScene::Update()
{
    const bool         ready    = (!m_worldStreaming || m_worldStreaming->BeginView(*this)) && CommitGeometryUpdates();
    const SceneLights& lighting = m_frameLights ? *m_frameLights : m_lights;
    lighting.WriteUniforms(m_sceneUniformData);

    const sg::CameraUniformData& camera = *reinterpret_cast<const sg::CameraUniformData*>(GetCameraUniformData());
    const Vec3                   eye = m_worldStreaming ? m_worldStreaming->ViewEye(m_pCamera->GetPos()) : m_pCamera->GetPos();
    const bool orthographic             = camera.proj[3][3] > 0.5f;

    m_sceneUniformData.viewPos                            = Vec4(eye, orthographic ? 0.0f : 1.0f);

    const Vec3 backward(camera.view[0][2], camera.view[1][2], camera.view[2][2]);

    GPULight ball;

    Vec3 position = CameraLightPosition(m_cameraLight, eye, -backward);
    if (m_worldStreaming && !m_cameraLight.followCamera)
    {
        position = m_worldStreaming->FromReference(position);
    }
    ball.positionRange       = Vec4(position, m_cameraLight.range);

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

    lighting.WriteIndirectUniforms(m_indirectSceneUniformData);
    if (ready && HasLampShades())
    {
        WriteEnclosureRadii(m_indirectSceneUniformData);
    }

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

                    m_triangleRecordsDirty          = true;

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
    const uint8_t* data = m_pCamera->GetUniformData();
    return m_worldStreaming ? m_worldStreaming->ViewCamera(data) : data;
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
