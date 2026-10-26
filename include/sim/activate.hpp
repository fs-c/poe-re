#pragma once

#include "game/activity.hpp"
#include "sim/config.hpp"
#include "sim/explore_plan.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe::sim {

// Clicks open the POIs (chests, strongboxes, essences, ...) of the kinds that
// are not Off (ActivatePolicy), one at a time, never while a monster is being
// fought (a Kill target), and only within activate_range of the player on a straight open line:
// the game's Interact walks the rest, as to an item. Getting near is the
// route's job: Seek POIs are its objectives (route stops), On the way ones are
// only clicked when it passes by.
//
// A click took when the POI's state (targetable, opened, encounter, progress)
// changed kSettle after the walk ended. A POI that took it is left alone until
// it is not targetable for a moment and is again: a strongbox is clicked once
// and opens itself after its fight, a cursed treasure is clicked again after
// its fight. One that takes a number of clicks (reclick) is clicked again at
// once, until it is not targetable. A click that did not take counts against
// the POI, and a walk that ended away from it (cut short by a fight) a few
// times; after kMaxFailures it is left alone for good (until reset). Several
// POIs of one kind given up that way in a row mean its clicks do not work, and
// the kind is left alone.
//
// Once a POI of a kind with a stay (ActivateRule::stay_s) has been clicked the
// Activator stays by it (the Pilot holds the route and fights every monster
// near it, see guarding) until it is spent (opened, or for one without a chest
// gone untargetable) and nothing has been fought or clicked for kQuiet. One
// that is not spent is left after kIdle without a fight or a click, and every
// stay after its stay_s.
class Activator {
   public:
    void reset() { *this = Activator{}; }

    // The Seek POIs that are still to be clicked: the route's objectives.
    [[nodiscard]] std::vector<Objective> objectives(
        const AutoPlayConfig& cfg, const ActivitySnapshot& activity) const;

    // Called each tick the Pilot gets this far; the POI to click now, if any.
    // `fighting`: a Kill target is focused. `busy`: the Interact action this
    // clicked is live (walking to the POI).
    std::optional<MapPoi> tick(const AutoPlayConfig& cfg,
                               const ActivitySnapshot& activity, const NavGrid& nav,
                               GridPoint pos, bool fighting, bool busy,
                               std::chrono::steady_clock::time_point now);

    // A Kill target is being fought, whether or not the Pilot got as far as
    // tick: what a stay waits kQuiet after. Looting and the like do not count.
    void stir(std::chrono::steady_clock::time_point now) { stirred_ = now; }

    // The POI it stays by, if any: every monster near it is fought.
    [[nodiscard]] std::optional<GridPoint> guarding() const;

    // Not empty while it is walking to a POI, waiting for a click to show, or
    // staying by one: the Pilot holds the route.
    [[nodiscard]] const std::string& note() const { return note_; }

   private:
    struct Tries {
        GridPoint at{};  // ids are only unique within an area
        int failures = 0;
        int cut_short = 0;
        bool engaged = false;  // clicked and took, not yet untargetable
        bool done = false;     // stayed by until over, or for too long
    };
    struct Pending {
        MapPoi poi;  // as it was when clicked
        // The click, or the last moment of walking to it.
        std::chrono::steady_clock::time_point last{};
    };
    struct Stay {
        MapPoi poi;
        std::chrono::steady_clock::time_point since{};
    };

    // The tries of this POI; fresh when the id was another entity's.
    Tries& tries(const MapPoi& poi);
    // Its kind is on and it is to be clicked (range and fights aside).
    [[nodiscard]] bool wanted(const AutoPlayConfig& cfg, const MapPoi& poi) const;
    // The click on `before` had its time: took, cut short, or did not take.
    void judge(const MapPoi& before, const MapPoi* poi, GridPoint pos);

    std::unordered_map<std::int32_t, Tries> tries_;
    std::optional<Pending> pending_;
    std::optional<Stay> stay_;
    // POIs given up after clicks that did not take, in a row, by kind.
    std::array<int, kMapPoiKinds> given_up_{};
    // The last time a monster was fought or a click went out.
    std::chrono::steady_clock::time_point stirred_{};
    std::chrono::steady_clock::time_point last_tick_{};
    std::string note_;
};

}  // namespace poe::sim
