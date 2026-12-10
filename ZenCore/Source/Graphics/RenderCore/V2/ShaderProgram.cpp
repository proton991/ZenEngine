#include "Math/Math.h"
#include "ZenRHI/RHIShaderUtil.h"
#include "Graphics/RenderCore/V2/ShaderProgram.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderConfig.h"
#include "Graphics/RenderCore/V2/Renderer/SceneCulling.h"
#include "Graphics/RenderCore/V2/Renderer/ForwardDepthSort.h"
#include "Graphics/RenderCore/V2/Renderer/ForwardGPUDraws.h"
#include "ZenOpacityMicromapShaders.h"
#include "ZenFoundation/Memory/Memory.h"
#include "Platform/FileSystem.h"
#include "Utils/Errors.h"
#include "ZenFoundation/Utils/ThreadPool.h"
#include <algorithm>

namespace zen::rc
{
NameID MaterialUVShaderName(NameID name, uint32_t uvSetCount)
{
    std::string specialized(name.CStr());
    if (uvSetCount == 2u)
    {
        specialized.insert(specialized.size() - 2u, "UV2");
    }
    return NameID(specialized);
}

namespace
{
// Only the registration thread participates in its batch. Standalone shader construction
// and explicit reinitialization stay synchronous.
struct ShaderReflectionBatch
{
    ThreadPool<void, uint32_t>                        workers{std::min(16u, std::max(1u, std::thread::hardware_concurrency()))};
    HashMap<NameID, std::future<RHIShaderCreateInfo>> pending;
};
thread_local ShaderReflectionBatch* activeReflectionBatch = nullptr;

RHIShaderCreateInfo ReflectModules(RHIShaderCreateInfo info, uint32_t maxSets)
{
    if (info.spirv)
    {
        RHIShaderGroupInfo reflection;
        if (RHIShaderUtil::ReflectShaderGroupInfo(info.spirv, maxSets, reflection))
        {
            info.reflection = std::move(reflection);
        }
        else
        {
            info.spirv.Reset();
        }
    }
    return info;
}

bool HasOpacityMicromapVariant(const std::string& path)
{
    bool found = false;
    for (const char* candidate : kOpacityMicromapShaderFiles)
    {
        if (path == candidate)
        {
            found = true;
            break;
        }
    }
    return found;
}

// The generated list is the build's source of truth, including no-guide variants.
bool HasHitStreamVariant(const std::string& path)
{
    bool found = false;
    for (const char* candidate : kHitStreamShaderFiles)
    {
        found = found || path == candidate;
    }
    return found;
}

void StoreMaterialUVPrograms(ShaderProgramManager&                                  manager,
                             RenderDevice*                                          device,
                             NameID                                                 name,
                             const char*                                            vertex,
                             const char*                                            fragment,
                             const HashMap<uint32_t, RHIShaderSpecializationValue>& constants = {})
{
    manager.StoreProgram(ZEN_NEW() HybridGraphicsSP(device, name, vertex, fragment, constants));
    HashMap<uint32_t, RHIShaderSpecializationValue> compactConstants(constants);
    compactConstants.emplace(7u, uint32_t(2));
    manager.StoreProgram(ZEN_NEW()
                             HybridGraphicsSP(device, MaterialUVShaderName(name, 2u), vertex, fragment, compactConstants));
}

void StoreForwardMaterialPrograms(ShaderProgramManager&                                  manager,
                                  RenderDevice*                                          device,
                                  const char*                                            name,
                                  const char*                                            fragment,
                                  const HashMap<uint32_t, RHIShaderSpecializationValue>& extraConstants = {})
{
    StoreMaterialUVPrograms(manager, device, name, "SceneRenderer/offscreen.vert.spv", fragment, extraConstants);
    std::string basicName(name);
    basicName.insert(basicName.size() - 2u, "Basic");
    HashMap<uint32_t, RHIShaderSpecializationValue> constants(extraConstants);
    constants.emplace(0u, true);
    StoreMaterialUVPrograms(manager, device, NameID(basicName), "SceneRenderer/offscreen.vert.spv", fragment, constants);
    if (SupportsForwardGPUDraws(device->GetGPUInfo(), 1))
    {
        basicName.insert(basicName.size() - 2u, "GPU");
        std::string gpuFragment(fragment);
        gpuFragment.insert(gpuFragment.size() - 4u, ".gpu");
        StoreMaterialUVPrograms(manager, device, NameID(basicName), "SceneRenderer/offscreen_forward_gpu.vert.spv",
                                gpuFragment.c_str(), constants);
    }
}

void StoreForwardRayShadowPrograms(ShaderProgramManager& manager, RenderDevice* device, const char* name, const char* fragment)
{
    const HashMap<uint32_t, RHIShaderSpecializationValue> binaryBlockers{{8u, false}, {9u, false}};
    const HashMap<uint32_t, RHIShaderSpecializationValue> thinBlockers{{9u, false}};
    StoreForwardMaterialPrograms(manager, device, name, fragment);
    std::string binaryName(name);
    binaryName.insert(binaryName.size() - 2u, "Binary");
    StoreForwardMaterialPrograms(manager, device, binaryName.c_str(), fragment, binaryBlockers);
    std::string thinName(name);
    thinName.insert(thinName.size() - 2u, "Thin");
    StoreForwardMaterialPrograms(manager, device, thinName.c_str(), fragment, thinBlockers);
}

// Both names use one SPIR-V module. The capture specialization reserves the
// larger exact accumulator only when that pipeline is selected.
void StoreGuideTracePrograms(ShaderProgramManager& manager,
                             RenderDevice*         device,
                             std::string           name,
                             const std::string&    path,
                             bool                  guide = true)
{
    manager.StoreProgram(ZEN_NEW() ComputeFileSP(device, NameID(name), path));
    if (guide)
    {
        name.insert(name.size() - 2u, "Exact");
        const HashMap<uint32_t, RHIShaderSpecializationValue> constants{{0u, true}};
        manager.StoreProgram(ZEN_NEW() ComputeFileSP(device, NameID(name), path, constants));
    }
}

void StoreRayGuidePrograms(ShaderProgramManager&                       manager,
                           RenderDevice*                               device,
                           std::string                                 name,
                           const HeapVector<ShaderProgram::StageFile>& modules,
                           bool                                        guide)
{
    manager.StoreProgram(ZEN_NEW() RayTracingFileSP(device, NameID(name), modules));
    if (guide)
    {
        name.insert(name.size() - 2u, "Exact");
        const HashMap<uint32_t, RHIShaderSpecializationValue> constants{{0u, true}};
        manager.StoreProgram(ZEN_NEW() RayTracingFileSP(device, NameID(name), modules, true, constants));
    }
}

class LightBallSP final : public ShaderProgram
{
public:
    explicit LightBallSP(RenderDevice* device) : ShaderProgram(device, "LightBallSP")
    {
        AddShaderStage(RHIShaderStage::eVertex, "SceneRenderer/light_ball.vert.spv");

        AddShaderStage(RHIShaderStage::eFragment, "SceneRenderer/light_ball.frag.spv");

        InitBuiltIn();
    }
};

class DebugViewSP final : public ShaderProgram
{
public:
    DebugViewSP(RenderDevice* device, NameID name, const char* fragment) : ShaderProgram(device, name)
    {
        AddShaderStage(RHIShaderStage::eVertex, "SceneRenderer/deferred.vert.spv");

        AddShaderStage(RHIShaderStage::eFragment, fragment);

        InitBuiltIn();
    }
};

} // namespace

ShaderProgram::ShaderProgram(RenderDevice* pRenderDevice, NameID name) : m_pRenderDevice(pRenderDevice), m_name(name) {}

ShaderProgram::~ShaderProgram()
{
    if (m_pShader != nullptr)
    {
        if (m_pRenderDevice != nullptr)
        {
            m_pRenderDevice->DeferReleaseResource(m_pShader);
        }
        else
        {
            m_pShader->ReleaseReference();
        }
    }
}

void ShaderProgram::UpdateUniformBuffer(NameID name, const uint8_t* pData, uint32_t offset)
{
    if (m_uniformBufferMap.contains(name))
    {
        m_pRenderDevice->UpdateBuffer(m_uniformBufferMap[name], m_namedSRDLut[name]->blockSize, pData, offset);
    }
}

bool ShaderProgram::Init()
{
    return Init({});
}

void ShaderProgram::InitBuiltIn(const HashMap<uint32_t, RHIShaderSpecializationValue>& constants)
{
    if (activeReflectionBatch && GDynamicRHI)
    {
        activeReflectionBatch->pending[m_name] = activeReflectionBatch->workers.Push(
            &ReflectModules, ReadShaderModules(constants), GDynamicRHI->QueryGPUInfo().maxBoundDescriptorSets);
    }
    else
    {
        Init(constants);
    }
}

bool ShaderProgram::Init(const HashMap<uint32_t, RHIShaderSpecializationValue>& specializationConstants)
{
    return CreateFromModules(ReadShaderModules(specializationConstants));
}

RHIShaderCreateInfo ShaderProgram::ReadShaderModules(
    const HashMap<uint32_t, RHIShaderSpecializationValue>& specializationConstants) const
{
    RHIShaderCreateInfo info{};
    if (GDynamicRHI == nullptr)
    {
        LOGE("Shader '{}' initialization failed: missing RHI", m_name.CStr());
    }
    else
    {
        std::ranges::copy(m_stageSources, info.spirvFileName);
        if (RenderConfig::GetInstance().hybridHitStream)
        {
            for (std::string& source : info.spirvFileName)
            {
                if (HasHitStreamVariant(source))
                {
                    source.insert(source.size() - 4u, ".stream");
                }
            }
        }
        if (GDynamicRHI->QueryGPUInfo().rayQuery.opacityMicromap)
        {
            for (std::string& source : info.spirvFileName)
            {
                if (HasOpacityMicromapVariant(source))
                {
                    source.insert(source.size() - 4u, ".omm");
                }
            }
        }

        info.stageFlags = m_stageFlags;

        if (GDynamicRHI->GetDeviceDesc().PipelineStatistics())
        {
            for (const std::string& source : info.spirvFileName)
            {
                if (!source.empty())
                {
                    LOGI("Shader module: shader='{}' source='{}'", m_name.CStr(), source);
                }
            }
        }

        info.name = m_name;

        info.specializationConstants.assign(specializationConstants.begin(), specializationConstants.end());

        bool loaded = true;
        if (!m_rayTracingSources.empty())
        {
            info.spirv = MakeRefCountPtr<RHIShaderGroupSPIRV>();
            for (const StageFile& source : m_rayTracingSources)
            {
                std::string path = source.path;
                if (m_allowInvocationReorder
                    && std::find(std::begin(kInvocationReorderShaderFiles), std::end(kInvocationReorderShaderFiles), path)
                           != std::end(kInvocationReorderShaderFiles))
                {
                    const RHIShaderInvocationReorder reorder = GDynamicRHI->QueryGPUInfo().rayTracing.invocationReorder;
                    if (reorder != RHIShaderInvocationReorder::eNone)
                    {
                        path.insert(path.size() - 4u, reorder == RHIShaderInvocationReorder::eEXT ? ".ser_ext" : ".ser_nv");
                    }
                }
                if (RenderConfig::GetInstance().hybridHitStream && HasHitStreamVariant(path))
                {
                    path.insert(path.size() - 4u, ".stream");
                }
                platform::FileLoadError error = platform::FileLoadError::eNone;
                std::vector<uint8_t>    code  = platform::FileSystem::LoadSpvFile<uint8_t, std::vector<uint8_t>>(path, &error);
                loaded                        = error == platform::FileLoadError::eNone;
                if (!loaded)
                {
                    LOGE("Shader '{}' cannot load ray-tracing module '{}'", m_name.CStr(), path);
                    break;
                }
                info.spirv->AppendOwnedStageSPIRV(source.stage, std::move(code));
                if (GDynamicRHI->GetDeviceDesc().PipelineStatistics())
                {
                    LOGI("Shader module: shader='{}' source='{}'", m_name.CStr(), path);
                }
            }
        }

        else
        {
            info.spirv = MakeRefCountPtr<RHIShaderGroupSPIRV>();
            for (uint32_t i = 0; loaded && i < ToUnderlying(RHIShaderStage::eMax); ++i)
            {
                const RHIShaderStage stage = static_cast<RHIShaderStage>(i);
                if (info.stageFlags.HasFlag(RHIShaderStageToFlagBits(stage)))
                {
                    platform::FileLoadError error{};
                    std::vector<uint8_t>    code =
                        platform::FileSystem::LoadSpvFile<uint8_t, std::vector<uint8_t>>(info.spirvFileName[i], &error);
                    loaded = error == platform::FileLoadError::eNone;
                    if (loaded)
                    {
                        info.spirv->AppendOwnedStageSPIRV(stage, std::move(code));
                    }
                    else
                    {
                        LOGE("Shader '{}' cannot load '{}'", m_name.CStr(), info.spirvFileName[i]);
                    }
                }
            }
        }

        if (!loaded)
        {
            info.spirv.Reset();
        }
    }
    return info;
}

bool ShaderProgram::CreateFromModules(const RHIShaderCreateInfo& info)
{
    RHIShader* shader = info.spirv ? GDynamicRHI->CreateShader(info) : nullptr;
    if (shader == nullptr)
    {
        LOGE("Shader '{}' initialization failed", m_name.CStr());
    }
    else
    {
        RHIShader* previous = m_pShader;
        m_pShader           = shader;
        ResolveShaderResources();
        if (previous != nullptr)
        {
            if (m_pRenderDevice != nullptr)
            {
                m_pRenderDevice->DeferReleaseResource(previous);
            }
            else
            {
                previous->ReleaseReference();
            }
        }
    }
    return shader != nullptr;
}

void ShaderProgram::ResolveShaderResources()
{
    m_namedSRDLut.clear();

    m_storageBuffers.clear();

    m_sampledTextures.clear();

    m_storageImages.clear();

    if (m_pShader != nullptr)
    {
        m_storageBuffers.reserve(m_pShader->GetSRDCountByType(RHIShaderResourceType::eStorageBuffer));

        m_sampledTextures.reserve(m_pShader->GetSRDCountByType(RHIShaderResourceType::eSamplerWithTexture));

        m_storageImages.reserve(m_pShader->GetSRDCountByType(RHIShaderResourceType::eImage));

        const RHIShaderResourceDescriptorTable* SRDTable = m_pShader->GetSRDTable();

        for (std::vector<RHIShaderResourceDescriptor> const& setSRD : *SRDTable)
        {
            for (RHIShaderResourceDescriptor const& srd : setSRD)
            {
                m_namedSRDLut[srd.name] = &srd;

                if (srd.type == RHIShaderResourceType::eStorageBuffer)
                {
                    m_storageBuffers.emplace_back(srd);
                }
                else if (srd.type == RHIShaderResourceType::eImage)
                {
                    m_storageImages.emplace_back(srd);
                }
                else if (srd.type == RHIShaderResourceType::eTexture || srd.type == RHIShaderResourceType::eSamplerWithTexture)
                {
                    m_sampledTextures.emplace_back(srd);
                }
            }
        }
    }
}

ShaderProgram* ShaderProgramManager::CreateShaderProgram(RenderDevice* pRenderDevice, NameID name)
{
    ShaderProgram* pShaderProgram = ZEN_NEW() ShaderProgram(pRenderDevice, name);

    StoreProgram(pShaderProgram);

    return pShaderProgram;
}

void ShaderProgramManager::StoreProgram(ShaderProgram* program)
{
    const std::pair<HashMap<NameID, ShaderProgram*>::iterator, bool> itResult =
        m_programCache.try_emplace(program->GetName(), program);

    HashMap<NameID, ShaderProgram*>::iterator it = itResult.first;

    bool inserted                                = itResult.second;

    if (!inserted && it->second != program)
    {
        ShaderProgram* previous = it->second;

        it->second              = program;

        ZEN_DELETE(previous);
    }
}

void ShaderProgramManager::StoreWarmedComputeProgram(ShaderProgram* program)
{
    const NameID name = program->GetName();

    StoreProgram(program);

    if (std::find(m_initializationWarmups.begin(), m_initializationWarmups.end(), name) == m_initializationWarmups.end())
    {
        m_initializationWarmups.push_back(name);
    }
}

void ShaderProgramManager::Destroy()
{
    for (std::pair<const NameID, ShaderProgram*>& kv : m_programCache)
    {
        ZEN_DELETE(kv.second);
    }

    m_programCache.clear();

    m_initializationWarmups.clear();
}

void ShaderProgramManager::BuildShaderPrograms(RenderDevice* pRenderDevice)
{
    ShaderReflectionBatch batch;
    activeReflectionBatch = &batch;
    RegisterBuiltInPrograms(pRenderDevice);
    activeReflectionBatch = nullptr;

    for (std::pair<const NameID, std::future<RHIShaderCreateInfo>>& job : batch.pending)
    {
        m_programCache.at(job.first)->CreateFromModules(job.second.get());
    }
}

void ShaderProgramManager::RegisterBuiltInPrograms(RenderDevice* pRenderDevice)
{
    const char* debugNames[] = {"RenderDebug2DSP", "RenderDebugArraySP", "RenderDebugVolumeSP", "RenderDebugNormalSP"};

    const char* debugFiles[] = {"SceneRenderer/debug_2d.frag.spv", "SceneRenderer/debug_array.frag.spv",
                                "SceneRenderer/debug_volume.frag.spv", "SceneRenderer/debug_normal.frag.spv"};

    for (uint32_t index = 0; index < 4; ++index)
    {
        StoreProgram(ZEN_NEW() DebugViewSP(pRenderDevice, debugNames[index], debugFiles[index]));
    }
    StoreProgram(ZEN_NEW() DebugViewSP(pRenderDevice, "HybridDebugSP", "SceneRenderer/debug_hybrid.frag.spv"));

    const glm::uvec3 volumeGroupSize = ResolveVoxelVolumeWorkgroupSize(pRenderDevice->GetGPUInfo());

    const HashMap<uint32_t, RHIShaderSpecializationValue> volumeConstants{
        {ZEN_VOXEL_VOLUME_GROUP_X_ID, static_cast<int>(volumeGroupSize.x)},
        {ZEN_VOXEL_VOLUME_GROUP_Y_ID, static_cast<int>(volumeGroupSize.y)},
        {ZEN_VOXEL_VOLUME_GROUP_Z_ID, static_cast<int>(volumeGroupSize.z)}};

    LOGI("Voxel volume workgroup: {}x{}x{} (device invocation limit {})", volumeGroupSize.x, volumeGroupSize.y,
         volumeGroupSize.z, pRenderDevice->GetGPUInfo().maxComputeWorkGroupInvocations);

    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "CaptureLuminanceSP", "SceneRenderer/capture_luminance.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "CaptureFrameSP", "SceneRenderer/capture_frame.comp.spv"));
    if (SupportsForwardDepthSort(pRenderDevice->GetGPUInfo(), 1))
    {
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ForwardHiZSP", "SceneRenderer/transparency_hiz.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ForwardCullSP", "SceneRenderer/transparency_cull.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ForwardPrefixSP", "SceneRenderer/transparency_prefix.comp.spv"));
        StoreProgram(ZEN_NEW()
                         ComputeFileSP(pRenderDevice, "ForwardDepthKeysSP", "SceneRenderer/transparency_depth_keys.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ForwardEmitSP", "SceneRenderer/transparency_emit.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ForwardSortHistogramSP",
                                             "SceneRenderer/transparency_radix_histogram.comp.spv"));
        StoreProgram(ZEN_NEW()
                         ComputeFileSP(pRenderDevice, "ForwardSortScanSP", "SceneRenderer/transparency_scan_groups.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ForwardSortScatterSP",
                                             "SceneRenderer/transparency_radix_scatter.comp.spv"));
    }

    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "CaptureVoxelBufferSP", "VoxelGI/capture_buffer.comp.spv"));

    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "VoxelVisibilityCheckSP", "VoxelGI/Calibration/visibility_check.comp.spv"));

    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "DistanceFieldCheckSP", "VoxelGI/Calibration/distance_field_check.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "DistanceFieldCompositeCheckSP",
                                         "VoxelGI/Calibration/distance_field_composite_check.comp.spv"));

    const char* fieldPrograms[][2] = {
        {"DistanceFieldSnapshotSP", "distance_field_snapshot"},
        {"DistanceFieldSnapshotVerticesSP", "distance_field_snapshot_vertices"},
        {"DistanceFieldClearSP", "distance_field_clear"},
        {"DistanceFieldRetainSP", "distance_field_retain"},
        {"DistanceFieldRecycleSP", "distance_field_recycle"},
        {"DistanceFieldBatchClearSP", "distance_field_batch_clear"},
        {"DistanceFieldJobsSP", "distance_field_jobs"},
        {"DistanceFieldCoverageSP", "distance_field_coverage"},
        {"DistanceFieldPrepareJobsSP", "distance_field_prepare_jobs"},
        {"DistanceFieldPrepareSP", "distance_field_prepare"},
        {"DistanceFieldAdvanceSP", "distance_field_advance"},
        {"DistanceFieldCountSP", "distance_field_count"},
        {"DistanceFieldScanSP", "distance_field_scan"},
        {"DistanceFieldScanSumsSP", "distance_field_scan_sums"},
        {"DistanceFieldAllocateSP", "distance_field_allocate"},
        {"DistanceFieldCompactSP", "distance_field_compact"},
        {"DistanceFieldEmitSP", "distance_field_emit"},
        {"DistanceFieldHierarchySP", "distance_field_hierarchy"},
    };
    for (const char* const(&program)[2] : fieldPrograms)
    {
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, program[0], std::string("VoxelGI/") + program[1] + ".comp.spv"));
    }

    StoreMaterialUVPrograms(*this, pRenderDevice, "HybridReceiverSP", "SceneRenderer/receiver.vert.spv",
                            "SceneRenderer/receiver.frag.spv");
    StoreMaterialUVPrograms(*this, pRenderDevice, "HybridReceiverMaskedSP", "SceneRenderer/receiver.vert.spv",
                            "SceneRenderer/receiver_masked.frag.spv");
    if (SupportsHybridGBufferCulling(pRenderDevice->GetGPUInfo()))
    {
        StoreMaterialUVPrograms(*this, pRenderDevice, "HybridReceiverIndirectSP", "SceneRenderer/receiver_indirect.vert.spv",
                                "SceneRenderer/receiver_indirect.frag.spv");
        StoreMaterialUVPrograms(*this, pRenderDevice, "HybridReceiverMaskedIndirectSP",
                                "SceneRenderer/receiver_indirect.vert.spv", "SceneRenderer/receiver_masked_indirect.frag.spv");
    }
    StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredHybridGISP", "SceneRenderer/deferred.vert.spv",
                                            "SceneRenderer/hybrid_gi.frag.spv"));
    // Also exports each receiver's exact shadow-map results for resting decals.
    StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredHybridGIVisibilitySP", "SceneRenderer/deferred.vert.spv",
                                            "SceneRenderer/hybrid_gi_visibility.frag.spv"));
    StoreForwardMaterialPrograms(*this, pRenderDevice, "ForwardHybridGISP", "SceneRenderer/forward_material_hybrid.frag.spv");
    StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "ForwardBackgroundDepthSP", "SceneRenderer/deferred.vert.spv",
                                            "SceneRenderer/forward_background_depth.frag.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "CaptureHybridEnvironmentSP", "VoxelGI/capture_environment.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "HybridDownsampleSP", "VoxelGI/hybrid_downsample.comp.spv"));
    // Footprint receivers: the reduced texel's shading normal and roughness describe its whole pixel block.
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "HybridDownsampleFootprintSP", "VoxelGI/hybrid_downsample.comp.spv",
                                         HashMap<uint32_t, RHIShaderSpecializationValue>{{1u, true}}));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "HybridReconstructSP", "VoxelGI/hybrid_reconstruct.comp.spv"));
    // Pixel gather's traced reflection sky: the preblur adds it to the hit radiance, and the output keeps the
    // signed difference from the material's environment term. Both need sky light.
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "GIDenoisePreblurSpecularSkySP", "VoxelGI/gi_denoise_preblur.comp.spv",
                                         HashMap<uint32_t, RHIShaderSpecializationValue>{{1u, true}, {2u, true}}));
    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "HybridSpecularDifferenceSP", "VoxelGI/hybrid_specular_difference.comp.spv"));
    for (bool skyLight : {true, false})
    {
        const char*                                           suffix = skyLight ? "" : "NoSky";
        const HashMap<uint32_t, RHIShaderSpecializationValue> constants{{1u, skyLight}};
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GIDenoisePreblur{}SP", suffix)),
                                             "VoxelGI/gi_denoise_preblur.comp.spv", constants));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GIDenoiseStabilize{}SP", suffix)),
                                             "VoxelGI/gi_denoise_stabilize.comp.spv", constants));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GIDenoiseTemporal{}SP", suffix)),
                                             "VoxelGI/gi_denoise_temporal.comp.spv", constants));
        for (uint32_t bits : {32u, 64u})
        {
            if (bits == 32u || pRenderDevice->GetGPUInfo().supportBufferInt64Atomics)
            {
                for (bool validation : {false, true})
                {
                    for (bool antiLag : {false, true})
                    {
                        for (bool bicubic : {false, true})
                        {
                            StoreProgram(ZEN_NEW() ComputeFileSP(
                                pRenderDevice,
                                NameID(fmt::format("GIDenoiseTemporal{}{}{}YoungSeed{}{}SP", validation ? "Validation" : "",
                                                   antiLag ? "AntiLag" : "", bicubic ? "Bicubic" : "", bits, suffix)),
                                fmt::format("VoxelGI/gi_denoise_temporal{}{}{}.comp.seed{}.spv",
                                            validation ? "_validation" : "", antiLag ? "_antilag" : "",
                                            bicubic ? "_bicubic" : "", bits),
                                constants));
                        }
                    }
                }
                StoreProgram(ZEN_NEW() ComputeFileSP(
                    pRenderDevice, NameID(fmt::format("GIDenoiseTemporalAntiLagBicubicSeed{}{}SP", bits, suffix)),
                    fmt::format("VoxelGI/gi_denoise_temporal_antilag_bicubic_seed{}.comp.spv", bits), constants));
            }
        }
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GIDenoiseAntiFirefly{}SP", suffix)),
                                             "VoxelGI/gi_denoise_anti_firefly.comp.spv", constants));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GIDenoiseHistoryFix{}SP", suffix)),
                                             "VoxelGI/gi_denoise_history_fix.comp.spv", constants));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GIDenoiseTemporalValidation{}SP", suffix)),
                                             "VoxelGI/gi_denoise_temporal_validation.comp.spv", constants));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GIDenoiseHistoryFixValidation{}SP", suffix)),
                                             "VoxelGI/gi_denoise_history_fix_validation.comp.spv", constants));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GIDenoiseTemporalBicubic{}SP", suffix)),
                                             "VoxelGI/gi_denoise_temporal_bicubic.comp.spv", constants));
        StoreProgram(ZEN_NEW()
                         ComputeFileSP(pRenderDevice, NameID(fmt::format("GIDenoiseTemporalValidationBicubic{}SP", suffix)),
                                       "VoxelGI/gi_denoise_temporal_validation_bicubic.comp.spv", constants));
        for (bool validation : {false, true})
        {
            const char* diagnostic   = validation ? "Validation" : "";
            const char* temporalFile = validation ? "VoxelGI/gi_denoise_temporal_validation_antilag.comp.spv"
                                                  : "VoxelGI/gi_denoise_temporal_antilag.comp.spv";
            const char* repairFile   = validation ? "VoxelGI/gi_denoise_history_fix_validation_antilag.comp.spv"
                                                  : "VoxelGI/gi_denoise_history_fix_antilag.comp.spv";
            StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice,
                                                 NameID(fmt::format("GIDenoiseTemporal{}AntiLag{}SP", diagnostic, suffix)),
                                                 temporalFile, constants));
            StoreProgram(ZEN_NEW() ComputeFileSP(
                pRenderDevice, NameID(fmt::format("GIDenoiseTemporal{}AntiLagBicubic{}SP", diagnostic, suffix)),
                validation ? "VoxelGI/gi_denoise_temporal_validation_antilag_bicubic.comp.spv"
                           : "VoxelGI/gi_denoise_temporal_antilag_bicubic.comp.spv",
                constants));
            StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice,
                                                 NameID(fmt::format("GIDenoiseHistoryFix{}AntiLag{}SP", diagnostic, suffix)),
                                                 repairFile, constants));
            for (bool antiLag : {false, true})
            {
                // Anti-firefly limits young texels to their brightest matching neighbour.
                StoreProgram(ZEN_NEW() ComputeFileSP(
                    pRenderDevice,
                    NameID(fmt::format("GIDenoiseHistoryFix{}{}AntiFirefly{}SP", diagnostic, antiLag ? "AntiLag" : "", suffix)),
                    fmt::format("VoxelGI/gi_denoise_history_fix{}{}_antifirefly.comp.spv", validation ? "_validation" : "",
                                antiLag ? "_antilag" : ""),
                    constants));
            }
        }
        if (!skyLight)
        {
            StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "HybridReconstructNoSkySP",
                                                 "VoxelGI/hybrid_reconstruct.comp.spv", constants));
        }
        for (uint32_t iteration = 0; iteration < 3; ++iteration)
        {
            HashMap<uint32_t, RHIShaderSpecializationValue> spatialConstants(constants);
            spatialConstants.emplace(0u, uint32_t(1u << iteration));
            StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GIDenoiseAtrous{}{}SP", iteration, suffix)),
                                                 "VoxelGI/gi_denoise_atrous.comp.spv", spatialConstants));
        }
    }
    StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "GIDenoiseDebugSP", "SceneRenderer/deferred.vert.spv",
                                            "SceneRenderer/debug_gi_denoise.frag.spv"));
    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "HybridCaptureValidationSP", "VoxelGI/hybrid_capture_validation.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "HybridCaptureSP", "VoxelGI/hybrid_capture.comp.spv"));
    StoreGuideTracePrograms(*this, pRenderDevice, "HybridTraceFieldYoungSP", "VoxelGI/hybrid_trace_field_young.comp.spv");
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "HybridTraceNoGuideFieldYoungSP",
                                         "VoxelGI/hybrid_trace_noguide_field_young.comp.spv"));
    // Compute GI traces the distance field (DistanceFieldScene); trace variants without Field are HW RT only.
    StoreGuideTracePrograms(*this, pRenderDevice, "HybridTraceFieldSP", "VoxelGI/hybrid_trace_field.comp.spv");
    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "HybridTraceNoGuideFieldSP", "VoxelGI/hybrid_trace_noguide_field.comp.spv"));
    StoreGuideTracePrograms(*this, pRenderDevice, "HybridTraceCountsFieldSP", "VoxelGI/hybrid_trace_counts_field.comp.spv");
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "VoxelSkyIrradianceFieldSP", "VoxelGI/sky_irradiance_field.comp.spv",
                                         volumeConstants));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "VoxelSkyIrradianceFieldCountsSP",
                                         "VoxelGI/sky_irradiance_field_counts.comp.spv", volumeConstants));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "EnvironmentColumnsSP", "VoxelGI/environment_columns.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "EnvironmentRowsSP", "VoxelGI/environment_rows.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "EnvironmentTilesSP", "VoxelGI/environment_tiles.comp.spv"));
    StoreProgram(
        ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeFilterVerticalSP", "VoxelGI/screen_probe_filter_vertical.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeSpreadSP", "VoxelGI/screen_probe_spread.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeHistorySP", "VoxelGI/screen_probe_history.comp.spv"));
    StoreProgram(
        ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeGatherHistorySP", "VoxelGI/screen_probe_gather_history.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeGatherHistoryRoughSP",
                                         "VoxelGI/screen_probe_gather_history_rough.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeGatherHistoryTilesSP",
                                         "VoxelGI/screen_probe_gather_history_tiles.comp.spv"));
    const char* probeStages[] = {"Clear",  "Place",    "Proposal",     "Integrate",    "Filter",
                                 "Gather", "Specular", "ClearDiffuse", "GatherDiffuse"};
    const char* probeFiles[]  = {"clear",  "place",    "proposal",      "integrate",     "filter",
                                 "gather", "specular", "clear_diffuse", "gather_diffuse"};
    for (uint32_t stage = 0; stage < std::size(probeStages); ++stage)
    {
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("ScreenProbe{}SP", probeStages[stage])),
                                             fmt::format("VoxelGI/screen_probe_{}.comp.spv", probeFiles[stage]).c_str()));
    }
    StoreProgram(
        ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeAdaptiveSP", "VoxelGI/screen_probe_place.comp.spv", {{0u, true}}));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "WorldCacheInitializeSP", "VoxelGI/world_cache_initialize.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "WorldCacheLightingSP", "VoxelGI/world_cache_lighting.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "GlossyClearSP", "VoxelGI/glossy_reflection_clear.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "GlossyTemporalSP", "VoxelGI/glossy_reflection_temporal.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "GlossyClampSP", "VoxelGI/glossy_reflection_clamp.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "GlossyFilterHorizontalSP",
                                         "VoxelGI/glossy_reflection_filter_horizontal.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "GlossyFilterVerticalSP",
                                         "VoxelGI/glossy_reflection_filter_vertical.comp.spv"));
    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "GlossyEdgeCombineSP",
                                         "VoxelGI/glossy_reflection_edge_combine.comp.spv"));
    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "ScreenProbeSpecularHitsSP", "VoxelGI/screen_probe_specular_hits.comp.spv"));
    StoreProgram(
        ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeSpecularFilterSP", "VoxelGI/screen_probe_specular_filter.comp.spv"));
    StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "WorldCacheDisplaySP", "SceneRenderer/deferred.vert.spv",
                                            "SceneRenderer/debug_world_cache.frag.spv"));
    const HashMap<uint32_t, RHIShaderSpecializationValue> binaryBlockers{{8u, false}, {9u, false}};
    const HashMap<uint32_t, RHIShaderSpecializationValue> thinBlockers{{9u, false}};
    for (uint32_t bits : {32u, 64u})
    {
        if (bits == 32u || pRenderDevice->GetGPUInfo().supportBufferInt64Atomics)
        {
            StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("WorldCacheCapture{}SP", bits)),
                                                 fmt::format("VoxelGI/world_cache_capture{}.comp.spv", bits)));
            StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("ScreenProbeCapture{}SP", bits)),
                                                 bits == 32u ? "VoxelGI/screen_probe_capture.comp.spv"
                                                             : "VoxelGI/screen_probe_capture64.comp.spv"));
            for (bool noGuide : {false, true})
            {
                for (bool young : {false, true})
                {
                    StoreGuideTracePrograms(
                        *this, pRenderDevice,
                        fmt::format("WorldCacheTraceField{}{}{}SP", noGuide ? "NoGuide" : "", young ? "Young" : "", bits),
                        fmt::format("VoxelGI/hybrid_trace{}_field{}.comp.world{}.spv", noGuide ? "_noguide" : "",
                                    young ? "_young" : "", bits),
                        !noGuide);
                }
            }
            const char* worldStages[] = {"Start", "Resolve", "Debug"};
            const char* worldFiles[]  = {"start", "resolve", "debug"};
            for (uint32_t stage = 0; stage < std::size(worldStages); ++stage)
            {
                StoreProgram(
                    ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("WorldCache{}{}SP", worldStages[stage], bits)),
                                            fmt::format("VoxelGI/world_cache_{}{}.comp.spv", worldFiles[stage], bits).c_str()));
            }
            const bool wave = pRenderDevice->GetGPUInfo().supportComputeSubgroupReduction;
            for (bool field : {false, true})
            {
                if (field || SupportsHybridRayTracingPipeline(pRenderDevice->GetGPUInfo()))
                {
                    const NameID program(
                        fmt::format("WorldCacheShade{}{}{}SP", field ? "Field" : "", wave ? "Wave" : "", bits));
                    const std::string file = fmt::format("VoxelGI/world_cache_shade{}{}{}.comp.spv", field ? "_field" : "",
                                                         wave ? "_wave" : "", bits);
                    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, program, file.c_str()));
                    if (!field)
                    {
                        const NameID binaryProgram(fmt::format("WorldCacheShadeBinary{}{}SP", wave ? "Wave" : "", bits));
                        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, binaryProgram, file.c_str(), binaryBlockers));
                        const NameID thinProgram(fmt::format("WorldCacheShadeThin{}{}SP", wave ? "Wave" : "", bits));
                        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, thinProgram, file, thinBlockers));
                    }
                }
            }
            StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("ScreenProbeTraceField{}SP", bits)),
                                                 fmt::format("VoxelGI/screen_probe_trace_field{}.comp.spv", bits).c_str()));
            StoreProgram(ZEN_NEW()
                             ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyTraceField{}SP", bits)),
                                           fmt::format("VoxelGI/glossy_reflection_trace_field{}.comp.spv", bits).c_str()));
            StoreProgram(ZEN_NEW()
                             ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyUncoveredField{}SP", bits)),
                                           fmt::format("VoxelGI/glossy_reflection_uncovered_field{}.comp.spv", bits).c_str()));
        }
    }
    if (SupportsHybridRayTracingPipeline(pRenderDevice->GetGPUInfo()))
    {
        StoreProgram(
            ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeProposalHitsSP", "VoxelGI/screen_probe_proposal_hits.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeIntegrateHitsSP",
                                             "VoxelGI/screen_probe_integrate_hits.comp.spv"));
        StoreProgram(
            ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeSourceSetupSP", "VoxelGI/screen_probe_sources_setup.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeSourcesCoarseSP",
                                             "VoxelGI/screen_probe_sources_coarse.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeSourcesSP", "VoxelGI/screen_probe_sources.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeSourcesThinSP", "VoxelGI/screen_probe_sources.comp.spv",
                                             thinBlockers));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeSourcesCoarseThinSP",
                                             "VoxelGI/screen_probe_sources_coarse.comp.spv", thinBlockers));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeSourcesBinarySP",
                                             "VoxelGI/screen_probe_sources_binary.comp.spv", binaryBlockers));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeSourcesCoarseBinarySP",
                                             "VoxelGI/screen_probe_sources_coarse_binary.comp.spv", binaryBlockers));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeGatherSourcesSP",
                                             "VoxelGI/screen_probe_gather_sources.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeGatherHistorySourcesSP",
                                             "VoxelGI/screen_probe_gather_history_sources.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeGatherHistorySourcesRoughSP",
                                             "VoxelGI/screen_probe_gather_history_sources_rough.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeGatherHistorySourcesTilesSP",
                                             "VoxelGI/screen_probe_gather_history_sources_tiles.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeGatherDiffuseSourcesSP",
                                             "VoxelGI/screen_probe_gather_diffuse_sources.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ScreenProbeHistorySourcesSP",
                                             "VoxelGI/screen_probe_history_sources.comp.spv"));
        StoreProgram(ZEN_NEW()
                         ComputeFileSP(pRenderDevice, "ScreenProbeSkySourcesSP", "VoxelGI/screen_probe_sky_sources.comp.spv"));
        for (uint32_t bits : {32u, 64u})
        {
            if (bits == 32u || pRenderDevice->GetGPUInfo().supportBufferInt64Atomics)
            {
                const HeapVector<ShaderProgram::StageFile> worldModules = {
                    {RHIShaderStage::eRayGeneration, "VoxelGI/world_cache_trace.rgen.spv"},
                    {RHIShaderStage::eMiss, "VoxelGI/ray_radiance.rmiss.spv"},
                    {RHIShaderStage::eMiss, "VoxelGI/ray_shadow.rmiss.spv"},
                    {RHIShaderStage::eClosestHit, fmt::format("VoxelGI/world_cache_hit_record{}.rchit.spv", bits)},
                    {RHIShaderStage::eAnyHit, "VoxelGI/ray_alpha_radiance.rahit.spv"},
                    {RHIShaderStage::eAnyHit, "VoxelGI/ray_alpha.rahit.spv"}};
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("WorldCacheTraceHits{}SP", bits)),
                                                        worldModules));
                HeapVector<ShaderProgram::StageFile> screenModules = worldModules;
                screenModules[0].path                              = "VoxelGI/screen_probe_trace_hits.rgen.spv";
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("ScreenProbeTraceHits{}SP", bits)),
                                                        screenModules));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("ScreenProbeShadeHits{}SP", bits)),
                                                     fmt::format("VoxelGI/screen_probe_shade_hits_fast{}.comp.spv", bits).c_str()));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("ScreenProbeShadeHitsBinary{}SP", bits)),
                                                     fmt::format("VoxelGI/screen_probe_shade_hits_fast{}.comp.spv", bits),
                                                     binaryBlockers));
                StoreProgram(
                    ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("ScreenProbeShadeHitsThin{}SP", bits)),
                                            fmt::format("VoxelGI/screen_probe_shade_hits_fast{}.comp.spv", bits), thinBlockers));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("ScreenProbeShadeMiss{}SP", bits)),
                                                     fmt::format("VoxelGI/screen_probe_shade_hits{}.comp.spv", bits).c_str()));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("ScreenProbeShadeMissBinary{}SP", bits)),
                                                     fmt::format("VoxelGI/screen_probe_shade_hits{}.comp.spv", bits),
                                                     binaryBlockers));
                StoreProgram(
                    ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("ScreenProbeShadeMissThin{}SP", bits)),
                                            fmt::format("VoxelGI/screen_probe_shade_hits{}.comp.spv", bits), thinBlockers));
                screenModules[0].path = "VoxelGI/glossy_reflection_trace_hits.rgen.spv";
                StoreProgram(
                    ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyTraceHits{}SP", bits)), screenModules));
                screenModules[0].path = "VoxelGI/glossy_reflection_trace.rgen.spv";
                screenModules[3].path = fmt::format("VoxelGI/glossy_reflection_hit{}.rchit.spv", bits);
                StoreProgram(ZEN_NEW()
                                 RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyTrace{}SP", bits)), screenModules));
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyTraceBinary{}SP", bits)),
                                                        screenModules, true, binaryBlockers));
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyTraceThin{}SP", bits)),
                                                        screenModules, true, thinBlockers));
                screenModules[0].path = "VoxelGI/glossy_reflection_uncovered.rgen.spv";
                StoreProgram(
                    ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyUncovered{}SP", bits)), screenModules));
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyUncoveredBinary{}SP", bits)),
                                                        screenModules, true, binaryBlockers));
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyUncoveredThin{}SP", bits)),
                                                        screenModules, true, thinBlockers));
                screenModules[0].path = "VoxelGI/glossy_reflection_uncovered_simple.rgen.spv";
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyUncoveredSimple{}SP", bits)),
                                                        screenModules));
                StoreProgram(
                    ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyUncoveredSimpleBinary{}SP", bits)),
                                               screenModules, true, binaryBlockers));
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyUncoveredSimpleThin{}SP", bits)),
                                                        screenModules, true, thinBlockers));
                screenModules[0].path = "VoxelGI/glossy_reflection_edge_shade.rgen.spv";
                StoreProgram(
                    ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyEdgeShade{}SP", bits)), screenModules));
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyEdgeShadeBinary{}SP", bits)),
                                                        screenModules, true, binaryBlockers));
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyEdgeShadeThin{}SP", bits)),
                                                        screenModules, true, thinBlockers));
                screenModules[0].path = "VoxelGI/glossy_reflection_bounce.rgen.spv";
                StoreProgram(
                    ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyBounce{}SP", bits)), screenModules));
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyBounceBinary{}SP", bits)),
                                                        screenModules, true, binaryBlockers));
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, NameID(fmt::format("GlossyBounceThin{}SP", bits)),
                                                        screenModules, true, thinBlockers));
                for (bool noGuide : {false, true})
                {
                    for (bool restir : {false, true})
                    {
                        for (bool young : {false, true})
                        {
                            HeapVector<ShaderProgram::StageFile> worldTraceModules = worldModules;
                            worldTraceModules[0] = {RHIShaderStage::eRayGeneration,
                                                    fmt::format("VoxelGI/hybrid_trace{}{}{}.rgen.spv", restir ? "_restir" : "",
                                                                noGuide ? "_noguide" : "", young ? "_young" : "")};
                            worldTraceModules[3] = {RHIShaderStage::eClosestHit,
                                                    fmt::format("VoxelGI/world_cache_pixel_hit{}.rchit.spv", bits)};
                            StoreRayGuidePrograms(*this, pRenderDevice,
                                                  fmt::format("WorldCacheTrace{}{}{}{}SP", restir ? "ReSTIR" : "",
                                                              noGuide ? "NoGuide" : "", young ? "Young" : "", bits),
                                                  worldTraceModules, !noGuide);
                        }
                    }
                }
            }
        }
        StoreGuideTracePrograms(*this, pRenderDevice, "HybridGuidePrepareSP", "VoxelGI/hybrid_guide_prepare.comp.spv");
        StoreGuideTracePrograms(*this, pRenderDevice, "HybridGuidePrepareCountsSP",
                                "VoxelGI/hybrid_guide_prepare_counts.comp.spv");
        StoreGuideTracePrograms(*this, pRenderDevice, "HybridGuideFinishSP", "VoxelGI/hybrid_guide_finish.comp.spv");
        for (bool restir : {false, true})
        {
            for (bool noGuide : {false, true})
            {
                HeapVector<ShaderProgram::StageFile> modules = {
                    {RHIShaderStage::eRayGeneration,
                     noGuide
                         ? (restir ? "VoxelGI/hybrid_trace_restir_noguide.rgen.spv" : "VoxelGI/hybrid_trace_noguide.rgen.spv")
                         : (restir ? "VoxelGI/hybrid_trace_restir.rgen.spv" : "VoxelGI/hybrid_trace.rgen.spv")},
                    {RHIShaderStage::eMiss, "VoxelGI/ray_radiance.rmiss.spv"},
                    {RHIShaderStage::eMiss, "VoxelGI/ray_shadow.rmiss.spv"},
                    {RHIShaderStage::eClosestHit,
                     noGuide ? "VoxelGI/hybrid_hit_noguide.rchit.spv" : "VoxelGI/hybrid_hit.rchit.spv"},
                    {RHIShaderStage::eAnyHit, "VoxelGI/ray_alpha_radiance.rahit.spv"},
                    {RHIShaderStage::eAnyHit, "VoxelGI/ray_alpha.rahit.spv"}};
                const char* name = noGuide ? (restir ? "HybridTraceReSTIRNoGuidePipelineSP" : "HybridTraceNoGuidePipelineSP")
                                           : (restir ? "HybridTraceReSTIRPipelineSP" : "HybridTracePipelineSP");
                for (bool young : {false, true})
                {
                    std::string traceName(name);
                    if (young)
                    {
                        traceName.insert(traceName.size() - 2u, "Young");
                        modules[0].path.insert(modules[0].path.find(".rgen"), "_young");
                    }
                    StoreRayGuidePrograms(*this, pRenderDevice, traceName, modules, !noGuide);
                }
            }
        }
        const HeapVector<ShaderProgram::StageFile> countModules = {
            {RHIShaderStage::eRayGeneration, "VoxelGI/hybrid_trace_counts.rgen.spv"},
            {RHIShaderStage::eMiss, "VoxelGI/ray_radiance_counts.rmiss.spv"},
            {RHIShaderStage::eMiss, "VoxelGI/ray_shadow.rmiss.spv"},
            {RHIShaderStage::eClosestHit, "VoxelGI/hybrid_hit_counts.rchit.spv"},
            {RHIShaderStage::eAnyHit, "VoxelGI/ray_alpha_radiance_counts.rahit.spv"},
            {RHIShaderStage::eAnyHit, "VoxelGI/ray_alpha_shadow_counts.rahit.spv"}};
        StoreRayGuidePrograms(*this, pRenderDevice, "HybridTracePipelineCountsSP", countModules, true);
        // Visibility-only programs: their rays use the shadow rays' miss and alpha-tested any-hit.
        const char* const shadowRayPrograms[][2] = {
            {"ReSTIRTemporalPipelineSP", "VoxelGI/restir_temporal.rgen.spv"},
            {"ReSTIRSpatialDiffusePipelineSP", "VoxelGI/restir_spatial_diffuse.rgen.spv"},
            {"ReSTIRSpatialReflectionPipelineSP", "VoxelGI/restir_spatial_reflection.rgen.spv"}};
        for (const char* const(&program)[2] : shadowRayPrograms)
        {
            const HeapVector<ShaderProgram::StageFile> modules = {{RHIShaderStage::eRayGeneration, program[1]},
                                                                  {RHIShaderStage::eMiss, "VoxelGI/ray_shadow.rmiss.spv"},
                                                                  {RHIShaderStage::eAnyHit, "VoxelGI/ray_alpha.rahit.spv"}};
            StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, program[0], modules));
        }
        for (bool counts : {false, true})
        {
            const HeapVector<ShaderProgram::StageFile> occluders = {
                {RHIShaderStage::eRayGeneration,
                 counts ? "ShadowMapping/light_occluders_counts.rgen.spv" : "ShadowMapping/light_occluders.rgen.spv"},
                {RHIShaderStage::eMiss, "VoxelGI/ray_triangle.rmiss.spv"},
                {RHIShaderStage::eClosestHit, "VoxelGI/ray_triangle.rchit.spv"},
                {RHIShaderStage::eAnyHit, "VoxelGI/ray_alpha_triangle.rahit.spv"}};
            StoreProgram(ZEN_NEW() RayTracingFileSP(
                pRenderDevice, counts ? "LightOccludersPipelineCountsSP" : "LightOccludersPipelineSP", occluders));
            if (!counts)
            {
                HeapVector<ShaderProgram::StageFile> blockers = occluders;
                blockers[0].path                              = "ShadowMapping/receiver_visibility_coarse.rgen.spv";
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, "ReceiverVisibilityCoarseSP", blockers));
            }
            for (bool wide : {false, true})
            {
                const HeapVector<ShaderProgram::StageFile> modules = {
                    {RHIShaderStage::eRayGeneration, wide ? (counts ? "ShadowMapping/receiver_visibility_wide_counts.rgen.spv"
                                                                    : "ShadowMapping/receiver_visibility_wide.rgen.spv")
                                                          : (counts ? "ShadowMapping/receiver_visibility_counts.rgen.spv"
                                                                    : "ShadowMapping/receiver_visibility.rgen.spv")},
                    {RHIShaderStage::eMiss, "VoxelGI/ray_shadow.rmiss.spv"},
                    {RHIShaderStage::eAnyHit, "VoxelGI/ray_alpha.rahit.spv"}};
                const char* name = wide ? (counts ? "ReceiverVisibilityWideCountsSP" : "ReceiverVisibilityWideSP")
                                        : (counts ? "ReceiverVisibilityCountsSP" : "ReceiverVisibilitySP");
                StoreProgram(ZEN_NEW() RayTracingFileSP(pRenderDevice, name, modules));
                if (!counts)
                {
                    HeapVector<ShaderProgram::StageFile> refine = modules;
                    refine[0].path = wide ? "ShadowMapping/receiver_visibility_refine_wide.rgen.spv"
                                          : "ShadowMapping/receiver_visibility_refine.rgen.spv";
                    StoreProgram(ZEN_NEW() RayTracingFileSP(
                        pRenderDevice, wide ? "ReceiverVisibilityRefineWideSP" : "ReceiverVisibilityRefineSP", refine));
                }
            }
        }
        StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredPipelineShadowsSP", "SceneRenderer/deferred.vert.spv",
                                                "SceneRenderer/hybrid_gi_visibility_read.frag.spv"));
        StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredPipelineShadowsBinarySP",
                                                "SceneRenderer/deferred.vert.spv",
                                                "SceneRenderer/hybrid_gi_visibility_read.frag.spv", binaryBlockers));
        StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredPipelineShadowsThinSP", "SceneRenderer/deferred.vert.spv",
                                                "SceneRenderer/hybrid_gi_visibility_read.frag.spv", thinBlockers));
        if (pRenderDevice->GetGPUInfo().supportFragmentStoresAndAtomics)
        {
            StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredPipelineShadowsCaptureSP",
                                                    "SceneRenderer/deferred.vert.spv",
                                                    "SceneRenderer/hybrid_gi_visibility_read_capture.frag.spv"));
            StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredPipelineShadowsCaptureBinarySP",
                                                    "SceneRenderer/deferred.vert.spv",
                                                    "SceneRenderer/hybrid_gi_visibility_read_capture.frag.spv", binaryBlockers));
            StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredPipelineShadowsCaptureThinSP",
                                                    "SceneRenderer/deferred.vert.spv",
                                                    "SceneRenderer/hybrid_gi_visibility_read_capture.frag.spv", thinBlockers));
        }
    }
    if (pRenderDevice->GetGPUInfo().rayQuery.IsUsable())
    {
        // Ray-query programs, which only hardware providers select.
        StoreProgram(
            ZEN_NEW() ComputeFileSP(pRenderDevice, "LightOccludersCountsSP", "ShadowMapping/light_occluders_counts.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "LightOccludersSP", "ShadowMapping/light_occluders.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ReceiverVisibilityCoarseComputeSP",
                                             "ShadowMapping/receiver_visibility_coarse.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "GlossyEdgeCoverageSP",
                                             "VoxelGI/glossy_reflection_edge_coverage.comp.spv"));
        const HashMap<uint32_t, RHIShaderSpecializationValue> opaqueShadowBlockers{{8u, false}, {9u, false}, {10u, true}};
        for (bool refine : {false, true})
        {
            for (bool wide : {false, true})
            {
                const std::string file = fmt::format("ShadowMapping/receiver_visibility{}{}.comp.spv", refine ? "_refine" : "",
                                                     wide ? "_wide" : "");
                const std::string base =
                    fmt::format("ReceiverVisibilityCompute{}{}", refine ? "Refine" : "", wide ? "Wide" : "");
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(base + "SP"), file));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(base + "ThinSP"), file, thinBlockers));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(base + "BinarySP"), file, binaryBlockers));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(base + "OpaqueSP"), file, opaqueShadowBlockers));
            }
        }
        for (uint32_t bits : {32u, 64u})
        {
            if (bits == 32u || pRenderDevice->GetGPUInfo().supportBufferInt64Atomics)
            {
                const std::string traceFile = fmt::format("VoxelGI/glossy_reflection_trace_query{}.comp.spv", bits);
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyTraceQuery{}SP", bits)), traceFile));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyTraceQueryBinary{}SP", bits)),
                                                     traceFile, binaryBlockers));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyTraceQueryThin{}SP", bits)),
                                                     traceFile, thinBlockers));
                const std::string shadeFile = fmt::format("VoxelGI/glossy_reflection_shade_hits{}.comp.spv", bits);
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyShadeHits{}SP", bits)), shadeFile));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyShadeHitsBinary{}SP", bits)),
                                                     shadeFile, binaryBlockers));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyShadeHitsThin{}SP", bits)),
                                                     shadeFile, thinBlockers));
                const std::string bounceFile = fmt::format("VoxelGI/glossy_reflection_bounce_query{}.comp.spv", bits);
                StoreProgram(
                    ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyBounceQuery{}SP", bits)), bounceFile));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyBounceQueryBinary{}SP", bits)),
                                                     bounceFile, binaryBlockers));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyBounceQueryThin{}SP", bits)),
                                                     bounceFile, thinBlockers));
                const std::string edgeShadeFile = fmt::format("VoxelGI/glossy_reflection_edge_shade_hits{}.comp.spv", bits);
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyEdgeShadeHits{}SP", bits)),
                                                     edgeShadeFile));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyEdgeShadeHitsBinary{}SP", bits)),
                                                     edgeShadeFile, binaryBlockers));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyEdgeShadeHitsThin{}SP", bits)),
                                                     edgeShadeFile, thinBlockers));
                const std::string edgeBounceFile = fmt::format("VoxelGI/glossy_reflection_edge_bounce_query{}.comp.spv", bits);
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyEdgeBounceQuery{}SP", bits)),
                                                     edgeBounceFile));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyEdgeBounceQueryBinary{}SP", bits)),
                                                     edgeBounceFile, binaryBlockers));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyEdgeBounceQueryThin{}SP", bits)),
                                                     edgeBounceFile, thinBlockers));
                const std::string uncoveredFile = fmt::format("VoxelGI/glossy_reflection_uncovered_query{}.comp.spv", bits);
                StoreProgram(
                    ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyUncoveredQuery{}SP", bits)), uncoveredFile));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyUncoveredQueryBinary{}SP", bits)),
                                                     uncoveredFile, binaryBlockers));
                StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, NameID(fmt::format("GlossyUncoveredQueryThin{}SP", bits)),
                                                     uncoveredFile, thinBlockers));
            }
        }
        StoreGuideTracePrograms(*this, pRenderDevice, "HybridTraceHardwareYoungSP",
                                "VoxelGI/hybrid_trace_hardware_young.comp.spv");
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "HybridTraceHardwareNoGuideYoungSP",
                                             "VoxelGI/hybrid_trace_hardware_noguide_young.comp.spv"));
        StoreGuideTracePrograms(*this, pRenderDevice, "HybridTraceReSTIRHardwareYoungSP",
                                "VoxelGI/hybrid_trace_restir_hardware_young.comp.spv");
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "HybridTraceReSTIRHardwareNoGuideYoungSP",
                                             "VoxelGI/hybrid_trace_restir_hardware_noguide_young.comp.spv"));
        StoreGuideTracePrograms(*this, pRenderDevice, "HybridTraceHardwareSP", "VoxelGI/hybrid_trace_hardware.comp.spv");
        StoreGuideTracePrograms(*this, pRenderDevice, "HybridTraceReSTIRHardwareSP",
                                "VoxelGI/hybrid_trace_restir_hardware.comp.spv");
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "HybridTraceHardwareNoGuideSP",
                                             "VoxelGI/hybrid_trace_hardware_noguide.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "HybridTraceReSTIRHardwareNoGuideSP",
                                             "VoxelGI/hybrid_trace_restir_hardware_noguide.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ReSTIRTemporalSP", "VoxelGI/restir_temporal.comp.spv"));
        // Spatial reuse runs one signal per dispatch; see restir_reuse.glsl.
        StoreProgram(ZEN_NEW()
                         ComputeFileSP(pRenderDevice, "ReSTIRSpatialDiffuseSP", "VoxelGI/restir_spatial_diffuse.comp.spv"));
        StoreProgram(
            ZEN_NEW() ComputeFileSP(pRenderDevice, "ReSTIRSpatialReflectionSP", "VoxelGI/restir_spatial_reflection.comp.spv"));
        StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "ReSTIRLobeIntegralSP", "VoxelGI/restir_lobe_integral.comp.spv"));
        StoreGuideTracePrograms(*this, pRenderDevice, "HybridTraceHardwareCountsSP",
                                "VoxelGI/hybrid_trace_hardware_counts.comp.spv");
        StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredHardwareShadowsSP", "SceneRenderer/deferred.vert.spv",
                                                "SceneRenderer/hybrid_gi_shadows.frag.spv"));
        // Visibility variants also export each receiver's shadow-ray results for resting decals.
        StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredHardwareShadowsVisibilitySP",
                                                "SceneRenderer/deferred.vert.spv",
                                                "SceneRenderer/hybrid_gi_shadows_visibility.frag.spv"));
        StoreForwardRayShadowPrograms(*this, pRenderDevice, "ForwardHardwareShadowsSP",
                                      "SceneRenderer/forward_material_shadows.frag.spv");
        StoreProgram(ZEN_NEW()
                         HybridGraphicsSP(pRenderDevice, "ForwardScatterHardwareShadowsSP", "SceneRenderer/offscreen.vert.spv",
                                          "SceneRenderer/forward_scatter_shadows.frag.spv"));
        if (pRenderDevice->GetGPUInfo().supportFragmentStoresAndAtomics)
        {
            StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredHardwareShadowsCaptureSP",
                                                    "SceneRenderer/deferred.vert.spv",
                                                    "SceneRenderer/hybrid_gi_shadows_capture.frag.spv"));
            StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredHardwareShadowsCaptureVisibilitySP",
                                                    "SceneRenderer/deferred.vert.spv",
                                                    "SceneRenderer/hybrid_gi_shadows_capture_visibility.frag.spv"));
            StoreForwardRayShadowPrograms(*this, pRenderDevice, "ForwardHardwareShadowsCaptureSP",
                                          "SceneRenderer/forward_material_shadows_capture.frag.spv");
            StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredHardwareShadowsCountsSP",
                                                    "SceneRenderer/deferred.vert.spv",
                                                    "SceneRenderer/hybrid_gi_shadows_counts.frag.spv"));
            StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredHardwareShadowsCountsVisibilitySP",
                                                    "SceneRenderer/deferred.vert.spv",
                                                    "SceneRenderer/hybrid_gi_shadows_counts_visibility.frag.spv"));
            StoreForwardRayShadowPrograms(*this, pRenderDevice, "ForwardHardwareShadowsCountsSP",
                                          "SceneRenderer/forward_material_shadows_counts.frag.spv");
            StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "ForwardScatterHardwareShadowsCountsSP",
                                                    "SceneRenderer/offscreen.vert.spv",
                                                    "SceneRenderer/forward_scatter_shadows_counts.frag.spv"));
        }
    }
    // Reference diagnostic mean; every other GI frame uses the GIDenoise passes.
    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "HybridTemporalReferenceSP", "VoxelGI/hybrid_temporal_reference.comp.spv"));


    if (pRenderDevice->GetGPUInfo().supportFragmentStoresAndAtomics)
    {
        StoreProgram(ZEN_NEW() DeferredLightingSP(pRenderDevice, true));

        StoreForwardMaterialPrograms(*this, pRenderDevice, "ForwardHybridGICaptureSP",
                                     "SceneRenderer/forward_material_hybrid_capture.frag.spv");
        StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredHybridGICaptureSP", "SceneRenderer/deferred.vert.spv",
                                                "SceneRenderer/hybrid_gi_capture.frag.spv"));

        StoreProgram(
            ZEN_NEW() ComputeFileSP(pRenderDevice, "ClearLightingCaptureSP", "SceneRenderer/clear_lighting_capture.comp.spv"));
    }

    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "VoxelClearOwnersAveragedSP", "VoxelGI/clear_owners_averaged.comp.spv",
                                         volumeConstants));

    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "VoxelResolveAlbedoAveragedSP",
                                         "VoxelGI/resolve_albedo_averaged.comp.spv", volumeConstants));

    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "VoxelResolveSurfaceAveragedSP",
                                         "VoxelGI/resolve_surface_averaged.comp.spv", volumeConstants));

    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "VoxelInjectRadianceAveragedSP",
                                         "VoxelGI/inject_radiance_averaged.comp.spv", volumeConstants));

    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "VoxelizationCompAveragedSP", "VoxelGI/voxelization_averaged.comp.spv"));

    StoreProgram(ZEN_NEW() LightMarkerSP(pRenderDevice));

    StoreProgram(ZEN_NEW() LightBallSP(pRenderDevice));

    StoreForwardMaterialPrograms(*this, pRenderDevice, "ForwardMaterialSP", "SceneRenderer/forward_material.frag.spv");


    StoreProgram(ZEN_NEW() ForwardFullscreenSP(pRenderDevice, false));

    StoreProgram(ZEN_NEW() ForwardFullscreenSP(pRenderDevice, true));

    StoreProgram(ZEN_NEW() ForwardScatterSP(pRenderDevice));

    StoreProgram(ZEN_NEW() ForwardScatterSP(pRenderDevice, true));

    StoreProgram(ZEN_NEW() SceneShadowSP(pRenderDevice));

    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "SceneShadowMaxDepthSP", "ShadowMapping/scene_shadow_max_depth.comp.spv"));

    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "VoxelFilterAlbedoSP", "VoxelGI/filter_albedo.comp.spv", volumeConstants));

    StoreProgram(
        ZEN_NEW() ComputeFileSP(pRenderDevice, "VoxelFilterRadianceSP", "VoxelGI/filter_radiance.comp.spv", volumeConstants));

    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "VoxelInjectMeshRadianceSP", "VoxelGI/inject_mesh_radiance.comp.spv",
                                         volumeConstants));

    StoreProgram(ZEN_NEW() ComputeFileSP(pRenderDevice, "VoxelInjectMeshRadianceAveragedSP",
                                         "VoxelGI/inject_mesh_radiance_averaged.comp.spv", volumeConstants));


    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "VoxelClearOwnersSP", "VoxelGI/clear_owners.comp.spv", volumeConstants));

    StoreProgram(ZEN_NEW()
                     ComputeFileSP(pRenderDevice, "VoxelResolveAlbedoSP", "VoxelGI/resolve_albedo.comp.spv", volumeConstants));

    StoreProgram(
        ZEN_NEW() ComputeFileSP(pRenderDevice, "VoxelResolveSurfaceSP", "VoxelGI/resolve_surface.comp.spv", volumeConstants));

    StoreMaterialUVPrograms(*this, pRenderDevice, "GBufferSP", "SceneRenderer/offscreen.vert.spv",
                            "SceneRenderer/offscreen.frag.spv");
    StoreMaterialUVPrograms(*this, pRenderDevice, "GBufferMaskedSP", "SceneRenderer/offscreen.vert.spv",
                            "SceneRenderer/offscreen_masked.frag.spv");
    if (SupportsGBufferCulling(pRenderDevice->GetGPUInfo()))
    {
        StoreMaterialUVPrograms(*this, pRenderDevice, "GBufferIndirectSP", "SceneRenderer/offscreen_indirect.vert.spv",
                                "SceneRenderer/offscreen_indirect.frag.spv");
        StoreMaterialUVPrograms(*this, pRenderDevice, "GBufferMaskedIndirectSP", "SceneRenderer/offscreen_indirect.vert.spv",
                                "SceneRenderer/offscreen_masked_indirect.frag.spv");
        StoreWarmedComputeProgram(
            ZEN_NEW() ComputeFileSP(pRenderDevice, "SceneFrustumCullSP", "SceneRenderer/frustum_cull.comp.spv"));
    }

    {
        ShaderProgram* pShaderProgram = ZEN_NEW() DeferredLightingSP(pRenderDevice);

        StoreProgram(pShaderProgram);
    }

    // PBR with scene shadow maps while Compute GI waits for its distance field (RendererServer.cpp).
    StoreProgram(ZEN_NEW() HybridGraphicsSP(pRenderDevice, "DeferredShadowMapsSP", "SceneRenderer/deferred.vert.spv",
                                            "SceneRenderer/deferred_shadows.frag.spv"));

    {
        ShaderProgram* pShaderProgram = ZEN_NEW() EnvMapIrradianceSP(pRenderDevice);

        StoreProgram(pShaderProgram);
    }

    {
        ShaderProgram* pShaderProgram = ZEN_NEW() EnvMapPrefilteredSP(pRenderDevice);

        StoreProgram(pShaderProgram);
    }

    {
        ShaderProgram* pShaderProgram = ZEN_NEW() SkyboxRenderSP(pRenderDevice);

        StoreProgram(pShaderProgram);
    }

    {
        ShaderProgram* pShaderProgram = ZEN_NEW() EnvMapBRDFLutGenSP(pRenderDevice);

        StoreProgram(pShaderProgram);
    }

    {
        ShaderProgram* pShaderProgram = ZEN_NEW() ResetComputeIndirectSP(pRenderDevice);

        StoreProgram(pShaderProgram);
    }

    // Voxel debug views first use this program when selected; warm it to avoid that stall.
    {
        ShaderProgram* pShaderProgram = ZEN_NEW() ResetDrawIndirectSP(pRenderDevice);

        StoreWarmedComputeProgram(pShaderProgram);
    }

    {
        ShaderProgram* pShaderProgram = ZEN_NEW() ResetVoxelTextureSP(pRenderDevice);

        StoreProgram(pShaderProgram);
    }

    {
        ShaderProgram* pShaderProgram = ZEN_NEW() VoxelizationCompSP(pRenderDevice);

        StoreProgram(pShaderProgram);
    }

    // Also first used by voxel debug views.
    {
        ShaderProgram* pShaderProgram = ZEN_NEW() VoxelPreDrawSP(pRenderDevice, volumeConstants);

        StoreWarmedComputeProgram(pShaderProgram);
    }

    {
        ShaderProgram* pShaderProgram = ZEN_NEW() VoxelDrawSP2(pRenderDevice);

        StoreProgram(pShaderProgram);
    }

    {
        ShaderProgram* pShaderProgram = ZEN_NEW()
            ComputeFileSP(pRenderDevice, "VoxelInjectRadianceSP", "VoxelGI/inject_radiance.comp.spv", volumeConstants);

        StoreProgram(pShaderProgram);
    }
}
} // namespace zen::rc
