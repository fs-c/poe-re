#pragma once

#include "game/activity.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe::sim {

// The walk grid has every door open (see Door), so the route goes straight
// through them; this opens the closed ones on the way.
//
// The first closed door the route crosses within reach is clicked (Interact:
// the character walks there and opens it). Nothing else is done while that
// walk is on or the door has just been clicked. A door still closed
// kRetry after a click is clicked again, kMaxClicks times, then left alone
// for good: the route will find it shut and give up its stop.
class DoorOpener {
   public:
    void reset() { *this = DoorOpener{}; }

    // The door to click now, if any. `ahead`: the rest of the leg from the
    // player (Explorer::ahead). `busy`: the Interact action is live (walking
    // to the door).
    std::optional<Door> tick(const ActivitySnapshot& activity,
                             const std::vector<GridPoint>& ahead, bool busy,
                             std::chrono::steady_clock::time_point now);

    // Not empty while a door is being opened: the Pilot holds the route.
    [[nodiscard]] const std::string& note() const { return note_; }

   private:
    struct Tries {
        int clicks = 0;
        std::chrono::steady_clock::time_point last{};
    };

    std::unordered_map<std::int32_t, Tries> tries_;
    std::string note_;
};

// The first closed door the stretch `ahead` crosses that `skip` (if set) does
// not exclude, null when none. A door is crossed where its passage is wide
// enough for the player.
[[nodiscard]] const Door* door_ahead(
    const ActivitySnapshot& activity, const std::vector<GridPoint>& ahead,
    const std::function<bool(const Door&)>& skip = {});

}  // namespace poe::sim
