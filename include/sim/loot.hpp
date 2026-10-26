#pragma once

#include "game/activity.hpp"
#include "sim/config.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace poe::sim {

// Ground items are read within kScanRange, so the pickup range ends there.
static_assert(kLootRange.max <= kScanRange);

// Case-insensitive glob: `*` any run, `?` any one character.
[[nodiscard]] bool glob_match(std::string_view pattern, std::string_view text);

// A loot rule matches it (see LootRule).
[[nodiscard]] bool loot_wanted(const AutoPlayConfig& cfg, const GroundItem& item);

// Picks up wanted items on the ground, one at a time, nearest first.
//
// The walk to an item ends once the Interact action has been gone for a moment.
// The next item is clicked at once; the pickup is judged kSettle after the walk
// ended, meanwhile. It failed when the item is still on the ground with the walk
// ended by it, or when an item with the same name and a new entity id has
// appeared by it (a full inventory drops the item again as a new entity). Two
// failures in a row stop looting until reset, which keeps a full inventory from
// turning into an endless loop. A walk that ended far from the item was cut
// short (by the next click, a fight, a travel skill): that says nothing about
// the pickup, so the item is tried again, a few times at most.
class Looter {
   public:
    void reset() { *this = Looter{}; }

    // Called each tick the Pilot has nothing else to do. `busy`: the Interact
    // action is live (walking to the item). The item to click now, if any.
    std::optional<GroundItem> tick(const AutoPlayConfig& cfg,
                                   const ActivitySnapshot& activity,
                                   GridPoint pos, bool busy,
                                   std::chrono::steady_clock::time_point now);

    [[nodiscard]] const std::string& note() const { return note_; }
    [[nodiscard]] bool stopped() const { return stopped_; }

   private:
    struct Pending {
        GroundItem item;
        // The click, or the last moment of walking to the item.
        std::chrono::steady_clock::time_point last{};
        // Where the player was when the walk was taken to be over.
        GridPoint end{};
        // Entity ids on the ground when it was clicked.
        std::unordered_set<std::int32_t> before;
    };

    // Judges the settled pickups against the ground, which may stop looting.
    void judge(const std::vector<GroundItem>& ground,
               std::chrono::steady_clock::time_point now);

    std::optional<Pending> walking_;
    std::vector<Pending> settling_;
    // Walks cut short, by item entity id.
    std::unordered_map<std::int32_t, int> cut_short_;
    int failures_ = 0;
    bool stopped_ = false;
    std::chrono::steady_clock::time_point last_tick_{};
    std::string note_;
};

}  // namespace poe::sim
