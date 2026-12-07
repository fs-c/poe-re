#pragma once

#include "model/activity.hpp"
#include "sim/config.hpp"
#include "sim/decide.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace poe::sim {

// Case-insensitive glob: `*` any run, `?` any one character.
[[nodiscard]] bool glob_match(std::string_view pattern, std::string_view text);

// What it is worth: the most any loot rule matching it says (see LootRule).
// Nothing when no rule matches.
[[nodiscard]] std::optional<float> loot_worth(const AutoPlayConfig& cfg,
                                              const GroundItem& item);

// Picks up wanted items on the ground: a Loot task per item, worth what its
// rules say, costing the detour there and back onto the route.
//
// Carrying one out clicks it (Interact: the game walks there) once it is
// within kClickNear, walking closer first. The walk is over once the player
// has neither been in the Interact action nor got closer to the item for a
// moment (walking to an item does not always show as Interact), or something
// else won (preempted). The pickup is judged kSettle after the walk ended,
// meanwhile. It failed when the
// item is still on the ground with the walk ended by it, or when an item with
// the same name and a new entity id has appeared by it (a full inventory drops
// the item again as a new entity). Two failures in a row stop looting until
// reset, which keeps a full inventory from turning into an endless loop. A
// walk that ended far from the item, or that something else won, was cut
// short (by a fight, a travel skill): that says nothing about the pickup, so
// the item is tried again, a few times at most.
class Looter {
   public:
    void reset() { *this = Looter{}; }

    void propose(const World& w, EntityMemory& memory, std::vector<Task>& out);
    Intent run(const World& w, const Task& task, EntityMemory& memory);
    // Something else won while it was walking to an item at `pos`.
    void preempted(GridPoint pos);
    // An item was clicked and the walk there is not over.
    [[nodiscard]] bool walking() const { return walking_.has_value(); }

    // Pickups failed kMaxFailures times in a row: looting is given up
    // (kind_key(TaskKind::Loot)).
    [[nodiscard]] static bool stopped(const EntityMemory& memory);

   private:
    struct Pending {
        GroundItem item;
        // The click, or the last moment of walking to the item.
        std::chrono::steady_clock::time_point last{};
        // Location cells from the item at the last tick; where the player was
        // when the walk was taken to be over.
        float away = 0.0f;
        GridPoint end{};
        // Something else won before the walk was over: never a failed pickup.
        bool preempted = false;
        // Entity ids on the ground when it was clicked.
        std::unordered_set<std::int32_t> before;
    };

    // Judges the settled pickups against the ground, which may stop looting.
    void judge(const std::vector<GroundItem>& ground, EntityMemory& memory,
               std::chrono::steady_clock::time_point now);
    void settle(GridPoint end, bool preempted);

    std::optional<Pending> walking_;
    std::vector<Pending> settling_;
};

}  // namespace poe::sim
