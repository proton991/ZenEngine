#pragma once
#include "Systems/WorldActors.h"
#include "ZenAsset/Format/World.h"

namespace zen::asset
{
struct WorldSnapshot;
struct WorldLanding
{
    uint64_t revision{0};
    bool     clear{false};
    double   groundY{0};
};

// Static geometry only. The caller holds the candidate snapshot and checks
// cancellation before publishing. No GPU readback or live actor access.
zenasset::Status CheckLanding(const zenasset::WorldIndex&   world,
                              const WorldSnapshot&          snapshot,
                              const sys::WorldTravel&       travel,
                              const zenasset::Cancellation& cancel,
                              WorldLanding&                 landing);
} // namespace zen::asset
