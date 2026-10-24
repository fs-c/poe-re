#pragma once

#include "game/activity.hpp"
#include "sim/explore_plan.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace poe::sim {

inline constexpr int kMaxLootRules = 32;
// Pickup range, location cells. Ground items are read every pass within
// kFightRange, so that is the limit.
inline constexpr int kLootRangeMin = 20;
inline constexpr int kLootRangeMax = kFightRange;
inline constexpr int kLootRangeDefault = 100;

// An item is wanted when a row matches it: its base name and metadata path
// both match their glob (empty matches anything) and its rarity reaches
// `min_rarity` (0 Normal .. 3 Unique, as PilotConfig::rules).
struct LootRule {
    std::string name;  // against the base type name, "*Chaos Orb*"
    std::string path;  // against the metadata path, "*Currency*"
    int min_rarity = 0;
};

struct LootConfig {
    bool enabled = false;
    int range_cells = kLootRangeDefault;
    std::vector<LootRule> rules;
};

// Case-insensitive glob: `*` any run, `?` any one character.
[[nodiscard]] bool glob_match(std::string_view pattern, std::string_view text);

[[nodiscard]] bool loot_wanted(const LootConfig& cfg, const GroundItem& item);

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
    std::optional<GroundItem> tick(const LootConfig& cfg,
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
