#include "sim/door.hpp"

#include "sim/beliefs.hpp"

#include <algorithm>
#include <cmath>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Time after a click (or the walk it started) before the door is clicked again.
constexpr auto kRetry = belief::kDoorSettles;
// Location cells from the door it is clicked within; the route walks there
// first, the game's Interact the rest.
constexpr float kClickNear = belief::kDoorClickRange;
// A click that had its time with the player further than this from the door
// (location cells) was cut short, which says nothing about the door. Doors
// are wide, the player stops at its middle or a side.
constexpr float kReach = belief::kDoorReach;
// Clicks that did not take, and walks cut short, before a door is left alone.
constexpr int kMaxFailures = 3;
constexpr int kMaxCutShort = 3;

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

namespace {

TaskKey door_key(const Door& door) {
    return {TaskKind::Door, door.id, door.at};
}

}  // namespace

std::optional<Door> DoorOpener::tick(const ActivitySnapshot& activity,
                                     const std::vector<GridPoint>& ahead, GridPoint pos,
                                     bool busy, Clock::time_point now, EntityMemory& memory) {
    note_.clear();
    const auto given_up = [&](const Door& door) {
        const Memo* m = memory.find(door_key(door));
        return m != nullptr && m->gave_up != nullptr;
    };
    const Door* door = door_ahead(activity, ahead, given_up);
    if (door == nullptr) {
        return std::nullopt;
    }
    const float away = dist(pos, door->at);
    if (const auto it = clicks_.find(door->id); it != clicks_.end()) {
        // Clicked: the walk there, then the door's time to open.
        if (busy) {
            it->second.last = now;
        }
        if (busy || now - it->second.last < kRetry) {
            note_ = busy ? "walking to a door" : "opening a door";
            return std::nullopt;
        }
        // Still shut. Only a click with the player at the door says it did
        // not take; further away the walk there was cut short, and beyond
        // clicking distance something else (a fight, loot) took the player away.
        clicks_.erase(it);
        Memo& m = memory[door_key(*door)];
        if (away <= kReach) {
            count_try(m, Try::Failed, kMaxFailures, kMaxCutShort);
            auto e = interact_event("missed", "door", door->id, door->at);
            e.add("streak", m.failures);
            events().write(std::move(e));
        } else if (away <= kClickNear) {
            count_try(m, Try::CutShort, kMaxFailures, kMaxCutShort);
            auto e = interact_event("cut_short", "door", door->id, door->at);
            e.add("away", away).add("n", m.cut_short);
            events().write(std::move(e));
        }
        if (given_up(*door)) {
            events().write(interact_event("gave_up", "door", door->id, door->at));
            return std::nullopt;
        }
    }
    if (busy || away > kClickNear) {
        // Walking to another door, or the route walks closer to this one.
        return std::nullopt;
    }
    clicks_[door->id].last = now;
    const Memo* m = memory.find(door_key(*door));
    auto e = interact_event("try", "door", door->id, door->at);
    e.add("d", away).add("attempt", m != nullptr ? m->failures + m->cut_short + 1 : 1);
    events().write(std::move(e));
    note_ = "opening a door";
    return *door;
}

}  // namespace poe::sim
