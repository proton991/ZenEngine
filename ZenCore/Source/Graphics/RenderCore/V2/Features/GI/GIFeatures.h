#pragma once
#include "../SceneInputs.h"
#include "Graphics/RenderCore/V2/Renderer/GBuffer.h"

namespace zen::rc
{
class HybridGIRenderer;
class ScreenProbeGI;

// Radiance injection precedes both gather paths. Only a finished gather
// publishes LightingSources, including that view's active hybrid outputs.
struct VoxelRadiance
{
    VoxelGIRenderer*     gi{nullptr};
    SceneShadowRenderer* shadows{nullptr};
};

// One build borrows a view's histories. A null hybrid selects PBR. A prepared
// probe history selects native gathering, otherwise we trace pixel receivers.
struct GIGather
{
    VoxelRadiance     radiance;
    HybridGIRenderer* hybrid{nullptr};
    ScreenProbeGI*    probes{nullptr};
    bool              skyLight{false};
    bool              probeReset{false};
    bool              pixelReset{false};
    bool              noGuide{false};
    bool              specularSky{false};
    uint64_t          countBytes{0};
};

struct ScreenProbeLighting
{
    RDGBuffer diffuse;
    RDGBuffer specular;
    RDGBuffer sourceLights;
    RDGBuffer tileArgs;
    RDGBuffer roughTiles;
    RDGBuffer glossyTiles;
};

// The filter initializes the lists. The gather writes classified receivers
// before the final trace consumes them in the same graph.
struct GlossyLighting
{
    RDGBuffer raw;
    RDGBuffer filtered;
    RDGBuffer sourceLights;
    RDGBuffer uncoveredArgs;
    RDGBuffer uncoveredPixels;
    RDGBuffer edgeArgs;
    RDGBuffer edgePixels;
    bool      indirectUncovered{false};
};

struct VisibilityFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;
    SceneVisibility          visibility;
};

struct VoxelizationFeature final : RenderFeature
{
    static RenderFeatureType  Type();
    bool                      Build(RenderBuild& build) override;
    static void               Record(RenderGraph& graph, VoxelizerBase& voxelizer);
    static RDGComputePassDesc ComputePass(NameID shader, NameID tag);
    VoxelGIRenderer*          prepared{nullptr};
};

struct VoxelRadianceFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;
    static void              Record(RenderGraph& graph, VoxelGIRenderer& gi, SceneShadowRenderer* shadows = nullptr);
    VoxelRadiance            radiance;
};

struct WorldRadianceCacheFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;
    static GIGather          Record(RenderGraph&           graph,
                                    const RenderView&      view,
                                    HybridGIRenderer&      hybrid,
                                    const GBufferTextures& surfaces,
                                    VoxelRadiance          sources);
    GIGather                 gather;
    std::string              loggedFailure;
};

struct ScreenProbeFeature final : RenderFeature
{
    static RenderFeatureType   Type();
    bool                       Build(RenderBuild& build) override;
    static ScreenProbeLighting Record(RenderGraph& graph, const GIGather& gather);
    ScreenProbeLighting        probes;
};

struct GlossyReflectionsFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;
    static GlossyLighting    Record(RenderGraph& graph, const GIGather& gather, const ScreenProbeLighting& probes);
    GlossyLighting           glossy;
};

struct ScreenProbeGatherFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;
    static LightingSources   Record(RenderGraph&               graph,
                                    const GIGather&            gather,
                                    const ScreenProbeLighting& probes,
                                    const GlossyLighting&      glossy);
    LightingSources          probeSources;
};

struct PixelGatherFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;
    static LightingSources   Record(RenderGraph& graph, const GIGather& gather, LightingSources probeSources);
    LightingSources          sources;
};
} // namespace zen::rc
