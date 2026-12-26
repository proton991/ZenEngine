#include "Graphics/RenderCore/RenderCoreDefs.h"
#include "Graphics/RenderCore/RenderConfig.h"
#include "ZenRender/Renderer/ShaderPrograms.h"
#include "ZenRender/Features/DeferredLightingRenderer.h"
#if defined(ZENRENDER_ENABLE_ASYNC_PIPELINES)
#    include "ZenRender/Renderer/ScenePipelineWarmup.h"
#    include "Graphics/RenderCore/ViewPipelines.h"
#    include "Graphics/RenderCore/RenderScene.h"
#endif
#include "Graphics/RenderCore/RenderingSettings.h"
#include "ZenRender/Scene/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/ScenePresentation.h"
#include "AssetTools/SceneTools.h"
#include "EditorApplication.h"
#include "Runtime/PipelineCacheFile.h"
#include "RenderGraphWindow.h"
#include "Editor/ImGui/EditorContext.h"
#include "Editor/ImGui/EditorWorkspace.h"
#include "ZenApp/RuntimeOverlay.h"
#include "Editor/ImGui/EditorTheme.h"
#include "Editor/Platform/EditorApplicationIcon.h"
#include "ImGui/UIContext.h"
#include "Platform/NativeWindow.h"
#include "Platform/BuildInfo.h"
#include "Platform/ConfigLoader.h"
#include "Editor/Model/EditorText.h"
#include "ZenRHI/RHIDeviceDesc.h"
#include "ZenRender/Runtime/ShaderProgram.h"
#include "AssetLib/TextureLoader.h"
#include <spdlog/sinks/base_sink.h>
#include <chrono>
#include <algorithm>
#include <filesystem>
#include <fstream>

namespace zen::editor
{
namespace
{
using Clock = std::chrono::steady_clock;
int64_t Timestamp()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
}

void Mark(const char* event)
{
    LOGI("Editor timeline {} us={}", event, Timestamp());
}

class EditorLogSink final : public spdlog::sinks::base_sink<std::mutex>
{
public:
    explicit EditorLogSink(EditorLog& log) : m_log(log) {}

protected:
    void sink_it_(const spdlog::details::log_msg& message) override
    {
        m_log.Append(int(message.level), std::string(message.payload.data(), message.payload.size()));
    }

    void flush_() override {}

private:
    EditorLog& m_log;
};

// Start beside the most recent scene, else in the configured model directory.
std::string GetDialogFolder(const RecentFiles& recent)
{
    HeapVector<std::filesystem::path> candidates;

    if (!recent.Get().empty())
    {
        candidates.push_back(std::filesystem::u8path(recent.Get().front()).parent_path());
    }

    candidates.push_back(std::filesystem::u8path(platform::ConfigLoader::GetInstance().GetModelBasePath()));

    std::string result;

    for (const std::filesystem::path& candidate : candidates)
    {
        std::error_code error;

        if (result.empty() && !candidate.empty() && std::filesystem::is_directory(candidate, error))
        {
            // Native separators and a trailing separator name a folder rather than a file.
            const std::u8string text = (candidate / "").make_preferred().u8string();

            result                   = std::string(reinterpret_cast<const char*>(text.data()), text.size());
        }
    }

    return result;
}

RHITexture* CreateEditorIconTexture(rc::RenderDevice& device)
{
    const asset::TextureInfo image = asset::TextureLoader::LoadTexture2DFromFile("Editor/zen_engine_menu.png");

    RHITexture* texture            = nullptr;

    if (image.width > 0 && image.height > 0 && !image.data.empty())
    {
        rc::TextureFormat format;

        format.width  = image.width;

        format.height = image.height;

        format.depth  = 1;

        // The UI blends SDR encoded colors, so preserve the PNG's color values.
        format.format = DataFormat::eR8G8B8A8UNORM;

        texture       = device.CreateTextureSampled(format, {.copyUsage = true}, "ZenEditorIcon");

        if (texture != nullptr)
        {
            RHIBufferTextureCopyRegion region{};

            region.textureSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);

            region.textureSubresources.layerCount = 1;

            region.textureSize                    = {image.width, image.height, 1};

            device.UpdateTexture(texture, {&region, 1}, uint32_t(image.data.size()), image.data.data());
        }
    }

    return texture;
}

} // namespace

class EditorApplication::State final : public rc::RenderOverlay
{
public:
    explicit State(EditorOptions options) : m_options(std::move(options)) {}

    bool Initialize()
    {
        // spdlog's sink API uses std::shared_ptr; keep the sink alive until worker teardown.
        m_sink = std::make_shared<EditorLogSink>(m_log);

        spdlog::default_logger()->sinks().push_back(m_sink);

        if (m_options.validation.has_value())
        {
            rc::RenderConfig::GetInstance().rhiDevice.SetValidationEnabled(m_options.validation.value());
        }

        m_settings = m_options.settingsDirectory.empty() ? GetDefaultEditorSettingsDirectory()
                                                         : std::filesystem::u8path(m_options.settingsDirectory);
        const std::string cachePath = PathToUtf8(m_settings / "pipeline-cache.bin");
        RHIDeviceDesc&    rhi       = rc::RenderConfig::GetInstance().rhiDevice;
        rhi.SetGPUMemoryStats(true);
        rhi.SetPipelineTracing(m_options.fullPipelines || m_options.interactionTest || m_options.serialPipelines);
        const platform::ConfigLoader& settings  = platform::ConfigLoader::GetInstance();
        bool                          giEnabled = true;
        settings.ReadBool("gi_enabled", giEnabled);
        const rc::RenderOption mode =
            m_options.mode.value_or(giEnabled ? rc::RenderOption::eRayTracedGI : rc::RenderOption::ePBR);
        Mark("seed_read");
        m_pipelineCache.Load(cachePath, rhi, uint64_t(mode));

        Mark("seed_loaded");
        // Hidden until initialization completes; a pending maximize applies when shown.
        const platform::WindowConfig config{platform::BuildApplicationTitle("ZenEditor"), true, 1440, 900, 0, false};

        m_window = MakeUnique<platform::NativeWindow>(config);

#if defined(ZEN_MACOS)
        if (!InitializeEditorApplicationIcon())
        {
            LOGW("Could not load the ZenEditor application icon");
        }
#endif

        m_windowChrome = MakeUnique<EditorWindowChrome>(*m_window);

        m_windowChrome->Initialize();

        m_window->SetMinimumSize(800, 500);

        if (!m_options.windowed)
        {
            m_window->Maximize();
        }

        m_device = rc::CreateRenderDevice(2, m_options.threaded ? RHIExecutionMode::eThreaded : RHIExecutionMode::eInline);

        rhi.SetPipelineCacheSeed({});
        Mark("device_ready");
        int framebufferWidth                     = 0;

        int framebufferHeight                    = 0;

        const platform::WindowExtent framebuffer = m_window->GetFramebufferExtent();

        framebufferWidth                         = int(framebuffer.width);

        framebufferHeight                        = int(framebuffer.height);

        m_present = m_device->CreateViewport(m_window->GetRHIWindowHandle(), uint32_t(std::max(framebufferWidth, 1)),
                                             uint32_t(std::max(framebufferHeight, 1)), true);

        Mark("programs_begin");
        bool valid = rc::BuildShaderPrograms(*m_device, rc::RenderConfig::GetInstance().hybridHitStream);
        Mark("programs_end");
        m_device->Init(m_present);

        const float scale = m_options.scale > 0 ? m_options.scale : m_window->GetUIScale();
        if (valid)
        {
            m_server = MakeUnique<rc::RendererServer>(*m_device, rc::LoadRendererSettings(settings));
            m_server->SetRenderOption(mode);
            valid = m_ui.Init(*m_window, {true, scale, m_options.scale <= 0, 15.0f});
        }
        else
        {
            LOGE("Failed to initialize scene shader programs");
        }
        if (valid)
        {
            ApplyEditorTheme(scale);
            m_renderer = MakeUnique<ui::ImGuiRenderer>(*m_device);
            valid      = m_renderer->Init(m_ui.GetFonts());
        }
        if (valid)
        {
            m_controller = MakeUnique<EditorController>(*m_device);
            valid        = m_controller->Init(m_settings);
        }

        if (valid)
        {
            LoadEditorPreferences(m_settings, m_controller->GetPreferences());

#if defined(ZEN_MACOS)
            const EditorShortcut quitShortcut{platform::Key::Q, uint16_t(platform::KeyModifier::Super)};

            constexpr const char* quitLabel = "Quit ZenEditor";
#else
            const EditorShortcut quitShortcut{};

            constexpr const char* quitLabel = "Exit";
#endif

            m_controller->GetActions().Register(
                {actions::Exit, quitLabel, quitShortcut, "", nullptr, [this]() { m_exitRequested = true; }});

            m_graphWindow = MakeUnique<RenderGraphWindow>(*m_device, m_options.scale);
            m_controller->GetActions().Register(
                {actions::ShowRenderGraph, "Show RenderGraph", {}, "", nullptr, [this]() { m_showGraphRequested = true; }});
            if (!m_options.graphCapture.empty())
            {
                m_showGraphRequested = true;
                m_graphWindow->SelectPass(m_options.graphSelect);
            }
            m_workspace   = MakeUnique<EditorWorkspace>(m_settings);

            m_context     = MakeUnique<EditorContext>(EditorContext{*m_controller, m_log, *m_renderer, *m_windowChrome});

            m_iconTexture = CreateEditorIconTexture(*m_device);

            if (m_iconTexture != nullptr)
            {
                RHISamplerCreateInfo sampler = RHISamplerCreateInfo::CreateLinearRepeat();

                sampler.repeatU = sampler.repeatV = sampler.repeatW = RHISamplerRepeatMode::eClampToEdge;

                m_context->appIcon = m_renderer->GetRenderer().RegisterTexture(m_iconTexture, m_device->CreateSampler(sampler));
            }

            if (m_context->appIcon.value == 0)
            {
                LOGW("Could not load the ZenEditor menu icon");
            }

            m_context->nativeFileDialog = platform::NativeWindow::SupportsFileDialogs();

            m_workspace->Initialize(*m_context);

            // Appear once, at the final size; the first frame presents after the resize.
            if (!m_options.hidden)
            {
                m_window->Show();

                // Showing a Cocoa window alone does not activate an app launched
                // from an IDE or terminal. Bring the ready editor to the front.
                m_window->Focus();
            }

            const platform::WindowExtent shown = m_window->GetFramebufferExtent();

            Mark("initialized");
            LOGI("ZenEditor initialized: {} RHI, UI scale {}, framebuffer {}x{}, maximized={}",
                 m_options.threaded ? "threaded" : "inline", scale, shown.width, shown.height, m_window->IsMaximized());
        }

        return valid;
    }

    bool BuildRenderGraph(rc::RenderGraph& graph, RHIViewport& viewport) override
    {
        if (m_context->sceneVisible && !m_controller->IsPreviewFrozen())
        {
            m_controller->GetViewport().BuildOverlays(graph);
        }

        // Before the UI pass, which samples the preview image in the same graph.
        if (!m_controller->IsPreviewFrozen())
        {
            m_controller->GetMeshPreview().BuildGraph(graph);
        }

        const ImDrawData* data = m_ui.GetDrawData();

        return data != nullptr && m_renderer->BuildRenderGraph(graph, viewport, *data);
    }

    void SmokeActions(uint32_t frame)
    {
        if (frame == 4)
        {
            m_window->Restore();

            m_window->SetSize(1280, 800);
        }

        if (frame == 6)
        {
            m_window->Minimize();

            platform::NativeWindow::PollEvents();

            m_window->Restore();

            if (m_options.hidden)
            {
                m_window->Hide();
            }
        }

        if (frame == 7)
        {
            m_workspace->SetPanelVisible("SceneViewport", false);
        }

        if (frame == 10)
        {
            m_workspace->SetPanelVisible("SceneViewport", true);
        }

        if (frame == 12)
        {
            m_controller->GetActions().Execute(actions::FrameAll);

            m_controller->Pick(Vec2(0.5f));
        }

        if (frame == 16)
        {
            CameraInput input;

            input.orbit = Vec2(15, -8);

            m_controller->GetCamera().Apply(input);

            // An orientation-sphere drag, which keeps the orbit center in view.
            m_controller->GetCamera().OrbitBy(Vec2(0.7f, 0.35f));
        }

        if (frame == 20)
        {
            m_controller->Pick(Vec2(0.5f));
        }

        if (frame == 24)
        {
            m_controller->GetCamera().SetOrthographic(true);
        }

        if (frame == 36)
        {
            if (m_options.windowed)
            {
                m_window->SetSize(1440, 900);
            }
            else
            {
                m_window->Show();

                m_window->Maximize();

                if (m_options.hidden)
                {
                    m_window->Hide();
                }
            }

            m_workspace->ResetLayout();
        }

        if (frame == 28)
        {
            m_controller->GetCamera().SetOrthographic(false);

            m_workspace->ResetLayout();
        }

        if (frame == 30)
        {
            const HeapVector<SceneAssetItem> assets = m_controller->GetScene().GetAssets().Query("");

            if (!assets.empty())
            {
                m_controller->GetSelection().SelectAsset(assets.back().id);
            }
        }

        // Asset to node selection, followed by browsing references without replacing it.
        if (frame == 33 && !m_controller->GetScene().GetRoots().empty())
        {
            m_controller->GetSelection().SelectNode(m_controller->GetScene().GetRoots()[0]);
        }

        if (frame == 34 || frame == 35)
        {
            const SceneAssetKind kind = frame == 34 ? SceneAssetKind::Material : SceneAssetKind::Texture;

            for (const SceneAssetItem& item : m_controller->GetScene().GetAssets().Query(""))
            {
                if (item.id.kind == kind)
                {
                    m_controller->GetInspector().Open({{}, item.id});

                    break;
                }
            }
        }

        if (frame == 37 || frame == 39)
        {
            m_controller->GetActions().Execute(actions::InspectorBack);
        }

        if (frame == 38)
        {
            m_controller->GetActions().Execute(actions::InspectorForward);
        }
    }

    // Platform picker requests from the previous frame; a chosen path loads this frame.
    void ProcessFileDialog()
    {
        if (m_context->nativeFileDialog && m_fileDialog == FileDialogTarget::None)
        {
            if (m_controller->TakeFileOpenRequest())
            {
                if (m_window->ShowOpenFileDialog({"Scene files", asset::GetSourceSceneFileFilterExtensions()},
                                                 GetDialogFolder(m_controller->GetPreferences().recentFiles)))
                {
                    m_fileDialog = FileDialogTarget::Scene;
                }
            }
            else if (m_controller->TakeEnvironmentFileOpenRequest())
            {
                if (m_window->ShowOpenFileDialog({"Environment textures", "hdr;ktx;dds"}, ZEN_TEXTURE_PATH))
                {
                    m_fileDialog = FileDialogTarget::Environment;
                }
            }
            else if (m_controller->GetPreprocessor().browseRequested)
            {
                m_controller->GetPreprocessor().browseRequested = false;
                if (m_window->ShowOpenFileDialog({"Source models", "gltf;glb;fbx;obj"},
                                                 GetDialogFolder(m_controller->GetPreferences().recentFiles)))
                {
                    m_fileDialog = FileDialogTarget::Preprocess;
                }
            }
            else if (m_controller->GetPreprocessor().browseManifestRequested)
            {
                AssetPreprocessor& build      = m_controller->GetPreprocessor();
                build.browseManifestRequested = false;
                if (m_window->ShowOpenFileDialog({"Placement manifests", "json"},
                                                 GetDialogFolder(m_controller->GetPreferences().recentFiles)))
                {
                    m_fileDialog = FileDialogTarget::PreprocessManifest;
                }
            }
            else if (m_controller->GetPreprocessor().browseOutputRequested)
            {
                AssetPreprocessor& build    = m_controller->GetPreprocessor();
                build.browseOutputRequested = false;
                if (m_window->ShowOpenFolderDialog(build.outputDirectory))
                {
                    m_fileDialog = FileDialogTarget::PreprocessOutput;
                }
            }
        }

        std::string path;

        if (m_window->TakeFileDialogResult(path))
        {
            if (!path.empty())
            {
                if (m_fileDialog == FileDialogTarget::Environment)
                {
                    m_controller->RequestEnvironmentTexture(path);
                }
                else if (m_fileDialog == FileDialogTarget::Scene)
                {
                    m_controller->RequestLoad(path);
                }
                else if (m_fileDialog == FileDialogTarget::Preprocess)
                {
                    m_controller->GetPreprocessor().AddSource(path);
                }
                else if (m_fileDialog == FileDialogTarget::PreprocessManifest)
                {
                    m_controller->GetPreprocessor().manifestPath = path;
                }
                else if (m_fileDialog == FileDialogTarget::PreprocessOutput)
                {
                    m_controller->GetPreprocessor().outputDirectory = path;
                }
            }

            m_fileDialog = FileDialogTarget::None;
        }
    }

#if defined(ZENRENDER_ENABLE_ASYNC_PIPELINES)
    bool DrawShaderProgress(size_t ready, size_t total)
    {
        bool                         valid  = m_device->PollFrameSubmissions();
        const platform::WindowExtent extent = m_window->GetFramebufferExtent();
        if (valid && extent.width && extent.height && !m_window->IsMinimized())
        {
            if (m_present->GetWidth() != extent.width || m_present->GetHeight() != extent.height)
            {
                m_device->ProcessViewportResize(extent.width, extent.height);
            }
            m_ui.BeginFrame(1.0f / 60.0f, m_present->GetWidth(), m_present->GetHeight());
            const ImGuiViewport* viewport = ImGui::GetMainViewport();
            const float          scale    = EditorScale();
            ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, {0.5f, 0.5f});
            ImGui::SetNextWindowSize({std::min(390.0f * scale, viewport->Size.x), 116.0f * scale});
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20 * scale, 16 * scale));
            if (ImGui::Begin("##ShaderProgress", nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoInputs
                                 | ImGuiWindowFlags_NoDocking))
            {
                ImGui::TextUnformatted("Compiling shaders...");
                ImGui::Spacing();
                ImGui::ProgressBar(float(ready) / float(total), ImVec2(-1, 8 * scale), "");
                ImGui::Spacing();
                ImGui::TextDisabled("%zu of %zu pipelines ready", ready, total);
            }
            ImGui::End();
            ImGui::PopStyleVar();
            m_ui.EndFrame();
            const rc::RenderFrameResult result =
                m_server->DispatchRenderWorkloads(m_controller->GetViewport().GetRenderView(), this, false);
            m_device->NextFrame();
            valid = result != rc::RenderFrameResult::eFailed && result != rc::RenderFrameResult::eBlocked;
        }
        return valid;
    }

    bool PrepareScenePipelines()
    {
        using Clock  = std::chrono::steady_clock;
        using Status = rc::PipelinePreparationStatus;
        const HeapVector<rc::ScenePipelineWarmup> requests =
            rc::GetScenePipelineWarmups(*m_device, m_server->GetEffectiveGISettings().lighting);
        bool              valid = true;
        size_t            ready = 0;
        Clock::time_point redraw{};
        Mark("admission");
        for (const rc::ScenePipelineWarmup& request : requests)
        {
            m_window->Update(false);
            if (m_window->ShouldClose())
            {
                break;
            }
            if (Clock::now() >= redraw)
            {
                valid = DrawShaderProgress(ready, requests.size());
                if (!valid)
                {
                    break;
                }
                redraw = Clock::now() + std::chrono::milliseconds(100);
            }
            // Pipeline creation shares the RHI worker with presentation. Pump native events
            // while it compiles, and submit progress frames only between jobs.
            rc::PipelinePreparationResult result = request.TryPrepare(*m_device);
            while (result.status == Status::ePending && !m_window->ShouldClose())
            {
                platform::NativeWindow::WaitEvents(0.005);
                result = request.TryPrepare(*m_device);
            }
            if (result.status == Status::eReady)
            {
                ++ready;
            }
            else if (!m_window->ShouldClose())
            {
                LOGW("Pipeline warmup deferred for {}", request.program.CStr());
                valid = !m_device->AreSubmissionsBlocked();
                if (!valid || result.status == Status::eBusy)
                {
                    break;
                }
            }
        }
        const bool complete = !requests.empty() && ready == requests.size();
        if (complete)
        {
            Mark("full_ready");
        }
        LOGI("Editor startup pipelines ready: {}/{}", ready, requests.size());
        return valid && (!m_options.fullPipelines || complete);
    }
#endif

    int Run()
    {
        Mark("entry");
        bool valid = Initialize();
#if defined(ZENRENDER_ENABLE_ASYNC_PIPELINES)
        if (valid && !m_options.serialPipelines)
        {
            m_pipelines.Start(*m_device, m_options.pipelineWorkers, m_options.fullPipelines, m_options.originalOrder,
                              m_options.learnPipelines ? m_settings / "pipeline-records.bin" : std::filesystem::path{});
            // Admit startup work before even a command-line scene can start loading.
            UpdatePipelines();
        }
        else if (valid && m_server->GetRenderOption() == rc::RenderOption::eRayTracedGI)
        {
            valid       = PrepareScenePipelines();
            m_fullReady = valid && m_options.fullPipelines;
        }
#endif
        if (valid && !m_window->ShouldClose() && !m_options.scene.empty())
        {
            Mark("scene_request");
            m_controller->RequestLoad(m_options.scene);
        }

        uint32_t frame                                 = 0;

        std::chrono::steady_clock::time_point previous = std::chrono::steady_clock::now();

        const std::function<void()> redraw             = [this, &valid, &frame, &previous]() {
            if (valid && !m_window->ShouldClose() && !m_exitRequested && HasPendingFrames(frame))
            {
                valid = RenderIteration(frame, previous);
            }
        };
        while (valid && !m_window->ShouldClose() && !m_exitRequested && HasPendingFrames(frame))
        {
            m_windowChrome->ProcessPendingAction();
            if (m_options.smokeTest && !m_context->preparingView && !m_controller->GetLoadState().IsActive())
            {
                SmokeActions(frame);
            }
            m_window->Update(false, redraw);
            redraw();
            const runtime::RuntimeWindow& play = m_controller->GetPlaySession();
            // No present paces this loop while the main window has nothing to show.
            const bool mainIdle = m_window->IsMinimized() || m_present->GetColorBackBuffer() == nullptr;
            if (mainIdle && (!play.GetWindow() || play.GetWindow()->IsMinimized()) && !m_graphWindow->NeedsRedraw())
            {
#if defined(ZENRENDER_ENABLE_ASYNC_PIPELINES)
                // No latency-sensitive window is presenting. Do not snapshot while
                // the current view or its optional recipes are still compiling.
                const uint64_t creations = m_device->GetPipelineCacheMetrics().creations;
                if (m_pipelines.Ready() && !m_pipelines.Progress().pending && creations != m_checkpointCreations
                    && Clock::now() >= m_nextCheckpoint && !m_controller->GetLoadState().IsActive())
                {
                    m_pipelineCache.Checkpoint(m_device->GetRHI());
                    m_checkpointCreations = creations;
                    m_nextCheckpoint      = Clock::now() + std::chrono::minutes(5);
                }
#endif
                platform::NativeWindow::WaitEvents(0.05, redraw);
            }
        }

        valid = valid && (!m_options.interactionTest || m_interacted) && (!m_options.fullPipelines || m_fullReady);
        if (m_intervalCount)
        {
            uint64_t frames = 0;
            size_t   p95    = 0;
            while (p95 < m_frameIntervals.size() && frames * 100 < m_intervalCount * 95)
            {
                frames += m_frameIntervals[p95++];
            }
            if (p95 == m_frameIntervals.size())
            {
                p95 = m_worstUs / 1000 + 1;
            }
            LOGI("Editor submit intervals count={} p95_ms_upper={} worst_us={}", m_intervalCount, p95, m_worstUs);
        }
        Mark("shutdown_begin");
        Shutdown(valid);
        Mark("shutdown_end");

        return valid ? 0 : 1;
    }

    bool HasPendingFrames(uint32_t frame) const
    {
        return m_options.frames == 0 || frame < m_options.frames || (m_options.fullPipelines && !m_fullReady)
            || m_graphWindow->IsFrameCapturePending();
    }

    bool ShouldPauseEditorRendering(const runtime::RuntimeWindow& play) const
    {
        const platform::NativeWindow* playWindow  = play.GetWindow();
        const bool                    playVisible = playWindow != nullptr && !play.IsClosing() && !playWindow->IsMinimized();
        bool                          pause       = false;
        if (playVisible && play.GetState() != runtime::RuntimeState::Paused)
        {
            const platform::WindowExtent playExtent = playWindow->GetFramebufferExtent();
            const bool                   hasSurface = playExtent.width > 0 && playExtent.height > 0;
            const bool                   synced     = playWindow->IsFullscreen() || m_editorSyncedForPlay;
            pause                                   = hasSurface && !m_window->IsFocused() && synced;
        }
        return pause;
    }

    void BeginInteraction()
    {
        // Schedule input independently of the frame rate. A late frame must
        // include the time it spent waiting before the action was dispatched.
        const int64_t now = Timestamp();
        if (!m_actionUs && m_uiSubmitted && now >= m_nextActionUs)
        {
            m_actionUs = m_nextActionUs ? m_nextActionUs : now;
            if (!m_interacted)
            {
                Mark("action");
            }
            m_controller->GetActions().Execute(actions::Preprocess);
        }
        m_context->focusPreprocess = m_actionUs != 0;
    }

    bool ActionVisible()
    {
        const ImDrawData* data    = m_ui.GetDrawData();
        bool              visible = false;
        for (int i = 0; data && !visible && i < data->CmdListsCount; ++i)
        {
            const ImDrawList* list = data->CmdLists[i];
            visible =
                list->_OwnerName && std::string_view(list->_OwnerName).ends_with("###Preprocess") && list->IdxBuffer.Size > 0;
        }
        return visible;
    }

    void UpdatePipelines()
    {
        m_pipelineCache.FinishCheckpoint(false);
        if (std::exchange(m_context->rebuildCache, false))
        {
            m_pipelineCache.RequestRebuild();
        }
        if (m_context->cacheStatus != m_pipelineCache.Status())
        {
            m_context->cacheStatus       = m_pipelineCache.Status();
            m_context->acceptedSeedBytes = m_device->GetGPUInfo().pipelineCacheSeedBytes;
        }
#if defined(ZENRENDER_ENABLE_ASYNC_PIPELINES)
        if (!m_options.serialPipelines && !m_controller->IsPreviewFrozen())
        {
            EditorViewport&        viewport = m_controller->GetViewport();
            const rc::RenderScene* scene    = viewport.GetRenderScene();
            const rc::RenderView&  view     = viewport.GetRenderView();
            // Let the scene dialog close and present the new layout before
            // collecting the view, which also prepares the environment and TLAS.
            const bool loading       = m_controller->GetLoadState().IsActive();
            const bool closingDialog = std::exchange(m_sceneLoading, loading) && !loading;
            if (std::exchange(m_context->retryPipelines, false))
            {
                m_pipelines.Cancel(*m_device);
            }
            const bool                          collectView = scene && !loading && !closingDialog && view.color && view.depth;
            const rc::ViewPipelines::Generation generation{
                collectView ? m_controller->GetScene().GetGeneration() : 0,
                m_controller->GetRenderingState().GetAppliedRevision(), collectView ? viewport.GetTargetRevision() : 0,
                m_device->GetPipelineCacheMetrics().invalidations, collectView ? scene->GetSurfaceRevision() : 0};
            m_pipelines.Update(*m_device, *m_server, generation, collectView ? &view : nullptr, m_pipelineCache.Rebuilding());
            m_fullReady                          = m_pipelines.FullReady();
            const rc::PipelineProgress& progress = m_pipelines.Progress();
            m_context->preparingView             = scene && (!collectView || !m_pipelines.Ready());
            m_controller->SetViewPipelinesReady(!m_context->preparingView);
            m_context->pipelineError = progress.error;
            m_context->pipelineStatus.clear();
            if (m_context->preparingView)
            {
                m_context->pipelineStatus =
                    progress.required ? fmt::format("View pipelines   {}/{} ready", progress.requiredReady, progress.required)
                                      : "Preparing view...";
            }
            else if (progress.ready < progress.total && progress.total > progress.required)
            {
                m_context->pipelineStatus =
                    fmt::format("Background pipelines   {}/{} ready", progress.ready - progress.requiredReady,
                                progress.total - progress.required);
            }
            if (!progress.slowest.empty())
            {
                m_context->pipelineStatus += fmt::format("   {}   waiting {:.1f} s", progress.slowest, progress.pendingSeconds);
            }
        }
#endif
    }

    bool RenderIteration(uint32_t& frame, std::chrono::steady_clock::time_point& previous)
    {
        const bool returningToEditor = m_controller->GetPlaySession().IsClosing();
        if (returningToEditor)
        {
            m_device->WaitForPreviousFrames();
            m_playOverlay.Destroy();
        }
        m_controller->UpdatePlaySession();
        if (returningToEditor && !m_options.hidden)
        {
            if (m_window->IsMinimized())
            {
                m_window->Restore();
            }
            m_window->Focus();
        }
        bool valid         = m_device->PollFrameSubmissions();

        m_context->focused = m_window->IsFocused();

        m_workspace->ProcessMenuCommands(*m_context);
        // Keep the popup context's restoration target anchored to the editor,
        // which outlives both secondary windows.
        m_ui.MakeCurrent();
        m_graphWindow->Update();
        if (m_showGraphRequested)
        {
            m_showGraphRequested = false;
            m_graphWindow->Open();
        }

        ProcessFileDialog();
        m_controller->GetPreprocessor().Poll();

        if (!m_exitRequested && valid)
        {
            runtime::RuntimeWindow& play = m_controller->GetPlaySession();
            if (!play.IsActive() || play.IsClosing() || play.GetState() == runtime::RuntimeState::Paused
                || m_window->IsFocused())
            {
                m_editorSyncedForPlay = false;
            }

            const platform::WindowExtent framebuffer = m_window->GetFramebufferExtent();
            const int                    width       = int(framebuffer.width);
            const int                    height      = int(framebuffer.height);
            const bool                   pauseEditor = ShouldPauseEditorRendering(play);
            if (pauseEditor != m_editorRenderPaused)
            {
                m_editorRenderPaused = pauseEditor;
                LOGI("ZenEditor main-window rendering {}", pauseEditor ? "paused while Play is active" : "resumed");
            }

            if (width == 0 || height == 0 || pauseEditor)
            {
                previous = std::chrono::steady_clock::now();
            }
            else
            {
                // Window coordinates and framebuffer pixels can differ on HiDPI monitors.
                if (m_present->GetWidth() != uint32_t(width) || m_present->GetHeight() != uint32_t(height))
                {
                    m_device->ProcessViewportResize(uint32_t(width), uint32_t(height));
                }

                const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();

                const float seconds                             = std::chrono::duration<float>(now - previous).count();

                previous                                        = now;

                m_context->seconds                              = std::min(seconds, 0.1f);

                m_context->frameMs = m_context->frameMs == 0 ? seconds * 1000.0f : m_context->frameMs * 0.9f + seconds * 100.0f;

                // Advance outside UI recording. GPU stages can block; restart timing
                // after a transition so navigation does not jump when opening finishes.
                if (m_controller->UpdateSceneLoad())
                {
                    previous = std::chrono::steady_clock::now();
                }

                if (!m_options.environment.empty() && !m_controller->GetLoadState().IsActive()
                    && m_controller->GetViewport().HasScene())
                {
                    m_controller->RequestEnvironmentTexture(std::move(m_options.environment));

                    m_options.environment.clear();
                }

                if (m_options.debugSpecified && m_controller->GetViewport().HasScene()
                    && !m_controller->GetLoadState().IsActive())
                {
                    rc::RenderingSettings settings = m_controller->GetRenderingState().GetDraft();

                    settings.debug.output          = m_options.debugOutput;

                    settings.debug.maximum         = m_options.debugOutput == rc::DebugOutput::eDepth ? 10.0f : 1.0f;


                    m_controller->StageRenderingSettings(settings);

                    m_options.debugSpecified = false;
                }

                m_controller->UpdateRenderingSettings();

                if (m_controller->UpdateEnvironment())
                {
                    previous = std::chrono::steady_clock::now();
                }

                UpdatePipelines();
                m_controller->ProcessPicks();

                m_ui.BeginFrame(m_context->seconds, m_present->GetWidth(), m_present->GetHeight());

                if (m_options.interactionTest)
                {
                    BeginInteraction();
                }
                m_workspace->Draw(*m_context);

                m_ui.EndFrame();

                EditorViewport& viewport      = m_controller->GetViewport();

                rc::RDGDebugSnapshot* capture = nullptr;
                if (!m_context->preparingView && !m_controller->GetPlaySession().IsActive())
                {
                    capture = m_graphWindow->PrepareCapture(*m_controller, m_context->sceneVisible, m_window->IsMinimized());
                }
                const rc::RenderFrameResult result = m_server->DispatchRenderWorkloads(
                    viewport.GetRenderView(), this, m_context->sceneVisible && !m_controller->IsPreviewFrozen(), nullptr,
                    capture);
                if (capture != nullptr)
                {
                    m_graphWindow->CompleteCapture(result == rc::RenderFrameResult::eSubmitted);
                }

                const bool submitted = result == rc::RenderFrameResult::eSubmitted;

                if (submitted && (m_options.interactionTest || m_options.fullPipelines))
                {
                    const int64_t nowUs = Timestamp();
                    if (m_lastSubmitUs)
                    {
                        const int64_t elapsed = nowUs - m_lastSubmitUs;
                        ++m_frameIntervals[std::min<size_t>(elapsed / 1000, 1000)];
                        ++m_intervalCount;
                        m_worstUs = std::max(m_worstUs, elapsed);
                    }
                    m_lastSubmitUs = nowUs;
                }
                if (submitted && !m_uiSubmitted)
                {
                    Mark("first_ui_submit");
                    m_uiSubmitted = true;
                }
                else if (submitted && m_actionUs && ActionVisible())
                {
                    m_device->WaitForPreviousFrames();
                    const int64_t now = Timestamp();
                    LOGI("Editor interaction response_us={}", now - m_actionUs);
                    if (!m_interacted)
                    {
                        Mark("interaction");
                        m_interacted = true;
                    }
                    m_actionUs     = 0;
                    m_nextActionUs = now + 100000;
                    m_workspace->SetPanelVisible("Preprocess", false);
                }
                if (submitted && !m_sceneSubmitted && viewport.HasScene() && m_context->sceneVisible
                    && !m_controller->IsPreviewFrozen() && !m_controller->GetLoadState().IsActive())
                {
                    Mark("scene_submit");
                    if (m_options.interactionTest || m_options.fullPipelines)
                    {
                        m_device->WaitForPreviousFrames();
                        Mark("scene_complete");
                    }
                    m_sceneSubmitted = true;
                }
                viewport.OnSubmitted(submitted && m_context->sceneVisible && !m_controller->IsPreviewFrozen());

                valid = m_controller->RecordRenderingResult(rc::ScriptedFrameResult(result, m_options.frames != 0),
                                                            m_context->sceneVisible && !m_controller->IsPreviewFrozen());

                const bool countFrame = !m_context->preparingView && !m_controller->GetLoadState().IsActive()
                                     && (!m_options.fullPipelines || m_fullReady);
                if (countFrame && submitted && !m_options.capture.empty() && m_options.frames != 0
                    && frame + 1 == m_options.frames)
                {
                    valid = rc::CaptureSceneFrame(*m_device, m_present->GetColorBackBuffer(), m_options.capture);
                }

                if (countFrame && valid && submitted && !m_options.sceneCapture.empty() && m_options.frames != 0
                    && frame + 1 == m_options.frames)
                {
                    valid = viewport.HasScene() && viewport.GetRenderView().color != nullptr
                         && rc::CaptureSceneFrame(*m_device, viewport.GetRenderView().color, m_options.sceneCapture);
                    LOGI("Scene capture {}x{}, temporal AA resolved={}", viewport.GetRenderView().width,
                         viewport.GetRenderView().height, m_server->RequestDeferredLightingRenderer()->WasTemporalAAResolved());
                }

                m_device->NextFrame();

                // Count scene captures and smoke actions from the end of asynchronous loading.
                if (!m_context->pipelineError.empty()
                    && (m_options.fullPipelines || (m_context->preparingView && m_options.frames)))
                {
                    valid = false;
                }
                if (countFrame
                    || (m_options.scene.empty() && !m_options.fullPipelines && !m_options.smokeTest
                        && m_options.sceneCapture.empty() && m_options.graphCapture.empty()))
                {
                    ++frame;
                }

                if (play.GetWindow() != nullptr && !play.IsClosing() && play.GetState() == runtime::RuntimeState::Running
                    && !m_window->IsFocused())
                {
                    m_editorSyncedForPlay = true;
                }
            }
            if (valid && play.GetWindow() && !play.IsClosing())
            {
                if (!m_playOverlay.IsInitialized() && !m_playOverlay.Initialize(*m_device, *play.GetWindow()))
                {
                    LOGE("Could not initialize play diagnostics");
                    play.Quit();
                }
                if (!play.IsClosing())
                {
                    m_log.AppendSince(m_playLogSequence, m_playLogs);
                    if (m_playOverlay.Draw(play, m_playLogs, m_controller->GetRenderingState().GetDraft().scenePath,
                                           "Editor Output", true))
                    {
                        m_playLogs.clear();
                    }
                    rc::RDGDebugSnapshot* capture =
                        m_graphWindow->PrepareCapture(*m_controller, m_context->sceneVisible, m_window->IsMinimized());
                    const bool rendered = play.Render(&m_playOverlay, capture);
                    if (capture != nullptr)
                    {
                        m_graphWindow->CompleteCapture(rendered && capture->accepted);
                    }
                }
            }
        }
        if (!m_controller->GetPlaySession().IsActive() && m_window->IsMinimized())
        {
            m_graphWindow->SynchronizeCapture(*m_controller, m_context->sceneVisible, true);
        }
        const bool graphCapture = !m_options.graphCapture.empty() && m_options.frames != 0 && frame >= m_options.frames;
        if (valid && graphCapture && !m_graphWindow->IsFrameCapturePending() && !m_graphWindow->CaptureSucceeded())
        {
            m_graphWindow->RequestFrameCapture(m_options.graphCapture);
        }
        if (valid)
        {
            m_graphWindow->Draw();
            valid = !m_device->AreSubmissionsBlocked()
                 && (!graphCapture || m_graphWindow->CaptureSucceeded() || m_graphWindow->IsFrameCapturePending());
        }
        return valid;
    }

    void Shutdown(bool cleanExit)
    {
        m_pipelineCache.FinishCheckpoint(true);
        if (m_window)
        {
            m_window->Hide();
        }

        if (m_controller)
        {
            m_controller->CancelSceneLoad();
        }

        if (m_device)
        {
            m_device->WaitForPreviousFrames();
#if defined(ZENRENDER_ENABLE_ASYNC_PIPELINES)
            const bool priorityComplete = m_options.serialPipelines
                                       || (m_pipelines.Ready()
                                           && (m_controller->GetViewport().HasScene()
                                               || m_pipelines.Progress().stock == m_pipelines.Progress().stockReady));
            m_pipelines.Cancel(*m_device);
            m_device->GetRHI().StopPipelineWorkers();
            if (cleanExit && m_sceneSubmitted && !m_device->AreSubmissionsBlocked())
            {
                m_pipelines.SaveRecords(*m_device);
            }
#else
            const bool priorityComplete = true;
#endif
            m_graphWindow.Reset();
            m_playOverlay.Destroy();
            if (m_controller)
            {
                m_controller->GetPlaySession().Shutdown();
            }

            if (m_workspace)
            {
                m_workspace->Save(*m_context);

                if (!SaveEditorPreferences(m_settings, m_controller->GetPreferences()))
                {
                    LOGW("Could not save editor preferences to {}", PathToUtf8(m_settings));
                }
            }

            m_workspace.Reset();

            m_context.Reset();

            if (m_renderer)
            {
                m_renderer->Destroy();
            }

            m_renderer.Reset();

            m_device->DestroyTexture(m_iconTexture);

            m_iconTexture = nullptr;

            m_ui.Destroy();

            if (m_controller)
            {
                m_controller->Destroy();
            }

            m_controller.Reset();

            m_server.Reset();

            if (cleanExit && !m_device->AreSubmissionsBlocked())
            {
                m_pipelineCache.Save(m_device->GetRHI(), priorityComplete);
            }

            LOGI("Editor peak device bytes={}", m_device->GetGPUMemoryStats().peakDeviceLocalBytes);
            m_device->Destroy();

            m_device.Reset();
        }

        m_windowChrome.Reset();

        m_window.Reset();

        if (m_sink)
        {
            std::vector<spdlog::sink_ptr>& sinks = spdlog::default_logger()->sinks();

            sinks.erase(std::remove(sinks.begin(), sinks.end(), m_sink), sinks.end());

            m_sink.reset();
        }
    }

private:
    enum class FileDialogTarget
    {
        None,
        Scene,
        Preprocess,
        PreprocessManifest,
        PreprocessOutput,
        Environment
    };

    FileDialogTarget                     m_fileDialog{FileDialogTarget::None};
    std::array<uint64_t, 1001>           m_frameIntervals{};
    uint64_t                             m_intervalCount{};
    int64_t                              m_lastSubmitUs{};
    int64_t                              m_worstUs{};
    int64_t                              m_actionUs{};
    int64_t                              m_nextActionUs{};
    bool                                 m_uiSubmitted{};
    bool                                 m_interacted{};
    bool                                 m_sceneSubmitted{};
    EditorOptions                        m_options;
    EditorLog                            m_log;
    uint64_t                             m_playLogSequence{0};
    HeapVector<runtime::RuntimeLogEntry> m_playLogs;
    std::shared_ptr<EditorLogSink>       m_sink;
    UniquePtr<platform::NativeWindow>    m_window;
    UniquePtr<EditorWindowChrome>        m_windowChrome;
    UniquePtr<rc::RenderDevice>          m_device;
    UniquePtr<rc::RendererServer>        m_server;
    RHIViewport*                         m_present{nullptr};
    RHITexture*                          m_iconTexture{nullptr};
    ui::UIContext                        m_ui;
    runtime::RuntimeOverlay              m_playOverlay;
    UniquePtr<RenderGraphWindow>         m_graphWindow;
    bool                                 m_showGraphRequested{false};
    UniquePtr<ui::ImGuiRenderer>         m_renderer;
    UniquePtr<EditorController>          m_controller;
    UniquePtr<EditorContext>             m_context;
    UniquePtr<EditorWorkspace>           m_workspace;
    std::filesystem::path                m_settings;
#if defined(ZENRENDER_ENABLE_ASYNC_PIPELINES)
    uint64_t          m_checkpointCreations{};
    Clock::time_point m_nextCheckpoint{};
    rc::ViewPipelines m_pipelines;
    bool              m_sceneLoading{};
#endif
    bool                       m_fullReady{};
    runtime::PipelineCacheFile m_pipelineCache;
    bool                       m_editorSyncedForPlay{false};
    bool                       m_editorRenderPaused{false};
    bool                       m_exitRequested{false};
};

EditorApplication::EditorApplication(EditorOptions options) : m_state(MakeUnique<State>(std::move(options))) {}

EditorApplication::~EditorApplication() = default;

int EditorApplication::Run()
{
    return m_state->Run();
}
} // namespace zen::editor
