#pragma once

#include <string>

namespace zen
{
class DynamicRHI;
class RHIDeviceDesc;

namespace runtime
{
// Load before creating the device. The RHI checks compatibility with the selected GPU.
void ReadPipelineCache(const std::string& path, RHIDeviceDesc& descriptor);

// Snapshot through the executor after rendering has stopped, while the device is still live.
void SavePipelineCache(const std::string& path, DynamicRHI& rhi);
} // namespace runtime
} // namespace zen
