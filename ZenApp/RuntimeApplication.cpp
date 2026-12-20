#include "Graphics/RenderCore/RenderConfig.h"
#include "ZenRender/Renderer/ShaderPrograms.h"
#include "Graphics/RenderCore/RenderingSettings.h"
#include "ZenEngine/Version.h"
#include "ZenRHI/RHIDeviceDesc.h"
#include "ZenFoundation/Version.h"
#include "ZenRHI/Version.h"
#include "ZenRender/Version.h"
#include "ZenAssetProcessor/Version.h"
#include "ZenTest/Version.h"
#include "ZenSample/Version.h"
#include "ZenRender/Scene/Math.h"
#include "ZenRender/Scene/SceneDefs.h"
#include "Utils/Errors.h"
#include "RuntimeApplication.h"
#include "Runtime/PipelineCacheFile.h"
#include "RuntimeLog.h"
#include "AssetLib/SceneLoader.h"
#include "SceneGraph/Material.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "ZenRender/Renderer/RendererServer.h"
#include "ZenRender/Features/DeferredLightingRenderer.h"
#include "Graphics/RenderCore/ScenePresentation.h"
#include "Graphics/RenderCore/SceneRendering.h"
#include "ZenRender/Runtime/ShaderProgram.h"
#include "ZenRender/Features/GI/HybridGIRenderer.h"
#include "ZenRender/Features/GI/VoxelGIRenderer.h"
#include "ZenRender/Features/Shared/LightingCapture.h"
#include "ZenRender/Features/Shared/VoxelGI.h"
#include "Platform/NativeWindow.h"
#include "ZenApp/RuntimeWindow.h"
#include <fstream>
#include <algorithm>
#include <iomanip>
#include <chrono>
#include <cmath>
#include <cstring>
#if defined(ZEN_RUNTIME_DIAGNOSTICS_UI)
#    include "ZenApp/RuntimeOverlay.h"
#endif

namespace zen::runtime
{
namespace
{
const char* GatherName(const rc::HybridGIRenderer* hybrid)
{
    const char* name = "inactive";
    if (hybrid && hybrid->IsHistoryValid())
    {
        name = hybrid->GetRecordedSettings().perPixelDiffuse ? "per_pixel_diffuse"
             : hybrid->GetScreenProbeCount() != 0u           ? "screen_probes"
                                                             : "pixel";
    }
    return name;
}

const char* GetRayProviderName(const rc::VoxelGIRenderer* gi, rc::VoxelGISettings::RayProvider requested)
{
    const rc::VoxelGISettings::RayProvider provider = gi == nullptr            ? requested
                                                    : gi->UsesFieldTraversal() ? rc::VoxelGISettings::RayProvider::Voxel
                                                                               : gi->GetSettings().rayProvider;
    const char*                            name     = "auto";
    if (provider == rc::VoxelGISettings::RayProvider::Voxel)
    {
        name = "compute";
    }
    else if (provider == rc::VoxelGISettings::RayProvider::Hardware)
    {
        name = "hardware";
    }
    return name;
}

class RuntimeApplication final
{
public:
    RuntimeApplication(const RuntimeLaunchSettings& setup, const RuntimeOptions& options) : m_setup(setup), m_options(options)
    {
        m_log      = std::make_shared<RuntimeLog>();
        m_logReady = m_log->Open(std::filesystem::u8path(options.logPath));
        if (!m_logReady)
        {
            m_error = "Cannot create runtime log: " + options.logPath;
        }
        spdlog::default_logger()->sinks().push_back(m_log);
    }

    ~RuntimeApplication()
    {
        if (m_device)
        {
            m_device->WaitForPreviousFrames();
            m_device->DestroyBuffer(m_luminanceReadback);
            for (RHIBuffer* buffer : m_captureBuffers)
            {
                m_device->DestroyBuffer(buffer);
            }
            for (RHIBuffer* buffer : m_rayCountBuffers)
            {
                m_device->DestroyBuffer(buffer);
            }
#if defined(ZEN_RUNTIME_DIAGNOSTICS_UI)
            m_overlay.Destroy();
#endif
            m_session.Reset();
            if (m_rendering)
            {
                m_rendering->Destroy();
                m_rendering.Reset();
            }
            if (m_target)
            {
                m_target->Destroy();
                m_target.Reset();
            }
            m_server.Reset();

            m_device->Destroy();
            m_device.Reset();
        }
        std::vector<spdlog::sink_ptr>& sinks = spdlog::default_logger()->sinks();
        sinks.erase(std::remove(sinks.begin(), sinks.end(), m_log), sinks.end());
    }

    RuntimeExit Run()
    {
        RuntimeExit                 result = Initialize();
        bool                        valid  = result == RuntimeExit::Success;
        const std::function<void()> redraw = [this, &valid]() {
            if (valid && m_session && !m_session->IsClosing() && KeepRunning())
            {
                valid = RenderIteration();
            }
        };
        while (valid && m_session && !m_session->IsClosing() && KeepRunning())
        {
            platform::NativeWindow& window = *m_session->GetWindow();
            window.Update(false, redraw);
            redraw();
            const platform::WindowExtent extent = window.GetFramebufferExtent();
            if (window.IsMinimized() || extent.width == 0 || extent.height == 0)
            {
                platform::NativeWindow::WaitEvents(0.05, redraw);
            }
            else if (m_session->GetState() == RuntimeState::Paused)
            {
                platform::NativeWindow::WaitEvents(1.0 / 15.0, redraw);
            }
        }
        if (result == RuntimeExit::Success && (!valid || (!m_options.batch.empty() && !m_batchDone)))
        {
            result = RuntimeExit::Renderer;
        }
        if (m_device)
        {
            m_device->WaitForPreviousFrames();
            m_device->GetRDGMetrics().CollectGPUResults();
        }
        if (result == RuntimeExit::Success && !m_options.profile.empty())
        {
            m_profile.flush();
            if (!m_profile.good() || !WriteProfileSummary())
            {
                m_error = "Cannot write runtime profile output";
                result  = RuntimeExit::Renderer;
            }
        }
        if (result == RuntimeExit::Success && !m_options.pipelineCache.empty() && !m_device->AreSubmissionsBlocked())
        {
            m_pipelineCache.Save(m_device->GetRHI());
        }
        if (!m_error.empty())
        {
            LOGE("ZenApp: {}", m_error);
        }
        return result;
    }

private:
    // Places the camera for the scene frame about to render; navigation input is locked meanwhile.
    bool ApplyCameraPath(uint64_t frame)
    {
        m_session->SetInputCapture(true, true);
        const bool valid = m_camera.SetState(CameraPathState(m_options.cameraKeys, frame, m_camera.GetState()));
        if (!valid)
        {
            m_error = "Camera path pose at frame " + std::to_string(frame) + " is not a valid camera";
        }
        return valid;
    }

    bool KeepRunning() const
    {
        return m_options.batch.empty() ? (m_options.frames == 0 || GetSceneFrame() < m_options.frames) : !m_batchDone;
    }

    bool ApplyLightPath(uint64_t frame)
    {
        const LightPath&    path  = m_options.lightKeys;
        const LightPathKey& pose  = LightPathPose(path, frame);
        bool                valid = true;
        if (m_appliedPose != &pose)
        {
            rc::RenderScene& scene = *m_rendering->GetScene();
            switch (path.target)
            {
                case PathTarget::Environment:
                {
                    rc::EnvironmentSettings& environment = m_setup.rendering.environment;
                    environment.rotationDegrees          = pose.rotationDegrees;
                    environment.intensity                = pose.intensity;
                    valid = m_rendering->ApplyRenderingSettings(m_setup.rendering, false, m_error);
                    break;
                }
                case PathTarget::CameraLight:
                    m_setup.rendering.cameraLight.position     = pose.position;
                    m_setup.rendering.cameraLight.followCamera = false;
                    m_setup.rendering.cameraLight.enabled      = pose.enabled;
                    valid = m_rendering->ApplyRenderingSettings(m_setup.rendering, false, m_error);
                    break;
                case PathTarget::Instance:
                    valid = path.index < scene.GetRenderableNodes().size();
                    if (valid)
                    {
                        Mat4 transform = scene.GetInstanceTransform(path.index);
                        transform[3]   = Vec4(pose.position, 1);
                        valid          = scene.SetInstanceTransform(path.index, transform);
                    }
                    break;
                case PathTarget::Material:
                {
                    const HeapVector<sg::Material*> materials = m_loaded->scene->GetComponents<sg::Material>();
                    valid                                     = path.index < materials.size();
                    if (valid)
                    {
                        // UpdateMaterial applies scene units and the current normal-map policy.
                        sg::MaterialData data = materials[path.index]->data;
                        data.baseColorFactor  = Vec4(pose.color, pose.hasAlpha ? pose.alpha : data.baseColorFactor.w);
                        if (data.surfaceProperties.w > 0.5f && pose.hasAlpha)
                        {
                            data.diffuseFactor.a = pose.alpha;
                        }
                        data.emissiveFactor = Vec4(pose.emission, data.emissiveFactor.w);
                        if (pose.hasAlphaMode)
                        {
                            data.surfaceProperties.y = static_cast<float>(pose.alphaMode);
                        }
                        if (pose.hasAlphaCutoff)
                        {
                            data.surfaceProperties.x = pose.alphaCutoff;
                        }
                        if (pose.hasTransmission)
                        {
                            data.sheenColorTransmission.w = pose.transmission;
                        }
                        if (pose.hasDiffuseTransmission)
                        {
                            data.diffuseTransmissionColorFactor.w = pose.diffuseTransmission;
                        }
                        if (pose.hasTransmission || pose.hasDiffuseTransmission)
                        {
                            sg::MaterialFeatures features = materials[path.index]->features;
                            features.transmission         = data.sheenColorTransmission.w;
                            features.diffuseTransmission  = data.diffuseTransmissionColorFactor.w;
                            data.materialProperties.w =
                                features == sg::MaterialFeatures{} && !materials[path.index]->pbrWorkflows.specularGlossiness
                                    ? 0.0f
                                    : 1.0f;
                        }
                        valid = scene.UpdateMaterial(path.index, data);
                    }
                    break;
                }
                case PathTarget::Animation:
                    valid = scene.SetAnimation(m_setup.animationClip, m_setup.animationLoop)
                         && scene.AdvanceAnimation(pose.seconds);
                    break;
                case PathTarget::Light:
                case PathTarget::LightPosition:
                    valid = false;
                    for (rc::RenderingLight& entry : m_setup.rendering.lights)
                    {
                        if (entry.id == path.id
                            && (path.target == PathTarget::Light || entry.light.type != rc::SceneLightType::eDirectional))
                        {
                            rc::SceneLight next = entry.light;
                            next.position       = pose.position;
                            if (path.target == PathTarget::Light)
                            {
                                next.intensity = pose.intensity;
                                next.color     = pose.color;
                                next.enabled   = pose.enabled;
                                if (pose.hasDirection)
                                {
                                    next.direction = pose.direction;
                                }
                            }
                            const bool changed = !rc::EqualSceneLight(entry.light, next);
                            entry.light        = next;
                            valid = !changed || m_rendering->ApplyRenderingSettings(m_setup.rendering, false, m_error);
                            break;
                        }
                    }
                    break;
            }
            if (valid)
            {
                m_appliedPose = &pose;
            }
            else if (m_error.empty())
            {
                m_error = "Could not apply scene path key at frame " + std::to_string(frame);
            }
        }
        return valid;
    }

    bool IsCaptureFrame(uint64_t frame) const
    {
        bool selected = frame == m_options.frames || (m_options.startPaused && frame == 1)
                     || (m_options.captureStart != 0 && frame >= m_options.captureStart);
        if (!m_options.captureFrames.empty())
        {
            selected = std::binary_search(m_options.captureFrames.begin(), m_options.captureFrames.end(), frame);
        }
        return selected && !m_options.capture.empty();
    }

    bool PrepareLuminanceCapture(uint64_t frame)
    {
        const bool enabled = m_options.captureLinear || m_options.captureLinearRGB;
        const bool capture = enabled && IsCaptureFrame(frame);
        bool       valid   = true;
        if (capture)
        {
            const rc::RenderView view   = m_target->GetView();
            const uint64_t       floats = m_options.captureLinearRGB ? 5u : 2u;
            const uint64_t       bytes  = uint64_t(view.width) * view.height * floats * sizeof(float);
            if (m_luminanceReadback == nullptr || m_luminanceReadback->GetRequiredSize() < bytes)
            {
                m_device->DestroyBuffer(m_luminanceReadback);
                RHIBufferCreateInfo info{};
                info.size         = bytes;
                info.allocateType = RHIBufferAllocateType::eCPURead;
                info.usageFlags.SetFlag(RHIBufferUsageFlagBits::eTransferDstBuffer);
                m_luminanceReadback = m_device->CreateBuffer(info);
            }
            valid = m_luminanceReadback != nullptr;
        }
        if (enabled)
        {
            m_server->RequestDeferredLightingRenderer()->SetLuminanceCapture(capture ? m_luminanceReadback : nullptr,
                                                                             m_options.captureLinearRGB);
        }
        return valid;
    }

    bool WriteLuminance(const std::string& path)
    {
        // CaptureSceneFrame has already waited for GPU completion.
        bool valid = m_server->RequestDeferredLightingRenderer()->WasLuminanceRecorded();
        if (!valid)
        {
            m_error = "The renderer did not record pre-display linear data for " + path;
        }
        if (valid)
        {
            const uint8_t* data = m_luminanceReadback->Map();
            valid               = data != nullptr;
            if (valid)
            {
                const rc::RenderView  view = m_target->GetView();
                const std::streamsize planeBytes =
                    static_cast<std::streamsize>(uint64_t(view.width) * view.height * sizeof(float));
                if (m_options.captureLinear)
                {
                    const uint8_t* cursor = data;
                    for (const char* suffix : {".luma.f32", ".age.f32"})
                    {
                        std::ofstream file(std::filesystem::u8path(path + suffix), std::ios::binary);
                        file.write(reinterpret_cast<const char*>(cursor), planeBytes);
                        file.close();
                        valid   = valid && file.good();
                        cursor += planeBytes;
                    }
                }
                if (m_options.captureLinearRGB)
                {
                    const uint8_t* rgbData = data + planeBytes * 2;
                    std::ofstream  file(std::filesystem::u8path(path + ".rgb.f32"), std::ios::binary);
                    file.write(reinterpret_cast<const char*>(rgbData), planeBytes * 3);
                    file.close();
                    valid = valid && file.good();
                }
                m_luminanceReadback->Unmap();
            }
        }
        return valid;
    }

    bool CreateCaptureBuffers()
    {
        const uint32_t strides[] = {ZEN_LIGHTING_CAPTURE_BYTES_PER_PIXEL, ZEN_HYBRID_CAPTURE_BYTES_PER_PIXEL};
        const bool     crop      = m_options.captureGI.z != 0;
        const uint64_t cropBytes = rc::GICapture::Bytes(m_options.captureGI, m_target->GetView(), m_device->GetGPUInfo());
        bool           valid     = !crop || cropBytes != 0;
        if (!valid)
        {
            m_error = "GI capture rectangle is outside the view or exceeds device capabilities";
        }
        for (uint32_t index = 0; index < (crop ? 2u : 4u) && valid; ++index)
        {
            RHIBufferCreateInfo info;
            info.size = crop ? cropBytes : uint64_t(m_setup.run.renderWidth) * m_setup.run.renderHeight * strides[index / 2];
            // Batch diagnostics are written only at capture frames. Keeping their two
            // large storage outputs in host memory avoids another 3 GB of resident VRAM
            // at 4K; the existing transfer/readback ordering still governs CPU access.
            info.allocateType = RHIBufferAllocateType::eCPURead;
            info.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eTransferSrcBuffer,
                                     RHIBufferUsageFlagBits::eTransferDstBuffer);
            m_captureBuffers[index] = m_device->CreateBuffer(info);
            valid                   = m_captureBuffers[index] != nullptr;
        }
        return valid;
    }

    bool WriteGICapture(const std::string& path)
    {
        // CaptureSceneFrame has already waited for all producers and the transfer.
        RHIBuffer& buffer = *m_captureBuffers[1];
        bool       valid  = m_server->RequestDeferredLightingRenderer()->WasGICaptureRecorded();
        if (!valid)
        {
            m_error = "GI crop requires screen probes or per-pixel-diffuse and four-sample receiver coverage on " + path;
        }
        else
        {
            const uint8_t* data = buffer.Map();
            valid               = data != nullptr;
            if (valid)
            {
                std::ofstream file(std::filesystem::u8path(path + ".gi.f32"), std::ios::binary);
                file.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(buffer.GetRequiredSize()));
                file.close();
                valid = file.good();
                buffer.Unmap();
            }
            if (!valid)
            {
                m_error = "Failed to read or write GI capture for " + path;
            }
        }
        return valid;
    }

    bool ReadCaptureBuffer(uint32_t index, HeapVector<Vec4>& values)
    {
        RHIBuffer*     buffer = m_captureBuffers[index];
        const uint8_t* data   = buffer->Map();
        bool           valid  = data != nullptr;
        if (valid)
        {
            const size_t stride = index == 1 ? ZEN_LIGHTING_CAPTURE_BYTES_PER_PIXEL : ZEN_HYBRID_CAPTURE_BYTES_PER_PIXEL;
            const size_t bytes  = size_t(m_setup.run.renderWidth) * m_setup.run.renderHeight * stride;
            values.resize(bytes / sizeof(Vec4));
            std::memcpy(values.data(), data, bytes);
            buffer->Unmap();
        }
        return valid;
    }

    static bool WriteCaptureFile(const std::string& path, const HeapVector<Vec4>& values)
    {
        std::ofstream output(std::filesystem::u8path(path), std::ios::binary);
        output.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(values.size() * sizeof(Vec4)));
        output.close();
        return output.good();
    }

    // Why the capture just submitted cannot be used, or nullptr.
    const char* BatchCaptureFailure(const rc::DeferredLightingRenderer& renderer)
    {
        const bool                  submitted = m_device->PollFrameSubmissions();
        const rc::HybridGIRenderer* hybrid    = renderer.GetHybridGI();
        return !submitted                                         ? "the frame submission failed"
             : !renderer.WasLightingCaptureRecorded()             ? "the lighting capture was not recorded"
             : hybrid == nullptr || !hybrid->WasCaptureRecorded() ? "the hybrid GI capture was not recorded"
             : !hybrid->IsHistoryValid()                          ? "the hybrid GI history is invalid"
                                                                  : nullptr;
    }

    // Root-mean-square change of D_direct, D_sky and D_bounce since the previous capture.
    bool BatchCaptureConverged(const HeapVector<Vec4>& values, const GroundTruthFrame& frame, double (&rms)[3]) const
    {
        size_t count = 0;
        for (size_t pixel = 0; !m_previousLighting.empty() && pixel < values.size(); pixel += ZEN_LIGHTING_CAPTURE_COMPONENTS)
        {
            if (values[pixel + 7].w > 0 && m_previousLighting[pixel + 7].w > 0)
            {
                ++count;
                for (uint32_t term = 0; term < 3; ++term)
                {
                    const Vec3 difference  = Vec3(values[pixel + 7 + term] - m_previousLighting[pixel + 7 + term]);
                    rms[term]             += glm::dot(difference, difference);
                }
            }
        }
        bool converged = count > 0;
        for (uint32_t term = 0; term < 3; ++term)
        {
            rms[term] = count == 0 ? 0 : std::sqrt(rms[term] / (3.0 * count));
            converged = converged && std::isfinite(rms[term]) && rms[term] <= std::max(1e-7, frame.noiseRms[term]);
        }
        return converged;
    }

    // Only the converged capture pair is published; earlier stability checks stay in memory.
    bool WriteBatchFrame(const GroundTruthFrame& frame, const HeapVector<Vec4>& lighting, const double (&rms)[3])
    {
        const std::string prefix = m_options.output + "/" + frame.id;
        bool              valid  = true;
        if (frame.hybridPixels.empty())
        {
            HeapVector<Vec4> hybrid;
            valid = ReadCaptureBuffer(3, hybrid) && WriteCaptureFile(prefix + ".lighting.bin", lighting)
                 && WriteCaptureFile(prefix + ".hybrid.bin", hybrid)
                 && WriteCaptureFile(prefix + ".previous.lighting.bin", m_previousLighting)
                 && CaptureGroundTruthEnvironment(*m_device, m_rendering->GetScene()->GetEnvTexture().pPrefiltered,
                                                  prefix + ".environment.bin");
        }
        else
        {
            valid = WriteSelectedHybridCapture(*m_captureBuffers[3], frame, prefix + ".hybrid-pixels.bin");
        }
        valid = valid && WriteFrameSummary(prefix + ".json")
             && WriteRuntimeLaunchSettings(std::filesystem::u8path(prefix + ".zenrender"), m_setup, m_error);
        if (valid)
        {
            std::ofstream convergence(std::filesystem::u8path(prefix + ".convergence.json"));
            convergence << "{\"settledFrames\":" << GetSceneFrame() - m_batchStart << ",\"rms\":[" << rms[0] << ',' << rms[1]
                        << ',' << rms[2] << "]}\n";
            convergence.close();
            valid = convergence.good();
        }
        if (!valid && m_error.empty())
        {
            m_error = "Could not write the ground-truth capture of " + frame.id + " to " + m_options.output;
        }
        return valid;
    }

    bool StartBatchFrame(rc::DeferredLightingRenderer& renderer)
    {
        m_setup = m_options.batch[m_batchIndex].setup;
        // Reloading an unchanged environment would drain the GPU and rebuild its sampling data.
        const bool sameEnvironment = m_setup.rendering.environment.texturePath == m_rendering->GetEnvironment().texturePath;
        const bool valid =
            m_camera.SetState(m_setup.camera)
            && (sameEnvironment || m_rendering->SetEnvironmentTexture(m_setup.rendering.environment.texturePath, m_error))
            && m_rendering->ApplyRenderingSettings(m_setup.rendering, false, m_error);
        if (!valid && m_error.empty())
        {
            m_error = "Could not apply the ground-truth setup of " + m_options.batch[m_batchIndex].id;
        }
        renderer.GetHybridGI()->InvalidateHistory("ground_truth_frame");
        m_batchStart = GetSceneFrame();
        m_batchBegin = GetSceneFrame();
        m_previousLighting.clear();
        return valid;
    }

    bool FinishBatchCapture()
    {
        m_device->WaitForPreviousFrames();
        rc::DeferredLightingRenderer& renderer = *m_server->RequestDeferredLightingRenderer();
        const GroundTruthFrame&       frame    = m_options.batch[m_batchIndex];
        const char*                   failure  = BatchCaptureFailure(renderer);
        HeapVector<Vec4>              values;
        double                        rms[3]{};
        bool                          valid = failure == nullptr && ReadCaptureBuffer(1, values);
        if (!valid)
        {
            m_error = "Ground-truth capture of " + frame.id
                    + " failed: " + (failure != nullptr ? failure : "the lighting readback could not be mapped");
        }
        else if (BatchCaptureConverged(values, frame, rms))
        {
            valid = WriteBatchFrame(frame, values, rms);
            ++m_batchIndex;
            m_batchDone = m_batchIndex == m_options.batch.size();
            valid       = valid && (m_batchDone || StartBatchFrame(renderer));
        }
        else
        {
            valid              = GetSceneFrame() - m_batchStart < std::max(uint64_t(512), m_options.frames * 4);
            m_previousLighting = std::move(values);
            if (!valid)
            {
                m_error = "Ground-truth GI did not converge below the reference noise: " + frame.id;
            }
        }
        renderer.SetLightingCapture(nullptr, nullptr);
        renderer.SetHybridCapture(nullptr, nullptr);
        return valid;
    }

    // The diagnostic replaces the last two frames' traces with the 16x16 counting variant. Counting
    // keeps the pixel estimator without ReSTIR at full GI resolution (HybridGIRenderer), so its first
    // frame is a resize reset; the last frame is logged after a regular one.
    bool BeginRayCountCapture()
    {
        const rc::RenderView view = m_target->GetView();
        RHIBufferCreateInfo  info;
        info.size         = rc::HybridGIRenderer::GetRayCountCaptureBytes(view.width, view.height);
        info.allocateType = RHIBufferAllocateType::eGPU;
        info.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eTransferSrcBuffer);
        m_rayCountBuffers[0] = m_device->CreateBuffer(info);
        info.allocateType    = RHIBufferAllocateType::eCPURead;
        info.usageFlags      = 0;
        info.usageFlags.SetFlag(RHIBufferUsageFlagBits::eTransferDstBuffer);
        m_rayCountBuffers[1]         = m_device->CreateBuffer(info);
        rc::HybridGIRenderer* hybrid = m_server->RequestDeferredLightingRenderer()->GetHybridGI();
        const bool            valid  = m_rayCountBuffers[0] != nullptr && m_rayCountBuffers[1] != nullptr && hybrid != nullptr;
        if (valid)
        {
            hybrid->SetRayCountCapture(m_rayCountBuffers[0], m_rayCountBuffers[1]);
        }
        else
        {
            m_error = "Cannot create the HybridTrace ray-count buffers";
        }
        return valid;
    }

    // Logs the frame's trace totals: compute rays, HW rays, field work and HW candidate-loop
    // iterations, each per feature slot (sky, specular, bounce, reflection; hybrid_ray_counts.glsl).
    bool FinishRayCountCapture()
    {
        m_device->WaitForPreviousFrames();
        rc::HybridGIRenderer* hybrid = m_server->RequestDeferredLightingRenderer()->GetHybridGI();
        const uint8_t* data  = hybrid != nullptr && hybrid->WereRayCountsRecorded() ? m_rayCountBuffers[1]->Map() : nullptr;
        bool           valid = data != nullptr;
        if (valid)
        {
            const glm::uvec2 extent = hybrid->GetGIExtent();
            const uint64_t   tiles  = uint64_t((extent.x + 15u) / 16u) * ((extent.y + 15u) / 16u);
            const uint32_t*  words  = reinterpret_cast<const uint32_t*>(data);
            uint64_t         totals[ZEN_GI_TRACE_COUNT_WORDS]{};
            for (uint64_t tile = 0; tile < tiles; ++tile)
            {
                for (uint32_t word = 0; word < ZEN_GI_TRACE_COUNT_WORDS; ++word)
                {
                    totals[word] += words[tile * ZEN_GI_TRACE_COUNT_WORDS + word];
                }
            }
            uint64_t        breakdown[8]{};
            const uint32_t* pixels = words + tiles * ZEN_GI_TRACE_COUNT_WORDS;
            for (uint64_t pixel = 0; pixel < uint64_t(extent.x) * extent.y; ++pixel)
            {
                for (uint32_t counter = 0; counter < 8; ++counter)
                {
                    breakdown[counter] += pixels[pixel * 8u + counter];
                }
            }
            LOGI("ZenApp trace breakdown: GI={}, hit_light={}, hit_sky={}, reflection={}", breakdown[0], breakdown[1],
                 breakdown[2], breakdown[3]);
            const std::string prefix = !m_options.profile.empty() ? m_options.profile : m_options.logPath;
            if (!prefix.empty())
            {
                const std::string path = fmt::format("{}.trace-{}.bin", prefix, GetSceneFrame());
                std::ofstream     dump(std::filesystem::u8path(path), std::ios::binary);
                // Header: magic GITR, version, GI extent, words per texel, reserved.
                const uint32_t header[] = {0x52544947u, 1u, extent.x, extent.y, 8u, 0u};
                dump.write(reinterpret_cast<const char*>(header), sizeof(header));
                dump.write(reinterpret_cast<const char*>(pixels),
                           static_cast<std::streamsize>(uint64_t(extent.x) * extent.y * 8u * sizeof(uint32_t)));
                dump.close();
                valid = dump.good();
                if (!valid)
                {
                    m_error = "Cannot write the per-texel trace breakdown";
                }
            }
            m_rayCountBuffers[1]->Unmap();
            const char* const groups[] = {"compute", "hardware", "field", "candidates"};
            for (uint32_t group = 0; group < 4; ++group)
            {
                const uint64_t* value = totals + group * 4u;
                LOGI("ZenApp hybrid ray counts: frame={}, gi={}x{}, tiles={}, {}=[{}, {}, {}, {}]", GetSceneFrame(), extent.x,
                     extent.y, tiles, groups[group], value[0], value[1], value[2], value[3]);
            }
        }
        else
        {
            m_error = "The HybridTrace ray counts were not recorded";
        }
        if (hybrid != nullptr && GetSceneFrame() >= m_options.frames)
        {
            hybrid->SetRayCountCapture(nullptr, nullptr);
        }
        return valid;
    }

    bool RenderIteration()
    {
        platform::NativeWindow& window = *m_session->GetWindow();
        // Submission failures remain observable while paused/minimized.
        bool                         valid  = m_device->PollFrameSubmissions();
        const platform::WindowExtent extent = window.GetFramebufferExtent();
        if (valid && !m_session->IsClosing())
        {
            if (!window.IsMinimized() && extent.width > 0 && extent.height > 0)
            {
                DrawUI();
            }
            valid = Frame();
        }
        return valid;
    }

    uint64_t GetSceneFrame() const
    {
        return m_session ? m_session->GetSceneFrame() : 0;
    }

    double GetSceneSeconds() const
    {
        return m_session ? m_session->GetSceneSeconds() : 0;
    }

    void DrawUI()
    {
#if defined(ZEN_RUNTIME_DIAGNOSTICS_UI)
        if (!m_options.noUI)
        {
            const HeapVector<RuntimeLogEntry> logs     = m_log->Snapshot();
            const std::string&                source   = m_setup.sourcePath.empty() ? m_setup.packagePath : m_setup.sourcePath;
            const uint64_t                    dropped  = m_log->GetDropped();
            rc::VoxelGIRuntimeSettings        editedGI = m_setup.rendering.gi;
            if (m_overlay.Draw(*m_session, logs, source, m_options.logPath, false, dropped,
                               m_setup.rendering.algorithm == rc::RenderAlgorithm::eVoxelGI ? &editedGI : nullptr))
            {
                m_log->Clear();
            }
            if (editedGI != m_setup.rendering.gi)
            {
                rc::RenderingSettings edited = m_setup.rendering;
                edited.gi                    = editedGI;
                std::string error;
                if (m_rendering->ApplyRenderingSettings(edited, false, error))
                {
                    m_setup.rendering.gi = editedGI;
                }
                else
                {
                    LOGW("ZenApp GI settings change rejected: {}", error);
                }
            }
        }
#endif
    }

    RuntimeExit Initialize()
    {
        using Clock          = std::chrono::steady_clock;
        const bool profiling = !m_options.profile.empty();
        rc::RenderConfig::GetInstance().rhiDevice.SetWorkerTimingEnabled(profiling);
        const Clock::time_point startup         = profiling ? Clock::now() : Clock::time_point{};
        const RHIWorkerTimes    startupBaseline = profiling ? RHIWorkerTimer::Read() : RHIWorkerTimes{};
        double                  packageMS{};
        LOGI("ZenApp build: ZenEngine {} {}", build::ZenEngine::Commit, build::ZenEngine::State);
        LOGI("ZenApp build: ZenFoundation {} {}", build::ZenFoundation::Commit, build::ZenFoundation::State);
        LOGI("ZenApp build: ZenRHI {} {}", build::ZenRHI::Commit, build::ZenRHI::State);
        LOGI("ZenApp build: ZenRender {} {}", build::ZenRender::Commit, build::ZenRender::State);
        LOGI("ZenApp build: ZenAssetProcessor {} {}", build::ZenAssetProcessor::Commit, build::ZenAssetProcessor::State);
        LOGI("ZenApp build: ZenTest {} {}", build::ZenTest::Commit, build::ZenTest::State);
        LOGI("ZenApp build: ZenSample {} {}", build::ZenSample::Commit, build::ZenSample::State);
        if (m_options.rhiOverride)
        {
            LOGI("Command-line override: RHI mode {}",
                 m_setup.run.rhiMode == RHIExecutionMode::eThreaded ? "threaded" : "inline");
        }
        RuntimeExit result = m_logReady ? RuntimeExit::Package : RuntimeExit::Setup;
        bool        valid  = m_logReady && (m_options.batch.empty() || !IsRTSSLoaded());
        if (m_logReady && !valid)
        {
            m_error = "Ground-truth capture refuses to run while RTSS is loaded";
        }
        if (valid)
        {
            asset::SceneImportRequest request{m_setup.packagePath};
            request.readWorkers               = static_cast<uint32_t>(m_options.readWorkers);
            request.retainCanonicalAsset      = false;
            const Clock::time_point readStart = profiling ? Clock::now() : Clock::time_point{};
            asset::SceneLoadResult  loaded    = asset::LoadScene(request);
            if (profiling)
            {
                packageMS = std::chrono::duration<double, std::milli>(Clock::now() - readStart).count();
            }
            m_error  = loaded.error;
            m_loaded = std::move(loaded.scene);
            valid    = m_loaded && m_loaded->scene->GetRenderableCount() > 0;
            if (valid)
            {
                LOGI("ZenApp scene: vertices={}, indices={}, renderable_nodes={}, submitted_lights={}",
                     m_loaded->vertices.size(), m_loaded->indices.size(), m_loaded->scene->GetRenderableCount(),
                     m_loaded->scene->GetComponents<sg::Light>().size());
            }
        }
        if (m_loaded && !valid)
        {
            m_error = "The prepared package has no renderable scene";
        }
        if (valid)
        {
            result                    = RuntimeExit::Renderer;
            rc::RenderConfig& config  = rc::RenderConfig::GetInstance();
            RHIDeviceDesc&    rhiDesc = config.rhiDevice;
            rhiDesc.SetValidationMode(m_options.requireValidation ? RHIValidationMode::eRequired
                                      : m_setup.run.validation    ? RHIValidationMode::eRequested
                                                                  : RHIValidationMode::eOff);
            rhiDesc.SetGPUMemoryStats(true);
            rhiDesc.SetGPUProfilerMarkers(m_options.gpuMarkers);
            rhiDesc.SetDeviceLossDiagnostics(m_options.deviceLossDiagnostics);
            if (m_options.stallReportSeconds)
            {
                rhiDesc.SetStallReportThreshold(std::chrono::seconds(*m_options.stallReportSeconds));
            }
            if (m_options.stallFatalSeconds)
            {
                rhiDesc.SetStallFatalThreshold(std::chrono::seconds(*m_options.stallFatalSeconds));
            }
            rhiDesc.SetPipelineStatistics(m_options.pipelineStatistics);
            rhiDesc.SetRayTracingDisabled(m_options.disableRT);
            rhiDesc.SetDeviceMemoryLimit(m_options.deviceMemoryLimitMB * 1024 * 1024);
            rhiDesc.SetPresentMode(m_setup.run.presentMode);
            config.hybridHitStream = m_options.hybridHitStream;
            RuntimeWindowSettings settings;
            settings.windowWidth                     = m_setup.run.windowWidth;
            settings.windowHeight                    = m_setup.run.windowHeight;
            settings.renderWidth                     = m_setup.run.renderWidth;
            settings.renderHeight                    = m_setup.run.renderHeight;
            settings.fullscreen                      = m_setup.run.fullscreen;
            settings.followWindow                    = m_setup.run.followWindow;
            settings.vsync                           = m_setup.run.vsync;
            settings.fixedStep                       = m_options.fixedStep;
            settings.warmupFrames                    = uint32_t(m_options.warmupFrames);
            UniquePtr<platform::NativeWindow> window = RuntimeWindow::CreateNativeWindow(settings);
            if (!m_options.pipelineCache.empty())
            {
                m_pipelineCache.Load(m_options.pipelineCache, rhiDesc, uint64_t(m_setup.rendering.algorithm));
            }
            m_device =
                rc::CreateRenderDevice(m_setup.run.framesInFlight, m_setup.run.rhiMode, m_setup.rendering.gi.asyncCompute);
            rhiDesc.SetPipelineCacheSeed({});
            valid = rc::BuildShaderPrograms(*m_device, config.hybridHitStream);
            m_device->Init(nullptr);
            rc::RenderingSettings startupSettings = m_setup.rendering;
            if (m_options.giEntryFrame)
            {
                startupSettings.algorithm = rc::RenderAlgorithm::ePBR;
            }
            if (valid)
            {
                m_server = MakeUnique<rc::RendererServer>(*m_device, startupSettings);
                m_server->RequestDeferredLightingRenderer()->SetGPUCullingEnabled(m_options.gpuCulling);
                m_server->RequestDeferredLightingRenderer()->SetTemporalAAEnabled(m_options.temporalAA);
            }
            else
            {
                m_error = "Failed to initialize scene shader programs";
            }
            const Clock::time_point sceneStart  = profiling ? Clock::now() : Clock::time_point{};
            const RHIWorkerTimes    beforeScene = m_options.profile.empty() ? RHIWorkerTimes{} : RHIWorkerTimer::Read();
            if (valid)
            {
                m_rendering = MakeUnique<rc::SceneRendering>(*m_device);
                m_rendering->InitializeEnvironment(m_setup.defaultEnvironment, m_setup.rendering.environment);
                valid = m_camera.SetState(m_setup.camera) && m_rendering->PrepareScene(*m_loaded, m_camera.GetCamera(), m_error)
                     && m_rendering->CommitScene(m_error)
                     && m_rendering->ApplyRenderingSettings(startupSettings, true, m_error);
            }
            if (valid)
            {
                const bool animated = !m_loaded->scene->GetAssetData().animations.empty();
                valid               = !m_setup.animationEnabled || !animated
                                   || m_rendering->GetScene()->SetAnimation(m_setup.animationClip, m_setup.animationLoop);

                rc::RDGMetricsOptions metrics;
                metrics.gpuTimings  = m_setup.run.gpuTimings || !m_options.profile.empty();
                metrics.nodeTimings = metrics.gpuTimings;
                if (!m_options.profile.empty())
                {
                    m_profile.open(std::filesystem::u8path(m_options.profile + ".rdg.log"), std::ios::out | std::ios::trunc);
                    valid = valid && m_profile.good();
                    m_profile << "rhi_scene_upload=1 package_cpu_ms=" << packageMS << " upload_wall_ms="
                              << std::chrono::duration<double, std::milli>(Clock::now() - sceneStart).count();
                    WriteWorkerTimes(beforeScene, RHIWorkerTimer::Read());
                    metrics.logging.sampleEvery = 1;
                    metrics.logging.minInterval = std::chrono::milliseconds(0);
                    m_device->GetRDGMetrics().SetGPUSink(
                        [this](const rc::RDGMetricsSnapshot& sample) { WriteMetrics(sample); });
                }
                m_device->GetRDGMetrics().Configure(metrics);
                m_target         = MakeUnique<rc::SceneRenderTarget>(*m_device);
                m_session        = MakeUnique<RuntimeWindow>(*m_device, *m_rendering, *m_target, m_camera, std::move(window));
                settings.animate = m_setup.animationEnabled && animated && m_options.lightKeys.target != PathTarget::Animation;
                valid            = valid && m_session->Start(settings, m_setup.run.cameraMoveSpeed);
                if (valid)
                {
                    m_session->Update();
                    valid = m_session->GetWindow() != nullptr && !m_session->IsClosing() && m_session->PrepareFirstView();
                }
            }
            if (valid)
            {
#if defined(ZEN_RUNTIME_DIAGNOSTICS_UI)
                valid = m_options.noUI || m_overlay.Initialize(*m_device, *m_session->GetWindow());
#endif
            }
            if (valid)
            {
                valid = (m_options.batch.empty() && !m_options.captureGI.z) || CreateCaptureBuffers();
            }
            if (valid)
            {
                if (profiling)
                {
                    m_previousWorkerTimes = RHIWorkerTimer::Read();
                    m_profile << "rhi_startup=1 wall_ms="
                              << std::chrono::duration<double, std::milli>(Clock::now() - startup).count();
                    WriteWorkerTimes(startupBaseline, m_previousWorkerTimes);
                }
                LOGI("ZenApp loaded {}. Space: Pause/Resume; Escape: Quit; F1: diagnostics.", m_setup.packagePath);
                result = RuntimeExit::Success;
            }
            else if (m_error.empty())
            {
                m_error = "Runtime graphics, animation, profile output or scene target initialization failed";
            }
        }
        return result;
    }

    void WriteWorkerTimes(const RHIWorkerTimes& before, const RHIWorkerTimes& times)
    {
        constexpr const char* categories[] = {"translation", "pipeline", "resource",      "submission",
                                              "wait",        "idle",     "caller_blocked"};

        static_assert(std::size(categories) == std::tuple_size_v<RHIWorkerTimes>);

        for (size_t i = 0; i < times.size(); ++i)
        {
            m_profile << ' ' << categories[i] << "_ns=" << times[i] - before[i];
        }

        m_profile << '\n';
    }

    bool Frame()
    {
        const std::chrono::steady_clock::time_point frameStart    = std::chrono::steady_clock::now();
        const uint64_t                              previousFrame = GetSceneFrame();
        rc::RenderOverlay*                          overlay       = nullptr;
        bool                                        captureTerms  = false;
        if (!m_options.batch.empty())
        {
            m_session->SetInputCapture(true, true);
            const rc::RendererServer& server = *m_server;
            if (server.IsPreparingGI() || server.IsRefiningGI())
            {
                m_batchStart = previousFrame;
                m_previousLighting.clear();
            }
            const uint64_t frame = previousFrame + 1 - m_batchStart;
            captureTerms         = frame >= m_options.frames - 16 && (frame - (m_options.frames - 16)) % 16 == 0;
            if (captureTerms)
            {
                rc::DeferredLightingRenderer& renderer = *m_server->RequestDeferredLightingRenderer();
                renderer.SetLightingCapture(m_captureBuffers[0], m_captureBuffers[1]);
                renderer.SetHybridCapture(m_captureBuffers[2], m_captureBuffers[3]);
            }
        }
        else if (m_options.captureGI.z)
        {
            const rc::GICapture crop{m_options.captureGI, m_captureBuffers[0], m_captureBuffers[1]};
            const bool          capture = !m_session->IsWarmingUp() && IsCaptureFrame(previousFrame + 1);
            m_server->RequestDeferredLightingRenderer()->SetGICapture(capture ? crop : rc::GICapture{});
        }
#if defined(ZEN_RUNTIME_DIAGNOSTICS_UI)
        overlay = m_options.noUI ? nullptr : &m_overlay;
#endif
        const bool countRays = m_options.hybridRayCounts && previousFrame + 2 >= m_options.frames;
        const bool giReady   = m_options.giEntryFrame != previousFrame + 1
                            || m_rendering->ApplyRenderingSettings(m_setup.rendering, false, m_error);
        bool valid           = giReady && PrepareLuminanceCapture(previousFrame + 1)
                            && (!countRays || m_rayCountBuffers[0] != nullptr || BeginRayCountCapture())
                            && (m_options.cameraKeys.empty() || ApplyCameraPath(previousFrame + 1))
                            && (m_options.lightKeys.keys.empty() || ApplyLightPath(previousFrame + 1)) && m_session->Render(overlay);
        if (!m_options.batch.empty() && GetSceneFrame() - m_batchBegin > 4096)
        {
            // Preparation, refinement and convergence share this budget.
            m_error = "Ground-truth frame " + m_options.batch[m_batchIndex].id + " did not settle within 4096 frames";
            valid   = false;
        }
        if (valid && GetSceneFrame() > previousFrame)
        {
            valid = !countRays || FinishRayCountCapture();
            if (valid && captureTerms)
            {
                valid = !IsRTSSLoaded();
                if (!valid)
                {
                    m_error = "Ground-truth capture refuses to run while RTSS is loaded";
                }
                valid = valid && FinishBatchCapture();
            }
            const rc::SceneCullingResult& culling = m_server->GetRenderingStatus().gpuCulling;
            if (!m_cullingReported || culling.status != m_lastSceneCulling.status)
            {
                LOGI("ZenApp culling: requested={}, path={}, reason={}", m_options.gpuCulling,
                     rc::SceneCullingStatusName(culling.status), rc::SceneCullingFallbackReason(culling.status));
                m_cullingReported = true;
            }
            m_lastSceneCulling                   = culling;
            const rc::RenderView        view     = m_target->GetView();
            const rc::RendererServer&   server   = *m_server;
            const rc::HybridGIRenderer* hybrid   = server.RequestDeferredLightingRenderer()->GetHybridGI();
            const bool                  activeGI = server.GetRenderOption() == rc::RenderOption::eVoxelGI && hybrid != nullptr;
            const glm::uvec2            giExtent = activeGI ? hybrid->GetGIExtent() : glm::uvec2(0);
            if (!m_options.profile.empty())
            {
                const RHIGPUMemoryStats memory = m_device->GetGPUMemoryStats();
                const double            frameMilliseconds =
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameStart).count();
                const RHIWorkerTimes times = m_device->GetRHIThreadMetrics().workerTimeNS;
                m_profile << "rhi_frame=" << GetSceneFrame();
                WriteWorkerTimes(m_previousWorkerTimes, times);
                m_previousWorkerTimes = times;
                m_profile << "scene_frame=" << GetSceneFrame() << " gpu_culling_requested=" << m_options.gpuCulling
                          << " gpu_culling_path=" << rc::SceneCullingStatusName(culling.status)
                          << " candidates=" << culling.candidateCount << " uploaded_bytes=" << culling.uploadedBytes
                          << " fallback=" << std::quoted(rc::SceneCullingFallbackReason(culling.status))
                          << " frame_cpu_ms=" << frameMilliseconds << " gi_preparing=" << server.IsPreparingGI()
                          << " gi_active=" << (giExtent.x > 0 && giExtent.y > 0) << " gi_refining=" << server.IsRefiningGI()
                          << " gpu_allocated_bytes=" << memory.deviceLocalBytes
                          << " gpu_peak_allocated_bytes=" << memory.peakDeviceLocalBytes << '\n';
            }
            const glm::uvec4 extents(giExtent, view.width, view.height);
            if (GetSceneFrame() == 1 || extents != m_reportedExtents)
            {
                m_reportedExtents             = extents;
                const rc::VoxelGIRenderer* gi = server.RequestVoxelGI();
                LOGI("ZenApp render: {}x{}, async-compute={}, RHI={}, ray-provider={}, ray-query={}, diagnostics={}",
                     view.width, view.height, rc::GetAsyncComputeStatusReason(m_device->GetAsyncComputeStatus()),
                     m_setup.run.rhiMode == RHIExecutionMode::eThreaded ? "threaded" : "inline",
                     GetRayProviderName(gi, m_setup.rendering.gi.cone.rayProvider),
                     m_device->GetGPUInfo().rayQuery.IsUsable() ? "available" : "unavailable", overlay != nullptr);
                LOGI("ZenApp GI: gather={}, hardware-mask={}, field-traversal={}, voxel-lighting={}",
                     GatherName(activeGI ? hybrid : nullptr), gi != nullptr ? gi->GetHardwareFeatureMask() : 0u,
                     gi != nullptr && gi->UsesFieldTraversal(), gi != nullptr && gi->UsesVoxelLighting());
                LOGI("ZenApp GI extent: {}x{}, output={}x{}", giExtent.x, giExtent.y, view.width, view.height);
            }
            if (GetSceneFrame() == 1)
            {
                m_device->FlushRHIThread();
                valid = m_device->PollFrameSubmissions();
                if (valid && m_options.startPaused)
                {
                    Pause(true);
                }
            }
            const uint64_t frame    = GetSceneFrame();
            const bool     perFrame = m_options.captureStart != 0 || !m_options.captureFrames.empty();
            if (valid && IsCaptureFrame(frame))
            {
                const std::string path =
                    !perFrame ? m_options.capture : m_options.capture + ".frame-" + std::to_string(GetSceneFrame()) + ".ppm";
                valid = rc::CaptureSceneFrame(*m_device, m_target->GetView().color, path);
                valid = valid && (!(m_options.captureLinear || m_options.captureLinearRGB) || WriteLuminance(path))
                     && (!m_options.captureGI.z || WriteGICapture(path)) && WriteFrameSummary(path + ".json");
            }
        }
        if (!valid)
        {
            if (m_error.empty())
            {
                m_error = "Runtime scene rendering or capture failed";
            }
        }
        return valid;
    }

    void Pause(bool paused)
    {
        if (m_session && paused != (m_session->GetState() == RuntimeState::Paused))
        {
            const bool changed = paused ? m_session->Pause() : m_session->Resume();
            if (changed)
            {
                LOGI("ZenApp {} at scene frame {}, time {:.3f}s", paused ? "Paused" : "Running", GetSceneFrame(),
                     GetSceneSeconds());
            }
        }
    }

    void WriteMetrics(const rc::RDGMetricsSnapshot& sample)
    {
        m_profile << rc::RDGMetrics::Format(sample) << '\n';
    }

    bool WriteFrameSummary(const std::string& path)
    {
        const rc::RenderView          view   = m_target ? m_target->GetView() : rc::RenderView{};
        const platform::NativeWindow* window = m_session ? m_session->GetWindow() : nullptr;
        const platform::WindowExtent  framebuffer =
            window != nullptr ? window->GetFramebufferExtent() : platform::WindowExtent{};
        // UI-only or paused submissions must not replace the last scene frame's path.
        const rc::SceneCullingResult& culling  = m_lastSceneCulling;
        const rc::RendererServer&     server   = *m_server;
        const rc::HybridGIRenderer*   hybrid   = server.RequestDeferredLightingRenderer()->GetHybridGI();
        const rc::VoxelGIRenderer*    gi       = server.RequestVoxelGI();
        const glm::uvec2              giExtent = hybrid != nullptr ? hybrid->GetGIExtent() : glm::uvec2(0);
        const bool                    activeGI         = hybrid != nullptr && hybrid->IsHistoryValid();
        const bool probes = activeGI && (hybrid->GetScreenProbeCount() != 0u || hybrid->GetRecordedSettings().perPixelDiffuse);
        const rc::VoxelGISettings&    recordedSettings = activeGI ? hybrid->GetRecordedSettings() : m_setup.rendering.gi.cone;
        const bool    seed = hybrid != nullptr && hybrid->GetWorldCacheCapacity() != 0 && gi != nullptr
                          && recordedSettings.worldCacheSeed && !probes;
        std::ofstream summary(std::filesystem::u8path(path));
        const Mat4    projectionView = m_camera.GetCamera().GetProjectionMatrix() * m_camera.GetCamera().GetViewMatrix();
        summary << "{\"projectionViewBits\":[";
        for (uint32_t column = 0; column < 4; ++column)
        {
            for (uint32_t row = 0; row < 4; ++row)
            {
                summary << (column == 0 && row == 0 ? "" : ",") << glm::floatBitsToUint(projectionView[column][row]);
            }
        }
        const bool receiverHistory = recordedSettings.temporal || recordedSettings.reblur;
        summary << "],\"scenePathKeyFrame\":" << (m_appliedPose ? m_appliedPose->frame : 0u)
                << ",\"sceneFrames\":" << GetSceneFrame() << ",\"sceneSeconds\":" << GetSceneSeconds()
                << ",\"width\":" << view.width << ",\"height\":" << view.height << ",\"framebufferWidth\":" << framebuffer.width
                << ",\"framebufferHeight\":" << framebuffer.height
                << ",\"fullscreen\":" << (window != nullptr && window->IsFullscreen() ? "true" : "false")
                << ",\"backend\":" << std::quoted(GetRayProviderName(gi, m_setup.rendering.gi.cone.rayProvider))
                << ",\"giMethod\":"
                << std::quoted(gi != nullptr ? rc::GetGIMethodName(rc::GetGIMethod(recordedSettings)) : "inactive")
                << ",\"gather\":" << std::quoted(GatherName(hybrid)) << ",\"freezeDiffuseSampling\":"
                << (activeGI && recordedSettings.perPixelDiffuse && recordedSettings.freezeDiffuseSampling ? "true" : "false")
                << ",\"specularGI\":" << (activeGI && recordedSettings.specularOcclusion ? "true" : "false")
                << ",\"giHigherBounces\":"
                << std::quoted(activeGI && recordedSettings.UsesHigherBounces()
                                   ? rc::GetGIHigherBouncesName(recordedSettings.higherBounces)
                                   : "off")
                << ",\"giWidth\":" << giExtent.x << ",\"giHeight\":" << giExtent.y
                << ",\"referenceSamples\":" << (gi != nullptr ? recordedSettings.referenceSamples : 0u)
                << ",\"referenceTileStride\":" << (gi != nullptr ? recordedSettings.referenceTileStride : 1u)
                << ",\"samplingPhase\":" << (gi != nullptr ? recordedSettings.samplingPhase : 0u)
                << ",\"historyFrames\":" << (activeGI && recordedSettings.temporal ? recordedSettings.historyFrames : 0u)
                << ",\"atrousPasses\":" << (activeGI && recordedSettings.filter ? recordedSettings.atrousPasses : 0u)
                << ",\"reblur\":" << (activeGI && recordedSettings.reblur ? "true" : "false") << ",\"giDenoiser\":"
                << (activeGI && (!probes || (recordedSettings.perPixelDiffuse && (receiverHistory || recordedSettings.filter)))
                            && recordedSettings.referenceSamples == 0
                        ? "true"
                        : "false")
                << ",\"perPixelSpecularHistory\":"
                << (activeGI && recordedSettings.perPixelDiffuse && recordedSettings.temporal && recordedSettings.specularOcclusion
                        ? "true"
                        : "false")
                << ",\"glossyDenoiser\":"
                << (probes && gi != nullptr && recordedSettings.specularOcclusion
                            && (recordedSettings.glossyReflectionHistory || recordedSettings.FiltersProbes())
                        ? "true"
                        : "false")
                << ",\"nativeShadowReuse\":"
                << (probes && gi != nullptr && recordedSettings.nativeShadowReuse && gi->UsesRayTracingPipeline() ? "true"
                                                                                                                  : "false")
                << ",\"giTemporalFilter\":"
                << (activeGI && recordedSettings.temporal && recordedSettings.referenceSamples == 0 ? "true" : "false")
                << ",\"giSpatialFilter\":"
                << (activeGI && recordedSettings.referenceSamples == 0 && recordedSettings.filter ? "true" : "false")
                << ",\"diffuseProbeHistory\":" << (probes && recordedSettings.diffuseProbeHistory ? "true" : "false")
                << ",\"specularProbeHistory\":"
                << (probes && recordedSettings.specularOcclusion && recordedSettings.specularProbeHistory ? "true" : "false")
                << ",\"roughReflectionHistory\":"
                << (probes && recordedSettings.specularOcclusion && recordedSettings.roughReflectionHistory ? "true" : "false")
                << ",\"roughReflectionSpatial\":"
                << (probes && recordedSettings.UsesRoughReflectionSpatial() ? "true" : "false")
                << ",\"glossyReflectionHistory\":"
                << (probes && recordedSettings.specularOcclusion && recordedSettings.glossyReflectionHistory ? "true" : "false")
                << ",\"worldCacheReuse\":"
                << (hybrid && hybrid->GetWorldCacheCapacity() != 0 && recordedSettings.worldCacheReuse ? "true" : "false")
                << ",\"skyGuideHistory\":" << (activeGI && recordedSettings.skyGuideHistory ? "true" : "false")
                << ",\"restirHistory\":" << (activeGI && recordedSettings.restirHistory ? "true" : "false")
                << ",\"outputHistory\":" << (activeGI && recordedSettings.outputHistory ? "true" : "false")
                << ",\"rayTracingPipeline\":" << (gi != nullptr && gi->UsesRayTracingPipeline() ? "true" : "false")
                << ",\"anchoredProbeHistoryFrames\":" << recordedSettings.anchoredProbeHistoryFrames
                << ",\"sampleLocalLightsRequested\":" << (recordedSettings.sampleLocalLights ? "true" : "false")
                << ",\"fastProbeGather\":" << (probes && recordedSettings.fastProbeGather ? "true" : "false")
                << ",\"worldCacheSeed\":" << (seed ? "true" : "false")
                << ",\"giSamplingFrame\":" << (hybrid != nullptr ? hybrid->GetSamplingFrame() : 0u)
                << ",\"historyResetReason\":" << std::quoted(hybrid != nullptr ? hybrid->GetResetReason() : "inactive")
                << ",\"radianceGeneration\":" << (gi != nullptr ? gi->GetRadianceGeneration() : 0u)
                << ",\"worldCacheCapacity\":" << (hybrid != nullptr ? hybrid->GetWorldCacheCapacity() : 0u)
                << ",\"stationaryReceiverFrames\":" << (probes ? hybrid->GetStationaryReceiverFrames() : 0u)
                << ",\"screenProbeCount\":" << (hybrid != nullptr ? hybrid->GetScreenProbeCount() : 0u)
                << ",\"radianceCacheKeyBits\":" << (m_device->GetGPUInfo().supportBufferInt64Atomics ? 64 : 32)
                << ",\"bicubicHistory\":" << (!probes && gi != nullptr && recordedSettings.bicubicHistory ? "true" : "false")
                << ",\"dataDrivenAntiLag\":"
                << (!probes && gi != nullptr && recordedSettings.dataDrivenAntiLag ? "true" : "false")
                << ",\"youngReceiverSamples\":"
                << (!probes && gi != nullptr && recordedSettings.youngReceiverSamples ? "true" : "false")
                << ",\"antiFirefly\":" << (!probes && gi != nullptr && recordedSettings.antiFirefly ? "true" : "false")
                << ",\"footprintReceivers\":"
                << (!probes && gi != nullptr && recordedSettings.footprintReceivers ? "true" : "false")
                << ",\"restirSpatialSamples\":" << (!probes && gi != nullptr ? recordedSettings.restirSpatialSamples : 0u)
                << ",\"restirSpatialVisibility\":"
                << (!probes && gi != nullptr && recordedSettings.restirSpatialVisibility ? "true" : "false")
                << ",\"hardwareFeatureMask\":" << (gi != nullptr ? gi->GetHardwareFeatureMask() : 0u)
                << ",\"deviceMemoryLimitMB\":" << m_options.deviceMemoryLimitMB << ",\"tierFallback\":"
                << std::quoted(gi != nullptr && gi->GetTierFallbackReason() != nullptr ? gi->GetTierFallbackReason() : "")
                << ",\"fieldTraversal\":" << (gi != nullptr && gi->UsesFieldTraversal() ? "true" : "false")
                << ",\"voxelLighting\":" << (gi != nullptr && gi->UsesVoxelLighting() ? "true" : "false")
                << ",\"asyncCompute\":" << std::quoted(rc::GetAsyncComputeStatusReason(m_device->GetAsyncComputeStatus()))
                << ",\"lightingComponents\":" << ZEN_LIGHTING_CAPTURE_COMPONENTS
                << ",\"hybridComponents\":" << ZEN_HYBRID_CAPTURE_COMPONENTS
                << ",\"environmentCubeSize\":" << m_rendering->GetScene()->GetEnvTexture().pPrefiltered->GetWidth()
                << ",\"temporalAARequested\":" << (m_options.temporalAA ? "true" : "false") << ",\"temporalAAResolved\":"
                << (server.RequestDeferredLightingRenderer()->WasTemporalAAResolved() ? "true" : "false")
                << ",\"receiverGIFilter\":" << (probes && receiverHistory ? "true" : "false")
                << ",\"gpuCullingRequested\":" << (m_options.gpuCulling ? "true" : "false")
                << ",\"gpuCullingPath\":" << std::quoted(rc::SceneCullingStatusName(culling.status))
                << ",\"gpuCullingFallbackReason\":" << std::quoted(rc::SceneCullingFallbackReason(culling.status))
                << ",\"gpuCullingCandidates\":" << culling.candidateCount
                << ",\"gpuCullingUploadedBytes\":" << culling.uploadedBytes << "}\n";
        summary.close();
        return summary.good();
    }

    bool WriteProfileSummary()
    {
        return WriteFrameSummary(m_options.profile + ".summary.json")
            && WriteRuntimeLaunchSettings(std::filesystem::u8path(m_options.profile + ".setup.zenrender"), m_setup, m_error);
    }

    RHIBuffer*                       m_luminanceReadback{nullptr};
    const LightPathKey*              m_appliedPose{nullptr};
    RuntimeLaunchSettings            m_setup;
    PipelineCacheFile                m_pipelineCache;
    const RuntimeOptions&            m_options;
    UniquePtr<rc::RenderDevice>      m_device;
    UniquePtr<rc::RendererServer>    m_server;
    UniquePtr<asset::LoadedScene>    m_loaded;
    UniquePtr<rc::SceneRendering>    m_rendering;
    UniquePtr<rc::SceneRenderTarget> m_target;
    UniquePtr<RuntimeWindow>         m_session;
    NavigationCamera                 m_camera;
    std::string                      m_error;
    RHIWorkerTimes                   m_previousWorkerTimes{};
    std::ofstream                    m_profile;
    std::shared_ptr<RuntimeLog>      m_log;
    bool                             m_logReady{false};
    bool                             m_cullingReported{false};
    glm::uvec4                       m_reportedExtents{0};
    rc::SceneCullingResult           m_lastSceneCulling;
    RHIBuffer*                       m_captureBuffers[4]{};
    RHIBuffer*                       m_rayCountBuffers[2]{};
    HeapVector<Vec4>                 m_previousLighting;
    size_t                           m_batchIndex{0};
    uint64_t                         m_batchStart{0};
    uint64_t                         m_batchBegin{0};
    bool                             m_batchDone{false};
#if defined(ZEN_RUNTIME_DIAGNOSTICS_UI)
    RuntimeOverlay m_overlay;
#endif
};
} // namespace

RuntimeExit RunApplication(const RuntimeLaunchSettings& setup, const RuntimeOptions& options)
{
    RuntimeApplication application(setup, options);
    return application.Run();
}
} // namespace zen::runtime
