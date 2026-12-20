#pragma once
#include "Platform/ConfigLoader.h"
#include "ZenRender/Features/GI/VoxelGISettings.h"
#include <span>
#include <string>
#include <string_view>

namespace zen::rc
{
bool LoadVoxelGISettings(const platform::ConfigLoader& config, VoxelGISettings& output, const VoxelGISettings& defaults = {});

// Parsing is transactional: a rejected configuration leaves output untouched. Any configuration key
// (method, tracing, resolution, denoiser, shadow method, ...) turns the optimal configuration off.
bool LoadVoxelGIRuntimeSettings(const platform::ConfigLoader& config,
                                VoxelGIRuntimeSettings&       output,
                                const VoxelGIRuntimeSettings* inherited = nullptr);

// The GI options shared by engine.cfg, ZenApp and the editor's GI settings panel. ZenApp accepts each one
// as --gi-<name>=<value>, where <name> is the key without "voxel_gi_" and with '-' for '_'.
struct GIConfigOption
{
    const char* key;
    const char* values;        // Advertised values. Empty for legacy inputs.
    bool        configuration; // Chosen by the optimal configuration; content options are kept.
};

std::span<const GIConfigOption> GetGIConfigOptions();
std::string                     GetGIConfigArgumentName(const GIConfigOption& option);
const GIConfigOption*           FindGIConfigArgument(std::string_view name);

// engine.cfg lines for every option, which LoadVoxelGIRuntimeSettings reads back to the same settings.
// The optimal configuration writes only the preset and the content options.
std::string FormatGIConfig(const VoxelGIRuntimeSettings& settings, bool enabled);
// The same options as ZenApp arguments on one line.
std::string FormatGIArguments(const VoxelGIRuntimeSettings& settings, bool enabled);
// Replaces the GI options in an engine.cfg text with FormatGIConfig's lines, at the first GI option's line
// (or at the end). Other lines, comments and unrelated keys are kept.
std::string UpdateGIConfigText(std::string_view text, const VoxelGIRuntimeSettings& settings, bool enabled);

} // namespace zen::rc
