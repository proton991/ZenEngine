#include "Systems/WorldActors.h"
#include <cmath>
#include <algorithm>

namespace zen::sys
{
namespace
{
bool Finite(const glm::dvec3& value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}
} // namespace

bool WorldActors::Insert(const std::string& id, const WorldActor& actor)
{
    return !id.empty() && Finite(actor.position) && m_actors.try_emplace(id, actor).second;
}

bool WorldActors::Link(const std::string& id, const std::string& neighbor)
{
    const auto actor = m_actors.find(id);
    if (actor != m_actors.end())
    {
        actor->second.neighbor = neighbor;
    }
    return actor != m_actors.end();
}

const WorldActor* WorldActors::Find(const std::string& id) const
{
    const auto actor = m_actors.find(id);
    return actor != m_actors.end() ? &actor->second : nullptr;
}

bool WorldActors::Travel(const std::string& id,
                         const glm::dvec3&  feet,
                         double             heightMeters,
                         double             stepMeters,
                         double             radiusMeters)
{
    const bool valid = m_actors.contains(id) && Finite(feet) && std::isfinite(heightMeters) && heightMeters > 0
                    && std::isfinite(stepMeters) && stepMeters >= 0 && stepMeters < heightMeters && std::isfinite(radiusMeters)
                    && radiusMeters > 0 && std::isfinite(feet.y + heightMeters + stepMeters)
                    && std::isfinite(feet.y - stepMeters);
    if (valid)
    {
        m_player          = id;
        m_collisionRadius = std::max(radiusMeters, heightMeters + stepMeters);
        m_pending         = {++m_next, feet, heightMeters, stepMeters, radiusMeters};
        m_state           = TravelState::Waiting;
    }
    return valid;
}

void WorldActors::CancelTravel()
{
    m_pending = {};
    m_state   = TravelState::Idle;
}

void WorldActors::ReleaseControl()
{
    CancelTravel();
    m_player.clear();
}

void WorldActors::Resolve(uint64_t revision, bool clear, double groundY)
{
    if (revision && revision == m_pending.revision)
    {
        if (clear)
        {
            glm::dvec3& position = m_actors.find(m_player)->second.position;
            position             = m_pending.feet;
            position.y           = groundY;
        }
        m_state   = clear ? TravelState::Arrived : TravelState::Obstructed;
        m_pending = {};
    }
}
} // namespace zen::sys
