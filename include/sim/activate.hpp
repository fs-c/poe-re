#pragma once

#include "game/activity.hpp"
#include "sim/config.hpp"
#include "sim/decide.hpp"
#include "sim/explore_plan.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

namespace poe::sim {

// Opens the POIs (chests, strongboxes, essences, ...) of the kinds that are
// On (ActivatePolicy). Whether and when to go to one is the route's: every
// wanted POI is an objective (worth what its kind says), which the Explorer
// gives a stop when the walking it adds is worth it. Following the route to
// that stop is the POI's Activate task (step), carried out here; not during a
// fight (a Kill target in reach), since what they let out joins it.
//
// Carrying one out follows the route there, then clicks it (Interact: the
// game walks there) once the floor by it is within kClickNear on a straight
// open line, walking closer first. A
// click took when the POI's state (targetable, opened, encounter, progress)
// changed kSettle after the walk ended. A POI that took it is left alone
// (engaged) until it is not targetable for a moment and is again: a strongbox
// is clicked once and opens itself after its fight, a cursed treasure is
// clicked again after its fight. One that takes a number of clicks (reclick)
// is clicked again at once, until it is not targetable. A click that did not
// take counts against the POI, and a walk that ended away from it (cut short)
// a few times; after kMaxFailures it is left alone for good (until reset).
// Several POIs of one kind given up that way in a row mean its clicks do not
// work, and the kind is left alone.
//
// Once a POI of a kind with a stay (ActivateRule::stay_s) has been clicked,
// a Guard task keeps the player by it (and Combat fights every monster near
// it, see guarding) until it is spent (opened, or for one without a chest
// gone untargetable) and nothing has been fought or clicked for kQuiet; it
// clicks the POI again whenever it wants that (an essence's next click, a
// cursed treasure after its fight). One that is not spent is left after kIdle
// without a fight or a click, and every stay after its stay_s. Meanwhile no
// other POI is clicked.
class Activator {
   public:
    void reset() { *this = Activator{}; }

    // The POIs that are still to be clicked: the route's objectives.
    [[nodiscard]] std::vector<Objective> objectives(const AutoPlayConfig& cfg,
                                                    const ActivitySnapshot& activity,
                                                    const EntityMemory& memory) const;

    // The route's step to `objective` (Explorer::objective_step) as its
    // Activate task, without worth or cost (those of following the route);
    // nothing when the POI is not in sight.
    [[nodiscard]] std::optional<Task> step(const World& w, const Objective& objective) const;

    // The Guard task while staying by one.
    void propose(const World& w, EntityMemory& memory, std::vector<Task>& out);
    Intent run(const World& w, const Task& task, EntityMemory& memory);

    // The POI it stays by, if any: every monster near it is fought.
    [[nodiscard]] std::optional<GridPoint> guarding() const;

   private:
    struct Pending {
        MapPoi poi;  // as it was when clicked
        // The click, or the last moment of walking to it.
        std::chrono::steady_clock::time_point last{};
    };
    struct Stay {
        MapPoi poi;
        std::chrono::steady_clock::time_point since{};
    };

    // Its kind is on and it is to be clicked (fights and the way aside).
    [[nodiscard]] bool wanted(const AutoPlayConfig& cfg, const MapPoi& poi,
                              const EntityMemory& memory) const;
    // The click on `before` had its time: took, cut short, or did not take.
    void judge(const MapPoi& before, const MapPoi* poi, GridPoint pos,
               EntityMemory& memory);
    // A stay that is over ends; else its Guard task.
    void keep_stay(const World& w, EntityMemory& memory, std::vector<Task>& out);
    // A click on it is out, its effect not judged yet.
    [[nodiscard]] bool clicking(const MapPoi& poi) const;
    // Going to it and clicking it; the walk there is the route's
    // (`via_route`) until it is within kClickNear.
    Intent open(const World& w, const MapPoi& poi, bool via_route, EntityMemory& memory);

    std::optional<Pending> pending_;
    std::optional<Stay> stay_;
    // POIs given up after clicks that did not take, in a row, by kind.
    std::array<int, kMapPoiKinds> given_up_{};
    // The last time a monster was fought or a click went out.
    std::chrono::steady_clock::time_point stirred_{};
};

}  // namespace poe::sim
