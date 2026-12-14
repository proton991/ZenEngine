#include "Runtime/PipelineCacheFile.h"
#include "Runtime/RuntimeLaunchSettings.h"
#include "ZenRHI/DynamicRHI.h"
#include "Utils/Errors.h"
#include <fstream>

namespace zen::runtime
{
namespace
{
constexpr size_t kPipelineCacheLimit = 64 * 1024 * 1024;
}

void ReadPipelineCache(const std::string& path, RHIDeviceDesc& descriptor)
{
    std::ifstream        input(std::filesystem::u8path(path), std::ios::ate | std::ios::binary);
    const std::streamoff size = input ? static_cast<std::streamoff>(input.tellg()) : 0;
    std::vector<uint8_t> bytes;
    if (size > 0 && size <= kPipelineCacheLimit)
    {
        bytes.resize(static_cast<size_t>(size));
        if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
        {
            bytes.clear();
        }
    }
    descriptor.SetPipelineCacheSeed(std::move(bytes));
}

void SavePipelineCache(const std::string& path, DynamicRHI& rhi)
{
    std::vector<uint8_t> bytes;
    const RHIError       error = rhi.SnapshotPipelineCache(kPipelineCacheLimit, bytes);
    if (error.IsFailure())
    {
        LOGW("Pipeline cache snapshot failed: {} ({})", error.operation, error.nativeCode);
    }
    else if (WriteRuntimeFileAtomically(std::filesystem::u8path(path),
                                        {reinterpret_cast<const char*>(bytes.data()), bytes.size()}))
    {
        LOGI("Saved pipeline cache ({} bytes)", bytes.size());
    }
    else
    {
        LOGW("Could not publish pipeline cache {}", path);
    }
}
} // namespace zen::runtime
