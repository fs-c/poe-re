#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"
#include "game/item.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace poe {

// Default grid radius for "enemies nearby" and the debug radar.
// ~16 tiles ≈ 174 world units (tile is 10.869565).
inline constexpr int kNearbyGridRange = 16;
inline constexpr int kNearbyGridRangeMin = 4;
inline constexpr int kNearbyGridRangeMax = 80;
inline constexpr float kTileWorld = 10.869565f;
inline constexpr int kMaxRadarHostiles = 64;
inline constexpr int kMaxNearbyRares = 16;
inline constexpr int kMaxMapPois = 512;
inline constexpr int kMaxCachedPois = 1024;
inline constexpr int kMaxMapHostiles = 256;
// Location cells. Hostiles this close are read every pass, for auto-play.
inline constexpr int kFightRange = 160;
inline constexpr int kMaxFightHostiles = 128;
inline constexpr int kMaxGroundItems = 256;
inline constexpr std::uint8_t kRarityMagic = 1;
inline constexpr std::uint8_t kRarityRare = 2;
inline constexpr std::uint8_t kRarityUnique = 3;

struct ActivityConfig {
    int nearby_grid_range = kNearbyGridRange;
};

// Full generated collision grid (GetWalkNibble), not the revealed minimap.
// Packed as in memory: low nibble is even x, high nibble is odd x.
struct WalkMap {
    bool valid = false;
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
        if (x < 0 || y < 0 || x >= width || y >= height || bytes_per_row <= 0) {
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
    Essence,
    Breach,
    Harvest,
    Expedition,
    Ritual,
    Legion,
    Blight,
    Abyss,
    Delirium,
    Incursion,
    Heist,
};

struct MapPoi {
    std::int32_t grid_x = 0;
    std::int32_t grid_y = 0;
    std::int32_t entity_id = 0;
    MapPoiKind kind = MapPoiKind::Exit;
};

// Entity ids visited by one completed pass of the awake and sleep lists.
// `ids` is every positioned entity. `poi_ids` is the subset that is still a
// static POI. An id in `ids` but not `poi_ids` is the server's current answer
// that the object is no longer one. An id in neither list was not streamed.
struct EntityScan {
    bool complete = false;
    std::vector<std::int32_t> ids;
    std::vector<std::int32_t> poi_ids;
};

struct NearbyHostile {
    float x = 0.0f;
    float y = 0.0f;
    std::int32_t grid_x = 0;
    std::int32_t grid_y = 0;
    bool has_world = false;
    std::uint8_t rarity = 0;  // 0 Normal, 1 Magic, 2 Rare, 3 Unique
    // Life pool max plus energy shield pool max. 0 when a pool could not be
    // read. This is the full pool, not the remaining life.
    std::int32_t life_max = 0;
    // Life plus energy shield now. Only filled in `fight`.
    std::int32_t life = 0;
    // Entity id (GameObject+0x88). Only filled in `fight`.
    std::int32_t id = 0;
};

struct NearbyDebuff {
    std::string name;
    float remaining = 0.0f;
    float duration = 0.0f;
    std::int32_t source_id = 0;
};

struct NearbyRare {
    std::uint8_t rarity = 0;
    std::int32_t grid_x = 0;
    std::int32_t grid_y = 0;
    float x = 0.0f;
    float y = 0.0f;
    bool has_world = false;
    std::vector<NearbyDebuff> debuffs;
};

struct ActivitySnapshot {
    // Why the hostile lists of this pass cannot be trusted (they may be empty
    // or short), else empty.
    std::string incomplete;
    bool valid = false;
    bool has_pos = false;
    bool moving = false;
    // Attackable hostiles inside the grid radius. A live monster whose
    // Targetable component is off (boss invulnerability) does not count.
    bool enemies_nearby = false;
    int enemy_count = 0;
    int awake_count = 0;
    int walked_count = 0;
    int nearby_count = 0;
    int rare_count = 0;
    int unique_count = 0;
    std::int32_t player_id = 0;
    int nearby_range = kNearbyGridRange;
    std::int32_t grid_x = 0;
    std::int32_t grid_y = 0;
    std::uint16_t alliance = 0;
    float x = 0.0f;
    float y = 0.0f;
    std::vector<NearbyHostile> hostiles;
    std::vector<NearbyHostile> map_hostiles;
    // Attackable hostiles within kFightRange, with id and current life. Read
    // every pass (80ms) whatever the nearby range.
    std::vector<NearbyHostile> fight;
    std::vector<NearbyRare> rares;
    // Live POIs plus ones remembered for this area. Dropped on area change,
    // or when that entity id is still streamed and is no longer a POI.
    std::vector<MapPoi> pois;
    // Items on the ground among the awake entities this pass visited: all of
    // them on a map pass, else only those in fight range.
    std::vector<GroundItem> ground_items;
    std::shared_ptr<const WalkMap> walk;

    [[nodiscard]] bool near_hostiles() const {
        return valid && enemies_nearby;
    }

    [[nodiscard]] bool near_rares() const {
        return valid && (rare_count > 0 || unique_count > 0);
    }
};

// Metadata path result for one entity id in the current area.
// Non-POIs are not read again. POIs are re-read on the slow map pass.
struct PoiClass {
    std::uintptr_t address = 0;
    bool is_poi = false;
    bool not_monster = false;
    MapPoiKind kind = MapPoiKind::Exit;
};

// One-shot: moving is always false (needs two samples).
// `map_pass` also walks the sleep list and classifies POIs. The tracker
// sets that about once a second; the 80ms pass only keeps nearby hostiles.
ActivitySnapshot read_activity(const Game& game,
                               const GameObjectHandle& player,
                               std::uintptr_t session,
                               int nearby_grid_range = kNearbyGridRange,
                               EntityScan* scan = nullptr,
                               bool map_pass = true,
                               std::unordered_map<std::int32_t, PoiClass>*
                                   poi_class = nullptr);

// World position of the player's Render component, read now.
[[nodiscard]] std::optional<std::pair<float, float>> read_world_xy(
    const Game& game, const GameObjectHandle& player);

// Nearby hostiles refresh about every 80ms (awake list, in range only).
// POIs, the sleep list, and off-screen hostiles refresh about once a second.
class ActivityTracker {
   public:
    void reset();
    ActivitySnapshot update(const Game& game,
                            const GameObjectHandle& player,
                            std::uintptr_t session,
                            std::chrono::steady_clock::time_point now,
                            int nearby_grid_range = kNearbyGridRange);

   private:
    void refresh_walk(const Game& game,
                      const GameObjectHandle& player,
                      std::uintptr_t session,
                      std::chrono::steady_clock::time_point now);
    void remember_pois(ActivitySnapshot& snap, const EntityScan* scan,
                       std::uintptr_t area);

    ActivitySnapshot last_{};
    std::vector<MapPoi> poi_cache_;
    std::unordered_map<std::int32_t, PoiClass> poi_class_;
    // Ground item entity ids already written to the debug log, per area.
    std::unordered_set<std::int32_t> logged_items_;
    std::uintptr_t poi_area_ = 0;
    std::chrono::steady_clock::time_point next_{};
    std::chrono::steady_clock::time_point map_next_{};
    std::chrono::steady_clock::time_point walk_next_{};
    std::optional<float> last_x_;
    std::optional<float> last_y_;
    bool moving_ = false;
    // Last `incomplete` written to the debug log, which gets each change.
    std::string logged_incomplete_;
    std::uintptr_t walk_area_ = 0;
    std::shared_ptr<const WalkMap> walk_;
};

}  // namespace poe
