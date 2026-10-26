#include "sim/door.hpp"

#include "game/log.hpp"

#include <algorithm>
#include <cmath>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Time after a click before the door is clicked again.
constexpr auto kRetry = std::chrono::milliseconds(1500);
constexpr int kMaxClicks = 3;

}  // namespace

const Door* door_ahead(const ActivitySnapshot& activity,
                       const std::vector<GridPoint>& ahead,
                       const std::function<bool(const Door&)>& skip) {
    if (!activity.walk || ahead.empty()) {
        return nullptr;
    }
    const std::uint8_t min_walk = activity.walk->min_walk;
    for (const Door& door : activity.doors) {
        if (!door.closed || (skip && skip(door))) {
            continue;
        }
        // Along the leg a cell at a time.
        for (std::size_t i = 0; i < ahead.size(); ++i) {
            const GridPoint a = ahead[i > 0 ? i - 1 : 0];
            const GridPoint b = ahead[i];
            const int steps = (std::max)(std::abs(b.x - a.x), std::abs(b.y - a.y));
            for (int s = 0; s <= steps; ++s) {
                const int x = a.x + (steps > 0 ? (b.x - a.x) * s / steps : 0);
                const int y = a.y + (steps > 0 ? (b.y - a.y) * s / steps : 0);
                if (door.nibble(x, y) >= min_walk) {
                    return &door;
                }
            }
        }
    }
    return nullptr;
}

std::optional<Door> DoorOpener::tick(const ActivitySnapshot& activity,
                                     const std::vector<GridPoint>& ahead,
                                     bool busy, Clock::time_point now) {
    note_.clear();
    // Given up: clicked as often as allowed, and the last click had its time.
    const auto given_up = [&](const Door& door) {
        const auto it = tries_.find(door.id);
        return it != tries_.end() && it->second.clicks >= kMaxClicks &&
               now - it->second.last >= kRetry;
    };
    const Door* door = door_ahead(activity, ahead, given_up);
    if (door == nullptr) {
        return std::nullopt;
    }
    Tries& t = tries_[door->id];
    if (t.clicks > 0) {
        // Clicked: the walk there, then the door's time to open.
        if (busy) {
            t.last = now;
        }
        if (busy || now - t.last < kRetry) {
            note_ = busy ? "walking to a door" : "opening a door";
            return std::nullopt;
        }
    }
    if (busy) {
        // Walking to another door: this one waits.
        return std::nullopt;
    }
    ++t.clicks;
    t.last = now;
    dbg("door: opening #%d at %d,%d (try %d)", door->id, door->at.x, door->at.y,
        t.clicks);
    note_ = "opening a door";
    return *door;
}

}  // namespace poe::sim
