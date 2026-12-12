#pragma once
#include "SceneInputs.h"
#include "Graphics/RenderCore/V2/Renderer/GBuffer.h"

namespace zen::rc
{
// Without a forward target, deferred lighting writes the view directly.
// Otherwise the linear background and depth are ready for ordered forward draws.
struct LightingPath
{
    LightingSources sources;
    RDGTexture      forward;
    RDGTexture      visibility;
    bool            deferredOpaque{false};
    bool            prefilled{false};
    bool            capture{false};
};

RDGTextureDesc ForwardColorDescription(const RenderView& view, NameID name);

struct LightingFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;

    static LightingPath Shade(RenderGraph&              graph,
                              DeferredLightingRenderer& state,
                              const RenderScene&        scene,
                              const RenderView&         view,
                              const GBufferTextures&    surfaces,
                              const LightingSources&    sources,
                              RDGTexture                color);

private:
    static RDGTexture BuildLightVisibility(RenderGraph&                    graph,
                                           const DeferredLightingRenderer& state,
                                           const RenderScene&              scene,
                                           const RenderView&               view,
                                           const LightingSources&          sources,
                                           const GBufferTextures&          surfaces);
    static void       AddLightingPass(RenderGraph&                    graph,
                                      const DeferredLightingRenderer& state,
                                      const RenderScene&              scene,
                                      const RenderView&               view,
                                      const GBufferTextures&          surfaces,
                                      RDGTexture                      color,
                                      const LightingPath&             path,
                                      bool                            captureValid,
                                      bool                            exportVisibility);

    LightingPath m_path;
};
} // namespace zen::rc
