#pragma once
#include "AssetLib/SceneImporter.h"

namespace zen::editor
{
struct SceneProcessingSettings
{
    bool desktop{true};
    // Keep the desktop draft when selecting Reference; its effective request
    // always uses untouched library defaults with all operations disabled.
    zenasset::ProcessingSettings settings{asset::DefaultSourceProcessing};
    bool                         directoryCache{true};
};

struct SceneProcessingState
{
    SceneProcessingSettings draft;
    SceneProcessingSettings applied;
    // Empty for an unopened scene or an explicit package loaded as stored.
    std::string sourcePath;
    std::string error;
    bool        cacheHit{false};
};

inline void ApplySceneProcessingSettings(const SceneProcessingSettings& settings, asset::SceneImportRequest& request)
{
    request.directoryCache = settings.directoryCache;
    if (settings.desktop)
    {
        request.profile    = "desktop";
        request.processing = settings.settings;
    }
    else
    {
        request.UseReferenceProfile();
    }
}
} // namespace zen::editor
