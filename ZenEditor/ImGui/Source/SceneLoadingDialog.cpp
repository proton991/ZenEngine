#include "SceneLoadingDialog.h"
#include "Editor/ImGui/EditorTheme.h"
#include "imgui.h"
#include <algorithm>
#include <cstdio>

namespace zen::editor
{
SceneLoadingAction DrawSceneLoadingDialog(const SceneLoadState& state, const std::string& error)
{
    constexpr const char* title = "Opening Scene";

    SceneLoadingAction action   = SceneLoadingAction::None;

    if (state.stage != SceneLoadStage::Idle && !ImGui::IsPopupOpen(title))
    {
        ImGui::OpenPopup(title);
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();

    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));

    ImGui::SetNextWindowSize(ImVec2(std::min(500 * EditorScale(), viewport->Size.x - 40), 0));

    if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
    {
        if (state.stage == SceneLoadStage::Idle || state.stage == SceneLoadStage::Cancelled)
        {
            ImGui::CloseCurrentPopup();
        }
        else
        {
            if (state.recook)
            {
                ImGui::TextUnformatted("Recooking from source");
            }
            ImGui::TextWrapped("%s", state.path.c_str());

            ImGui::Spacing();

            if (state.stage == SceneLoadStage::Failed)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, GetEditorPalette().error);

                ImGui::TextWrapped("Could not %s scene: %s", state.recook ? "recook" : "open", error.c_str());

                ImGui::PopStyleColor();

                if (ImGui::Button("Close") || ImGui::IsKeyPressed(ImGuiKey_Escape))
                {
                    action = SceneLoadingAction::Dismiss;

                    ImGui::CloseCurrentPopup();
                }
            }
            else
            {
                const char* label = "Waiting to start...";

                switch (state.stage)
                {
                    case SceneLoadStage::Reading:
                        label = "Reading scene data...";
                        switch (state.importStage)
                        {
                            case asset::SceneImportStage::DecodingTextures: label = "Decoding textures..."; break;
                            case asset::SceneImportStage::ProcessingMeshes: label = "Processing meshes..."; break;
                            case asset::SceneImportStage::BakingAnimations: label = "Processing animations..."; break;
                            case asset::SceneImportStage::BuildingScene: label = "Building scene data..."; break;
                            case asset::SceneImportStage::CookingAssets: label = "Cooking assets..."; break;
                            case asset::SceneImportStage::ValidatingCache: label = "Validating scene..."; break;
                            case asset::SceneImportStage::ReadingCache: label = "Loading cached scene..."; break;
                            case asset::SceneImportStage::SavingCache: label = "Saving cooked cache..."; break;
                            default: break;
                        }

                        break;
                    case SceneLoadStage::Preparing: label = "Preparing graphics resources..."; break;
                    case SceneLoadStage::Publishing: label = "Building scene views..."; break;
                    case SceneLoadStage::Complete: label = "Scene ready"; break;
                    default: break;
                }

                ImGui::TextUnformatted(state.cancelRequested ? "Cancelling..." : label);

                float      progress     = 0;
                char       overlay[96]  = "Discovering files...";
                const bool readingCache = state.importStage == asset::SceneImportStage::ReadingCache;
                if (state.stage == SceneLoadStage::Reading
                    && (readingCache || state.importStage == asset::SceneImportStage::SavingCache))
                {
                    const uint64_t total     = state.cacheProgress.totalResources;
                    const uint64_t completed = std::min(state.cacheProgress.completedResources, total);
                    progress = total != 0 ? static_cast<float>(static_cast<double>(completed) / static_cast<double>(total))
                                          : -static_cast<float>(ImGui::GetTime());
                    if (readingCache && state.cacheProgress.totalBytes != 0)
                    {
                        const asset::SceneImportCacheProgress& cache = state.cacheProgress;
                        progress = static_cast<float>(static_cast<double>(cache.completedBytes) / cache.totalBytes);
                        std::snprintf(overlay, sizeof(overlay), "%.1f / %.1f MiB, %llu / %llu images, geometry %s",
                                      cache.completedBytes / 1048576.0, cache.totalBytes / 1048576.0,
                                      static_cast<unsigned long long>(cache.completedImages),
                                      static_cast<unsigned long long>(cache.totalImages),
                                      cache.geometryComplete ? "ready" : "loading");
                    }
                    else if (!readingCache && (state.cacheProgress.completedBytes || state.cacheProgress.totalImages))
                    {
                        const asset::SceneImportCacheProgress& cache = state.cacheProgress;
                        std::snprintf(overlay, sizeof(overlay), "%.1f MiB written, %llu / %llu images, geometry %s",
                                      cache.completedBytes / 1048576.0, static_cast<unsigned long long>(cache.completedImages),
                                      static_cast<unsigned long long>(cache.totalImages),
                                      cache.geometryComplete ? "ready" : "saving");
                    }
                    else if (total == 0)
                    {
                        std::snprintf(overlay, sizeof(overlay), "%s",
                                      readingCache ? "Opening package..." : "Preparing cache...");
                    }
                    else if (completed == total)
                    {
                        std::snprintf(overlay, sizeof(overlay), "%s",
                                      readingCache ? "Validating scene..." : "Finalizing cache...");
                    }
                    else
                    {
                        std::snprintf(overlay, sizeof(overlay), "%llu / %llu resources %s",
                                      static_cast<unsigned long long>(completed), static_cast<unsigned long long>(total),
                                      readingCache ? "loaded" : "saved");
                    }
                }
                else if (state.stage == SceneLoadStage::Reading && state.importStage == asset::SceneImportStage::CookingAssets
                         && state.cookProgress.totalTextures != 0)
                {
                    const asset::SceneImportCookProgress& cook      = state.cookProgress;
                    const uint32_t                        total     = cook.totalTextures;
                    const uint32_t                        completed = std::min(cook.completedTextures, total);
                    progress                                        = static_cast<float>(completed) / static_cast<float>(total);
                    if (completed < total && cook.currentMip != 0)
                    {
                        if (cook.normalCheck != 0)
                        {
                            std::snprintf(overlay, sizeof(overlay), "Texture %u / %u    mip %u / %u    normal check %u",
                                          completed + 1, total, cook.currentMip, cook.totalMips, cook.normalCheck);
                        }
                        else
                        {
                            std::snprintf(overlay, sizeof(overlay), "Texture %u / %u    mip %u / %u", completed + 1, total,
                                          cook.currentMip, cook.totalMips);
                        }
                    }
                    else if (completed >= 3 && completed < total && cook.elapsedSeconds >= 1.0)
                    {
                        const double seconds = cook.elapsedSeconds * (total - completed) / completed;
                        std::snprintf(overlay, sizeof(overlay), "%u / %u textures  (~%.0f s left)", completed, total, seconds);
                    }
                    else
                    {
                        std::snprintf(overlay, sizeof(overlay), "%u / %u textures", completed, total);
                    }
                }
                else if (state.stage != SceneLoadStage::Reading || !state.fileProgress.totalKnown
                         || state.fileProgress.totalFiles <= 1
                         || state.fileProgress.processedFiles == state.fileProgress.totalFiles)
                {
                    progress = state.stage == SceneLoadStage::Complete ? 1.0f : -static_cast<float>(ImGui::GetTime());
                    std::snprintf(overlay, sizeof(overlay), "%s", state.stage == SceneLoadStage::Complete ? "Complete" : label);
                }
                else if (state.fileProgress.totalFiles != 0)
                {
                    const uint64_t processed = std::min(state.fileProgress.processedFiles, state.fileProgress.totalFiles);
                    const double fraction = static_cast<double>(processed) / static_cast<double>(state.fileProgress.totalFiles);
                    const uint32_t percent =
                        processed == state.fileProgress.totalFiles
                            ? 100u
                            : std::min(99u, static_cast<uint32_t>(static_cast<double>(processed) * 100.0
                                                                  / static_cast<double>(state.fileProgress.totalFiles)));
                    progress = static_cast<float>(fraction);
                    std::snprintf(overlay, sizeof(overlay), "%u%% (%llu / %llu files)", percent,
                                  static_cast<unsigned long long>(processed),
                                  static_cast<unsigned long long>(state.fileProgress.totalFiles));
                }
                ImGui::ProgressBar(progress, ImVec2(-1, 0), overlay);
                if (state.stage != SceneLoadStage::Complete)
                {
                    ImGui::BeginDisabled(state.cancelRequested);
                    if (ImGui::Button("Cancel") || (!state.cancelRequested && ImGui::IsKeyPressed(ImGuiKey_Escape)))
                    {
                        action = SceneLoadingAction::Cancel;
                    }
                    ImGui::EndDisabled();
                }
            }
        }

        ImGui::EndPopup();
    }

    return action;
}
} // namespace zen::editor
