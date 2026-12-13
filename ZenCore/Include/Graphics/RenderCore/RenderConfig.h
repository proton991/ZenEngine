#pragma once
#include "ZenRender/Scene/SceneDefs.h"
#include "ZenRender/RDG/RDGAsyncCompute.h"
#include "ZenRender/Scene/Math.h"
#include "ZenRHI/RHICommon.h"
#include "ZenRHI/RHIThread.h"
#include "ZenRHI/RHICommandList.h"
#include "ZenRHI/RHIDeviceDesc.h"
#include "ZenRender/Features/Shared/VoxelGI.h"
#include "Platform/ConfigLoader.h"
#include "ZenFoundation/Utils/UniquePtr.h"
#include <cstdlib>
#include <string_view>
#include <string>

namespace zen::rc
{
inline AsyncComputeStatus ResolveAsyncComputeStatus(AsyncComputeMode mode, const RHIQueueCapabilities& capabilities)
{
    return ResolveAsyncComputeStatus(mode != AsyncComputeMode::eDisabled, capabilities);
}

inline const char* GetAsyncComputeStatusReason(AsyncComputeStatus status)
{
    const char* reason = "unknown async compute status";
    switch (status)
    {
        case AsyncComputeStatus::eAvailable: reason = "available"; break;
        case AsyncComputeStatus::eDisabled: reason = "disabled by configuration"; break;
        case AsyncComputeStatus::eComputeUnavailable: reason = "compute queue unavailable"; break;
        case AsyncComputeStatus::eSharedGraphicsQueue: reason = "compute shares graphics queue"; break;
        case AsyncComputeStatus::eDependenciesUnavailable: reason = "timeline dependencies unavailable"; break;
    }
    return reason;
}

inline bool ParseAsyncComputeOverride(std::string_view argument, AsyncComputeMode& mode)
{
    const bool valid = argument == "--async-compute=0" || argument == "--async-compute=1";
    if (valid)
    {
        mode = argument.back() == '1' ? AsyncComputeMode::eAuto : AsyncComputeMode::eDisabled;
    }
    return valid;
}

struct RenderConfig
{
    static RenderConfig& GetInstance()
    {
        static RenderConfig instance;
        return instance;
    }

    RHIExecutionMode rhiExecutionMode{RHIExecutionMode::eThreaded};

    AsyncComputeMode asyncComputeMode{platform::ConfigLoader::GetInstance().GetAsyncComputeMode()};

    // Optional until the compact stream's memory/quality/performance gates are measured.
    bool hybridHitStream{false};

    // The engine creates the RHI device from this description; later changes do not reach a live device.
    RHIDeviceDesc rhiDevice{DefaultRHIDeviceDesc()};

    // ZEN_VULKAN_DEVICE picks the adapter by name for cross-vendor runs on multi-GPU machines.
    static RHIDeviceDesc DefaultRHIDeviceDesc()
    {
        RHIDeviceDesc desc;
        if (const char* device = std::getenv("ZEN_VULKAN_DEVICE"))
        {
            desc.SetPreferredDevice(device);
        }
        return desc;
    }
};

class RenderDevice;
UniquePtr<RenderDevice> CreateRenderDevice(uint32_t         frames,
                                           RHIExecutionMode executionMode,
                                           AsyncComputeMode asyncComputeMode = RenderConfig::GetInstance().asyncComputeMode);
} // namespace zen::rc
