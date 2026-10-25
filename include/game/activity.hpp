#pragma once

#include "game/game.hpp"
#include "game/grid.hpp"
#include "game/handle.hpp"
#include "game/item.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace poe {

// Location cells around the player read every pass: monsters with their
// life, and ground items. Auto-play sees no further.
inline constexpr int kScanRange = 160;

// Full generated collision grid (GetWalkNibble), not the revealed minimap.
// Packed as in memory: low nibble is even x, high nibble is odd x.
struct WalkMap {
    int tile_cols = 0;
    int tile_rows = 0;
    int width = 0;
    int height = 0;
    int bytes_per_row = 0;
    // Nibbles are a distance-to-wall class. The player stands where the
    // nibble is at least its size + 1 (Location+0x1E3).
    std::uint8_t min_walk = 1;
    std::vector<std::uint8_t> packed;

    [[nodiscard]] bool walkable(int x, int y) const {
        return nibble(x, y) >= min_walk;
    }

    [[nodiscard]] std::uint8_t nibble(int x, int y) const {
        if (x < 0 || y < 0 || x >= width || y >= height) {
            return 0;
        }
        const auto b = packed[static_cast<std::size_t>(y) *
                                   static_cast<std::size_t>(bytes_per_row) +
                               static_cast<std::size_t>(x / 2)];
        return (x & 1) != 0 ? static_cast<std::uint8_t>(b >> 4)
                            : static_cast<std::uint8_t>(b & 0x0F);
    }
};

enum class MapPoiKind : std::uint8_t {
    Exit = 0,
    Strongbox,
    Shrine,
    Stash,
    Boss,
    League,  // Essence, Breach, Harvest, Ritual, ...
};

struct MapPoi {
    std::int32_t id = 0;
    GridPoint at{};
    MapPoiKind kind = MapPoiKind::Exit;
};

struct MonsterDebuff {
    std::string name;
    float remaining = 0.0f;
    float duration = 0.0f;
    std::int32_t source_id = 0;
};

// A live, hostile, attackable monster. A boss in an invulnerable phase is not
// attackable and is not listed.
struct Monster {
    std::int32_t id = 0;
    GridPoint at{};
    std::uint8_t rarity = kRarityNormal;
    // Life plus energy shield, now and their max.
    std::int32_t life = 0;
    std::int32_t life_max = 0;
    // Buffs on it, read only for rare and unique monsters in the near range
    // (curses to keep up).
    std::vector<MonsterDebuff> debuffs;
};

struct ActivitySnapshot {
    bool valid = false;
    // Why this pass's monsters and items cannot be trusted to be complete,
    // else empty.
    std::string incomplete;
    std::int32_t player_id = 0;
    GridPoint pos{};
    // Location cells: "near enemies" for flasks and skills.
    int near_range = 0;
    // Within kScanRange, read every pass (about every 80ms).
    std::vector<Monster> monsters;
    std::vector<GroundItem> ground_items;
    // Every monster in the area, position and rarity, as of the last map pass
    // (about once a second).
    std::vector<Monster> area_monsters;
    // Live POIs plus ones remembered for this area.
    std::vector<MapPoi> pois;
    std::shared_ptr<const WalkMap> walk;
    int awake = 0;  // entities in the awake list

    [[nodiscard]] bool in_near_range(const Monster& m) const {
        return dist_sq(m.at, pos) <=
               static_cast<long long>(near_range) * near_range;
    }
    // A monster of at least this rarity is within near_range.
    [[nodiscard]] bool near_hostiles(std::uint8_t min_rarity = kRarityNormal) const {
        for (const auto& m : monsters) {
            if (m.rarity >= min_rarity && in_near_range(m)) {
                return true;
            }
        }
        return false;
    }
};

// Reads the player's cell every tick, the monsters and ground items within
// kScanRange about every 80ms, and on a map pass about once a second the
// whole area: every awake monster, and the POIs among the awake and sleeping
// entities. Each entity's kind is read once per area, so static scenery is
// skipped after that.
class ActivityTracker {
   public:
    void reset();
    const ActivitySnapshot& update(const Game& game,
                                   const GameObjectHandle& player,
                                   std::uintptr_t session, int near_range,
                                   std::chrono::steady_clock::time_point now);

   private:
    // What an entity id was found to be, for the entity at `address`. Its
    // path (POI or not) is read when first seen; its components once it is
    // seen awake.
    struct Kind {
        std::uintptr_t address = 0;
        bool components_read = false;
        bool scenery = false;  // no Monster or WorldItem: never read again
    };

    // False when the lists cannot be read at all.
    bool scan(const Game& game, const GameObjectHandle& player,
              std::uintptr_t area, bool map_pass);
    // Classifies an entity, reading only what is not known yet. True when it
    // is scenery.
    bool classify(const Game& game, std::uintptr_t entity, std::int32_t id,
                  GridPoint at, bool awake);
    void refresh_walk(const Game& game, const GameObjectHandle& player,
                      std::uintptr_t area,
                      std::chrono::steady_clock::time_point now);

    ActivitySnapshot snap_{};
    std::uintptr_t area_ = 0;
    std::unordered_map<std::int32_t, Kind> kinds_;
    std::unordered_map<std::int32_t, MapPoi> pois_;
    // Ground item ids already written to the debug log.
    std::unordered_set<std::int32_t> logged_items_;
    std::string logged_incomplete_;
    std::chrono::steady_clock::time_point next_scan_{};
    std::chrono::steady_clock::time_point next_map_{};
    std::chrono::steady_clock::time_point next_walk_{};
};

}  // namespace poe
