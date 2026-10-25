#pragma once

#include "game/activity.hpp"
#include "sim/config.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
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
// A pickup is judged once the player has been idle for kSettle after the
// click. It failed when the item is still on the ground, or when an item with
// the same name and a new entity id has appeared by it (a full inventory drops
// the item again as a new entity). Two failures in a row stop looting until
// reset, which keeps a full inventory or an item that cannot be reached from
// turning into an endless loop.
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
        std::chrono::steady_clock::time_point issued{};
        std::chrono::steady_clock::time_point busy_at{};
        // Entity ids on the ground when it was clicked.
        std::unordered_set<std::int32_t> before;
    };

    std::optional<Pending> pending_;
    int failures_ = 0;
    bool stopped_ = false;
    std::chrono::steady_clock::time_point last_tick_{};
    std::string note_;
};

}  // namespace poe::sim
