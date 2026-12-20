#pragma once
#include "ZenRender/Scene/Math.h"
#include "ZenAsset/Format/World.h"
#include "ZenFoundation/Templates/HeapVector.h"
#include <span>

namespace zen::asset
{
enum WorldUse : uint8_t
{
    WorldRender     = 1,
    WorldCollision  = 2,
    WorldNavigation = 4,
    WorldAudio      = 8,
    WorldSimulation = 16
};

// Submit one interest per view, destination or gameplay system. All positions
// are absolute meters. Velocity is measured in the same frame as the position.
struct WorldInterest
{
    glm::dvec3 position{0};
    double     loadMeters{0};
    double     unloadMeters{0};
    uint8_t    uses{WorldRender};
    glm::dvec3 metersPerSecond{0};
    double     leadSeconds{0};
    // Optional per-cell demand from visibility or an external gameplay query.
    // Borrowed only during selection. Distance still protects off-screen users.
    std::span<const uint8_t> required{};
};

// Absolute meters on the CPU. The fixed setup origin never follows cell
// membership. Only the render origin moves, on a grid with a dead band.
struct WorldFrame
{
    glm::dvec3 reference;
    glm::dvec3 origin;
    double     scale;
    glm::dvec3 Absolute(const Vec3& renderPosition) const;
    Vec3       Relative(const glm::dvec3& absoluteMeters) const;
    bool       Follow(const glm::dvec3& eye, double stepMeters);
};

struct WorldActivation
{
    uint32_t cell{0};
    uint8_t  uses{0};
    bool     operator==(const WorldActivation&) const = default;
};

glm::dmat4 ToWorldMatrix(const zenasset::Mat4& input);
glm::dvec3 WorldOrigin(const zenasset::WorldIndex& world);
glm::dvec3 RelativeCellOrigin(const zenasset::WorldIndex& world, const zenasset::WorldCell& cell, const glm::dvec3& viewOrigin);
bool       RelativePlacement(const zenasset::Mat4& local, const glm::dvec3& relativeCellOrigin, zenasset::Mat4& result);

// Pass the last accepted, sorted selection for hysteresis. The output is
// separate scratch storage so a failed query cannot mutate active membership.
zenasset::Status SelectWorldCells(const zenasset::WorldIndex&      world,
                                  std::span<const WorldInterest>   interests,
                                  std::span<const WorldActivation> previous,
                                  HeapVector<WorldActivation>&     result);
} // namespace zen::asset
