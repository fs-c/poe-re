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

// The walk grid has every door open (see Door), so moves (the route's, to
// loot, to chests, in a fight) go straight through them; this opens the
// closed ones on the way.
//
// The first closed door a move's way crosses is clicked once the player is
// near it (Interact: the character walks the rest and opens it). Nothing else
// is done while that walk is on or the door has just been clicked. A door
// still closed kRetry after a click is clicked again; it is left alone for
// good after kMaxFailures clicks that did not take with the player at it, or
// kMaxCutShort walks there cut short: moves through it then stall (the route
// gives up its stop, other tasks are left alone). A click left because
// another task took the player away counts as neither.
class DoorOpener {
   public:
    void reset() { *this = DoorOpener{}; }

    // The door to click now, if any. `ahead`: the way the player at `pos`
    // is about to walk. `busy`: the Interact action is live
    // (walking to the door).
    std::optional<Door> tick(const ActivitySnapshot& activity,
                             const std::vector<GridPoint>& ahead, GridPoint pos, bool busy,
                             std::chrono::steady_clock::time_point now);

    // Not empty while a door is being opened: the move waits.
    [[nodiscard]] const std::string& note() const { return note_; }

   private:
    struct Tries {
        bool clicked = false;  // a click waits for its outcome
        int failures = 0;
        int cut_short = 0;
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
