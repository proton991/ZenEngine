#include "ZenRayDenoiser/RayDenoiser.h"
#include "ZenRender/RDG/RenderGraph.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "ZenRHI/RHIShaderUtil.h"
#include "ZenFoundation/Utils/Errors.h"
#include "PrepareDiffuse.h"
#include "PrepareCombined.h"
#include "PrepareSeparate.h"
#include <NRD.h>
#include <spirv_reflect.h>
#include <algorithm>
#include <cmath>

namespace zen
{
namespace
{
using namespace rc;
using Resource                         = nrd::ResourceType;
constexpr nrd::Identifier kSpecularIdentifier = 2;
constexpr nrd::Identifier kIdentifiers[]      = {1, kSpecularIdentifier};
constexpr uint32_t        kResourceSet = 2;
static_assert(NRD_VERSION_MAJOR == 4 && NRD_VERSION_MINOR == 18 && NRD_VERSION_BUILD == 0);
static_assert(ReblurSettings::kMaxFrames == nrd::REBLUR_MAX_HISTORY_FRAME_NUM);

DataFormat Format(nrd::Format value)
{
    DataFormat format = DataFormat::eUndefined;
    switch (value)
    {
        case nrd::Format::R8_UNORM: format = DataFormat::eR8UNORM; break;
        case nrd::Format::R8_UINT: format = DataFormat::eR8UInt; break;
        case nrd::Format::RG8_UNORM: format = DataFormat::eR8G8UNORM; break;
        case nrd::Format::R16_SFLOAT: format = DataFormat::eR16SFloat; break;
        case nrd::Format::R16_UINT: format = DataFormat::eR16UInt; break;
        case nrd::Format::R32_UINT: format = DataFormat::eR32UInt; break;
        case nrd::Format::R32_SFLOAT: format = DataFormat::eR32SFloat; break;
        case nrd::Format::RGBA16_SFLOAT: format = DataFormat::eR16G16B16A16SFloat; break;
        case nrd::Format::R10_G10_B10_A2_UNORM: format = DataFormat::eA2B10G10R10UNORM; break;
        default: break;
    }
    return format;
}

TextureFormat Texture(uint32_t width, uint32_t height, DataFormat format, uint32_t divisor = 1)
{
    TextureFormat texture{};
    texture.dimension = TextureDimension::e2D;
    texture.width     = (width + divisor - 1) / divisor;
    texture.height    = (height + divisor - 1) / divisor;
    texture.depth     = 1;
    texture.format    = format;
    return texture;
}

RDGTexture Scratch(RDGResourceManager& resources, const TextureFormat& texture, NameID name, bool clear = false)
{
    RDGTextureDesc desc;
    desc.name      = name;
    desc.texFormat = texture;
    desc.usageFlags.SetFlags(RHITextureUsageFlagBits::eSampled, RHITextureUsageFlagBits::eStorage);
    if (clear)
    {
        desc.usageFlags.SetFlag(RHITextureUsageFlagBits::eTransferDst);
    }
    return resources.CreateTexture(desc);
}

bool IsClear(const nrd::DispatchDesc& dispatch)
{
    return dispatch.resourcesNum == 1 && dispatch.resources[0].descriptorType == nrd::DescriptorType::STORAGE_TEXTURE;
}

RHIShader* CreateCompute(RenderDevice& device, const std::string& name, std::span<const uint8_t> bytes, bool writesOnly)
{
    RHIShaderCreateInfo info{};
    info.name  = name;
    info.spirv = MakeRefCountPtr<RHIShaderGroupSPIRV>();
    // NRD puts images in set zero. ZenRHI reserves zero for the bindless
    // heap, so relocate the images in the shader itself before reflection.
    spv_reflect::ShaderModule      module(bytes.size(), bytes.data());
    const SpvReflectDescriptorSet* images =
        module.GetResult() == SPV_REFLECT_RESULT_SUCCESS ? module.GetDescriptorSet(0) : nullptr;
    const bool moved = images && module.ChangeDescriptorSetNumber(images, kResourceSet) == SPV_REFLECT_RESULT_SUCCESS;
    if (moved)
    {
        info.spirv->SetStageSPIRV(RHIShaderStage::eCompute,
                                  {reinterpret_cast<const uint8_t*>(module.GetCode()), module.GetCodeSize()});
    }
    info.stageFlags.SetFlag(RHIShaderStageToFlagBits(RHIShaderStage::eCompute));
    RHIShaderGroupInfo reflection;
    RHIShader*         shader = nullptr;
    if (moved && RHIShaderUtil::ReflectShaderGroupInfo(info.spirv, device.GetGPUInfo().maxBoundDescriptorSets, reflection))
    {
        // ShaderMake strips names. Bind by register, preserving reflected access and block sizes.
        for (uint32_t set = 0; set < reflection.SRDTable.size(); ++set)
        {
            for (RHIShaderResourceDescriptor& descriptor : reflection.SRDTable[set])
            {
                descriptor.name = fmt::format("nrd_{}_{}", set == kResourceSet ? 0u : set, descriptor.binding);
                // DXC reflects RWTexture2D as read/write, even for the pack and
                // clear kernels that only store. All other passes stay conservative.
                if (writesOnly && descriptor.type == RHIShaderResourceType::eImage)
                {
                    descriptor.readable = false;
                }
            }
        }
        info.reflection = std::move(reflection);
        shader          = device.GetRHI().CreateShader(info);
    }
    if (!shader)
    {
        ZEN_LOG_ERROR("Cannot create REBLUR shader '{}'", name);
    }
    return shader;
}

nrd::ReblurSettings MakeReblurSettings(const ReblurSettings& controls, bool joint)
{
    nrd::ReblurSettings settings{};
    settings.maxAccumulatedFrameNum = controls.historyFrames;
    settings.maxStabilizedFrameNum  = controls.stabilizationFrames;
    // Keep the SDK repair window shorter than fast history even at one frame.
    settings.maxFastAccumulatedFrameNum = std::min(settings.maxFastAccumulatedFrameNum, settings.maxAccumulatedFrameNum);
    settings.historyFixFrameNum         = std::min(settings.historyFixFrameNum, settings.maxFastAccumulatedFrameNum - 1u);
    settings.responsiveAccumulationSettings.minAccumulatedFrameNum =
        std::min(settings.responsiveAccumulationSettings.minAccumulatedFrameNum, settings.historyFixFrameNum);
    settings.maxBlurRadius             = controls.blurRadius;
    settings.minBlurRadius             = std::min(settings.minBlurRadius, settings.maxBlurRadius);
    settings.diffusePrepassBlurRadius  = controls.diffusePrepassRadius;
    settings.specularPrepassBlurRadius = controls.specularPrepassRadius;
    settings.enableAntiFirefly         = controls.antiFirefly;
    // Prepare uses both material bits for all guide layouts. The SDK
    // defaults admit history from every material, including backfaces.
    settings.minMaterialForDiffuse  = 0.0f;
    settings.minMaterialForSpecular = 0.0f;
    // The joint normal is pulled toward the plane on broad lobes.
    // Keep its repair taps nearby so they stay on thin features.
    if (joint)
    {
        settings.historyFixBasePixelStride      = 3;
        settings.historyFixAlternatePixelStride = settings.historyFixBasePixelStride;
        settings.lobeAngleFraction              = 0.25f;
    }
    // ResolveEdge weights each tap by its own history length.
    settings.returnHistoryLengthInsteadOfOcclusion = true;
    return settings;
}

struct PackConstants
{
    float    viewDepth[4];
    float    hitParams[3];
    float    metersPerUnit;
    float    motionBias[2];
    uint32_t edgeRings;
    float    meanHistoryAge;
    float    viewOrigin[4];
    float    previousViewOrigin[4];
};
static_assert(sizeof(PackConstants) == 80);

struct Resources
{
    RDGTexture             user[static_cast<uint32_t>(Resource::MAX_NUM)]{};
    RDGTexture             specularGuide{};
    RDGTexture             specularMotion{};
    RDGTexture             footprint{};
    HeapVector<RDGTexture> history;
    HeapVector<RDGTexture> scratch;

    RDGTexture& operator[](Resource type)
    {
        return user[static_cast<uint32_t>(type)];
    }

    RDGTexture Get(const nrd::ResourceDesc& resource, nrd::Identifier id) const
    {
        return resource.type == Resource::IN_MV && id == kSpecularIdentifier               ? specularMotion
             : resource.type == Resource::IN_NORMAL_ROUGHNESS && id == kSpecularIdentifier ? specularGuide
             : resource.type == Resource::PERMANENT_POOL                                   ? history[resource.indexInPool]
             : resource.type == Resource::TRANSIENT_POOL ? scratch[resource.indexInPool]
                                                         : user[static_cast<uint32_t>(resource.type)];
    }
};
} // namespace

// NRD owns dispatch descriptions until its next update. RDG copies constants and
// retains the bound resources when the pass is declared, including on threaded RHI.
struct RayDenoiser::State
{
    rc::RenderDevice&        device;
    uint32_t                 width;
    uint32_t                 height;
    bool                     specular;
    bool                     separateGuide;
    nrd::Instance*           instance{};
    const nrd::InstanceDesc* desc{};
    const nrd::DispatchDesc* dispatches{};
    uint32_t                 dispatchCount{};
    HeapVector<RHITexture*>  history;
    HeapVector<RHIShader*>   pipelines;
    RHISampler*              samplers[2]{};
    RHIShader*               pack{};
    PackConstants            constants{};
    nrd::CommonSettings      common{};
    uint64_t                 lightingRevision{};
    uint32_t                 frameIndex{};
    bool                     recorded{};

    State(rc::RenderDevice& owner, const DenoiserFrame& frame) :
        device(owner),
        width(frame.width),
        height(frame.height),
        specular(frame.specular),
        separateGuide(frame.separateSpecularGuide)
    {}
    ~State()
    {
        for (RHITexture* texture : history)
        {
            device.DestroyTexture(texture);
        }
        for (RHIShader* shader : pipelines)
        {
            if (shader)
            {
                device.DeferReleaseResource(shader);
            }
        }
        if (pack)
        {
            device.DeferReleaseResource(pack);
        }
        if (instance)
        {
            nrd::DestroyInstance(*instance);
        }
    }

    bool Init();
    bool Update(const DenoiserFrame& frame);
    bool ValidateDispatch(const nrd::DispatchDesc& dispatch);
    void Pack(rc::RenderGraph& graph, Resources& images, const DenoiserInputs& inputs);
    void Dispatch(rc::RenderGraph& graph, const Resources& images, const nrd::DispatchDesc& dispatch);
};

bool RayDenoiser::State::Init()
{
    const nrd::LibraryDesc&         library = *nrd::GetLibraryDesc();
    const nrd::DenoiserDesc         methods[] = {
        {kIdentifiers[0], specular && !separateGuide ? nrd::Denoiser::REBLUR_DIFFUSE_SPECULAR : nrd::Denoiser::REBLUR_DIFFUSE},
        {kIdentifiers[1], nrd::Denoiser::REBLUR_SPECULAR}};
    const nrd::InstanceCreationDesc create{{}, methods, separateGuide ? 2u : 1u};
    bool                            ok = library.normalEncoding == nrd::NormalEncoding::R10_G10_B10_A2_UNORM
                                      && library.roughnessEncoding == nrd::RoughnessEncoding::LINEAR
                                      && nrd::CreateInstance(create, instance) == nrd::Result::SUCCESS;
    if (ok)
    {
        desc = nrd::GetInstanceDesc(*instance);
        pipelines.resize(desc->pipelinesNum);
        std::fill(pipelines.begin(), pipelines.end(), nullptr);
        RHISamplerCreateInfo sampler{};
        samplers[0]       = device.CreateSampler(sampler);
        sampler.magFilter = sampler.minFilter = RHISamplerFilter::eLinear;
        samplers[1]                           = device.CreateSampler(sampler);

        if (separateGuide)
        {
            pack = CreateCompute(device, "NRDPrepareSeparate", kPrepareSeparate, true);
        }
        else if (specular)
        {
            pack = CreateCompute(device, "NRDPrepareCombined", kPrepareCombined, true);
        }
        else
        {
            pack = CreateCompute(device, "NRDPrepareDiffuse", kPrepareDiffuse, true);
        }
        ok   = samplers[0] && samplers[1] && pack && desc->resourcesSpaceIndex == 0
            && desc->constantBufferAndSamplersSpaceIndex == 1 && desc->samplersNum == 2;
        for (uint32_t i = 0; ok && i < desc->samplersNum; ++i)
        {
            ok = desc->samplers[i] == nrd::Sampler::NEAREST_CLAMP || desc->samplers[i] == nrd::Sampler::LINEAR_CLAMP;
        }
        for (uint32_t i = 0; ok && i < desc->transientPoolSize; ++i)
        {
            ok = Format(desc->transientPool[i].format) != DataFormat::eUndefined && desc->transientPool[i].downsampleFactor;
        }
        for (uint32_t i = 0; ok && i < desc->permanentPoolSize; ++i)
        {
            const nrd::TextureDesc& info   = desc->permanentPool[i];
            const DataFormat        format = Format(info.format);
            ok                             = format != DataFormat::eUndefined && info.downsampleFactor;
            if (ok)
            {
                RHITexture* texture =
                    device.CreateTextureStorage(Texture(width, height, format, info.downsampleFactor),
                                                {.copyUsage = false, .memoryCategory = RHIGPUMemoryCategory::eGIHistory},
                                                NameID(fmt::format("REBLURHistory{}", i)));
                ok = texture != nullptr;
                if (ok)
                {
                    history.push_back(texture);
                }
            }
        }
    }
    return ok;
}

bool RayDenoiser::State::ValidateDispatch(const nrd::DispatchDesc& dispatch)
{
    bool valid = dispatch.pipelineIndex < pipelines.size()
              && device.GetGPUInfo().IsDispatchWithinLimits(dispatch.gridWidth, dispatch.gridHeight, 1);
    if (valid && !pipelines[dispatch.pipelineIndex])
    {
        const nrd::PipelineDesc&      pipeline = desc->pipelines[dispatch.pipelineIndex];
        const nrd::ComputeShaderDesc& shader   = pipeline.computeShaderSPIRV;
        valid = shader.bytecode && shader.size > 0 && shader.size % 4 == 0 && shader.size <= SIZE_MAX;
        if (valid)
        {
            pipelines[dispatch.pipelineIndex] = CreateCompute(
                device, fmt::format("REBLUR_{}_{}_{}", specular, separateGuide, dispatch.pipelineIndex),
                {static_cast<const uint8_t*>(shader.bytecode), static_cast<size_t>(shader.size)}, IsClear(dispatch));
            valid = pipelines[dispatch.pipelineIndex] != nullptr;
        }
    }
    if (valid && dispatch.constantBufferDataSize)
    {
        const uint32_t binding =
            nrd::GetLibraryDesc()->spirvBindingOffsets.constantBufferOffset + desc->constantBufferRegisterIndex;
        const RHIShaderResourceDescriptor* cb =
            pipelines[dispatch.pipelineIndex]->GetSRDByLocation(desc->constantBufferAndSamplersSpaceIndex, binding);
        valid = cb && dispatch.constantBufferData && cb->blockSize == dispatch.constantBufferDataSize;
        if (!valid)
        {
            ZEN_LOG_ERROR("NRD '{}' requires {} constant bytes, received {}", dispatch.name, cb ? cb->blockSize : 0,
                          dispatch.constantBufferDataSize);
        }
    }
    for (uint32_t i = 0; valid && i < dispatch.resourcesNum; ++i)
    {
        const nrd::ResourceDesc& r = dispatch.resources[i];
        switch (r.type)
        {
            case Resource::PERMANENT_POOL: valid = r.indexInPool < history.size(); break;
            case Resource::TRANSIENT_POOL: valid = r.indexInPool < desc->transientPoolSize; break;
            case Resource::IN_SPEC_CONFIDENCE:
            case Resource::IN_DIFF_CONFIDENCE:
            case Resource::IN_SPEC_RADIANCE_HITDIST:
            case Resource::OUT_SPEC_RADIANCE_HITDIST: valid = specular; break;
            case Resource::IN_VIEWZ:
            case Resource::IN_NORMAL_ROUGHNESS:
            case Resource::IN_MV:
            case Resource::IN_DIFF_RADIANCE_HITDIST:
            case Resource::OUT_DIFF_RADIANCE_HITDIST: break;
            default: valid = false; break;
        }
    }
    return valid;
}

bool RayDenoiser::State::Update(const DenoiserFrame& frame)
{
    const bool reset        = frame.reset || frameIndex == 0 || frame.lightingRevision != lightingRevision;
    lightingRevision        = frame.lightingRevision;
    common.accumulationMode = reset ? nrd::AccumulationMode::CLEAR_AND_RESTART : nrd::AccumulationMode::CONTINUE;
    common.frameIndex       = frameIndex;
    // REBLUR compensates virtual motion for frame rate. Capture readbacks
    // must not change that motion on a fixed-step replay.
    common.timeDeltaBetweenFrames       = frame.frameIntervalMs;
    common.isHistoryConfidenceAvailable = specular;
    const uint16_t extent[] = {static_cast<uint16_t>(width), static_cast<uint16_t>(height)};
    for (uint32_t i = 0; i < 2; ++i)
    {
        common.resourceSize[i] = common.resourceSizePrev[i] = common.rectSize[i] = common.rectSizePrev[i] = extent[i];
        // A projection offset moves the sample location in the opposite direction.
        // Prepare.hlsl converts raster motion to UV. Cancel its jitter delta only for NRD.
        const float sampleOffset   = -frame.rasterJitter[i];
        common.cameraJitterPrev[i] = reset ? sampleOffset : common.cameraJitter[i];
        common.cameraJitter[i]     = sampleOffset;
        common.motionVectorBias[i] = (common.cameraJitterPrev[i] - sampleOffset) / float(extent[i]);
        constants.motionBias[i]    = common.motionVectorBias[i];
    }

    // NRD reconstructs a positive-Y projection in meters. Both motion axes in
    // the receiver buffer already point from current to previous raster NDC.
    constants.metersPerUnit            = 1.0f / frame.worldUnitsPerMeter;
    const nrd::ReblurSettings settings = MakeReblurSettings(frame.settings, specular && !separateGuide);
    // ResolveEdge uses the orthogonal pixel steps (2,0) and (0,2).
    // The outermost corner is sqrt(8) pixels per ring from the center.
    constants.edgeRings      = std::min(4u, static_cast<uint32_t>(settings.maxBlurRadius / std::sqrt(8.0f)));
    constants.meanHistoryAge = 0.5f * static_cast<float>(settings.maxAccumulatedFrameNum);
    constants.hitParams[0]   = settings.hitDistanceParameters.A;
    constants.hitParams[1]   = settings.hitDistanceParameters.B;
    constants.hitParams[2]   = settings.hitDistanceParameters.C;
    for (uint32_t i = 0; i < 16; ++i)
    {
        common.worldToViewMatrixPrev[i] = common.worldToViewMatrix[i];
        common.viewToClipMatrixPrev[i]  = common.viewToClipMatrix[i];
        common.worldToViewMatrix[i]     = frame.view[i] * (i >= 12 && i < 15 ? constants.metersPerUnit : 1.0f);
        common.viewToClipMatrix[i]      = frame.projection[i] * (i % 4 == 1 ? -1.0f : 1.0f);
    }
    const bool perspective = frame.projection[15] == 0.0f;
    if (perspective)
    {
        common.viewToClipMatrix[14] *= constants.metersPerUnit;
    }
    else
    {
        for (uint32_t i = 0; i < 12; ++i)
        {
            common.viewToClipMatrix[i] *= frame.worldUnitsPerMeter;
        }
    }
    for (uint32_t i = 0; i < 4; ++i)
    {
        constants.viewDepth[i] = frame.view[4 * i + 2] * constants.metersPerUnit;
    }
    // Recover the eye from the rigid view transform in the receiver's world units.
    // An orthographic view has one direction to the camera for every receiver.
    std::copy_n(constants.viewOrigin, 4, constants.previousViewOrigin);
    for (uint32_t i = 0; i < 3; ++i)
    {
        const float* axis = frame.view.data() + 4 * i;
        constants.viewOrigin[i] =
            perspective ? -(axis[0] * frame.view[12] + axis[1] * frame.view[13] + axis[2] * frame.view[14]) : axis[2];
    }
    constants.viewOrigin[3] = perspective ? 1.0f : 0.0f;
    if (reset)
    {
        std::copy_n(constants.viewOrigin, 4, constants.previousViewOrigin);
        std::copy_n(common.worldToViewMatrix, 16, common.worldToViewMatrixPrev);
        std::copy_n(common.viewToClipMatrix, 16, common.viewToClipMatrixPrev);
    }
    const uint32_t count = separateGuide ? 2u : 1u;
    bool           ok    = nrd::SetCommonSettings(*instance, common) == nrd::Result::SUCCESS;
    for (uint32_t i = 0; ok && i < count; ++i)
    {
        nrd::ReblurSettings passSettings = settings;
        if (kIdentifiers[i] == kSpecularIdentifier)
        {
            // A freshly rejected reflection should not seed the new history
            // from across a highlight. Halve the default repair footprint.
            passSettings.historyFixBasePixelStride      = settings.historyFixBasePixelStride / 2;
            passSettings.historyFixAlternatePixelStride = passSettings.historyFixBasePixelStride;
        }
        ok = nrd::SetDenoiserSettings(*instance, kIdentifiers[i], &passSettings) == nrd::Result::SUCCESS;
    }
    ok = ok && nrd::GetComputeDispatches(*instance, kIdentifiers, count, dispatches, dispatchCount) == nrd::Result::SUCCESS
      && dispatchCount != 0;
    for (uint32_t i = 0; ok && i < dispatchCount; ++i)
    {
        ok = ValidateDispatch(dispatches[i]);
    }
    return ok;
}

void RayDenoiser::State::Pack(rc::RenderGraph& graph, Resources& images, const DenoiserInputs& inputs)
{
    rc::RDGResourceManager& resources = *graph.GetResourceManager();
    const TextureFormat     rgba      = Texture(width, height, DataFormat::eR16G16B16A16SFloat);
    images[Resource::IN_VIEWZ]        = Scratch(resources, Texture(width, height, DataFormat::eR32SFloat), "REBLURViewZ");
    // Two-channel screen motion lets the specular pass reject its own
    // reprojections without invalidating diffuse history on the same pixel.
    const TextureFormat motion                 = Texture(width, height, DataFormat::eR32G32SFloat);
    images[Resource::IN_MV]                    = Scratch(resources, motion, "REBLURMotion");
    const TextureFormat guide         = Texture(width, height, DataFormat::eA2B10G10R10UNORM);
    images[Resource::IN_NORMAL_ROUGHNESS]      = Scratch(resources, guide, "REBLURNormal");
    images[Resource::IN_DIFF_RADIANCE_HITDIST] = Scratch(resources, rgba, "REBLURDiffIn");
    rc::RDGComputePassDesc pass;
    pass.SetShader(pack);
    pass.SetPassTag("REBLURPrepare");
    pass.BindValue("nrd_0_0", constants);
    pass.BindSeparateTexture("nrd_0_1", inputs.position);
    pass.BindSeparateTexture("nrd_0_2", inputs.motion);
    pass.BindSeparateTexture("nrd_0_3", inputs.normal);
    pass.BindSeparateTexture("nrd_0_17", inputs.receiver);
    pass.BindSeparateTexture("nrd_0_4", inputs.material);
    pass.BindSeparateTexture("nrd_0_5", inputs.sky);
    pass.BindSeparateTexture("nrd_0_6", inputs.bounce);
    constexpr rc::RDGContentGuarantee full = rc::RDGContentGuarantee::eFullWrite;
    if (specular)
    {
        images[Resource::IN_SPEC_RADIANCE_HITDIST] = Scratch(resources, rgba, "REBLURSpecIn");
        pass.BindSeparateTexture("nrd_0_7", inputs.specular);
        pass.BindStorageImage("nrd_0_8", images[Resource::IN_SPEC_RADIANCE_HITDIST], full);
        // REBLUR enables both confidence inputs together. The diffuse
        // estimator keeps its default confidence at every pixel.
        images[Resource::IN_SPEC_CONFIDENCE] =
            Scratch(resources, Texture(width, height, DataFormat::eR8UNORM), "REBLURSpecConfidence");
        images[Resource::IN_DIFF_CONFIDENCE] = Scratch(resources, Texture(1, 1, DataFormat::eR8UNORM), "REBLURDiffConfidence");
        pass.BindStorageImage("nrd_0_15", images[Resource::IN_SPEC_CONFIDENCE], full);
        pass.BindStorageImage("nrd_0_16", images[Resource::IN_DIFF_CONFIDENCE], full);
    }
    images.footprint = Scratch(resources, Texture(width, height, DataFormat::eR8UInt), "REBLURFootprint");
    pass.BindStorageImage("nrd_0_18", images.footprint, full);
    pass.BindStorageImage("nrd_0_9", images[Resource::IN_DIFF_RADIANCE_HITDIST], full);
    pass.BindStorageImage("nrd_0_10", images[Resource::IN_VIEWZ], full);
    pass.BindStorageImage("nrd_0_11", images[Resource::IN_NORMAL_ROUGHNESS], full);
    pass.BindStorageImage("nrd_0_12", images[Resource::IN_MV], full);
    if (separateGuide)
    {
        images.specularMotion = Scratch(resources, motion, "REBLURSpecMotion");
        pass.BindStorageImage("nrd_0_19", images.specularMotion, full);
        images.specularGuide = Scratch(resources, guide, "REBLURSpecularNormal");
        pass.BindSeparateTexture("nrd_0_13", inputs.albedo);
        pass.BindStorageImage("nrd_0_14", images.specularGuide, full);
    }
    graph.AddComputePass(std::move(pass))
        .RecordPassCommands(
            [x = (width + 7) / 8, y = (height + 7) / 8](rc::RDGPassCmdEncoder& encoder) { encoder.Dispatch(x, y, 1); });
}

void RayDenoiser::State::Dispatch(rc::RenderGraph& graph, const Resources& images, const nrd::DispatchDesc& dispatch)
{
    RHIShader*                      shader       = pipelines[dispatch.pipelineIndex];
    const nrd::SPIRVBindingOffsets& offsets      = nrd::GetLibraryDesc()->spirvBindingOffsets;
    const uint32_t                  constantsSet = desc->constantBufferAndSamplersSpaceIndex;
    rc::RDGComputePassDesc          pass;
    pass.SetShader(shader);
    pass.SetPassTag(NameID(dispatch.name));
    if (dispatch.constantBufferDataSize)
    {
        const RHIShaderResourceDescriptor* cb =
            shader->GetSRDByLocation(constantsSet, offsets.constantBufferOffset + desc->constantBufferRegisterIndex);
        pass.BindValue(cb->name, dispatch.constantBufferData, dispatch.constantBufferDataSize);
    }
    for (uint32_t i = 0; i < desc->samplersNum; ++i)
    {
        const RHIShaderResourceDescriptor* sampler =
            shader->GetSRDByLocation(constantsSet, offsets.samplerOffset + desc->samplersBaseRegisterIndex + i);
        if (sampler)
        {
            pass.BindSampler(sampler->name, samplers[static_cast<uint32_t>(desc->samplers[i])]);
        }
    }
    uint32_t srv = offsets.textureOffset + desc->resourcesBaseRegisterIndex;
    uint32_t uav = offsets.storageTextureAndBufferOffset + desc->resourcesBaseRegisterIndex;
    for (uint32_t i = 0; i < dispatch.resourcesNum; ++i)
    {
        const nrd::ResourceDesc&           resource = dispatch.resources[i];
        const bool                         storage  = resource.descriptorType == nrd::DescriptorType::STORAGE_TEXTURE;
        const RHIShaderResourceDescriptor* binding  = shader->GetSRDByLocation(kResourceSet, storage ? uav++ : srv++);
        // Some permutations optimize out optional slots. Register numbers stay fixed.
        if (binding)
        {
            const rc::RDGTexture texture = images.Get(resource, dispatch.identifier);
            if (storage)
            {
                const bool clear = IsClear(dispatch);
                pass.BindStorageImage(binding->name, texture,
                                      clear ? rc::RDGContentGuarantee::eFullWrite : rc::RDGContentGuarantee::eNone);
            }
            else
            {
                pass.BindSeparateTexture(binding->name, texture);
            }
        }
    }
    graph.AddComputePass(std::move(pass))
        .RecordPassCommands(
            [x = dispatch.gridWidth, y = dispatch.gridHeight](rc::RDGPassCmdEncoder& encoder) { encoder.Dispatch(x, y, 1); });
}

RayDenoiser::RayDenoiser()  = default;
RayDenoiser::~RayDenoiser() = default;

bool RayDenoiser::Prepare(rc::RenderDevice& device, const DenoiserFrame& frame)
{
    bool ok = frame.width && frame.height && frame.width <= UINT16_MAX && frame.height <= UINT16_MAX
           && frame.frameIntervalMs >= 0.0f && std::isfinite(frame.frameIntervalMs) && frame.worldUnitsPerMeter > 0
           && std::isfinite(frame.worldUnitsPerMeter) && std::abs(frame.rasterJitter[0]) <= 0.5f
           && std::abs(frame.rasterJitter[1]) <= 0.5f && device.GetGPUInfo().supportStorageImageWithoutFormat
           && frame.settings.IsValid() && (!frame.separateSpecularGuide || frame.specular);
    if (ok
        && (!m_state || &device != &m_state->device || frame.width != m_state->width || frame.height != m_state->height
            || frame.specular != m_state->specular || frame.separateSpecularGuide != m_state->separateGuide
            || m_state->dispatches))
    {
        Reset();
        m_state = MakeUnique<State>(device, frame);
        ok      = m_state->Init();
    }
    ok = ok && m_state->Update(frame);
    if (!ok)
    {
        ZEN_LOG_ERROR("REBLUR unavailable for this view. Using raw per-pixel lighting.");
        Reset();
    }
    return ok;
}

DenoiserOutputs RayDenoiser::Record(rc::RenderGraph& graph, const DenoiserInputs& inputs)
{
    State&                  state     = *m_state;
    rc::RDGResourceManager& resources = *graph.GetResourceManager();
    Resources               images;
    const bool              continuing = state.common.accumulationMode == nrd::AccumulationMode::CONTINUE;
    for (RHITexture* texture : state.history)
    {
        images.history.push_back(resources.ImportTexture(texture, continuing ? rc::RDGImportContents::ePreserve
                                                                             : rc::RDGImportContents::eUndefined));
    }
    const TextureFormat rgba                    = Texture(state.width, state.height, DataFormat::eR16G16B16A16SFloat);
    images[Resource::OUT_DIFF_RADIANCE_HITDIST] = Scratch(resources, rgba, "REBLURDiffOut", true);
    if (state.specular)
    {
        images[Resource::OUT_SPEC_RADIANCE_HITDIST] = Scratch(resources, rgba, "REBLURSpecOut", true);
    }
    for (uint32_t i = 0; i < state.desc->transientPoolSize; ++i)
    {
        const nrd::TextureDesc& info = state.desc->transientPool[i];
        images.scratch.push_back(Scratch(resources,
                                         Texture(state.width, state.height, Format(info.format), info.downsampleFactor),
                                         NameID(fmt::format("REBLURTemp{}", i)), true));
    }
    // REBLUR skips sky tiles. Its own reset dispatches initialize the pools on
    // a restart. On later frames transient allocations can alias unrelated data.
    if (continuing)
    {
        rc::RDGTransferPassCmdRecorder clear = graph.AddTransferPass("REBLURInitializeScratch");
        clear.ClearTexture(images[Resource::OUT_DIFF_RADIANCE_HITDIST], Color(0.f));
        if (state.specular)
        {
            clear.ClearTexture(images[Resource::OUT_SPEC_RADIANCE_HITDIST], Color(0.f));
        }
        for (rc::RDGTexture texture : images.scratch)
        {
            clear.ClearTexture(texture, Color(0.f));
        }
    }
    state.Pack(graph, images, inputs);
    for (uint32_t i = 0; i < state.dispatchCount; ++i)
    {
        const nrd::DispatchDesc& dispatch = state.dispatches[i];
        // The SDK also lists writable IN_MV among reset clears. Pack already wrote it.
        if (!IsClear(dispatch) || dispatch.resources[0].type != Resource::IN_MV)
        {
            state.Dispatch(graph, images, dispatch);
        }
    }
    state.recorded = true;
    return {images[Resource::OUT_DIFF_RADIANCE_HITDIST], images[Resource::OUT_SPEC_RADIANCE_HITDIST], images.footprint,
            images[Resource::IN_SPEC_RADIANCE_HITDIST], images[Resource::IN_SPEC_CONFIDENCE]};
}

void RayDenoiser::FinishFrame(bool submitted)
{
    if (m_state)
    {
        if (submitted && m_state->recorded)
        {
            ++m_state->frameIndex;
        }
        else
        {
            // GetComputeDispatches advances NRD's internal ping-pong state.
            // Restart both history sides before reuse, keeping the shaders
            // and allocations made by a pipeline precache recording.
            m_state->frameIndex = 0;
        }
        m_state->dispatches = nullptr;
        m_state->recorded   = false;
    }
}

void RayDenoiser::Reset()
{
    m_state.Reset();
}
} // namespace zen
