#include "ZenFoundation/Memory/Memory.h"
#include "RuntimeApplication.h"
#include "ZenRender/Features/Shared/LightingCapture.h"
#include "Platform/ConfigLoader.h"
#include "Platform/CommandLine.h"
#include <charconv>
#include <iostream>
#include <optional>
#include <cmath>
#include <limits>
#include <fstream>
#include <sstream>
#include <algorithm>

namespace zen::runtime
{
namespace
{
struct LaunchOverrides
{
    std::string                                     giConfiguration;
    std::string                                     giConfigPath;
    std::optional<RHIExecutionMode>                 rhi;
    std::optional<bool>                             fullscreen;
    std::optional<bool>                             vsync;
    std::optional<bool>                             validation;
    std::optional<bool>                             asyncCompute;
    std::optional<bool>                             gpuCulling;
    std::optional<bool>                             staticBlasGrouping;
    std::optional<bool>                             temporalAA;
    std::optional<uint32_t>                         width;
    std::optional<uint32_t>                         height;
    std::optional<rc::GISettings::RayProvider>      backend;
    std::optional<bool>                             diffuseCacheOption;
    std::optional<bool>                             cacheBackendOption;
};

bool ParseUnsigned(std::string_view argument, uint64_t& value, uint64_t maximum, std::string& error, uint64_t minimum = 1)
{
    const size_t                 separator = argument.find('=');
    const std::string_view       text      = argument.substr(separator + 1);
    const std::from_chars_result parsed    = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || value < minimum || value > maximum)
    {
        error = std::string(argument.substr(0, separator)) + " requires an integer from " + std::to_string(minimum) + " to "
              + std::to_string(maximum);
    }
    return error.empty();
}

// Parses "--capture-frames=a,b,c-d" into sorted, unique scene frames (each from 1, at most 4096 frames).
void ParseFrameList(std::string_view argument, HeapVector<uint64_t>& frames, std::string& error)
{
    const size_t     separator = argument.find('=');
    std::string_view text      = argument.substr(separator + 1);
    while (error.empty() && !text.empty())
    {
        const size_t           comma = text.find(',');
        const std::string_view item  = text.substr(0, comma);
        const size_t           dash  = item.find('-');
        uint64_t               first = 0;
        uint64_t               last  = 0;
        const std::string_view low   = item.substr(0, dash);
        const std::string_view high  = dash == std::string_view::npos ? low : item.substr(dash + 1);
        const bool parsedLow  = std::from_chars(low.data(), low.data() + low.size(), first).ptr == low.data() + low.size();
        const bool parsedHigh = std::from_chars(high.data(), high.data() + high.size(), last).ptr == high.data() + high.size();
        if (!parsedLow || !parsedHigh || low.empty() || high.empty() || first == 0 || last < first || last - first >= 4096
            || frames.size() + (last - first + 1) > 4096)
        {
            error = "--capture-frames requires comma-separated frames or ranges a-b from 1, at most 4096 frames";
        }
        for (uint64_t frame = first; error.empty() && frame <= last; ++frame)
        {
            frames.push_back(frame);
        }
        text = comma == std::string_view::npos ? std::string_view() : text.substr(comma + 1);
    }
    if (error.empty() && frames.empty())
    {
        error = "--capture-frames requires at least one frame";
    }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
}

void ParseToggle(std::string_view argument, std::optional<bool>& value, std::string& error)
{
    const size_t           separator = argument.find('=');
    const std::string_view text      = argument.substr(separator + 1);
    if (text == "0" || text == "1")
    {
        value = text == "1";
    }
    else
    {
        error = std::string(argument.substr(0, separator)) + " requires 0 or 1";
    }
}

void ParseGICapture(std::string_view argument, glm::uvec4& region, std::string& error)
{
    std::string_view fields = argument.substr(argument.find('=') + 1);
    bool             valid  = true;
    for (int i = 0; i < 4 && valid; ++i)
    {
        const size_t                 comma  = fields.find(',');
        const std::string_view       value  = fields.substr(0, comma);
        const std::from_chars_result parsed = std::from_chars(value.data(), value.data() + value.size(), region[i]);
        valid                               = parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()
                                           && (comma == std::string_view::npos) == (i == 3);
        if (valid && i < 3)
        {
            fields.remove_prefix(comma + 1);
        }
    }
    if (!valid || !region.z || !region.w || uint64_t(region.z) * region.w > ZEN_GI_CAPTURE_MAX_PIXELS)
    {
        error = "--capture-gi requires x,y,width,height with 1 to " + std::to_string(ZEN_GI_CAPTURE_MAX_PIXELS) + " pixels";
    }
}

void ParseGIOverride(std::string_view argument, LaunchOverrides& overrides, std::string& error)
{
    // Names come from the GI option table shared with engine.cfg and the editor's GI settings panel.
    // Values are parsed by the same ConfigLoader and GI validator as Data/engine.cfg.
    const size_t              equals = argument.find('=');
    const std::string_view    name   = argument.substr(5, equals == std::string_view::npos ? equals : equals - 5);
    const std::string_view    value  = equals == std::string_view::npos ? std::string_view{} : argument.substr(equals + 1);
    const rc::GIConfigOption* option = rc::FindGIConfigArgument(name);
    if (option == nullptr || value.empty()
        || value.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.+-E") != std::string_view::npos)
    {
        error = "Unknown or invalid GI override: " + std::string(argument);
    }
    else if (name == "diffuse-cache")
    {
        if (value != "true" && value != "false")
        {
            error = "Invalid --gi-diffuse-cache value: " + std::string(value) + " (expected true or false)";
        }
        else
        {
            const bool flag = value == "true";
            if (overrides.cacheBackendOption.has_value() && *overrides.cacheBackendOption != flag)
            {
                error = "Conflicting GI cache options: --gi-diffuse-cache and --gi-cache-backend";
            }
            else
            {
                overrides.diffuseCacheOption  = flag;
                overrides.giConfiguration    += std::string(option->key) + "=" + std::string(value) + "\n";
            }
        }
    }
    else if (name == "cache-backend")
    {
        bool flag = false;
        if (!rc::ParseRadianceCacheBackendName(value, flag))
        {
            error = "Invalid --gi-cache-backend value: " + std::string(value) + " (expected none or hash-grid)";
        }
        else if (overrides.diffuseCacheOption.has_value() && *overrides.diffuseCacheOption != flag)
        {
            error = "Conflicting GI cache options: --gi-cache-backend and --gi-diffuse-cache";
        }
        else
        {
            overrides.cacheBackendOption  = flag;
            overrides.giConfiguration    += std::string(option->key) + "=" + std::string(value) + "\n";
        }
    }
    else
    {
        overrides.giConfiguration += std::string(option->key) + "=" + std::string(value) + "\n";
    }
}

std::string GetGIOptionHelp()
{
    std::string help;
    for (const rc::GIConfigOption& option : rc::GetGIConfigOptions())
    {
        if (option.values[0] != '\0')
        {
            help += "       [--gi-" + rc::GetGIConfigArgumentName(option) + "=" + option.values + "]\n";
        }
    }
    for (const rc::GIConfigOption& option : rc::GetGIConfigAliasOptions())
    {
        if (option.values[0] != '\0')
        {
            help += "       [--gi-" + rc::GetGIConfigArgumentName(option) + "=" + option.values + "]\n";
        }
    }
    return help;
}

bool ApplyOverrides(const LaunchOverrides& overrides, RuntimeLaunchSettings& setup, std::string& error)
{
    bool giEnabled = true;
    if (!overrides.giConfigPath.empty())
    {
        std::ifstream input(std::filesystem::u8path(overrides.giConfigPath));
        if (!input)
        {
            error = "Cannot read GI configuration: " + overrides.giConfigPath;
        }
        else
        {
            platform::ConfigLoader config(input);
            if (config.ReadBool("gi_enabled", giEnabled) && rc::LoadGIRuntimeSettings(config, setup.rendering.gi))
            {
                setup.rendering.algorithm = giEnabled ? rc::RenderAlgorithm::eRayTracedGI : rc::RenderAlgorithm::ePBR;
            }
            else
            {
                error = "Invalid GI configuration: " + overrides.giConfigPath;
            }
        }
    }
    if (error.empty() && !overrides.giConfiguration.empty())
    {
        std::istringstream     input(overrides.giConfiguration);
        platform::ConfigLoader config(input);
        if (config.ReadBool("gi_enabled", giEnabled)
            && rc::LoadGIRuntimeSettings(config, setup.rendering.gi, &setup.rendering.gi))
        {
            setup.rendering.algorithm = giEnabled ? rc::RenderAlgorithm::eRayTracedGI : rc::RenderAlgorithm::ePBR;
        }
        else
        {
            error = "Invalid GI overrides:\n" + overrides.giConfiguration;
        }
    }
    if (overrides.rhi.has_value())
    {
        setup.run.rhiMode = *overrides.rhi;
    }
    if (overrides.fullscreen.has_value())
    {
        setup.run.fullscreen = *overrides.fullscreen;
    }
    if (overrides.vsync.has_value())
    {
        setup.run.vsync       = *overrides.vsync;
        setup.run.presentMode = RHIPresentMode::eDefault;
    }
    if (overrides.validation.has_value())
    {
        setup.run.validation = *overrides.validation;
    }
    if (overrides.staticBlasGrouping.has_value())
    {
        setup.rendering.gi.lighting.staticBlasGrouping = *overrides.staticBlasGrouping;
    }
    if (overrides.asyncCompute.has_value())
    {
        setup.rendering.gi.asyncCompute =
            *overrides.asyncCompute ? platform::AsyncComputeMode::eAuto : platform::AsyncComputeMode::eDisabled;
    }
    if (overrides.width.has_value())
    {
        setup.run.windowWidth  = *overrides.width;
        setup.run.renderWidth  = *overrides.width;
        setup.run.followWindow = false;
    }
    if (overrides.height.has_value())
    {
        setup.run.windowHeight = *overrides.height;
        setup.run.renderHeight = *overrides.height;
        setup.run.followWindow = false;
    }
    if (overrides.backend.has_value())
    {
        setup.rendering.algorithm               = giEnabled ? rc::RenderAlgorithm::eRayTracedGI : rc::RenderAlgorithm::ePBR;
        setup.rendering.gi.lighting.rayProvider = *overrides.backend;
    }
    return error.empty();
}

void AddCacheProtectedInputs(HeapVector<std::filesystem::path>& inputs,
                             const std::filesystem::path&       setupPath,
                             const RuntimeLaunchSettings&       setup)
{
    namespace fs = std::filesystem;
    inputs.push_back(setupPath);
    inputs.push_back(fs::u8path(setup.packagePath));
    inputs.push_back(fs::u8path(setup.sourcePath));
    const std::string& environment =
        setup.rendering.environment.texturePath.empty() ? setup.defaultEnvironment : setup.rendering.environment.texturePath;
    inputs.push_back(fs::path(ZEN_TEXTURE_PATH) / fs::u8path(environment.empty() ? "papermill.ktx" : environment));
}

bool ValidatePipelineCacheDestination(const std::string&           setupPath,
                                      const RuntimeLaunchSettings& setup,
                                      const RuntimeOptions&        options,
                                      const LaunchOverrides&       overrides,
                                      std::string&                 error)
{
    namespace fs          = std::filesystem;
    const fs::path  cache = fs::u8path(options.pipelineCache);
    std::error_code code;
    if (!cache.empty())
    {
        HeapVector<fs::path> inputs{fs::u8path(options.cameraPath), fs::u8path(options.lightPath),
                                    fs::u8path(overrides.giConfigPath)};
        AddCacheProtectedInputs(inputs, fs::u8path(setupPath), setup);
        if (!options.batch.empty())
        {
            const fs::path root = fs::u8path(options.groundTruth);
            inputs.push_back(root / "dataset.json");
            for (const GroundTruthFrame& frame : options.batch)
            {
                AddCacheProtectedInputs(inputs, root / "frames" / fs::u8path(frame.id) / "scene.zenrender", frame.setup);
            }
        }
        for (const fs::path& destination : {cache, fs::path(cache) += ".recovery", fs::path(cache) += ".lock"})
        {
            if (fs::exists(destination, code))
            {
                for (const fs::path& input : inputs)
                {
                    if (!input.empty() && fs::exists(input, code) && fs::equivalent(destination, input, code))
                    {
                        error = "--pipeline-cache aliases a launch input: " + options.pipelineCache;
                    }
                    if (code || !error.empty())
                    {
                        break;
                    }
                }
            }
            if (code || !error.empty())
            {
                break;
            }
        }
    }
    if (code)
    {
        error = "Cannot check --pipeline-cache against launch inputs: " + code.message();
    }
    return error.empty();
}

bool ParseOptions(int              argc,
                  char**           argv,
                  std::string&     path,
                  RuntimeOptions&  options,
                  LaunchOverrides& overrides,
                  std::string&     error)
{
    bool geometryStreaming = false;
    for (int index = 1; index < argc && error.empty(); ++index)
    {
        const std::string_view argument(argv[index]);
        if (argument == "--setup" && index + 1 < argc)
        {
            path = argv[++index];
        }
        else if (argument.starts_with("--setup="))
        {
            path = argument.substr(8);
        }
        else if (argument.starts_with("--read-workers="))
        {
            ParseUnsigned(argument, options.readWorkers, 64, error);
        }
        else if (argument.starts_with("--frames="))
        {
            ParseUnsigned(argument, options.frames, std::numeric_limits<uint64_t>::max(), error);
        }
        else if (argument.starts_with("--ground-truth="))
        {
            options.groundTruth = argument.substr(15);
        }
        else if (argument.starts_with("--output="))
        {
            options.output = argument.substr(9);
        }
        else if (argument.starts_with("--camera-path="))
        {
            options.cameraPath = argument.substr(14);
        }
        else if (argument.starts_with("--capture-start="))
        {
            ParseUnsigned(argument, options.captureStart, std::numeric_limits<uint64_t>::max(), error);
        }
        else if (argument.starts_with("--capture-frames="))
        {
            ParseFrameList(argument, options.captureFrames, error);
        }
        else if (argument.starts_with("--capture-gi="))
        {
            ParseGICapture(argument, options.captureGI, error);
        }
        else if (argument.starts_with("--light-path=") || argument.starts_with("--scene-path="))
        {
            if (!options.lightPath.empty() || argument.size() == 13)
            {
                error = "Supply one nonempty scene path";
            }
            options.lightPath = argument.substr(13);
        }
        else if (argument.starts_with("--width=") || argument.starts_with("--height="))
        {
            uint64_t value = 0;
            if (ParseUnsigned(argument, value, 8192, error))
            {
                std::optional<uint32_t>& dimension = argument.starts_with("--width=") ? overrides.width : overrides.height;
                dimension                          = static_cast<uint32_t>(value);
            }
        }
        else if (argument.starts_with("--pipeline-cache=") && argument.size() > 17)
        {
            options.pipelineCache = argument.substr(17);
        }
        else if (argument.starts_with("--capture="))
        {
            options.capture = argument.substr(10);
        }
        else if (argument.starts_with("--profile="))
        {
            options.profile = argument.substr(10);
        }
        else if (argument == "--rhi=inline" || argument == "--rhi=threaded")
        {
            overrides.rhi = argument == "--rhi=inline" ? RHIExecutionMode::eInline : RHIExecutionMode::eThreaded;
        }
        else if (argument == "--fullscreen" || argument == "--windowed")
        {
            overrides.fullscreen = argument == "--fullscreen";
        }
        else if (argument.starts_with("--fullscreen="))
        {
            ParseToggle(argument, overrides.fullscreen, error);
        }
        else if (argument.starts_with("--vsync="))
        {
            ParseToggle(argument, overrides.vsync, error);
        }
        else if (argument.starts_with("--validation="))
        {
            options.requireValidation = argument == "--validation=required";
            if (options.requireValidation)
            {
                overrides.validation = true;
            }
            else
            {
                ParseToggle(argument, overrides.validation, error);
            }
        }
        else if (argument.starts_with("--async-compute="))
        {
            ParseToggle(argument, overrides.asyncCompute, error);
        }
        else if (argument.starts_with("--taa="))
        {
            ParseToggle(argument, overrides.temporalAA, error);
        }
        else if (argument.starts_with("--static-blas-grouping="))
        {
            ParseToggle(argument, overrides.staticBlasGrouping, error);
        }
        else if (argument.starts_with("--gpu-culling="))
        {
            ParseToggle(argument, overrides.gpuCulling, error);
        }
        else if (argument.starts_with("--gi-entry-frame="))
        {
            ParseUnsigned(argument, options.giEntryFrame, std::numeric_limits<uint64_t>::max(), error);
        }
        else if (argument.starts_with("--warmup-frames="))
        {
            ParseUnsigned(argument, options.warmupFrames, 4096, error, 0);
        }
        else if (argument.starts_with("--gi-config=") && argument.size() > 12)
        {
            overrides.giConfigPath = argument.substr(12);
        }
        else if (argument.starts_with("--gi-"))
        {
            ParseGIOverride(argument, overrides, error);
        }
        else if (argument == "--backend=auto" || argument == "--backend=hardware")
        {
            overrides.backend =
                argument == "--backend=auto" ? rc::GISettings::RayProvider::Auto : rc::GISettings::RayProvider::Hardware;
        }
        else if (argument == "--no-ui")
        {
            options.noUI = true;
        }
        else if (argument == "--gpu-markers")
        {
            options.gpuMarkers = true;
        }
        else if (argument == "--device-loss-diagnostics")
        {
            options.deviceLossDiagnostics = true;
        }
        else if (argument.starts_with("--rhi-stall-report-seconds=") || argument.starts_with("--rhi-stall-fatal-seconds="))
        {
            uint64_t seconds{};
            if (ParseUnsigned(argument, seconds, UINT32_MAX, error, 0))
            {
                (argument.starts_with("--rhi-stall-report-seconds=") ? options.stallReportSeconds : options.stallFatalSeconds) =
                    seconds;
            }
        }
        else if (argument == "--pipeline-statistics")
        {
            options.pipelineStatistics = true;
        }
        else if (argument == "--hybrid-hit-stream")
        {
            options.hybridHitStream = true;
        }
        else if (argument == "--disable-rt")
        {
            options.disableRT = true;
        }
        else if (argument.starts_with("--device-memory-limit-mb="))
        {
            ParseUnsigned(argument, options.deviceMemoryLimitMB, 1024ull * 1024, error);
        }
        else if (argument.starts_with("--material-mip-skip="))
        {
            uint64_t value = 0;
            if (ParseUnsigned(argument, value, 31, error, 0))
            {
                options.materialMipSkip = static_cast<uint32_t>(value);
            }
        }
        else if (argument.starts_with("--geometry-coarse=") || argument.starts_with("--geometry-pages="))
        {
            const std::string_view directory = argument.substr(argument.find('=') + 1);
            if (!options.geometryPageDirectory.empty() || directory.empty())
            {
                error = "Specify one nonempty directory with --geometry-coarse or --geometry-pages";
            }
            else
            {
                geometryStreaming             = argument.starts_with("--geometry-pages=");
                options.geometryPageDirectory = directory;
            }
        }
        else if (argument.starts_with("--geometry-error="))
        {
            const std::string_view       text   = argument.substr(argument.find('=') + 1);
            float                        pixels = 0;
            const std::from_chars_result parsed = std::from_chars(text.data(), text.data() + text.size(), pixels);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(pixels) || pixels < 0)
            {
                error = "--geometry-error requires a nonnegative error in pixels";
            }
            else
            {
                options.geometryError = pixels;
            }
        }
        else if (argument.starts_with("--world-radius-m="))
        {
            ParseUnsigned(argument, options.worldRadiusMeters, 1000000, error);
        }
        else if (argument.starts_with("--world-rebase-m="))
        {
            ParseUnsigned(argument, options.worldRebaseMeters, 1000000, error, 0);
        }
        else if (argument.starts_with("--world-prefetch-frames="))
        {
            ParseUnsigned(argument, options.worldPrefetchFrames, UINT32_MAX, error, 0);
        }
        else if (argument.starts_with("--world-preload-m="))
        {
            ParseUnsigned(argument, options.worldPreloadMeters, 1000000, error);
        }
        else if (argument.starts_with("--world-hysteresis-m="))
        {
            ParseUnsigned(argument, options.worldHysteresisMeters, 1000000, error, 0);
        }
        else if (argument.starts_with("--geometry-pool-mib="))
        {
            ParseUnsigned(argument, options.geometryPoolMiB, 1048576, error);
        }
        else if (argument == "--texture-streaming")
        {
            options.textureStreaming = true;
        }
        else if (argument.starts_with("--texture-pool-mib="))
        {
            options.textureStreaming = ParseUnsigned(argument, options.texturePoolMiB, 1024ull * 1024, error, 0);
        }
        else if (argument == "--trace-draws")
        {
            options.traceDraws = true;
        }
        else if (argument == "--trace-residency")
        {
            options.traceResidency = true;
        }
        else if (argument == "--capture-linear")
        {
            options.captureLinear = true;
        }
        else if (argument == "--capture-linear-rgb")
        {
            options.captureLinearRGB = true;
        }
        else if (argument == "--fixed-step")
        {
            options.fixedStep = true;
        }
        else if (argument == "--start-paused")
        {
            options.startPaused = true;
        }
        else
        {
            error = "Unknown or incomplete argument: " + std::string(argument);
        }
    }
    if (geometryStreaming && !options.geometryPoolMiB)
    {
        options.geometryPoolMiB = 160;
    }
    if (error.empty() && (options.geometryPoolMiB || options.geometryError) && !geometryStreaming)
    {
        error = "Geometry pool and error overrides require --geometry-pages";
    }
    if (error.empty() && !options.groundTruth.empty())
    {
        if (!path.empty() || options.output.empty() || options.startPaused || options.disableRT
            || options.deviceMemoryLimitMB != 0 || options.materialMipSkip != 0 || options.traceResidency
            || options.textureStreaming || !options.geometryPageDirectory.empty() || !options.capture.empty()
            || !options.profile.empty() || options.captureStart != 0 || overrides.rhi || overrides.fullscreen || overrides.vsync
            || overrides.validation || overrides.asyncCompute || overrides.gpuCulling || overrides.temporalAA || overrides.width
            || overrides.height || overrides.backend || !overrides.giConfiguration.empty() || !overrides.giConfigPath.empty())
        {
            error = "--ground-truth requires --output and uses the dataset's setup values without run overrides";
        }
        else if (ReadGroundTruthBatch(options.groundTruth, options.batch, error))
        {
            path           = options.groundTruth + "/frames/" + options.batch.front().id + "/scene.zenrender";
            options.frames = std::max(uint64_t(128), options.frames);
            for (const GroundTruthFrame& frame : options.batch)
            {
                options.frames =
                    std::max(options.frames, uint64_t(frame.setup.rendering.gi.lighting.reblurSettings.historyFrames) + 32);
            }
            options.fixedStep = true;
            options.noUI      = true;
            if (options.frames > 4096)
            {
                error = "Ground-truth --frames must not exceed 4096";
            }
        }
    }
    if (error.empty() && path.empty())
    {
        error = "Specify --setup=<file.zenrender>";
    }
    if (error.empty() && !options.cameraPath.empty())
    {
        // Path keys name scene frames, so the timeline must not depend on wall-clock time.
        if (!options.fixedStep || !options.groundTruth.empty() || options.startPaused)
        {
            error = "--camera-path requires --fixed-step and cannot be combined with --ground-truth or --start-paused";
        }
        else
        {
            ReadCameraPath(options.cameraPath, options.cameraKeys, error);
        }
    }
    if (error.empty() && !options.capture.empty() && options.frames == 0 && !options.startPaused)
    {
        error = "--capture requires --frames or --start-paused";
    }
    if (error.empty() && (options.captureLinear || options.captureLinearRGB) && options.capture.empty())
    {
        error = "--capture-linear and --capture-linear-rgb require --capture";
    }
    if (error.empty() && options.captureGI.z
        && (options.capture.empty() || options.captureFrames.empty() || !options.profile.empty()))
    {
        error = "--capture-gi requires --capture and --capture-frames without profiling";
    }
    if (error.empty() && !options.lightPath.empty())
    {
        if (!options.fixedStep || !options.groundTruth.empty() || options.startPaused)
        {
            error = "A scene path requires --fixed-step and cannot be combined with --ground-truth or --start-paused";
        }
        else
        {
            ReadLightPath(options.lightPath, options.lightKeys, error);
        }
    }
    if (error.empty() && options.captureStart != 0
        && (options.capture.empty() || options.captureStart > options.frames || options.startPaused))
    {
        error = "--capture-start requires --capture and --frames >= start, without --start-paused";
    }
    if (error.empty() && !options.captureFrames.empty()
        && (options.capture.empty() || options.captureStart != 0 || options.startPaused
            || options.captureFrames.back() > options.frames))
    {
        error = "--capture-frames requires --capture and --frames >= its last frame, without --capture-start or --start-paused";
    }
    if (error.empty() && options.textureStreaming && (options.traceResidency || options.materialMipSkip != 0))
    {
        error = "Texture streaming cannot be combined with --trace-residency or nonzero --material-mip-skip";
    }
    if (error.empty() && options.traceDraws
        && (options.profile.empty() || !options.frames || !overrides.gpuCulling.value_or(true)))
    {
        error = "--trace-draws requires --profile, --frames and GPU culling";
    }
    if (error.empty() && options.traceResidency && options.profile.empty())
    {
        error = "--trace-residency requires --profile";
    }
    if (error.empty() && options.disableRT && overrides.backend == rc::GISettings::RayProvider::Hardware)
    {
        error = "--backend=hardware cannot be combined with --disable-rt";
    }
    return error.empty();
}
} // namespace
} // namespace zen::runtime

int RuntimeMain(int argc, char** argv)
{
    zen::DefaultAllocator::EnableExitMemoryReport();
    using namespace zen::runtime;
    RuntimeExit result = RuntimeExit::Setup;
    if (argc == 2 && std::string_view(argv[1]) == "--help")
    {
        std::cout
            << "ZenApp --setup=<file.zenrender> [--frames=N] [--read-workers=1..64] [--capture=scene.ppm] [--profile=prefix]\n"
               "       [--fullscreen[=0|1] | --windowed] [--width=N] [--height=N]\n"
               "       [--rhi=inline|threaded] [--async-compute=0|1] [--vsync=0|1] [--validation=0|1|required]\n"
               "       [--backend=auto|hardware] [--gpu-culling=0|1] [--taa=0|1] [--disable-rt] [--gpu-markers] [--no-ui]\n"
               "       [--gi-entry-frame=N (start in PBR and request the configured GI at scene frame N)]\n"
               "       [--warmup-frames=N (hidden scene frames at the first camera before frame 1; default 128)]\n"
               "       [--device-loss-diagnostics] [--rhi-stall-report-seconds=N] [--rhi-stall-fatal-seconds=N]\n"
               "       [--gi-config=engine.cfg (read like Data/engine.cfg; --gi-* options below override it)]\n"
               "       [--device-memory-limit-mb=N (caps device-local heaps; 8192 emulates an 8 GB GPU)]\n"
               "       [--world-radius-m=N --world-preload-m=N --world-hysteresis-m=N --world-prefetch-frames=N]\n"
               "       [--world-rebase-m=N (origin grid in meters, zero disables rebasing)]\n"
               "       [--geometry-pages=DIR [--geometry-pool-mib=N] (detail pool, default 160 MiB)]\n"
               "       [--geometry-error=N (projected pixels, zero requests original geometry)]\n"
               "       [--geometry-coarse=DIR (diagnostic, pin coarsest geometry pages)]\n"
               "       [--texture-streaming (stream indexed material mips, default pool 4096 MiB)]\n"
               "       [--texture-pool-mib=N (enable streaming with a 0..1048576 MiB pool)]\n"
               "       [--material-mip-skip=N (diagnostic: allocate coarser material mips by skipping N finest levels, 0..31)]\n"
               "       [--trace-draws (capture GPU G-buffer commands for a fixed-frame profile)]\n"
               "       [--trace-residency (diagnostic: write <profile>.residency.jsonl texture sharing audit; requires --profile)]\n"
               "       [--pipeline-cache=file (load a compatible seed and save on clean shutdown)]\n"
               "       [--pipeline-statistics (compiler diagnostics; exclude from timing runs)]\n"
               "       [--static-blas-grouping=0|1 (default 1, group compatible static meshes)]\n"
               "       [--hybrid-hit-stream (optional compact secondary-hit buffers)]\n"
               "       [--fixed-step] [--start-paused] [--camera-path=<keys.json> (with --fixed-step)]\n"
               "       [--scene-path=<keys.json> or --light-path=<keys.json> (with --fixed-step)]\n"
               "       [--capture-start=N (writes <capture>.frame-N.ppm each frame from N)]\n"
               "       [--capture-frames=a,b,c-d (writes <capture>.frame-N.ppm at only these frames)]\n"
               "       [--capture-linear (writes .luma.f32 and .age.f32 beside each capture)]\n"
               "       [--capture-linear-rgb (writes interleaved linear HDR .rgb.f32 beside each capture)]\n"
               "       [--capture-gi=x,y,width,height (writes cropped GI signals to .gi.f32 for --capture-frames)]\n"
               "GI options, the engine.cfg keys gi_<name> and the editor's GI settings (Copy as ZenApp arguments):\n"
            << GetGIOptionHelp()
            << "ZenApp --ground-truth=<dataset-directory> --output=<new-run-directory> [--frames=128]\n"
               "Fullscreen defaults on and uses the display's native mode; width/height set the render size.\n"
               "Space: Pause/Resume. Escape: Quit. Camera controls match the editor.\n";
        result = RuntimeExit::Success;
    }
    else
    {
        std::string           path;
        std::string           error;
        RuntimeOptions        options;
        RuntimeLaunchSettings setup;
        LaunchOverrides       overrides;
        bool                  valid = ParseOptions(argc, argv, path, options, overrides, error)
                                   && ReadRuntimeLaunchSettings(std::filesystem::u8path(path), setup, error)
                                   && ValidatePipelineCacheDestination(path, setup, options, overrides, error);
        if (valid)
        {
            valid               = ApplyOverrides(overrides, setup, error);
            options.rhiOverride = overrides.rhi.has_value();
            options.gpuCulling  = overrides.gpuCulling.value_or(true);
            options.temporalAA  = overrides.temporalAA.value_or(false);
            valid               = valid && ValidateRuntimeLaunchSettings(setup, error);
            if (valid && options.giEntryFrame
                && (setup.rendering.algorithm != zen::rc::RenderAlgorithm::eRayTracedGI || !options.groundTruth.empty()
                    || (options.frames && options.giEntryFrame > options.frames)))
            {
                error = "--gi-entry-frame requires a GI setup and a scene frame within the run";
                valid = false;
            }
        }
        if (valid)
        {
            const std::u8string log = std::filesystem::u8path(path).replace_extension(".log").u8string();
            options.logPath.assign(reinterpret_cast<const char*>(log.data()), log.size());
            if (!options.batch.empty())
            {
                std::error_code code;
                valid           = std::filesystem::create_directory(std::filesystem::u8path(options.output), code) && !code;
                options.logPath = options.output + "/ZenApp.log";
                if (!valid)
                {
                    error = "Ground-truth output must be a new directory with an existing parent";
                }
            }
            valid = valid
                 && zen::platform::ConfigLoader::SetExplicitSource(setup.engineConfiguration, setup.configurationDirectory);
            if (valid)
            {
                result = RunApplication(setup, options);
            }
            else
            {
                error = error.empty() ? "Runtime configuration was initialized before its launch setup" : error;
            }
        }
        if (!valid)
        {
            std::cerr << "ZenApp: " << error << '\n';
        }
    }
    return static_cast<int>(result);
}

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv)
{
    return zen::platform::RunUTF8Main(argc, argv, &RuntimeMain);
}
#else
int main(int argc, char** argv)
{
    return RuntimeMain(argc, argv);
}
#endif
