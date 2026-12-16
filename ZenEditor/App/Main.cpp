#include "ZenFoundation/Memory/Memory.h"
#include "AssetTools/SceneTools.h"
#include "EditorApplication.h"
#include "AssetLib/SceneLoader.h"
#include "Platform/CommandLine.h"
#include <charconv>
#include <cstdio>
#include <string_view>

namespace
{
bool ParseOptions(int argc, char** argv, zen::editor::EditorOptions& options)
{
    bool valid = true;

    for (int index = 1; index < argc; ++index)
    {
        const std::string_view argument(argv[index]);

        if (argument.starts_with("--scene="))
        {
            options.scene = argument.substr(8);
        }
        else if (argument.starts_with("--environment="))
        {
            options.environment = argument.substr(14);
        }
        else if (argument.starts_with("--settings-dir="))
        {
            options.settingsDirectory = argument.substr(15);
        }
        else if (argument.starts_with("--capture="))
        {
            options.capture = argument.substr(10);
        }
        else if (argument.starts_with("--capture-scene="))
        {
            options.sceneCapture = argument.substr(16);
        }
        else if (argument.starts_with("--capture-graph="))
        {
            options.graphCapture = argument.substr(16);
        }
        else if (argument.starts_with("--graph-select="))
        {
            options.graphSelect = argument.substr(15);
        }
        else if (argument.starts_with("--debug="))
        {
            const std::string_view names[] = {"final",       "depth",       "albedo", "normal",           "shadow",
                                              "voxels",      "voxel-slice", "gi-raw", "gi-reconstructed", "gi-history",
                                              "gi-hit-miss", "gi-rejection"};

            bool found                     = false;

            for (uint32_t output = 0; output < 12; ++output)
            {
                if (argument.substr(8) == names[output])
                {
                    options.debugOutput    = static_cast<zen::rc::DebugOutput>(output);

                    options.debugSpecified = found = true;
                }
            }

            valid &= found;
        }
        else if (argument.starts_with("--frames="))
        {
            const std::string_view value        = argument.substr(9);

            const std::from_chars_result parsed = std::from_chars(value.data(), value.data() + value.size(), options.frames);

            valid = valid && parsed.ec == std::errc() && parsed.ptr == value.data() + value.size() && options.frames > 0;
        }
        else if (argument == "--rhi=inline" || argument == "--rhi=threaded")
        {
            options.threaded = argument == "--rhi=threaded";
        }
        else if (argument == "--scale=1" || argument == "--scale=1.5" || argument == "--scale=2")
        {
            options.scale = argument == "--scale=1" ? 1.0f : argument == "--scale=1.5" ? 1.5f : 2.0f;
        }
        else if (argument == "--mode=pbr" || argument == "--mode=gi" || argument == "--mode=voxels")
        {
            options.mode = argument == "--mode=pbr" ? zen::rc::RenderOption::ePBR
                         : argument == "--mode=gi"  ? zen::rc::RenderOption::eVoxelGI
                                                    : zen::rc::RenderOption::eVoxelize;
        }
        else if (argument == "--enable-validation" || argument == "--disable-validation")
        {
            const bool enabled = argument == "--enable-validation";

            valid              = valid && (!options.validation.has_value() || options.validation.value() == enabled);
            if (valid)
            {
                options.validation = enabled;
            }
        }
        else if (argument == "--windowed")
        {
            options.windowed = true;
        }
        else if (argument == "--hidden")
        {
            options.hidden = true;
        }
        else if (argument.starts_with("--pipeline-workers="))
        {
            const std::string_view       value = argument.substr(19);
            const std::from_chars_result parsed =
                std::from_chars(value.data(), value.data() + value.size(), options.pipelineWorkers);
            valid = valid && parsed.ec == std::errc() && parsed.ptr == value.data() + value.size()
                 && options.pipelineWorkers >= 1 && options.pipelineWorkers <= 16;
        }
        else if (argument == "--pipeline-learn")
        {
            options.learnPipelines = true;
        }
        else if (argument == "--pipeline-original-order")
        {
            options.originalOrder = true;
        }
        else if (argument == "--pipeline-full")
        {
            options.fullPipelines = true;
        }
        else if (argument == "--pipeline-serial")
        {
            options.serialPipelines = true;
        }
        else if (argument == "--interaction-test")
        {
            options.interactionTest = true;
        }
        else if (argument == "--smoke-test")
        {
            options.smokeTest = true;
        }
        else
        {
            valid = false;
        }
    }

    if (options.fullPipelines && !options.mode)
    {
        options.mode = zen::rc::RenderOption::eVoxelGI;
    }
#if !defined(ZENRENDER_ENABLE_ASYNC_PIPELINES)
    valid = valid && !options.fullPipelines;
#endif
    if ((options.fullPipelines || options.interactionTest) && !options.smokeTest && options.frames == 0)
    {
        options.frames = 3;
    }
    if (options.smokeTest && options.frames == 0)
    {
        options.frames = 40;
    }

    valid =
        valid
        && ((options.capture.empty() && options.sceneCapture.empty() && options.graphCapture.empty()) || options.frames != 0)
        && (!options.fullPipelines || options.mode.value_or(zen::rc::RenderOption::eVoxelGI) == zen::rc::RenderOption::eVoxelGI)
        && (!options.interactionTest || (!options.hidden && options.frames >= 3))
        && (options.environment.empty() || !options.scene.empty());

    return valid;
}
} // namespace

int EditorMain(int argc, char** argv)
{
    zen::DefaultAllocator::EnableExitMemoryReport();
    zen::editor::EditorOptions options;

    int result = 1;

    if (ParseOptions(argc, argv, options))
    {
        zen::editor::EditorApplication application(std::move(options));

        result = application.Run();
    }
    else
    {
        std::fprintf(
            stderr,
            "Usage: zen_editor [--scene=path] [--rhi=inline|threaded] [--frames=N] "
            "[--environment=path.hdr|path.ktx|path.dds] [--mode=pbr|gi|voxels] "
            "[--enable-validation|--disable-validation] "
            "[--debug=final|depth|albedo|normal|shadow|voxels|voxel-slice|gi-raw|gi-reconstructed|gi-history|gi-hit-miss|gi-rejection] "
            "[--scale=1|1.5|2] [--settings-dir=path] [--capture=path.ppm] [--capture-scene=path.ppm] "
            "[--capture-graph=path.ppm] [--graph-select=pass] [--pipeline-full] [--pipeline-workers=1..16] [--pipeline-original-order] [--pipeline-learn] [--pipeline-serial] [--interaction-test] [--smoke-test] [--hidden] [--windowed]\n");
        std::fprintf(stderr, "Supported scene extensions: %s\n", zen::asset::GetSourceSceneFileFilterExtensions().c_str());
    }

    return result;
}

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv)
{
    return zen::platform::RunUTF8Main(argc, argv, &EditorMain);
}
#else
int main(int argc, char** argv)
{
    return EditorMain(argc, argv);
}
#endif
