#pragma once
#include "Math/Math.h"
#include "Utils/Errors.h"
#include "ZenRHI/RHIResource.h"
#include "ZenFoundation/Templates/HashMap.h"
#include "ZenFoundation/Templates/NameID.h"

namespace zen::rc
{
class RenderDevice;

// Both stages of the material pipeline use the same UV interface specialization.
NameID MaterialUVShaderName(NameID name, uint32_t uvSetCount);

// refactor: move to RenderScene, create sg::Light
struct Attenuation
{
    float constant{0.0f};
    float linear{0.0f};
    float quadratic{0.0f};
    float _padding{0.0f}; // padding
};

struct Light
{
    glm::vec3 position{0.0f};
    float     angleInnerCone{0.0f};

    glm::vec3 direction{0.0f};
    float     angleOuterCone{0.0f};

    glm::vec3 diffuse{0.0f};
    uint32_t  shadowingMethod{0};

    Attenuation attenuation;
};

class ShaderProgram
{
public:
    struct StageFile
    {
        RHIShaderStage stage;
        std::string    path;
    };

    ShaderProgram(RenderDevice* pRenderDevice, NameID name);

    virtual ~ShaderProgram();

    NameID GetName() const
    {
        return m_name;
    }

    RHIShader* GetShader() const
    {
        return m_pShader;
    }

    const RHIShaderResourceDescriptorTable* GetSRDTable() const
    {
        return m_pShader->GetSRDTable();
    }

    uint32_t GetNumDescriptorSets() const
    {
        return m_pShader->GetSRDTable()->size();
    }

    RHIBuffer* GetUniformBufferHandle(NameID name)
    {
        VERIFY_EXPR(m_uniformBufferMap.contains(name) != false);

        return m_uniformBufferMap[name];
    }

    void UpdateUniformBuffer(NameID name, const uint8_t* pData, uint32_t offset);

    const HeapVector<RHIShaderResourceDescriptor>& GetStorageBufferSRDs() const
    {
        return m_storageBuffers;
    }

    const HeapVector<RHIShaderResourceDescriptor>& GetSampledTextureSRDs() const
    {
        return m_sampledTextures;
    }

    const HeapVector<RHIShaderResourceDescriptor>& GetStorageImageSRDs() const
    {
        return m_storageImages;
    }

    const RHIShaderResourceDescriptor* GetShaderResourceDescriptor(NameID name) const
    {
        return m_namedSRDLut.contains(name) != true ? nullptr : m_namedSRDLut.at(name);
    }

    // Reinitialization replaces the RHI shader only after creation succeeds.
    bool Init();

    bool Init(const HashMap<uint32_t, RHIShaderSpecializationValue>& specializationConstants);

protected:
    void InitBuiltIn(const HashMap<uint32_t, RHIShaderSpecializationValue>& constants = {});
    void ResolveShaderResources();

    bool m_allowInvocationReorder{true};

    void AddShaderStage(RHIShaderStage stage, const std::string& path)
    {
        if (stage >= RHIShaderStage::eRayGeneration && stage < RHIShaderStage::eMax)
        {
            m_rayTracingSources.push_back({stage, path});
        }
        else
        {
            m_stageSources[ToUnderlying(stage)] = path;
        }
        m_stageFlags.SetFlag(static_cast<RHIShaderStageFlagBits>(1 << ToUnderlying(stage)));
    }

private:
    friend class ShaderProgramManager;
    RHIShaderCreateInfo              ReadShaderModules(const HashMap<uint32_t, RHIShaderSpecializationValue>& constants) const;
    bool                             CreateFromModules(const RHIShaderCreateInfo& info);
    RenderDevice*                    m_pRenderDevice{nullptr};
    NameID                           m_name;
    std::string                      m_stageSources[ToUnderlying(RHIShaderStage::eMax)];
    RHIFlags<RHIShaderStageFlagBits> m_stageFlags;
    HeapVector<StageFile>            m_rayTracingSources;

    RHIShader* m_pShader{nullptr};

    HashMap<NameID, RHIBuffer*> m_uniformBufferMap; // created from SRDs

    HeapVector<RHIShaderResourceDescriptor> m_storageBuffers;
    HeapVector<RHIShaderResourceDescriptor> m_sampledTextures;
    HeapVector<RHIShaderResourceDescriptor> m_storageImages;

    HashMap<NameID, const RHIShaderResourceDescriptor*> m_namedSRDLut;

    friend class GraphicsPassBuilder;
};

class ComputeFileSP : public ShaderProgram
{
public:
    ComputeFileSP(RenderDevice*                                          device,
                  NameID                                                 name,
                  const std::string&                                     path,
                  const HashMap<uint32_t, RHIShaderSpecializationValue>& specializationConstants = {}) :
        ShaderProgram(device, name)
    {
        AddShaderStage(RHIShaderStage::eCompute, path);
        InitBuiltIn(specializationConstants);
    }
};

class RayTracingFileSP : public ShaderProgram
{
public:
    RayTracingFileSP(RenderDevice*                                          device,
                     NameID                                                 name,
                     const HeapVector<StageFile>&                           modules,
                     bool                                                   allowInvocationReorder = true,
                     const HashMap<uint32_t, RHIShaderSpecializationValue>& constants              = {}) :
        ShaderProgram(device, name)
    {
        m_allowInvocationReorder = allowInvocationReorder;
        for (const StageFile& module : modules)
        {
            AddShaderStage(module.stage, module.path);
        }
        InitBuiltIn(constants);
    }
};

class HybridGraphicsSP : public ShaderProgram
{
public:
    HybridGraphicsSP(RenderDevice*                                          device,
                     NameID                                                 name,
                     const char*                                            vertex,
                     const char*                                            fragment,
                     const HashMap<uint32_t, RHIShaderSpecializationValue>& specializationConstants = {}) :
        ShaderProgram(device, name)
    {
        AddShaderStage(RHIShaderStage::eVertex, vertex);
        AddShaderStage(RHIShaderStage::eFragment, fragment);
        InitBuiltIn(specializationConstants);
    }
};

class GBufferSP : public ShaderProgram
{
public:
    explicit GBufferSP(RenderDevice* pRenderDevice) : ShaderProgram(pRenderDevice, "GBufferSP")
    {
        AddShaderStage(RHIShaderStage::eVertex, "SceneRenderer/offscreen.vert.spv");
        AddShaderStage(RHIShaderStage::eFragment, "SceneRenderer/offscreen.frag.spv");
        InitBuiltIn();
    }

    struct PushConstantsData
    {
        uint32_t nodeIndex;
        uint32_t materialIndex;
    };
};

class DeferredLightingSP : public ShaderProgram
{
public:
    explicit DeferredLightingSP(RenderDevice* pRenderDevice, bool capture = false) :
        ShaderProgram(pRenderDevice, capture ? "DeferredLightingCaptureSP" : "DeferredLightingSP")
    {
        AddShaderStage(RHIShaderStage::eVertex, "SceneRenderer/deferred.vert.spv");
        AddShaderStage(RHIShaderStage::eFragment,
                       capture ? "SceneRenderer/deferred_capture.frag.spv" : "SceneRenderer/deferred.frag.spv");
        InitBuiltIn();
    }
};

class ForwardFullscreenSP : public ShaderProgram
{
public:
    explicit ForwardFullscreenSP(RenderDevice* device, bool toneMap) :
        ShaderProgram(device, toneMap ? "ForwardToneMapSP" : "ForwardBackgroundSP")
    {
        AddShaderStage(RHIShaderStage::eVertex, "SceneRenderer/deferred.vert.spv");
        AddShaderStage(RHIShaderStage::eFragment,
                       toneMap ? "SceneRenderer/forward_tonemap.frag.spv" : "SceneRenderer/forward_background.frag.spv");
        InitBuiltIn();
    }
};

class ForwardScatterSP : public ShaderProgram
{
public:
    explicit ForwardScatterSP(RenderDevice* device, bool voxelGI = false) :
        ShaderProgram(device, voxelGI ? "ForwardScatterVoxelGISP" : "ForwardScatterSP")
    {
        AddShaderStage(RHIShaderStage::eVertex, "SceneRenderer/offscreen.vert.spv");
        AddShaderStage(RHIShaderStage::eFragment,
                       voxelGI ? "SceneRenderer/forward_scatter_voxel.frag.spv" : "SceneRenderer/forward_scatter.frag.spv");
        InitBuiltIn();
    }
};

class SceneShadowSP : public ShaderProgram
{
public:
    explicit SceneShadowSP(RenderDevice* device) : ShaderProgram(device, "SceneShadowSP")
    {
        AddShaderStage(RHIShaderStage::eVertex, "ShadowMapping/scene_shadow.vert.spv");
        AddShaderStage(RHIShaderStage::eFragment, "ShadowMapping/scene_shadow.frag.spv");
        InitBuiltIn();
    }
};

class LightMarkerSP : public ShaderProgram
{
public:
    explicit LightMarkerSP(RenderDevice* device) : ShaderProgram(device, "LightMarkerSP")
    {
        AddShaderStage(RHIShaderStage::eVertex, "SceneRenderer/light_marker.vert.spv");
        AddShaderStage(RHIShaderStage::eFragment, "SceneRenderer/light_marker.frag.spv");
        InitBuiltIn();
    }
};

class EnvMapIrradianceSP : public ShaderProgram
{
public:
    explicit EnvMapIrradianceSP(RenderDevice* pRenderDevice) : ShaderProgram(pRenderDevice, "EnvMapIrradianceSP")
    {
        AddShaderStage(RHIShaderStage::eVertex, "Environment/filtercube.vert.spv");
        AddShaderStage(RHIShaderStage::eFragment, "Environment/irradiancecube.frag.spv");
        InitBuiltIn();
    }
};

class EnvMapPrefilteredSP : public ShaderProgram
{
public:
    explicit EnvMapPrefilteredSP(RenderDevice* pRenderDevice) : ShaderProgram(pRenderDevice, "EnvMapPrefilteredSP")
    {
        AddShaderStage(RHIShaderStage::eVertex, "Environment/filtercube.vert.spv");
        AddShaderStage(RHIShaderStage::eFragment, "Environment/prefilterenvmap.frag.spv");
        InitBuiltIn();
    }
};

class SkyboxRenderSP : public ShaderProgram
{
public:
    explicit SkyboxRenderSP(RenderDevice* pRenderDevice) : ShaderProgram(pRenderDevice, "SkyboxRenderSP")
    {
        AddShaderStage(RHIShaderStage::eVertex, "SceneRenderer/deferred.vert.spv");
        AddShaderStage(RHIShaderStage::eFragment, "Environment/skybox.frag.spv");
        InitBuiltIn();
    }
};

class EnvMapBRDFLutGenSP : public ShaderProgram
{
public:
    explicit EnvMapBRDFLutGenSP(RenderDevice* pRenderDevice) : ShaderProgram(pRenderDevice, "EnvMapBRDFLutGenSP")
    {
        AddShaderStage(RHIShaderStage::eVertex, "Environment/genbrdflut.vert.spv");
        AddShaderStage(RHIShaderStage::eFragment, "Environment/genbrdflut.frag.spv");
        InitBuiltIn();
    }
};

class VoxelizationCompSP : public ShaderProgram
{
public:
    explicit VoxelizationCompSP(RenderDevice* pRenderDevice) : ShaderProgram(pRenderDevice, "VoxelizationCompSP")
    {
        AddShaderStage(RHIShaderStage::eCompute, "VoxelGI/voxelization.comp.spv");
        InitBuiltIn();
    }

    struct SceneInfo
    {
        Vec4 aabbMin;
        Vec4 aabbMax;
    };
};

class ResetDrawIndirectSP : public ShaderProgram
{
public:
    explicit ResetDrawIndirectSP(RenderDevice* pRenderDevice) : ShaderProgram(pRenderDevice, "ResetDrawIndirectSP")
    {
        AddShaderStage(RHIShaderStage::eCompute, "VoxelGI/reset_draw_indirect.comp.spv");
        InitBuiltIn();
    }
};

class ResetComputeIndirectSP : public ShaderProgram
{
public:
    explicit ResetComputeIndirectSP(RenderDevice* pRenderDevice) : ShaderProgram(pRenderDevice, "ResetComputeIndirectSP")
    {
        AddShaderStage(RHIShaderStage::eCompute, "VoxelGI/reset_compute_indirect.comp.spv");
        InitBuiltIn();
    }
};

class ResetVoxelTextureSP : public ShaderProgram
{
public:
    explicit ResetVoxelTextureSP(RenderDevice* pRenderDevice) : ShaderProgram(pRenderDevice, "ResetVoxelTextureSP")
    {
        AddShaderStage(RHIShaderStage::eCompute, "VoxelGI/reset_voxel_texture.comp.spv");
        InitBuiltIn();
    }
};

class VoxelPreDrawSP : public ShaderProgram
{
public:
    explicit VoxelPreDrawSP(RenderDevice*                                          pRenderDevice,
                            const HashMap<uint32_t, RHIShaderSpecializationValue>& specializationConstants = {}) :
        ShaderProgram(pRenderDevice, "VoxelPreDrawSP")
    {
        AddShaderStage(RHIShaderStage::eCompute, "VoxelGI/voxel_pre_draw.comp.spv");
        InitBuiltIn(specializationConstants);
    }
};

class VoxelDrawSP2 : public ShaderProgram
{
public:
    explicit VoxelDrawSP2(RenderDevice* pRenderDevice) : ShaderProgram(pRenderDevice, "VoxelDrawSP2")
    {
        AddShaderStage(RHIShaderStage::eVertex, "VoxelGI/voxel_vis.vert.spv");
        AddShaderStage(RHIShaderStage::eFragment, "VoxelGI/voxel_vis.frag.spv");
        InitBuiltIn();
    }

    struct TransformData
    {
        Mat4 modelMatrix;
        Mat4 viewMatrix;
        Mat4 projMatrix;
    };
};

class ShaderProgramManager
{
public:
    static ShaderProgramManager& GetInstance()
    {
        static ShaderProgramManager instance;
        return instance;
    }

    ShaderProgram* CreateShaderProgram(RenderDevice* pRenderDevice, NameID name);

    void Destroy();

    void BuildShaderPrograms(RenderDevice* pRenderDevice);

    // Takes ownership; integrations may register programs without coupling ZenCore to them.
    void StoreProgram(ShaderProgram* program);

    // Also compiles the compute pipeline during renderer initialization. Register it behind the
    // same capability gate as any other program, so unsupported programs are never warmed.
    void StoreWarmedComputeProgram(ShaderProgram* program);

    ShaderProgram* RequestShaderProgram(NameID name)
    {
        return m_programCache.contains(name) ? m_programCache[name] : nullptr;
    }

    // Programs registered for this device; capability-gated programs are absent when unsupported.
    const HashMap<NameID, ShaderProgram*>& GetPrograms() const
    {
        return m_programCache;
    }

    const HeapVector<NameID>& GetInitializationWarmups() const
    {
        return m_initializationWarmups;
    }

private:
    void RegisterBuiltInPrograms(RenderDevice* pRenderDevice);
    ShaderProgramManager()
    {
        m_programCache = {};
    }

    HashMap<NameID, ShaderProgram*> m_programCache;
    HeapVector<NameID>              m_initializationWarmups;
};
} // namespace zen::rc
