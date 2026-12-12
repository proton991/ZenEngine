#include "Graphics/RenderCore/V2/RenderGraph/RenderGraph.h"
#include "Graphics/RenderCore/V2/RenderGraph/RDGDebugSnapshot.h"
#include "ZenRHI/RHICommon.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "ZenRHI/RHICommandList.h"
#include "Graphics/RenderCore/V2/RenderGraph/RDGDefs.h"
#include "Graphics/RenderCore/V2/RenderGraph/RDGPassCompiler.h"
#include "ZenFoundation/Templates/SmallVector.h"
#include "Utils/Errors.h"

#include <algorithm>
#include <bit>
#include <functional>
#include <limits>
#include <queue>
#include <type_traits>
#include <unordered_set>

namespace zen::rc
{
namespace
{
bool ValidContentGuarantee(const RHIShaderResourceDescriptor& descriptor, RDGContentGuarantee contents)
{
    const bool buffer = descriptor.type == RHIShaderResourceType::eStorageBuffer;

    bool valid        = false;

    switch (contents)
    {
        case RDGContentGuarantee::eNone: valid = descriptor.readable || descriptor.writable; break;
        case RDGContentGuarantee::eDiscard:
        case RDGContentGuarantee::eFullWrite: valid = descriptor.writable; break;
        case RDGContentGuarantee::eProducedElements: valid = buffer && descriptor.writable; break;
        case RDGContentGuarantee::eConsumeProducedElements:
            valid = buffer && descriptor.readable && !descriptor.writable;
            break;
    }

    return valid;
}

RDGContentEffect BindingEffect(const RHIShaderResourceDescriptor& descriptor, RDGContentGuarantee contents)
{
    RDGContentEffect effect = !descriptor.writable ? RDGContentEffect::eRead
                            : descriptor.readable  ? RDGContentEffect::eReadWrite
                                                   : RDGContentEffect::eWrite;

    switch (contents)
    {
        case RDGContentGuarantee::eDiscard: effect = RDGContentEffect::eDiscardWrite; break;
        case RDGContentGuarantee::eFullWrite: effect = RDGContentEffect::eFullWrite; break;
        case RDGContentGuarantee::eProducedElements: effect = RDGContentEffect::eWriteProducedElements; break;
        case RDGContentGuarantee::eConsumeProducedElements: effect = RDGContentEffect::eReadProducedElements; break;
        case RDGContentGuarantee::eNone: break;
    }

    return effect;
}

RHIAccessMode BindingMode(const RHIShaderResourceDescriptor& descriptor)
{
    // Current RHI conservatively groups writes with read/write. Exact backend masks are Phase 4.
    return descriptor.writable ? RHIAccessMode::eReadWrite : RHIAccessMode::eRead;
}

// A partial clear preserves defined pixels outside the render area. It cannot
// initialize an otherwise undefined whole attachment, but it does not discard it.
RDGContentEffect AttachmentIntent(RHIRenderTargetLoadOp loadOp, bool fullWrite, bool fullCoverage)
{
    RDGContentEffect result{};

    if (loadOp == RHIRenderTargetLoadOp::eLoad)
    {
        result = RDGContentEffect::eReadWrite;
    }
    else if (loadOp == RHIRenderTargetLoadOp::eClear)
    {
        result = fullCoverage ? RDGContentEffect::eFullWrite : RDGContentEffect::eWrite;
    }
    else
    {
        result = fullWrite && fullCoverage ? RDGContentEffect::eFullWrite : RDGContentEffect::eDiscardWrite;
    }

    return result;
}

bool IsProducedElementIntent(RDGContentEffect intent)
{
    return intent == RDGContentEffect::eReadProducedElements || intent == RDGContentEffect::eWriteProducedElements;
}

static void IncludeContentStatus(RDGContentStatus& result, RDGContentStatus status)
{
    if (status == RDGContentStatus::eUndefined
        || (status == RDGContentStatus::eUnknown && result == RDGContentStatus::eDefined))
    {
        result = status;
    }
}

RDGContentStatus BufferContents(const RDGResourceContent& contents, uint64_t begin, uint64_t size)
{
    const uint64_t end      = begin + size;

    uint64_t cursor         = begin;

    RDGContentStatus result = RDGContentStatus::eDefined;

    for (const RDGBufferContentRange& range : contents.bufferRanges)
    {
        if (range.end <= cursor)
        {
            continue;
        }

        if (range.begin >= end)
        {
            break;
        }

        if (range.begin > cursor)
        {
            IncludeContentStatus(result, contents.status);
        }

        IncludeContentStatus(result, range.status);

        cursor = std::min(end, range.end);
    }

    if (cursor < end)
    {
        IncludeContentStatus(result, contents.status);
    }

    return result;
}

void SetBufferContents(RDGResourceContent& contents,
                       uint64_t            begin,
                       uint64_t            size,
                       uint64_t            bufferSize,
                       RDGContentStatus    status)
{
    const uint64_t end = begin + size;

    if (begin == 0 && size == bufferSize)
    {
        contents.status = status;

        contents.bufferRanges.clear();
    }
    else
    {
        HeapVector<RDGBufferContentRange> updated;

        updated.reserve(contents.bufferRanges.size() + 2);

        for (RDGBufferContentRange const& range : contents.bufferRanges)
        {
            if (range.end <= begin || range.begin >= end)
            {
                updated.push_back(range);
            }
            else
            {
                if (range.begin < begin)
                {
                    updated.push_back({range.begin, begin, range.status});
                }

                if (range.end > end)
                {
                    updated.push_back({end, range.end, range.status});
                }
            }
        }

        if (status != contents.status)
        {
            updated.push_back({begin, end, status});
        }

        std::sort(updated.begin(), updated.end(),
                  [](const RDGBufferContentRange& lhs, const RDGBufferContentRange& rhs) { return lhs.begin < rhs.begin; });

        contents.bufferRanges.clear();

        for (RDGBufferContentRange const& range : updated)
        {
            if (!contents.bufferRanges.empty() && contents.bufferRanges.back().end == range.begin
                && contents.bufferRanges.back().status == range.status)
            {
                contents.bufferRanges.back().end = range.end;
            }
            else
            {
                contents.bufferRanges.push_back(range);
            }
        }

        if (contents.bufferRanges.size() == 1 && contents.bufferRanges[0].begin == 0
            && contents.bufferRanges[0].end == bufferSize)
        {
            contents.status = contents.bufferRanges[0].status;

            contents.bufferRanges.clear();
        }
    }
}

RHIShaderResourceType LogicalBindingType(RDGBindingType type)
{
    RHIShaderResourceType result{};

    switch (type)
    {
        case RDGBindingType::eStorageBuffer: result = RHIShaderResourceType::eStorageBuffer; break;
        case RDGBindingType::eUniformBuffer: result = RHIShaderResourceType::eUniformBuffer; break;
        case RDGBindingType::eStorageImage: result = RHIShaderResourceType::eImage; break;
        default: result = RHIShaderResourceType::eSamplerWithTexture; break;
    }

    return result;
}

RHIFlags<RHIPipelineStageFlagBits> ShaderPipelineStages(RHIFlags<RHIShaderStageFlagBits> flags)
{
    RHIFlags<RHIPipelineStageFlagBits> stages;

    const std::pair<RHIShaderStageFlagBits, RHIPipelineStageFlagBits> mapping[] = {
        {RHIShaderStageFlagBits::eVertex, RHIPipelineStageFlagBits::eVertexShader},
        {RHIShaderStageFlagBits::eFragment, RHIPipelineStageFlagBits::eFragmentShader},
        {RHIShaderStageFlagBits::eTesselationControl, RHIPipelineStageFlagBits::eTessellationControlShader},
        {RHIShaderStageFlagBits::eTesselationEvaluation, RHIPipelineStageFlagBits::eTessellationEvaluationShader},
        {RHIShaderStageFlagBits::eGeometry, RHIPipelineStageFlagBits::eGeometryShader},
        {RHIShaderStageFlagBits::eCompute, RHIPipelineStageFlagBits::eComputeShader},
        {RHIShaderStageFlagBits::eRayGeneration, RHIPipelineStageFlagBits::eRayTracingShader},
        {RHIShaderStageFlagBits::eMiss, RHIPipelineStageFlagBits::eRayTracingShader},
        {RHIShaderStageFlagBits::eClosestHit, RHIPipelineStageFlagBits::eRayTracingShader},
        {RHIShaderStageFlagBits::eAnyHit, RHIPipelineStageFlagBits::eRayTracingShader},
        {RHIShaderStageFlagBits::eCallable, RHIPipelineStageFlagBits::eRayTracingShader},
    };

    for (const std::pair<RHIShaderStageFlagBits, RHIPipelineStageFlagBits>& stageMapping : mapping)
    {
        if (flags.HasFlag(stageMapping.first))
        {
            stages.SetFlag(stageMapping.second);
        }
    }

    return stages;
}

RHIFlags<RHIPipelineStageFlagBits> ResourceStages(const RDGPassNode*                 node,
                                                  RHIFlags<RHIPipelineStageFlagBits> usageStages,
                                                  RHIFlags<RHIPipelineStageFlagBits> shaderStages)
{
    int64_t stages = usageStages;

    if (stages & kRHIShaderPipelineStageMask)
    {
        // Older/custom shader metadata may omit reflection stages; restrict the fallback to
        // shader stages in this pass, never its attachments or indirect arguments.
        stages = (stages & ~kRHIShaderPipelineStageMask)
               | (shaderStages.IsEmpty() ? int64_t(node->selfStages) & kRHIShaderPipelineStageMask : int64_t(shaderStages));
    }

    if ((stages & int64_t(RHIPipelineStageFlagBits::eAccelerationStructureBuild)) && !shaderStages.IsEmpty())
    {
        stages = (stages & ~int64_t(RHIPipelineStageFlagBits::eAccelerationStructureBuild)) | int64_t(shaderStages);
    }
    return RHIFlags<RHIPipelineStageFlagBits>(stages);
}

// Memory scopes do not inherit the logical execution order of graphics stages.
static void IncludeMemoryStages(int64_t access, int64_t accesses, int64_t stages, int64_t& supported)
{
    if (access & accesses)
    {
        supported |= stages;
    }
}

int64_t MemoryStages(int64_t access, int64_t candidates)
{
    using Stage  = RHIPipelineStageFlagBits;

    using Access = RHIAccessFlagBits;

    if (candidates & int64_t(Stage::eAllCommands))
    {
        candidates |= kRHICommandPipelineStageMask;
    }

    if (candidates & int64_t(Stage::eAllGraphics))
    {
        candidates |= kRHIGraphicsPipelineStageMask;
    }

    int64_t supported = 0;

    IncludeMemoryStages(access, int64_t(Access::eIndirectCommandRead), int64_t(Stage::eDrawIndirect), supported);

    IncludeMemoryStages(access, int64_t(Access::eIndexRead) | int64_t(Access::eVertexAttributeRead),
                        int64_t(Stage::eVertexInput), supported);

    IncludeMemoryStages(access, int64_t(Access::eUniformRead) | int64_t(Access::eShaderWrite), kRHIShaderPipelineStageMask,
                        supported);
    IncludeMemoryStages(access, int64_t(Access::eShaderRead),
                        kRHIShaderPipelineStageMask | int64_t(Stage::eAccelerationStructureBuild), supported);

    IncludeMemoryStages(access, int64_t(Access::eInputAttachmentRead), int64_t(Stage::eFragmentShader), supported);

    IncludeMemoryStages(access, int64_t(Access::eColorAttachmentRead) | int64_t(Access::eColorAttachmentWrite),
                        int64_t(Stage::eColorAttachmentOutput), supported);

    IncludeMemoryStages(access, int64_t(Access::eDepthStencilAttachmentRead) | int64_t(Access::eDepthStencilAttachmentWrite),
                        int64_t(Stage::eEarlyFragmentTests) | int64_t(Stage::eLateFragmentTests), supported);

    IncludeMemoryStages(access, int64_t(Access::eTransferRead) | int64_t(Access::eTransferWrite), int64_t(Stage::eTransfer),
                        supported);

    IncludeMemoryStages(access, int64_t(Access::eHostRead) | int64_t(Access::eHostWrite), int64_t(Stage::eHost), supported);

    IncludeMemoryStages(access, int64_t(Access::eMemoryRead) | int64_t(Access::eMemoryWrite), ~int64_t(0), supported);

    IncludeMemoryStages(access, int64_t(Access::eAccelerationStructureRead),
                        kRHIShaderPipelineStageMask | int64_t(Stage::eAccelerationStructureBuild), supported);
    IncludeMemoryStages(access, int64_t(Access::eAccelerationStructureWrite), int64_t(Stage::eAccelerationStructureBuild),
                        supported);
    return candidates & kRHIIndividualPipelineStageMask & supported;
}

RDGWriterVisibility NewWriter(int64_t access, int64_t stages)
{
    using Access             = RHIAccessFlagBits;

    constexpr int64_t writes = int64_t(Access::eShaderWrite) | int64_t(Access::eColorAttachmentWrite)
                             | int64_t(Access::eDepthStencilAttachmentWrite) | int64_t(Access::eTransferWrite)
                             | int64_t(Access::eHostWrite) | int64_t(Access::eMemoryWrite)
                             | int64_t(Access::eAccelerationStructureWrite);

    RDGWriterVisibility writer{};

    writer.access    = access & writes;

    writer.hasWriter = !writer.access.IsEmpty();

    writer.stages    = MemoryStages(writer.access, stages);

    return writer;
}

template <typename Allocation>
RDGTextureResourceState InitialTextureState(const Allocation* resource, const ResourceStateTracker& tracker)
{
    RDGTextureResourceState returnValue{};

    if (!resource->hasInitialState)
    {
        returnValue = tracker.GetTextureState(resource->pTexture);
    }
    else
    {
        const RDGTextureImportState& initial = resource->initialTextureState;

        RDGTextureResourceState result{initial.accessMode, initial.usage, initial.stages};

        result.writer = NewWriter(RHITextureUsageToAccessFlagBits(initial.usage, initial.accessMode), initial.stages);

        returnValue   = result;
    }

    return returnValue;
}

template <typename Allocation>
RDGBufferResourceState InitialBufferState(const Allocation* resource, const ResourceStateTracker& tracker)
{
    RDGBufferResourceState returnValue{};

    if (!resource->hasInitialState)
    {
        returnValue = tracker.GetBufferState(resource->pBuffer);
    }
    else
    {
        const RDGBufferImportState& initial = resource->initialBufferState;

        RDGBufferResourceState result{initial.accessMode, initial.usage, initial.stages};

        const int64_t accesses = RHIBufferUsageToAccessFlagBits(initial.usage, initial.accessMode, initial.stages);

        result.writer          = NewWriter(accesses, initial.stages);

        returnValue            = result;
    }

    return returnValue;
}

bool NeedsVisibility(const RDGWriterVisibility& writer, const RDGAccess& next)
{
    bool needsVisibility = false;

    if (writer.hasWriter)
    {
        for (size_t bit = 0; bit < writer.visibleStages.size(); ++bit)
        {
            if ((int64_t(next.accessFlags) & (int64_t(1) << bit))
                && (MemoryStages(int64_t(1) << bit, next.pipelineStages) & ~writer.visibleStages[bit]))
            {
                needsVisibility = true;

                break;
            }
        }
    }

    return needsVisibility;
}

// Buffers and acceleration structures share hazard rules, but retain distinct state and APIs.
template <typename State> bool NeedsResourceBarrier(const State& previous, const RDGAccess& next)
{
    bool result{};

    // These resources have no layout transition. With no prior access there is nothing to synchronize;
    // unknown external reads are still diagnosed independently by metrics.
    if (previous.accessMode != RHIAccessMode::eNone)
    {
        result = previous.accessMode != RHIAccessMode::eRead || next.accessMode != RHIAccessMode::eRead
              || NeedsVisibility(previous.writer, next);
    }

    return result;
}

bool NeedsResourceBarrier(const RDGTextureResourceState& previous, const RDGAccess& next)
{
    const bool sameFinalState = next.finalStateOnly && previous.accessMode == next.accessMode
                             && previous.usage == next.textureUsage && previous.pipelineStages == next.pipelineStages;
    return !sameFinalState
        && (previous.accessMode != RHIAccessMode::eRead || next.accessMode != RHIAccessMode::eRead
            || RHITextureUsageToLayout(previous.usage) != RHITextureUsageToLayout(next.textureUsage)
            || NeedsVisibility(previous.writer, next));
}

void AdvanceVisibility(RDGWriterVisibility& writer,
                       const RDGAccess&     next,
                       int64_t              barrierDestinations,
                       bool                 layoutChanged = false)
{
    if (next.accessMode == RHIAccessMode::eReadWrite)
    {
        writer = NewWriter(next.accessFlags, next.pipelineStages);
    }
    else
    {
        if (layoutChanged)
        {
            // Layout transitions can write image memory. Their writes are automatically available,
            // but subsequent readers still need visibility in their own destination memory scopes.
            writer.hasWriter = true;

            writer.visibleStages.fill(0);
        }

        if (writer.hasWriter)
        {
            for (size_t bit = 0; bit < writer.visibleStages.size(); ++bit)
            {
                if (int64_t(next.accessFlags) & (int64_t(1) << bit))
                {
                    writer.visibleStages[bit] |= MemoryStages(int64_t(1) << bit, barrierDestinations);
                }
            }
        }
    }
}

template <typename State> State AdvanceState(State previous, const RDGAccess& next, int64_t barrierDestinations)
{
    const bool barrier = NeedsResourceBarrier(previous, next);

    const bool readers = previous.accessMode == RHIAccessMode::eRead && next.accessMode == RHIAccessMode::eRead;

    AdvanceVisibility(previous.writer, next, barrier ? barrierDestinations : 0);

    previous.accessMode = next.accessMode;

    if constexpr (std::is_same_v<State, RDGBufferResourceState>)
    {
        previous.usage = int64_t(next.bufferUsage) | (readers ? int64_t(previous.usage) : 0);
    }

    previous.pipelineStages = int64_t(next.pipelineStages) | (readers ? int64_t(previous.pipelineStages) : 0);

    return previous;
}

RDGTextureResourceState AdvanceState(RDGTextureResourceState previous, const RDGAccess& next, int64_t barrierDestinations)
{
    const bool barrier       = NeedsResourceBarrier(previous, next);

    const bool layoutChanged = RHITextureUsageToLayout(previous.usage) != RHITextureUsageToLayout(next.textureUsage);

    const bool readers =
        previous.accessMode == RHIAccessMode::eRead && next.accessMode == RHIAccessMode::eRead && !layoutChanged;

    AdvanceVisibility(previous.writer, next, barrier ? barrierDestinations : 0, layoutChanged);

    previous.accessMode     = next.accessMode;

    previous.usage          = next.textureUsage;

    previous.pipelineStages = int64_t(next.pipelineStages) | (readers ? int64_t(previous.pipelineStages) : 0);

    return previous;
}

bool TransferStages(RHIFlags<RHIPipelineStageFlagBits> stages)
{
    constexpr int64_t allowed = int64_t(RHIPipelineStageFlagBits::eTopOfPipe) | int64_t(RHIPipelineStageFlagBits::eTransfer)
                              | int64_t(RHIPipelineStageFlagBits::eBottomOfPipe);

    return (int64_t(stages) & ~allowed) == 0;
}

// The RDG can combine usages while the RHI transition API takes a single usage.
// Emit all source/destination combinations to preserve every access in that union.
void AddBufferTransitions(HeapVector<RHIBufferTransition>& transitions,
                          RHIBuffer*                       buffer,
                          RHIAccessMode                    oldMode,
                          RHIAccessMode                    newMode,
                          RHIFlags<RHIBufferUsageFlagBits> oldUsage,
                          RHIFlags<RHIBufferUsageFlagBits> newUsage,
                          RHIFlags<RHIAccessFlagBits>      earlierWrites)
{
    for (uint32_t source = 0; source < ToUnderlying(RHIBufferUsage::eMax); ++source)
    {
        if (source == 0 ? !oldUsage.IsEmpty() : !oldUsage.HasFlag(kRHIBufferUsageFlags[source]))
        {
            continue;
        }

        for (uint32_t destination = 0; destination < ToUnderlying(RHIBufferUsage::eMax); ++destination)
        {
            if (destination == 0 ? !newUsage.IsEmpty() : !newUsage.HasFlag(kRHIBufferUsageFlags[destination]))
            {
                continue;
            }

            RHIBufferTransition transition{};

            transition.pBuffer             = buffer;

            transition.oldAccessMode       = oldMode;

            transition.newAccessMode       = newMode;

            transition.oldUsage            = static_cast<RHIBufferUsage>(source);

            transition.newUsage            = static_cast<RHIBufferUsage>(destination);

            transition.additionalSrcAccess = earlierWrites;

            transitions.push_back(transition);
        }
    }
}

void AddAccelerationStructureTransition(RDGCompiledNode&                             compiled,
                                        const RDGAccelerationStructureResourceState& previous,
                                        const RDGAccess&                             access)
{
    // A memory barrier is global and this batch shares one stage mask, so a single entry covers
    // every structure. A TLAS binding reads each of its BLASes, and drivers pay per entry.
    if (compiled.prologueMemoryTransitions.empty())
    {
        compiled.prologueMemoryTransitions.emplace_back();
    }
    RHIMemoryTransition& transition = compiled.prologueMemoryTransitions.back();
    transition.srcAccess.SetFlag(
        RHIBufferUsageToAccessFlagBits(RHIBufferUsage::eAccelerationStructureStorage, previous.accessMode));
    transition.srcAccess.SetFlag(previous.writer.access);
    transition.dstAccess.SetFlag(access.accessFlags);
}

template <typename Allocation> RHITextureSubresourceRange FullRange(const Allocation* resource)
{
    RHITextureSubresourceRange result{};

    if (resource->pTexture != nullptr)
    {
        result = resource->pTexture->GetSubResourceRange();
    }
    else
    {
        RHITextureSubresourceRange range =
            FormatIsDepthStencil(resource->texFormat.format)  ? RHITextureSubresourceRange::DepthStencil()
            : FormatIsDepthOnly(resource->texFormat.format)   ? RHITextureSubresourceRange::Depth()
            : FormatIsStencilOnly(resource->texFormat.format) ? RHITextureSubresourceRange::Stencil()
                                                              : RHITextureSubresourceRange::Color();

        range.levelCount = resource->texFormat.mipmaps;

        range.layerCount = resource->texFormat.arrayLayers;

        result           = range;
    }

    return result;
}

// Ready list for the queue-aware schedulers: the smallest key leaves first. Keys pack a
// tie-break order above a 32-bit item index, so equal priorities stay deterministic.
struct ReadyQueue
{
    HeapVector<uint64_t> keys;

    static uint64_t MakeKey(uint32_t order, uint32_t item)
    {
        return (uint64_t(order) << 32) | item;
    }

    bool Empty() const
    {
        return keys.empty();
    }

    uint32_t Top() const
    {
        return uint32_t(keys.front());
    }

    void Push(uint64_t key)
    {
        keys.push_back(key);

        std::push_heap(keys.begin(), keys.end(), std::greater<uint64_t>());
    }

    uint32_t Pop()
    {
        std::pop_heap(keys.begin(), keys.end(), std::greater<uint64_t>());

        const uint32_t item = uint32_t(keys.back());

        keys.pop_back();

        return item;
    }
};
} // namespace

RDGTextureResourceState ResourceStateTracker::GetTextureState(const RHITexture* texture) const
{
    RDGTextureResourceState result{};

    if (texture != nullptr)
    {
        const uint64_t id                                                   = texture->GetStableId();

        const HashMap<uint64_t, RDGTextureResourceState>::const_iterator it = m_textureStates.find(id);

        if (it != m_textureStates.end())
        {
            result = it->second;
        }
        else if (m_base != nullptr && !m_removed.contains(id))
        {
            result = m_base->GetTextureState(texture);
        }
    }

    return result;
}

RDGBufferResourceState ResourceStateTracker::GetBufferState(const RHIBuffer* buffer) const
{
    RDGBufferResourceState result{};

    if (buffer != nullptr)
    {
        const uint64_t id                                                  = buffer->GetStableId();

        const HashMap<uint64_t, RDGBufferResourceState>::const_iterator it = m_bufferStates.find(id);

        if (it != m_bufferStates.end())
        {
            result = it->second;
        }
        else if (m_base != nullptr && !m_removed.contains(id))
        {
            result = m_base->GetBufferState(buffer);
        }
    }

    return result;
}

RDGAccelerationStructureResourceState ResourceStateTracker::GetAccelerationStructureState(
    const RHIAccelerationStructure* structure) const
{
    RDGAccelerationStructureResourceState result{};

    if (structure != nullptr)
    {
        const uint64_t id = structure->GetStableId();

        const HashMap<uint64_t, RDGAccelerationStructureResourceState>::const_iterator it =
            m_accelerationStructureStates.find(id);

        if (it != m_accelerationStructureStates.end())
        {
            result = it->second;
        }
        else if (m_base != nullptr && !m_removed.contains(id))
        {
            result = m_base->GetAccelerationStructureState(structure);
        }
    }

    return result;
}

void ResourceStateTracker::UpdateTextureState(const RHITexture*                  texture,
                                              RHIAccessMode                      mode,
                                              RHITextureUsage                    usage,
                                              RHIFlags<RHIPipelineStageFlagBits> stages)
{
    if (texture != nullptr)
    {
        RemoveResourceState(texture->GetStableId(), true);
    }

    RDGTextureResourceState state{mode, usage, stages};

    state.writer = NewWriter(RHITextureUsageToAccessFlagBits(usage, mode), stages);

    SetTextureState(texture, state);
}

void ResourceStateTracker::SetTextureState(const RHITexture* texture, const RDGTextureResourceState& state)
{
    if (texture != nullptr)
    {
        ++m_revision;

        m_textureStates[texture->GetStableId()] = state;
    }
}

void ResourceStateTracker::UpdateBufferState(const RHIBuffer*                   buffer,
                                             RHIAccessMode                      mode,
                                             RHIFlags<RHIBufferUsageFlagBits>   usage,
                                             RHIFlags<RHIPipelineStageFlagBits> stages)
{
    if (buffer != nullptr)
    {
        RemoveResourceState(buffer->GetStableId(), true);
    }

    RDGBufferResourceState state{mode, usage, stages};

    const int64_t accesses = RHIBufferUsageToAccessFlagBits(usage, mode, stages);

    state.writer           = NewWriter(accesses, stages);

    SetBufferState(buffer, state);
}

void ResourceStateTracker::SetBufferState(const RHIBuffer* buffer, const RDGBufferResourceState& state)
{
    if (buffer != nullptr)
    {
        ++m_revision;

        m_bufferStates[buffer->GetStableId()] = state;
    }
}

void ResourceStateTracker::UpdateAccelerationStructureState(const RHIAccelerationStructure*    structure,
                                                            RHIAccessMode                      mode,
                                                            RHIFlags<RHIPipelineStageFlagBits> stages)
{
    if (structure != nullptr)
    {
        RemoveResourceState(structure->GetStableId(), true);
    }
    RDGAccelerationStructureResourceState state{mode, stages};
    state.writer = NewWriter(RHIBufferUsageToAccessFlagBits(RHIBufferUsage::eAccelerationStructureStorage, mode), stages);
    SetAccelerationStructureState(structure, state);
}

void ResourceStateTracker::SetAccelerationStructureState(const RHIAccelerationStructure*              structure,
                                                         const RDGAccelerationStructureResourceState& state)
{
    if (structure != nullptr)
    {
        ++m_revision;

        m_accelerationStructureStates[structure->GetStableId()] = state;
    }
}

RDGResourceContent ResourceStateTracker::GetContents(const RHIResource* resource) const
{
    RDGResourceContent result{};

    if (resource != nullptr)
    {
        const uint64_t id                                                 = resource->GetStableId();

        const HashMap<uint64_t, RDGResourceContent>::const_iterator found = m_contents.find(id);

        if (found != m_contents.end())
        {
            result = found->second;
        }
        else if (m_base != nullptr && !m_removed.contains(id))
        {
            result = m_base->GetContents(resource);
        }
    }

    return result;
}

void ResourceStateTracker::RemoveResourceState(uint64_t resourceId, bool invalidatePlans)
{
    const bool removed = HasResourceState(resourceId);

    m_textureStates.erase(resourceId);

    m_bufferStates.erase(resourceId);

    m_accelerationStructureStates.erase(resourceId);

    m_contents.erase(resourceId);

    if (m_base != nullptr)
    {
        // Keep the tombstone after later writes: a new barrier state must not resurrect old contents.
        m_removed.insert(resourceId);
    }

    if (removed || invalidatePlans)
    {
        ++m_revision;
    }

    if (m_metrics != nullptr)
    {
        m_metrics->ForgetResource(resourceId);
    }
}

bool ResourceStateTracker::HasResourceState(uint64_t resourceId) const
{
    const bool local = m_textureStates.contains(resourceId) || m_bufferStates.contains(resourceId)
                    || m_accelerationStructureStates.contains(resourceId) || m_contents.contains(resourceId);

    return local || (m_base != nullptr && !m_removed.contains(resourceId) && m_base->HasResourceState(resourceId));
}

void ResourceStateTracker::CommitOverlay(ResourceStateTracker&& overlay)
{
    VERIFY_EXPR(overlay.m_base == this && m_base == nullptr);

    for (uint64_t id : overlay.m_removed)
    {
        m_textureStates.erase(id);

        m_bufferStates.erase(id);

        m_accelerationStructureStates.erase(id);

        m_contents.erase(id);
    }

    for (HashMap<uint64_t, RDGTextureResourceState>::value_type& entry : overlay.m_textureStates)
    {
        m_textureStates.insert_or_assign(entry.first, std::move(entry.second));
    }

    for (HashMap<uint64_t, RDGBufferResourceState>::value_type& entry : overlay.m_bufferStates)
    {
        m_bufferStates.insert_or_assign(entry.first, std::move(entry.second));
    }

    for (HashMap<uint64_t, RDGAccelerationStructureResourceState>::value_type& entry : overlay.m_accelerationStructureStates)
    {
        m_accelerationStructureStates.insert_or_assign(entry.first, std::move(entry.second));
    }

    for (HashMap<uint64_t, RDGResourceContent>::value_type& entry : overlay.m_contents)
    {
        m_contents.insert_or_assign(entry.first, std::move(entry.second));
    }

    ++m_revision;
}

void ResourceStateTracker::SetContents(const RHIResource* resource, const RDGResourceContent& contents)
{
    if (resource != nullptr)
    {
        ++m_revision;

        m_contents[resource->GetStableId()] = contents;
    }
}

bool RDGExecutor::PrepareExecution(RenderGraph* graph, ExecutionPlan& plan)
{
    bool result{};

    plan.consumed = true;

    if ((!(graph == nullptr || !graph->m_result))
        && (!(!graph->Check(!graph->m_inExecution, RDGErrorCode::eLifecycle, "Cannot execute a graph recursively")
              || !graph->Check(graph->m_executorIdentity == 0 || graph->m_executorIdentity == m_identity,
                               RDGErrorCode::eLifecycle,
                               "A graph and its pool must execute through the same resource-state tracker"))))
    {
        plan.graph             = graph;

        plan.executorIdentity  = m_identity;

        plan.buildGeneration   = graph->m_buildGeneration;

        plan.prepareCPUUs      = 0;

        plan.passTimings       = {};

        plan.preparationPasses = 0;

        plan.precompiled       = graph->m_executionState == RDGExecutionState::eCompiled;

        result                 = BuildExecutionPlan(plan);
    }

    return result;
}

bool RDGExecutor::BuildExecutionPlan(ExecutionPlan& plan)
{
    bool result{};

    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

    if (!CompileGraph(plan.graph))
    {
        plan.consumed = true;

        result        = false;
    }
    else
    {
        plan.transfer           = plan.graph->CanExecuteOnTransferQueue(m_resourceStateTracker);

        plan.schedule           = plan.graph->m_schedule;

        plan.stateRevision      = m_resourceStateTracker.GetRevision();

        plan.preparationSerial  = plan.graph->m_preparationSerial;

        plan.prepareCPUUs      += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();

        plan.passTimings.Accumulate(plan.graph->m_passCompileTimings);

        ++plan.preparationPasses;

        plan.consumed = false;

        result        = true;
    }

    return result;
}

bool RDGExecutor::CheckExecutionPlan(const ExecutionPlan& plan)
{
    return plan.graph != nullptr
        && plan.graph->Check(!plan.consumed && plan.executorIdentity == m_identity
                                 && plan.buildGeneration == plan.graph->m_buildGeneration
                                 && plan.graph->m_executionState == RDGExecutionState::eCompiled && !plan.graph->m_inExecution
                                 && (plan.graph->m_executorIdentity == 0 || plan.graph->m_executorIdentity == m_identity),
                             RDGErrorCode::eLifecycle, "Execution plan is consumed, stale, or belongs to another executor");
}

bool RDGExecutor::RefreshExecution(ExecutionPlan& plan)
{
    bool result{};

    if (CheckExecutionPlan(plan))
    {
        // Upload flushing can execute another graph and change both contents and initial hazards.
        // Another Prepare of this same graph can also replace its attached barriers.
        if (plan.stateRevision != m_resourceStateTracker.GetRevision()
            || plan.preparationSerial != plan.graph->m_preparationSerial)
        {
            result = BuildExecutionPlan(plan);
        }
        else
        {
            result = true;
        }
    }

    return result;
}

bool RDGExecutor::Execute(RenderGraph* graph, RHICommandList* cmdList)
{
    bool result{};

    if ((graph != nullptr) && (graph->m_result))
    {
        if (cmdList == nullptr)
        {
            result = graph->Fail(RDGErrorCode::eLifecycle, "RDG execution requires a command list");
        }
        else
        {
            ExecutionPlan plan;

            result = PrepareExecution(graph, plan) && ExecutePrepared(plan, cmdList);
        }
    }

    return result;
}

bool RDGExecutor::ExecutePrepared(ExecutionPlan&                              plan,
                                  RHICommandList*                             cmdList,
                                  const std::function<RHISubmissionResult()>& submit,
                                  bool                                        deferPublication)
{
    RHICommandList* lists[] = {cmdList};

    return ExecuteTransaction(plan, lists, false, {}, submit, deferPublication);
}

bool RDGExecutor::ExecuteGroups(RenderGraph*                            graph,
                                VectorView<RHICommandList*>             lists,
                                RDGSchedule&                            recordedSchedule,
                                VectorView<const RDGExternalQueueState> externalStates)
{
    ExecutionPlan plan;

    const bool result = PrepareExecution(graph, plan) && ExecutePreparedGroups(plan, lists, externalStates);

    if (result)
    {
        recordedSchedule = std::move(plan.schedule);
    }

    return result;
}

bool RDGExecutor::ExecutePreparedGroups(ExecutionPlan&                              plan,
                                        VectorView<RHICommandList*>                 lists,
                                        VectorView<const RDGExternalQueueState>     externalStates,
                                        const std::function<RHISubmissionResult()>& submit,
                                        bool                                        deferPublication)
{
    return ExecuteTransaction(plan, lists, true, externalStates, submit, deferPublication);
}

bool RDGExecutor::ExecuteTransaction(ExecutionPlan&                              plan,
                                     VectorView<RHICommandList*>                 lists,
                                     bool                                        grouped,
                                     VectorView<const RDGExternalQueueState>     externalStates,
                                     const std::function<RHISubmissionResult()>& submit,
                                     bool                                        deferPublication)
{
    struct ExecutionScope
    {
        bool&      executing;
        const bool previous;

        explicit ExecutionScope(bool& value) : executing(value), previous(value)
        {
            executing = true;
        }

        ~ExecutionScope()
        {
            executing = previous;
        }
    } scope(m_executing);

    bool result{};

    if (CheckExecutionPlan(plan))
    {
        plan.consumed                                               = true;

        RenderGraph* graph                                          = plan.graph;

        const std::chrono::steady_clock::time_point validationStart = std::chrono::steady_clock::now();

        bool validLists = lists.size() == (grouped ? plan.schedule.groups.size() : 1);

        for (size_t i = 0; validLists && i < lists.size(); ++i)
        {
            validLists = lists[i] != nullptr && (!grouped || lists[i]->GetContext() != nullptr);

            if (validLists && grouped)
            {
                validLists = size_t(lists[i]->GetContext()->GetContextType()) == size_t(plan.schedule.groups[i].queue);
            }

            for (size_t j = 0; validLists && j < i; ++j)
            {
                validLists = lists[i] != lists[j];
            }
        }

        HeapVector<RDGCompiledNode> scheduledNodes;

        if (!graph->Check(validLists, RDGErrorCode::eLifecycle,
                          "RDG execution requires one distinct command list per assigned queue group")
            || !graph->Check(plan.stateRevision == m_resourceStateTracker.GetRevision()
                                 && plan.preparationSerial == graph->m_preparationSerial,
                             RDGErrorCode::eLifecycle,
                             "Execution state changed after queue selection; refresh the execution plan")
            || !graph->ValidateShaderIdentities() || (grouped && !BuildGroupBarriers(plan, externalStates, scheduledNodes)))
        {
            graph->ReleaseCompiledShaderPasses();

            graph->m_resourceManager.ReleaseTransientResources();

            result = false;
        }
        else
        {
            plan.prepareCPUUs +=
                std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - validationStart).count();

            HeapVector<RHICommandList::CommandCheckpoint> checkpoints;

            for (RHICommandList* list : lists)
            {
                checkpoints.push_back(list->GetCommandCheckpoint());
            }

            graph->m_executorIdentity = m_identity;

            // Record into private state. Upload submissions before this checkpoint remain committed.
            ResourceStateTracker nextTracker(&m_metrics, &m_resourceStateTracker);

            RDGMetrics previousMetrics = m_metrics;

            const bool observe         = m_metrics.Begin(*graph, plan.precompiled);

            for (RDGResult const& warning : graph->m_pendingContentWarnings)
            {
                LOGW("RDG [{}]: {}", uint32_t(warning.code), warning.message);
            }

            // Prepare is read-only with respect to persistent state. Apply explicit external states
            // only while recording, under the executor's rollback checkpoint.
            for (const RDGResourceManager::Allocation* resource : graph->m_resourceManager.m_resources)
            {
                if (!resource->hasInitialState || resource->liveAccessCount == 0)
                {
                    continue;
                }

                if (resource->type == RDGResourceType::eTexture)
                {
                    const RDGTextureImportState& state = resource->initialTextureState;

                    nextTracker.UpdateTextureState(resource->pTexture, state.accessMode, state.usage, state.stages);
                }
                else
                {
                    const RDGBufferImportState& state = resource->initialBufferState;

                    nextTracker.UpdateBufferState(resource->pBuffer, state.accessMode, state.usage, state.stages);
                }
            }

            if (observe)
            {
                if (grouped)
                {
                    m_metrics.BeginGroups(*graph, nextTracker, externalStates);
                }

                m_metrics.Compiled(*graph, plan.schedule, plan.prepareCPUUs, plan.preparationPasses, plan.passTimings);

                graph->m_activeMetrics = &m_metrics;
            }

            RDGDebugSnapshot debugCandidate;
            if (graph->m_debugCapture != nullptr)
            {
                const RDGDebugExecutionMode mode = grouped ? RDGDebugExecutionMode::Grouped : RDGDebugExecutionMode::Graphics;
                debugCandidate =
                    RDGDebugSnapshot::Capture(*graph, plan.schedule, grouped ? scheduledNodes : graph->m_compiledNodes, mode);
            }
            graph->m_inExecution = true;

            bool success = graph->Execute(lists, nextTracker, grouped ? scheduledNodes : graph->m_compiledNodes, grouped);

            graph->m_inExecution                 = false;

            graph->m_pCmdList                    = nullptr;

            graph->m_activeMetrics               = nullptr;

            RHISubmissionResult submissionResult = RHISubmissionResult::eSuccess;

            double submissionCPUUs               = 0;

            if (success && plan.stateRevision != m_resourceStateTracker.GetRevision())
            {
                success = graph->Fail(RDGErrorCode::eLifecycle, "Persistent resource state changed during command recording");
            }

            if (success && submit)
            {
                const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

                submissionResult                                  = submit();

                submissionCPUUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();

                if (submissionResult != RHISubmissionResult::eSuccess)
                {
                    success = graph->Fail(submissionResult == RHISubmissionResult::eRejected ? RDGErrorCode::eSubmissionRejected
                                                                                             : RDGErrorCode::eSubmission,
                                          submissionResult == RHISubmissionResult::eRejected
                                              ? "GPU submission rejected; recorded state was not committed"
                                              : "GPU submission or completion failed; recreate the device before continuing");
                }
            }

            if (success)
            {
                graph->CommitContents(nextTracker);

                m_resourceStateTracker.CommitOverlay(std::move(nextTracker));

                if (submit && !deferPublication)
                {
                    graph->m_resourceManager.PublishExtractions(m_pRenderDevice);
                }

                if (observe)
                {
                    m_metrics.End(submissionCPUUs);
                }
                if (graph->m_debugCapture != nullptr)
                {
                    debugCandidate.accepted = true;
                    *graph->m_debugCapture  = std::move(debugCandidate);
                }

                result = true;
            }
            else
            {
                for (size_t i = 0; i < lists.size(); ++i)
                {
                    lists[i]->RollbackCommands(checkpoints[i]);
                }

                m_metrics = std::move(previousMetrics);

                if (submissionResult == RHISubmissionResult::eFatal)
                {
                    // Some commands may have executed. Neither the pre-recording nor final state is reliable.
                    for (const RDGResourceManager::Allocation* resource : graph->m_resourceManager.m_resources)
                    {
                        if (resource->liveAccessCount == 0)
                        {
                            continue;
                        }

                        const RHIResource* rhiResource = resource->GetPhysicalResource();

                        if (rhiResource != nullptr)
                        {
                            m_resourceStateTracker.RemoveResourceState(rhiResource->GetStableId(), true);
                        }
                    }
                }

                graph->ReleaseCompiledShaderPasses();

                graph->m_resourceManager.ReleaseTransientResources();

                result = false;
            }
        }
    }

    return result;
}

bool RDGExecutor::Prepare(RenderGraph* graph)
{
    return CompileGraph(graph);
}

bool RDGExecutor::CompileGraph(RenderGraph* graph)
{
    bool result{};

    if ((graph != nullptr) && (graph->m_result))
    {
        if (graph->m_inExecution)
        {
            result = graph->Fail(RDGErrorCode::eLifecycle, "Cannot compile an executing graph");
        }
        else
        {
            graph->m_passCompileTimings = {};

            graph->m_passCompileTimings.enabled =
                m_metrics.GetOptions().logging.enabled && m_metrics.GetOptions().preparationTimings;

            const PipelineCacheMetrics previousPipelines =
                m_pRenderDevice ? m_pRenderDevice->GetPipelineCacheMetrics() : PipelineCacheMetrics{};

            const bool compiled = CompileGraphInternal(graph);

            if (m_pRenderDevice)
            {
                graph->m_passCompileTimings.pipelines = m_pRenderDevice->GetPipelineCacheMetrics().Since(previousPipelines);
            }

            if (compiled)
            {
                ++graph->m_preparationSerial;

                result = true;
            }
            else
            {
                graph->ReleaseCompiledShaderPasses();

                graph->m_resourceManager.ReleaseTransientResources();

                result = false;
            }
        }
    }

    return result;
}

bool RDGExecutor::CompileGraphInternal(RenderGraph* graph)
{
    bool valid =
        graph->Check(graph->m_executionState == RDGExecutionState::eRecorded
                         || graph->m_executionState == RDGExecutionState::eCompiled,
                     RDGErrorCode::eLifecycle, "RenderGraph must be ended before compilation")
        && graph->Check(m_pRenderDevice != nullptr
                            && (graph->m_pRenderDevice == nullptr || graph->m_pRenderDevice == m_pRenderDevice),
                        RDGErrorCode::eLifecycle, "Graph execution requires its original RenderDevice for resource retirement");

    const bool alreadyCompiled = graph->m_executionState == RDGExecutionState::eCompiled;

    // Validate descriptions before physical allocations or pipeline work.
    if (valid)
    {
        valid = graph->ValidateShaderIdentities()
             && std::all_of(graph->m_pendingGfxPassDescs.begin(), graph->m_pendingGfxPassDescs.end(),
                            [graph](const RDGGraphicsPassDesc& desc) {
                                return graph->ValidatePassDescription(desc, RHIPipelineType::eGraphics) != nullptr;
                            })
             && std::all_of(graph->m_pendingDispatchPassDescs.begin(), graph->m_pendingDispatchPassDescs.end(),
                            [graph](const RDGDispatchPassDesc& desc) {
                                return graph->ValidatePassDescription(desc, desc.GetPipelineType()) != nullptr;
                            });
    }

    if (valid && !alreadyCompiled)
    {
        graph->m_pRenderDevice = m_pRenderDevice;

        valid                  = graph->SortNodesByVersion() && graph->AppendRequiredFinalStates();

        if (valid)
        {
            graph->DetermineLiveness();

            graph->BuildCompiledNodeList();

            valid = graph->ValidateContents(m_resourceStateTracker);

            valid =
                valid && graph->BuildSchedule(m_resourceStateTracker, graph->CanPlanOnTransferQueue(m_resourceStateTracker));
        }

        if (valid)
        {
            const RDGResult materialized = graph->m_resourceManager.MaterializeTransientResources(m_pRenderDevice);

            valid = static_cast<bool>(materialized) || graph->Fail(materialized.code, materialized.message);
        }

        if (valid)
        {
            valid = std::all_of(graph->m_resourceManager.m_resources.begin(), graph->m_resourceManager.m_resources.end(),
                                [graph](const RDGResourceManager::Allocation* resource) {
                                    return graph->CheckFormat(resource->liveAccessCount == 0
                                                                  || resource->GetPhysicalResource() != nullptr,
                                                              RDGErrorCode::eAllocation, "Failed to materialize resource '{}'",
                                                              resource->name.CStr());
                                });
        }

        if (valid)
        {
            for (RDGNodeBase* base : graph->m_nodes)
            {
                RDGPassNode* node = static_cast<RDGPassNode*>(base);

                if (!node->live || node->pCompiledPass != nullptr)
                {
                    continue;
                }

                RDGPassCompiler& compiler = m_pRenderDevice->GetRDGPassCompiler(nullptr);

                compiler.SetRenderGraph(graph);

                if (node->type == RDGNodeType::eGraphicsPass)
                {
                    RDGGraphicsPassDesc& desc = graph->m_pendingGfxPassDescs[node->passDescIdx];

                    for (uint32_t i = 0; i < desc.colorOutputCount; ++i)
                    {
                        desc.colorOutputs[i].pTexture =
                            graph->m_resourceManager.Resolve(desc.colorOutputs[i].texture)->pTexture;
                    }

                    if (desc.HasDepthStencilOutput())
                    {
                        desc.depthStencilOutput.pTexture =
                            graph->m_resourceManager.Resolve(desc.depthStencilOutput.texture)->pTexture;
                    }

                    node->pCompiledPass = compiler.CompileGraphicsPass(desc);
                }
                else
                {
                    node->pCompiledPass = compiler.CompileDispatchPass(graph->m_pendingDispatchPassDescs[node->passDescIdx]);
                }

                if (node->pCompiledPass == nullptr)
                {
                    valid = false;

                    break;
                }
            }
        }

        valid = valid && graph->ValidateCompiledGraph();

        if (valid)
        {
            graph->m_executionState = RDGExecutionState::eCompiled;
        }
    }

    // Materialization can select pooled objects with prior graphics state. Refresh placement
    // and initial boundaries, then revalidate that shared transient storage stays on one queue.
    valid = valid && (!alreadyCompiled || graph->ValidateContents(m_resourceStateTracker)) && AttachGraphBarriers(graph);

    valid = valid && graph->BuildSchedule(m_resourceStateTracker, graph->CanExecuteOnTransferQueue(m_resourceStateTracker));

    return valid;
}

namespace
{
struct GroupResourceState
{
    static constexpr size_t                           kQueueCount = size_t(RHICommandContextType::eMax);
    SmallVector<RDGBufferResourceState, kQueueCount>  buffers  = SmallVector<RDGBufferResourceState, kQueueCount>(kQueueCount);
    SmallVector<RDGTextureResourceState, kQueueCount> textures = SmallVector<RDGTextureResourceState, kQueueCount>(kQueueCount);
    SmallVector<RDGAccelerationStructureResourceState, kQueueCount> accelerationStructures =
        SmallVector<RDGAccelerationStructureResourceState, kQueueCount>(kQueueCount);
    RHITextureUsage                   layoutUsage{RHITextureUsage::eNone};
    HeapVector<RDGExternalQueueState> externalProducers;
};

void IncludeDependencyId(HeapVector<uint32_t>& dependencies, uint32_t id)
{
    if (id != UINT32_MAX && std::find(dependencies.begin(), dependencies.end(), id) == dependencies.end())
    {
        dependencies.push_back(id);
    }
}

template <typename Allocation> void PlanGroupAccess(const Allocation*   resource,
                                                    const RDGAccess&    access,
                                                    size_t              queue,
                                                    GroupResourceState& state,
                                                    RDGCompiledNode&    compiled,
                                                    bool                first)
{
    bool barrier = false;

    if (resource->type == RDGResourceType::eBuffer)
    {
        RDGBufferResourceState& previous = state.buffers[queue];

        barrier                          = NeedsResourceBarrier(previous, access);

        if (barrier)
        {
            compiled.prologueSrcStages.SetFlag(previous.pipelineStages);

            compiled.prologueSrcStages.SetFlag(previous.writer.stages);

            AddBufferTransitions(compiled.prologueBufferTransitions, resource->pBuffer, previous.accessMode, access.accessMode,
                                 previous.usage, access.bufferUsage, previous.writer.access);
        }

        previous = AdvanceState(previous, access, barrier ? int64_t(access.pipelineStages) : 0);
    }
    else if (resource->type == RDGResourceType::eAccelerationStructure)
    {
        RDGAccelerationStructureResourceState& previous = state.accelerationStructures[queue];
        barrier                                         = NeedsResourceBarrier(previous, access);
        if (barrier)
        {
            compiled.prologueSrcStages.SetFlag(previous.pipelineStages);
            compiled.prologueSrcStages.SetFlag(previous.writer.stages);
            AddAccelerationStructureTransition(compiled, previous, access);
        }
        previous = AdvanceState(previous, access, barrier ? int64_t(access.pipelineStages) : 0);
    }
    else
    {
        RDGTextureResourceState& previous = state.textures[queue];

        const bool localAccess            = previous.accessMode != RHIAccessMode::eNone;

        const bool layoutChange = RHITextureUsageToLayout(state.layoutUsage) != RHITextureUsageToLayout(access.textureUsage);

        barrier                 = layoutChange || (localAccess && NeedsResourceBarrier(previous, access));

        if (barrier)
        {
            RHITextureTransition transition{};

            transition.pTexture                = resource->pTexture;

            transition.oldUsage                = state.layoutUsage;

            transition.newUsage                = access.textureUsage;

            transition.oldAccessMode           = previous.accessMode;

            transition.newAccessMode           = access.accessMode;

            transition.subResourceRange        = FullRange(resource);

            transition.hasSourceAccessOverride = true;

            if (localAccess)
            {
                transition.sourceAccess = int64_t(RHITextureUsageToAccessFlagBits(previous.usage, previous.accessMode))
                                        | int64_t(previous.writer.access);

                compiled.prologueSrcStages.SetFlag(previous.pipelineStages);

                compiled.prologueSrcStages.SetFlag(previous.writer.stages);
            }

            // Legacy vkCmdPipelineBarrier: chain the transition after ALL_COMMANDS waits.
            // Foreign accesses are supplied by the semaphore, never by this local access mask.
            compiled.prologueSrcStages.SetFlag(RHIPipelineStageFlagBits::eAllCommands);

            compiled.prologueTextureTransitions.push_back(transition);
        }

        previous          = AdvanceState(previous, access, barrier ? int64_t(access.pipelineStages) : 0);

        state.layoutUsage = access.textureUsage;
    }

    if (barrier)
    {
        compiled.prologueDstStages.SetFlag(access.pipelineStages);

        compiled.initialBarrierCount += first;
    }

    if (first)
    {
        compiled.initialResourceAccesses.push_back(access);
    }
}
} // namespace

bool RDGExecutor::BuildGroupBarriers(ExecutionPlan&                          plan,
                                     VectorView<const RDGExternalQueueState> externalStates,
                                     HeapVector<RDGCompiledNode>&            nodes)
{
    RenderGraph& graph                 = *plan.graph;

    const RHIQueueCapabilities& queues = m_pRenderDevice->GetQueueCapabilities();

    HashMap<uint64_t, HeapVector<RDGExternalQueueState>> external;

    HashMap<uint64_t, GroupResourceState> states;

    bool valid = true;

    for (const RDGExternalQueueState& state : externalStates)
    {
        HeapVector<RDGExternalQueueState>& prior = external[state.resourceId];

        valid                                    = graph.Check(
            state.resourceId != 0 && size_t(state.queue) < size_t(RHICommandContextType::eMax)
                && state.dependencyId != UINT32_MAX && (prior.empty() || (state.hasAccessState && prior[0].hasAccessState))
                && (!state.hasAccessState || state.access.accessMode != RHIAccessMode::eNone),
            RDGErrorCode::eLifecycle, "Group recording requires exact external points with queue-local access scopes");

        if (valid)
        {
            prior.push_back(state);
        }
        else
        {
            break;
        }
    }

    for (RDGSubmissionGroup& group : plan.schedule.groups)
    {
        if (!valid)
        {
            break;
        }

        const size_t queue                          = queues.GetNativeQueueIndex(group.queue);

        const RHIQueueCopyCapabilities capabilities = RenderDevice::GetQueueCopyCapabilities(group.queue);

        for (const RDGScheduledPass& pass : group.passes)
        {
            RDGCompiledNode& compiled        = nodes.emplace_back();

            compiled.nodeId                  = pass.nodeId;

            compiled.queuePreference         = pass.preference;

            compiled.asyncComputeEligibility = pass.eligibility;

            compiled.plannedQueue            = group.queue;

            compiled.submissionGroup         = group.id;

            const RDGNodeBase* node          = graph.GetNodeBaseById(pass.nodeId);

            for (uint32_t i = 0; valid && i < node->accessCount; ++i)
            {
                const RDGAccess& access                        = graph.m_accesses[node->accessOffset + i];

                const RDGResourceManager::Allocation* resource = graph.m_resourceManager.FindResourceByIdx(access.resourceId);

                const uint64_t id                              = resource->GetPhysicalResource()->GetStableId();

                const std::pair<HashMap<uint64_t, GroupResourceState>::iterator, bool> insertion = states.try_emplace(id);

                GroupResourceState& state                                                        = insertion.first->second;

                if (insertion.second)
                {
                    const RDGBufferResourceState buffer   = InitialBufferState(resource, m_resourceStateTracker);

                    const RDGTextureResourceState texture = InitialTextureState(resource, m_resourceStateTracker);

                    const RDGAccelerationStructureResourceState structure =
                        m_resourceStateTracker.GetAccelerationStructureState(resource->pAccelerationStructure);

                    const bool priorAccess = buffer.accessMode != RHIAccessMode::eNone
                                          || structure.accessMode != RHIAccessMode::eNone
                                          || texture.usage != RHITextureUsage::eNone;

                    const HashMap<uint64_t, HeapVector<RDGExternalQueueState>>::const_iterator producer = external.find(id);

                    valid                                                                               = graph.CheckFormat(
                        !priorAccess || resource->hasInitialState || producer != external.end(), RDGErrorCode::eLifecycle,
                        "Initial resource state requires queue provenance before group recording: {} (id {})",
                        resource->GetPhysicalResource()->GetResourceTag().data(), id);

                    if (producer != external.end())
                    {
                        state.externalProducers = producer->second;
                    }

                    state.layoutUsage = texture.usage;

                    if (producer != external.end() && producer->second[0].hasAccessState)
                    {
                        bool firstScope = true;

                        for (const RDGExternalQueueState& prior : producer->second)
                        {
                            const size_t local = queues.GetNativeQueueIndex(prior.queue);

                            if (resource->type == RDGResourceType::eTexture)
                            {
                                valid                            = valid
                                                                && graph.Check(firstScope
                                                                                   || RHITextureUsageToLayout(state.layoutUsage)
                                                                                          == RHITextureUsageToLayout(prior.access.textureUsage),
                                                                               RDGErrorCode::eLifecycle,
                                                                               "External readers have incompatible image layouts");

                                RDGTextureResourceState& initial = state.textures[local];

                                if (initial.accessMode == RHIAccessMode::eNone)
                                {
                                    initial.usage = prior.access.textureUsage;
                                }

                                initial                   = AdvanceState(initial, prior.access, 0);

                                initial.writer.hasWriter |= prior.ordersReaders;

                                state.layoutUsage         = prior.access.textureUsage;
                            }
                            else if (resource->type == RDGResourceType::eAccelerationStructure)
                            {
                                state.accelerationStructures[local] =
                                    AdvanceState(state.accelerationStructures[local], prior.access, 0);
                            }
                            else
                            {
                                state.buffers[local] = AdvanceState(state.buffers[local], prior.access, 0);
                            }

                            firstScope = false;
                        }
                    }
                    else
                    {
                        const size_t initialQueue = queues.GetNativeQueueIndex(
                            producer != external.end() ? producer->second[0].queue : RHICommandContextType::eGraphics);

                        state.accelerationStructures[initialQueue] = structure;

                        state.buffers[initialQueue]                = buffer;

                        state.textures[initialQueue]               = texture;
                    }

                    for (size_t initialQueue = 0; valid && initialQueue < size_t(RHICommandContextType::eMax); ++initialQueue)
                    {
                        const RDGBufferResourceState& initialBuffer   = state.buffers[initialQueue];

                        const RDGTextureResourceState& initialTexture = state.textures[initialQueue];

                        const RDGAccelerationStructureResourceState& initialStructure =
                            state.accelerationStructures[initialQueue];

                        const RHIFlags<RHIPipelineStageFlagBits> initialStages =
                            resource->type == RDGResourceType::eAccelerationStructure
                                ? RHIFlags<RHIPipelineStageFlagBits>(initialStructure.pipelineStages
                                                                     | initialStructure.writer.stages)
                            : resource->type == RDGResourceType::eBuffer
                                ? RHIFlags<RHIPipelineStageFlagBits>(int64_t(initialBuffer.pipelineStages)
                                                                     | int64_t(initialBuffer.writer.stages))
                                : RHIFlags<RHIPipelineStageFlagBits>(int64_t(initialTexture.pipelineStages)
                                                                     | int64_t(initialTexture.writer.stages));

                        valid = graph.Check(RHIQueueSupportsStages(RenderDevice::GetQueueCopyCapabilities(
                                                                       static_cast<RHICommandContextType>(initialQueue)),
                                                                   initialStages),
                                            RDGErrorCode::eBinding,
                                            "Initial access stages are unsupported by their producer queue");
                    }
                }

                const bool layoutChange =
                    resource->type == RDGResourceType::eTexture
                    && RHITextureUsageToLayout(state.layoutUsage) != RHITextureUsageToLayout(access.textureUsage);

                for (const RDGExternalQueueState& prior : state.externalProducers)
                {
                    const bool depends = prior.ordersReaders || access.accessMode == RHIAccessMode::eReadWrite || layoutChange
                                      || !resource->GetPhysicalResource()->IsAsyncComputeAccessible();

                    if (valid && depends)
                    {
                        IncludeDependencyId(group.externalPredecessors, prior.dependencyId);

                        if (queues.GetNativeQueueIndex(prior.queue) != queue)
                        {
                            valid = graph.Check(
                                queues.asyncSubmissionDependencies
                                    && resource->GetPhysicalResource()->IsAsyncComputeAccessible(),
                                RDGErrorCode::eLifecycle,
                                "External queue dependency requires semaphore support and a shared resource contract");
                        }
                    }
                }

                if (valid)
                {
                    valid = graph.Check(RHIQueueSupportsStages(capabilities, access.pipelineStages), RDGErrorCode::eBinding,
                                        "Pass stages are unsupported by its assigned queue");
                }

                if (valid)
                {
                    PlanGroupAccess(resource, access, queue, state, compiled, insertion.second);
                }
            }

            if (valid)
            {
                valid = graph.Check(RHIQueueSupportsStages(capabilities, compiled.prologueSrcStages)
                                        && RHIQueueSupportsStages(capabilities, compiled.prologueDstStages),
                                    RDGErrorCode::eBinding,
                                    "Local barrier stages are unsupported; queue history cannot be discarded");
            }

            if (!valid)
            {
                break;
            }
        }
    }

    return valid;
}

bool RDGExecutor::AttachGraphBarriers(RenderGraph* graph)
{
    bool valid = true;

    m_frameBufferStates.clear();

    m_frameAccelerationStructureStates.clear();

    m_frameTextureStates.clear();

    graph->m_compileStats.dependencyBarrierCount = 0;

    for (RDGCompiledNode& compiled : graph->m_compiledNodes)
    {
        compiled.prologueSrcStages.Clear();

        compiled.prologueDstStages.Clear();

        compiled.initialBarrierCount = 0;

        compiled.initialResourceAccesses.clear();

        compiled.prologueMemoryTransitions.clear();

        compiled.prologueBufferTransitions.clear();

        compiled.prologueTextureTransitions.clear();

        const RDGNodeBase* node = graph->GetNodeBaseById(compiled.nodeId);

        for (uint32_t i = 0; i < node->accessCount; ++i)
        {
            RDGAccess const& access                        = graph->m_accesses[node->accessOffset + i];

            const RDGResourceManager::Allocation* resource = graph->m_resourceManager.FindResourceByIdx(access.resourceId);

            valid = graph->Check(resource != nullptr && resource->GetPhysicalResource() != nullptr, RDGErrorCode::eAllocation,
                                 "RDG resource has not been materialized");

            if (valid)
            {
                bool first   = false;

                bool barrier = false;

                if (resource->type == RDGResourceType::eBuffer)
                {
                    const std::pair<FlatHashMap<RHIBuffer*, RDGBufferResourceState>::iterator, bool> itResult =
                        m_frameBufferStates.try_emplace(resource->pBuffer);

                    FlatHashMap<RHIBuffer*, RDGBufferResourceState>::iterator it = itResult.first;

                    bool inserted                                                = itResult.second;

                    if (inserted)
                    {
                        it->second = InitialBufferState(resource, m_resourceStateTracker);
                    }

                    first                                  = inserted;

                    RDGBufferResourceState const& previous = it->second;

                    barrier                                = NeedsResourceBarrier(previous, access);

                    if (barrier)
                    {
                        compiled.prologueSrcStages.SetFlag(previous.pipelineStages);

                        compiled.prologueSrcStages.SetFlag(previous.writer.stages);

                        AddBufferTransitions(compiled.prologueBufferTransitions, resource->pBuffer, previous.accessMode,
                                             access.accessMode, previous.usage, access.bufferUsage, previous.writer.access);
                    }
                }
                else if (resource->type == RDGResourceType::eAccelerationStructure)
                {
                    const std::pair<FlatHashMap<RHIAccelerationStructure*, RDGAccelerationStructureResourceState>::iterator,
                                    bool>
                        insertion = m_frameAccelerationStructureStates.try_emplace(resource->pAccelerationStructure);
                    RDGAccelerationStructureResourceState& previous = insertion.first->second;
                    first                                           = insertion.second;
                    if (first)
                    {
                        previous = m_resourceStateTracker.GetAccelerationStructureState(resource->pAccelerationStructure);
                    }
                    barrier = NeedsResourceBarrier(previous, access);
                    if (barrier)
                    {
                        compiled.prologueSrcStages.SetFlag(previous.pipelineStages);
                        compiled.prologueSrcStages.SetFlag(previous.writer.stages);
                        AddAccelerationStructureTransition(compiled, previous, access);
                    }
                }
                else
                {
                    const std::pair<FlatHashMap<RHITexture*, RDGTextureResourceState>::iterator, bool> itResult =
                        m_frameTextureStates.try_emplace(resource->pTexture);

                    FlatHashMap<RHITexture*, RDGTextureResourceState>::iterator it = itResult.first;

                    bool inserted                                                  = itResult.second;

                    if (inserted)
                    {
                        it->second = InitialTextureState(resource, m_resourceStateTracker);
                    }

                    first                                   = inserted;

                    RDGTextureResourceState const& previous = it->second;

                    barrier                                 = NeedsResourceBarrier(previous, access);

                    if (barrier)
                    {
                        compiled.prologueSrcStages.SetFlag(previous.pipelineStages);

                        compiled.prologueSrcStages.SetFlag(previous.writer.stages);

                        RHITextureTransition transition{};

                        transition.pTexture            = resource->pTexture;

                        transition.oldAccessMode       = previous.accessMode;

                        transition.newAccessMode       = access.accessMode;

                        transition.oldUsage            = previous.usage;

                        transition.newUsage            = access.textureUsage;

                        transition.subResourceRange    = FullRange(resource);

                        transition.additionalSrcAccess = previous.writer.access;

                        compiled.prologueTextureTransitions.push_back(transition);
                    }
                }

                if (first)
                {
                    compiled.initialResourceAccesses.push_back(access);
                }

                if (barrier)
                {
                    compiled.prologueDstStages.SetFlag(access.pipelineStages);

                    if (first)
                    {
                        ++compiled.initialBarrierCount;
                    }
                    else
                    {
                        ++graph->m_compileStats.dependencyBarrierCount;
                    }
                }
            }

            if (!valid)
            {
                break;
            }
        }

        // Every transition in this batch receives the same destination stage mask. Record its
        // actual memory coverage after all resources have contributed their destination stages.
        if (valid)
        {
            for (uint32_t i = 0; i < node->accessCount; ++i)
            {
                RDGAccess const& access                        = graph->m_accesses[node->accessOffset + i];

                const RDGResourceManager::Allocation* resource = graph->m_resourceManager.FindResourceByIdx(access.resourceId);

                if (resource->type == RDGResourceType::eBuffer)
                {
                    RDGBufferResourceState& state = m_frameBufferStates.find(resource->pBuffer)->second;

                    state                         = AdvanceState(state, access, compiled.prologueDstStages);
                }
                else if (resource->type == RDGResourceType::eAccelerationStructure)
                {
                    RDGAccelerationStructureResourceState& state =
                        m_frameAccelerationStructureStates.find(resource->pAccelerationStructure)->second;
                    state = AdvanceState(state, access, compiled.prologueDstStages);
                }
                else
                {
                    RDGTextureResourceState& state = m_frameTextureStates.find(resource->pTexture)->second;

                    state                          = AdvanceState(state, access, compiled.prologueDstStages);
                }
            }
        }

        if (!valid)
        {
            break;
        }
    }

    return valid;
}

bool RenderGraph::Fail(RDGErrorCode code, const std::string& message)
{
    if (m_result)
    {
        m_result = {code, message};

        LOGE("RDG '{}' [{}]: {}", m_rdgTag.CStr(), static_cast<uint32_t>(code), message);
    }

    m_executionState = RDGExecutionState::eInvalid;

    return false;
}

bool RenderGraph::Check(bool condition, RDGErrorCode code, std::string_view message)
{
    return m_result && (condition || Fail(code, std::string(message)));
}

bool RenderGraph::CheckRecorder(const RDGPassNode* node, uint64_t generation)
{
    bool result{};

    if (m_result)
    {
        // Check generation before touching an arena pointer retained by a recorder.
        if (m_executionState != RDGExecutionState::eBuilding || generation != m_buildGeneration || node == nullptr)
        {
            result = Fail(RDGErrorCode::eLifecycle, "Recorder requires its original building graph");
        }
        else
        {
            result = true;
        }
    }

    return result;
}

bool RenderGraph::ValidateTextureRange(const RDGResourceManager::Allocation* resource, const RHITextureSubresourceRange& range)
{
    bool result{};

    if (Check(resource != nullptr && resource->type == RDGResourceType::eTexture, RDGErrorCode::eRange,
              "Invalid texture resource"))
    {
        const TextureFormat& format           = resource->texFormat;

        const RHITextureSubresourceRange full = FullRange(resource);

        if (CheckFormat(!range.aspect.IsEmpty() && (int64_t(range.aspect) & ~int64_t(full.aspect)) == 0 && range.levelCount > 0
                            && range.baseMipLevel < format.mipmaps && range.levelCount <= format.mipmaps - range.baseMipLevel
                            && range.layerCount > 0 && range.baseArrayLayer < format.arrayLayers
                            && range.layerCount <= format.arrayLayers - range.baseArrayLayer,
                        RDGErrorCode::eRange, "Invalid subresource range for '{}'", resource->name.CStr()))
        {
            result = true;
        }
    }

    return result;
}

bool RenderGraph::ValidateShaderIdentity(NameID programName, uint64_t identity, NameID passTag)
{
    bool valid                   = true;

    const ShaderProgram* program = ShaderProgramManager::GetInstance().RequestShaderProgram(programName);

    if (program == nullptr || program->GetShader() == nullptr || identity != program->GetShader()->GetStableId())
    {
        valid = Fail(RDGErrorCode::eShader, "Pass '" + passTag.ToString() + "': Shader changed; rebuild the graph");
    }

    return valid;
}

bool RenderGraph::ValidateShaderIdentities()
{
    bool valid = true;

    for (const RDGGraphicsPassDesc& desc : m_pendingGfxPassDescs)
    {
        valid = ValidateShaderIdentity(desc.shaderProgramName, desc.shaderIdentity, desc.passTag);

        for (const RDGGraphicsPipelineVariant& variant : desc.pipelineVariants)
        {
            valid = valid && ValidateShaderIdentity(variant.shaderProgramName, variant.shaderIdentity, desc.passTag);
        }

        if (!valid)
        {
            break;
        }
    }

    if (valid)
    {
        for (const RDGDispatchPassDesc& desc : m_pendingDispatchPassDescs)
        {
            valid = ValidateShaderIdentity(desc.shaderProgramName, desc.shaderIdentity, desc.passTag);

            if (!valid)
            {
                break;
            }
        }
    }

    return valid;
}

struct RenderGraph::PassBindingValidator
{
    RenderGraph&               graph;
    ShaderProgram*             program;
    const RDGPassDescBase&     desc;
    std::unordered_set<NameID> names;

    template <typename... Args>
    bool Check(bool condition, RDGErrorCode code, fmt::format_string<Args...> format, Args&&... args)
    {
        return graph.CheckPass(condition, code, desc.passTag, format, std::forward<Args>(args)...);
    }

    const RHIShaderResourceDescriptor* Descriptor(NameID name, RHIShaderResourceType type, uint32_t count)
    {
        const RHIShaderResourceDescriptor* result = program->GetShaderResourceDescriptor(name);

        const bool compatible                     = Check(result != nullptr && result->type == type, RDGErrorCode::eBinding,
                                                          "Unknown or incompatible binding '{}'", name.CStr())
                                                 && Check(names.insert(name).second, RDGErrorCode::eBinding, "Duplicate binding '{}'", name.CStr())
                                                 && Check(count > 0
                                                              && (type == RHIShaderResourceType::eUniformBuffer || result->bindless
                                                                  || (result->arraySize > 0 && count <= result->arraySize)),
                                                          RDGErrorCode::eBinding, "Invalid array count for '{}'", name.CStr());

        return compatible ? result : nullptr;
    }

    bool Slice(RDGBindingSlice slice, size_t size)
    {
        return Check(slice.count > 0 && slice.offset <= size && slice.count <= size - slice.offset, RDGErrorCode::eBinding,
                     "Invalid binding slice");
    }

    bool ValidateValues()
    {
        bool allValid = true;

        for (const RDGValueBinding& binding : desc.valueBindings)
        {
            const RHIShaderResourceDescriptor* srd = Descriptor(binding.glslName, RHIShaderResourceType::eUniformBuffer, 1);

            allValid                               = srd != nullptr && Slice(binding.bytes, desc.valueByteStorage.size())
                                                  && Check(srd->blockSize == 0 || binding.bytes.count <= srd->blockSize, RDGErrorCode::eBinding,
                                                           "Value exceeds uniform block '{}'", binding.glslName.CStr());

            if (!allValid)
            {
                break;
            }
        }

        return allValid;
    }

    bool ValidateAccelerationStructures()
    {
        bool valid = true;
        for (const RDGAccelerationStructureBinding& binding : desc.accelerationStructureBindings)
        {
            const RHIShaderResourceDescriptor* srd =
                Descriptor(binding.glslName, RHIShaderResourceType::eAccelerationStructure, 1);
            valid = valid && srd != nullptr
                 && Check(binding.pStructure != nullptr
                              && binding.pStructure->GetType() == RHIAccelerationStructureType::eTopLevel,
                          RDGErrorCode::eBinding, "Query binding requires a top-level acceleration structure");
        }
        return valid;
    }

    bool ValidateBuffers()
    {
        bool allValid = true;

        for (const RDGBufferBinding& binding : desc.UAVBufferBindings)
        {
            const RHIShaderResourceDescriptor* srd =
                Descriptor(binding.glslName, RHIShaderResourceType::eStorageBuffer, binding.buffers.count);

            bool compatible = srd != nullptr
                           && Check(ValidContentGuarantee(*srd, binding.contents), RDGErrorCode::eBinding,
                                    "Storage-buffer content guarantee conflicts with reflection")
                           && Slice(binding.buffers, desc.bufferStorage.size());

            for (uint32_t i = 0; compatible && i < binding.buffers.count; ++i)
            {
                compatible = Check(desc.bufferStorage[binding.buffers.offset + i] != nullptr, RDGErrorCode::eBinding,
                                   "Null buffer in '{}'", binding.glslName.CStr());
            }

            allValid = compatible;

            if (!allValid)
            {
                break;
            }
        }

        return allValid;
    }

    bool ValidateTextures(const HeapVector<RDGTextureBinding>& bindings, RHIShaderResourceType type)
    {
        bool allValid = true;

        for (const RDGTextureBinding& binding : bindings)
        {
            const RHIShaderResourceDescriptor* srd = Descriptor(binding.glslName, type, binding.views.count);

            bool compatible                        = srd != nullptr
                                                  && Check(ValidContentGuarantee(*srd, binding.contents), RDGErrorCode::eBinding,
                                                           "Texture content guarantee conflicts with reflection")
                                                  && Slice(binding.views, desc.textureViewStorage.size());

            for (uint32_t i = 0; compatible && i < binding.views.count; ++i)
            {
                RHITextureView* view = desc.textureViewStorage[binding.views.offset + i];

                compatible           = Check(view != nullptr && view->GetTexture() != nullptr, RDGErrorCode::eBinding,
                                             "Null texture view in '{}'", binding.glslName.CStr());

                if (compatible)
                {
                    const RHITextureSubresourceRange& range = view->GetSubResourceRange();

                    const RHITextureSubresourceRange& full  = view->GetTexture()->GetSubResourceRange();

                    compatible = Check(!range.aspect.IsEmpty() && (int64_t(range.aspect) & ~int64_t(full.aspect)) == 0
                                           && range.levelCount > 0 && range.baseMipLevel < full.levelCount
                                           && range.levelCount <= full.levelCount - range.baseMipLevel && range.layerCount > 0
                                           && range.baseArrayLayer < full.layerCount
                                           && range.layerCount <= full.layerCount - range.baseArrayLayer,
                                       RDGErrorCode::eRange, "Invalid texture view range in '{}'", binding.glslName.CStr());
                }
            }

            allValid = compatible;

            if (!allValid)
            {
                break;
            }
        }

        return allValid;
    }

    bool ValidateSamplers()
    {
        bool allValid = true;

        HeapVector<std::pair<NameID, uint32_t>> slots;

        for (const RDGSamplerBinding& binding : desc.samplerBindings)
        {
            bool firstBinding = true;

            bool uniqueSlot   = true;

            for (const std::pair<NameID, uint32_t>& slot : slots)
            {
                if (slot.first == binding.glslName)
                {
                    firstBinding  = false;

                    uniqueSlot   &= slot.second != binding.arrayIndex;
                }
            }

            const RHIShaderResourceDescriptor* srd = firstBinding
                                                       ? Descriptor(binding.glslName, RHIShaderResourceType::eSampler, 1)
                                                       : program->GetShaderResourceDescriptor(binding.glslName);

            allValid =
                srd != nullptr
                && Check(uniqueSlot, RDGErrorCode::eBinding, "Duplicate sampler slot in '{}'", binding.glslName.CStr())
                && Check(srd->bindless || binding.arrayIndex < srd->arraySize, RDGErrorCode::eBinding,
                         "Invalid sampler array index")
                && Check(binding.pSampler != nullptr, RDGErrorCode::eBinding, "Null sampler in '{}'", binding.glslName.CStr());

            if (allValid)
            {
                slots.push_back({binding.glslName, binding.arrayIndex});
            }
            else
            {
                break;
            }
        }

        return allValid;
    }

    bool ValidateResources()
    {
        bool allValid = true;

        for (const RDGResourceBinding& binding : desc.resourceBindings)
        {
            bool compatible = Check(binding.resourceType > RDGBindingType::eNone && binding.resourceType < RDGBindingType::eMax,
                                    RDGErrorCode::eBinding, "Invalid logical binding type")
                           && Slice(binding.resources, desc.resourceStorage.size());

            if (compatible)
            {
                const RHIShaderResourceType type       = LogicalBindingType(binding.resourceType);

                const RHIShaderResourceDescriptor* srd = Descriptor(binding.glslName, type, binding.resources.count);

                const bool buffer =
                    type == RHIShaderResourceType::eStorageBuffer || type == RHIShaderResourceType::eUniformBuffer;

                compatible = srd != nullptr
                          && Check(ValidContentGuarantee(*srd, binding.contents), RDGErrorCode::eBinding,
                                   "Logical content guarantee conflicts with reflection");

                compatible = compatible
                          && (type != RHIShaderResourceType::eUniformBuffer
                              || Check(srd->arraySize >= binding.resources.count, RDGErrorCode::eRange,
                                       "Logical uniform array exceeds reflected count"));

                for (uint32_t i = 0; compatible && i < binding.resources.count; ++i)
                {
                    const RDGBoundResource& element                = desc.resourceStorage[binding.resources.offset + i];

                    const RDGResourceManager::Allocation* resource = nullptr;

                    if (element.resource)
                    {
                        resource   = buffer ? graph.m_resourceManager.Resolve(element.resource)
                                            : graph.m_resourceManager.ResolveView(element.resource, element.view);

                        compatible = resource != nullptr;
                    }
                    else
                    {
                        const HashMap<NameID, RDGTransientOutput>::iterator found =
                            graph.m_transientRTMap.find(binding.producerOutputTag);

                        compatible =
                            Check(binding.resources.count == 1 && found != graph.m_transientRTMap.end(), RDGErrorCode::eBinding,
                                  "No preceding producer for '{}'", binding.producerOutputTag.CStr());

                        if (compatible)
                        {
                            resource = found->second.pResource;
                        }
                    }

                    compatible = compatible
                              && Check(resource->type == (buffer ? RDGResourceType::eBuffer : RDGResourceType::eTexture)
                                           && (!buffer || !element.view.range),
                                       RDGErrorCode::eBinding, "Logical binding has an incompatible resource or view type");

                    compatible = compatible
                              && (type != RHIShaderResourceType::eUniformBuffer
                                  || Check(resource->bufferSize >= srd->blockSize, RDGErrorCode::eRange,
                                           "Logical uniform buffer is smaller than its reflected block"));
                }
            }

            allValid = compatible;

            if (!allValid)
            {
                break;
            }
        }

        return allValid;
    }

    bool ValidateIndirectBuffers()
    {
        bool allValid = true;

        for (const RHIBuffer* buffer : desc.indirectBuffers)
        {
            allValid = Check(buffer != nullptr, RDGErrorCode::eBinding, "Null indirect buffer");

            if (!allValid)
            {
                break;
            }
        }

        return allValid;
    }
};

ShaderProgram* RenderGraph::ValidatePassDescription(const RDGPassDescBase& desc, RHIPipelineType type)
{
    bool valid =
        CheckPass(bool(desc.validationResult), desc.validationResult.code, desc.passTag, "{}", desc.validationResult.message);

    ShaderProgram* program = valid ? ShaderProgramManager::GetInstance().RequestShaderProgram(desc.shaderProgramName) : nullptr;

    valid                  = valid
                          && CheckPass(program != nullptr && program->GetShader() != nullptr, RDGErrorCode::eShader, desc.passTag,
                                       "Unknown or uninitialized shader '{}'", desc.shaderProgramName.CStr());

    if (valid)
    {
        valid = CheckPass(desc.shaderIdentity == 0 || desc.shaderIdentity == program->GetShader()->GetStableId(),
                          RDGErrorCode::eShader, desc.passTag, "Shader changed; rebuild the graph");
    }

    if (valid)
    {
        const RHIFlags<RHIShaderStageFlagBits> stages = program->GetShader()->GetStageFlags();

        constexpr int64_t rayStages = int64_t(RHIShaderStageFlagBits::eRayGeneration) | int64_t(RHIShaderStageFlagBits::eMiss)
                                    | int64_t(RHIShaderStageFlagBits::eClosestHit) | int64_t(RHIShaderStageFlagBits::eAnyHit)
                                    | int64_t(RHIShaderStageFlagBits::eCallable);
        const int64_t     allowed   = type == RHIPipelineType::eRayTracing ? rayStages
                                    : type == RHIPipelineType::eCompute    ? int64_t(RHIShaderStageFlagBits::eCompute)
                                                                           : int64_t(RHIShaderStageFlagBits::eCompute) - 1;
        valid =
            CheckPass((int64_t(stages) & ~allowed) == 0
                          && (type != RHIPipelineType::eRayTracing || stages.HasFlag(RHIShaderStageFlagBits::eRayGeneration)),
                      RDGErrorCode::eShader, desc.passTag, "Shader stages are incompatible with the pass type");
    }

    if (valid)
    {
        PassBindingValidator validator{*this, program, desc, {}};

        valid = validator.ValidateValues() && validator.ValidateBuffers() && validator.ValidateAccelerationStructures()
             && validator.ValidateTextures(desc.sampledTexBindings, RHIShaderResourceType::eSamplerWithTexture)
             && validator.ValidateTextures(desc.separateTexBindings, RHIShaderResourceType::eTexture)
             && validator.ValidateSamplers() && validator.ValidateTextures(desc.UAVTexBindings, RHIShaderResourceType::eImage)
             && validator.ValidateResources() && validator.ValidateIndirectBuffers();
    }

    return valid ? program : nullptr;
}

bool RenderGraph::ValidateGraphicsVariants(RDGGraphicsPassDesc& desc, const ShaderProgram& base)
{
    bool                                    valid    = true;
    const RHIShaderResourceDescriptorTable& bindings = *base.GetShader()->GetSRDTable();
    for (RDGGraphicsPipelineVariant& variant : desc.pipelineVariants)
    {
        ShaderProgram* program = ShaderProgramManager::GetInstance().RequestShaderProgram(variant.shaderProgramName);
        valid = CheckPass(program != nullptr && program->GetShader() != nullptr, RDGErrorCode::eShader, desc.passTag,
                          "Unknown graphics pipeline variant '{}'", variant.shaderProgramName.CStr());
        if (valid)
        {
            RHIShader* shader = program->GetShader();
            valid             = CheckPass(variant.cullMode < RHIPolygonCullMode::eMax
                                              && shader->GetStageFlags() == base.GetShader()->GetStageFlags()
                                              && shader->GetSRDTable()->size() == bindings.size(),
                                          RDGErrorCode::eShader, desc.passTag, "Incompatible graphics pipeline variant");
            for (uint32_t set = 0; valid && set < bindings.size(); ++set)
            {
                valid = CheckPass((*shader->GetSRDTable())[set].size() == bindings[set].size(), RDGErrorCode::eBinding,
                                  desc.passTag, "Graphics variants must share the pass's resource interface");
                for (const RHIShaderResourceDescriptor& binding : bindings[set])
                {
                    const RHIShaderResourceDescriptor* other = shader->GetSRDByName(binding.name);
                    const bool compatible = other != nullptr && other->set == binding.set && other->binding == binding.binding
                                         && other->type == binding.type && other->arraySize == binding.arraySize
                                         && other->blockSize == binding.blockSize && other->bindless == binding.bindless
                                         && other->stageFlags == binding.stageFlags && other->readable == binding.readable
                                         && other->writable == binding.writable;
                    valid                 = valid
                                         && CheckPass(compatible, RDGErrorCode::eBinding, desc.passTag,
                                                      "Graphics variant changes binding or access for '{}'", binding.name.c_str());
                }
            }
            if (valid)
            {
                valid = CheckPass(variant.shaderIdentity == 0 || variant.shaderIdentity == shader->GetStableId(),
                                  RDGErrorCode::eShader, desc.passTag, "Graphics variant changed; rebuild the graph");
                variant.shaderIdentity = shader->GetStableId();
                m_resourceManager.Retain(shader);
            }
        }
        if (!valid)
        {
            break;
        }
    }
    return valid;
}

template <typename Output> bool RenderGraph::ResolveAttachment(Output& output)
{
    bool valid = true;

    if (output.texture)
    {
        const RDGResourceManager::Allocation* resource = m_resourceManager.Resolve(output.texture);

        valid                                          = (resource != nullptr);

        valid                                          = valid
                                                      && (Check(resource->type == RDGResourceType::eTexture && resource->texFormat.mipmaps == 1
                                                                    && resource->texFormat.arrayLayers == 1 && resource->texFormat.depth == 1,
                                                                RDGErrorCode::eAttachment, "Attachments require a single mip and layer in the current backend"));

        if (valid)
        {
            output.format = resource->texFormat.format;

            output.width  = resource->texFormat.width;

            output.height = resource->texFormat.height;
        }
    }

    return valid;
}

bool RenderGraph::ResolveAttachments(RDGGraphicsPassDesc& desc)
{
    bool valid = true;

    valid = Check(desc.colorOutputCount <= MAX_NUM_COLOR_ATTACHMENTS, RDGErrorCode::eAttachment, "Too many color attachments");

    if (valid)
    {
        for (uint32_t i = 0; i < desc.colorOutputCount; ++i)
        {
            valid = ResolveAttachment(desc.colorOutputs[i]);

            if (!valid)
            {
                break;
            }
        }

        if (valid)
        {
            valid = !desc.HasDepthStencilOutput() || ResolveAttachment(desc.depthStencilOutput);
        }
    }

    return valid;
}

template <typename Output> bool RenderGraph::ValidateAttachment(const RDGGraphicsPassDesc&  desc,
                                                                std::unordered_set<NameID>& tags,
                                                                const Output&               out,
                                                                bool                        depth,
                                                                uint32_t                    slot)
{
    bool valid = true;

    valid      = CheckPass(out.format != DataFormat::eUndefined && out.width > 0 && out.height > 0, RDGErrorCode::eAttachment,
                           desc.passTag, "Invalid attachment format or extent");

    if (valid)
    {
        const RDGResourceManager::Allocation* attachment = out.texture ? m_resourceManager.Resolve(out.texture) : nullptr;

        const RHITexture* physical                       = out.pTexture;

        valid = CheckPass(physical == nullptr
                              || (physical->GetNumMipmaps() == 1 && physical->GetArrayLayers() == 1 && physical->GetDepth() == 1
                                  && physical->GetBaseInfo().samples == desc.pipelineStates.multiSampleState.sampleCount),
                          RDGErrorCode::eAttachment, desc.passTag, "Attachment shape or samples do not match the pass");

        valid = valid
             && (CheckPass(attachment == nullptr
                               || attachment->texFormat.sampleCount == desc.pipelineStates.multiSampleState.sampleCount,
                           RDGErrorCode::eAttachment, desc.passTag, "Logical attachment samples do not match the pass"));

        if (valid)
        {
            const bool depthFormat =
                FormatIsDepthOnly(out.format) || FormatIsDepthStencil(out.format) || FormatIsStencilOnly(out.format);

            valid = CheckPass(depth == depthFormat, RDGErrorCode::eAttachment, desc.passTag,
                              "Attachment format does not match its slot");

            valid = valid
                 && (CheckPass(
                     (out.loadOp == RHIRenderTargetLoadOp::eClear || out.loadOp == RHIRenderTargetLoadOp::eLoad
                      || out.loadOp == RHIRenderTargetLoadOp::eNone)
                         && (out.storeOp == RHIRenderTargetStoreOp::eStore || out.storeOp == RHIRenderTargetStoreOp::eNone),
                     RDGErrorCode::eAttachment, desc.passTag, "Invalid attachment load/store operation"));

            valid = valid
                 && (CheckPass(desc.renderArea.minX >= 0 && desc.renderArea.minY >= 0 && desc.renderArea.maxX >= 0
                                   && desc.renderArea.maxY >= 0
                                   && uint64_t(desc.renderArea.minX) + desc.renderArea.maxX <= out.width
                                   && uint64_t(desc.renderArea.minY) + desc.renderArea.maxY <= out.height,
                               RDGErrorCode::eAttachment, desc.passTag, "Render area exceeds attachment"));

            if (valid)
            {
                if (out.loadOp == RHIRenderTargetLoadOp::eNone)
                {
                    const RHIGfxPipelineDepthStencilState& depthState = desc.pipelineStates.depthStencilState;

                    bool readsDestination =
                        depth
                        && (depthState.enableDepthTest || depthState.enableStencilTest || depthState.enableDepthBoundsTest);

                    if (!depth)
                    {
                        readsDestination = desc.pipelineStates.colorBlendState.enableLogicOp
                                        || desc.pipelineStates.colorBlendState.attachments[slot].enableBlend;
                    }

                    valid = CheckPass(!readsDestination, RDGErrorCode::eUninitialized, desc.passTag,
                                      "Attachment Load=None cannot supply destination reads from blending/depth/stencil tests");
                }

                if ((valid) && (!out.tag.IsNone()))
                {
                    valid = CheckPass(tags.insert(out.tag).second, RDGErrorCode::eDuplicateTag, desc.passTag,
                                      "Duplicate output tag '{}'", out.tag.CStr());

                    if (valid)
                    {
                        const std::unordered_map<NameID, RenderGraph::RDGTransientOutput>::iterator existing =
                            m_transientRTMap.find(out.tag);

                        // Repeated writes to the same imported attachment keep ordered-mutation semantics.
                        valid =
                            CheckPass(existing == m_transientRTMap.end()
                                          || (out.pTexture != nullptr && existing->second.pResource->imported
                                              && existing->second.pResource->pTexture == out.pTexture),
                                      RDGErrorCode::eDuplicateTag, desc.passTag, "Duplicate output tag '{}'", out.tag.CStr());
                    }
                }
            }
        }
    }

    return valid;
}

bool RenderGraph::ValidateGraphicsDescription(const RDGGraphicsPassDesc& desc)
{
    bool valid = true;

    valid      = CheckPass(desc.colorOutputCount <= MAX_NUM_COLOR_ATTACHMENTS, RDGErrorCode::eAttachment, desc.passTag,
                           "Too many color attachments");

    if (valid)
    {
        std::unordered_set<NameID> tags;

        for (uint32_t i = 0; i < MAX_NUM_COLOR_ATTACHMENTS; ++i)
        {
            valid = CheckPass(desc.HasColorOutput(i) == (i < desc.colorOutputCount), RDGErrorCode::eAttachment, desc.passTag,
                              "Color attachment count/mask mismatch");

            if ((valid) && (i < desc.colorOutputCount))
            {
                valid = ValidateAttachment(desc, tags, desc.colorOutputs[i], false, i);
            }

            if (!valid)
            {
                break;
            }
        }

        if (valid)
        {
            if (desc.HasDepthStencilOutput())
            {
                valid = ValidateAttachment(desc, tags, desc.depthStencilOutput, true, 0);
            }

            valid = valid
                 && (!((!CheckPass(desc.vertexBuffers.empty() || desc.geometryBuffer.vertexBuffers.empty(),
                                   RDGErrorCode::eBinding, desc.passTag, "Cannot mix logical and raw vertex binding lists")
                        || !CheckPass(!desc.indexBuffer || desc.geometryBuffer.pIndexBuffer == nullptr, RDGErrorCode::eBinding,
                                      desc.passTag, "Cannot specify two index buffers"))));
        }

        if (valid)
        {
            for (RDGBuffer const buffer : desc.vertexBuffers)
            {
                valid = (m_resourceManager.Resolve(buffer) != nullptr);

                if (!valid)
                {
                    break;
                }
            }
        }

        if (valid)
        {
            if (desc.indexBuffer)
            {
                const RDGResourceManager::Allocation* resource = m_resourceManager.Resolve(desc.indexBuffer);

                valid                                          = (resource != nullptr);

                if (valid)
                {
                    const uint32_t stride = desc.indexBufferFormat == DataFormat::eR16UInt ? 2 : 4;

                    valid                 = CheckPass(
                        (desc.indexBufferFormat == DataFormat::eR16UInt || desc.indexBufferFormat == DataFormat::eR32UInt)
                            && desc.indexBufferOffset % stride == 0 && desc.indexBufferOffset < resource->bufferSize,
                        RDGErrorCode::eRange, desc.passTag, "Invalid logical index buffer format or offset");
                }
            }
        }

        if (valid)
        {
            for (RHIBuffer* buffer : desc.geometryBuffer.vertexBuffers)
            {
                valid = CheckPass(buffer != nullptr, RDGErrorCode::eBinding, desc.passTag, "Null vertex buffer");

                if (!valid)
                {
                    break;
                }
            }

            if ((valid) && (desc.geometryBuffer.pIndexBuffer != nullptr))
            {
                const RDGGeometryBuffer& geometry = desc.geometryBuffer;

                const uint32_t stride             = geometry.indexBufferFormat == DataFormat::eR16UInt ? 2 : 4;

                valid                             = CheckPass(
                    (geometry.indexBufferFormat == DataFormat::eR16UInt || geometry.indexBufferFormat == DataFormat::eR32UInt)
                        && geometry.indexBufferOffset % stride == 0
                        && geometry.indexBufferOffset < geometry.pIndexBuffer->GetRequiredSize(),
                    RDGErrorCode::eRange, desc.passTag, "Invalid index buffer format or offset");
            }
        }
    }

    return valid;
}

RDGShaderPassCmdRecorder RenderGraph::AddGraphicsPass(RDGGraphicsPassDesc desc)
{
    RDGPassNode* pRecordedNode = nullptr;

    bool valid                 = true;

    valid                      = static_cast<bool>(m_result);

    valid                      = valid
                              && (Check(m_executionState == RDGExecutionState::eBuilding, RDGErrorCode::eLifecycle,
                                        "AddGraphicsPass requires Begin"));

    if (valid)
    {
        ShaderProgram* shader = ValidatePassDescription(desc, RHIPipelineType::eGraphics);

        valid                 = (shader != nullptr);

        valid                 = valid && ValidateGraphicsVariants(desc, *shader);

        valid                 = valid && (!((!ResolveAttachments(desc) || !ValidateGraphicsDescription(desc))));

        if (valid)
        {
            desc.shaderIdentity = shader->GetShader()->GetStableId();

            m_resourceManager.Retain(shader->GetShader());

            RDGPassNode* node = AllocNode<RDGPassNode>(sizeof(RDGPassNode));

            node->neverCull   = !desc.allowCulling;

            node->type        = RDGNodeType::eGraphicsPass;

            node->tag         = desc.passTag;

            node->passDescIdx = static_cast<int32_t>(m_pendingGfxPassDescs.size());

            node->selfStages.SetFlags(RHIPipelineStageFlagBits::eVertexShader, RHIPipelineStageFlagBits::eFragmentShader);

            const RHIFlags<RHIShaderStageFlagBits> shaderStages = shader->GetShader()->GetStageFlags();

            if (shaderStages.HasFlag(RHIShaderStageFlagBits::eTesselationControl))
            {
                node->selfStages.SetFlag(RHIPipelineStageFlagBits::eTessellationControlShader);
            }

            if (shaderStages.HasFlag(RHIShaderStageFlagBits::eTesselationEvaluation))
            {
                node->selfStages.SetFlag(RHIPipelineStageFlagBits::eTessellationEvaluationShader);
            }

            if (shaderStages.HasFlag(RHIShaderStageFlagBits::eGeometry))
            {
                node->selfStages.SetFlag(RHIPipelineStageFlagBits::eGeometryShader);
            }

            for (uint32_t i = 0; i < desc.colorOutputCount; ++i)
            {
                RDGColorOutputDesc& output = desc.colorOutputs[i];

                if (!output.texture && output.pTexture != nullptr)
                {
                    output.texture = m_resourceManager.ImportTexture(output.pTexture);
                }
                else if (!output.texture)
                {
                    RDGTextureDesc texture{};

                    texture.name      = output.tag;

                    texture.texFormat = {
                        output.format, TextureDimension::e2D, output.samples, output.width, output.height, 1, 1, 1, false};

                    texture.usageFlags.SetFlags(RHITextureUsageFlagBits::eColorAttachment, RHITextureUsageFlagBits::eSampled,
                                                RHITextureUsageFlagBits::eTransferSrc, RHITextureUsageFlagBits::eTransferDst);

                    output.texture = m_resourceManager.CreateTexture(texture);
                }

                const RDGResourceManager::Allocation* allocation =
                    output.texture ? m_resourceManager.Resolve(output.texture) : nullptr;

                valid = Check(allocation != nullptr, RDGErrorCode::eAttachment, "Invalid color output");

                if (valid)
                {
                    if (!output.tag.IsNone())
                    {
                        m_transientRTMap[output.tag] = {allocation, node};
                    }

                    valid = DeclareTextureAccessForPass(node, allocation, RHITextureUsage::eColorAttachment,
                                                        FullRange(allocation), RHIAccessMode::eReadWrite, {},
                                                        AttachmentIntent(output.loadOp, output.fullWrite,
                                                                         desc.renderArea.minX == 0 && desc.renderArea.minY == 0
                                                                             && desc.renderArea.maxX == int32_t(output.width)
                                                                             && desc.renderArea.maxY == int32_t(output.height)),
                                                        true, output.storeOp == RHIRenderTargetStoreOp::eNone, output.texture);
                }

                if (!valid)
                {
                    break;
                }
            }

            if (valid)
            {
                if (desc.HasDepthStencilOutput())
                {
                    RDGDepthStencilOutputDesc& output = desc.depthStencilOutput;

                    if (!output.texture && output.pTexture != nullptr)
                    {
                        output.texture = m_resourceManager.ImportTexture(output.pTexture);
                    }
                    else if (!output.texture)
                    {
                        RDGTextureDesc texture{};

                        texture.name      = output.tag;

                        texture.texFormat = {output.format,
                                             TextureDimension::e2D,
                                             desc.pipelineStates.multiSampleState.sampleCount,
                                             output.width,
                                             output.height,
                                             1,
                                             1,
                                             1,
                                             false};

                        texture.usageFlags.SetFlags(RHITextureUsageFlagBits::eDepthStencilAttachment,
                                                    RHITextureUsageFlagBits::eSampled);

                        output.texture = m_resourceManager.CreateTexture(texture);
                    }

                    const RDGResourceManager::Allocation* allocation =
                        output.texture ? m_resourceManager.Resolve(output.texture) : nullptr;

                    valid = Check(allocation != nullptr, RDGErrorCode::eAttachment, "Invalid depth output");

                    if (valid)
                    {
                        if (!output.tag.IsNone())
                        {
                            m_transientRTMap[output.tag] = {allocation, node};
                        }

                        valid =
                            DeclareTextureAccessForPass(node, allocation, RHITextureUsage::eDepthStencilAttachment,
                                                        FullRange(allocation), RHIAccessMode::eReadWrite, {},
                                                        AttachmentIntent(output.loadOp, output.fullWrite,
                                                                         desc.renderArea.minX == 0 && desc.renderArea.minY == 0
                                                                             && desc.renderArea.maxX == int32_t(output.width)
                                                                             && desc.renderArea.maxY == int32_t(output.height)),
                                                        true, output.storeOp == RHIRenderTargetStoreOp::eNone, output.texture);
                    }
                }
            }

            if (valid)
            {
                for (RDGBuffer const buffer : desc.vertexBuffers)
                {
                    valid = DeclareBufferAccessForPass(node, m_resourceManager.Resolve(buffer),
                                                       RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eVertexBuffer),
                                                       RHIAccessMode::eRead, {}, RDGContentEffect::eRead, true, false, buffer);

                    if (!valid)
                    {
                        break;
                    }
                }

                valid = valid
                     && (!(desc.indexBuffer
                           && !DeclareBufferAccessForPass(
                               node, m_resourceManager.Resolve(desc.indexBuffer),
                               RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eIndexBuffer), RHIAccessMode::eRead, {},
                               RDGContentEffect::eRead, true, false, desc.indexBuffer)));
            }

            if (valid)
            {
                for (RHIBuffer* buffer : desc.geometryBuffer.vertexBuffers)
                {
                    valid = DeclareBufferAccessForPass(node, m_resourceManager.ImportBufferAllocation(buffer),
                                                       RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eVertexBuffer),
                                                       RHIAccessMode::eRead);

                    if (!valid)
                    {
                        break;
                    }
                }
            }

            if (valid)
            {
                if (desc.geometryBuffer.pIndexBuffer != nullptr)
                {
                    valid = DeclareBufferAccessForPass(
                        node, m_resourceManager.ImportBufferAllocation(desc.geometryBuffer.pIndexBuffer),
                        RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eIndexBuffer), RHIAccessMode::eRead);
                }

                valid = valid && (DeclarePassBindingAccess(node, shader, &desc));
            }

            if (valid)
            {
                m_pendingGfxPassDescs.push_back(std::move(desc));

                pRecordedNode = node;
            }
        }
    }

    return {this, pRecordedNode};
}

RDGShaderPassCmdRecorder RenderGraph::AddComputePass(RDGComputePassDesc desc)
{
    return AddDispatchPass(std::move(desc));
}

RDGShaderPassCmdRecorder RenderGraph::AddRayTracingPass(RDGRayTracingPassDesc desc)
{
    return AddDispatchPass(std::move(desc));
}

RDGShaderPassCmdRecorder RenderGraph::AddDispatchPass(RDGDispatchPassDesc desc)
{
    RDGPassNode* pRecordedNode = nullptr;

    if (m_result
        && Check(m_executionState == RDGExecutionState::eBuilding, RDGErrorCode::eLifecycle, "Add dispatch pass requires Begin")
        && Check(IsValidQueuePreference(desc.GetQueuePreference()), RDGErrorCode::eBinding,
                 "Invalid dispatch queue preference"))
    {
        const bool     rayTracing = desc.GetPipelineType() == RHIPipelineType::eRayTracing;
        ShaderProgram* pShader    = ValidatePassDescription(desc, desc.GetPipelineType());

        if (pShader != nullptr)
        {
            desc.shaderIdentity = pShader->GetShader()->GetStableId();

            m_resourceManager.Retain(pShader->GetShader());

            RDGPassNode* pNode     = AllocNode<RDGPassNode>(sizeof(RDGPassNode));

            pNode->neverCull       = !desc.allowCulling;

            pNode->type            = rayTracing ? RDGNodeType::eRayTracingPass : RDGNodeType::eComputePass;

            pNode->queuePreference = desc.GetQueuePreference();

            pNode->tag             = desc.passTag.ToString();

            pNode->selfStages.SetFlag(rayTracing ? RHIPipelineStageFlagBits::eRayTracingShader
                                                 : RHIPipelineStageFlagBits::eComputeShader);

            pNode->passDescIdx = static_cast<int32_t>(m_pendingDispatchPassDescs.size());

            if (DeclarePassBindingAccess(pNode, pShader, &desc))
            {
                m_pendingDispatchPassDescs.push_back(std::move(desc));

                pRecordedNode = pNode;
            }
        }
    }

    return {this, pRecordedNode};
}

RDGTransferPassCmdRecorder RenderGraph::AddTransferPass(NameID passName)
{
    RDGPassNode* pNode = nullptr;

    if (m_result
        && Check(m_executionState == RDGExecutionState::eBuilding, RDGErrorCode::eLifecycle, "AddTransferPass requires Begin"))
    {
        pNode       = AllocNode<RDGPassNode>(sizeof(RDGPassNode));

        pNode->type = RDGNodeType::eTransferPass;

        pNode->tag  = passName.ToString();

        pNode->selfStages.SetFlag(RHIPipelineStageFlagBits::eTransfer);

        pNode->passDescIdx = static_cast<int32_t>(m_pendingTransferPassDescs.size());

        m_pendingTransferPassDescs.push_back({passName});

        RDGTransferPass* pPass = ZEN_NEW() RDGTransferPass();

        pPass->passTag         = passName;

        m_compiledXferPasses.push_back(pPass);

        pNode->pCompiledPass = pPass;
    }

    return {this, pNode};
}

void RenderGraph::SetPipelineStatesForPassNode(RDGPassNode* node, RHIFlags<RHIPipelineStageFlagBits> stages)
{
    if (node->type == RDGNodeType::eComputePass || node->type == RDGNodeType::eRayTracingPass)
    {
        if ((int64_t(stages) & kRHIShaderPipelineStageMask) != 0)
        {
            stages = RHIFlags<RHIPipelineStageFlagBits>(int64_t(stages) & ~kRHIShaderPipelineStageMask);
            stages.SetFlag(node->type == RDGNodeType::eRayTracingPass ? RHIPipelineStageFlagBits::eRayTracingShader
                                                                      : RHIPipelineStageFlagBits::eComputeShader);
        }
    }
    else if (node->type == RDGNodeType::eGraphicsPass)
    {
        stages.ClearFlag(RHIPipelineStageFlagBits::eComputeShader);
        stages.ClearFlag(RHIPipelineStageFlagBits::eRayTracingShader);
    }

    node->selfStages.SetFlag(stages);
}

bool RenderGraph::DeclareTextureAccessForPass(const RDGPassNode*                    node,
                                              const RDGResourceManager::Allocation* resource,
                                              RHITextureUsage                       usage,
                                              const RHITextureSubresourceRange&     range,
                                              RHIAccessMode                         mode,
                                              RHIFlags<RHIPipelineStageFlagBits>    shaderStages,
                                              RDGContentEffect                      intent,
                                              bool                                  fullCoverage,
                                              bool                                  discardAfter,
                                              RDGResource                           value)
{
    bool result{};

    if (((ValidateTextureRange(resource, range)))
        && ((Check(usage > RHITextureUsage::eNone && usage < RHITextureUsage::eMax, RDGErrorCode::eBinding,
                   "Invalid texture usage"))))
    {
        const uint32_t required = 1u << (uint32_t(usage) - 1);

        if (CheckFormat(!resource->imported || (int64_t(resource->usageFlags) & required) == required, RDGErrorCode::eBinding,
                        "Resource '{}' lacks required creation usage", resource->name.CStr()))
        {
            if (!resource->imported)
            {
                const_cast<RDGResourceManager::Allocation*>(resource)->usageFlags.SetFlag(required);
            }

            if (DeclareVersionAccess(node, resource, value, mode))
            {
                RDGAccess access{};

                access.explicitVersion         = value.IsVersioned();

                access.nodeId                  = node->id;

                access.resourceId              = resource->id;

                access.accessMode              = mode;

                access.textureUsage            = usage;

                access.textureSubResourceRange = range;

                access.accessFlags             = RHITextureUsageToAccessFlagBits(usage, mode);

                access.pipelineStages          = ResourceStages(node, RHITextureUsageToPipelineStageFlags(usage), shaderStages);

                if (AddResourceAccess(const_cast<RDGPassNode*>(node), const_cast<RDGResourceManager::Allocation*>(resource),
                                      access))
                {
                    SetPipelineStatesForPassNode(const_cast<RDGPassNode*>(node), RHITextureUsageToPipelineStageFlags(usage));

                    if (intent == RDGContentEffect::eAutomatic)
                    {
                        intent = mode == RHIAccessMode::eRead ? RDGContentEffect::eRead : RDGContentEffect::eReadWrite;
                    }

                    result = DeclareContentAccess(node, resource, intent, range, fullCoverage, discardAfter);
                }
            }
        }
    }

    return result;
}

bool RenderGraph::DeclareBufferAccessForPass(const RDGPassNode*                    node,
                                             const RDGResourceManager::Allocation* resource,
                                             RHIFlags<RHIBufferUsageFlagBits>      usage,
                                             RHIAccessMode                         mode,
                                             RHIFlags<RHIPipelineStageFlagBits>    shaderStages,
                                             RDGContentEffect                      intent,
                                             bool                                  fullCoverage,
                                             bool                                  discardAfter,
                                             RDGResource                           value)
{
    bool result{};
    if (CheckFormat(resource != nullptr && resource->type == RDGResourceType::eBuffer, RDGErrorCode::eBinding,
                    "Pass '{}' declares an invalid buffer access", node->tag.CStr()))
    {
        const uint32_t required = uint32_t(int64_t(usage));
        if (Check(required != 0 && (required & ~kRHIBufferAccessUsageMask) == 0, RDGErrorCode::eBinding,
                  "Invalid buffer usage"))
        {
            if (CheckFormat(!resource->imported || (int64_t(resource->usageFlags) & required) == required,
                            RDGErrorCode::eBinding, "Resource '{}' lacks required creation usage", resource->name.CStr()))
            {
                if (!resource->imported)
                {
                    const_cast<RDGResourceManager::Allocation*>(resource)->usageFlags.SetFlag(required);
                }
                RDGAccess access{};
                access.accessMode     = mode;
                access.bufferUsage    = usage;
                access.pipelineStages = ResourceStages(node, RHIBufferUsageToPipelineStageFlags(usage), shaderStages);
                access.accessFlags    = RHIBufferUsageToAccessFlagBits(usage, mode, access.pipelineStages);
                result = DeclareResourceAccessForPass(node, resource, access, intent, fullCoverage, discardAfter, value);
            }
        }
    }
    return result;
}

bool RenderGraph::DeclareAccelerationStructureAccessForPass(const RDGPassNode*                    node,
                                                            const RDGResourceManager::Allocation* resource,
                                                            RHIAccessMode                         mode,
                                                            RHIFlags<RHIPipelineStageFlagBits>    stages,
                                                            RDGContentEffect                      intent)
{
    bool result = false;
    if (Check(resource != nullptr && resource->type == RDGResourceType::eAccelerationStructure, RDGErrorCode::eBinding,
              "Invalid acceleration-structure access"))
    {
        RDGAccess access{};
        access.accessMode = mode;
        access.bufferUsage.SetFlag(RHIBufferUsageFlagBits::eAccelerationStructureStorage);
        access.pipelineStages = ResourceStages(
            node, RHIFlags<RHIPipelineStageFlagBits>(RHIPipelineStageFlagBits::eAccelerationStructureBuild), stages);
        access.accessFlags = RHIBufferUsageToAccessFlagBits(RHIBufferUsage::eAccelerationStructureStorage, mode);
        result             = DeclareResourceAccessForPass(node, resource, access, intent);
    }
    return result;
}

bool RenderGraph::DeclareResourceAccessForPass(const RDGPassNode*                    node,
                                               const RDGResourceManager::Allocation* resource,
                                               RDGAccess                             access,
                                               RDGContentEffect                      intent,
                                               bool                                  fullCoverage,
                                               bool                                  discardAfter,
                                               RDGResource                           value)
{
    bool result = false;
    if (DeclareVersionAccess(node, resource, value, access.accessMode))
    {
        access.explicitVersion = value.IsVersioned();
        access.nodeId          = node->id;
        access.resourceId      = resource->id;
        if (AddResourceAccess(const_cast<RDGPassNode*>(node), const_cast<RDGResourceManager::Allocation*>(resource), access))
        {
            SetPipelineStatesForPassNode(const_cast<RDGPassNode*>(node), access.pipelineStages);
            if (intent == RDGContentEffect::eAutomatic)
            {
                intent = access.accessMode == RHIAccessMode::eRead ? RDGContentEffect::eRead : RDGContentEffect::eReadWrite;
            }
            result = DeclareContentAccess(node, resource, intent, {}, fullCoverage, discardAfter);
        }
    }
    return result;
}

bool RenderGraph::DeclareContentAccess(const RDGPassNode*                    node,
                                       const RDGResourceManager::Allocation* resource,
                                       RDGContentEffect                      intent,
                                       const RHITextureSubresourceRange&     range,
                                       bool                                  fullCoverage,
                                       bool                                  discardAfter)
{
    bool result{};

    if (Check(resource != nullptr && intent >= RDGContentEffect::eRead && intent <= RDGContentEffect::eFullWrite
                  && (!IsProducedElementIntent(intent) || resource->type == RDGResourceType::eBuffer),
              RDGErrorCode::eBinding, "Invalid content access intent"))
    {
        const_cast<RDGPassNode*>(node)->contentAccesses.push_back({resource->id, intent, range, fullCoverage, discardAfter});

        result = true;
    }

    return result;
}

bool RenderGraph::ApplyContentStatus(const RDGPassNode*           node,
                                     const RDGContentAccess&      access,
                                     bool                         read,
                                     bool                         write,
                                     RDGContentStatus             produced,
                                     std::unordered_set<int32_t>& warned,
                                     RDGContentStatus&            status)
{
    RDGResourceContent& contents                   = m_finalContents[access.resourceId];

    const RDGResourceManager::Allocation* resource = m_resourceManager.FindResourceByIdx(access.resourceId);

    bool valid                                     = true;

    if (read
        && (access.intent == RDGContentEffect::eRead || access.intent == RDGContentEffect::eReadWrite
            || access.requiresPriorContents))
    {
        if (status == RDGContentStatus::eUndefined)
        {
            valid = Fail(RDGErrorCode::eUninitialized,
                         "Pass '" + node->tag.ToString() + "' reads undefined contents of '" + resource->name.ToString() + "'");
        }

        if ((valid) && (status == RDGContentStatus::eUnknown))
        {
            if (node->requireDefinedContents)
            {
                valid =
                    Fail(RDGErrorCode::eExport, "Extraction requires defined contents of '" + resource->name.ToString() + "'");
            }

            if ((valid) && (warned.insert(int32_t(resource->id)).second))
            {
                const RHIResource* physical = resource->GetPhysicalResource();

                const std::string name =
                    !resource->name.IsNone()
                        ? resource->name.ToString()
                        : std::string(resource->type == RDGResourceType::eTexture                 ? "texture #"
                                      : resource->type == RDGResourceType::eAccelerationStructure ? "acceleration structure #"
                                                                                                  : "buffer #")
                              + std::to_string(physical ? physical->GetStableId() : uint64_t(int32_t(resource->id)));

                const std::string message =
                    "Pass '" + node->tag.ToString() + "': initialization coverage is unknown for '" + name + "'";

                m_warnings.push_back({RDGErrorCode::eUnknownContents, message});

                if (!contents.unknownWarningLogged)
                {
                    m_pendingContentWarnings.push_back(m_warnings.back());

                    contents.unknownWarningLogged = true;
                }
            }
        }
    }

    if ((valid) && (write))
    {
        if (access.intent == RDGContentEffect::eDiscardWrite || access.intent == RDGContentEffect::eFullWrite)
        {
            status = RDGContentStatus::eUndefined;
        }

        if (access.intent == RDGContentEffect::eFullWrite && access.fullCoverage)
        {
            status = produced;
        }

        if (access.intent == RDGContentEffect::eWrite && access.sourceResourceId.IsValid()
            && produced != RDGContentStatus::eDefined && status == RDGContentStatus::eDefined)
        {
            status = produced;
        }

        if (access.discardAfter)
        {
            status = RDGContentStatus::eUndefined;
        }
    }

    return valid;
}

bool RenderGraph::ApplyContentAccess(std::unordered_set<int32_t>& warned,
                                     const RDGPassNode*           node,
                                     const RDGContentAccess&      access,
                                     bool                         read,
                                     bool                         write)
{
    RDGResourceContent& contents                   = m_finalContents[access.resourceId];

    const RDGResourceManager::Allocation* resource = m_resourceManager.FindResourceByIdx(access.resourceId);

    RDGContentStatus produced                      = RDGContentStatus::eDefined;

    if (access.sourceResourceId.IsValid())
    {
        RDGResourceContent const& source                     = m_finalContents[access.sourceResourceId];

        const RDGResourceManager::Allocation* sourceResource = m_resourceManager.FindResourceByIdx(access.sourceResourceId);

        produced = sourceResource->type == RDGResourceType::eBuffer
                     ? BufferContents(source, access.sourceBufferOffset,
                                      access.sourceBufferSize ? access.sourceBufferSize : sourceResource->bufferSize)
                     : source.status;

        if (sourceResource->type == RDGResourceType::eTexture)
        {
            produced = RDGContentStatus::eDefined;

            for (uint32_t aspect = 0; aspect < 3; ++aspect)
            {
                if (int64_t(access.sourceRange.aspect) & (1u << aspect))
                {
                    for (uint32_t mip = access.sourceRange.baseMipLevel;
                         mip < access.sourceRange.baseMipLevel + access.sourceRange.levelCount; ++mip)
                    {
                        for (uint32_t layer = access.sourceRange.baseArrayLayer;
                             layer < access.sourceRange.baseArrayLayer + access.sourceRange.layerCount; ++layer)
                        {
                            const uint64_t key = (uint64_t(aspect) << 62) | (uint64_t(mip) << 32) | layer;

                            const std::unordered_map<uint64_t, RDGContentStatus>::const_iterator found =
                                source.textureSubresources.find(key);

                            const RDGContentStatus status =
                                found == source.textureSubresources.end() ? source.status : found->second;

                            if (status != RDGContentStatus::eDefined)
                            {
                                produced = status;
                            }
                        }
                    }
                }
            }
        }
    }

    bool applied = true;

    if (resource->type != RDGResourceType::eTexture)
    {
        const uint64_t offset   = access.bufferOffset;

        const uint64_t size     = access.bufferSize ? access.bufferSize : resource->bufferSize;

        RDGContentStatus status = BufferContents(contents, offset, size);

        if (read && access.intent == RDGContentEffect::eReadProducedElements && !contents.hasProducedElements
            && status != RDGContentStatus::eDefined)
        {
            applied = Fail(RDGErrorCode::eUninitialized, "Pass '" + node->tag.ToString()
                                                             + "' requires a declared element producer for '"
                                                             + resource->name.ToString() + "'");
        }

        applied = applied && ApplyContentStatus(node, access, read, write, produced, warned, status);

        if (applied && write)
        {
            if (access.intent == RDGContentEffect::eFullWrite || access.intent == RDGContentEffect::eDiscardWrite
                || access.discardAfter)
            {
                SetBufferContents(contents, offset, size, resource->bufferSize, status);

                contents.hasProducedElements = false;
            }
            else if (access.intent == RDGContentEffect::eWrite && access.sourceResourceId.IsValid())
            {
                // A copy defines exactly its destination bytes, even when it is
                // one of several chunks submitted by separate upload graphs.
                SetBufferContents(contents, offset, size, resource->bufferSize, produced);

                if (produced != RDGContentStatus::eDefined)
                {
                    contents.hasProducedElements = false;
                }
            }
            else if (access.intent == RDGContentEffect::eWriteProducedElements)
            {
                contents.hasProducedElements = true;
            }
        }
    }
    else
    {
        for (uint32_t aspect = 0; applied && aspect < 3; ++aspect)
        {
            if ((int64_t(access.range.aspect) & (1u << aspect)) == 0)
            {
                continue;
            }

            for (uint32_t mip = access.range.baseMipLevel; applied && mip < access.range.baseMipLevel + access.range.levelCount;
                 ++mip)
            {
                for (uint32_t layer = access.range.baseArrayLayer;
                     applied && layer < access.range.baseArrayLayer + access.range.layerCount; ++layer)
                {
                    const uint64_t key = (uint64_t(aspect) << 62) | (uint64_t(mip) << 32) | layer;

                    const std::pair<HashMap<uint64_t, RDGContentStatus>::iterator, bool> itResult =
                        contents.textureSubresources.try_emplace(key, contents.status);

                    HashMap<uint64_t, RDGContentStatus>::iterator it = itResult.first;

                    applied = ApplyContentStatus(node, access, read, write, produced, warned, it->second);
                }
            }
        }
    }

    return applied;
}

bool RenderGraph::ValidateContents(const ResourceStateTracker& tracker)
{
    bool valid = true;

    m_warnings.clear();

    m_pendingContentWarnings.clear();

    m_finalContents.clear();

    for (const RDGResourceManager::Allocation* resource : m_resourceManager.m_resources)
    {
        RDGResourceContent contents;

        if (!resource->imported)
        {
            contents.status = RDGContentStatus::eUndefined;
        }
        else if (resource->initialContents == RDGImportContents::ePreserve)
        {
            contents = tracker.GetContents(resource->GetPhysicalResource());
        }
        else
        {
            contents.status = resource->initialContents == RDGImportContents::eDefined   ? RDGContentStatus::eDefined
                            : resource->initialContents == RDGImportContents::eUndefined ? RDGContentStatus::eUndefined
                                                                                         : RDGContentStatus::eUnknown;

            contents.unknownWarningLogged = tracker.GetContents(resource->GetPhysicalResource()).unknownWarningLogged;
        }

        m_finalContents.push_back(std::move(contents));
    }

    std::unordered_set<int32_t> warned;

    for (RDG_ID const id : m_sortedNodes)
    {
        const RDGPassNode* node = static_cast<const RDGPassNode*>(GetNodeBaseById(id));

        if (node->type == RDGNodeType::eTransferPass)
        {
            for (RDGContentAccess const& access : node->contentAccesses)
            {
                valid = ApplyContentAccess(warned, node, access, true, true);

                if (!valid)
                {
                    break;
                }
            }
        }
        else
        {
            // Shader bindings are simultaneous declarations, never an initialization sequence.
            for (RDGContentAccess const& access : node->contentAccesses)
            {
                valid = ApplyContentAccess(warned, node, access, true, false);

                if (!valid)
                {
                    break;
                }
            }

            if (valid)
            {
                for (RDGContentAccess const& access : node->contentAccesses)
                {
                    valid = ApplyContentAccess(warned, node, access, false, true);

                    if (!valid)
                    {
                        break;
                    }
                }
            }
        }

        if (!valid)
        {
            break;
        }
    }

    return valid;
}

void RenderGraph::CommitContents(ResourceStateTracker& tracker)
{
    // Several logical allocations may share storage. Commit the last scheduled occupant,
    // independently of resource creation order. Logical validation remains per allocation.
    for (uint32_t order = 0; order < m_sortedNodes.size(); ++order)
    {
        const RDGNodeBase* node = GetNodeBaseById(m_sortedNodes[order]);

        for (uint32_t i = 0; i < node->accessCount; ++i)
        {
            RDGAccess const& access                        = m_accesses[node->accessOffset + i];

            const RDGResourceManager::Allocation* resource = m_resourceManager.FindResourceByIdx(access.resourceId);

            if (resource->lastUse == order)
            {
                tracker.SetContents(resource->GetPhysicalResource(), m_finalContents[resource->id]);
            }
        }
    }
}

bool RenderGraph::DeclareTextureBindings(RDGPassNode*                         node,
                                         const RDGPassDescBase*               desc,
                                         const ShaderProgram*                 shader,
                                         const HeapVector<RDGTextureBinding>& bindings,
                                         RHITextureUsage                      usage)
{
    bool valid = true;

    for (const RDGTextureBinding& binding : bindings)
    {
        const RHIShaderResourceDescriptor* descriptor = shader->GetShaderResourceDescriptor(binding.glslName);

        valid = Check(descriptor != nullptr, RDGErrorCode::eBinding, "Unknown texture binding");

        valid = valid
             && (Check(uint64_t(binding.views.offset) + binding.views.count <= desc->textureViewStorage.size(),
                       RDGErrorCode::eBinding, "Invalid texture binding slice"));

        if (valid)
        {
            for (uint32_t i = 0; i < binding.views.count; ++i)
            {
                RHITextureView* view = desc->textureViewStorage[binding.views.offset + i];

                valid                = Check(view != nullptr, RDGErrorCode::eBinding, "Null texture view");

                if (valid)
                {
                    const RDGResourceManager::Allocation* resource =
                        m_resourceManager.ImportTextureAllocation(view->GetTexture());

                    m_resourceManager.Retain(view);

                    m_resourceManager.Retain(binding.pSampler);

                    valid = DeclareTextureAccessForPass(node, resource, usage, view->GetSubResourceRange(),
                                                        BindingMode(*descriptor), ShaderPipelineStages(descriptor->stageFlags),
                                                        BindingEffect(*descriptor, binding.contents));

                    if (valid)
                    {
                        node->contentAccesses.back().requiresPriorContents = descriptor->readable && descriptor->writable;
                    }
                }

                if (!valid)
                {
                    break;
                }
            }
        }

        if (!valid)
        {
            break;
        }
    }

    return valid;
}

bool RenderGraph::DeclarePassBindingAccess(RDGPassNode* node, ShaderProgram* shader, RDGPassDescBase* desc)
{
    bool valid = true;

    for (const RDGAccelerationStructureBinding& binding : desc->accelerationStructureBindings)
    {
        const RHIShaderResourceDescriptor* descriptor = shader->GetShaderResourceDescriptor(binding.glslName);
        m_resourceManager.Retain(binding.pStructure);
        HeapVector<RHIAccelerationStructure*> structures;
        structures.push_back(binding.pStructure);
        for (size_t index = 0; index < structures.size(); ++index)
        {
            for (RHIAccelerationStructure* dependency : structures[index]->GetReferencedStructures())
            {
                structures.push_back(dependency);
            }
        }
        // Dependencies descend from TLAS to BLAS to micromap. Flattening and
        // sorting avoids a linear membership search for each mesh in each pass.
        std::sort(structures.begin(), structures.end(), std::less<RHIAccelerationStructure*>());
        for (size_t index = 0; index < structures.size(); ++index)
        {
            if (index == 0 || structures[index] != structures[index - 1])
            {
                valid = valid
                     && DeclareAccelerationStructureAccessForPass(
                            node, m_resourceManager.ImportAccelerationStructureAllocation(structures[index]),
                            RHIAccessMode::eRead, ShaderPipelineStages(descriptor->stageFlags), RDGContentEffect::eRead);
            }
        }
    }

    for (RDGBuffer const buffer : desc->logicalIndirectBuffers)
    {
        valid = DeclareBufferAccessForPass(node, m_resourceManager.Resolve(buffer),
                                           RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eIndirectBuffer),
                                           RHIAccessMode::eRead, {}, RDGContentEffect::eRead, true, false, buffer);

        if (!valid)
        {
            break;
        }
    }

    if (valid)
    {
        for (RHIBuffer* buffer : desc->indirectBuffers)
        {
            valid = DeclareBufferAccessForPass(node, m_resourceManager.ImportBufferAllocation(buffer),
                                               RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eIndirectBuffer),
                                               RHIAccessMode::eRead);

            if (!valid)
            {
                break;
            }
        }
    }

    if (valid)
    {
        for (RDGBufferBinding const& binding : desc->UAVBufferBindings)
        {
            const RHIShaderResourceDescriptor* descriptor = shader->GetShaderResourceDescriptor(binding.glslName);

            valid = Check(descriptor != nullptr, RDGErrorCode::eBinding, "Unknown storage buffer binding");

            valid = valid
                 && (Check(uint64_t(binding.buffers.offset) + binding.buffers.count <= desc->bufferStorage.size(),
                           RDGErrorCode::eBinding, "Invalid buffer binding slice"));

            if (valid)
            {
                for (uint32_t i = 0; i < binding.buffers.count; ++i)
                {
                    const RDGResourceManager::Allocation* resource =
                        m_resourceManager.ImportBufferAllocation(desc->bufferStorage[binding.buffers.offset + i]);

                    valid = DeclareBufferAccessForPass(node, resource,
                                                       RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eStorageBuffer),
                                                       BindingMode(*descriptor), ShaderPipelineStages(descriptor->stageFlags),
                                                       BindingEffect(*descriptor, binding.contents));

                    if (valid)
                    {
                        node->contentAccesses.back().requiresPriorContents = descriptor->readable && descriptor->writable;
                    }

                    if (!valid)
                    {
                        break;
                    }
                }
            }

            if (!valid)
            {
                break;
            }
        }
    }

    if (valid)
    {
        valid = DeclareTextureBindings(node, desc, shader, desc->sampledTexBindings, RHITextureUsage::eSampled);

        valid = valid && DeclareTextureBindings(node, desc, shader, desc->separateTexBindings, RHITextureUsage::eSampled);

        valid = valid && (DeclareTextureBindings(node, desc, shader, desc->UAVTexBindings, RHITextureUsage::eStorage));

        if (valid)
        {
            for (RDGResourceBinding const& binding : desc->resourceBindings)
            {
                const RHIShaderResourceDescriptor* descriptor = shader->GetShaderResourceDescriptor(binding.glslName);

                valid = Check(descriptor != nullptr, RDGErrorCode::eBinding, "Unknown logical binding");

                if (valid)
                {
                    const RHIShaderResourceType type                = LogicalBindingType(binding.resourceType);

                    const RDGContentEffect effect                   = BindingEffect(*descriptor, binding.contents);

                    const RHIFlags<RHIPipelineStageFlagBits> stages = ShaderPipelineStages(descriptor->stageFlags);

                    for (uint32_t i = 0; i < binding.resources.count; ++i)
                    {
                        RDGBoundResource& element = desc->resourceStorage[binding.resources.offset + i];

                        if (!element.resource)
                        {
                            const std::unordered_map<NameID, RenderGraph::RDGTransientOutput>::iterator found =
                                m_transientRTMap.find(binding.producerOutputTag);

                            valid = Check(found != m_transientRTMap.end(), RDGErrorCode::eBinding,
                                          "Logical input has no preceding producer");

                            if (valid)
                            {
                                element.resource = m_resourceManager.MakeResource(found->second.pResource);
                            }
                        }

                        if (valid)
                        {
                            const RDGResourceManager::Allocation* resource = m_resourceManager.Resolve(element.resource);

                            valid                                          = (resource != nullptr);

                            if (valid)
                            {
                                if (resource->type == RDGResourceType::eBuffer)
                                {
                                    const RHIBufferUsageFlagBits usage = type == RHIShaderResourceType::eUniformBuffer
                                                                           ? RHIBufferUsageFlagBits::eUniformBuffer
                                                                           : RHIBufferUsageFlagBits::eStorageBuffer;

                                    valid = DeclareBufferAccessForPass(node, resource, RHIFlags<RHIBufferUsageFlagBits>(usage),
                                                                       BindingMode(*descriptor), stages, effect, true, false,
                                                                       element.resource);
                                }
                                else
                                {
                                    valid = (m_resourceManager.ResolveView(element.resource, element.view) != nullptr);

                                    if (valid)
                                    {
                                        m_resourceManager.Retain(binding.pSampler);

                                        valid = DeclareTextureAccessForPass(
                                            node, resource,
                                            type == RHIShaderResourceType::eImage ? RHITextureUsage::eStorage
                                                                                  : RHITextureUsage::eSampled,
                                            m_resourceManager.ViewRange(*resource, element.view), BindingMode(*descriptor),
                                            stages, effect, true, false, element.resource);
                                    }
                                }
                            }

                            if (valid)
                            {
                                node->contentAccesses.back().requiresPriorContents =
                                    descriptor->readable && descriptor->writable;
                            }
                        }

                        if (!valid)
                        {
                            break;
                        }
                    }
                }

                if (!valid)
                {
                    break;
                }
            }
        }
    }

    return valid;
}

bool RenderGraph::AddResourceAccess(RDGPassNode* node, RDGResourceManager::Allocation* resource, const RDGAccess& access)
{
    bool valid = Check(m_executionState == RDGExecutionState::eBuilding, RDGErrorCode::eLifecycle,
                       "Resource declarations require a building graph");

    if (valid)
    {
        RDGAccess* pExisting = static_cast<RDGAccess*>(nullptr);

        for (RDGAccess& existing : node->pendingAccesses)
        {
            if (existing.resourceId == access.resourceId)
            {
                pExisting = &existing;

                break;
            }
        }

        if (pExisting != nullptr)
        {
            RDGAccess& existing = *pExisting;

            if (existing.explicitVersion != access.explicitVersion)
            {
                valid = Fail(RDGErrorCode::eVersion, "Pass '" + node->tag.ToString()
                                                         + "' mixes automatic and explicit version declarations for '"
                                                         + resource->name.ToString() + "'");
            }

            valid = valid
                 && Check(resource->type != RDGResourceType::eTexture
                              || RHITextureUsageToLayout(existing.textureUsage) == RHITextureUsageToLayout(access.textureUsage),
                          RDGErrorCode::eConflictingLayout,
                          "Pass '" + node->tag.ToString() + "': conflicting texture layouts for '" + resource->name.ToString()
                              + "'; split the operations into separate passes");

            if (valid)
            {
                if (access.accessMode == RHIAccessMode::eReadWrite)
                {
                    existing.accessMode = access.accessMode;
                }

                existing.bufferUsage.SetFlag(access.bufferUsage);

                existing.accessFlags.SetFlag(access.accessFlags);

                existing.pipelineStages.SetFlag(access.pipelineStages);

                if (resource->type == RDGResourceType::eTexture)
                {
                    existing.textureSubResourceRange = FullRange(resource);
                }
            }
        }
        else
        {
            node->pendingAccesses.push_back(access);

            ++node->accessCount;

            ++resource->accessCount;
        }
    }

    return valid;
}

bool RenderGraph::DeclareVersionAccess(const RDGPassNode*                    node,
                                       const RDGResourceManager::Allocation* resource,
                                       RDGResource                           value,
                                       RHIAccessMode                         mode)
{
    bool valid = true;

    if (value.IsVersioned())
    {
        const RDGResourceManager::Allocation* resolved = m_resourceManager.Resolve(value);

        valid =
            resolved != nullptr && Check(resolved == resource, RDGErrorCode::eVersion, "Resource version/allocation mismatch");

        if (valid)
        {
            const RDGResourceManager::ResourceVersion& version = m_resourceManager.m_versions[value.m_version];

            const bool writes                                  = mode != RHIAccessMode::eRead;

            valid = CheckFormat(!writes || version.previous >= 0, RDGErrorCode::eVersion,
                                "Pass '{}' cannot write initial version 0 of '{}'", node->tag.CStr(), resource->name.CStr());

            if (valid)
            {
                HeapVector<RDGVersionAccess>& accesses = const_cast<RDGPassNode*>(node)->versionAccesses;

                bool found                             = false;

                for (RDGVersionAccess const& prior : accesses)
                {
                    if (prior.resourceId != resource->id)
                    {
                        continue;
                    }

                    valid =
                        CheckFormat(
                            node->type != RDGNodeType::eTransferPass || prior.writes == writes, RDGErrorCode::eVersion,
                            "Transfer pass '{}' reads and writes versions of the same allocation '{}'; split the passes to preserve the selected contents",
                            node->tag.CStr(), resource->name.CStr())
                        && CheckFormat(!writes || !prior.writes || prior.version == value.m_version, RDGErrorCode::eVersion,
                                       "Pass '{}' writes multiple versions of '{}'; split the passes", node->tag.CStr(),
                                       resource->name.CStr());

                    found = prior.version == value.m_version && prior.writes == writes;

                    if (!valid || found)
                    {
                        break;
                    }
                }

                if (valid && !found)
                {
                    accesses.push_back({resource->id, value.m_version, writes});
                }
            }
        }
    }

    return valid;
}

void RenderGraph::AddDependency(HeapVector<HeapVector<uint32_t>>& adjacency,
                                HashMap<uint64_t, bool>&          edges,
                                RDGDependency                     dependency)
{
    if (dependency.source != dependency.destination && dependency.source.IsValid())
    {
        const RDGResourceManager::Allocation* resource = m_resourceManager.FindResourceByIdx(dependency.resourceId);

        if (resource != nullptr && resource->type == RDGResourceType::eTexture)
        {
            dependency.textureRange = FullRange(resource);
        }
        else if (resource != nullptr)
        {
            dependency.bufferSize = resource->bufferSize;
        }

        const uint32_t index = uint32_t(m_dependencies.size());

        m_dependencies.push_back(dependency);

        if (edges.emplace(CreateNodePairKey(dependency.source, dependency.destination), true).second)
        {
            adjacency[dependency.source].push_back(index);

            ++m_inDegrees[dependency.destination];
        }
    }
}

bool RenderGraph::BuildVersionDependencies(HeapVector<HeapVector<uint32_t>>& adjacency, HashMap<uint64_t, bool>& edges)
{
    bool valid = true;

    struct VersionUsers
    {
        RDG_ID             producer{-1};
        HeapVector<RDG_ID> readers;
    };

    const HeapVector<RDGResourceManager::ResourceVersion>& versions = m_resourceManager.m_versions;

    HeapVector<VersionUsers> users(versions.size());

    for (const RDGNodeBase* base : m_nodes)
    {
        const RDGPassNode* node = static_cast<const RDGPassNode*>(base);

        for (RDGVersionAccess const& access : node->versionAccesses)
        {
            VersionUsers& use = users[access.version];

            if (access.writes)
            {
                const RDGResourceManager::ResourceVersion& version = versions[access.version];

                if (use.producer.IsValid() && use.producer != node->id)
                {
                    valid = Fail(RDGErrorCode::eDuplicateProducer,
                                 "Version " + std::to_string(version.number) + " of '"
                                     + m_resourceManager.FindResourceByIdx(access.resourceId)->name.ToString()
                                     + "' has two producers: '" + GetNodeBaseById(use.producer)->tag.ToString() + "' and '"
                                     + node->tag.ToString() + "'");
                }

                if (valid)
                {
                    use.producer = node->id;
                }
            }
            else
            {
                use.readers.push_back(node->id);
            }

            if (!valid)
            {
                break;
            }
        }

        if (!valid)
        {
            break;
        }
    }

    if (valid)
    {
        for (size_t i = 0; i < versions.size(); ++i)
        {
            const RDGResourceManager::ResourceVersion& version = versions[i];

            VersionUsers const& use                            = users[i];

            const RDGResourceManager::Allocation* resource     = m_resourceManager.FindResourceByIdx(version.resourceId);

            if (version.previous >= 0 && !use.producer.IsValid())
            {
                valid = Fail(
                    RDGErrorCode::eMissingProducer,
                    "Version " + std::to_string(version.number) + " of '" + resource->name.ToString() + "' has no producer"
                        + (use.readers.empty() ? std::string{}
                                               : "; consumed by '" + GetNodeBaseById(use.readers[0])->tag.ToString() + "'"));
            }

            if (valid)
            {
                for (RDG_ID reader : use.readers)
                {
                    valid = CheckFormat(
                        reader != use.producer, RDGErrorCode::eVersion,
                        "Pass '{}' reads its own output version {} of '{}'; use ReadWrite on the output to read its predecessor, or split the passes",
                        GetNodeBaseById(reader)->tag.CStr(), version.number, resource->name.CStr());

                    if (valid)
                    {
                        AddDependency(adjacency, edges,
                                      {use.producer, reader, version.resourceId, int32_t(version.number),
                                       RDGDependencyReason::eVersionProducer});
                    }

                    if (!valid)
                    {
                        break;
                    }
                }
            }

            if (valid)
            {
                if (version.previous < 0)
                {
                    continue;
                }

                VersionUsers const& previous = users[version.previous];

                AddDependency(adjacency, edges,
                              {previous.producer, use.producer, version.resourceId, int32_t(version.number),
                               RDGDependencyReason::eWriteAfterWrite});

                for (RDG_ID reader : previous.readers)
                {
                    AddDependency(adjacency, edges,
                                  {reader, use.producer, version.resourceId, int32_t(version.number - 1),
                                   RDGDependencyReason::eWriteAfterRead});
                }
            }

            if (!valid)
            {
                break;
            }
        }
    }

    return valid;
}

bool RenderGraph::ReportDependencyCycle(const HeapVector<HeapVector<uint32_t>>& adjacency)
{
    bool valid = true;

    struct SearchFrame
    {
        RDG_ID node;
        size_t next{0};
    };

    HeapVector<uint8_t> colors(m_nodeCount);

    HeapVector<uint32_t> parents(m_nodeCount);

    HeapVector<SearchFrame> stack;

    for (uint32_t root = 0; root < m_nodeCount; ++root)
    {
        if (colors[root] != 0)
        {
            continue;
        }

        colors[root] = 1;

        stack.push_back({RDG_ID(root), 0});

        while (!stack.empty())
        {
            SearchFrame& frame = stack.back();

            if (frame.next == adjacency[frame.node].size())
            {
                colors[frame.node] = 2;

                stack.pop_back();

                continue;
            }

            uint32_t const edgeIndex  = adjacency[frame.node][frame.next++];

            RDGDependency const& edge = m_dependencies[edgeIndex];

            if (colors[edge.destination] == 1)
            {
                HeapVector<uint32_t> cycle;

                cycle.push_back(edgeIndex);

                for (RDG_ID node = edge.source; node != edge.destination;)
                {
                    uint32_t const parent = parents[node];

                    cycle.push_back(parent);

                    node = m_dependencies[parent].source;
                }

                std::string message = "RenderGraph dependency cycle:";

                for (size_t i = cycle.size(); i-- > 0;)
                {
                    RDGDependency const& cause = m_dependencies[cycle[i]];

                    const char* reason         = "producer";

                    switch (cause.reason)
                    {
                        case RDGDependencyReason::eWriteAfterRead: reason = "WAR"; break;
                        case RDGDependencyReason::eWriteAfterWrite: reason = "WAW"; break;
                        case RDGDependencyReason::eVersionProducer: break;
                        case RDGDependencyReason::eLayoutChange: reason = "layout change"; break;
                    }

                    message += " [#" + std::to_string(int32_t(cause.source)) + " '"
                             + GetNodeBaseById(cause.source)->tag.ToString() + "' -> #"
                             + std::to_string(int32_t(cause.destination)) + " '"
                             + GetNodeBaseById(cause.destination)->tag.ToString() + "': " + reason;

                    if (cause.resourceId.IsValid())
                    {
                        message += " '" + m_resourceManager.FindResourceByIdx(cause.resourceId)->name.ToString() + "'";
                    }

                    if (cause.version >= 0)
                    {
                        message += " v" + std::to_string(cause.version);
                    }

                    message += "]";
                }

                valid = Fail(RDGErrorCode::eDependencyCycle, message);
            }

            if ((valid) && (colors[edge.destination] == 0))
            {
                colors[edge.destination]  = 1;

                parents[edge.destination] = edgeIndex;

                stack.push_back({edge.destination, 0});
            }

            if (!valid)
            {
                break;
            }
        }

        if (!valid)
        {
            break;
        }
    }

    if (valid)
    {
        valid = Fail(RDGErrorCode::eDependencyCycle, "RenderGraph has an incomplete dependency schedule");
    }

    return valid;
}

bool RenderGraph::FinalizeResourceVersions()
{
    bool valid = true;

    // Select values while finalizing declarations, before scheduling. Automatic bindings
    // denote the value at this point in the builder's pass sequence. Explicit handles already
    // name their value and never participate in that selection. Both produce the same IR.
    for (const RDGNodeBase* base : m_nodes)
    {
        const RDGPassNode* node = static_cast<const RDGPassNode*>(base);

        for (RDGAccess const& access : node->pendingAccesses)
        {
            const RDGResourceManager::Allocation* resource = m_resourceManager.FindResourceByIdx(access.resourceId);

            if (!access.explicitVersion && resource->initialVersion >= 0)
            {
                valid = Fail(RDGErrorCode::eVersion, "Pass '" + node->tag.ToString()
                                                         + "' uses an automatic binding for explicitly versioned resource '"
                                                         + resource->name.ToString() + "'");
            }

            if (!valid)
            {
                break;
            }
        }

        if (!valid)
        {
            break;
        }
    }

    if (valid)
    {
        HeapVector<RDGResource> current(m_resourceManager.m_resources.size());

        for (RDGNodeBase* base : m_nodes)
        {
            RDGPassNode* node = static_cast<RDGPassNode*>(base);

            for (RDGAccess const& access : node->pendingAccesses)
            {
                if (access.explicitVersion)
                {
                    continue;
                }

                RDGResource& value = current[access.resourceId];

                if (!value)
                {
                    value = m_resourceManager.InitialResourceVersion(
                        m_resourceManager.MakeResource(m_resourceManager.FindResourceByIdx(access.resourceId)));
                }

                const bool writes = access.accessMode != RHIAccessMode::eRead;

                if (value && writes)
                {
                    value = m_resourceManager.CreateResourceVersion(value);
                }

                valid = static_cast<bool>(value);

                // A merged writing access consumes/preserves the predecessor as required by
                // its content intents; in-pass transfer commands retain their recorded order.
                if (valid)
                {
                    node->versionAccesses.push_back({access.resourceId, value.m_version, writes});
                }

                if (!valid)
                {
                    break;
                }
            }

            if (!valid)
            {
                break;
            }
        }
    }

    return valid;
}

bool RenderGraph::SortNodesByVersion()
{
    bool result{};

    m_sortedNodes.clear();

    m_dependencies.clear();

    m_inDegrees.clear();

    m_inDegrees.resize(m_nodeCount);

    HeapVector<HeapVector<uint32_t>> adjacency(m_nodeCount);

    HashMap<uint64_t, bool> edges;

    if (BuildVersionDependencies(adjacency, edges))
    {
        // First establish an acyclic version order for queue-path analysis. The output itself
        // is the FIFO work list; single-queue graphs keep this order without further work.
        m_sortedNodes.reserve(m_nodeCount);

        for (const RDGNodeBase* node : m_nodes)
        {
            if (m_inDegrees[node->id] == 0)
            {
                m_sortedNodes.push_back(node->id);
            }
        }

        for (size_t order = 0; order < m_sortedNodes.size(); ++order)
        {
            for (uint32_t const edgeIndex : adjacency[m_sortedNodes[order]])
            {
                const RDG_ID next = m_dependencies[edgeIndex].destination;

                if (--m_inDegrees[next] == 0)
                {
                    m_sortedNodes.push_back(next);
                }
            }
        }

        if (m_sortedNodes.size() != m_nodeCount)
        {
            result = ReportDependencyCycle(adjacency);
        }
        else
        {
            if (m_pRenderDevice->GetAsyncComputeStatus() == AsyncComputeStatus::eAvailable)
            {
                OrderNodesForQueues(adjacency);
            }

            m_compileStats.dependencyEdgeCount = static_cast<uint32_t>(edges.size());

            result                             = true;
        }
    }

    return result;
}

void RenderGraph::OrderNodesForQueues(const HeapVector<HeapVector<uint32_t>>& adjacency)
{
    struct QueuePath
    {
        bool     compute{false};
        bool     feedsCompute{false};
        bool     afterCompute{false};
        uint32_t earliestJoin{UINT32_MAX};

        uint32_t Category() const
        {
            return compute ? 2u : ((feedsCompute && !afterCompute ? 0u : 4u) | (afterCompute ? 1u : 0u));
        }
    };

    HeapVector<QueuePath> paths(m_nodeCount);

    uint32_t computeCount = 0;

    for (const RDGNodeBase* base : m_nodes)
    {
        QueuePath& path    = paths[base->id];

        path.compute       = m_pRenderDevice->ResolveAsyncComputeEligibility(*this, *static_cast<const RDGPassNode*>(base))
                          == RDGAsyncComputeEligibility::eEligible;

        path.feedsCompute  = path.compute;

        computeCount      += path.compute;
    }

    if (computeCount != 0 && computeCount != m_nodeCount)
    {
        HeapVector<uint32_t> initialOrder(m_nodeCount, 0u);

        for (uint32_t order = 0; order < m_sortedNodes.size(); ++order)
        {
            initialOrder[m_sortedNodes[order]] = order;
        }

        // A fork starts before the first compute ancestor. A graphics pass between two
        // compute chains is already a join, so it must not outrank independent graphics.
        for (RDG_ID id : m_sortedNodes)
        {
            for (uint32_t edge : adjacency[id])
            {
                const RDG_ID next         = m_dependencies[edge].destination;

                paths[next].afterCompute |= paths[id].compute || paths[id].afterCompute;

                ++m_inDegrees[next];
            }
        }

        for (size_t remaining = m_sortedNodes.size(); remaining != 0; --remaining)
        {
            const RDG_ID id = m_sortedNodes[remaining - 1];

            for (uint32_t edge : adjacency[id])
            {
                const RDG_ID next = m_dependencies[edge].destination;

                paths[id].feedsCompute |= paths[next].feedsCompute;

                const uint32_t nextJoin = paths[next].compute ? paths[next].earliestJoin : initialOrder[next];

                if (nextJoin < paths[id].earliestJoin)
                {
                    paths[id].earliestJoin = nextJoin;
                }
            }
        }

        // Static path categories use priority heaps. Compute chains are ordered by their earliest
        // graphics join so async compute retires earlier join dependencies before late-frame work.
        SmallVector<ReadyQueue, 8> ready(8);

        uint32_t readyOrder = 0;

        for (const RDGNodeBase* node : m_nodes)
        {
            if (m_inDegrees[node->id] == 0)
            {
                const uint32_t order    = readyOrder++;
                const uint32_t joinRank = paths[node->id].earliestJoin < 0xffffu ? paths[node->id].earliestJoin : 0xffffu;
                const uint32_t priority = paths[node->id].compute ? ((joinRank << 16u) | (order & 0xffffu)) : order;
                ready[paths[node->id].Category()].Push(ReadyQueue::MakeKey(priority, uint32_t(node->id)));
            }
        }

        m_sortedNodes.clear();

        bool openCompute = false;

        while (m_sortedNodes.size() != m_nodeCount)
        {
            uint32_t selected = 0;

            for (uint32_t rank = 0; rank < ready.size(); ++rank)
            {
                // Fork path first, then open queue, then independent work before joins.
                selected = rank ^ (openCompute ? 2u : 0u);

                if (!ready[selected].Empty())
                {
                    break;
                }
            }

            VERIFY_EXPR(!ready[selected].Empty()); // The first version traversal proved this graph acyclic.

            const RDG_ID id = int32_t(ready[selected].Pop());

            m_sortedNodes.push_back(id);

            openCompute = paths[id].compute;

            for (uint32_t edge : adjacency[id])
            {
                const RDG_ID next = m_dependencies[edge].destination;

                if (--m_inDegrees[next] == 0)
                {
                    const uint32_t order    = readyOrder++;
                    const uint32_t joinRank = paths[next].earliestJoin < 0xffffu ? paths[next].earliestJoin : 0xffffu;
                    const uint32_t priority = paths[next].compute ? ((joinRank << 16u) | (order & 0xffffu)) : order;
                    ready[paths[next].Category()].Push(ReadyQueue::MakeKey(priority, uint32_t(next)));
                }
            }
        }
    }
}

bool RenderGraph::RequirePresentationState(RHITexture* texture)
{
    bool valid =
        Check(!m_inExecution
                  && (m_executionState == RDGExecutionState::eRecorded || m_executionState == RDGExecutionState::eCompiled),
              RDGErrorCode::eLifecycle, "Presentation requires an ended graph and a color backbuffer");
    RDGResourceManager::Allocation* resource = nullptr;
    if (valid && texture != nullptr)
    {
        resource =
            const_cast<RDGResourceManager::Allocation*>(m_executionState == RDGExecutionState::eRecorded
                                                            ? m_resourceManager.ImportTextureAllocation(texture, true)
                                                            : m_resourceManager.FindResourceByStableId(texture->GetStableId()));
        valid = Check(resource != nullptr && resource->imported && resource->type == RDGResourceType::eTexture,
                      RDGErrorCode::eBinding, "Presenting graph must access its imported color backbuffer");
    }
    if (valid && texture != nullptr)
    {
        valid = Check(m_executionState != RDGExecutionState::eCompiled || resource->hasFinalState, RDGErrorCode::eLifecycle,
                      "Declare presentation before compiling the graph");
    }
    if (valid && texture != nullptr)
    {
        resource->hasFinalState                = true;
        resource->finalTextureState.accessMode = RHIAccessMode::eReadWrite;
        resource->finalTextureState.usage      = RHITextureUsage::eColorAttachment;
        resource->finalTextureState.stages =
            RHIFlags<RHIPipelineStageFlagBits>(RHIPipelineStageFlagBits::eColorAttachmentOutput);
    }
    return valid;
}

bool RenderGraph::AppendRequiredFinalStates()
{
    bool valid = true;
    for (RDGResourceManager::Allocation* resource : m_resourceManager.m_resources)
    {
        if (resource->hasFinalState)
        {
            valid = Check(resource->usageFlags.HasFlag(uint32_t(RHITextureUsageFlagBits::eColorAttachment)),
                          RDGErrorCode::eBinding, "Presenting backbuffer requires color attachment usage");
            if (!valid)
            {
                break;
            }
            RDGPassNode* node = AllocNode<RDGPassNode>(sizeof(RDGPassNode));
            node->type        = RDGNodeType::eTransferPass;
            node->tag         = "RDG.PresentState";
            node->neverCull   = true;
            node->selfStages  = resource->finalTextureState.stages;
            node->passDescIdx = static_cast<int32_t>(m_pendingTransferPassDescs.size());
            m_pendingTransferPassDescs.push_back({node->tag});
            RDGTransferPass* pass = ZEN_NEW() RDGTransferPass();
            pass->passTag         = node->tag;
            node->pCompiledPass   = pass;
            m_compiledXferPasses.push_back(pass);
            RDGAccess access{};
            access.finalStateOnly          = true;
            access.nodeId                  = node->id;
            access.resourceId              = resource->id;
            access.accessMode              = resource->finalTextureState.accessMode;
            access.textureUsage            = resource->finalTextureState.usage;
            access.pipelineStages          = resource->finalTextureState.stages;
            access.accessFlags             = RHITextureUsageToAccessFlagBits(access.textureUsage, access.accessMode);
            access.textureSubResourceRange = FullRange(resource);
            for (const RDGAccess& prior : m_accesses)
            {
                if (prior.resourceId == resource->id)
                {
                    m_dependencies.push_back({prior.nodeId, node->id, resource->id, -1, RDGDependencyReason::eLayoutChange,
                                              access.textureSubResourceRange});
                }
            }
            node->accessOffset = static_cast<uint32_t>(m_accesses.size());
            node->accessCount  = 1;
            ++resource->accessCount;
            m_accesses.push_back(access);
            m_sortedNodes.push_back(node->id);
        }
    }
    return valid;
}

bool RenderGraph::ValidateRequiredFinalStates()
{
    bool valid = true;
    for (const RDGResourceManager::Allocation* resource : m_resourceManager.m_resources)
    {
        if (resource->hasFinalState)
        {
            const RDGAccess*      last  = nullptr;
            RHICommandContextType queue = RHICommandContextType::eMax;
            for (const RDGSubmissionGroup& group : m_schedule.groups)
            {
                for (const RDGScheduledPass& pass : group.passes)
                {
                    const RDGNodeBase* node = GetNodeBaseById(pass.nodeId);
                    for (uint32_t i = 0; i < node->accessCount; ++i)
                    {
                        const RDGAccess& access = m_accesses[node->accessOffset + i];
                        if (access.resourceId == resource->id)
                        {
                            last  = &access;
                            queue = group.queue;
                        }
                    }
                }
            }
            valid = Check(last != nullptr && queue == RHICommandContextType::eGraphics
                              && last->textureUsage == RHITextureUsage::eColorAttachment
                              && last->accessMode == RHIAccessMode::eReadWrite
                              && last->pipelineStages.HasFlag(RHIPipelineStageFlagBits::eColorAttachmentOutput),
                          RDGErrorCode::eBinding, "Presenting graph must finish in color attachment state on graphics");
            if (!valid)
            {
                break;
            }
        }
    }
    return valid;
}

bool RenderGraph::SetOptimizations(bool cullPasses, bool reuseAllocations)
{
    bool result{};

    if (Check(m_executionState == RDGExecutionState::eIdle, RDGErrorCode::eLifecycle, "Set RDG optimizations before Begin"))
    {
        m_cullPasses       = cullPasses;

        m_reuseAllocations = reuseAllocations;

        result             = true;
    }

    return result;
}

void RenderGraph::DetermineLiveness()
{
    HeapVector<HeapVector<RDG_ID>> predecessors(m_nodeCount);

    for (RDGDependency const& dependency : m_dependencies)
    {
        // WAR orders storage reuse; it does not make an otherwise dead reader observable.
        // Keep prior writers conservatively: partial writes may preserve predecessor contents.
        if (dependency.reason != RDGDependencyReason::eWriteAfterRead)
        {
            predecessors[dependency.destination].push_back(dependency.source);
        }
    }

    HeapVector<RDG_ID> work;

    for (RDGNodeBase* base : m_nodes)
    {
        RDGPassNode* node = static_cast<RDGPassNode*>(base);

        node->live        = !m_cullPasses || node->neverCull || node->requireDefinedContents;

        for (RDGVersionAccess const& access : node->versionAccesses)
        {
            node->live |= access.writes && m_resourceManager.FindResourceByIdx(access.resourceId)->imported;
        }

        if (node->live)
        {
            work.push_back(node->id);
        }
    }

    while (!work.empty())
    {
        RDG_ID const id = work.back();

        work.pop_back();

        for (RDG_ID const previous : predecessors[id])
        {
            RDGPassNode* node = static_cast<RDGPassNode*>(GetNodeBaseById(previous));

            if (!node->live)
            {
                node->live = true;

                work.push_back(previous);
            }
        }
    }

    m_sortedNodes.erase(
        std::remove_if(m_sortedNodes.begin(), m_sortedNodes.end(),
                       [this](RDG_ID id) { return !static_cast<const RDGPassNode*>(GetNodeBaseById(id))->live; }),
        m_sortedNodes.end());

    m_dependencies.erase(std::remove_if(m_dependencies.begin(), m_dependencies.end(),
                                        [this](const RDGDependency& edge) {
                                            return !static_cast<const RDGPassNode*>(GetNodeBaseById(edge.source))->live
                                                || !static_cast<const RDGPassNode*>(GetNodeBaseById(edge.destination))->live;
                                        }),
                         m_dependencies.end());

    HashMap<uint64_t, bool> edges;

    for (RDGDependency const& dependency : m_dependencies)
    {
        edges.emplace(CreateNodePairKey(dependency.source, dependency.destination), true);
    }

    m_compileStats.dependencyEdgeCount = uint32_t(edges.size());

    for (RDGResourceManager::Allocation* resource : m_resourceManager.m_resources)
    {
        resource->liveAccessCount = 0;

        resource->firstUse        = UINT32_MAX;

        resource->lastUse         = 0;
    }

    for (uint32_t order = 0; order < m_sortedNodes.size(); ++order)
    {
        const RDGNodeBase* node = GetNodeBaseById(m_sortedNodes[order]);

        for (uint32_t i = 0; i < node->accessCount; ++i)
        {
            RDGResourceManager::Allocation* resource =
                m_resourceManager.m_resources[m_accesses[node->accessOffset + i].resourceId];

            ++resource->liveAccessCount;

            resource->firstUse = std::min(resource->firstUse, order);

            resource->lastUse  = order;
        }
    }
}

void RenderGraph::BuildCompiledNodeList()
{
    m_compiledNodes.clear();

    const uint32_t edgeCount           = m_compileStats.dependencyEdgeCount;

    m_compileStats                     = {};

    m_compileStats.dependencyEdgeCount = edgeCount;

    m_compiledNodes.reserve(m_nodeCount);

    for (RDG_ID id : m_sortedNodes)
    {
        const RDGPassNode* node          = static_cast<const RDGPassNode*>(GetNodeBaseById(id));

        RDGCompiledNode& compiled        = m_compiledNodes.emplace_back();

        compiled.nodeId                  = id;

        compiled.queuePreference         = node->queuePreference;

        compiled.asyncComputeEligibility = m_pRenderDevice->ResolveAsyncComputeEligibility(*this, *node);
    }

    m_compileStats.nodeCount       = uint32_t(m_sortedNodes.size());

    m_compileStats.passCount       = uint32_t(m_sortedNodes.size());

    m_compileStats.culledPassCount = m_nodeCount - uint32_t(m_sortedNodes.size());

    for (const RDGResourceManager::Allocation* resource : m_resourceManager.m_resources)
    {
        m_compileStats.liveResourceCount += resource->liveAccessCount != 0;
    }

    m_compileStats.resourceCount = static_cast<uint32_t>(m_resourceManager.m_resources.size());
}

namespace
{
bool ConsumersDependOnPass(uint32_t                              pass,
                           const HeapVector<uint32_t>&           consumers,
                           const HeapVector<HeapVector<RDG_ID>>& successors,
                           HeapVector<uint32_t>&                 visited,
                           HeapVector<uint32_t>&                 pending)
{
    if (visited.empty())
    {
        visited = HeapVector<uint32_t>(successors.size(), UINT32_MAX);
    }

    pending.clear();

    pending.push_back(pass);

    visited[pass]    = pass;

    size_t remaining = consumers.size();

    while (!pending.empty() && remaining != 0)
    {
        const uint32_t current = pending.back();

        pending.pop_back();

        for (RDG_ID next : successors[current])
        {
            if (visited[next] != pass)
            {
                visited[next] = pass;

                pending.push_back(uint32_t(next));

                if (std::binary_search(consumers.begin(), consumers.end(), uint32_t(next)))
                {
                    --remaining;
                }
            }
        }
    }

    return remaining == 0;
}

bool GroupHasPredecessor(const HeapVector<RDGSubmissionGroup>& groups, uint32_t group, uint32_t predecessor)
{
    bool found = false;

    if (predecessor < group)
    {
        HeapVector<uint32_t> pending{group};

        HeapVector<uint8_t> visited(groups.size());

        while (!pending.empty() && !found)
        {
            const uint32_t current = pending.back();

            pending.pop_back();

            for (uint32_t prior : groups[current].predecessors)
            {
                found |= prior == predecessor;

                if (prior > predecessor && !visited[prior])
                {
                    visited[prior] = 1;

                    pending.push_back(prior);
                }
            }
        }
    }

    return found;
}

} // namespace

RDGAccess RenderGraph::GetInitialScheduleAccess(RDG_ID id, const ResourceStateTracker& tracker) const
{
    RDGAccess result;

    result.resourceId                              = id;

    const RDGResourceManager::Allocation* resource = m_resourceManager.FindResourceByIdx(id);

    if (resource->type == RDGResourceType::eTexture)
    {
        const RDGTextureResourceState state = InitialTextureState(resource, tracker);

        result.textureUsage                 = state.usage;

        result.accessMode                   = state.accessMode;

        result.pipelineStages               = state.pipelineStages | state.writer.stages;

        result.accessFlags             = RHITextureUsageToAccessFlagBits(state.usage, state.accessMode) | state.writer.access;

        result.textureSubResourceRange = FullRange(resource);
    }
    else if (resource->type == RDGResourceType::eAccelerationStructure)
    {
        const RDGAccelerationStructureResourceState state =
            tracker.GetAccelerationStructureState(resource->pAccelerationStructure);
        result.accessMode     = state.accessMode;
        result.pipelineStages = state.pipelineStages | state.writer.stages;
        if (state.accessMode != RHIAccessMode::eNone)
        {
            result.bufferUsage.SetFlag(RHIBufferUsageFlagBits::eAccelerationStructureStorage);
            result.accessFlags = RHIBufferUsageToAccessFlagBits(RHIBufferUsage::eAccelerationStructureStorage, state.accessMode)
                               | state.writer.access;
        }
    }
    else
    {
        const RDGBufferResourceState state = InitialBufferState(resource, tracker);

        result.accessMode                  = state.accessMode;

        result.bufferUsage                 = state.usage;

        result.pipelineStages              = state.pipelineStages | state.writer.stages;

        result.accessFlags                 = state.writer.access;

        result.accessFlags.SetFlag(RHIBufferUsageToAccessFlagBits(state.usage, state.accessMode, state.pipelineStages));
    }

    return result;
}

bool RenderGraph::CanPlanOnTransferQueue(const ResourceStateTracker& tracker) const
{
    bool compatible = true;

    for (const RDGCompiledNode& compiled : m_compiledNodes)
    {
        const RDGPassNode* node = static_cast<const RDGPassNode*>(GetNodeBaseById(compiled.nodeId));

        compatible              = node->type == RDGNodeType::eTransferPass && TransferStages(node->selfStages)
                               && static_cast<const RDGTransferPass*>(node->pCompiledPass)->queueCapabilities.transfer;

        for (uint32_t i = 0; compatible && i < node->accessCount; ++i)
        {
            const RDGAccess initial = GetInitialScheduleAccess(m_accesses[node->accessOffset + i].resourceId, tracker);

            compatible              = TransferStages(initial.pipelineStages);
        }

        if (!compatible)
        {
            break;
        }
    }

    return compatible;
}

void RenderGraph::BuildScheduleDependencies(const ResourceStateTracker& tracker)
{
    m_schedule.dependencies = m_dependencies;

    struct LayoutEpoch
    {
        bool               initialized{false};
        RHITextureUsage    usage{RHITextureUsage::eNone};
        RDG_ID             transitionOwner;
        HeapVector<RDG_ID> users;
    };

    HeapVector<LayoutEpoch> layouts(m_resourceManager.m_resources.size());

    for (const RDGCompiledNode& compiled : m_compiledNodes)
    {
        const RDGNodeBase* node = GetNodeBaseById(compiled.nodeId);

        for (uint32_t i = 0; i < node->accessCount; ++i)
        {
            const RDGAccess& access                        = m_accesses[node->accessOffset + i];

            const RDGResourceManager::Allocation* resource = m_resourceManager.FindResourceByIdx(access.resourceId);

            if (resource->type == RDGResourceType::eTexture)
            {
                LayoutEpoch& epoch = layouts[access.resourceId];

                if (!epoch.initialized)
                {
                    epoch.initialized = true;

                    epoch.usage       = InitialTextureState(resource, tracker).usage;
                }

                const bool change = RHITextureUsageToLayout(epoch.usage) != RHITextureUsageToLayout(access.textureUsage);

                // All readers of the old layout must finish before a layout change. Subsequent
                // readers of the new layout wait for its single establishing pass, even if read-only.
                HeapVector<RDG_ID> sources;

                if (change)
                {
                    sources = std::move(epoch.users);

                    epoch.users.clear();

                    epoch.transitionOwner = node->id;
                }
                else if (epoch.transitionOwner.IsValid())
                {
                    sources.push_back(epoch.transitionOwner);
                }

                for (RDG_ID source : sources)
                {
                    if (source != node->id)
                    {
                        RDGDependency dependency{source, node->id, resource->id, -1, RDGDependencyReason::eLayoutChange};

                        dependency.textureRange = FullRange(resource);

                        m_schedule.dependencies.push_back(dependency);
                    }
                }

                epoch.usage = access.textureUsage;

                epoch.users.push_back(node->id);
            }
        }
    }
}

void RenderGraph::BuildSubmissionGroups(bool transferCompatible)
{
    const RHIQueueCapabilities& queues     = m_pRenderDevice->GetQueueCapabilities();

    const RHICommandContextType contexts[] = {RHICommandContextType::eGraphics, RHICommandContextType::eAsyncCompute,
                                              RHICommandContextType::eTransfer};

    SmallVector<uint32_t, size_t(RHICommandContextType::eMax)> lastGroups(static_cast<size_t>(RHICommandContextType::eMax));

    std::fill(lastGroups.begin(), lastGroups.end(), UINT32_MAX);

    HeapVector<uint32_t> nodeGroups(m_nodeCount, UINT32_MAX);

    HeapVector<HeapVector<RDG_ID>> predecessors(m_nodeCount);

    HeapVector<HeapVector<RDG_ID>> successors(m_nodeCount);

    HeapVector<HeapVector<uint32_t>> consumers(m_nodeCount);

    HeapVector<RHICommandContextType> plannedQueues(m_nodeCount, RHICommandContextType::eGraphics);

    HeapVector<uint8_t> sealed;

    HeapVector<uint32_t> visitedConsumers;

    HeapVector<uint32_t> pendingConsumers;

    for (const RDGDependency& dependency : m_schedule.dependencies)
    {
        predecessors[dependency.destination].push_back(dependency.source);

        successors[dependency.source].push_back(dependency.destination);
    }

    for (const RDGCompiledNode& compiled : m_compiledNodes)
    {
        plannedQueues[compiled.nodeId] = compiled.asyncComputeEligibility == RDGAsyncComputeEligibility::eEligible
                                           ? RHICommandContextType::eAsyncCompute
                                       : transferCompatible ? RHICommandContextType::eTransfer
                                                            : RHICommandContextType::eGraphics;
    }

    // Track each pass's first foreign consumers. A later pass can extend an open
    // group only when all of its earlier consumers already depend on that pass.
    for (size_t i = m_compiledNodes.size(); i > 0; --i)
    {
        const RDG_ID node = m_compiledNodes[i - 1].nodeId;

        for (RDG_ID next : successors[node])
        {
            if (plannedQueues[node] != plannedQueues[next])
            {
                IncludeDependencyId(consumers[node], uint32_t(next));
            }
            else
            {
                for (uint32_t consumer : consumers[next])
                {
                    IncludeDependencyId(consumers[node], consumer);
                }
            }
        }

        std::sort(consumers[node].begin(), consumers[node].end());
    }

    for (RDGCompiledNode& compiled : m_compiledNodes)
    {
        const RHICommandContextType queue = plannedQueues[compiled.nodeId];

        const uint32_t equivalence        = queues.queueIds[size_t(contexts[size_t(queue)])];

        HeapVector<uint32_t> incoming;

        for (RDG_ID predecessor : predecessors[compiled.nodeId])
        {
            IncludeDependencyId(incoming, nodeGroups[predecessor]);
        }

        uint32_t groupId = lastGroups[size_t(queue)];

        bool append      = groupId != UINT32_MAX && !sealed[groupId];

        if (append)
        {
            const HeapVector<uint32_t>& previous = consumers[m_schedule.groups[groupId].passes.back().nodeId];

            const HeapVector<uint32_t>& next     = consumers[compiled.nodeId];

            append                               = std::includes(next.begin(), next.end(), previous.begin(), previous.end());

            if (!append && !next.empty())
            {
                append =
                    ConsumersDependOnPass(uint32_t(compiled.nodeId), previous, successors, visitedConsumers, pendingConsumers);
            }

            // After a successful append, the new pass's frontier dominates the old
            // frontier, so the last pass continues to represent the whole group's consumers.
        }

        for (uint32_t predecessor : incoming)
        {
            if (append && predecessor != groupId)
            {
                // Never pull a new foreign wait in front of work already assigned to a group.
                append = GroupHasPredecessor(m_schedule.groups, groupId, predecessor);
            }
        }

        if (!append)
        {
            for (size_t i = 0; i < lastGroups.size(); ++i)
            {
                if (queues.queueIds[size_t(contexts[i])] == equivalence)
                {
                    IncludeDependencyId(incoming, lastGroups[i]);
                }
            }

            groupId                   = uint32_t(m_schedule.groups.size());

            RDGSubmissionGroup& group = m_schedule.groups.emplace_back();

            group.id                  = groupId;

            group.queue               = queue;

            group.queueEquivalenceId  = equivalence;

            std::sort(incoming.begin(), incoming.end());

            group.predecessors = std::move(incoming);

            for (uint32_t predecessor : group.predecessors)
            {
                // Once another group consumes this signal, do not postpone it by appending work.
                sealed[predecessor] = 1;
            }

            sealed.push_back(0);

            lastGroups[size_t(queue)] = groupId;
        }

        RDGSubmissionGroup& group = m_schedule.groups[groupId];

        group.passes.push_back({compiled.nodeId, compiled.queuePreference, compiled.asyncComputeEligibility});

        compiled.plannedQueue       = queue;

        compiled.submissionGroup    = groupId;

        nodeGroups[compiled.nodeId] = groupId;
    }

    uint32_t usedQueues = 0;

    for (uint32_t last : lastGroups)
    {
        usedQueues += last != UINT32_MAX;
    }

    // Conservative even when logical queue classes alias one native queue.
    m_schedule.usesMultipleQueues    = usedQueues > 1;

    m_schedule.allowsAllocationReuse = m_reuseAllocations;
}

bool RenderGraph::OrderSubmissionGroups()
{
    bool valid = true;

    if (m_schedule.usesMultipleQueues && m_schedule.groups.size() > 2)
    {
        HeapVector<HeapVector<uint32_t>> successors(m_schedule.groups.size());

        HeapVector<uint32_t> remaining(m_schedule.groups.size());

        ReadyQueue ready[size_t(RHICommandContextType::eMax)];

        HeapVector<uint32_t> order;

        order.reserve(m_schedule.groups.size());

        for (const RDGSubmissionGroup& group : m_schedule.groups)
        {
            remaining[group.id] = uint32_t(group.predecessors.size());

            for (uint32_t predecessor : group.predecessors)
            {
                successors[predecessor].push_back(group.id);
            }

            if (remaining[group.id] == 0)
            {
                ready[size_t(group.queue)].Push(group.id);
            }
        }

        while (order.size() < m_schedule.groups.size())
        {
            uint32_t selected = UINT32_MAX;

            bool sameQueue    = false;

            // Only ready groups can extend the current native-queue run. Original IDs
            // break ties, preserving deterministic order across builds and queue aliases.
            for (const ReadyQueue& queue : ready)
            {
                if (!queue.Empty())
                {
                    const uint32_t candidate = queue.Top();

                    const bool matches       = !order.empty()
                                            && m_schedule.groups[candidate].queueEquivalenceId
                                                   == m_schedule.groups[order.back()].queueEquivalenceId;

                    if (selected == UINT32_MAX || (matches && !sameQueue) || (matches == sameQueue && candidate < selected))
                    {
                        selected  = candidate;

                        sameQueue = matches;
                    }
                }
            }

            if (selected == UINT32_MAX)
            {
                break;
            }

            ready[size_t(m_schedule.groups[selected].queue)].Pop();

            order.push_back(selected);

            for (uint32_t successor : successors[selected])
            {
                if (--remaining[successor] == 0)
                {
                    ready[size_t(m_schedule.groups[successor].queue)].Push(successor);
                }
            }
        }

        valid = Check(order.size() == m_schedule.groups.size(), RDGErrorCode::eDependencyCycle,
                      "Submission groups have an incomplete dependency schedule");

        if (valid)
        {
            HeapVector<uint32_t> remap(order.size());

            HeapVector<RDGSubmissionGroup> groups;

            groups.reserve(order.size());

            for (uint32_t previous : order)
            {
                remap[previous] = uint32_t(groups.size());

                groups.push_back(std::move(m_schedule.groups[previous]));

                RDGSubmissionGroup& group = groups.back();

                group.id                  = remap[previous];

                for (uint32_t& predecessor : group.predecessors)
                {
                    predecessor = remap[predecessor];
                }

                std::sort(group.predecessors.begin(), group.predecessors.end());
            }

            m_schedule.groups = std::move(groups);

            for (RDGCompiledNode& compiled : m_compiledNodes)
            {
                compiled.submissionGroup = remap[compiled.submissionGroup];
            }
        }
    }

    return valid;
}

HeapVector<uint32_t> RenderGraph::GetResourceQueueMasks() const
{
    HeapVector<uint32_t> masks(m_resourceManager.m_resources.size());

    for (const RDGCompiledNode& compiled : m_compiledNodes)
    {
        const RDGNodeBase* node = GetNodeBaseById(compiled.nodeId);

        for (uint32_t i = 0; i < node->accessCount; ++i)
        {
            masks[m_accesses[node->accessOffset + i].resourceId] |= 1u << uint32_t(compiled.plannedQueue);
        }
    }

    return masks;
}

bool RenderGraph::ValidateSchedule()
{
    bool valid = true;

    if (m_compileStats.reusedAllocationCount != 0)
    {
        struct PhysicalUses
        {
            uint32_t queues{0};

            uint32_t allocations{0};
        };

        FlatHashMap<uint64_t, PhysicalUses> uses;

        const HeapVector<uint32_t> queueMasks = GetResourceQueueMasks();

        for (const RDGResourceManager::Allocation* resource : m_resourceManager.m_resources)
        {
            const RHIResource* physical = resource->GetPhysicalResource();

            if (!resource->imported && resource->liveAccessCount != 0 && physical != nullptr)
            {
                PhysicalUses& use  = uses[physical->GetStableId()];

                use.queues        |= queueMasks[resource->id];

                ++use.allocations;
            }
        }

        for (const std::pair<const uint64_t, PhysicalUses>& entry : uses)
        {
            valid = Check(entry.second.allocations < 2 || std::has_single_bit(entry.second.queues), RDGErrorCode::eAllocation,
                          "Reused transient allocation spans multiple queues after schedule refresh");

            if (!valid)
            {
                break;
            }
        }
    }

    HeapVector<uint32_t> nodeGroups(m_nodeCount, UINT32_MAX);

    HeapVector<uint32_t> positions(m_nodeCount, UINT32_MAX);

    uint32_t count = 0;

    for (const RDGSubmissionGroup& group : m_schedule.groups)
    {
        valid = valid && Check(!group.passes.empty(), RDGErrorCode::eBinding, "Empty RDG submission group");

        for (uint32_t predecessor : group.predecessors)
        {
            valid = valid
                 && Check(predecessor < group.id, RDGErrorCode::eDependencyCycle,
                          "Submission groups are not in topological order");
        }

        for (const RDGScheduledPass& pass : group.passes)
        {
            valid                   = valid
                                   && Check(nodeGroups[pass.nodeId] == UINT32_MAX, RDGErrorCode::eBinding,
                                            "Pass occurs in multiple submission groups");

            nodeGroups[pass.nodeId] = group.id;

            positions[pass.nodeId]  = count++;
        }
    }

    valid =
        valid && Check(count == m_compiledNodes.size(), RDGErrorCode::eBinding, "Schedule does not contain every live pass");

    for (const RDGDependency& dependency : m_schedule.dependencies)
    {
        const uint32_t source      = nodeGroups[dependency.source];

        const uint32_t destination = nodeGroups[dependency.destination];

        valid                      = valid
                                  && Check(source != UINT32_MAX && destination != UINT32_MAX
                                               && (source == destination ? positions[dependency.source] < positions[dependency.destination]
                                                                         : GroupHasPredecessor(m_schedule.groups, destination, source)),
                                           RDGErrorCode::eDependencyCycle, "Submission schedule lost a pass dependency");
    }

    return valid;
}

bool RenderGraph::BuildSchedule(const ResourceStateTracker& tracker, bool transferCompatible)
{
    m_schedule = {};

    BuildScheduleDependencies(tracker);

    BuildSubmissionGroups(transferCompatible);

    return OrderSubmissionGroups() && ValidateSchedule() && ValidateRequiredFinalStates();
}

bool RenderGraph::ValidateCompiledGraph()
{
    bool valid = true;

    valid      = Check(m_nodes.size() == m_nodeCount && m_compiledNodes.size() == m_sortedNodes.size(), RDGErrorCode::eBinding,
                       "RDG compiled node count mismatch");

    if (valid)
    {
        for (const RDGNodeBase* base : m_nodes)
        {
            const RDGPassNode* node = static_cast<const RDGPassNode*>(base);

            if (!node->live)
            {
                continue;
            }

            valid = Check(node->pCompiledPass != nullptr, RDGErrorCode::eAllocation, "Uncompiled RDG pass");

            valid = valid
                 && Check(IsValidQueuePreference(node->queuePreference)
                              && node->pCompiledPass->queuePreference == node->queuePreference
                              && (node->type != RDGNodeType::eGraphicsPass
                                  || node->queuePreference == RDGQueuePreference::eDefault),
                          RDGErrorCode::eBinding, "Compiled RDG queue preference mismatch");

            valid = valid
                 && (Check(uint64_t(node->accessOffset) + node->accessCount <= m_accesses.size(), RDGErrorCode::eBinding,
                           "Invalid access slice"));

            if (valid)
            {
                for (uint32_t i = 0; i < node->accessCount; ++i)
                {
                    RDGAccess const& access = m_accesses[node->accessOffset + i];

                    valid =
                        Check(access.nodeId == node->id && m_resourceManager.FindResourceByIdx(access.resourceId) != nullptr,
                              RDGErrorCode::eBinding, "Invalid RDG resource access");

                    if (!valid)
                    {
                        break;
                    }
                }
            }

            if (!valid)
            {
                break;
            }
        }
    }

    return valid;
}

bool RenderGraph::CanExecuteOnTransferQueue(const ResourceStateTracker& tracker) const
{
    bool valid = true;

    for (RDGCompiledNode const& compiled : m_compiledNodes)
    {
        const RDGNodeBase* node = GetNodeBaseById(compiled.nodeId);

        valid = !(node->type != RDGNodeType::eTransferPass || !TransferStages(node->selfStages)
                  || !TransferStages(compiled.prologueSrcStages) || !TransferStages(compiled.prologueDstStages));

        if (valid)
        {
            const RDGPassNode* passNode = static_cast<const RDGPassNode*>(node);

            valid = static_cast<const RDGTransferPass*>(passNode->pCompiledPass)->queueCapabilities.transfer;

            if (valid)
            {
                for (RDGAccess const& access : compiled.initialResourceAccesses)
                {
                    const RDGResourceManager::Allocation* resource = m_resourceManager.FindResourceByIdx(access.resourceId);

                    RHIFlags<RHIPipelineStageFlagBits> stages =
                        resource->type == RDGResourceType::eTexture ? tracker.GetTextureState(resource->pTexture).pipelineStages
                        : resource->type == RDGResourceType::eAccelerationStructure
                            ? tracker.GetAccelerationStructureState(resource->pAccelerationStructure).pipelineStages
                            : tracker.GetBufferState(resource->pBuffer).pipelineStages;

                    valid = TransferStages(stages);

                    if (!valid)
                    {
                        break;
                    }
                }
            }
        }

        if (!valid)
        {
            break;
        }
    }

    return valid;
}

void RenderGraph::EmitCompiledNodeBarriers(RDGCompiledNode& compiled, ResourceStateTracker& tracker)
{
    // CompileGraph refreshes every prologue from persistent state before each execution.
    // Do not reconstruct barriers from the latest reader and lose the retained writer scope.
    HeapVector<RHIBufferTransition>& buffers    = compiled.prologueBufferTransitions;

    HeapVector<RHITextureTransition>& textures  = compiled.prologueTextureTransitions;

    m_recordedInitBarrierCount                 += compiled.initialBarrierCount;

    if (!compiled.prologueMemoryTransitions.empty() || !buffers.empty() || !textures.empty())
    {
        m_pCmdList->AddTransitions(compiled.prologueSrcStages, compiled.prologueDstStages, compiled.prologueMemoryTransitions,
                                   buffers, textures);
    }

    if (m_activeMetrics != nullptr)
    {
        m_activeMetrics->ObserveBarriers(*this, compiled, tracker, compiled.prologueSrcStages, compiled.prologueDstStages,
                                         buffers, textures, compiled.initialBarrierCount);
    }
}

void RenderGraph::UpdateResourceStatesForNodeAccesses(const RDGCompiledNode& compiled, ResourceStateTracker& tracker)
{
    const RDGNodeBase* node = GetNodeBaseById(compiled.nodeId);

    for (uint32_t i = 0; i < node->accessCount; ++i)
    {
        RDGAccess const& access                        = m_accesses[node->accessOffset + i];

        const RDGResourceManager::Allocation* resource = m_resourceManager.FindResourceByIdx(access.resourceId);

        if (resource->type == RDGResourceType::eTexture)
        {
            tracker.SetTextureState(resource->pTexture, AdvanceState(tracker.GetTextureState(resource->pTexture), access,
                                                                     compiled.prologueDstStages));
        }
        else if (resource->type == RDGResourceType::eAccelerationStructure)
        {
            tracker.SetAccelerationStructureState(
                resource->pAccelerationStructure,
                AdvanceState(tracker.GetAccelerationStructureState(resource->pAccelerationStructure), access,
                             compiled.prologueDstStages));
        }
        else
        {
            tracker.SetBufferState(resource->pBuffer,
                                   AdvanceState(tracker.GetBufferState(resource->pBuffer), access, compiled.prologueDstStages));
        }
    }
}

bool RenderGraph::Execute(VectorView<RHICommandList*>  lists,
                          ResourceStateTracker&        tracker,
                          HeapVector<RDGCompiledNode>& nodes,
                          bool                         grouped)
{
    bool valid = true;

    valid      = Check(m_executionState == RDGExecutionState::eCompiled, RDGErrorCode::eLifecycle, "Graph is not compiled");

    if (valid)
    {
        m_executionState             = RDGExecutionState::eExecuting;

        m_recordedInitBarrierCount   = 0;

        const RHIDeviceDesc& rhiDesc = GDynamicRHI->GetDeviceDesc();

        const bool markers           = rhiDesc.GPUProfilerMarkers() || rhiDesc.DeviceLossDiagnostics();

        for (RDGCompiledNode& compiled : nodes)
        {
            m_pCmdList = lists[grouped ? compiled.submissionGroup : 0];

            if (m_activeMetrics != nullptr)
            {
                m_activeMetrics->BeginNode(*this, compiled);
            }

            const RHIGPUTimingPtr gpuTiming = m_activeMetrics != nullptr ? m_activeMetrics->m_nodeGPUTiming : RHIGPUTimingPtr{};

            if (gpuTiming)
            {
                m_pCmdList->BeginGPUTiming(gpuTiming);
            }

            if (markers)
            {
                m_pCmdList->BeginDebugLabel(GetNodeBaseById(compiled.nodeId)->tag);
            }

            EmitCompiledNodeBarriers(compiled, tracker);

            valid = RunNode(GetNodeBaseById(compiled.nodeId));

            if (gpuTiming)
            {
                m_pCmdList->EndGPUTiming(gpuTiming);
            }

            if (markers)
            {
                m_pCmdList->EndDebugLabel();
            }

            if (valid)
            {
                UpdateResourceStatesForNodeAccesses(compiled, tracker);

                if (m_activeMetrics != nullptr)
                {
                    m_activeMetrics->EndNode();
                }
            }

            if (!valid)
            {
                break;
            }
        }
    }

    if (valid)
    {
        m_pCmdList       = nullptr;

        m_executionState = RDGExecutionState::eCompiled;
    }

    return valid;
}

bool RenderGraph::RunNode(RDGNodeBase* base)
{
    bool result       = false;

    RDGPassNode* node = static_cast<RDGPassNode*>(base);

    m_currentNode     = node->id;

    switch (node->type)
    {
        case RDGNodeType::eGraphicsPass:
            result = ExecuteGraphicsPass(static_cast<RDGGraphicsPass*>(node->pCompiledPass), node->cmdLambdaIdx);
            break;

        case RDGNodeType::eComputePass:
        case RDGNodeType::eRayTracingPass: result = ExecuteDispatchPass(node->pCompiledPass, node->cmdLambdaIdx); break;
        case RDGNodeType::eTransferPass:
            result = ExecuteTransferPass(static_cast<RDGTransferPass*>(node->pCompiledPass), node->cmdLambdaIdx);
            break;

        default: result = Fail(RDGErrorCode::eBinding, "Unknown RDG node type"); break;
    }

    return result;
}

bool RenderGraph::ExecuteGraphicsPass(RDGGraphicsPass* pass, uint32_t lambdaIndex)
{
    bool valid = true;

    valid = Check(pass != nullptr && pass->pRenderingLayout != nullptr, RDGErrorCode::eAllocation, "Invalid graphics pass");

    if (valid)
    {
        m_pCmdList->BeginRendering(pass->pRenderingLayout);

        m_pCmdList->BindPipeline(pass->pPipeline);

        m_pCmdList->SetShaderParameters(pass->shaderParameters);

        const Rect2<int>& area = pass->pRenderingLayout->renderArea;

        m_pCmdList->SetViewport(area.minX, area.minY, area.maxX, area.maxY);

        m_pCmdList->SetScissor(area.minX, area.minY, area.maxX, area.maxY);

        if (!pass->geometryBuffer.vertexBuffers.empty())
        {
            HeapVector<uint64_t> offsets(pass->geometryBuffer.vertexBuffers.size());

            m_pCmdList->BindVertexBuffers(pass->geometryBuffer.vertexBuffers, offsets);
        }

        if (lambdaIndex < m_passCmdLambdas.size())
        {
            RDGPassCmdEncoder encoder(
                m_pCmdList, pass, m_activeMetrics && m_activeMetrics->m_capture ? &m_activeMetrics->m_node : nullptr,
                &m_pendingGfxPassDescs[static_cast<RDGPassNode*>(GetNodeBaseById(m_currentNode))->passDescIdx]);

            m_passCmdLambdas[lambdaIndex](encoder);

            const RDGResult& result = encoder.GetResult();

            if (!result)
            {
                valid = Fail(result.code, "Pass '" + GetNodeBaseById(m_currentNode)->tag.ToString() + "': " + result.message);
            }

            valid = valid && (m_result);
        }

        if (valid)
        {
            m_pCmdList->EndRendering();
        }
    }

    return valid;
}

bool RenderGraph::ExecuteDispatchPass(RDGCompiledPass* compiled, uint32_t lambdaIndex)
{
    bool valid            = true;

    RDGDispatchPass* pass = static_cast<RDGDispatchPass*>(compiled);

    m_pCmdList->BindPipeline(pass->pPipeline);

    m_pCmdList->SetShaderParameters(pass->shaderParameters);

    if (lambdaIndex < m_passCmdLambdas.size())
    {
        RDGPassCmdEncoder encoder(
            m_pCmdList, pass, m_activeMetrics && m_activeMetrics->m_capture ? &m_activeMetrics->m_node : nullptr,
            &m_pendingDispatchPassDescs[static_cast<RDGPassNode*>(GetNodeBaseById(m_currentNode))->passDescIdx]);

        m_passCmdLambdas[lambdaIndex](encoder);

        const RDGResult& result = encoder.GetResult();

        if (!result)
        {
            valid = Fail(result.code, "Pass '" + GetNodeBaseById(m_currentNode)->tag.ToString() + "': " + result.message);
        }

        valid = valid && (m_result);
    }

    return valid;
}

bool RenderGraph::ExecuteTransferPass(RDGTransferPass*, uint32_t lambdaIndex)
{
    bool valid = true;

    if (lambdaIndex < m_passCmdLambdas.size())
    {
        RDGPassCmdEncoder encoder(m_pCmdList, nullptr,
                                  m_activeMetrics && m_activeMetrics->m_capture ? &m_activeMetrics->m_node : nullptr);

        m_passCmdLambdas[lambdaIndex](encoder);

        const RDGResult& result = encoder.GetResult();

        if (!result)
        {
            valid = Fail(result.code, "Pass '" + GetNodeBaseById(m_currentNode)->tag.ToString() + "': " + result.message);
        }

        valid = valid && (m_result);
    }

    return valid;
}

void RenderGraph::DestroyNode(RDGNodeBase* node)
{
    static_cast<RDGPassNode*>(node)->~RDGPassNode();
}

RDGGraphicsPass* RenderGraph::AcquireGraphicsPass()
{
    RDGGraphicsPass* result{};

    if (m_idleGfxPasses.empty())
    {
        result = ZEN_NEW() RDGGraphicsPass();
    }
    else
    {
        RDGGraphicsPass* pass = m_idleGfxPasses.back();

        m_idleGfxPasses.pop_back();

        m_idlePassBytes -= pass->GetStorageBytes();

        result           = pass;
    }

    return result;
}

RDGDispatchPass* RenderGraph::AcquireDispatchPass()
{
    RDGDispatchPass* result{};

    if (m_idleDispatchPasses.empty())
    {
        result = ZEN_NEW() RDGDispatchPass();
    }
    else
    {
        RDGDispatchPass* pass = m_idleDispatchPasses.back();

        m_idleDispatchPasses.pop_back();

        m_idlePassBytes -= pass->GetStorageBytes();

        result           = pass;
    }

    return result;
}

void RenderGraph::TrimCompiledPassStorage()
{
    for (RDGGraphicsPass* pass : m_idleGfxPasses)
    {
        ZEN_DELETE(pass);
    }

    for (RDGDispatchPass* pass : m_idleDispatchPasses)
    {
        ZEN_DELETE(pass);
    }

    m_idleGfxPasses.clear();

    m_idleDispatchPasses.clear();

    m_idlePassBytes = 0;
}

template <typename Pass> void RenderGraph::ReleaseCompiledPass(Pass* pass, HeapVector<Pass*>& idle)
{
    if (m_pRenderDevice != nullptr)
    {
        m_pRenderDevice->DeferDestroyPipeline(pass->pPipeline);
    }

    pass->pPipeline       = nullptr;

    pass->passTag         = {};

    pass->queuePreference = RDGQueuePreference::eDefault;

    pass->shaderParameters.Reset();

    pass->indirectBindings.clear();

    const size_t bytes = pass->GetStorageBytes();

    if (m_idleGfxPasses.size() + m_idleDispatchPasses.size() < cMaxIdlePassCount
        && bytes <= cMaxIdlePassBytes - m_idlePassBytes)
    {
        m_idlePassBytes += bytes;

        idle.push_back(pass);
    }
    else
    {
        ZEN_DELETE(pass);
    }
}

void RenderGraph::ReleaseCompiledShaderPasses()
{
    // Reverse release preserves recording-order storage reuse for similar consecutive frames.
    for (size_t i = m_compiledGfxPasses.size(); i > 0; --i)
    {
        RDGGraphicsPass* pass = m_compiledGfxPasses[i - 1];

        if (m_pRenderDevice != nullptr)
        {
            m_pRenderDevice->ReleaseRenderingLayout(pass->pRenderingLayout);
        }

        pass->pRenderingLayout = nullptr;

        pass->geometryBuffer.vertexBuffers.clear();

        pass->geometryBuffer.pIndexBuffer      = nullptr;

        pass->geometryBuffer.indexBufferFormat = DataFormat::eR32UInt;

        pass->geometryBuffer.indexBufferOffset = 0;

        for (RHIPipeline* pipeline : pass->pipelineVariants)
        {
            if (m_pRenderDevice != nullptr)
            {
                m_pRenderDevice->DeferDestroyPipeline(pipeline);
            }
        }
        pass->pipelineVariants.clear();

        ReleaseCompiledPass(pass, m_idleGfxPasses);
    }

    for (size_t i = m_compiledDispatchPasses.size(); i > 0; --i)
    {
        ReleaseCompiledPass(m_compiledDispatchPasses[i - 1], m_idleDispatchPasses);
    }

    m_compiledGfxPasses.clear();

    m_compiledDispatchPasses.clear();

    for (RDGNodeBase* base : m_nodes)
    {
        RDGPassNode* node = static_cast<RDGPassNode*>(base);

        if (node->type != RDGNodeType::eTransferPass)
        {
            node->pCompiledPass = nullptr;
        }
    }
}

void RenderGraph::ResetBuildState()
{
    if (m_inExecution)
    {
        Fail(RDGErrorCode::eLifecycle, "Cannot reset an executing graph");
    }
    else
    {
        m_sceneDispatch = false;
        ++m_buildGeneration;

        m_openTransferRecorders = 0;

        ReleaseCompiledShaderPasses();

        for (RDGTransferPass* pass : m_compiledXferPasses)
        {
            ZEN_DELETE(pass);
        }

        m_compiledGfxPasses.clear();

        m_compiledDispatchPasses.clear();

        m_compiledXferPasses.clear();

        m_pendingGfxPassDescs.clear();

        m_pendingDispatchPassDescs.clear();

        m_pendingTransferPassDescs.clear();

        m_passCmdLambdas.clear();

        for (RDGNodeBase* node : m_nodes)
        {
            DestroyNode(node);
        }

        m_nodes.clear();

        m_resourceManager.ReleaseTransientResources();

        m_resourceManager.Reset();

        m_poolAlloc.Reset();

        m_compiledNodes.clear();

        m_sortedNodes.clear();

        m_accesses.clear();

        m_pendingContentWarnings.clear();

        m_warnings.clear();

        m_finalContents.clear();

        m_transientRTMap.clear();

        m_inDegrees.clear();

        m_dependencies.clear();

        m_schedule       = {};

        m_nodeCount      = 0;

        m_pCmdList       = nullptr;

        m_compileStats   = {};

        m_executionState = RDGExecutionState::eIdle;
    }
}

void RenderGraph::Destroy()
{
    ResetBuildState();

    TrimCompiledPassStorage();

    m_resourceManager.Destroy(m_pRenderDevice);
}

bool RenderGraph::Reset()
{
    bool result{};

    if (m_inExecution)
    {
        result = Fail(RDGErrorCode::eLifecycle, "Cannot reset an executing graph");
    }
    else
    {
        ResetBuildState();

        m_result = {};

        result   = true;
    }

    return result;
}

bool RenderGraph::Begin()
{
    bool result{};

    if (m_executionState == RDGExecutionState::eBuilding || m_inExecution)
    {
        result = Fail(RDGErrorCode::eLifecycle, "RenderGraph::Begin called twice or during execution");
    }
    else
    {
        ResetBuildState();

        m_result         = {};

        m_executionState = RDGExecutionState::eBuilding;

        result           = true;
    }

    return result;
}

bool RenderGraph::End()
{
    bool result{};

    if (m_result)
    {
        if (m_executionState != RDGExecutionState::eBuilding)
        {
            result = Fail(RDGErrorCode::eLifecycle, "RenderGraph::End requires Begin");
        }
        else if (m_openTransferRecorders != 0)
        {
            result = Fail(RDGErrorCode::eLifecycle, "End requires transfer recorders to leave scope");
        }
        else if (!m_resourceManager.DeclareExtractions() || !FinalizeResourceVersions())
        {
            result = false;
        }
        else
        {
            uint64_t accessCount = 0;

            for (const RDGNodeBase* node : m_nodes)
            {
                accessCount += node->accessCount;
            }

            if (!Check(accessCount <= std::numeric_limits<uint32_t>::max(), RDGErrorCode::eRange,
                       "RenderGraph has too many resource accesses"))
            {
                result = false;
            }
            else
            {
                m_accesses.reserve(static_cast<size_t>(accessCount));

                for (RDGNodeBase* base : m_nodes)
                {
                    RDGPassNode* node  = static_cast<RDGPassNode*>(base);

                    node->accessOffset = static_cast<uint32_t>(m_accesses.size());

                    for (RDGAccess const& access : node->pendingAccesses)
                    {
                        m_accesses.push_back(access);
                    }

                    node->pendingAccesses = {}; // Release recording storage after its one-time flatten.
                }

                m_executionState = RDGExecutionState::eRecorded;

                result           = true;
            }
        }
    }

    return result;
}
} // namespace zen::rc
