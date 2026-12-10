#include "Math/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/Renderer/GlossyReflections.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/Shared/ScreenProbeGI.h"

namespace zen::rc
{
GlossyReflections::GlossyReflections(RenderDevice* device) : m_device(device) {}
GlossyReflections::~GlossyReflections()
{
    Destroy();
}
void GlossyReflections::Destroy()
{
    for (uint32_t side = 0; side < 2; ++side)
    {
        m_device->DestroyBuffer(m_history[side]);
        m_history[side]             = nullptr;
        m_residualEnvironment[side] = false;
    }
    m_device->DestroyBuffer(m_indirectReset);
    m_indirectReset        = nullptr;
    m_extent               = glm::uvec2(0);
    m_sourceLights         = {};
    m_uncoveredArgs        = {};
    m_uncoveredPixels      = {};
    m_edgeArgs             = {};
    m_edgePixels           = {};
    m_indirectUncovered    = false;
    m_stationaryFrames     = 0;
    m_nextStationaryFrames = 0;
    m_valid                = false;
    m_recorded             = false;
}
uint64_t GlossyReflections::GetHistoryBytes() const
{
    return uint64_t(m_extent.x) * m_extent.y * 80u * 2u;
}
bool GlossyReflections::Prepare(glm::uvec2 extent)
{
    constexpr uint32_t spacing = ZEN_GLOSSY_RECEIVER_SPACING;
    const glm::uvec2   grid    = (extent + glm::uvec2(spacing - 1u)) / spacing;
    bool               ready   = true;
    if (m_extent != grid)
    {
        Destroy();
        const uint64_t bytes = uint64_t(grid.x) * grid.y * 80u;
        ready                = bytes != 0 && bytes <= m_device->GetGPUInfo().maxStorageBufferRange;
        for (uint32_t side = 0; side < 2 && ready; ++side)
        {
            m_history[side] = m_device->CreateStorageBuffer(uint32_t(bytes), nullptr, "GlossyHistory");
            ready           = m_history[side] != nullptr;
        }
        if (ready)
        {
            const glm::uvec4    initialArgs(0u, 1u, 1u, 0u);
            RHIBufferCreateInfo resetInfo{};
            resetInfo.size         = sizeof(glm::uvec4);
            resetInfo.tag          = "GlossyIndirectReset";
            resetInfo.allocateType = RHIBufferAllocateType::eGPU;
            resetInfo.usageFlags.SetFlags(RHIBufferUsageFlagBits::eTransferSrcBuffer,
                                          RHIBufferUsageFlagBits::eTransferDstBuffer);
            m_indirectReset = m_device->CreateBuffer(resetInfo);
            ready           = m_indirectReset != nullptr
                           && m_device->UpdateBuffer(m_indirectReset, sizeof(initialArgs),
                                                     reinterpret_cast<const uint8_t*>(&initialArgs));
        }
        if (ready)
        {
            m_extent = grid;
        }
        else
        {
            Destroy();
            LOGE("Unable to allocate glossy reflection history for {}x{}", extent.x, extent.y);
        }
    }
    return ready;
}
void GlossyReflections::Bind(RDGPassDescBase&           pass,
                             const HybridGIUniformData& receiver,
                             RHISampler*                sampler,
                             const RenderScene&         scene,
                             uint32_t                   passParameter) const
{
    BindHybridReceiverGuides(pass, sampler, receiver);
    pass.BindSampledTexture("receiverAlbedo", sampler, "offscreen_albedo");
    Uniforms uniforms = m_uniforms;
    uniforms.extent.w = passParameter;
    pass.BindValue("uGlossyData", uniforms);
    pass.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    pass.BindStorageBuffer("GlossyCurrent", m_history[m_current]);
    pass.BindStorageBuffer("GlossyPrevious", m_history[1u - m_current]);
}
void GlossyReflections::BindGather(RDGPassDescBase& pass, bool bindUncovered, bool roughOnly) const
{
    pass.BindValue("uGlossyData", m_uniforms);
    pass.BindStorageBuffer("GlossyCurrent", m_history[m_current]);
    pass.BindStorageBuffer("GlossyPrevious", m_history[1u - m_current]);
    if (!roughOnly)
    {
        pass.BindStorageBuffer("GlossyFiltered", m_filtered);
    }
    if (bindUncovered)
    {
        pass.BindStorageBuffer("GlossyUncoveredArgs", m_uncoveredArgs);
        pass.BindStorageBuffer("GlossyUncoveredPixels", m_uncoveredPixels, RDGContentGuarantee::eProducedElements);
        if (!roughOnly)
        {
            pass.BindStorageBuffer("GlossyEdgeArgs", m_edgeArgs);
            pass.BindStorageBuffer("GlossyEdgePixels", m_edgePixels, RDGContentGuarantee::eProducedElements);
        }
    }
}
void GlossyReflections::BindUncoveredWrite(RDGPassDescBase& pass) const
{
    pass.BindValue("uGlossyData", m_uniforms);
    pass.BindStorageBuffer("GlossyUncoveredArgs", m_uncoveredArgs);
    pass.BindStorageBuffer("GlossyUncoveredPixels", m_uncoveredPixels, RDGContentGuarantee::eProducedElements);
}
void GlossyReflections::Dispatch(RDGComputePassDesc&& pass, glm::uvec2 extent, glm::uvec2 groupExtent) const
{
    const glm::uvec2 groups = (extent + groupExtent - glm::uvec2(1u)) / groupExtent;
    m_device->GetCurrentFrameRDG()->AddComputePass(std::move(pass)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(groups.x, groups.y, 1);
    });
}
void GlossyReflections::BindTrace(RDGPassDescBase&           pass,
                                  VoxelGIRenderer&           voxelGI,
                                  RenderScene&               scene,
                                  const WorldRadianceCache&  cache,
                                  const HybridGIUniformData& receiver,
                                  RHISampler*                sampler,
                                  RDGBuffer                  raw,
                                  RDGTexture                 specular,
                                  bool                       fullWriteRaw,
                                  bool                       bindEdgeList) const
{
    Bind(pass, receiver, sampler, scene, bindEdgeList ? m_uniforms.extent.w : 0u);
    cache.Bind(pass);
    if (specular)
    {
        pass.BindStorageImage("probeSpecular", specular);
        pass.BindStorageBuffer("GlossyUncoveredArgs", bindEdgeList ? m_edgeArgs : m_uncoveredArgs);
        pass.BindStorageBuffer("GlossyUncoveredPixels", bindEdgeList ? m_edgePixels : m_uncoveredPixels,
                               RDGContentGuarantee::eConsumeProducedElements);
        if (voxelGI.UsesRayTracingPipeline())
        {
            pass.BindStorageBuffer("GlossyRaw", m_raw);
        }
    }
    else
    {
        pass.BindStorageBuffer("GlossyRaw", raw,
                               fullWriteRaw ? RDGContentGuarantee::eFullWrite : RDGContentGuarantee::eNone);
    }
    if (voxelGI.UsesRayTracingPipeline())
    {
        voxelGI.BindHardwareRayInputs(pass, false, true);
        voxelGI.BindLightingInputs(pass, true);
        voxelGI.BindEnvironmentSamplingInputs(pass);
        voxelGI.BindSecondaryBRDF(pass);
        const EnvTexture& env = scene.GetEnvTexture();
        pass.BindSampledTexture("envIrradianceMap", env.pIrradianceSampler, env.pIrradiance->GetDefaultView());
        if (bool(m_sourceLights))
        {
            pass.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
        }
        else
        {
            pass.BindStorageBuffer("ScreenProbeSourceLights", m_history[1u - m_current]);
        }
    }
    else
    {
        voxelGI.BindNativeFieldInputs(pass, true);
    }
}

void GlossyReflections::RecordTrace(VoxelGIRenderer&           voxelGI,
                                    RenderScene&               scene,
                                    const WorldRadianceCache&  cache,
                                    const HybridGIUniformData& receiver,
                                    RHISampler*                sampler,
                                    RDGBuffer                  raw,
                                    RDGTexture                 specular) const
{
    RenderGraph& graph = *m_device->GetCurrentFrameRDG();
    VERIFY_EXPR(bool(raw) != bool(specular));
    const uint32_t bits = m_device->GetGPUInfo().supportBufferInt64Atomics ? 64u : 32u;
    if (!specular && voxelGI.UsesRayTracingPipeline())
    {
        RDGResourceManager&       resources = *graph.GetResourceManager();
        const RayTransmissionMode mode      = scene.GetRayTransmissionMode();
        const char*               suffix    = mode == RayTransmissionMode::Binary
                                                ? "Binary"
                                                : (mode == RayTransmissionMode::Thin ? "Thin" : "");
        const uint64_t            cellCount = uint64_t(m_extent.x) * m_extent.y;
        RDGBufferDesc             hitDesc;
        hitDesc.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
        hitDesc.name                 = "glossy_primary_hits";
        hitDesc.size                 = cellCount * 32u;
        const RDGBuffer primaryHits  = resources.CreateBuffer(hitDesc);
        hitDesc.name                 = "glossy_direct_hits";
        hitDesc.size                 = cellCount * 16u;
        const RDGBuffer directHits   = resources.CreateBuffer(hitDesc);
        hitDesc.name                 = "glossy_shade_list";
        hitDesc.size                 = cellCount * sizeof(uint32_t);
        const RDGBuffer shadeList    = resources.CreateBuffer(hitDesc);
        hitDesc.name                 = "glossy_bounce_list";
        hitDesc.size                 = cellCount * sizeof(uint32_t);
        const RDGBuffer bounceList   = resources.CreateBuffer(hitDesc);
        const bool      useIndirectRT = m_device->GetGPUInfo().rayTracing.indirect;
        RDGBufferDesc   argsDesc;
        argsDesc.size = sizeof(glm::uvec4);
        argsDesc.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eIndirectBuffer,
                                     RHIBufferUsageFlagBits::eTransferDstBuffer);
        if (useIndirectRT)
        {
            argsDesc.usageFlags.SetFlag(RHIBufferUsageFlagBits::eDeviceAddress);
        }
        argsDesc.name              = "glossy_shade_args";
        const RDGBuffer shadeArgs  = resources.CreateBuffer(argsDesc);
        argsDesc.name              = "glossy_bounce_args";
        const RDGBuffer bounceArgs = resources.CreateBuffer(argsDesc);

        const RDGBuffer resetSource = resources.ImportBuffer(m_indirectReset);
        graph.AddTransferPass("GlossyResetArgs")
            .SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute)
            .CopyBuffer(resetSource, shadeArgs, {0, 0, sizeof(glm::uvec4)})
            .CopyBuffer(resetSource, bounceArgs, {0, 0, sizeof(glm::uvec4)});

        RDGRayTracingPassDesc traceHits;
        traceHits.SetShaderProgramName(NameID(fmt::format("GlossyTraceHits{}SP", bits)));
        traceHits.SetPassTag("GlossyTraceHits");
        traceHits.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
        Bind(traceHits, receiver, sampler, scene);
        cache.Bind(traceHits);
        voxelGI.BindHardwareRayInputs(traceHits, false);
        voxelGI.BindLightingInputs(traceHits, true);
        voxelGI.BindEnvironmentSamplingInputs(traceHits);
        traceHits.BindStorageBuffer("GlossyRaw", raw, RDGContentGuarantee::eFullWrite);
        traceHits.BindStorageBuffer("GlossyPrimaryHits", primaryHits, RDGContentGuarantee::eProducedElements);
        traceHits.BindStorageBuffer("GlossyDirectHits", directHits, RDGContentGuarantee::eProducedElements);
        traceHits.BindStorageBuffer("GlossyShadeArgs", shadeArgs);
        traceHits.BindStorageBuffer("GlossyShadeList", shadeList, RDGContentGuarantee::eProducedElements);
        traceHits.BindStorageBuffer("GlossyBounceArgs", bounceArgs);
        traceHits.BindStorageBuffer("GlossyBounceList", bounceList, RDGContentGuarantee::eProducedElements);
        SetHybridRayTracingGroups(traceHits, 1);
        const glm::uvec2 traceExtent = m_extent;
        graph.AddRayTracingPass(std::move(traceHits)).RecordPassCommands([traceExtent](RDGPassCmdEncoder& encoder) {
            encoder.TraceRays(traceExtent.x, traceExtent.y, 1);
        });

        RDGComputePassDesc shadeHits;
        shadeHits.SetShaderProgramName(NameID(fmt::format("GlossyShadeHits{}{}SP", suffix, bits)));
        shadeHits.SetPassTag("GlossyShadeHits");
        shadeHits.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
        Bind(shadeHits, receiver, sampler, scene);
        cache.Bind(shadeHits);
        voxelGI.BindHardwareRayInputs(shadeHits, false, true);
        voxelGI.BindLightingInputs(shadeHits, true);
        voxelGI.BindEnvironmentSamplingInputs(shadeHits);
        voxelGI.BindSecondaryBRDF(shadeHits);
        if (bool(m_sourceLights))
        {
            shadeHits.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
        }
        else
        {
            shadeHits.BindStorageBuffer("ScreenProbeSourceLights", m_history[1u - m_current]);
        }
        shadeHits.BindStorageBuffer("GlossyRaw", raw);
        shadeHits.BindStorageBuffer("GlossyPrimaryHits", primaryHits, RDGContentGuarantee::eConsumeProducedElements);
        shadeHits.BindStorageBuffer("GlossyDirectHits", directHits, RDGContentGuarantee::eConsumeProducedElements);
        shadeHits.BindStorageBuffer("GlossyShadeArgs", shadeArgs);
        shadeHits.BindStorageBuffer("GlossyShadeList", shadeList, RDGContentGuarantee::eConsumeProducedElements);
        shadeHits.BindStorageBuffer("GlossyBounceArgs", bounceArgs);
        shadeHits.BindStorageBuffer("GlossyBounceList", bounceList, RDGContentGuarantee::eProducedElements);
        shadeHits.UseIndirectBuffer(shadeArgs);
        graph.AddComputePass(std::move(shadeHits)).RecordPassCommands([shadeArgs](RDGPassCmdEncoder& encoder) {
            encoder.DispatchIndirect(shadeArgs, 0);
        });

        if (useIndirectRT)
        {
            RDGRayTracingPassDesc bounce;
            bounce.SetShaderProgramName(NameID(fmt::format("GlossyBounce{}{}SP", suffix, bits)));
            bounce.SetPassTag("GlossyBounce");
            bounce.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
            BindTrace(bounce, voxelGI, scene, cache, receiver, sampler, raw, {}, false);
            bounce.BindStorageBuffer("GlossyBounceArgs", bounceArgs);
            bounce.BindStorageBuffer("GlossyBounceList", bounceList, RDGContentGuarantee::eConsumeProducedElements);
            bounce.UseIndirectBuffer(bounceArgs);
            SetHybridRayTracingGroups(bounce, 1);
            graph.AddRayTracingPass(std::move(bounce)).RecordPassCommands([bounceArgs](RDGPassCmdEncoder& encoder) {
                encoder.TraceRaysIndirect(bounceArgs, 0);
            });
        }
        else
        {
            RDGComputePassDesc bounce;
            bounce.SetShaderProgramName(NameID(fmt::format("GlossyBounceQuery{}{}SP", suffix, bits)));
            bounce.SetPassTag("GlossyBounce");
            bounce.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
            BindTrace(bounce, voxelGI, scene, cache, receiver, sampler, raw, {}, false);
            bounce.BindStorageBuffer("GlossyBounceArgs", bounceArgs);
            bounce.BindStorageBuffer("GlossyBounceList", bounceList, RDGContentGuarantee::eConsumeProducedElements);
            bounce.UseIndirectBuffer(bounceArgs);
            graph.AddComputePass(std::move(bounce)).RecordPassCommands([bounceArgs](RDGPassCmdEncoder& encoder) {
                encoder.DispatchIndirect(bounceArgs, 0);
            });
        }
    }
    else
    {
        const char*      stage         = specular ? "GlossyUncovered" : "GlossyTrace";
        const glm::uvec2 extent        = specular ? glm::uvec2(receiver.resolution) : m_extent;
        const bool       useIndirect   = bool(specular) && m_indirectUncovered;
        const bool       useIndirectRT = voxelGI.UsesRayTracingPipeline() && m_device->GetGPUInfo().rayTracing.indirect;
        if (useIndirectRT)
        {
            const RayTransmissionMode mode   = scene.GetRayTransmissionMode();
            const char*               suffix = mode == RayTransmissionMode::Binary
                                                 ? "Binary"
                                                 : (mode == RayTransmissionMode::Thin ? "Thin" : "");
            if (useIndirect)
            {
                RDGRayTracingPassDesc simple;
                simple.SetShaderProgramName(NameID(fmt::format("GlossyUncoveredSimple{}{}SP", suffix, bits)));
                simple.SetPassTag(stage);
                BindTrace(simple, voxelGI, scene, cache, receiver, sampler, raw, specular, true, false);
                SetHybridRayTracingGroups(simple, 1);
                simple.UseIndirectBuffer(m_uncoveredArgs);
                const RDGBuffer uncoveredArgs = m_uncoveredArgs;
                graph.AddRayTracingPass(std::move(simple)).RecordPassCommands([uncoveredArgs](RDGPassCmdEncoder& encoder) {
                    encoder.TraceRaysIndirect(uncoveredArgs, 0);
                });

                const uint64_t pixelCount  = uint64_t(receiver.resolution.x) * receiver.resolution.y;
                const uint32_t splitPixels = m_uniforms.extent.w;
                if (splitPixels != 0)
                {
                    const uint64_t      maxEdgeShadeItems = uint64_t(splitPixels) * 4u;
                    RDGResourceManager& resources         = *graph.GetResourceManager();
                    RDGBufferDesc       argsDesc;
                    argsDesc.size = sizeof(glm::uvec4);
                    argsDesc.usageFlags.SetFlags(
                        RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eIndirectBuffer,
                        RHIBufferUsageFlagBits::eTransferDstBuffer, RHIBufferUsageFlagBits::eDeviceAddress);
                    argsDesc.name                   = "glossy_edge_shade_args";
                    const RDGBuffer edgeShadeArgs   = resources.CreateBuffer(argsDesc);
                    argsDesc.name                   = "glossy_edge_bounce_args";
                    const RDGBuffer edgeBounceArgs  = resources.CreateBuffer(argsDesc);
                    argsDesc.name                   = "glossy_edge_combine_args";
                    const RDGBuffer edgeCombineArgs = resources.CreateBuffer(argsDesc);

                    RDGBufferDesc listDesc;
                    listDesc.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
                    listDesc.name                   = "glossy_edge_shade_items";
                    listDesc.size                   = maxEdgeShadeItems * 48u;
                    const RDGBuffer edgeShadeItems  = resources.CreateBuffer(listDesc);
                    listDesc.name                   = "glossy_edge_shade_out";
                    listDesc.size                   = maxEdgeShadeItems * 16u;
                    const RDGBuffer edgeShadeOut    = resources.CreateBuffer(listDesc);
                    listDesc.name                   = "glossy_edge_bounce_list";
                    listDesc.size                   = maxEdgeShadeItems * sizeof(uint32_t);
                    const RDGBuffer edgeBounceList  = resources.CreateBuffer(listDesc);
                    listDesc.name                   = "glossy_edge_combine_list";
                    listDesc.size                   = uint64_t(splitPixels) * sizeof(glm::uvec2);
                    const RDGBuffer edgeCombineList = resources.CreateBuffer(listDesc);

                    const RDGBuffer resetSource = resources.ImportBuffer(m_indirectReset);
                    graph.AddTransferPass("GlossyResetEdgeArgs")
                        .CopyBuffer(resetSource, edgeShadeArgs, {0, 0, sizeof(glm::uvec4)})
                        .CopyBuffer(resetSource, edgeBounceArgs, {0, 0, sizeof(glm::uvec4)})
                        .CopyBuffer(resetSource, edgeCombineArgs, {0, 0, sizeof(glm::uvec4)});

                    RDGComputePassDesc coverage;
                    coverage.SetShaderProgramName("GlossyEdgeCoverageSP");
                    coverage.SetPassTag("GlossyEdgeCoverage");
                    Bind(coverage, receiver, sampler, scene);
                    voxelGI.BindHardwareRayInputs(coverage, false, false);
                    voxelGI.BindLightingInputs(coverage, true);
                    coverage.BindStorageBuffer("GlossyRaw", m_raw);
                    coverage.BindStorageBuffer("GlossyUncoveredArgs", m_edgeArgs);
                    coverage.BindStorageBuffer("GlossyUncoveredPixels", m_edgePixels,
                                               RDGContentGuarantee::eConsumeProducedElements);
                    coverage.BindStorageImage("probeSpecular", specular);
                    coverage.BindStorageBuffer("GlossyEdgeShadeArgs", edgeShadeArgs);
                    coverage.BindStorageBuffer("GlossyEdgeShadeItems", edgeShadeItems, RDGContentGuarantee::eProducedElements);
                    coverage.BindStorageBuffer("GlossyEdgeCombineArgs", edgeCombineArgs);
                    coverage.BindStorageBuffer("GlossyEdgeCombineList", edgeCombineList,
                                               RDGContentGuarantee::eProducedElements);
                    coverage.UseIndirectBuffer(m_edgeArgs);
                    const RDGBuffer edgeArgs = m_edgeArgs;
                    graph.AddComputePass(std::move(coverage)).RecordPassCommands([edgeArgs](RDGPassCmdEncoder& encoder) {
                        encoder.DispatchIndirect(edgeArgs, 0);
                    });

                    RDGComputePassDesc shadeHits;
                    shadeHits.SetShaderProgramName(NameID(fmt::format("GlossyEdgeShadeHits{}{}SP", suffix, bits)));
                    shadeHits.SetPassTag("GlossyEdgeShadeHits");
                    Bind(shadeHits, receiver, sampler, scene);
                    cache.Bind(shadeHits);
                    voxelGI.BindHardwareRayInputs(shadeHits, false, true);
                    voxelGI.BindLightingInputs(shadeHits, true);
                    voxelGI.BindEnvironmentSamplingInputs(shadeHits);
                    voxelGI.BindSecondaryBRDF(shadeHits);
                    if (bool(m_sourceLights))
                    {
                        shadeHits.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
                    }
                    else
                    {
                        shadeHits.BindStorageBuffer("ScreenProbeSourceLights", m_history[1u - m_current]);
                    }
                    shadeHits.BindStorageBuffer("GlossyEdgeShadeArgs", edgeShadeArgs);
                    shadeHits.BindStorageBuffer("GlossyEdgeShadeItems", edgeShadeItems,
                                                RDGContentGuarantee::eConsumeProducedElements);
                    shadeHits.BindStorageBuffer("GlossyEdgeShadeOut", edgeShadeOut, RDGContentGuarantee::eProducedElements);
                    shadeHits.BindStorageBuffer("GlossyEdgeBounceArgs", edgeBounceArgs);
                    shadeHits.BindStorageBuffer("GlossyEdgeBounceList", edgeBounceList, RDGContentGuarantee::eProducedElements);
                    shadeHits.UseIndirectBuffer(edgeShadeArgs);
                    graph.AddComputePass(std::move(shadeHits)).RecordPassCommands([edgeShadeArgs](RDGPassCmdEncoder& encoder) {
                        encoder.DispatchIndirect(edgeShadeArgs, 0);
                    });

                    RDGComputePassDesc bounce;
                    bounce.SetShaderProgramName(NameID(fmt::format("GlossyEdgeBounceQuery{}{}SP", suffix, bits)));
                    bounce.SetPassTag("GlossyEdgeBounce");
                    Bind(bounce, receiver, sampler, scene);
                    cache.Bind(bounce);
                    voxelGI.BindHardwareRayInputs(bounce, false, true);
                    voxelGI.BindLightingInputs(bounce, true);
                    voxelGI.BindEnvironmentSamplingInputs(bounce);
                    voxelGI.BindSecondaryBRDF(bounce);
                    const EnvTexture& env = scene.GetEnvTexture();
                    bounce.BindSampledTexture("envIrradianceMap", env.pIrradianceSampler, env.pIrradiance->GetDefaultView());
                    if (bool(m_sourceLights))
                    {
                        bounce.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
                    }
                    else
                    {
                        bounce.BindStorageBuffer("ScreenProbeSourceLights", m_history[1u - m_current]);
                    }
                    bounce.BindStorageBuffer("GlossyEdgeShadeItems", edgeShadeItems,
                                             RDGContentGuarantee::eConsumeProducedElements);
                    bounce.BindStorageBuffer("GlossyEdgeShadeOut", edgeShadeOut, RDGContentGuarantee::eProducedElements);
                    bounce.BindStorageBuffer("GlossyEdgeBounceArgs", edgeBounceArgs);
                    bounce.BindStorageBuffer("GlossyEdgeBounceList", edgeBounceList,
                                             RDGContentGuarantee::eConsumeProducedElements);
                    bounce.UseIndirectBuffer(edgeBounceArgs);
                    graph.AddComputePass(std::move(bounce)).RecordPassCommands([edgeBounceArgs](RDGPassCmdEncoder& encoder) {
                        encoder.DispatchIndirect(edgeBounceArgs, 0);
                    });

                    RDGComputePassDesc combine;
                    combine.SetShaderProgramName("GlossyEdgeCombineSP");
                    combine.SetPassTag("GlossyEdgeCombine");
                    combine.BindStorageImage("probeSpecular", specular);
                    combine.BindStorageBuffer("GlossyEdgeShadeOut", edgeShadeOut, RDGContentGuarantee::eConsumeProducedElements);
                    combine.BindStorageBuffer("GlossyEdgeCombineArgs", edgeCombineArgs);
                    combine.BindStorageBuffer("GlossyEdgeCombineList", edgeCombineList,
                                              RDGContentGuarantee::eConsumeProducedElements);
                    combine.UseIndirectBuffer(edgeCombineArgs);
                    graph.AddComputePass(std::move(combine)).RecordPassCommands([edgeCombineArgs](RDGPassCmdEncoder& encoder) {
                        encoder.DispatchIndirect(edgeCombineArgs, 0);
                    });
                }
                if (splitPixels < pixelCount)
                {
                    RDGComputePassDesc edges;
                    edges.SetShaderProgramName(NameID(fmt::format("{}Query{}{}SP", stage, suffix, bits)));
                    edges.SetPassTag("GlossyUncoveredEdges");
                    BindTrace(edges, voxelGI, scene, cache, receiver, sampler, raw, specular, true, true);
                    edges.UseIndirectBuffer(m_edgeArgs);
                    const RDGBuffer edgeArgs = m_edgeArgs;
                    graph.AddComputePass(std::move(edges)).RecordPassCommands([edgeArgs](RDGPassCmdEncoder& encoder) {
                        encoder.DispatchIndirect(edgeArgs, sizeof(glm::uvec4));
                    });
                }
            }
            else
            {
                RDGRayTracingPassDesc trace;
                trace.SetShaderProgramName(NameID(fmt::format("{}{}{}SP", stage, suffix, bits)));
                trace.SetPassTag(stage);
                BindTrace(trace, voxelGI, scene, cache, receiver, sampler, raw, specular);
                SetHybridRayTracingGroups(trace, 1);
                graph.AddRayTracingPass(std::move(trace)).RecordPassCommands([extent](RDGPassCmdEncoder& encoder) {
                    encoder.TraceRays(extent.x, extent.y, 1);
                });
            }
        }
        else
        {
            RDGComputePassDesc trace;
            if (voxelGI.UsesRayTracingPipeline())
            {
                const RayTransmissionMode mode   = scene.GetRayTransmissionMode();
                const char*               suffix = mode == RayTransmissionMode::Binary
                                                     ? "Binary"
                                                     : (mode == RayTransmissionMode::Thin ? "Thin" : "");
                trace.SetShaderProgramName(NameID(fmt::format("{}Query{}{}SP", stage, suffix, bits)));
            }
            else
            {
                trace.SetShaderProgramName(NameID(fmt::format("{}Field{}SP", stage, bits)));
            }
            trace.SetPassTag(stage);
            BindTrace(trace, voxelGI, scene, cache, receiver, sampler, raw, specular);
            if (useIndirect)
            {
                trace.UseIndirectBuffer(m_uncoveredArgs);
                const RDGBuffer args = m_uncoveredArgs;
                graph.AddComputePass(std::move(trace)).RecordPassCommands([args](RDGPassCmdEncoder& encoder) {
                    encoder.DispatchIndirect(args, 0);
                });
            }
            else
            {
                const glm::uvec2 groupExtent =
                    voxelGI.UsesRayTracingPipeline() ? (specular ? glm::uvec2(32u, 1u) : glm::uvec2(16u, 8u)) : glm::uvec2(8u);
                Dispatch(std::move(trace), extent, groupExtent);
            }
        }
    }
}

void GlossyReflections::RecordClear(RenderGraph& graph) const
{
    RDGComputePassDesc clear;
    clear.SetShaderProgramName("GlossyClearSP");
    clear.SetPassTag("GlossyInitialize");
    Uniforms uniforms{};
    uniforms.extent = glm::uvec4(m_extent, 0u, 0u);
    clear.BindValue("uGlossyData", uniforms);
    clear.BindStorageBuffer("GlossyCurrent", m_history[m_current], RDGContentGuarantee::eFullWrite);
    clear.BindStorageBuffer("GlossyPrevious", m_history[1u - m_current], RDGContentGuarantee::eFullWrite);
    const uint32_t groups = (m_extent.x * m_extent.y + 255u) / 256u;
    graph.AddComputePass(std::move(clear)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(groups, 1, 1);
    });
}

void GlossyReflections::Record(VoxelGIRenderer&           voxelGI,
                               RenderScene&               scene,
                               const WorldRadianceCache&  cache,
                               const HybridGIUniformData& receiver,
                               RHISampler*                sampler,
                               bool                       reset,
                               bool                       residualEnvironment,
                               bool                       sampleRoughReceivers,
                               RDGBuffer                  sourceLights)
{
    RenderGraph&           graph     = *m_device->GetCurrentFrameRDG();
    RDGResourceManager&    resources = *graph.GetResourceManager();
    const VoxelGISettings& settings  = voxelGI.GetSettings();
    m_sceneRevision[m_current] =
        scene.GetGeometryRevision() + scene.GetSurfaceRevision() + scene.GetLightingRevision() + scene.GetEnvironmentRevision();
    m_residualEnvironment[m_current] = residualEnvironment;
    uint32_t historyState            = 0u;
    if (m_valid && !reset && m_residualEnvironment[m_current] == m_residualEnvironment[1u - m_current])
    {
        historyState = m_sceneRevision[m_current] == m_sceneRevision[1u - m_current] ? 1u : 2u;
    }
    m_uniforms.extent =
        glm::uvec4(m_extent, historyState | (residualEnvironment ? 4u : 0u) | (sampleRoughReceivers ? 8u : 0u), 0u);
    m_uniforms.control = Vec4(settings.temporal ? 1 : 0, settings.filter ? 1 : 0, float(ZEN_GLOSSY_ROUGHNESS_LIMIT), .06f);
    const Vec4              clip0       = receiver.reconstruction.inverseViewProjection * Vec4(0.0f, 0.0f, 0.5f, 1.0f);
    const Vec4              clip1       = receiver.reconstruction.inverseViewProjection * Vec4(0.0f, 1.0f, 0.5f, 1.0f);
    const Vec3              world0      = Vec3(clip0) / std::max(std::abs(clip0.w), 1e-6f);
    const Vec3              world1      = Vec3(clip1) / std::max(std::abs(clip1.w), 1e-6f);
    const float             halfHeight  = glm::length(world1 - world0);
    const SceneUniformData& sceneData   = *reinterpret_cast<const SceneUniformData*>(scene.GetIndirectSceneUniformData());
    const bool              perspective = sceneData.viewPos.w >= 0.5f;
    float                   projScale   = 0.0f;
    if (!perspective)
    {
        projScale = 0.5f * float(m_extent.y) / std::max(halfHeight, 1e-4f);
    }
    else
    {
        const float tanHalfFov = halfHeight / std::max(glm::length(world0 - Vec3(sceneData.viewPos)), 1e-4f);
        projScale              = 0.5f * float(m_extent.y) / glm::clamp(tanHalfFov, 0.1f, 4.0f);
    }
    const RHIGPUInfo& gpu            = m_device->GetGPUInfo();
    const uint64_t    pixelListBytes = uint64_t(receiver.resolution.x) * receiver.resolution.y * sizeof(uint32_t);
    const bool        useIndirectRT  = voxelGI.UsesRayTracingPipeline() && gpu.rayTracing.indirect;
    m_indirectUncovered              = pixelListBytes != 0 && pixelListBytes <= gpu.maxStorageBufferRange;
    // Each queued edge can produce up to four distinct shading records. Partition the compact
    // pixel list before tracing, so both paths own complete pixels and every record fits.
    // The continuation dispatch consumes 32 records per group along X. Vulkan guarantees 65535 groups.
    constexpr uint64_t maxEdgeRecords  = 65535u * 32u;
    constexpr uint64_t edgeRecordBytes = 48u;
    const uint64_t     pixelCount      = pixelListBytes / sizeof(uint32_t);
    const uint64_t recordBudget = std::min({pixelCount, maxEdgeRecords, uint64_t(gpu.maxStorageBufferRange) / edgeRecordBytes});
    const bool     packedEdges =
        useIndirectRT && gpu.rayQuery.IsUsable() && receiver.resolution.x <= 16383u && receiver.resolution.y <= 16383u;
    m_uniforms.extent.w = packedEdges ? uint32_t(recordBudget / 4u) : 0u;
    m_uniforms.projection =
        Vec4(projScale, perspective ? 1.0f : 0.0f, m_indirectUncovered ? 1.0f : 0.0f, useIndirectRT ? 0.0f : 1.0f);
    RDGBufferDesc desc;
    desc.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
    desc.name                 = "glossy_raw";
    desc.size                 = uint64_t(m_extent.x) * m_extent.y * 32u;
    m_raw                     = resources.CreateBuffer(desc);
    desc.name                 = "glossy_repaired";
    const RDGBuffer repaired  = resources.CreateBuffer(desc);
    desc.name                 = "glossy_filtered";
    m_filtered                = resources.CreateBuffer(desc);
    RDGBufferDesc argsDesc;
    argsDesc.name = "glossy_uncovered_args";
    argsDesc.size = sizeof(glm::uvec4);
    argsDesc.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eIndirectBuffer);
    if (useIndirectRT)
    {
        argsDesc.usageFlags.SetFlag(RHIBufferUsageFlagBits::eDeviceAddress);
    }
    m_uncoveredArgs = resources.CreateBuffer(argsDesc);
    argsDesc.name   = "glossy_edge_args";
    argsDesc.size   = 2u * sizeof(glm::uvec4);
    m_edgeArgs      = resources.CreateBuffer(argsDesc);
    RDGBufferDesc pixelsDesc;
    pixelsDesc.name = "glossy_uncovered_pixels";
    pixelsDesc.size = m_indirectUncovered ? pixelListBytes : sizeof(uint32_t);
    pixelsDesc.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
    m_uncoveredPixels = resources.CreateBuffer(pixelsDesc);
    pixelsDesc.name   = "glossy_edge_pixels";
    m_edgePixels      = resources.CreateBuffer(pixelsDesc);
    const glm::uvec2 tileGrid = (m_extent + glm::uvec2(7u)) / 8u;
    RDGBufferDesc    tileMaskDesc;
    tileMaskDesc.name = "glossy_tile_mask";
    tileMaskDesc.size = std::max<uint64_t>(1u, uint64_t(tileGrid.x) * tileGrid.y) * sizeof(uint32_t);
    tileMaskDesc.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
    const RDGBuffer tileMask = resources.CreateBuffer(tileMaskDesc);
    m_sourceLights           = sourceLights;
    RecordTrace(voxelGI, scene, cache, receiver, sampler, m_raw, {});
    RDGComputePassDesc temporal;
    temporal.SetShaderProgramName("GlossyTemporalSP");
    temporal.SetPassTag("GlossyTemporal");
    temporal.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
    Bind(temporal, receiver, sampler, scene);
    temporal.BindStorageBuffer("GlossyRaw", m_raw);
    temporal.BindStorageBuffer("GlossyTileMask", tileMask, RDGContentGuarantee::eFullWrite);
    Dispatch(std::move(temporal), m_extent);
    // Bound lag on rough reflections. A sharp reflection retains the edges of its reflected scene.
    // On settled stationary views where every rough pixel has reached kGlossyHistoryFrames, GlossyClamp is a no-op.
    const bool stationaryStep = historyState == 1u && receiver.resolution.w != 0u && settings.temporal
                             && receiver.reflection.x != 0u && receiver.reflection.y != 0u && receiver.rejection.y > 0.0f;
    m_nextStationaryFrames    = stationaryStep ? std::min(m_stationaryFrames + 1u, kGlossyHistoryFrames) : 0u;
    if (settings.temporal && !(stationaryStep && m_stationaryFrames >= kGlossyHistoryFrames))
    {
        RDGComputePassDesc clamp;
        clamp.SetShaderProgramName("GlossyClampSP");
        clamp.SetPassTag("GlossyClamp");
        clamp.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
        Bind(clamp, receiver, sampler, scene);
        Dispatch(std::move(clamp), m_extent);
    }
    for (uint32_t filterPass : {1u, 2u})
    {
        RDGComputePassDesc filter;
        filter.SetShaderProgramName(filterPass == 1u ? "GlossyFilterHorizontalSP" : "GlossyFilterVerticalSP");
        filter.SetPassTag(filterPass == 1u ? "GlossyHistoryFix" : "GlossySpatial");
        filter.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
        Bind(filter, receiver, sampler, scene, filterPass);
        filter.BindStorageBuffer("GlossyRaw", m_raw);
        filter.BindStorageBuffer("GlossyTileMask", tileMask);
        if (filterPass == 1u)
        {
            voxelGI.BindLightingInputs(filter, true);
            voxelGI.BindSecondaryBRDF(filter);
            filter.BindStorageBuffer("ScreenProbeSourceLights", bool(sourceLights) ? sourceLights : m_raw);
            filter.BindStorageBuffer("GlossyOutput", repaired, RDGContentGuarantee::eFullWrite);
        }
        else
        {
            filter.BindStorageBuffer("GlossyFiltered", repaired);
            filter.BindStorageBuffer("GlossyOutput", m_filtered, RDGContentGuarantee::eFullWrite);
            filter.BindStorageBuffer("GlossyUncoveredArgs", m_uncoveredArgs, RDGContentGuarantee::eFullWrite);
            filter.BindStorageBuffer("GlossyEdgeArgs", m_edgeArgs, RDGContentGuarantee::eFullWrite);
        }
        const glm::uvec2 groupExtent =
            filterPass == 1u ? glm::uvec2(ZEN_GLOSSY_HORIZONTAL_GROUP_WIDTH, 1u) : glm::uvec2(8u, 8u);
        Dispatch(std::move(filter), m_extent, groupExtent);
    }
    m_recorded = true;
}
void GlossyReflections::OnRenderGraphExecuted(RenderFrameResult result)
{
    if (m_recorded && result == RenderFrameResult::eSubmitted)
    {
        m_valid            = true;
        m_stationaryFrames = m_nextStationaryFrames;
        m_current          = 1u - m_current;
    }
    else if (result != RenderFrameResult::eSubmitted && result != RenderFrameResult::eDeclined)
    {
        Destroy();
    }
    m_sourceLights      = {};
    m_uncoveredArgs     = {};
    m_uncoveredPixels   = {};
    m_edgeArgs          = {};
    m_edgePixels        = {};
    m_indirectUncovered = false;
    m_recorded          = false;
}
} // namespace zen::rc
