#include "ZenRender/Scene/SceneOpacityMicromap.h"
#include "ZenRender/Scene/SceneRayQuery.h"
#include <filesystem>
#include "ZenRender/Scene/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/RenderScene.h"
#include "Graphics/RenderCore/GeometryStreaming.h"
#include "Graphics/RenderCore/WorldStreaming.h"
#include "ZenRender/Features/RendererUtils.h"
#include "ZenRender/Features/Shared/MaterialSampling.h"
#include "ZenRender/Features/ForwardDrawCache.h"
#include "ZenRender/Features/GI/GIResourcePlanning.h"
#include "SceneGraph/Texture.h"
#include "AssetLib/AssetHash.h"
#include <algorithm>
#include <cmath>
#include <iterator>

namespace zen::rc
{
namespace
{
bool UsesOnlyImageTexels(float samplerIndex, const HeapVector<RHISampler*>& samplers)
{
    // The default sampler repeats. A clamped border can introduce a second value.
    bool valid = samplerIndex == 0.0f;
    if (samplerIndex >= 1.0f && double(samplerIndex) <= double(samplers.size()) && samplerIndex == std::floor(samplerIndex))
    {
        const RHISampler* sampler = samplers[static_cast<size_t>(samplerIndex) - 1];
        valid                     = sampler && sampler->GetCreateInfo().repeatU != RHISamplerRepeatMode::eClampToBorder
                                 && sampler->GetCreateInfo().repeatV != RHISamplerRepeatMode::eClampToBorder;
    }
    return valid;
}

bool RemapMaterialTextureIndex(int32_t& index, const HeapVector<uint32_t>& slots)
{
    bool valid = index == -1;
    if (!valid && index >= 0 && static_cast<size_t>(index) < slots.size())
    {
        index = static_cast<int32_t>(slots[static_cast<size_t>(index)]);
        valid = true;
    }
    return valid;
}

bool RemapMaterialFeatureTextureIndex(float& index, const HeapVector<uint32_t>& slots)
{
    bool valid = std::isfinite(index) && index == std::floor(index);
    if (valid && index != -1.0f)
    {
        valid = index >= 0.0f && static_cast<double>(index) < static_cast<double>(slots.size());
        if (valid)
        {
            index = static_cast<float>(slots[static_cast<size_t>(index)]);
        }
    }
    return valid;
}
} // namespace

bool RenderScene::SetTransparencySettings(const TransparencySettings& settings)
{
    const bool valid = ValidateTransparencySettings(settings);
    if (valid && settings != m_transparency)
    {
        m_transparency      = settings;
        m_transparencyDirty = true;
    }
    return valid;
}

const HeapVector<asset::AlphaMipStatistics>& RenderScene::TextureAlphaStatistics(uint32_t texture, const sg::Texture& source)
{
    HashMap<uint32_t, HeapVector<asset::AlphaMipStatistics>>::iterator found = m_textureAlphaStatistics.find(texture);
    if (found == m_textureAlphaStatistics.end())
    {
        HeapVector<asset::AlphaMipStatistics> statistics = source.alphaMips;
        if (statistics.empty())
        {
            SharedPtr<const asset::ImagePixels, MultiThreadCounter> pixels;
            const bool         deferred = source.UsesSharedPixels() && source.pixels->payloadSource;
            std::string        error;
            bool               valid = !deferred || asset::ResolveImagePixels(source.pixels, pixels, &error);
            const sg::Texture  resident(source, pixels);
            const sg::Texture& input  = deferred ? resident : source;
            const uint32_t     levels = static_cast<uint32_t>(std::max(size_t(1), input.GetMipBytes().size()));
            uint32_t           width  = input.width;
            uint32_t           height = input.height;
            for (uint32_t level = 0; valid && level < levels; ++level)
            {
                asset::AlphaMipStatistics mip;
                valid = asset::AnalyzeImageAlpha(input.format, width, height, input.GetLayerMipBytes(level),
                                                 input.GetAtlasRegion(), mip, error);
                statistics.push_back(mip);
                width  = std::max(1u, width / 2);
                height = std::max(1u, height / 2);
            }
            if (!valid)
            {
                statistics.clear();
                LOGD("Opacity statistics unavailable for '{}': {}", source.GetName(), error);
            }
        }
        found = m_textureAlphaStatistics.emplace(texture, std::move(statistics)).first;
    }
    return found->second;
}

bool RenderScene::HasAreaMask(const sg::MaterialData& material, const HeapVector<sg::Texture*>& sources)
{
    bool enabled = false;
    if (material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Mask))
    {
        const double slot =
            material.surfaceProperties.w > .5f ? double(material.featureTextures[2].properties.x) : double(material.bcTexIndex);
        if (slot >= 0 && slot < static_cast<double>(m_sceneTextures.size()) && slot < static_cast<double>(sources.size())
            && std::floor(slot) == slot)
        {
            const uint32_t     index  = static_cast<uint32_t>(slot);
            const sg::Texture* source = sources[index];
            // Only runtime-generated mips of a binary alpha channel are area
            // averages. Preserve authored chains and never hydrate deferred
            // image payloads solely for this optional classification.
            if (source && m_sceneTextures[index] && m_sceneTextures[index]->GetTexture()->GetNumMipmaps() > 1
                && source->GetMipBytes().empty() && source->GetAtlasRegion() == asset::ImageRegion{}
                && (source->alphaMips.size() == 1
                    || (!(source->UsesSharedPixels() && source->pixels->payloadSource) && !source->GetBytes().empty())))
            {
                const HeapVector<asset::AlphaMipStatistics>& stats = TextureAlphaStatistics(index, *source);
                if (stats.size() == 1)
                {
                    const asset::AlphaMipStatistics& base = stats.front();
                    enabled =
                        base.zeroTexels > 0 && base.zeroTexels < base.texels && base.oneTexels == base.texels - base.zeroTexels;
                }
            }
        }
    }
    return enabled;
}

bool RenderScene::IsNearlyBinaryTexture(uint32_t texture, const sg::TextureTransformData& transform)
{
    const sg::Texture*   sourceTexture = TextureSource(texture);
    bool                 valid = sourceTexture && texture < m_sceneTextures.size() && m_sceneTextures[texture] != nullptr;
    RHISamplerCreateInfo sampler      = RHISamplerCreateInfo::CreateLinearRepeat();
    const uint32_t       samplerIndex = static_cast<uint32_t>(transform.row0.w);
    if (samplerIndex > 0 && samplerIndex <= m_sceneSamplers.size())
    {
        sampler = m_sceneSamplers[samplerIndex - 1]->GetCreateInfo();
    }
    valid                  = valid && samplerIndex <= m_sceneSamplers.size() && (SamplerCoverageFlags(sampler) & 2u) != 0
                          && sampler.repeatU != RHISamplerRepeatMode::eClampToBorder && sampler.repeatV != RHISamplerRepeatMode::eClampToBorder;
    uint32_t sampledLevels = 0;
    if (valid)
    {
        sampledLevels             = sampler.maxLod == 0.0f ? 1u : m_sceneTextures[texture]->GetTexture()->GetNumMipmaps();
        const sg::Texture& source = *sourceTexture;
        // Generated GPU levels have no CPU alpha statistics. Reject incomplete coverage before resolving pixels.
        const size_t availableLevels =
            source.alphaMips.empty() ? std::max(size_t(1), source.GetMipBytes().size()) : source.alphaMips.size();
        valid = availableLevels >= sampledLevels;
    }
    if (valid)
    {
        const HeapVector<asset::AlphaMipStatistics>& statistics = TextureAlphaStatistics(texture, *sourceTexture);
        valid                                                   = !statistics.empty() && statistics.size() >= sampledLevels;
        for (uint32_t level = 0; valid && level < sampledLevels; ++level)
        {
            const asset::AlphaMipStatistics& mip = statistics[level];
            // A conservative range includes every mip the sampler can access. Unknown
            // runtime-generated levels keep blending. Count mixed bilinear footprints,
            // not just binary source texels or the texture's mostly empty background.
            const bool linear =
                sampler.minFilter == RHISamplerFilter::eLinear || sampler.magFilter == RHISamplerFilter::eLinear;
            const uint64_t zero = linear ? mip.zeroCells : mip.zeroTexels;
            const uint64_t one  = linear ? mip.oneCells : mip.oneTexels;
            valid               = mip.texels != 0 && zero <= mip.texels && one != 0 && one <= mip.texels - zero;
            if (valid)
            {
                const uint64_t visible = mip.texels - zero;
                valid                  = double(visible - one) / double(visible) < 0.02;
                // Trilinear interpolation can mix opposite endpoints between mips.
                // Only fully opaque levels establish nearly binary filtering then.
                valid = valid && (sampledLevels == 1 || sampler.mipFilter == RHISamplerFilter::eNearest || one == mip.texels);
            }
        }
    }
    return valid;
}

void RenderScene::RefreshTransparency()
{
    static_assert((1u << static_cast<uint32_t>(sg::MaterialFeatureTexture::Count)) < ZEN_MATERIAL_AREA_MASK);
    HeapVector<uint8_t> selected(m_materialsData.size(), 0);
    const bool          deferred = SupportsDeferredOpaque(m_materialsData);
    bool                hasMasks = false;
    for (uint32_t index = 0; index < m_materialsData.size(); ++index)
    {
        const sg::MaterialData& material = m_materialsData[index];
        bool                    split    = deferred && m_transparency.coreMode != TransparencyCoreMode::eDisabled
                                        && material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Blend)
                                        && IsBasicForwardMaterial(material) && material.volumeIridescence.x == 0.0f;
        if (split && m_transparency.coreMode == TransparencyCoreMode::eAutomatic)
        {
            split = material.baseColorFactor.a == 1.0f
                 && (material.bcTexIndex < 0
                     || IsNearlyBinaryTexture(static_cast<uint32_t>(material.bcTexIndex), material.textureTransforms[0]));
        }
        selected[index]  = split ? 1 : 0;
        hasMasks        |= material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Mask);
    }
    if (m_transparency.coreMode == TransparencyCoreMode::eAutomatic)
    {
        for (const sg::Node* node : GetRenderableNodes())
        {
            for (const sg::SubMesh* mesh : node->GetComponent<sg::Mesh>()->GetSubMeshes())
            {
                const uint32_t material = mesh->GetMaterial()->index;
                if (selected[material] != 0 && mesh->topology == sg::MeshTopology::Triangles)
                {
                    for (uint32_t index = 0; selected[material] != 0 && index < mesh->GetIndexCount(); ++index)
                    {
                        selected[material] = m_vertices[m_indices[mesh->GetFirstIndex() + index]].color.a == 1.0f ? 1 : 0;
                    }
                }
            }
        }
    }
    // Snapshot logical texture indices once, before GPU descriptor remapping.
    HeapVector<sg::Texture*> originals;
    if (hasMasks && !m_textureVersionTable && m_pScene)
    {
        originals = m_pScene->GetComponents<sg::Texture>();
    }
    const HeapVector<sg::Texture*>& sources = m_textureVersionTable ? m_textureSources : originals;
    for (uint32_t index = 0; index < m_materialsData.size(); ++index)
    {
        const float       cutoff   = selected[index] != 0 ? m_transparency.coreCutoff : 0.0f;
        sg::MaterialData& material = m_materialsData[index];
        const uint32_t    previous = static_cast<uint32_t>(material.textureSampling.w);
        const uint32_t    flags =
            (previous & ~ZEN_MATERIAL_AREA_MASK) | (HasAreaMask(material, sources) ? ZEN_MATERIAL_AREA_MASK : 0u);
        if (material.textureSampling.z != cutoff || previous != flags)
        {
            material.textureSampling.z = cutoff;
            material.textureSampling.w = static_cast<float>(flags);
            m_materialBuffers.MarkDirty(index * sizeof(sg::MaterialData), sizeof(sg::MaterialData));
            m_materialRevisions[index]  = m_surfaceRevision + 1;
            m_materialsDirty            = true;
            m_dirtySurfaceClasses      |= GI_ALL;
            std::fill(m_dirtyShadowInstances.begin(), m_dirtyShadowInstances.end(), ShadowVisibilityDirty);
        }
    }
    m_transparencyDirty = false;
}

bool RenderScene::GetTextureContentHash(uint32_t texture, uint64_t& hash)
{
    const HashMap<uint32_t, uint64_t>::const_iterator cached = m_textureContentHashes.find(texture);
    bool                                              valid  = cached != m_textureContentHashes.end();
    if (valid)
    {
        hash = cached->second;
    }
    else
    {
        const sg::Texture* source = TextureSource(texture);
        valid                     = source && texture < m_sceneTextures.size();
        if (valid)
        {
            SharedPtr<const asset::ImagePixels, MultiThreadCounter> pixels;
            const bool  deferred = source->UsesSharedPixels() && source->pixels->payloadSource;
            std::string error;
            valid = !deferred || asset::ResolveImagePixels(source->pixels, pixels, &error);
            const sg::Texture               resident(*source, pixels);
            const sg::Texture&              input = deferred ? resident : *source;
            const VectorView<const uint8_t> bytes = input.GetLayerMipBytes(0);
            valid                                 = valid && !bytes.empty();
            if (valid)
            {
                asset::AssetHash content;
                const uint32_t   description[] = {input.width, input.height, static_cast<uint32_t>(input.format)};
                content.Update(description, sizeof(description));
                content.Update(bytes.data(), bytes.size());
                hash                            = content.Finish();
                m_textureContentHashes[texture] = hash;
            }
            else
            {
                LOGW("Cannot fingerprint texture '{}' for opacity caching: {}", source->GetName(), error);
            }
        }
    }
    return valid;
}

std::string RenderScene::GetResourceError(const RHIGPUInfo& gpu, const sg::Scene& scene, uint64_t vertices, uint64_t indices)
{
    std::string error = GetSceneBindlessCapacityError(gpu.bindlessHeapCapacities, scene.GetComponents<sg::Texture>().size(),
                                                      scene.GetComponents<sg::Sampler>().size());

    for (const sg::Texture* texture : scene.GetComponents<sg::Texture>())
    {
        if (error.empty() && texture->GetAtlasRegion() != asset::ImageRegion{}
            && (gpu.subTexelPrecisionBits == 0 || gpu.subTexelPrecisionBits > 23))
        {
            error = fmt::format("Scene texture '{}' has a spatial region that requires representable GPU subtexel precision.",
                                texture->GetName());
        }
    }

    // Storage helpers align their allocation in a 32-bit size. Validate before that
    // programmer assertion and before any multiplication/narrowing at scene upload.
    uint64_t uvStride = 2;

    for (const sg::VertexTextureCoordinates& sets : scene.GetAssetData().vertexTexCoords)
    {
        uvStride = std::max(uvStride, uint64_t(sets.size()));
    }

    const uint64_t uvCount = vertices > (UINT64_MAX - 1) / uvStride ? UINT64_MAX : 1 + vertices * uvStride;

    uint64_t triangles     = 0;

    for (const sg::Node* node : scene.GetRenderableNodes())
    {
        for (const sg::SubMesh* mesh : node->GetComponent<sg::Mesh>()->GetSubMeshes())
        {
            if (mesh->topology == sg::MeshTopology::Triangles && triangles <= UINT32_MAX / sizeof(glm::uvec4))
            {
                triangles += mesh->GetIndexCount() / 3;
            }
        }
    }

    struct BufferSize
    {
        const char* name;
        uint64_t    count;
        uint32_t    stride;
        bool        padded;
    };

    const BufferSize buffers[] = {
        {"vertices", std::max(vertices, uint64_t(1)), sizeof(SceneVertex), false},
        {"indices", std::max(indices, uint64_t(1)), sizeof(uint32_t), false},
        {"texture coordinates", uvCount, sizeof(Vec2), true},
        {"nodes", std::max(uint64_t(scene.GetRenderableCount()), uint64_t(1)), sizeof(sg::NodeData), true},
        {"materials", std::max(uint64_t(scene.GetComponents<sg::Material>().size()), uint64_t(1)), sizeof(sg::MaterialData),
         true},
        {"scene triangle records", triangles, sizeof(glm::uvec4), true}};

    for (const BufferSize& buffer : buffers)
    {
        uint64_t bytes  = 0;

        const bool fits = buffer.padded
                            ? ValidateGIStorageBuffer(buffer.count, buffer.stride, gpu, bytes) == GIResourceStatus::eSuccess
                            : buffer.count <= gpu.maxStorageBufferRange / buffer.stride;

        if (error.empty() && !fits)
        {
            error = fmt::format("Scene {} exceed the supported GPU buffer size or allocation alignment limit.", buffer.name);
        }
    }

    return error;
}

bool RenderScene::HasRequiredResources() const
{
    bool valid = GetVertexBuffer() != nullptr && GetIndexBuffer() != nullptr && GetUVBuffer() != nullptr
              && GetNodesDataSSBO() != nullptr && GetMaterialsDataSSBO() != nullptr && !m_triangleRecordsDirty
              && (m_deferTriangleRecords || m_triangleRecordCount == 0 || m_pTriangleRecordBuffer != nullptr)
              && m_sceneTextures.size()
                     == (m_textureVersionTable ? m_textureSources.size() : m_pScene->GetComponents<sg::Texture>().size())
              && (m_worldStreaming ? m_sceneSamplers.size() >= m_pScene->GetComponents<sg::Sampler>().size()
                                   : m_sceneSamplers.size() == m_pScene->GetComponents<sg::Sampler>().size());

    for (RHITextureView* view : m_sceneTextures)
    {
        valid = valid && view != nullptr && view->GetTexture() != nullptr && view->GetTextureType() == RHITextureType::e2D
             && view->GetSubResourceRange().layerCount == 1;
    }

    for (RHISampler* sampler : m_sceneSamplers)
    {
        valid = valid && sampler != nullptr;
    }

    valid = valid && m_envTexture->IsComplete();

    return valid;
}

bool RenderScene::UploadMaterialBuffer(NameID name, const HeapVector<uint32_t>* slots, bool fullUpload)
{
    uint64_t materialBytes = 0;
    bool     valid         = m_pRenderDevice != nullptr
                          && ValidateGIStorageBuffer(std::max(m_materialsData.size(), size_t(1)), sizeof(sg::MaterialData),
                                                     m_pRenderDevice->GetGPUInfo(), materialBytes)
                                 == GIResourceStatus::eSuccess;
    const sg::MaterialData       emptyMaterial{};
    HeapVector<sg::MaterialData> remappedMaterials;
    const void*                  uploadData = m_materialsData.empty() ? &emptyMaterial : m_materialsData.data();

    // Physical slots can publish replacement images. Apply upload-time facts
    // only to the original views and always start from the edited CPU factors.
    if (valid && !slots && !m_textureVersionTable && !m_constantMetallicRoughness.empty())
    {
        for (size_t i = 0; i < m_materialsData.size(); ++i)
        {
            const sg::MaterialData& material = m_materialsData[i];
            const auto              found    = m_constantMetallicRoughness.find(material.mrTexIndex);
            if (found != m_constantMetallicRoughness.end() && material.surfaceProperties.w == 0.0f
                && static_cast<size_t>(material.mrTexIndex) < m_sceneTextures.size() && m_sceneTextures[material.mrTexIndex]
                && UsesOnlyImageTexels(material.textureTransforms[1].row0.w, m_sceneSamplers))
            {
                if (remappedMaterials.empty())
                {
                    remappedMaterials = m_materialsData;
                    uploadData        = remappedMaterials.data();
                }
                sg::MaterialData& gpu  = remappedMaterials[i];
                gpu.metallicFactor    *= found->second.x;
                gpu.roughnessFactor   *= found->second.y;
                gpu.mrTexIndex         = ZEN_MATERIAL_CONSTANT_MR;
            }
        }
    }
    if (valid && slots != nullptr && !m_materialsData.empty())
    {
        remappedMaterials = m_materialsData;
        for (sg::MaterialData& material : remappedMaterials)
        {
            valid = valid && RemapMaterialTextureIndex(material.bcTexIndex, *slots)
                 && RemapMaterialTextureIndex(material.mrTexIndex, *slots)
                 && RemapMaterialTextureIndex(material.normalTexIndex, *slots)
                 && RemapMaterialTextureIndex(material.occlusionTexIndex, *slots)
                 && RemapMaterialTextureIndex(material.emissiveTexIndex, *slots);
            for (sg::MaterialTextureData& binding : material.featureTextures)
            {
                valid = valid && RemapMaterialFeatureTextureIndex(binding.properties.x, *slots);
            }
            if (!valid)
            {
                break;
            }
        }
        uploadData = remappedMaterials.data();
    }

    if (valid)
    {
        const uint32_t size = static_cast<uint32_t>(materialBytes);
        if (fullUpload)
        {
            m_materialBuffers.MarkDirty(0, size);
        }
        valid = m_materialBuffers.Update(*m_pRenderDevice, uploadData, size, name);
    }

    return valid;
}

RenderScene::~RenderScene() = default;

void RenderScene::Destroy()
{
    m_frameLights = nullptr;
    m_worldStreaming.Reset();
    m_geometryStreaming.Reset();
    // Cancel and join readers while source descriptors and all current and
    // retiring image versions still belong to this scene.
    m_streaming.Reset();
    m_textureDemand.Reset();
    m_lastDemandFrame = UINT64_MAX;
    if (m_pRenderDevice != nullptr)
    {
        m_indexBuffers.Destroy(*m_pRenderDevice);

        m_pRenderDevice->DestroyBuffer(m_pTriangleRecordBuffer);

        m_vertexBuffers.Destroy(*m_pRenderDevice);

        m_uvBuffers.Destroy(*m_pRenderDevice);

        m_nodeBuffers.Destroy(*m_pRenderDevice);

        m_materialBuffers.Destroy(*m_pRenderDevice);

        m_pTriangleRecordBuffer = nullptr;

        m_triangleRecordCount   = 0;

        m_instanceTriangleRanges.clear();

        m_materialTriangleCounts.clear();

        ReleaseTextureVersions();
        m_sceneTextures.clear();
        m_constantMetallicRoughness.clear();
        m_streamableTextureIndices.clear();
        m_streamIndexedTextures = false;
        m_sceneTextureSlots     = {};
        m_textures.ReleaseSceneEnvironment(m_envTexture.Get());
        m_textures.Destroy();

        // The device owns the cached samplers.
        m_sceneSamplers.clear();
        m_rasterSamplers.clear();
    }
}
} // namespace zen::rc

namespace zen::rc
{
RayTransmissionMode RenderScene::GetRayTransmissionMode() const
{
    RayTransmissionMode result = RayTransmissionMode::Binary;
    if (m_pScene != nullptr)
    {
        for (const sg::Node* node : m_pScene->GetRenderableNodes())
        {
            const uint32_t instance = node->GetRenderableIndex();
            if (GetInstanceMask(instance) != 0)
            {
                const HeapVector<sg::SubMesh*>& subMeshes = node->GetComponent<sg::Mesh>()->GetSubMeshes();
                for (uint32_t subMeshIndex = 0; subMeshIndex < subMeshes.size(); ++subMeshIndex)
                {
                    const sg::SubMesh* primitive     = subMeshes[subMeshIndex];
                    const uint32_t     materialIndex = primitive->GetMaterial()->index;
                    if (primitive->topology == sg::MeshTopology::Triangles && primitive->GetIndexCount() != 0
                        && materialIndex < m_materialsData.size() && !IsGIEnclosureDisabled(instance, materialIndex)
                        && !IsRestingDecal(instance, subMeshIndex))
                    {
                        const sg::MaterialData& material = m_materialsData[materialIndex];
                        if (material.sheenColorTransmission.w > 0.0f && material.volumeIridescence.x > 0.0f)
                        {
                            result = RayTransmissionMode::Volume;
                            break;
                        }
                        if (MaterialIsTransmissive(material)
                            || material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Blend))
                        {
                            result = RayTransmissionMode::Thin;
                        }
                    }
                }
                if (result == RayTransmissionMode::Volume)
                {
                    break;
                }
            }
        }
    }
    else
    {
        for (const sg::MaterialData& material : m_materialsData)
        {
            if (material.sheenColorTransmission.w > 0.0f && material.volumeIridescence.x > 0.0f)
            {
                result = RayTransmissionMode::Volume;
                break;
            }
            if (MaterialIsTransmissive(material) || material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Blend))
            {
                result = RayTransmissionMode::Thin;
            }
        }
    }
    return result;
}

bool RenderScene::GetOpacityBakeInfo(uint64_t& digest, std::string& cache) const
{
    const bool valid = asset::HashAssetFile(std::string(SPV_SHADER_PATH) + SceneOpacityMicromap::kBakeModule, digest);
    if (valid)
    {
        cache = (std::filesystem::path(ZEN_CONFIG_PATH).parent_path().parent_path() / "Cache" / "OpacityMicromaps").string();
    }
    return valid;
}
} // namespace zen::rc
