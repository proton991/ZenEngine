#pragma once
#include "SceneInputs.h"
#include "Graphics/RenderCore/V2/Renderer/GBuffer.h"

namespace zen::rc
{
struct GBufferDraws;

struct GBufferFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;

    static GBufferTextures        Draw(RenderGraph&              graph,
                                       DeferredLightingRenderer& state,
                                       const RenderScene&        scene,
                                       const RenderView&         view,
                                       const GBufferDraws&       draws);
    static DebugOutputDescription BuildDebugView(RenderGraph&                    graph,
                                                 RDGTexture                      color,
                                                 const DeferredLightingRenderer& state,
                                                 const RenderScene&              scene,
                                                 const RenderView&               view,
                                                 const DebugSelection&           selection,
                                                 const GBufferTextures&          surfaces);

private:
    GBufferTextures m_surfaces;
};
} // namespace zen::rc
