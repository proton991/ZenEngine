#pragma once

#include <cstdint>
#include <ostream>

namespace zen
{
struct RHIGPUMemoryStats;
struct RHIThreadMetrics;

namespace rc
{
class RenderDevice;
class RenderScene;
class VoxelGIRenderer;
} // namespace rc

namespace runtime
{
void WriteMemoryFrame(std::ostream&            output,
                      uint64_t                 frame,
                      uint64_t                 graphExecution,
                      rc::RenderDevice&        device,
                      const RHIGPUMemoryStats& memory,
                      const RHIThreadMetrics&  threadMetrics);
void WriteGeometryStreamingJson(std::ostream& output, const rc::RenderScene* scene);
void WriteTextureStreamingJson(std::ostream& output, const rc::RenderDevice& device, const rc::RenderScene* scene);
void WriteProfileMemorySummaryJson(std::ostream& output, const rc::RenderScene* scene, const rc::VoxelGIRenderer* gi);
} // namespace runtime
} // namespace zen
