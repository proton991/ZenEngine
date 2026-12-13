#include "Graphics/RenderCore/RenderConfig.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "ZenRender/Renderer/ShaderPrograms.h"
#include "Utils/Errors.h"

namespace zen::rc
{
namespace
{
void LogRHIMessage(const RHIMessage& message) noexcept
{
    const spdlog::level::level_enum level = message.severity == RHIMessageSeverity::eError   ? spdlog::level::err
                                          : message.severity == RHIMessageSeverity::eWarning ? spdlog::level::warn
                                                                                             : spdlog::level::info;
    spdlog::log(level, "{}", message.text);
}
} // namespace

UniquePtr<RenderDevice> CreateRenderDevice(uint32_t frames, RHIExecutionMode executionMode, AsyncComputeMode asyncComputeMode)
{
    SetRHIMessageCallback(LogRHIMessage);
    const RenderConfig& config  = RenderConfig::GetInstance();
    DynamicRHI*         backend = CreateRHI(config.rhiDevice);
    VERIFY_EXPR_MSG(backend != nullptr, "Failed to create the RHI");
    UniquePtr<RenderDevice> device =
        MakeUnique<RenderDevice>(MakeUnique<RHICommandListExecutor>(backend, executionMode, frames),
                                 asyncComputeMode == AsyncComputeMode::eAuto, SPV_SHADER_PATH);
    ConfigureShaderVariants(*device, config.hybridHitStream);
    const RHIQueueCapabilities& queues = device->GetQueueCapabilities();
    LOGI("Async compute: requested={}; supported={}; compute/graphics={}; compute/transfer={}; policy={}; scheduling={}",
         asyncComputeMode == AsyncComputeMode::eAuto ? "auto" : "off", queues.SupportsAsyncCompute() ? "yes" : "no",
         queues.AreQueuesShared(RHICommandContextType::eAsyncCompute, RHICommandContextType::eGraphics) ? "shared" : "separate",
         queues.AreQueuesShared(RHICommandContextType::eAsyncCompute, RHICommandContextType::eTransfer) ? "shared" : "separate",
         GetAsyncComputeStatusReason(device->GetAsyncComputeStatus()),
         device->GetAsyncComputeStatus() == AsyncComputeStatus::eAvailable ? "enabled for opted-in passes"
                                                                           : "graphics fallback");

    const bool asyncDependencies = queues.asyncSubmissionDependencies;

    const bool sharedTransfer    = queues.AreQueuesShared(RHICommandContextType::eTransfer, RHICommandContextType::eGraphics);

    LOGI("Upload/transfer support: async GPU dependencies={}; transfer queue={}; async transfer={}",
         asyncDependencies ? "yes" : "no", sharedTransfer ? "shared with graphics" : "separate",
         sharedTransfer      ? "unavailable (shared graphics queue)"
         : asyncDependencies ? "enabled (awaiting first use)"
                             : "disabled (CPU completion wait fallback)");
    return device;
}
} // namespace zen::rc
