#pragma once
#include "Platform/ConfigLoader.h"
#include "ZenRender/Features/GI/GISettings.h"
#include <span>
#include <string>
#include <string_view>

namespace zen::rc
{
bool LoadGISettings(const platform::ConfigLoader& config, GISettings& output, const GISettings& defaults = {});

// Parsing is transactional: a rejected configuration leaves output untouched. Any configuration key
// (method, tracing, resolution, denoiser, shadow method, ...) turns the optimal configuration off.
bool LoadGIRuntimeSettings(const platform::ConfigLoader& config,
                           GIRuntimeSettings&            output,
                           const GIRuntimeSettings*      inherited = nullptr);

// The GI options shared by engine.cfg, ZenApp and the editor's GI settings panel. ZenApp accepts each one
// as --gi-<name>=<value>, where <name> is the key without "gi_" and with '-' for '_'.
struct GIConfigOption
{
    const char* key;
    const char* values;        // Advertised values. Empty for legacy inputs.
    bool        configuration; // Chosen by the optimal configuration; content options are kept.
};

bool ParseRadianceCacheBackendName(std::string_view name, bool& enabled);

std::span<const GIConfigOption> GetGIConfigOptions();
std::span<const GIConfigOption> GetGIConfigAliasOptions();
std::string                     GetGIConfigArgumentName(const GIConfigOption& option);
const GIConfigOption*           FindGIConfigArgument(std::string_view name);

// engine.cfg lines for every option, which LoadGIRuntimeSettings reads back to the same settings.
// The optimal configuration writes only the preset and the content options.
std::string FormatGIConfig(const GIRuntimeSettings& settings, bool enabled);
// The same options as ZenApp arguments on one line.
std::string FormatGIArguments(const GIRuntimeSettings& settings, bool enabled);
// Replaces the GI options in an engine.cfg text with FormatGIConfig's lines, at the first GI option's line
// (or at the end). Other lines, comments and unrelated keys are kept.
std::string UpdateGIConfigText(std::string_view text, const GIRuntimeSettings& settings, bool enabled);

} // namespace zen::rc
