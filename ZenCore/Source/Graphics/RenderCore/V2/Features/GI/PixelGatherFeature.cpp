#include "GIFeatures.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/RenderConfig.h"
#include "Graphics/Shared/EnvironmentSampling.h"
#include "Graphics/Shared/HybridGI.h"
#include "Graphics/Shared/ReSTIRGI.h"
#include "Graphics/RenderCore/V2/VoxelResourcePlanning.h"

namespace zen::rc
{
namespace
{
const char* const kHistoryNames[]   = {"Sky",     "Specular",   "Moments",      "Length",        "Position",
                                       "Normal",  "Receiver",   "Bounce",       "BounceMoments", "Reflection",
                                       "FastSky", "FastBounce", "FastSpecular", "ResponseAge"};
const DataFormat  kHistoryFormats[] = {
    DataFormat::eR32G32B32A32SFloat, DataFormat::eR16G16B16A16SFloat, DataFormat::eR32G32B32A32SFloat,
    DataFormat::eR16G16B16A16SFloat, DataFormat::eR32G32B32A32SFloat, DataFormat::eR16G16SFloat,
    DataFormat::eR32G32UInt,         DataFormat::eR32G32B32A32SFloat, DataFormat::eR32G32SFloat,
    DataFormat::eR32G32B32A32SFloat, DataFormat::eR32G32B32A32SFloat, DataFormat::eR32G32B32A32SFloat,
    DataFormat::eR32G32B32A32SFloat, DataFormat::eR32G32B32A32SFloat};
// The trace pass learns and reads the visibility guide per workgroup of this many pixels squared.
constexpr uint32_t kGuideTile = 16;
// Match the Counts, Field, Young and Exact suffix order used by ShaderProgram.cpp.
// Variants without Field trace HW RT only; Compute features trace the distance field.
NameID TraceProgram(const char* base, bool counts, bool field, bool exactGuide = false, bool young = false)
{
    return NameID(fmt::format("{}{}{}{}{}SP", base, counts ? "Counts" : "", field ? "Field" : "", young ? "Young" : "",
                              exactGuide ? "Exact" : ""));
}

Vec4 DenoiseSettings(const VoxelGISettings& settings)
{
    return Vec4(float(settings.historyFixFrames), settings.atrousEdgeStrength, float(settings.worldCacheSeedYoungFrames),
                settings.resolutionScaledHistory ? 1.0f : 0.0f);
}

RDGTexture DenoiseSignalTexture(RDGResourceManager& resources, NameID name, glm::uvec2 extent, DataFormat format)
{
    RDGTextureDesc desc;
    desc.name                = name;
    desc.texFormat.dimension = TextureDimension::e2D;
    desc.texFormat.width     = extent.x;
    desc.texFormat.height    = extent.y;
    desc.texFormat.depth     = 1;
    desc.texFormat.format    = format;
    desc.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
    return resources.CreateTexture(desc);
}
} // namespace

RenderFeatureType PixelGatherFeature::Type()
{
    return MakeSceneFeature<PixelGatherFeature>(
        "PixelGather", {RenderPort::Host<GIGather>("gather"), RenderPort::Host<LightingSources>("probeSources")},
        {RenderPort::Host<LightingSources>("sources")});
}

bool PixelGatherFeature::Build(RenderBuild& build)
{
    const GIGather*        gather       = build.Input<GIGather>("gather");
    const LightingSources* probeSources = build.Input<LightingSources>("probeSources");
    const bool             valid        = gather && probeSources;
    if (valid)
    {
        sources = Record(build.Graph(), *gather, *probeSources);
    }
    return valid && build.Output("sources", sources);
}

LightingSources PixelGatherFeature::Record(RenderGraph& graph, const GIGather& gather, LightingSources probeSources)
{
    LightingSources result = probeSources;
    if (gather.hybrid && !gather.probes)
    {
        HybridGIRenderer&      hybrid             = *gather.hybrid;
        VoxelGIRenderer&       voxelGI            = *gather.radiance.gi;
        const VoxelGISettings& settings           = hybrid.m_recordedSettings;
        const bool             reference          = settings.referenceSamples != 0;
        const bool             relax              = !reference;
        const bool             reflections        = voxelGI.UsesReflections();
        const bool             hardwareTrace      = voxelGI.UsesHardwareQueries();
        const bool             hardwareBounce     = (hybrid.m_uniforms.provider.z & 8u) != 0;
        const bool             hardwareReflection = (hybrid.m_uniforms.provider.z & 16u) != 0;
        const bool             field              = voxelGI.UsesFieldTraversal();
        const uint32_t         restirMask         = hybrid.m_uniforms.reservoir.x;
        const bool             restir             = restirMask != 0;
        const bool             specularSky        = gather.specularSky;
        const bool             noGuide            = gather.noGuide;
        const uint64_t         countBytes         = gather.countBytes;
        const bool             countRequested     = countBytes != 0;
        RDGResourceManager*    resources          = graph.GetResourceManager();
        RDGTextureDesc         desc;
        desc.texFormat.dimension = TextureDimension::e2D;
        desc.texFormat.depth     = 1;
        desc.texFormat.width     = hybrid.m_extent.x;
        desc.texFormat.height    = hybrid.m_extent.y;
        desc.texFormat.format    = DataFormat::eR16G16B16A16SFloat;
        desc.usageFlags.SetFlag(RHITextureUsageFlagBits::eStorage);
        desc.usageFlags.SetFlag(RHITextureUsageFlagBits::eSampled);
        desc.name                    = "hybrid_raw_sky";
        const RDGTexture rawSky      = resources->CreateTexture(desc);
        desc.name                    = "hybrid_raw_specular";
        const RDGTexture rawSpecular = resources->CreateTexture(desc);
        RDGTextureDesc   bounceDesc  = desc;
        bounceDesc.name              = "hybrid_raw_bounce";
        const RDGTexture rawBounce   = resources->CreateTexture(bounceDesc);
        // Previous-cache radiance measures a bounce lighting change; only the reference mean uses it.
        RDGTextureDesc previousBounceDesc = bounceDesc;
        if (hardwareBounce || relax)
        {
            previousBounceDesc.texFormat.width = previousBounceDesc.texFormat.height = 1;
        }
        previousBounceDesc.name         = "hybrid_raw_bounce_previous";
        const RDGTexture previous       = resources->CreateTexture(previousBounceDesc);
        RDGTextureDesc   reflectionDesc = desc;
        if (!reflections)
        {
            reflectionDesc.texFormat.width = reflectionDesc.texFormat.height = 1;
        }
        RDGTextureDesc previousReflectionDesc = reflectionDesc;
        if (hardwareReflection || relax)
        {
            previousReflectionDesc.texFormat.width = previousReflectionDesc.texFormat.height = 1;
        }
        previousReflectionDesc.name         = "hybrid_raw_reflection_previous";
        const RDGTexture previousReflection = resources->CreateTexture(previousReflectionDesc);
        reflectionDesc.name                 = "hybrid_raw_reflection";
        reflectionDesc.texFormat.format     = DataFormat::eR32G32SFloat;
        const RDGTexture rawReflection      = resources->CreateTexture(reflectionDesc);
        RDGTextureDesc   distanceDesc       = desc;
        distanceDesc.name                   = "gi_raw_diffuse_distance";
        distanceDesc.texFormat.format       = DataFormat::eR32SFloat;
        if (!relax)
        {
            distanceDesc.texFormat.width = distanceDesc.texFormat.height = 1;
        }
        const RDGTexture rawDiffuseDistance = resources->CreateTexture(distanceDesc);
        RDGTextureDesc   specularSkyDesc    = desc;
        specularSkyDesc.name                = "hybrid_raw_specular_sky";
        if (!specularSky)
        {
            specularSkyDesc.texFormat.width = specularSkyDesc.texFormat.height = 1;
        }
        const RDGTexture rawSpecularSky = resources->CreateTexture(specularSkyDesc);
        hybrid.m_recordedGuideWritten   = !noGuide;
        const glm::uvec2 guideGroups    = (hybrid.m_extent + glm::uvec2(kGuideTile - 1)) / kGuideTile;
        const bool       pipelineTrace  = voxelGI.UsesRayTracingPipeline();
        RDGBuffer        guidePooled;
        RDGBuffer        guideLearning;
        if (pipelineTrace && !noGuide)
        {
            RDGBufferDesc buffer;
            buffer.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
            buffer.name   = "hybrid_guide_pooled";
            buffer.size   = uint64_t(guideGroups.x) * guideGroups.y * ZEN_HYBRID_GUIDE_POOLED_FLOATS * sizeof(float);
            guidePooled   = resources->CreateBuffer(buffer);
            buffer.name   = "hybrid_guide_learning";
            buffer.size   = uint64_t(guideGroups.x) * guideGroups.y * (ZEN_HYBRID_GUIDE_TILES + 1u)
                          * (hybrid.m_deterministicGuideCapture ? 10u : 1u) * sizeof(uint32_t);
            guideLearning = resources->CreateBuffer(buffer);
            RDGComputePassDesc prepare;
            prepare.SetShaderProgramName(
                TraceProgram("HybridGuidePrepare", countRequested, false, hybrid.m_deterministicGuideCapture));
            prepare.SetPassTag("HybridGuidePrepare");
            prepare.BindValue("uHybridData", hybrid.m_uniforms);
            prepare.BindValue("uSceneData", hybrid.m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
            voxelGI.BindLightingInputs(prepare);
            voxelGI.BindEnvironmentSamplingInputs(prepare);
            prepare.BindStorageBuffer("HybridGuidePrevious", hybrid.m_guide[1 - hybrid.m_current]);
            prepare.BindStorageBuffer("HybridGuideNext", hybrid.m_guide[hybrid.m_current]);
            prepare.BindStorageBuffer("HybridGuidePooled", guidePooled, RDGContentGuarantee::eFullWrite);
            prepare.BindStorageBuffer("HybridGuideLearning", guideLearning, RDGContentGuarantee::eFullWrite);
            if (countRequested)
            {
                prepare.BindStorageBuffer("HybridRayCounts", hybrid.m_rayCountOutput, RDGContentGuarantee::eFullWrite);
            }
            graph.AddComputePass(std::move(prepare)).RecordPassCommands([guideGroups](RDGPassCmdEncoder& encoder) {
                encoder.Dispatch(guideGroups.x, guideGroups.y, 1);
            });
        }
        RDGComputePassDesc    traceCompute;
        RDGRayTracingPassDesc traceRays;
        RDGDispatchPassDesc&  trace =
            pipelineTrace ? static_cast<RDGDispatchPassDesc&>(traceRays) : static_cast<RDGDispatchPassDesc&>(traceCompute);
        const bool            worldTrace = hybrid.m_worldCache.IsRecorded() && !countRequested;
        HybridTraceParameters reuseData;
        if (worldTrace && pipelineTrace && !reference)
        {
            reuseData.intensityLimits = Vec2(settings.rayIntensityScale, settings.rayIntensityFallback);
        }
        reuseData.youngReceiver =
            glm::uvec2(settings.youngReceiverSampleCount == 0 ? 2u * settings.samples
                                                              : std::max(settings.samples, settings.youngReceiverSampleCount),
                       relax && settings.youngReceiverSamples && !countRequested ? settings.youngReceiverAge : 0u);
        ReSTIRUniformData restirData;
        restirData.options = glm::uvec4(settings.restirSpatial ? 1u : 0u, (restirMask & 2u) != 0 ? 1u : 0u,
                                        (restirMask & 1u) != 0 ? 1u : 0u, specularSky ? 1u : 0u);
        restirData.spatial =
            glm::uvec2(std::clamp(settings.restirSpatialSamples, 1u, 4u), settings.restirSpatialVisibility ? 1u : 0u);
        restirData.weightLimit = settings.reservoirWeightLimit;
        if (restir && !hybrid.m_restirLobeInitialized)
        {
            RDGComputePassDesc integral;
            integral.SetShaderProgramName("ReSTIRLobeIntegralSP");
            integral.SetPassTag("ReSTIRLobeIntegral");
            integral.BindStorageImage("lobeIntegral", hybrid.m_restirLobeIntegral->GetDefaultView(),
                                      RDGContentGuarantee::eFullWrite);
            graph.AddComputePass(std::move(integral)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
                encoder.Dispatch(16, 16, 1);
            });
        }
        trace.SetShaderProgramName(
            pipelineTrace
                ? TraceProgram(noGuide ? (restir ? "HybridTraceReSTIRNoGuidePipeline" : "HybridTraceNoGuidePipeline")
                                       : (restir ? "HybridTraceReSTIRPipeline" : "HybridTracePipeline"),
                               countRequested, false, hybrid.m_deterministicGuideCapture, reuseData.youngReceiver.y != 0u)
                : TraceProgram(noGuide         ? (restir          ? "HybridTraceReSTIRHardwareNoGuide"
                                                  : hardwareTrace ? "HybridTraceHardwareNoGuide"
                                                                  : "HybridTraceNoGuide")
                               : restir        ? "HybridTraceReSTIRHardware"
                               : hardwareTrace ? "HybridTraceHardware"
                                               : "HybridTrace",
                               countRequested, field, hybrid.m_deterministicGuideCapture, reuseData.youngReceiver.y != 0u));
        trace.SetPassTag("HybridTrace");
        if (worldTrace)
        {
            trace.SetShaderProgramName(
                NameID(fmt::format("WorldCacheTrace{}{}{}{}{}SP",
                                   field    ? "Field"
                                   : restir ? "ReSTIR"
                                            : "",
                                   noGuide ? "NoGuide" : "", reuseData.youngReceiver.y != 0u ? "Young" : "",
                                   hybrid.m_device->GetGPUInfo().supportBufferInt64Atomics ? 64 : 32,
                                   hybrid.m_deterministicGuideCapture ? "Exact" : "")));
            hybrid.m_worldCache.Bind(trace);
            if (pipelineTrace)
            {
                voxelGI.BindSecondaryBRDF(trace);
            }
        }
        hybrid.BindTraceInputs(trace, voxelGI, reuseData, worldTrace && field);
        if (restir)
        {
            trace.BindStorageBuffer("GIReservoirCurrent", hybrid.m_reservoir[hybrid.m_current][0],
                                    RDGContentGuarantee::eFullWrite);
            trace.BindStorageBuffer("ReflectionReservoirCurrent", hybrid.m_reservoir[hybrid.m_current][1],
                                    RDGContentGuarantee::eFullWrite);
            trace.BindValue("uReSTIRData", restirData);
            trace.BindSampledTexture("restirLobeIntegral", hybrid.m_sampler, hybrid.m_restirLobeIntegral->GetDefaultView());
            trace.BindStorageImage("rawSpecularSky", rawSpecularSky, RDGContentGuarantee::eFullWrite);
        }
        trace.BindStorageImage("rawSpecular", rawSpecular, RDGContentGuarantee::eFullWrite);
        trace.BindStorageImage("rawDiffuseDistance", rawDiffuseDistance, RDGContentGuarantee::eFullWrite);
        trace.BindStorageImage("rawReflection", rawReflection, RDGContentGuarantee::eFullWrite);
        trace.BindStorageImage("rawReflectionPrevious", previousReflection, RDGContentGuarantee::eFullWrite);
        if (pipelineTrace && !noGuide)
        {
            trace.BindStorageBuffer("HybridGuidePooled", guidePooled);
            trace.BindStorageBuffer("HybridGuideLearning", guideLearning);
            trace.BindStorageBuffer("HybridGuideNext", hybrid.m_guide[hybrid.m_current]);
        }
        else
        {
            trace.BindStorageBuffer("HybridGuideNext", hybrid.m_guide[hybrid.m_current],
                                    noGuide ? RDGContentGuarantee::eNone : RDGContentGuarantee::eFullWrite);
        }
        if (countRequested)
        {
            trace.BindStorageBuffer("HybridRayCounts", hybrid.m_rayCountOutput,
                                    pipelineTrace ? RDGContentGuarantee::eNone : RDGContentGuarantee::eFullWrite);
        }
        trace.BindStorageImage("rawSky", rawSky, RDGContentGuarantee::eFullWrite);
        trace.BindStorageImage("rawBounce", rawBounce, RDGContentGuarantee::eFullWrite);
        trace.BindStorageImage("rawBouncePrevious", previous, RDGContentGuarantee::eFullWrite);
        if (pipelineTrace)
        {
            SetHybridRayTracingGroups(traceRays, 2);
            const glm::uvec2 extent = hybrid.m_extent;
            graph.AddRayTracingPass(std::move(traceRays)).RecordPassCommands([extent](RDGPassCmdEncoder& encoder) {
                encoder.TraceRays(extent.x, extent.y, 1);
            });
        }
        else
        {
            const glm::uvec2 traceGroups = noGuide ? (hybrid.m_extent + glm::uvec2(7)) / 8u : guideGroups;
            graph.AddComputePass(std::move(traceCompute)).RecordPassCommands([traceGroups](RDGPassCmdEncoder& encoder) {
                encoder.Dispatch(traceGroups.x, traceGroups.y, 1);
            });
        }
        if (pipelineTrace && !noGuide)
        {
            RDGComputePassDesc finish;
            finish.SetShaderProgramName(hybrid.m_deterministicGuideCapture ? "HybridGuideFinishExactSP"
                                                                           : "HybridGuideFinishSP");
            finish.SetPassTag("HybridGuideFinish");
            finish.BindValue("uHybridData", hybrid.m_uniforms);
            finish.BindValue("uSceneData", hybrid.m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
            voxelGI.BindLightingInputs(finish);
            voxelGI.BindEnvironmentSamplingInputs(finish);
            finish.BindStorageBuffer("HybridGuidePrevious", hybrid.m_guide[1 - hybrid.m_current]);
            finish.BindStorageBuffer("HybridGuidePooled", guidePooled);
            finish.BindStorageBuffer("HybridGuideLearning", guideLearning);
            finish.BindStorageBuffer("HybridGuideNext", hybrid.m_guide[hybrid.m_current], RDGContentGuarantee::eFullWrite);
            graph.AddComputePass(std::move(finish)).RecordPassCommands([guideGroups](RDGPassCmdEncoder& encoder) {
                encoder.Dispatch(guideGroups.x, guideGroups.y, 1);
            });
        }
        if (restir)
        {
            // Temporal updates only its own pixel. Spatial updates one checkerboard parity
            // at a time and reads neighbors of the other parity, so both safely work in place.
            // This avoids another 398 MB of transient reservoirs at 4K.
            // Pass 0 is temporal. Spatial reuse then runs one dispatch per allocated signal and parity, which
            // halves its live state; without spatial reuse one parity-free dispatch per signal resolves the reservoirs.
            // Temporal packs each texel's receiver into 32 bytes so spatial reuse reads a neighbor with one load.
            RDGBufferDesc guidesDesc;
            guidesDesc.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
            guidesDesc.name                = "restir_receiver_guides";
            guidesDesc.size                = uint64_t(hybrid.m_extent.x) * hybrid.m_extent.y * 2u * sizeof(glm::uvec4);
            const RDGBuffer receiverGuides = graph.GetResourceManager()->CreateBuffer(guidesDesc);
            const uint32_t  spatialPasses  = 2u * (settings.restirSpatial ? 2u : 1u);
            for (uint32_t index = 0; index <= spatialPasses; ++index)
            {
                const uint32_t stage   = index == 0 ? 0u : 1u + (index - 1u) / 2u;
                const uint32_t signal  = index == 0 ? 0u : (index - 1u) % 2u;
                const bool     skipped = index != 0 && (restirMask & (1u << signal)) == 0;
                if (!skipped)
                {
                    hybrid.RecordReSTIRResample(graph, voxelGI, restirData, stage, index == 0 ? 2u : signal, receiverGuides,
                                                rawBounce, rawSpecular, rawDiffuseDistance, rawReflection);
                }
            }
        }
        if (countRequested)
        {
            graph.AddTransferPass("ReadHybridRayCounts")
                .CopyBuffer(hybrid.m_rayCountOutput, hybrid.m_rayCountReadback, {0, 0, countBytes})
                .NeverCull();
            hybrid.m_rayCountsRecorded = true;
        }

        if (relax)
        {
            hybrid.RecordDenoiser(graph, rawSky, rawBounce, rawSpecular, rawReflection, rawDiffuseDistance,
                                  specularSky ? rawSpecularSky : RDGTexture{});
        }
        else
        {
            // Reference diagnostic: a plain per-pixel mean over static frames, without spatial filtering.
            RDGComputePassDesc temporal;
            temporal.SetShaderProgramName("HybridTemporalReferenceSP");
            temporal.SetPassTag("HybridTemporal");
            temporal.allowCulling = false;
            hybrid.BindGuides(temporal);
            temporal.BindValue("uSceneData", hybrid.m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
            temporal.BindSampledTexture("rawSky", hybrid.m_sampler, rawSky);
            temporal.BindSampledTexture("rawSpecular", hybrid.m_sampler, rawSpecular);
            temporal.BindSampledTexture("rawBounce", hybrid.m_sampler, rawBounce);
            temporal.BindSampledTexture("rawBouncePrevious", hybrid.m_sampler, previous);
            temporal.BindSampledTexture("rawReflection", hybrid.m_sampler, rawReflection);
            temporal.BindSampledTexture("rawReflectionPrevious", hybrid.m_sampler, previousReflection);
            for (uint32_t texture = 0; texture < HybridGIRenderer::FastSky; ++texture)
            {
                temporal.BindSampledTexture(NameID(fmt::format("previous{}", kHistoryNames[texture])), hybrid.m_sampler,
                                            hybrid.m_history[1 - hybrid.m_current][texture]->GetDefaultView());
                temporal.BindStorageImage(NameID(fmt::format("next{}", kHistoryNames[texture])),
                                          hybrid.m_history[hybrid.m_current][texture]->GetDefaultView(),
                                          RDGContentGuarantee::eFullWrite);
            }
            hybrid.Dispatch(graph, std::move(temporal));
            hybrid.m_outputSky      = resources->ImportTexture(hybrid.m_history[hybrid.m_current][HybridGIRenderer::Sky]);
            hybrid.m_outputSpecular = resources->ImportTexture(hybrid.m_history[hybrid.m_current][HybridGIRenderer::Specular]);
            hybrid.m_outputBounce   = resources->ImportTexture(hybrid.m_history[hybrid.m_current][HybridGIRenderer::Bounce]);
        }
        hybrid.ReconstructOutput(graph, voxelGI);
        hybrid.StabilizeOutput(graph);
        if (specularSky)
        {
            hybrid.RecordSpecularDifference(graph, voxelGI);
        }
        if (hybrid.m_captureOutput != nullptr && hybrid.m_captureReadback != nullptr)
        {
            RDGComputePassDesc capture;
            capture.SetShaderProgramName(hybrid.m_denoiserValidation[0] ? "HybridCaptureValidationSP" : "HybridCaptureSP");
            if (hybrid.m_worldCache.IsRecorded() && !hybrid.m_denoiserValidation[0])
            {
                capture.SetShaderProgramName(NameID(
                    fmt::format("WorldCacheCapture{}SP", hybrid.m_device->GetGPUInfo().supportBufferInt64Atomics ? 64 : 32)));
                hybrid.m_worldCache.Bind(capture);
            }
            if (hybrid.m_denoiserValidation[0])
            {
                capture.BindSampledTexture("temporalValidation", hybrid.m_sampler, hybrid.m_denoiserValidation[0]);
                capture.BindSampledTexture("repairValidation", hybrid.m_sampler, hybrid.m_denoiserValidation[1]);
            }
            capture.SetPassTag("HybridCapture");
            hybrid.Receivers().Bind(capture);
            capture.BindSampledTexture("rawSky", hybrid.m_sampler, rawSky);
            capture.BindSampledTexture("rawSpecular", hybrid.m_sampler, rawSpecular);
            capture.BindSampledTexture("rawBounce", hybrid.m_sampler, rawBounce);
            capture.BindSampledTexture("reconstructedSky", hybrid.m_sampler, hybrid.m_outputSky);
            capture.BindSampledTexture("reconstructedSpecular", hybrid.m_sampler, hybrid.m_outputSpecular);
            capture.BindSampledTexture("reconstructedBounce", hybrid.m_sampler, hybrid.m_outputBounce);
            capture.BindSampledTexture("moments", hybrid.m_sampler,
                                       hybrid.m_history[hybrid.m_current][HybridGIRenderer::Moments]->GetDefaultView());
            capture.BindSampledTexture("historyLength", hybrid.m_sampler,
                                       hybrid.m_history[hybrid.m_current][HybridGIRenderer::Length]->GetDefaultView());
            capture.BindSampledTexture("rawReflection", hybrid.m_sampler, rawReflection);
            capture.BindSampledTexture("reflectionHistory", hybrid.m_sampler,
                                       hybrid.m_history[hybrid.m_current][HybridGIRenderer::Reflection]->GetDefaultView());
            capture.BindStorageBuffer("HybridCapture", hybrid.m_captureOutput, RDGContentGuarantee::eFullWrite);
            hybrid.Dispatch(graph, std::move(capture), true);
            graph.AddTransferPass("ReadHybridCapture")
                .CopyBuffer(hybrid.m_captureOutput, hybrid.m_captureReadback, {0, 0, hybrid.m_captureOutput->GetRequiredSize()})
                .NeverCull();
        }
        hybrid.m_rawSky      = rawSky;
        hybrid.m_rawSpecular = rawSpecular;
        hybrid.m_rawBounce   = rawBounce;

        // The capture pass is recorded whenever both buffers are supplied.
        hybrid.m_captureRecorded = hybrid.m_captureOutput != nullptr && hybrid.m_captureReadback != nullptr;
        hybrid.m_recorded        = true;

        result                   = {gather.radiance.gi, gather.radiance.shadows, &hybrid};
    }
    return result;
}

uint64_t HybridGIRenderer::GetRayCountCaptureBytes(uint32_t width, uint32_t height)
{
    // Per tile: ray, candidate and field-work counts from the trace pass.
    return ((uint64_t(width) + kGuideTile - 1) / kGuideTile) * ((uint64_t(height) + kGuideTile - 1) / kGuideTile)
             * ZEN_GI_TRACE_COUNT_WORDS * sizeof(uint32_t)
         + uint64_t(width) * height * 8u * sizeof(uint32_t);
}

bool HybridGIRenderer::PrepareHistory(RenderGraph& graph,
                                      uint32_t     width,
                                      uint32_t     height,
                                      bool         reflections,
                                      bool         reference,
                                      uint32_t     restirMask,
                                      bool         relax,
                                      bool         skyLight,
                                      bool         guideEnabled,
                                      bool         antiLag)
{
    const bool     restir           = restirMask != 0;
    const uint64_t storageAlignment = std::max(uint64_t(1), uint64_t(m_device->GetGPUInfo().storageBufferAlignment));
    bool           valid            = true;
    for (uint32_t side = 0; side < 2 && valid; ++side)
    {
        for (uint32_t texture = 0; texture < Count && valid; ++texture)
        {
            // Disabled signals use 1x1 placeholders. Enabling them resets their own histories.
            // relax is false only for the reference diagnostic, whose mean keeps bounce moments.
            const bool       full   = texture == Sky           ? !relax || skyLight
                                    : texture == FastSky       ? relax && skyLight
                                    : texture == ResponseAge   ? relax && antiLag
                                    : texture >= FastBounce    ? relax
                                    : texture == BounceMoments ? !relax
                                    : texture == Reflection    ? reflections || relax
                                                               : true;
            const glm::uvec2 extent = full ? glm::uvec2(width, height) : glm::uvec2(1);
            // Long reference accumulations must not repeatedly round the specular mean to FP16.
            const DataFormat historyFormat = (reference && texture == Specular) || (relax && texture == Length)
                                               ? DataFormat::eR32G32B32A32SFloat
                                               : kHistoryFormats[texture];
            RHITexture*&     history       = m_history[side][texture];
            if (history != nullptr
                && (history->GetWidth() != extent.x || history->GetHeight() != extent.y
                    || history->GetFormat() != historyFormat))
            {
                m_device->DestroyTexture(history);
                history = nullptr;
            }
            if (history == nullptr)
            {
                TextureFormat format;
                format.dimension         = TextureDimension::e2D;
                format.depth             = 1;
                format.width             = extent.x;
                format.height            = extent.y;
                format.format            = historyFormat;
                m_history[side][texture] = m_device->CreateTextureStorage(
                    format, {.copyUsage = true}, NameID(fmt::format("hybrid_history_{}_{}", side, texture)));
                valid                              = m_history[side][texture] != nullptr;

                m_historyNeedsClear[side][texture] = valid;
            }

            if (valid && m_historyNeedsClear[side][texture])
            {
                // Retain initialization across a declined frame, including newly resized histories.
                graph.AddTransferPass("InitializeHybridHistory").ClearTexture(m_history[side][texture], Color(0));
            }
        }
    }
    const glm::uvec2 tiles = (glm::uvec2(width, height) + glm::uvec2(kGuideTile - 1)) / kGuideTile;
    // No-guide shaders never index either buffer. Keep only a descriptor placeholder
    // until environment learning or a diagnostic capture requires the tile arrays.
    const uint32_t guideBytes       = (guideEnabled ? tiles.x * tiles.y * (ZEN_HYBRID_GUIDE_TILES + 1u) : 1u) * sizeof(float);
    const uint64_t paddedGuideBytes = (uint64_t(guideBytes) + storageAlignment - 1) / storageAlignment * storageAlignment;
    for (uint32_t side = 0; side < 2 && valid; ++side)
    {
        if (m_guide[side] != nullptr && m_guide[side]->GetRequiredSize() != paddedGuideBytes)
        {
            m_device->DestroyBuffer(m_guide[side]);
            m_guide[side] = nullptr;
            // The old guide storage is gone even if this recording is later declined.
            m_previousGuideWritten = false;
        }
        if (m_guide[side] == nullptr)
        {
            // Per tile: the environment-tile weights and the number of frames they average.
            // Both sides are bound on the first frame, even while guide reuse is disabled.
            const HeapVector<uint8_t> initial(guideBytes, 0);
            m_guide[side] =
                m_device->CreateStorageBuffer(guideBytes, initial.data(), NameID(fmt::format("hybrid_guide_{}", side)));
            valid = m_guide[side] != nullptr;
        }
    }
    uint64_t reservoirBytes = 0;
    valid                   = valid
                           && (!restir
                               || ValidateGIStorageBuffer(uint64_t(width) * height, ZEN_RESTIR_RESERVOIR_BYTES, m_device->GetGPUInfo(),
                                                          reservoirBytes)
                                      == GIResourceStatus::eSuccess);
    for (uint32_t side = 0; side < 2 && valid; ++side)
    {
        for (uint32_t type = 0; type < 2 && valid; ++type)
        {
            const uint32_t bytes =
                (restirMask & (1u << type)) != 0 ? static_cast<uint32_t>(reservoirBytes) : ZEN_RESTIR_RESERVOIR_BYTES;
            const uint64_t paddedBytes = (uint64_t(bytes) + storageAlignment - 1) / storageAlignment * storageAlignment;
            if (m_reservoir[side][type] != nullptr && (!restir || m_reservoir[side][type]->GetRequiredSize() != paddedBytes))
            {
                m_device->DestroyBuffer(m_reservoir[side][type]);
                m_reservoir[side][type] = nullptr;
                m_preparedHistoryValid  = false;
                InvalidateHistory("restir_layout");
            }
            if (restir && m_reservoir[side][type] == nullptr)
            {
                m_reservoir[side][type] =
                    m_device->CreateStorageBuffer(bytes, nullptr, NameID(fmt::format("restir_gi_{}_{}", side, type)));
                valid                  = m_reservoir[side][type] != nullptr;
                m_preparedHistoryValid = false;
                InvalidateHistory("restir_allocated");
            }
        }
    }
    if (!restir && m_restirLobeIntegral != nullptr)
    {
        m_device->DestroyTexture(m_restirLobeIntegral);
        m_restirLobeIntegral    = nullptr;
        m_restirLobeInitialized = false;
    }
    if (valid && restir && m_restirLobeIntegral == nullptr)
    {
        TextureFormat format;
        format.dimension = TextureDimension::e2D;
        format.width = format.height = 128;
        format.depth                 = 1;
        format.format                = DataFormat::eR32SFloat;
        m_restirLobeIntegral         = m_device->CreateTextureStorage(format, {}, "restir_lobe_integral");
        valid                        = m_restirLobeIntegral != nullptr;
    }
    if (!valid)
    {
        Destroy();
    }
    return valid;
}

void HybridGIRenderer::BindGuides(RDGPassDescBase& pass) const
{
    if (m_extent == m_outputExtent)
    {
        Receivers().Bind(pass);
    }
    else
    {
        pass.BindValue("uHybridData", m_uniforms);
        const char* inputs[] = {"receiverDepth",   "receiverNormal", "receiverRoughness",
                                "receiverSurface", "receiverMotion", "receiverPosition"};
        for (uint32_t index = 0; index < 6; ++index)
        {
            pass.BindSampledTexture(inputs[index], m_sampler, m_receiverGuides[index]);
        }
    }
}

void HybridGIRenderer::BindTraceInputs(RDGDispatchPassDesc&         pass,
                                       VoxelGIRenderer&             voxelGI,
                                       const HybridTraceParameters& reuseData,
                                       bool                         worldField) const
{
    BindGuides(pass);
    pass.BindValue("uHybridReuseData", reuseData);
    if (reuseData.youngReceiver.y != 0u)
    {
        for (uint32_t texture : {Length, Position, Normal, Receiver, Reflection})
        {
            pass.BindSampledTexture(NameID(fmt::format("previous{}", kHistoryNames[texture])), m_sampler,
                                    m_history[1 - m_current][texture]->GetDefaultView());
        }
    }
    voxelGI.BindEnvironmentSamplingInputs(pass);
    if (worldField)
    {
        voxelGI.BindNativeFieldInputs(pass);
    }
    else
    {
        voxelGI.BindHitRadianceInputs(pass);
        if (m_uniforms.provider.x != 0)
        {
            voxelGI.BindHardwareRayInputs(pass);
        }
        else
        {
            voxelGI.BindRayInputs(pass);
        }
        if (voxelGI.UsesFieldTraversal())
        {
            voxelGI.BindFieldInputs(pass);
        }
    }
    pass.BindValue("uSceneData", m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    pass.BindStorageBuffer("HybridGuidePrevious", m_guide[1 - m_current]);
}

void HybridGIRenderer::Dispatch(RenderGraph& graph, RDGComputePassDesc&& pass, bool fullResolution)
{
    const glm::uvec2 groups = ((fullResolution ? m_outputExtent : m_extent) + glm::uvec2(7)) / 8u;
    graph.AddComputePass(std::move(pass)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(groups.x, groups.y, 1);
    });
}

void HybridGIRenderer::RecordReSTIRResample(RenderGraph&             graph,
                                            VoxelGIRenderer&         voxelGI,
                                            const ReSTIRUniformData& restirData,
                                            uint32_t                 stage,
                                            uint32_t                 signal,
                                            RDGBuffer                receiverGuides,
                                            RDGTexture               rawBounce,
                                            RDGTexture               rawSpecular,
                                            RDGTexture               rawDiffuseDistance,
                                            RDGTexture               rawReflection)
{
    const bool            pipeline = voxelGI.UsesRayTracingPipeline();
    const char* const     names[]  = {"Diffuse", "Reflection", ""};
    RDGComputePassDesc    compute;
    RDGRayTracingPassDesc rays;
    RDGDispatchPassDesc&  resample =
        pipeline ? static_cast<RDGDispatchPassDesc&>(rays) : static_cast<RDGDispatchPassDesc&>(compute);
    resample.SetShaderProgramName(
        NameID(fmt::format("ReSTIR{}{}{}SP", signal == 2 ? "Temporal" : "Spatial", names[signal], pipeline ? "Pipeline" : "")));
    resample.SetPassTag(signal == 2 ? NameID("ReSTIRTemporal")
                                    : NameID(fmt::format("ReSTIRSpatial{}{}", names[signal], stage - 1)));
    BindGuides(resample);
    voxelGI.BindHardwareRayInputs(resample, false);
    resample.BindValue("uSceneData", m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    ReSTIRUniformData parameters = restirData;
    parameters.options.w         = stage;
    resample.BindValue("uReSTIRData", parameters);
    resample.BindSampledTexture("restirLobeIntegral", m_sampler, m_restirLobeIntegral->GetDefaultView());
    // Temporal writes every texel's packed receiver; spatial reuse reads its neighbors'.
    resample.BindStorageBuffer("GIReceiverGuides", receiverGuides,
                               signal == 2 ? RDGContentGuarantee::eFullWrite : RDGContentGuarantee::eNone);
    for (uint32_t type = 0; type < 2; ++type)
    {
        const char* input         = type == 0 ? "GIReservoirCurrent" : "ReflectionReservoirCurrent";
        const char* output        = type == 0 ? "GIReservoirOutput" : "ReflectionReservoirOutput";
        const char* previousInput = type == 0 ? "GIReservoirPrevious" : "ReflectionReservoirPrevious";
        resample.BindStorageBuffer(input, m_reservoir[m_current][type]);
        resample.BindStorageBuffer(output, m_reservoir[m_current][type]);
        // Temporal reuse is the only reader of the other side. When its shader gate is closed,
        // bind the reservoir initialized by this frame's trace instead of importing unread history.
        const bool readPrevious = stage == 0 && m_uniforms.rejection.z > 0.0f
                               && (type == 0 ? m_uniforms.bounce.y : m_uniforms.reflection.y) != 0u
                               && (m_uniforms.reservoir.x & (1u << type)) != 0u;
        resample.BindStorageBuffer(previousInput, m_reservoir[readPrevious ? 1 - m_current : m_current][type]);
    }
    resample.BindSampledTexture("previousPosition", m_sampler, m_history[1 - m_current][Position]->GetDefaultView());
    resample.BindSampledTexture("previousNormal", m_sampler, m_history[1 - m_current][Normal]->GetDefaultView());
    resample.BindSampledTexture("previousReceiver", m_sampler, m_history[1 - m_current][Receiver]->GetDefaultView());
    resample.BindSampledTexture("previousLength", m_sampler, m_history[1 - m_current][Length]->GetDefaultView());
    resample.BindStorageImage("rawBounce", rawBounce);
    resample.BindStorageImage("rawSpecular", rawSpecular);
    resample.BindStorageImage("rawDiffuseDistance", rawDiffuseDistance);
    resample.BindStorageImage("rawReflection", rawReflection);
    if (pipeline)
    {
        rays.SetShaderGroups({{RHIRayTracingShaderGroupType::eRayGeneration, 0},
                              {RHIRayTracingShaderGroupType::eMiss, 1},
                              {RHIRayTracingShaderGroupType::eHit, kUnusedRayTracingShader, kUnusedRayTracingShader, 2}});
        const glm::uvec2 extent = m_extent;
        graph.AddRayTracingPass(std::move(rays)).RecordPassCommands([extent](RDGPassCmdEncoder& encoder) {
            encoder.TraceRays(extent.x, extent.y, 1);
        });
    }
    else
    {
        Dispatch(graph, std::move(compute));
    }
}

void HybridGIRenderer::PrepareGuides(RenderGraph& graph)
{
    if (m_extent != m_outputExtent)
    {
        RDGResourceManager* resources = graph.GetResourceManager();
        const char*         names[]   = {"hybrid_receiver_depth",   "hybrid_receiver_normal", "hybrid_receiver_roughness",
                                         "hybrid_receiver_surface", "hybrid_receiver_motion", "hybrid_receiver_position"};
        const char*         outputs[] = {"reducedDepth",   "reducedNormal", "reducedRoughness",
                                         "reducedSurface", "reducedMotion", "reducedPosition"};
        const DataFormat    formats[] = {DataFormat::eR32SFloat,  DataFormat::eR16G16UNORM,  DataFormat::eR8G8B8A8UNORM,
                                         DataFormat::eR32G32UInt, DataFormat::eR32G32SFloat, DataFormat::eR32G32B32A32SFloat};
        RDGComputePassDesc  pass;
        pass.SetShaderProgramName(m_recordedSettings.footprintReceivers ? "HybridDownsampleFootprintSP" : "HybridDownsampleSP");
        pass.SetPassTag("HybridDownsample");
        Receivers().Bind(pass);
        for (uint32_t index = 0; index < 6; ++index)
        {
            RDGTextureDesc desc;
            desc.name                = names[index];
            desc.texFormat.dimension = TextureDimension::e2D;
            desc.texFormat.width     = m_extent.x;
            desc.texFormat.height    = m_extent.y;
            desc.texFormat.depth     = 1;
            desc.texFormat.format    = formats[index];
            desc.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
            m_receiverGuides[index] = resources->CreateTexture(desc);
            pass.BindStorageImage(outputs[index], m_receiverGuides[index], RDGContentGuarantee::eFullWrite);
        }
        Dispatch(graph, std::move(pass));
    }
}

void HybridGIRenderer::RecordDenoiser(RenderGraph& graph,
                                      RDGTexture   rawSky,
                                      RDGTexture   rawBounce,
                                      RDGTexture   rawSpecular,
                                      RDGTexture   rawReflection,
                                      RDGTexture   rawDiffuseDistance,
                                      RDGTexture   rawSpecularSky)
{
    RDGResourceManager* resources = graph.GetResourceManager();
    RDGTexture          pyramids[2];
    const bool          skyLight =
        HasSkyLight(m_recordedSettings, *reinterpret_cast<const SceneUniformData*>(m_scene->GetIndirectSceneUniformData()));
    const bool         specularSky = static_cast<bool>(rawSpecularSky);
    const char*        skyVariant  = skyLight ? "" : "NoSky";
    RDGComputePassDesc preblur;
    preblur.SetShaderProgramName(specularSky ? "GIDenoisePreblurSpecularSkySP"
                                 : skyLight  ? "GIDenoisePreblurSP"
                                             : "GIDenoisePreblurNoSkySP");
    preblur.SetPassTag("GIDenoisePreblur");
    BindGuides(preblur);
    preblur.BindValue("uSceneData", m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    preblur.BindSampledTexture("rawSky", m_sampler, rawSky);
    preblur.BindSampledTexture("rawBounce", m_sampler, rawBounce);
    preblur.BindSampledTexture("rawSpecular", m_sampler, rawSpecular);
    // Variants without the traced sky never read it, but the descriptor must name a written texture.
    preblur.BindSampledTexture("rawSpecularSky", m_sampler, specularSky ? rawSpecularSky : rawSpecular);
    preblur.BindSampledTexture("rawReflection", m_sampler, rawReflection);
    preblur.BindSampledTexture("rawDiffuseDistance", m_sampler, rawDiffuseDistance);
    preblur.BindSampledTexture("previousLength", m_sampler, m_history[1 - m_current][Length]->GetDefaultView());
    for (uint32_t texture : {Position, Normal, Receiver, Reflection})
    {
        preblur.BindSampledTexture(NameID(fmt::format("previous{}", kHistoryNames[texture])), m_sampler,
                                   m_history[1 - m_current][texture]->GetDefaultView());
    }
    for (uint32_t kind = 0; kind < 2; ++kind)
    {
        const uint32_t firstLevel = kind;
        RDGTextureDesc pyramid;
        pyramid.name                = kind == 0 ? "gi_signal_pyramid" : "gi_guide_pyramid";
        pyramid.texFormat.dimension = TextureDimension::e2D;
        // Padding keeps every 8x8 group and its lower mip texels exclusively owned by that group.
        // Only the signal pyramid needs level zero; history fix starts reading guides at level one.
        pyramid.texFormat.width       = ((m_extent.x + 7u) / 8u * 8u) >> firstLevel;
        pyramid.texFormat.height      = ((m_extent.y + 7u) / 8u * 8u) >> firstLevel;
        pyramid.texFormat.depth       = 1;
        pyramid.texFormat.arrayLayers = kind == 0 ? 3u : 2u;
        pyramid.texFormat.mipmaps     = 4 - firstLevel;
        pyramid.texFormat.format      = kind == 0 ? DataFormat::eR16G16B16A16SFloat : DataFormat::eR32G32B32A32UInt;
        pyramid.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
        pyramids[kind] = resources->CreateTexture(pyramid);
        for (uint32_t mip = 0; mip < pyramid.texFormat.mipmaps; ++mip)
        {
            RDGTextureViewDesc         view;
            RHITextureSubresourceRange range;
            range.aspect.SetFlag(RHITextureAspectFlagBits::eColor);
            range.baseMipLevel = mip;
            range.layerCount   = pyramid.texFormat.arrayLayers;
            view.range         = range;
            preblur.BindStorageImage(NameID(fmt::format("{}Mip{}", kind == 0 ? "signal" : "guide", mip + firstLevel)),
                                     pyramids[kind], view, RDGContentGuarantee::eFullWrite);
        }
    }
    Dispatch(graph, std::move(preblur));

    const bool validation = m_recordedSettings.denoiserValidation;
    if (validation)
    {
        for (uint32_t index = 0; index < 2; ++index)
        {
            RDGTextureDesc desc;
            desc.name                  = index == 0 ? "gi_temporal_validation" : "gi_repair_validation";
            desc.texFormat.dimension   = TextureDimension::e2D;
            desc.texFormat.width       = m_extent.x;
            desc.texFormat.height      = m_extent.y;
            desc.texFormat.depth       = 1;
            desc.texFormat.arrayLayers = index == 0 ? 3u : 2u;
            desc.texFormat.format      = DataFormat::eR32G32B32A32SFloat;
            desc.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
            m_denoiserValidation[index] = resources->CreateTexture(desc);
        }
    }
    RDGComputePassDesc temporal;
    const bool  seed = m_recordedSettings.worldCacheSeed && m_recordedSettings.worldRadianceCache && m_worldCache.IsRecorded();
    const bool  youngSeed  = seed && m_recordedSettings.worldCacheSeedYoungFrames != 0;
    const bool  legacySeed = seed && m_recordedSettings.dataDrivenAntiLag && m_recordedSettings.bicubicHistory && !validation;
    std::string seedVariant;
    if (youngSeed || legacySeed)
    {
        seedVariant =
            fmt::format("{}Seed{}", youngSeed ? "Young" : "", m_device->GetGPUInfo().supportBufferInt64Atomics ? 64 : 32);
        m_worldCache.Bind(temporal);
    }
    temporal.SetShaderProgramName(NameID(fmt::format(
        "GIDenoiseTemporal{}{}{}{}{}SP", validation ? "Validation" : "", m_recordedSettings.dataDrivenAntiLag ? "AntiLag" : "",
        m_recordedSettings.bicubicHistory ? "Bicubic" : "", seedVariant, skyVariant)));
    const Vec4 tuning = DenoiseSettings(m_recordedSettings);
    temporal.BindValue("uDenoiseSettings", tuning);
    if (validation)
    {
        temporal.BindStorageImage("temporalValidation", m_denoiserValidation[0], RDGContentGuarantee::eFullWrite);
    }
    if (m_recordedSettings.dataDrivenAntiLag)
    {
        temporal.BindSampledTexture("previousResponseAge", m_sampler, m_history[1 - m_current][ResponseAge]->GetDefaultView());
    }
    temporal.SetPassTag("GIDenoiseTemporal");
    temporal.allowCulling = false;
    BindGuides(temporal);
    temporal.BindValue("uSceneData", m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    temporal.BindSampledTexture("preblurSignals", m_sampler, pyramids[0]);
    temporal.BindSampledTexture("rawReflection", m_sampler, rawReflection);
    const uint32_t   signalHistory[] = {Sky, Specular, Bounce};
    RDGTexture*      targets[]       = {&m_outputSky, &m_outputSpecular, &m_outputBounce};
    const char*      signals[]       = {"Sky", "Specular", "Bounce"};
    const glm::uvec2 skyExtent(m_history[m_current][Sky]->GetWidth(), m_history[m_current][Sky]->GetHeight());
    for (uint32_t signal = 0; signal < 3; ++signal)
    {
        *targets[signal] = DenoiseSignalTexture(*resources, NameID(fmt::format("gi_temporal_{}", signals[signal])),
                                                signal == 0 ? skyExtent : m_extent, kHistoryFormats[signalHistory[signal]]);
        temporal.BindStorageImage(NameID(fmt::format("next{}", signals[signal])), *targets[signal],
                                  RDGContentGuarantee::eFullWrite);
    }
    for (uint32_t texture :
         {Sky, Bounce, Specular, FastSky, FastBounce, FastSpecular, Length, Moments, Reflection, Position, Normal, Receiver})
    {
        temporal.BindSampledTexture(NameID(fmt::format("previous{}", kHistoryNames[texture])), m_sampler,
                                    m_history[1 - m_current][texture]->GetDefaultView());
        if (texture != Sky && texture != Specular && texture != Bounce)
        {
            temporal.BindStorageImage(NameID(fmt::format("next{}", kHistoryNames[texture])),
                                      m_history[m_current][texture]->GetDefaultView(), RDGContentGuarantee::eFullWrite);
        }
    }
    Dispatch(graph, std::move(temporal));

    const bool     fixedFirefly = m_recordedSettings.antiFirefly && m_recordedSettings.historyFixedFirefly;
    const uint32_t historyStage = fixedFirefly ? 1u : 0u;
    const uint32_t stages       = historyStage + 1u + (m_recordedSettings.filter ? m_recordedSettings.atrousPasses : 0u);
    for (uint32_t stage = 0; stage < stages; ++stage)
    {
        RDGComputePassDesc pass;
        const bool         fireflyStage = fixedFirefly && stage == historyStage;
        const NameID       tag          = stage == 0   ? NameID("GIDenoiseHistoryFix")
                                        : fireflyStage ? NameID("GIDenoiseAntiFirefly")
                                                       : NameID(fmt::format("GIDenoiseAtrous{}", stage - historyStage - 1u));
        pass.SetShaderProgramName(NameID(
            fmt::format("{}{}{}{}{}SP", tag.CStr(), stage == 0 && validation ? "Validation" : "",
                        stage == 0 && m_recordedSettings.dataDrivenAntiLag ? "AntiLag" : "",
                        stage == 0 && m_recordedSettings.antiFirefly && !fixedFirefly ? "AntiFirefly" : "", skyVariant)));
        pass.SetPassTag(tag);
        if (!fireflyStage)
        {
            pass.BindValue("uDenoiseSettings", tuning);
        }
        BindGuides(pass);
        pass.BindValue("uSceneData", m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
        pass.BindSampledTexture("historyLength", m_sampler, m_history[m_current][Length]->GetDefaultView());
        pass.BindSampledTexture("reflectionHistory", m_sampler, m_history[m_current][Reflection]->GetDefaultView());
        if (stage == 0)
        {
            pass.allowCulling = false;
            if (m_recordedSettings.dataDrivenAntiLag)
            {
                pass.BindStorageImage("outputResponseAge", m_history[m_current][ResponseAge]->GetDefaultView(),
                                      RDGContentGuarantee::eFullWrite);
            }
            if (validation)
            {
                pass.BindStorageImage("repairValidation", m_denoiserValidation[1], RDGContentGuarantee::eFullWrite);
            }
            pass.BindSampledTexture("preblurSignals", m_sampler, pyramids[0]);
            pass.BindSampledTexture("preblurGuides", m_sampler, pyramids[1]);
            for (uint32_t texture : {FastSky, FastBounce, FastSpecular})
            {
                pass.BindSampledTexture(NameID(fmt::format("input{}", kHistoryNames[texture])), m_sampler,
                                        m_history[m_current][texture]->GetDefaultView());
            }
        }
        else if (!fireflyStage)
        {
            pass.BindSampledTexture("fastMoments", m_sampler, m_history[m_current][Moments]->GetDefaultView());
        }
        for (uint32_t signal = 0; signal < 3; ++signal)
        {
            pass.BindSampledTexture(NameID(fmt::format("input{}", signals[signal])), m_sampler, *targets[signal]);
            // Clamp/repair is the slow history consumed next frame. Spatial filtering stays out of that feedback.
            *targets[signal] = stage == historyStage
                                 ? resources->ImportTexture(m_history[m_current][signalHistory[signal]])
                                 : DenoiseSignalTexture(
                                       *resources, NameID(fmt::format("gi_denoise_{}_{}", stage, signals[signal])),
                                       signal == 0 ? skyExtent : m_extent,
                                       stage == 0 ? kHistoryFormats[signalHistory[signal]] : DataFormat::eR16G16B16A16SFloat);
            pass.BindStorageImage(NameID(fmt::format("output{}", signals[signal])), *targets[signal],
                                  RDGContentGuarantee::eFullWrite);
            if (stage == historyStage)
            {
                pass.allowCulling      = false;
                m_historyFixed[signal] = *targets[signal];
            }
        }
        Dispatch(graph, std::move(pass));
    }
}

void HybridGIRenderer::ReconstructOutput(RenderGraph& graph, VoxelGIRenderer& voxelGI)
{
    m_missingReceiver = {};
    if (m_extent != m_outputExtent)
    {
        const bool skyLight = HasSkyLight(voxelGI.GetSettings(),
                                          *reinterpret_cast<const SceneUniformData*>(m_scene->GetIndirectSceneUniformData()));
        RDGResourceManager* resources = graph.GetResourceManager();
        RDGComputePassDesc  pass;
        // Reduced resolution always runs the denoiser: reference diagnostics trace every pixel.
        pass.SetShaderProgramName(skyLight ? "HybridReconstructSP" : "HybridReconstructNoSkySP");
        pass.SetPassTag("HybridReconstruct");
        Receivers().Bind(pass);
        pass.BindValue("uSceneData", m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
        pass.BindSampledTexture("reducedPosition", m_sampler, m_receiverGuides[5]);
        pass.BindSampledTexture("reducedNormal", m_sampler, m_receiverGuides[1]);
        pass.BindSampledTexture("reducedSurface", m_sampler, m_receiverGuides[3]);
        pass.BindSampledTexture("reducedRoughness", m_sampler, m_receiverGuides[2]);
        RDGTexture* targets[] = {&m_outputSky, &m_outputSpecular, &m_outputBounce};
        const char* inputs[]  = {"inputSky", "inputSpecular", "inputBounce"};
        const char* outputs[] = {"outputSky", "outputSpecular", "outputBounce"};
        const char* names[]   = {"hybrid_reconstructed_sky", "hybrid_reconstructed_specular", "hybrid_reconstructed_bounce"};
        for (uint32_t index = 0; index < 3; ++index)
        {
            pass.BindSampledTexture(inputs[index], m_sampler, *targets[index]);
            const char* fixedInputs[] = {"fixedSky", "fixedSpecular", "fixedBounce"};
            pass.BindSampledTexture(fixedInputs[index], m_sampler, m_historyFixed[index]);
            const bool     enabled = index == 0 ? skyLight : (index != 2 || m_uniforms.bounce.x != 0);
            RDGTextureDesc desc;
            desc.name                = names[index];
            desc.texFormat.dimension = TextureDimension::e2D;
            desc.texFormat.width     = enabled ? m_outputExtent.x : 1u;
            desc.texFormat.height    = enabled ? m_outputExtent.y : 1u;
            desc.texFormat.depth     = 1;
            desc.texFormat.format    = DataFormat::eR16G16B16A16SFloat;
            desc.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
            *targets[index] = resources->CreateTexture(desc);
            pass.BindStorageImage(outputs[index], *targets[index], RDGContentGuarantee::eFullWrite);
        }
        RDGTextureDesc missingDesc;
        missingDesc.name                = "hybrid_missing_receiver";
        missingDesc.texFormat.dimension = TextureDimension::e2D;
        missingDesc.texFormat.width     = m_outputExtent.x;
        missingDesc.texFormat.height    = m_outputExtent.y;
        missingDesc.texFormat.depth     = 1;
        missingDesc.texFormat.format    = DataFormat::eR8UInt;
        missingDesc.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
        const RDGTexture missing = resources->CreateTexture(missingDesc);
        m_missingReceiver        = missing;
        pass.BindStorageImage("missingReceiver", missing, RDGContentGuarantee::eFullWrite);
        Dispatch(graph, std::move(pass), true);
    }
}

void HybridGIRenderer::RecordSpecularDifference(RenderGraph& graph, VoxelGIRenderer& voxelGI)
{
    RDGResourceManager* resources = graph.GetResourceManager();
    RDGComputePassDesc  pass;
    pass.SetShaderProgramName("HybridSpecularDifferenceSP");
    pass.SetPassTag("HybridSpecularDifference");
    Receivers().Bind(pass);
    pass.BindValue("uSceneData", m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    voxelGI.BindLightingInputs(pass, true);
    pass.BindSampledTexture("inputSpecular", m_sampler, m_outputSpecular);
    RDGTextureDesc desc;
    desc.name                = "hybrid_specular_difference";
    desc.texFormat.dimension = TextureDimension::e2D;
    desc.texFormat.width     = m_outputExtent.x;
    desc.texFormat.height    = m_outputExtent.y;
    desc.texFormat.depth     = 1;
    desc.texFormat.format    = DataFormat::eR16G16B16A16SFloat;
    desc.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
    m_outputSpecular = resources->CreateTexture(desc);
    pass.BindStorageImage("outputSpecular", m_outputSpecular, RDGContentGuarantee::eFullWrite);
    Dispatch(graph, std::move(pass), true);
}

bool HybridGIRenderer::PrepareOutputHistory(bool enabled, bool skyLight)
{
    const DataFormat formats[] = {DataFormat::eR16G16B16A16SFloat,
                                  DataFormat::eR16G16B16A16SFloat,
                                  DataFormat::eR16G16B16A16SFloat,
                                  DataFormat::eR32G32B32A32SFloat,
                                  DataFormat::eR16G16UNORM,
                                  DataFormat::eR32G32UInt,
                                  DataFormat::eR16UInt};
    bool             valid     = true;
    m_stabilizeOutput          = enabled;
    for (uint32_t side = 0; side < 2 && valid; ++side)
    {
        for (uint32_t index = 0; index < OutputCount && valid; ++index)
        {
            RHITexture*&     texture = m_outputHistory[side][index];
            const glm::uvec2 extent  = index == OutputSky && !skyLight ? glm::uvec2(1) : m_outputExtent;
            if (texture != nullptr && (!enabled || texture->GetWidth() != extent.x || texture->GetHeight() != extent.y))
            {
                m_device->DestroyTexture(texture);
                texture              = nullptr;
                m_outputHistoryValid = false;
            }
            if (enabled && texture == nullptr)
            {
                TextureFormat format;
                format.dimension = TextureDimension::e2D;
                format.depth     = 1;
                format.width     = extent.x;
                format.height    = extent.y;
                format.format    = formats[index];
                texture =
                    m_device->CreateTextureStorage(format, {}, NameID(fmt::format("gi_output_history_{}_{}", side, index)));
                valid                = texture != nullptr;
                m_outputHistoryValid = false;
            }
        }
    }
    if (!valid)
    {
        LOGE("GI output history allocation failed");
        Destroy();
    }
    return valid;
}

void HybridGIRenderer::StabilizeOutput(RenderGraph& graph)
{
    if (m_stabilizeOutput)
    {
        const bool skyLight =
            HasSkyLight(m_recordedSettings, *reinterpret_cast<const SceneUniformData*>(m_scene->GetIndirectSceneUniformData()));
        RDGComputePassDesc pass;
        pass.SetShaderProgramName(skyLight ? "GIDenoiseStabilizeSP" : "GIDenoiseStabilizeNoSkySP");
        pass.SetPassTag("GIDenoiseStabilize");
        pass.BindValue("uDenoiseSettings", DenoiseSettings(m_recordedSettings));
        HybridGIUniformData uniforms = m_uniforms;
        uniforms.sampling.w          = uniforms.sampling.w != 0 && m_outputHistoryValid ? 1u : 0u;
        HybridReceivers{uniforms, m_surfaces, m_sampler}.Bind(pass);
        pass.BindValue("uSceneData", m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));
        const char* const inputs[]   = {"inputSky", "inputSpecular", "inputBounce"};
        const char* const previous[] = {"previousSky",    "previousSpecular", "previousBounce", "previousPosition",
                                        "previousNormal", "previousSurface",  "previousAge"};
        const char* const outputs[]  = {"outputSky",    "outputSpecular", "outputBounce", "outputPosition",
                                        "outputNormal", "outputSurface",  "outputAge"};
        RDGTexture*       targets[]  = {&m_outputSky, &m_outputSpecular, &m_outputBounce};
        for (uint32_t index = 0; index < 3; ++index)
        {
            pass.BindSampledTexture(inputs[index], m_sampler, *targets[index]);
            if (!m_outputHistoryValid)
            {
                // Descriptors must name initialized resources even when the history branch is disabled.
                pass.BindSampledTexture(previous[index], m_sampler, *targets[index]);
            }
        }
        if (!m_outputHistoryValid)
        {
            pass.BindSampledTexture("previousPosition", m_sampler, m_surfaces.position);
            pass.BindSampledTexture("previousNormal", m_sampler, m_surfaces.normal);
            pass.BindSampledTexture("previousSurface", m_sampler, m_surfaces.receiver);
            pass.BindSampledTexture("previousAge", m_sampler, m_surfaces.receiver);
        }
        RDGResourceManager* resources = graph.GetResourceManager();
        for (uint32_t index = 0; index < OutputCount; ++index)
        {
            if (m_outputHistoryValid)
            {
                pass.BindSampledTexture(previous[index], m_sampler, m_outputHistory[1 - m_current][index]->GetDefaultView());
            }
            RHITexture* texture = m_outputHistory[m_current][index];
            pass.BindStorageImage(outputs[index], texture->GetDefaultView(), RDGContentGuarantee::eFullWrite);
            if (index < 3)
            {
                *targets[index] = resources->ImportTexture(texture);
            }
        }
        Dispatch(graph, std::move(pass), true);
    }
}

} // namespace zen::rc
