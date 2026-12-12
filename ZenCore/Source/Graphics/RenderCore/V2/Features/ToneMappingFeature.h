#pragma once
#include "SceneInputs.h"

namespace zen::rc
{
struct ForwardColor;

// Push-constant values shared with forward_tonemap.frag.
enum class ToneMapMode : uint32_t
{
    eHDRToSRGB     = 0,
    eHDRToDisplay  = 1,
    eDisplayToSRGB = 2
};

void AddToneMapPass(RenderGraph&      graph,
                    const RenderView& view,
                    RHISampler*       sampler,
                    RDGTexture        source,
                    RDGTexture        target,
                    ToneMapMode       mode);

struct ToneMappingFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;

    static void Resolve(RenderGraph&              graph,
                        DeferredLightingRenderer& state,
                        const RenderScene&        scene,
                        const RenderView&         view,
                        const LightingSources&    sources,
                        const ForwardColor&       forward,
                        RDGTexture                color);
};
} // namespace zen::rc
