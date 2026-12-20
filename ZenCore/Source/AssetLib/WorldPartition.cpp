#include "AssetLib/WorldPartition.h"
#include <cmath>

namespace zen::asset
{
namespace
{
bool Finite(const glm::dvec3& value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

// Sweep the view through an expanded content box. The conservative corners
// cover diagonal crossings, and the segment covers cells passed between ticks.
bool Intersects(const zenasset::Bounds& bounds, const glm::dvec3& cell, const WorldInterest& interest, double distance)
{
    double first = 0, last = interest.leadSeconds;
    for (int axis = 0; axis < 3 && first <= last; ++axis)
    {
        const double lo    = cell[axis] + bounds.min[axis] - distance;
        const double hi    = cell[axis] + bounds.max[axis] + distance;
        const double speed = interest.metersPerSecond[axis];
        if (speed == 0)
        {
            if (lo > 0 || hi < 0)
            {
                last = -1;
            }
        }
        else
        {
            first = std::max(first, (speed > 0 ? lo : hi) / speed);
            last  = std::min(last, (speed > 0 ? hi : lo) / speed);
        }
    }
    return first <= last;
}
} // namespace

glm::dvec3 WorldFrame::Absolute(const Vec3& renderPosition) const
{
    return origin + glm::dvec3(renderPosition) / scale;
}

Vec3 WorldFrame::Relative(const glm::dvec3& absoluteMeters) const
{
    return Vec3((absoluteMeters - origin) * scale);
}

bool WorldFrame::Follow(const glm::dvec3& eye, double stepMeters)
{
    bool       valid = Finite(eye) && Finite(origin) && Finite(reference) && std::isfinite(scale) && scale > 0
                    && std::isfinite(stepMeters) && stepMeters >= 0;
    glm::dvec3 next  = origin;
    if (valid && stepMeters > 0 && glm::any(glm::greaterThan(glm::abs(eye - origin), glm::dvec3(.75 * stepMeters))))
    {
        // Snap from the original reference, never accumulate rounded offsets.
        next = reference + glm::round((eye - reference) / stepMeters) * stepMeters;
    }
    // Both the view translation and the shift applied to authored bounds
    // and lights must remain representable in the GPU frame.
    const glm::dvec3 limit(std::numeric_limits<float>::max());
    valid = valid && Finite(next) && glm::all(glm::lessThanEqual(glm::abs((eye - next) * scale), limit))
         && glm::all(glm::lessThanEqual(glm::abs((reference - next) * scale), limit));
    if (valid)
    {
        origin = next;
    }
    return valid;
}

glm::dmat4 ToWorldMatrix(const zenasset::Mat4& input)
{
    glm::dmat4 result(1);
    for (int i = 0; i < 4; ++i)
    {
        const zenasset::Vec4& column = input[i];
        result[i]                    = glm::dvec4(column.x, column.y, column.z, column.w);
    }
    return result;
}

glm::dvec3 WorldOrigin(const zenasset::WorldIndex& world)
{
    return {world.origin.x, world.origin.y, world.origin.z};
}

glm::dvec3 RelativeCellOrigin(const zenasset::WorldIndex& world, const zenasset::WorldCell& cell, const glm::dvec3& viewOrigin)
{
    const zenasset::WorldPoint offset = zenasset::CellOffset(world, cell);
    return (WorldOrigin(world) - viewOrigin) + glm::dvec3(offset.x, offset.y, offset.z);
}

bool RelativePlacement(const zenasset::Mat4& local, const glm::dvec3& relativeCellOrigin, zenasset::Mat4& result)
{
    const glm::dvec3 translation = relativeCellOrigin + glm::dvec3(local[3].x, local[3].y, local[3].z);
    const bool       valid = glm::all(glm::lessThanEqual(glm::abs(translation), glm::dvec3(std::numeric_limits<float>::max())));
    if (valid)
    {
        result    = local;
        result[3] = zenasset::Vec4(float(translation.x), float(translation.y), float(translation.z), local[3].w);
    }
    return valid;
}

zenasset::Status SelectWorldCells(const zenasset::WorldIndex&      world,
                                  std::span<const WorldInterest>   interests,
                                  std::span<const WorldActivation> previous,
                                  HeapVector<WorldActivation>&     result)
{
    zenasset::Status status;
    uint8_t          persistentUses = WorldRender;
    for (const WorldInterest& interest : interests)
    {
        if ((!interest.required.empty() && interest.required.size() != world.cells.size()) || !Finite(interest.position)
            || !Finite(interest.metersPerSecond) || !std::isfinite(interest.leadSeconds) || interest.leadSeconds < 0
            || !Finite(interest.position + interest.leadSeconds * interest.metersPerSecond)
            || !std::isfinite(interest.loadMeters) || !std::isfinite(interest.unloadMeters) || interest.loadMeters < 0
            || interest.unloadMeters < interest.loadMeters || !interest.uses
            || (interest.uses & ~(WorldRender | WorldCollision | WorldNavigation | WorldAudio | WorldSimulation)))
        {
            status = {zenasset::StatusCode::InvalidArgument, "Invalid position, distance or world interest"};
            break;
        }
        persistentUses |= interest.uses;
    }
    result.clear();
    size_t active = 0;
    for (uint32_t index = 0; status.Succeeded() && index < world.cells.size(); ++index)
    {
        const zenasset::WorldCell& cell = world.cells[index];
        const uint8_t held = active < previous.size() && previous[active].cell == index ? previous[active++].uses : 0;
        uint8_t       uses = cell.persistent ? persistentUses : 0;
        for (const WorldInterest& interest : interests)
        {
            if ((uses & interest.uses) != interest.uses)
            {
                const glm::dvec3 relative = RelativeCellOrigin(world, cell, interest.position);
                if ((!interest.required.empty() && interest.required[index])
                    || Intersects(cell.bounds, relative, interest, interest.loadMeters))
                {
                    uses |= interest.uses;
                }
                else if ((held & interest.uses) && Intersects(cell.bounds, relative, interest, interest.unloadMeters))
                {
                    uses |= held & interest.uses;
                }
            }
        }
        if (uses)
        {
            result.push_back({index, uses});
        }
    }
    return status;
}
} // namespace zen::asset
