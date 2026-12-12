#include "ShadowFeature.h"
#include "Graphics/RenderCore/V2/Renderer/SceneShadowRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/RendererUtils.h"
#include "Graphics/RenderCore/V2/ShaderProgram.h"
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <glm/gtc/matrix_access.hpp>

namespace zen::rc
{
namespace
{
using ShadowPlanes = std::array<Vec4, 6>;

ShadowPlanes GetShadowPlanes(const Mat4& viewProjection)
{
    const Vec4 x = glm::row(viewProjection, 0);
    const Vec4 y = glm::row(viewProjection, 1);
    const Vec4 z = glm::row(viewProjection, 2);
    const Vec4 w = glm::row(viewProjection, 3);
    // Shadow rasterization uses Vulkan's [0,w] clip-depth interval.
    return {w + x, w - x, w + y, w - y, z, w - z};
}

bool IntersectsShadowFace(const sg::AABB& bounds, const ShadowPlanes& planes)
{
    bool visible = glm::all(glm::lessThanEqual(bounds.GetMin(), bounds.GetMax()));
    if (visible)
    {
        const Vec3 center = bounds.GetCenter();
        const Vec3 extent = (bounds.GetMax() - bounds.GetMin()) * 0.5f;
        for (const Vec4& plane : planes)
        {
            const float distance = glm::dot(Vec3(plane), center) + plane.w;
            const float radius   = glm::dot(glm::abs(Vec3(plane)), extent);
            // Retain boxes touching a face edge, including planar/thin casters and cube seams.
            const float tolerance = 32.0f * std::numeric_limits<float>::epsilon()
                                  * (glm::dot(glm::abs(Vec3(plane)), glm::abs(center)) + std::abs(plane.w) + radius + 1.0f);
            visible               = visible && distance + radius >= -tolerance;
        }
    }
    return visible;
}

void RecordShadowDraws(RDGPassCmdEncoder& encoder, const HeapVector<SceneMeshDraw>& draws)
{
    for (const SceneMeshDraw& draw : draws)
    {
        const GBufferSP::PushConstantsData constants{draw.nodeIndex, draw.materialIndex};
        encoder.SetPushConstants(constants);
        encoder.DrawIndexed(draw.indexCount, 1, draw.firstIndex, 0, 0);
    }
}
} // namespace

RenderFeatureType ShadowFeature::Type()
{
    return MakeSceneFeature<ShadowFeature>(
        "Shadows",
        {RenderPort::Host<SceneSelection>("selection"), RenderPort::Host<ShadowResources>("shadowResources"),
         RenderPort::Host<SceneVisibility>("visibility"), RenderPort::Host<VoxelGIRenderer*>("voxelGI")},
        {RenderPort::Host<SceneShadowRenderer*>("shadows")});
}

bool ShadowFeature::Build(RenderBuild& build)
{
    const SceneSelection*   selection  = build.Input<SceneSelection>("selection");
    const ShadowResources*  resources  = build.Input<ShadowResources>("shadowResources");
    const SceneVisibility*  visibility = build.Input<SceneVisibility>("visibility");
    VoxelGIRenderer* const* voxelGI    = build.Input<VoxelGIRenderer*>("voxelGI");
    const bool              valid      = selection && resources && visibility && voxelGI;
    m_maps                             = nullptr;
    if (valid && selection->scene)
    {
        SceneShadowRenderer& maps       = resources->renderer;
        const bool           diagnostic = selection->debug.output == DebugOutput::eShadow;
        if (*voxelGI && !visibility->shadowMaps)
        {
            maps.Destroy();
        }
        else if (*voxelGI || (diagnostic && maps.Prepare(*selection->scene, true)))
        {
            Draw(build.Graph(), maps, *selection->scene);
            resources->recorded = true;
            m_maps              = &maps;
        }
    }
    return valid && build.Output("shadows", m_maps);
}

void ShadowFeature::DrawFace(RenderGraph&                     graph,
                             const SceneShadowRenderer&       maps,
                             const RenderScene&               scene,
                             uint32_t                         layer,
                             const HeapVector<SceneMeshDraw>& sceneDraws)
{
    RHIGfxPipelineStates pso{};
    pso.rasterizationState.cullMode = RHIPolygonCullMode::eDisabled;
    pso.depthStencilState           = RHIGfxPipelineDepthStencilState::Create(true, true, RHIDepthCompareOperator::eLess);
    pso.dynamicStates.Enable(RHIDynamicState::eScissor, RHIDynamicState::eViewport);
    RDGGraphicsPassDesc pass;
    pass.SetShaderProgramName("SceneShadowSP");
    pass.SetPassTag(NameID(fmt::format("SceneShadowFace_{}", layer)));
    pass.SetPipelineStates(pso);
    pass.SetRenderArea(0, 0, maps.m_resolution, maps.m_resolution);
    pass.AddDepthStencilOutput(maps.m_depth);
    const bool                          hasFace = layer < maps.m_faces.size();
    const SceneShadowRenderer::FaceData face    = hasFace ? maps.m_faces[layer] : SceneShadowRenderer::FaceData{};
    pass.BindValue("uShadowFace", face);
    pass.BindStorageBuffer("NodeBuffer", scene.GetNodesDataSSBO());
    pass.BindStorageBuffer("MaterialBuffer", scene.GetMaterialsDataSSBO());
    pass.BindStorageBuffer("UVBuffer", scene.GetUVBuffer());
    BindSceneTextureArray(pass, maps.m_materialSampler, scene.GetSceneTextureViews(), scene.GetSceneSamplers());
    pass.BindVertexBuffer(scene.GetVertexBuffer());
    pass.BindIndexBuffer(scene.GetIndexBuffer());
    HeapVector<SceneMeshDraw> draws;
    if (hasFace)
    {
        const ShadowPlanes planes = GetShadowPlanes(face.viewProjection);
        for (const SceneMeshDraw& draw : sceneDraws)
        {
            if (draw.castsShadows && !scene.IsGIEnclosureDisabled(draw.nodeIndex, draw.materialIndex)
                && (draw.nodeIndex >= maps.m_recordedCasters.size()
                    || IntersectsShadowFace(maps.m_recordedCasters[draw.nodeIndex].bounds, planes)))
            {
                draws.push_back(draw);
            }
        }
    }

    graph.AddGraphicsPass(std::move(pass)).RecordPassCommands([draws = std::move(draws)](RDGPassCmdEncoder& encoder) {
        RecordShadowDraws(encoder, draws);
    });

    // The graph's depth-attachment API renders one whole 2D texture. Copy each face into
    // its sampled array layer, using the same declared transfer path as the EVSM renderer.
    RHITextureCopyRegion region{};
    region.srcSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eDepth);
    region.dstSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eDepth);
    region.dstSubresources.baseArrayLayer = layer;
    region.size = {static_cast<int32_t>(maps.m_resolution), static_cast<int32_t>(maps.m_resolution), 1};
    graph.AddTransferPass(NameID(fmt::format("SceneShadowCopy_{}", layer)))
        .CopyTexture(maps.m_depth, maps.m_maps, MakeVecView(&region, 1));
}

void ShadowFeature::Draw(RenderGraph& graph, SceneShadowRenderer& maps, const RenderScene& scene)
{
    maps.m_recordedCasters = scene.GetShadowCasters();
    HeapVector<sg::AABB> changedBounds;
    for (size_t index = 0; index < std::max(maps.m_recordedCasters.size(), maps.m_committedCasters.size()); ++index)
    {
        const bool current  = index < maps.m_recordedCasters.size();
        const bool previous = index < maps.m_committedCasters.size();
        if (!current || !previous || maps.m_recordedCasters[index].revision != maps.m_committedCasters[index].revision
            || maps.m_recordedCasters[index].bounds != maps.m_committedCasters[index].bounds)
        {
            if (previous)
            {
                changedBounds.push_back(maps.m_committedCasters[index].bounds);
            }
            if (current && (!previous || maps.m_recordedCasters[index].bounds != maps.m_committedCasters[index].bounds))
            {
                changedBounds.push_back(maps.m_recordedCasters[index].bounds);
            }
        }
    }
    HeapVector<SceneMeshDraw> draws;
    bool                      snapshotDraws = false;
    HeapVector<uint32_t>      rendered;
    for (uint32_t layer = 0; layer < maps.m_maps->GetArrayLayers(); ++layer)
    {
        const bool hasFace = layer < maps.m_faces.size();
        bool       changed =
            hasFace
            && (layer >= maps.m_committedFaces.size()
                || std::memcmp(&maps.m_faces[layer], &maps.m_committedFaces[layer], sizeof(SceneShadowRenderer::FaceData))
                       != 0);
        if (hasFace && !changed && maps.m_validContents && !changedBounds.empty())
        {
            const ShadowPlanes planes = GetShadowPlanes(maps.m_faces[layer].viewProjection);
            for (size_t index = 0; index < changedBounds.size() && !changed; ++index)
            {
                changed = IntersectsShadowFace(changedBounds[index], planes);
            }
        }
        if (!maps.m_validContents || changed)
        {
            if (hasFace && !snapshotDraws)
            {
                draws         = SnapshotSceneDraws(scene, GI_ALL, true, false);
                snapshotDraws = true;
            }
            DrawFace(graph, maps, scene, layer, draws);
            rendered.push_back(layer);
        }
    }
    if (!rendered.empty())
    {
        // Lighting skips a local light's filter beyond the deepest depth under its taps (scene_shadows.glsl).
        // Reduce after every copy, so the pass reads initialized layers. Reducing all layers defines
        // the whole texture; later frames reduce only re-rendered layers.
        struct ReductionUniforms
        {
            glm::uvec4 layers[(MaxSceneShadowFaces + 3) / 4]{};
        } uniforms;
        for (uint32_t index = 0; index < rendered.size(); ++index)
        {
            uniforms.layers[index / 4][index % 4] = rendered[index];
        }
        const bool         complete = rendered.size() == maps.m_maps->GetArrayLayers();
        RDGComputePassDesc reduce;
        reduce.SetShaderProgramName("SceneShadowMaxDepthSP");
        reduce.SetPassTag("SceneShadowMaxDepth");
        reduce.BindSampledTexture("sceneShadowMaps", maps.m_depthSampler, maps.m_mapsView);
        reduce.BindStorageImage("sceneShadowMaxDepth", maps.m_maxDepthView,
                                complete ? RDGContentGuarantee::eFullWrite : RDGContentGuarantee::eNone);
        reduce.BindValue("uShadowReduction", uniforms);
        const uint32_t groups = (maps.m_resolution / 4 + 7) / 8;
        const uint32_t layers = static_cast<uint32_t>(rendered.size());
        graph.AddComputePass(std::move(reduce)).RecordPassCommands([groups, layers](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(groups, groups, layers);
        });
    }
}

DebugOutputDescription ShadowFeature::BuildDebugView(RenderGraph&               graph,
                                                     RDGTexture                 color,
                                                     const SceneShadowRenderer& maps,
                                                     const RenderScene&         scene,
                                                     const RenderView&          view,
                                                     const DebugSelection&      selection)
{
    DebugOutputDescription description;
    description.output = DebugOutput::eShadow;
    description.width = description.height = maps.m_resolution;
    description.format                     = DataFormat::eD32SFloat;
    description.interpretation =
        "Normalized radial distance for point/spot lights; normalized orthographic distance for directional lights.";
    description.reason    = "Select an enabled, non-zero shadow-casting light and a valid face.";
    uint32_t enabledIndex = 0;
    for (const LightEntry& entry : scene.GetLights().GetEntries())
    {
        if (entry.light.enabled)
        {
            if (entry.id == selection.lightId)
            {
                const Vec4 layers     = maps.m_uniforms.lights[enabledIndex];
                description.faceCount = static_cast<uint32_t>(layers.y);
                description.available = maps.m_maps != nullptr && selection.face < description.faceCount;
                if (description.available)
                {
                    DebugVisualizationData data;
                    data.range               = Vec4(selection.minimum, selection.maximum, 0, 0);
                    data.selection.y         = static_cast<uint32_t>(layers.x) + selection.face;
                    RDGGraphicsPassDesc pass = MakeDebugVisualizationPass(view, color, "RenderDebugArraySP", data);
                    pass.BindSampledTexture("sourceImage", maps.m_depthSampler, maps.m_mapsView);
                    AddDebugVisualizationPass(graph, std::move(pass));
                    description.reason.clear();
                }
            }
            ++enabledIndex;
        }
    }
    return description;
}

} // namespace zen::rc
