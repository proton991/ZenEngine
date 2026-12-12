#pragma once
#include "SceneInputs.h"

namespace zen::rc
{
class HybridGIRenderer;

// Empty arguments select direct draws. A forward-only view can skip the G-buffer.
struct GBufferDraws
{
    bool                    enabled{false};
    const HybridGIRenderer* hybrid{nullptr};
    RDGBuffer               arguments;
};

struct SceneCullingFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;

    static GBufferDraws Cull(RenderGraph&              graph,
                             DeferredLightingRenderer& state,
                             RenderScene&              scene,
                             const RenderView&         view,
                             bool                      hybrid);

private:
    GBufferDraws m_draws;
};
} // namespace zen::rc
