#include "SkyboxFeature.h"
#include "SceneInputs.h"
#include "Graphics/RenderCore/V2/Renderer/SkyboxRenderer.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "SceneGraph/Camera.h"

namespace zen::rc
{
RenderFeatureType SkyboxFeature::Type()
{
    return MakeSceneFeature<SkyboxFeature>("Skybox",
                                           {RenderPort::Host<SceneSelection>("selection"),
                                            RenderPort::Host<SkyboxRenderer*>("skybox"), RenderPort::Host<RenderView>("view"),
                                            RenderPort::Texture("color")},
                                           {RenderPort::Texture("color")});
}

bool SkyboxFeature::Build(RenderBuild& build)
{
    const SceneSelection*  selection = build.Input<SceneSelection>("selection");
    SkyboxRenderer* const* skybox    = build.Input<SkyboxRenderer*>("skybox");
    const RenderView*      view      = build.Input<RenderView>("view");
    const RDGTexture       color     = build.Texture("color");
    const bool             valid     = selection && selection->scene && skybox && *skybox && view && view->depth && color;
    if (valid)
    {
        const RenderScene& scene = *selection->scene;
        const EnvTexture&  env   = scene.GetEnvTexture();
        (*skybox)->RecordPendingEnvironment(build.Graph(), env);

        RHIGfxPipelineStates states{};
        states.primitiveType               = RHIDrawPrimitiveType::eTriangleList;
        states.rasterizationState.cullMode = RHIPolygonCullMode::eDisabled;
        states.depthStencilState = RHIGfxPipelineDepthStencilState::Create(true, false, RHIDepthCompareOperator::eLessOrEqual);
        states.colorBlendState.AddAttachment();
        states.dynamicStates.Enable(RHIDynamicState::eScissor, RHIDynamicState::eViewport);

        RDGGraphicsPassDesc pass{};
        pass.SetPassTag("SkyboxDraw");
        pass.SetShaderProgramName("SkyboxRenderSP");
        pass.AddColorOutput(color);
        pass.AddDepthStencilOutput(view->depth, RHIRenderTargetLoadOp::eClear, RHIRenderTargetStoreOp::eStore);
        pass.SetRenderArea(0, 0, view->width, view->height);
        pass.SetPipelineStates(states);
        pass.BindSampledTexture("samplerEnv", env.pPrefilteredSampler, env.pSkybox->GetDefaultView());
        pass.BindValue("uCameraData", scene.GetCameraUniformData(), sizeof(sg::CameraUniformData));
        pass.BindValue("uSceneData", scene.GetSceneUniformData(), sizeof(SceneUniformData));
        build.Graph().AddGraphicsPass(std::move(pass)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
            encoder.Draw(3, 1);
        });
    }
    return valid && build.Output("color", color);
}
} // namespace zen::rc
