#pragma once
#include "ZenRender/Scene/Math.h"
#include "ZenFoundation/Templates/HashMap.h"
#include <string>

namespace zen::asset
{
class WorldStream;
}

namespace zen::sys
{
struct WorldActor
{
    glm::dvec3  position{0}; // Absolute meters. Membership follows position.
    std::string neighbor;    // Optional stable key, never a residency dependency.
};

enum class TravelState : uint8_t
{
    Idle,
    Waiting,
    Arrived,
    Obstructed
};

struct WorldTravel
{
    uint64_t   revision{0};
    glm::dvec3 feet{0};
    double     height{0};
    double     step{0};
    double     radius{0};
    bool       operator==(const WorldTravel&) const = default;
};

// The simulation owner keeps edits here across cell eviction. A move only
// takes effect after the destination's static collision and render snapshot
// have both been accepted. All calls are on the world owner thread.
class WorldActors
{
public:
    bool              Insert(const std::string& id, const WorldActor& actor);
    bool              Link(const std::string& id, const std::string& neighbor);
    const WorldActor* Find(const std::string& id) const;
    bool              Travel(const std::string& id,
                             const glm::dvec3&  feet,
                             double             heightMeters = 1.8,
                             double             stepMeters   = .3,
                             double             radiusMeters = .25);
    void              CancelTravel();
    // Travel selects a controlled actor. Its current collision region stays
    // active until the host releases control, even with a detached camera.
    void        ReleaseControl();
    TravelState State() const
    {
        return m_state;
    }

private:
    friend class asset::WorldStream;
    void                             Resolve(uint64_t revision, bool clear, double groundY);
    HashMap<std::string, WorldActor> m_actors;
    std::string                      m_player;
    uint64_t                         m_next{0};
    WorldTravel                      m_pending;
    double                           m_collisionRadius{0};
    TravelState                      m_state{TravelState::Idle};
};
} // namespace zen::sys
