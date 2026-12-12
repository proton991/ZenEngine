#include "ScenePipeline.h"
#include "Features/SceneInputs.h"
#include "Features/WorkspaceFeature.h"
#include "Features/SkyboxFeature.h"
#include "Features/SceneCullingFeature.h"
#include "Features/GBufferFeature.h"
#include "Features/ShadowFeature.h"
#include "Features/GI/GIFeatures.h"
#include "Features/LightingFeature.h"
#include "Features/ForwardFeature.h"
#include "Features/ToneMappingFeature.h"
#include "Features/DebugFeature.h"
#include "Features/PresentationFeature.h"

namespace zen::rc
{
namespace
{
// Scene connections use the same port name at both ends. An empty producer
// names a host input, as in RenderSource.
RenderConnection Connect(NameID port, NameID producer = {})
{
    return {port, {producer, port}};
}
} // namespace

bool ConfigureScenePipeline(Renderer& renderer)
{
    RenderFeatureRegistry registry;
    const bool registered = registry.Register(WorkspaceFeature::Type()) && registry.Register(VisibilityFeature::Type())
                         && registry.Register(SkyboxFeature::Type()) && registry.Register(SceneCullingFeature::Type())
                         && registry.Register(GBufferFeature::Type()) && registry.Register(VoxelizationFeature::Type())
                         && registry.Register(ShadowFeature::Type()) && registry.Register(VoxelRadianceFeature::Type())
                         && registry.Register(WorldRadianceCacheFeature::Type())
                         && registry.Register(ScreenProbeFeature::Type()) && registry.Register(GlossyReflectionsFeature::Type())
                         && registry.Register(ScreenProbeGatherFeature::Type()) && registry.Register(PixelGatherFeature::Type())
                         && registry.Register(LightingFeature::Type()) && registry.Register(ForwardFeature::Type())
                         && registry.Register(ToneMappingFeature::Type()) && registry.Register(DebugFeature::Type())
                         && registry.Register(PresentationFeature::Type());

    RenderPipeline pipeline;
    pipeline.inputs                        = {RenderPort::Host<SceneSelection>("selection"),
                                              RenderPort::Host<RenderView>("view"),
                                              RenderPort::Host<ScenePresentation>("presentation"),
                                              RenderPort::Host<SkyboxRenderer*>("skybox"),
                                              RenderPort::Host<LightingResources>("lighting"),
                                              RenderPort::Host<ShadowResources>("shadowResources"),
                                              RenderPort::Host<GIResources>("gi"),
                                              RenderPort::Host<VoxelizerBase*>("voxelizer"),
                                              RenderPort::Host<DebugOutputDescription*>("description"),
                                              RenderPort::Host<bool>("drawSkybox")};

    const RenderConnection selection       = Connect("selection");
    const RenderConnection view            = Connect("view");
    const RenderConnection presentation    = Connect("presentation");
    const RenderConnection lighting        = Connect("lighting");
    const RenderConnection shadowResources = Connect("shadowResources");
    const RenderConnection workspace       = Connect("color", "Workspace");
    const RenderConnection visibility      = Connect("visibility", "Visibility");
    const RenderConnection surfaces        = Connect("surfaces", "GBuffer");
    const RenderConnection voxelGI         = Connect("voxelGI", "Voxelization");
    const RenderConnection shadows         = Connect("shadows", "Shadows");
    const RenderConnection gather          = Connect("gather", "WorldRadianceCache");
    const RenderConnection probes          = Connect("probes", "ScreenProbe");
    const RenderConnection sources         = Connect("sources", "PixelGather");

    pipeline.steps = {{"Workspace", "Workspace", {selection, view, presentation}},
                      {"Visibility", "Visibility", {selection, Connect("gi"), shadowResources}},
                      {"Skybox", "Skybox", {selection, Connect("skybox"), view, workspace}, {}, "drawSkybox", {workspace}},
                      {"SceneCulling", "SceneCulling", {selection, lighting, view, visibility}},
                      {"GBuffer", "GBuffer", {selection, lighting, view, Connect("draws", "SceneCulling")}},
                      {"Voxelization", "Voxelization", {Connect("voxelizer"), visibility, surfaces}},
                      {"Shadows", "Shadows", {selection, shadowResources, visibility, voxelGI}},
                      {"VoxelRadiance", "VoxelRadiance", {voxelGI, shadows}},
                      {"WorldRadianceCache",
                       "WorldRadianceCache",
                       {Connect("gi"), lighting, view, surfaces, Connect("radiance", "VoxelRadiance")}},
                      {"ScreenProbe", "ScreenProbe", {gather}},
                      {"GlossyReflections", "GlossyReflections", {gather, probes}},
                      {"ScreenProbeGather", "ScreenProbeGather", {gather, probes, Connect("glossy", "GlossyReflections")}},
                      {"PixelGather", "PixelGather", {gather, Connect("probeSources", "ScreenProbeGather")}},
                      {"Lighting", "Lighting", {selection, lighting, view, surfaces, sources, Connect("color", "Skybox")}},
                      {"Forward", "Forward", {selection, lighting, view, surfaces, Connect("path", "Lighting")}},
                      {"ToneMapping",
                       "ToneMapping",
                       {selection, lighting, view, sources, Connect("forwardColor", "Forward"), Connect("color", "Lighting")}},
                      {"Debug",
                       "Debug",
                       {selection, view, lighting, surfaces, sources, Connect("voxelizer"), shadows, Connect("description"),
                        Connect("color", "ToneMapping")}},
                      {"Presentation", "Presentation", {presentation, Connect("color", "Debug")}}};
    pipeline.results = {{"Presentation", "color"}};
    return registered && renderer.Configure(pipeline, registry);
}
} // namespace zen::rc
