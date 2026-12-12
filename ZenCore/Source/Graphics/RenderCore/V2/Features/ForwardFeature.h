#pragma once
#include "SceneInputs.h"
#include "Graphics/RenderCore/V2/Renderer/GBuffer.h"

namespace zen::rc
{
struct LightingPath;

// Display transparency blends after tone mapping. In that case HDR remains
// available for luminance capture and only display still needs sRGB encoding.
struct ForwardColor
{
    RDGTexture hdr;
    RDGTexture display;
    bool       capture{false};
};

struct ForwardFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;

    static ForwardColor Draw(RenderGraph&              graph,
                             DeferredLightingRenderer& state,
                             const RenderScene&        scene,
                             const RenderView&         view,
                             const GBufferTextures&    surfaces,
                             const LightingPath&       lighting);

private:
    ForwardColor m_color;
};
} // namespace zen::rc
