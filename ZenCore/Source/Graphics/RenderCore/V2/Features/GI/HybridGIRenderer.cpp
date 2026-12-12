#include "Math/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "SceneGraph/Camera.h"
#include "Graphics/Shared/EnvironmentSampling.h"
#include "Graphics/Shared/HybridGI.h"
#include "Graphics/Shared/ReSTIRGI.h"
#include "Graphics/RenderCore/V2/VoxelResourcePlanning.h"
#include <cstring>
#include <string_view>

namespace zen::rc
{
HybridGIRenderer::HybridGIRenderer(RenderDevice* device) : m_worldCache(device), m_screenProbes(device), m_device(device)
{
    RHISamplerCreateInfo info{};
    m_sampler = m_device->CreateSampler(info);
}

void HybridGIRenderer::InvalidateHistory(const char* reason)
{
    m_valid       = false;
    m_resetReason = reason;
}

void HybridGIRenderer::Prepare(const RenderView& view, RenderScene& scene)
{
    m_recorded = false;
    m_prepared = view.width != 0 && view.height != 0;
    if (m_scene != &scene)
    {
        m_scene = &scene;
        m_valid = false;
        m_previousModels.clear();
        m_previousVertices = nullptr;
        m_resetReason      = "scene";
    }
    if (m_valid && !m_probePath && !scene.HasVertexGeneration(m_previousVertices.Get(), m_previousVertexGeneration))
    {
        InvalidateHistory("vertex_ring_wrapped");
    }
    m_preparedHistoryValid              = m_valid;

    m_preparedResetReason               = m_resetReason;

    const sg::CameraUniformData& camera = *reinterpret_cast<const sg::CameraUniformData*>(scene.GetCameraUniformData());
    m_recordedProjection                = camera.proj;
    m_recordedVertices                  = scene.GetVertexBuffer();
    m_recordedVertexGeneration          = scene.GetVertexGeneration();
    m_recordedProjectionView            = camera.projViewMatrix;
    const SceneUniformData& lighting    = *reinterpret_cast<const SceneUniformData*>(scene.GetIndirectSceneUniformData());
    m_recordedViewPosition              = lighting.viewPos;
    m_recordedViewDirection             = Vec4(glm::normalize(Vec3(glm::inverse(camera.view)[2])), 0);
    m_uniforms.reconstruction           = BuildGBufferUniformData(camera.projViewMatrix);
    m_recordedModels.clear();
    for (const sg::Node* node : scene.GetRenderableNodes())
    {
        const uint32_t index = node->GetRenderableIndex();
        if (m_recordedModels.size() <= index)
        {
            m_recordedModels.resize(index + 1);
        }
        m_recordedModels[index] = scene.GetInstanceTransform(index);
    }
    if (!m_valid)
    {
        m_uniforms.previousProjectionView = camera.projViewMatrix;
    }
}

void HybridGIRenderer::BindReceiverInputs(RDGPassDescBase& pass) const
{
    RHIBuffer* const previousVertices = m_valid && m_previousVertices ? m_previousVertices.Get() : m_recordedVertices.Get();
    struct PreviousCameraData
    {
        Mat4       previousProjectionView;
        glm::uvec4 flags;
    };
    const PreviousCameraData previousCamera{m_uniforms.previousProjectionView,
                                            glm::uvec4(previousVertices == m_recordedVertices.Get() ? 1u : 0u, 0u, 0u, 0u)};
    pass.BindValue("uPreviousCamera", previousCamera);
    pass.BindStorageBuffer("PreviousVertices", previousVertices);
}

HybridReceiverDraw HybridGIRenderer::ReceiverDraw(uint32_t node, uint32_t material) const
{
    HybridReceiverDraw result;
    result.indices       = glm::uvec4(node, material, 0, 0);
    result.previousModel = PreviousModel(node);
    return result;
}

Mat4 HybridGIRenderer::PreviousModel(uint32_t node) const
{
    return m_valid && node < m_previousModels.size() ? m_previousModels[node] : m_recordedModels[node];
}

void SetHybridRayTracingGroups(RDGRayTracingPassDesc& pass, uint32_t maxDepth)
{
    pass.SetShaderGroups({{RHIRayTracingShaderGroupType::eRayGeneration, 0},
                          {RHIRayTracingShaderGroupType::eMiss, 1},
                          {RHIRayTracingShaderGroupType::eMiss, 2},
                          {RHIRayTracingShaderGroupType::eHit, kUnusedRayTracingShader, 3, 4},
                          {RHIRayTracingShaderGroupType::eHit, kUnusedRayTracingShader, kUnusedRayTracingShader, 5}},
                         maxDepth);
}

void HybridReceivers::Bind(RDGPassDescBase& pass) const
{
    pass.BindValue("uHybridData", uniforms);
    pass.BindSampledTexture("receiverDepth", sampler, surfaces.depth);
    pass.BindSampledTexture("receiverNormal", sampler, surfaces.normal);
    pass.BindSampledTexture("receiverRoughness", sampler, surfaces.roughness);
    pass.BindSampledTexture("receiverSurface", sampler, surfaces.receiver);
    pass.BindSampledTexture("receiverMotion", sampler, surfaces.motion);
    pass.BindSampledTexture("receiverPosition", sampler, surfaces.position);
}

bool HybridGIRenderer::HasSkyLight(const VoxelGISettings& settings, const SceneUniformData& scene)
{
    return settings.environmentLighting && scene.environment.x > 0.0f && scene.environment.z > 0.0f;
}

void HybridGIRenderer::BindLightingInputs(RDGPassDescBase& pass, const GBufferTextures& surfaces) const
{
    pass.BindSampledTexture("hybridSurface", m_sampler, surfaces.receiver);
    pass.BindSampledTexture("hybridDepth", m_sampler, surfaces.depth);
    pass.BindSampledTexture("hybridSky", m_sampler, m_outputSky);
    pass.BindSampledTexture("hybridSpecular", m_sampler, m_outputSpecular);
    pass.BindSampledTexture("hybridBounce", m_sampler, m_outputBounce);
}

void HybridGIRenderer::BindForwardLightingInputs(RDGPassDescBase& pass, const GBufferTextures& surfaces) const
{
    BindLightingInputs(pass, surfaces);
    const glm::uvec4 reflection(m_probePath && m_recordedSettings.specularOcclusion ? 1u : 0u,
                                m_device->GetGPUInfo().supportBufferInt64Atomics ? 1u : 0u, 0u, 0u);
    pass.BindValue("uForwardReflection", reflection);
    // Blended layers compare their lobe with the receiver's before reusing its reflections.
    pass.BindSampledTexture("hybridNormal", m_sampler, surfaces.normal);
    pass.BindSampledTexture("hybridRoughness", m_sampler, surfaces.roughness);
}

DebugOutputDescription HybridGIRenderer::BuildDebugView(RenderGraph&          graph,
                                                        RDGTexture            color,
                                                        const RenderView&     view,
                                                        const DebugSelection& selection) const
{
    DebugOutputDescription description;
    description.output = selection.output;
    description.available =
        m_recorded && selection.output >= DebugOutput::eGIRawSky && selection.output <= DebugOutput::eGICache;
    description.reason = "Hybrid GI is not active in this view.";
    if (description.available && selection.output == DebugOutput::eGICache && m_worldCache.IsRecorded())
    {
        description.available = selection.face == 0;
        description.reason    = description.available ? "" : "The world cache exposes one irradiance view.";
        if (description.available)
        {
            description.width          = m_outputExtent.x;
            description.height         = m_outputExtent.y;
            description.faceCount      = 1;
            description.format         = DataFormat::eR16G16B16A16SFloat;
            description.interpretation = "World cache total irradiance/pi, evaluated with the pixel normal; Reinhard display.";
            DebugVisualizationData data;
            RDGGraphicsPassDesc    pass       = MakeDebugVisualizationPass(view, color, "WorldCacheDisplaySP", data);
            const RDGTexture       irradiance = m_worldCache.RecordDebug(graph, Receivers(), m_outputExtent);
            pass.BindSampledTexture("worldIrradiance", m_sampler, irradiance);
            AddDebugVisualizationPass(graph, std::move(pass));
        }
    }
    else if (description.available && selection.output == DebugOutput::eGICache)
    {
        description.available = false;
        description.reason    = "The world cache is not active in this view.";
    }
    else if (description.available && m_probePath)
    {
        description.available =
            selection.output == DebugOutput::eGIRawSky || selection.output == DebugOutput::eGIReconstructedSky;
        description.reason = description.available ? "" : "Per-pixel denoiser diagnostics do not apply to screen probes.";
        if (description.available)
        {
            description.width          = m_outputExtent.x;
            description.height         = m_outputExtent.y;
            description.faceCount      = 5;
            description.format         = DataFormat::eR16G16B16A16SFloat;
            description.interpretation = "Probe irradiance/pi, before (raw) or after (output) the pixel history; faces sky, "
                                         "reflection and bounce; Reinhard display. "
                                         "Face 3 shows probe age from 0 to 256 frames. Face 4 marks uncovered receivers white.";
            DebugVisualizationData data;
            // Face 3 shows the age the gather stores in its bounce output's alpha.
            data.selection.x         = selection.face >= 3 ? selection.face - 2u : 0u;
            RDGGraphicsPassDesc pass = MakeDebugVisualizationPass(view, color, "WorldCacheDisplaySP", data);
            // Raw GI shows the gather before the pixel history; output GI shows the history's result.
            const bool       raw    = selection.output == DebugOutput::eGIRawSky;
            const RDGTexture signal = selection.face == 1 ? m_outputSpecular
                                    : selection.face >= 2 ? (raw ? m_rawBounce : m_outputBounce)
                                    : raw                 ? m_screenProbes.RecordLitRawSky(graph, Receivers())
                                                          : m_outputSky;
            pass.BindSampledTexture("worldIrradiance", m_sampler, signal);
            AddDebugVisualizationPass(graph, std::move(pass));
        }
    }
    else if (description.available && selection.output == DebugOutput::eGIValidation)
    {
        description.available = bool(m_denoiserValidation[0]) && selection.face < 7;
        description.reason    = "Enable ReLAX and denoiserValidation; faces 0..6 select diagnostics.";
        if (description.available)
        {
            description.reason.clear();
            description.width     = m_extent.x;
            description.height    = m_extent.y;
            description.faceCount = 7;
            description.format    = DataFormat::eR32G32B32A32SFloat;
            description.interpretation =
                "Faces 0..5: slow age, fast age, footprint, clamp sigmas, repair mip, rejection reason. RGB: sky, bounce, reflection. "
                "Face 6: visibility slow/fast age and rejection. Reasons 0..8: accepted, reset, outside, identity, plane, normal, geometric, roughness, view.";
            DebugVisualizationData data;
            data.selection.x         = selection.face;
            data.range.y             = selection.face == 0 || selection.face == 6
                                         ? float(m_uniforms.sampling.z * m_uniforms.resolution.z * m_uniforms.resolution.z)
                                         : 4.0f;
            RDGGraphicsPassDesc pass = MakeDebugVisualizationPass(view, color, "GIDenoiseDebugSP", data);
            pass.BindSampledTexture("validationImage", m_sampler,
                                    m_denoiserValidation[selection.face < 3 || selection.face >= 5 ? 0 : 1]);
            AddDebugVisualizationPass(graph, std::move(pass));
        }
    }
    else if (description.available)
    {
        description.reason.clear();
        description.width             = view.width;
        description.height            = view.height;
        description.format            = DataFormat::eR16G16B16A16SFloat;
        const char* interpretations[] = {
            "Raw GI radiance converted to sRGB; values above one clip. Face 0 sky, face 1 reflection, face 2 bounce.",
            "Output GI radiance converted to sRGB; values above one clip. Face 0 sky, face 1 reflection, face 2 bounce.",
            "History length, black at zero and white at the configured limit. Face 0 diffuse, face 1 reflection.",
            "Raw specular escape fraction: black is blocked, white escapes. Grey averages reference samples.",
            "History rejection (face 0 diffuse, face 1 reflection): green accepted, red reset, yellow outside view, "
            "magenta identity, cyan plane, blue shading normal, orange geometric normal, white roughness, grey view.",
            "Reconstruction fallback: red uses nearest history-fixed diffuse, blue reflection, magenta both; "
            "dark grey interpolates. Native-resolution GI has no fallback."};
        const uint32_t mode          = static_cast<uint32_t>(selection.output) - static_cast<uint32_t>(DebugOutput::eGIRawSky);
        description.interpretation   = interpretations[mode];
        const bool             relax = m_uniforms.reservoir.w != 0u;
        DebugVisualizationData data;
        data.selection.x         = mode;
        data.selection.y         = selection.face == 1 ? 1u : 0u;
        data.selection.z         = m_missingReceiver ? 1u : 0u;
        data.range.y             = static_cast<float>(m_uniforms.sampling.z)
                                 * (relax ? static_cast<float>(m_uniforms.resolution.z * m_uniforms.resolution.z) : 1.0f);
        RDGGraphicsPassDesc pass = MakeDebugVisualizationPass(view, color, "HybridDebugSP", data);
        if (selection.output == DebugOutput::eGIRawSky || selection.output == DebugOutput::eGIReconstructedSky
            || selection.output == DebugOutput::eGIHitMiss)
        {
            const RDGTexture raw      = selection.face == 1 ? m_rawSpecular : selection.face == 2 ? m_rawBounce : m_rawSky;
            const RDGTexture filtered = selection.face == 1 ? m_outputSpecular
                                      : selection.face == 2 ? m_outputBounce
                                                            : m_outputSky;
            const RDGTexture source   = selection.output == DebugOutput::eGIRawSky  ? raw
                                      : selection.output == DebugOutput::eGIHitMiss ? m_rawSpecular
                                                                                    : filtered;
            pass.BindSampledTexture("sourceImage", m_sampler, source);
        }
        else
        {
            const uint32_t layer =
                selection.output == DebugOutput::eGIHistoryLength && data.selection.y != 0 ? Reflection : Length;
            pass.BindSampledTexture("sourceImage", m_sampler, m_history[m_current][layer]->GetDefaultView());
        }
        pass.BindSampledTexture("historyLength", m_sampler, m_history[m_current][Length]->GetDefaultView());
        // Native resolution has no fallback; the receiver identities only satisfy the binding.
        if (m_missingReceiver)
        {
            pass.BindSampledTexture("missingReceiver", m_sampler, m_missingReceiver);
        }
        else
        {
            pass.BindSampledTexture("missingReceiver", m_sampler, m_surfaces.receiver);
        }
        AddDebugVisualizationPass(graph, std::move(pass));
    }
    return description;
}

void HybridGIRenderer::OnRenderGraphExecuted(RenderFrameResult result)
{
    m_screenProbes.OnRenderGraphExecuted(result);
    m_worldCache.OnRenderGraphExecuted(result);
    const bool succeeded = result == RenderFrameResult::eSubmitted;
    m_captureRecorded    = m_captureRecorded && m_recorded && succeeded;

    if (m_recorded && succeeded)
    {
        m_outputHistoryValid = m_stabilizeOutput;
        for (uint32_t side = 0; side < 2; ++side)
        {
            std::fill(std::begin(m_historyNeedsClear[side]), std::end(m_historyNeedsClear[side]), false);
        }
        m_current               = 1 - m_current;
        m_restirLobeInitialized = m_restirLobeIntegral != nullptr;
        m_valid                 = true;
        ++m_frame;
        m_previousModels                  = m_recordedModels;
        m_previousVertices                = m_recordedVertices;
        m_previousVertexGeneration        = m_recordedVertexGeneration;
        m_previousProjection              = m_recordedProjection;
        m_uniforms.previousProjectionView = m_recordedProjectionView;
        m_uniforms.previousViewPosition   = m_recordedViewPosition;
        m_uniforms.previousViewDirection  = m_recordedViewDirection;
        m_geometry                        = m_scene->GetGeometryRevision();
        m_surface                         = m_scene->GetSurfaceRevision();
        m_environment                     = m_scene->GetEnvironmentRevision();
        m_environmentTexture              = m_scene->GetEnvironmentTextureRevision();
        m_radianceGeneration              = m_recordedRadianceGeneration;
        m_previousSettings                = m_recordedSettings;
        m_previousReflections             = m_uniforms.reflection.x != 0;
        m_previousHardwareMask            = m_uniforms.provider.z;
        m_previousVisibility              = m_recordedVisibility;
        m_previousGuideWritten            = m_recordedGuideWritten;
    }
    else if (result == RenderFrameResult::eDeclined && m_prepared)
    {
        m_valid       = m_preparedHistoryValid;
        m_resetReason = m_preparedResetReason;
    }
    else if (result != RenderFrameResult::eDeclined)
    {
        m_outputHistoryValid = false;
        if (!succeeded)
        {
            Destroy();
        }
        m_valid       = false;
        m_resetReason = succeeded ? "inactive" : "failed_frame";
    }
    m_recorded         = false;
    m_prepared         = false;
    m_recordedVertices = nullptr;
    m_surfaces         = {};
}

void HybridGIRenderer::Destroy()
{
    m_screenProbes.Destroy();
    m_worldCache.Destroy();
    DestroyPixelHistory();
}

void HybridGIRenderer::DestroyPixelHistory()
{
    for (uint32_t side = 0; side < 2; ++side)
    {
        for (uint32_t texture = 0; texture < OutputCount; ++texture)
        {
            m_device->DestroyTexture(m_outputHistory[side][texture]);
            m_outputHistory[side][texture] = nullptr;
        }
        for (uint32_t texture = 0; texture < Count; ++texture)
        {
            m_device->DestroyTexture(m_history[side][texture]);
            m_history[side][texture] = nullptr;
        }
        m_device->DestroyBuffer(m_guide[side]);
        m_guide[side] = nullptr;
        for (uint32_t type = 0; type < 2; ++type)
        {
            m_device->DestroyBuffer(m_reservoir[side][type]);
            m_reservoir[side][type] = nullptr;
        }
    }
    m_device->DestroyTexture(m_restirLobeIntegral);
    m_outputHistoryValid    = false;
    m_stabilizeOutput       = false;
    m_restirLobeIntegral    = nullptr;
    m_restirLobeInitialized = false;
    m_previousGuideWritten  = false;
    m_recordedGuideWritten  = false;
    m_previousVertices      = nullptr;
    m_recordedVertices      = nullptr;
    m_valid                 = false;
    m_preparedHistoryValid  = false;
    m_extent                = glm::uvec2(0);
    m_outputExtent          = glm::uvec2(0);
}
} // namespace zen::rc
