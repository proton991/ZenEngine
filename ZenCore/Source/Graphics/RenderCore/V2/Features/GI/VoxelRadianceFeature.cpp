#include "GIFeatures.h"
#include "Graphics/RenderCore/V2/Renderer/VoxelizerBase.h"
#include "Graphics/RenderCore/V2/Renderer/SceneShadowRenderer.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/RenderConfig.h"
#include "Graphics/Shared/EnvironmentSampling.h"
#include <bit>

namespace zen::rc
{
RenderFeatureType VoxelRadianceFeature::Type()
{
    return MakeSceneFeature<VoxelRadianceFeature>(
        "VoxelRadiance", {RenderPort::Host<VoxelGIRenderer*>("voxelGI"), RenderPort::Host<SceneShadowRenderer*>("shadows")},
        {RenderPort::Host<VoxelRadiance>("radiance")});
}

bool VoxelRadianceFeature::Build(RenderBuild& build)
{
    VoxelGIRenderer* const*     voxelGI = build.Input<VoxelGIRenderer*>("voxelGI");
    SceneShadowRenderer* const* shadows = build.Input<SceneShadowRenderer*>("shadows");
    const bool                  valid   = voxelGI && shadows;
    radiance                            = {};
    if (valid && *voxelGI)
    {
        Record(build.Graph(), **voxelGI, *shadows);
        radiance = {*voxelGI, *shadows};
    }
    return valid && build.Output("radiance", radiance);
}

void VoxelRadianceFeature::Record(RenderGraph& graph, VoxelGIRenderer& gi, SceneShadowRenderer* shadows)
{
    gi.m_shadowMaps        = shadows;
    gi.m_recordedRadiance  = false;
    gi.m_rayTotalsCleared  = false;
    gi.m_rayTotalsRecorded = false;
    gi.m_countedSkyCache   = false;
    gi.m_countedInjection  = false;
    if (gi.IsInitialized() && gi.m_scene != nullptr)
    {
        gi.m_uniforms.gridMinVoxelSize = Vec4(gi.m_voxelizer->GetSceneMinPoint(), gi.m_voxelizer->GetVoxelSize());

        gi.m_uniforms.volume =
            Vec4(static_cast<float>(gi.m_voxelizer->GetVoxelTexResolution()), gi.m_voxelizer->GetVoxelScale(),
                 static_cast<float>(gi.m_radianceMips.size()), gi.m_settings.indirectIntensity);

        // Only the normal-bias lane is used; the remaining lanes preserve the uniform layout.
        gi.m_uniforms.cone       = Vec4(0.0f, 0.0f, gi.m_settings.normalBiasVoxels, 0.0f);

        const bool voxelLighting = gi.UsesVoxelLighting();
        // Only Compute consumers need a secondary lighting cache.
        const bool meshShadows = (shadows != nullptr || gi.UsesRayShadows()) && gi.m_scene->GetVoxelTriangleCount() != 0;

        gi.PrepareLightCache(voxelLighting && meshShadows);

        gi.m_uniforms.limits = Vec4(0.0f, 0.0f, gi.m_settings.shadows ? 1.0f : 0.0f, gi.m_lightCacheActive ? 1.0f : 0.0f);

        gi.m_uniforms.lighting =
            Vec4(gi.m_settings.analyticLighting ? 1.0f : 0.0f, gi.m_settings.environmentLighting ? 1.0f : 0.0f,
                 gi.m_settings.emissiveLighting ? 1.0f : 0.0f, 1.0f);

        uint32_t lightingMask       = gi.m_hardwareFeatureMask;
        lightingMask               &= gi.m_settings.specularOcclusion ? ~0u : ~18u;
        lightingMask               &= gi.UsesReflections() ? ~0u : ~16u;
        gi.m_uniforms.indirect      = Vec4(gi.m_settings.indirectDiffuse ? 1.0f : 0.0f, static_cast<float>(lightingMask),
                                           static_cast<float>(gi.m_settings.samples), std::bit_cast<float>(gi.m_frame));

        gi.m_recordedGeometry       = gi.m_voxelizer->GetRecordedGeometryRevision();

        gi.m_recordedLighting       = gi.m_scene->GetLightingRevision();

        gi.m_recordedEnvironment    = gi.m_scene->GetEnvironmentRevision();

        const bool geometryChanged  = gi.m_geometryRevision != gi.m_recordedGeometry;

        // The Compute sky cache follows the published field generation.
        gi.m_recordedSkyVisibility    = gi.GetVisibilityGeneration();

        const bool skyChanged         = geometryChanged || gi.m_environmentRevision != gi.m_recordedEnvironment
                                     || gi.m_skyVisibility != gi.m_recordedSkyVisibility;

        const VoxelTextures& textures = gi.m_voxelizer->GetVoxelTextures();

        RHISampler* sampler           = gi.m_voxelizer->GetVoxelSampler();

        const glm::uvec3 groups =
            GetVoxelVolumeDispatchGroups(gi.m_voxelizer->GetVoxelTexResolution(), gi.m_device->GetGPUInfo());

        if (gi.CountsRays())
        {
            graph.AddTransferPass("ClearGIRayTotals")
                .CopyBuffer(gi.m_rayTotalsZeros, gi.m_rayTotals, {0, 0, VoxelGIRenderer::kRayTotalsBytes})
                .NeverCull();
            gi.m_rayTotalsCleared = true;
        }

        if (gi.UsesHardwareShadows()
            || (gi.UsesRayTracingPipeline() && (gi.m_settings.screenProbeGI || gi.m_settings.worldRadianceCache)))
        {
            gi.BuildLightOccluders(graph);
        }

        if (!voxelLighting && !gi.m_emptyLightingInitialized)
        {
            graph.AddTransferPass("InitializeUnusedGIInputs").ClearTexture(gi.m_emptyLighting, Color(0));
            gi.m_recordedEmptyLighting = true;
        }

        if (voxelLighting && geometryChanged)
        {
            gi.BuildMipChain(graph, gi.m_albedoMips, "VoxelFilterAlbedoSP", "VoxelOpacityMip");
        }

        gi.m_recordedTextureRevision = gi.m_scene->GetEnvironmentTextureRevision();
        if (gi.m_distributionTextureRevision != gi.m_recordedTextureRevision)
        {
            gi.BuildEnvironmentDistribution(graph);
            gi.m_recordedEnvironmentDistribution = true;
        }

        if (voxelLighting && skyChanged && gi.m_scene->GetVoxelTriangleCount() != 0 && gi.m_fieldActive)
        {
            RDGComputePassDesc sky;

            sky.SetShaderProgramName(gi.CountsRays() ? "VoxelSkyIrradianceFieldCountsSP" : "VoxelSkyIrradianceFieldSP");
            gi.m_countedSkyCache = gi.CountsRays();

            if (gi.CountsRays())
            {
                gi.BindRayTotals(sky);
            }
            gi.BindEnvironmentSamplingInputs(sky);
            sky.BindStorageImage("voxelOwner", textures.pOwner->GetDefaultView());
            // Owner receivers read scene geometry directly; the field holds no triangles.
            gi.m_field->BindCompositeInputs(sky);
            sky.BindStorageBuffer("VertexBuffer", gi.m_scene->GetVertexBuffer());
            sky.BindStorageBuffer("IndexBuffer", gi.m_scene->GetIndexBuffer());
            sky.BindStorageBuffer("NodeBuffer", gi.m_scene->GetNodesDataSSBO());
            sky.BindStorageBuffer("TriangleRecords", gi.m_scene->GetVoxelTriangleBuffer());

            sky.SetPassTag("VoxelSkyIrradiance");

            sky.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);

            gi.BindFrameData(sky);

            sky.BindSampledTexture("voxelAlbedo", sampler, textures.pAlbedoView);

            sky.BindSampledTexture("voxelNormal", sampler, textures.pNormalView);

            const EnvTexture& env = gi.m_scene->GetEnvTexture();
            sky.BindSampledTexture("coneEnvironmentMap", env.pPrefilteredSampler, env.pPrefiltered->GetDefaultView());

            sky.BindStorageImage("skyIrradiance", gi.m_skyIrradiance->GetDefaultView(), RDGContentGuarantee::eFullWrite);

            graph.AddComputePass(std::move(sky)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
                encoder.Dispatch(groups.x, groups.y, groups.z);
            });
        }
        else if (voxelLighting && skyChanged)
        {
            // Empty scenes have no cache receivers. Define the output without tracing a substitute.
            graph.AddTransferPass("VoxelSkyIrradiance")
                .SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute)
                .ClearTexture(gi.m_skyIrradiance, Color(0));
        }

        const bool radianceChanged = skyChanged || gi.m_lightingRevision != gi.m_recordedLighting;

        if (voxelLighting)
        {
            gi.PrepareRadianceHistory(graph, radianceChanged);
        }

        if (voxelLighting && radianceChanged)
        {
            gi.m_recordedRadiance = true;

            RDGComputePassDesc inject;

            inject.SetShaderProgramName(meshShadows
                                            ? (gi.m_voxelizer->UsesAveragedReflectance() ? "VoxelInjectMeshRadianceAveragedSP"
                                                                                         : "VoxelInjectMeshRadianceSP")
                                        : gi.m_voxelizer->UsesAveragedReflectance() ? "VoxelInjectRadianceAveragedSP"
                                                                                    : "VoxelInjectRadianceSP");
            gi.m_countedInjection = gi.CountsRays();

            inject.SetPassTag("VoxelInjectRadiance");

            inject.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);

            gi.BindFrameData(inject);

            inject.BindSampledTexture("voxelAlbedo", sampler, textures.pAlbedoView);

            inject.BindSampledTexture("voxelNormal", sampler, textures.pNormalView);

            inject.BindSampledTexture("voxelEmissive", sampler, textures.pEmissiveView);

            if (meshShadows)
            {
                gi.BindShadowInputs(inject, shadows);

                inject.BindStorageImage("voxelOwner", textures.pOwner->GetDefaultView());

                inject.BindStorageBuffer("VertexBuffer", gi.m_scene->GetVertexBuffer());
                inject.BindStorageBuffer("IndexBuffer", gi.m_scene->GetIndexBuffer());
                inject.BindStorageBuffer("NodeBuffer", gi.m_scene->GetNodesDataSSBO());

                inject.BindStorageBuffer("TriangleRecords", gi.m_scene->GetVoxelTriangleBuffer());

                inject.BindStorageImage("voxelClassOwner", textures.pClassOwner->GetDefaultView());
            }

            inject.BindStorageBuffer("LightVisibilityCache", gi.m_lightCache,
                                     gi.m_lightCacheActive ? RDGContentGuarantee::eFullWrite : RDGContentGuarantee::eNone);

            if (gi.m_voxelizer->UsesAveragedReflectance())
            {
                inject.BindSampledTexture("voxelReflectance", sampler, textures.pReflectance->GetDefaultView());
            }

            inject.BindSampledTexture("skyIrradiance", sampler, gi.m_skyIrradiance->GetDefaultView());

            inject.BindStorageImage("voxelRadiance", gi.m_radianceMips[0], RDGContentGuarantee::eFullWrite);

            graph.AddComputePass(std::move(inject)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
                encoder.Dispatch(groups.x, groups.y, groups.z);
            });

            if (!gi.m_lightCacheHistoryInitialized)
            {
                // Later injections copy the cache into its history; new history buffers start from this one.

                graph.AddTransferPass("InitializeLightCacheHistory")
                    .SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute)
                    .CopyBuffer(gi.m_lightCache, gi.m_previousLightCache, {0, 0, gi.m_lightCacheBytes});

                gi.m_recordedLightCacheHistoryInitialization = true;
            }

            gi.BuildMipChain(graph, gi.m_radianceMips, "VoxelFilterRadianceSP", "VoxelRadianceMip");
        }
    }
}

void VoxelGIRenderer::PrepareRadianceHistory(RenderGraph& graph, bool update)
{
    const uint32_t resolution = m_voxelizer->GetVoxelTexResolution();
    if (m_previousRadiance != nullptr && m_previousRadiance->GetWidth() != resolution)
    {
        m_device->DestroyTexture(m_previousRadiance);
        m_previousRadiance = nullptr;
    }
    if (m_previousRadiance == nullptr)
    {
        TextureFormat format;
        format.dimension = TextureDimension::e3D;
        format.format    = DataFormat::eR16G16B16A16SFloat;
        format.width = format.height = format.depth = resolution;
        format.mipmaps                              = 1;
        m_previousRadiance            = m_device->CreateTextureStorage(format, {.copyUsage = true}, "voxel_previous_radiance");
        m_previousRadianceInitialized = false;
    }
    if (m_previousRadiance != nullptr && !m_previousRadianceInitialized)
    {
        graph.AddTransferPass("InitializePreviousRadiance")
            .SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute)
            .ClearTexture(m_previousRadiance, Color(0));
        m_recordedPreviousRadianceInitialization = true;
    }
    // The current denoiser samples the same rays against the cache before and after injection.
    if (update && m_previousRadiance != nullptr && m_radianceValid)
    {
        RHITextureCopyRegion region{};
        region.size = RHIOffset3D(static_cast<int>(resolution));
        region.srcSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);
        region.srcSubresources.layerCount = 1;
        region.dstSubresources            = region.srcSubresources;
        graph.AddTransferPass("VoxelKeepPreviousRadiance")
            .SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute)
            .CopyTexture(m_radiance, m_previousRadiance, MakeVecView(&region, 1));
        if (m_lightCacheActive)
        {
            graph.AddTransferPass("VoxelKeepPreviousLightCache")
                .SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute)
                .CopyBuffer(m_lightCache, m_previousLightCache, {0, 0, m_lightCacheBytes});
        }
    }
}

void VoxelGIRenderer::BuildMipChain(RenderGraph&                       graph,
                                    const HeapVector<RHITextureView*>& views,
                                    NameID                             program,
                                    const char*                        tag)
{

    for (uint32_t mip = 1; mip < views.size(); ++mip)
    {
        RDGComputePassDesc pass;

        pass.SetShaderProgramName(program);

        pass.SetPassTag(NameID(fmt::format("{}_{}", tag, mip)));

        pass.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);

        pass.BindStorageImage("sourceVolume", views[mip - 1]);

        pass.BindStorageImage("targetVolume", views[mip], RDGContentGuarantee::eFullWrite);

        const glm::uvec3 groups =
            GetVoxelVolumeDispatchGroups(std::max(1u, m_voxelizer->GetVoxelTexResolution() >> mip), m_device->GetGPUInfo());

        graph.AddComputePass(std::move(pass)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(groups.x, groups.y, groups.z);
        });
    }
}

void VoxelGIRenderer::BuildLightOccluders(RenderGraph& graph)
{
    RDGBufferDesc      desc;
    constexpr uint32_t kLightOccluderSize = 64u;
    desc.name                             = "light_occluder_triangles";
    desc.size = uint64_t(MaxSceneLights) * 6u * kLightOccluderSize * kLightOccluderSize * 3u * sizeof(Vec4);
    desc.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
    m_lightOccluders               = graph.GetResourceManager()->CreateBuffer(desc);
    const bool            pipeline = UsesRayTracingPipeline();
    RDGComputePassDesc    compute;
    RDGRayTracingPassDesc rays;
    RDGDispatchPassDesc& pass = pipeline ? static_cast<RDGDispatchPassDesc&>(rays) : static_cast<RDGDispatchPassDesc&>(compute);
    pass.SetPassTag("LightOccluders");
    pass.SetShaderProgramName(pipeline ? (CountsRays() ? "LightOccludersPipelineCountsSP" : "LightOccludersPipelineSP")
                                       : (CountsRays() ? "LightOccludersCountsSP" : "LightOccludersSP"));
    if (CountsRays())
    {
        BindRayTotals(pass);
    }
    pass.BindValue("uGISettings", m_uniforms);
    pass.BindValue("uSceneData", m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    m_rayQuery.BindInputs(pass, *m_scene);
    pass.BindStorageBuffer("LightOccluders", m_lightOccluders, RDGContentGuarantee::eFullWrite);
    // Rebuild from this frame's published geometry and lights. No stale cache survives scene edits or declined frames.
    if (pipeline)
    {
        rays.SetShaderGroups({{RHIRayTracingShaderGroupType::eRayGeneration, 0},
                              {RHIRayTracingShaderGroupType::eMiss, 1},
                              {RHIRayTracingShaderGroupType::eHit, kUnusedRayTracingShader, 2, 3}});
        graph.AddRayTracingPass(std::move(rays)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
            encoder.TraceRays(kLightOccluderSize, kLightOccluderSize, MaxSceneLights * 6);
        });
    }
    else
    {
        graph.AddComputePass(std::move(compute)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(kLightOccluderSize / 8u, kLightOccluderSize / 8u, MaxSceneLights * 6);
        });
    }
}

void VoxelGIRenderer::BuildEnvironmentDistribution(RenderGraph& graph)
{
    const EnvTexture& env = m_scene->GetEnvTexture();

    RDGComputePassDesc columns;
    columns.SetShaderProgramName("EnvironmentColumnsSP");
    columns.SetPassTag("EnvironmentColumns");
    columns.BindSampledTexture("coneEnvironmentMap", env.pPrefilteredSampler, env.pPrefiltered->GetDefaultView());
    columns.BindStorageBuffer("EnvironmentColumns", m_environmentColumns, RDGContentGuarantee::eFullWrite);
    columns.BindStorageBuffer("EnvironmentHarmonics", m_environmentHarmonics, RDGContentGuarantee::eFullWrite);
    columns.BindStorageBuffer("EnvironmentLuminance", m_environmentLuminance, RDGContentGuarantee::eFullWrite);
    graph.AddComputePass(std::move(columns)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch((ZEN_ENVIRONMENT_IMPORTANCE_ROWS + 63u) / 64u, 1, 1);
    });

    RDGComputePassDesc rows;
    rows.SetShaderProgramName("EnvironmentRowsSP");
    rows.SetPassTag("EnvironmentRows");
    rows.BindStorageBuffer("EnvironmentColumns", m_environmentColumns);
    rows.BindStorageBuffer("EnvironmentRows", m_environmentRows, RDGContentGuarantee::eFullWrite);
    rows.BindStorageBuffer("EnvironmentHarmonics", m_environmentHarmonics);
    graph.AddComputePass(std::move(rows)).RecordPassCommands([](RDGPassCmdEncoder& encoder) { encoder.Dispatch(1, 1, 1); });

    RDGComputePassDesc tiles;
    tiles.SetShaderProgramName("EnvironmentTilesSP");
    tiles.SetPassTag("EnvironmentTiles");
    tiles.BindSampledTexture("coneEnvironmentMap", env.pPrefilteredSampler, env.pPrefiltered->GetDefaultView());
    tiles.BindStorageBuffer("EnvironmentColumns", m_environmentColumns);
    tiles.BindStorageBuffer("EnvironmentRows", m_environmentRows);
    tiles.BindStorageBuffer("EnvironmentLuminance", m_environmentLuminance);
    tiles.BindStorageBuffer("EnvironmentTiles", m_environmentTiles, RDGContentGuarantee::eFullWrite);
    tiles.BindStorageBuffer("EnvironmentSources", m_environmentSources, RDGContentGuarantee::eFullWrite);
    tiles.BindStorageBuffer("EnvironmentResidualColumns", m_environmentResidualColumns, RDGContentGuarantee::eFullWrite);
    tiles.BindStorageBuffer("EnvironmentResidualRows", m_environmentResidualRows, RDGContentGuarantee::eFullWrite);
    graph.AddComputePass(std::move(tiles)).RecordPassCommands([](RDGPassCmdEncoder& encoder) { encoder.Dispatch(1, 1, 1); });
}

} // namespace zen::rc
