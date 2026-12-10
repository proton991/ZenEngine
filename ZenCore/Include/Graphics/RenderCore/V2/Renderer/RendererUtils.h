#pragma once

#include "Graphics/RenderCore/V2/RenderGraph/RDGPassCompiler.h"
#include "ZenRHI/RHIDeviceDesc.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "ZenFoundation/Templates/HeapVector.h"
#include <algorithm>
#include <string>

namespace zen::rc
{
// Coverage bounds sample explicit LOD zero. Unsupported samplers keep the
// ordinary candidate test; bit zero selects linear magnification filtering.
inline uint32_t SamplerCoverageFlags(const RHISamplerCreateInfo& sampler)
{
    const bool supported = sampler.minLod == 0.0f && sampler.lodBias == 0.0f && sampler.maxLod >= 0.0f && !sampler.useAnisotropy
                        && !sampler.enableCompare && !sampler.unnormalizedUVW;
    return (sampler.magFilter == RHISamplerFilter::eLinear ? 1u : 0u) | (supported ? 2u : 0u);
}

struct SceneMeshDraw
{
    uint32_t nodeIndex;
    uint32_t materialIndex;
    uint32_t indexCount;
    uint32_t firstIndex;
    uint32_t firstTriangle{0};

    sg::MeshTopology topology{sg::MeshTopology::Triangles};

    bool castsShadows{true}; // sg::SubMesh::castsShadows; shadow maps skip light fixtures.
    bool restingDecal{false};
};

class HybridGIRenderer;

// Share material filtering and pipeline selection with diagnostic captures. Preserving draw
// order is required for captures whose depth policy makes the last fragment win.
void AddGBufferPass(RenderGraph&            graph,
                    RDGGraphicsPassDesc     desc,
                    const RenderScene&      scene,
                    const HybridGIRenderer* hybrid            = nullptr,
                    bool                    preserveDrawOrder = false);

// Commands and resource declarations must describe the same scene snapshot.
inline HeapVector<SceneMeshDraw> SnapshotSceneDraws(const RenderScene& scene,
                                                    uint32_t           classMask      = GI_ALL,
                                                    bool               trianglesOnly  = true,
                                                    bool               opaqueCoverage = true)
{
    HeapVector<SceneMeshDraw> draws;
    uint32_t                  firstTriangle = 0;

    for (sg::Node* node : scene.GetRenderableNodes())
    {
        const uint32_t                  instance  = node->GetRenderableIndex();
        const HeapVector<sg::SubMesh*>& subMeshes = node->GetComponent<sg::Mesh>()->GetSubMeshes();
        for (uint32_t subMeshIndex = 0; subMeshIndex < subMeshes.size(); ++subMeshIndex)
        {
            const sg::SubMesh*      mesh     = subMeshes[subMeshIndex];
            const sg::MaterialData& material = mesh->GetMaterial()->index < scene.GetMaterialsData().size()
                                                 ? scene.GetMaterialsData()[mesh->GetMaterial()->index]
                                                 : mesh->GetMaterial()->data;

            const bool solidCoverage         = material.surfaceProperties.y != static_cast<float>(sg::AlphaMode::Blend)
                                            && material.sheenColorTransmission.w == 0.0f;

            if ((scene.GetInstanceMask(instance) & classMask) != 0
                && (!trianglesOnly || (mesh->topology == sg::MeshTopology::Triangles && (!opaqueCoverage || solidCoverage))))
            {
                draws.push_back({instance, mesh->GetMaterial()->index, mesh->GetIndexCount(), mesh->GetFirstIndex(),
                                 firstTriangle, mesh->topology, scene.SubMeshCastsShadows(instance, subMeshIndex, *mesh)});
            }
            firstTriangle += mesh->topology == sg::MeshTopology::Triangles ? mesh->GetIndexCount() / 3 : 0;
        }
    }

    return draws;
}

inline void ClearPassResourceBindings(RDGPassDescBase& desc)
{
    desc.accelerationStructureBindings.clear();
    desc.UAVBufferBindings.clear();
    desc.sampledTexBindings.clear();
    desc.separateTexBindings.clear();
    desc.samplerBindings.clear();
    desc.UAVTexBindings.clear();
    desc.resourceBindings.clear();
    desc.resourceStorage.clear();
    desc.bufferStorage.clear();
    desc.textureViewStorage.clear();
    desc.indirectBuffers.clear();
    desc.logicalIndirectBuffers.clear();
}

inline void BindSceneTextureArray(RDGPassDescBase&                   desc,
                                  RHISampler*                        pSampler,
                                  const HeapVector<RHITextureView*>& views,
                                  const HeapVector<RHISampler*>&     samplers = {})
{
    // Slot zero is the fallback; glTF sampler indices begin at slot one.
    if (!views.empty())
    {
        desc.BindSeparateTexture("uTexture2DHeap", views);
    }
    desc.BindSampler("uSamplerHeap", pSampler);

    for (uint32_t index = 0; index < samplers.size(); ++index)
    {
        desc.BindSampler("uSamplerHeap", samplers[index], index + 1);
    }
}

// Checks the slot layout of BindSceneTextureArray against the backend's heaps. Returns an
// empty message when the scene's textures and samplers fit.
inline std::string GetSceneBindlessCapacityError(const RHIBindlessHeapCapacities& capacities,
                                                 size_t                           textureCount,
                                                 size_t                           samplerCount)
{
    std::string error;

    const uint32_t textureSlots = capacities.Get(RHIBindlessHeapType::eTexture2D);

    const uint32_t samplerSlots = capacities.Get(RHIBindlessHeapType::eSampler);

    if (textureCount > textureSlots)
    {
        error = fmt::format("The scene has {} textures, but the bindless texture heap holds {}. "
                            "Raise it with RHIDeviceDesc::SetBindlessHeapCapacities before initialization.",
                            textureCount, textureSlots);
    }
    else if (samplerCount >= samplerSlots)
    {
        error = fmt::format("The scene has {} samplers, but the bindless sampler heap holds {} besides the fallback "
                            "sampler. Raise it with RHIDeviceDesc::SetBindlessHeapCapacities before initialization.",
                            samplerCount, std::max(samplerSlots, 1u) - 1);
    }

    return error;
}

} // namespace zen::rc
