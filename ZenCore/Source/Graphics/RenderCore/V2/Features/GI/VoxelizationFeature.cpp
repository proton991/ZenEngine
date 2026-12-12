#include "GIFeatures.h"
#include "Graphics/RenderCore/V2/Renderer/VoxelizerBase.h"
#include "Graphics/RenderCore/V2/Renderer/RendererUtils.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/RenderConfig.h"

namespace zen::rc
{
RenderFeatureType VoxelizationFeature::Type()
{
    return MakeSceneFeature<VoxelizationFeature>("Voxelization",
                                                 {RenderPort::Host<VoxelizerBase*>("voxelizer"),
                                                  RenderPort::Host<SceneVisibility>("visibility"),
                                                  RenderPort::Host<GBufferTextures>("surfaces")},
                                                 {RenderPort::Host<VoxelGIRenderer*>("voxelGI")});
}

bool VoxelizationFeature::Build(RenderBuild& build)
{
    VoxelizerBase* const*  voxelizer  = build.Input<VoxelizerBase*>("voxelizer");
    const SceneVisibility* visibility = build.Input<SceneVisibility>("visibility");
    const GBufferTextures* surfaces   = build.Input<GBufferTextures>("surfaces");
    const bool             valid = voxelizer && *voxelizer && visibility && surfaces && (!visibility->gi || surfaces->receiver);
    prepared                     = valid ? visibility->gi : nullptr;
    if (prepared && prepared->UsesVoxelLighting())
    {
        Record(build.Graph(), **voxelizer);
    }
    return valid && build.Output("voxelGI", prepared);
}

RDGComputePassDesc VoxelizationFeature::ComputePass(NameID shader, NameID tag)
{
    RDGComputePassDesc pass;

    pass.SetShaderProgramName(shader);

    pass.SetPassTag(tag);

    pass.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);

    return pass;
}

void VoxelizationFeature::Record(RenderGraph& graph, VoxelizerBase& voxelizer)
{

    if (voxelizer.BeginVoxelization(graph, RDGQueuePreference::ePreferAsyncCompute))
    {
        if (voxelizer.m_pScene->GetVoxelTriangleCount() != 0)
        {
            RDGComputePassDesc pass = ComputePass(
                voxelizer.UsesAveragedReflectance() ? "VoxelizationCompAveragedSP" : "VoxelizationCompSP", "VoxelizationComp");

            voxelizer.BindVoxelScene(pass);

            voxelizer.BindReflectanceSums(pass);

            voxelizer.BindOwners(pass);

            const uint32_t count = voxelizer.m_pScene->GetVoxelTriangleCount();

            // Dispatch count is bounded by Vulkan's minimum supported X workgroup limit.
            for (uint32_t first = 0; first < count; first += 65535)
            {
                const glm::uvec2 constants(first, count);

                const uint32_t groups = std::min(65535u, count - first);

                graph.AddComputePass(pass).RecordPassCommands([constants, groups](RDGPassCmdEncoder& encoder) {
                    encoder.SetPushConstants(constants);

                    encoder.Dispatch(groups, 1, 1);
                });
            }
        }

        voxelizer.ResolveSurface(graph, RDGQueuePreference::ePreferAsyncCompute);
    }
}

bool VoxelizerBase::BeginVoxelization(RenderGraph& graph, RDGQueuePreference queuePreference)
{
    bool result                    = false;

    const uint64_t sceneRevision   = m_pScene != nullptr ? m_pScene->GetGeometryRevision(GI_ALL) : 0;

    const uint64_t surfaceRevision = m_pScene != nullptr ? m_pScene->GetSurfaceRevision(GI_ALL) : 0;

    if ((m_needVoxelization || sceneRevision != m_sceneRevision || surfaceRevision != m_surfaceRevision)
        && !m_voxelizationPending && EnsureReady())
    {
        PrepareReflectance();

        RDGComputePassDesc reset;

        reset.SetShaderProgramName(m_useAveragedReflectance ? "VoxelClearOwnersAveragedSP" : "VoxelClearOwnersSP");

        reset.SetPassTag("ResetVoxelOwners");

        reset.SetQueuePreference(queuePreference);

        reset.BindStorageImage("voxelOwner", m_voxelTextures.pOwner->GetDefaultView(), RDGContentGuarantee::eFullWrite);

        RHITexture* classOwner =
            m_voxelTextures.pClassOwner != nullptr ? m_voxelTextures.pClassOwner : m_pClassOwnerPlaceholder;

        reset.BindStorageImage("voxelClassOwner", classOwner->GetDefaultView(), RDGContentGuarantee::eFullWrite);

        if (m_useAveragedReflectance)
        {
            reset.BindStorageBuffer("ReflectanceSums", m_pReflectanceSums, RDGContentGuarantee::eFullWrite);
        }

        const glm::uvec3 groups = GetVoxelVolumeDispatchGroups(m_voxelTexResolution, m_pRenderDevice->GetGPUInfo());

        graph.AddComputePass(std::move(reset)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(groups.x, groups.y, groups.z);
        });

        m_voxelizationPending    = true;

        m_pendingSceneRevision   = sceneRevision;

        m_pendingSurfaceRevision = surfaceRevision;

        m_needVoxelization       = false;

        result                   = true;
    }

    return result;
}

void VoxelizerBase::ResolveSurface(RenderGraph& graph, RDGQueuePreference queuePreference)
{
    if (m_pScene->GetVoxelTriangleCount() == 0)
    {
        for (RHITexture* texture :
             {m_voxelTextures.pAlbedo, m_voxelTextures.pNormal, m_voxelTextures.pEmissive, m_voxelTextures.pReflectance})
        {
            if (texture != nullptr)
            {
                graph.AddTransferPass("ClearEmptyVoxelSurface").ClearTexture(texture, Color(0));
            }
        }
    }
    else
    {
        RDGComputePassDesc resolve;

        const char* program = ProducesRadianceInputs()
                                ? (m_useAveragedReflectance ? "VoxelResolveSurfaceAveragedSP" : "VoxelResolveSurfaceSP")
                                : (m_useAveragedReflectance ? "VoxelResolveAlbedoAveragedSP" : "VoxelResolveAlbedoSP");

        resolve.SetShaderProgramName(program);

        resolve.SetPassTag("ResolveVoxelSurface");

        resolve.SetQueuePreference(queuePreference);

        BindVoxelScene(resolve);

        BindReflectanceSums(resolve);

        if (m_useAveragedReflectance)
        {
            resolve.BindStorageImage("voxelReflectance", m_voxelTextures.pReflectance->GetDefaultView(),
                                     RDGContentGuarantee::eFullWrite);
        }

        resolve.BindStorageImage("voxelOwner", m_voxelTextures.pOwner->GetDefaultView());

        resolve.BindStorageImage("voxelAlbedo", m_voxelTextures.pAlbedoView, RDGContentGuarantee::eFullWrite);

        if (ProducesRadianceInputs())
        {
            resolve.BindStorageImage("voxelNormal", m_voxelTextures.pNormalView, RDGContentGuarantee::eFullWrite);

            resolve.BindStorageImage("voxelEmissive", m_voxelTextures.pEmissiveView, RDGContentGuarantee::eFullWrite);
        }

        const glm::uvec3 groups = GetVoxelVolumeDispatchGroups(m_voxelTexResolution, m_pRenderDevice->GetGPUInfo());

        graph.AddComputePass(std::move(resolve)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(groups.x, groups.y, groups.z);
        });
    }
}

} // namespace zen::rc
