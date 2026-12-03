#pragma once

#include "game/game.hpp"
#include "game/grid.hpp"
#include "game/handle.hpp"
#include "game/item.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace poe {

// What the client knows, as squares about the player (square_dist, location
// cells), measured with the event log (tools/events.py range; 9000 arrivals,
// none beyond 252): the server's entities arrive in the EntityManager's sleep
// list within kKnownRange, move to the awake list within kAwakeRange (and back
// to sleep beyond it), and are dropped some way beyond kKnownRange. Nothing
// further out is known. Sleeping monsters stay where they were (9 in 10 had
// not moved when they woke).
inline constexpr int kKnownRange = 250;
inline constexpr int kAwakeRange = 175;

// A door (TriggerableBlockage): a wall across a passage in the walk grid until
// it is opened. The walk grid read by the tracker has every closed door opened
// already (see WalkMap::open), exactly as it will be once the game opens it, so
// a route may cross one; it has to be opened on the way.
struct Door {
    std::int32_t id = 0;
    GridPoint at{};
    // Location cells it rewrites, half-open.
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
    bool closed = true;
    // The walk nibbles opening it makes of the rect, packed as in the walk
    // grid from x0 rounded down to even, (x1 - (x0 & ~1) + 1) / 2 bytes a row.
    // 0 outside the passage.
    std::shared_ptr<const std::vector<std::uint8_t>> passage;

    [[nodiscard]] int row_bytes() const { return (x1 - (x0 & ~1) + 1) / 2; }

    [[nodiscard]] std::uint8_t nibble(int x, int y) const {
        if (x < x0 || x >= x1 || y < y0 || y >= y1) {
            return 0;
        }
        const auto b = (*passage)[static_cast<std::size_t>(y - y0) *
                                      static_cast<std::size_t>(row_bytes()) +
                                  static_cast<std::size_t>((x - (x0 & ~1)) / 2)];
        return (x & 1) != 0 ? static_cast<std::uint8_t>(b >> 4)
                            : static_cast<std::uint8_t>(b & 0x0F);
    }
};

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

    // The grid with a closed door opened, as the game does it when the door
    // opens (TriggerableBlockage_Open, 0x141E43B60): the door's cells are added
    // to the grid's, up to 5. Only for a closed door: on an open one it would
    // count twice.
    void open(const Door& door) {
        for (int y = (std::max)(door.y0, 0); y < (std::min)(door.y1, height); ++y) {
            for (int x = (std::max)(door.x0, 0); x < (std::min)(door.x1, width); ++x) {
                const int n = door.nibble(x, y);
                if (n == 0) {
                    continue;
                }
                const auto sum = static_cast<std::uint8_t>((std::min)(nibble(x, y) + n, 5));
                auto& b = packed[static_cast<std::size_t>(y) *
                                     static_cast<std::size_t>(bytes_per_row) +
                                 static_cast<std::size_t>(x / 2)];
                b = (x & 1) != 0 ? static_cast<std::uint8_t>((b & 0x0F) | (sum << 4))
                                 : static_cast<std::uint8_t>((b & 0xF0) | sum);
            }
        }
    }
};

// What a POI is. Everything with an icon on the game's minimap is one (its
// MinimapIcon names the kind); besides, every chest (Metadata/Chests/, most
// without an icon) and bosses.
enum class MapPoiKind : std::uint8_t {
    Exit = 0,  // area transitions, side areas
    Portal,    // portals: town portals, trial return portals, ...
    Waypoint,
    Strongbox,
    Shrine,
    Stash,
    Boss,
    // Every other minimap icon: league mechanics, crafting benches, ... (named
    // by the icon, MapPoi::icon).
    League,
    // Any openable container that is no special mechanic: chests, barrels,
    // crates, pots.
    Chest,
    Heist,    // smuggler's caches
    Essence,  // the Monolith: clicked three times
    Npc,
    Quest,  // quest objects and items
    Lore,   // story glyphs, plaques: clicked, they read out lore
};
inline constexpr std::size_t kMapPoiKinds =
    static_cast<std::size_t>(MapPoiKind::Lore) + 1;

// What auto-play can click open. The state of these POIs is read live.
[[nodiscard]] constexpr bool activatable(MapPoiKind kind) {
    return kind == MapPoiKind::Strongbox || kind == MapPoiKind::Chest ||
           kind == MapPoiKind::Heist ||
           kind == MapPoiKind::Essence || kind == MapPoiKind::Shrine;
}

// Each click advances it a step: it is clicked again while it is targetable,
// where the others are clicked once and then left to run their course.
[[nodiscard]] constexpr bool reclick(MapPoiKind kind) {
    return kind == MapPoiKind::Essence;
}

[[nodiscard]] inline const char* poi_name(MapPoiKind kind) {
    switch (kind) {
        case MapPoiKind::Exit:
            return "exit";
        case MapPoiKind::Portal:
            return "portal";
        case MapPoiKind::Waypoint:
            return "waypoint";
        case MapPoiKind::Strongbox:
            return "strongbox";
        case MapPoiKind::Shrine:
            return "shrine";
        case MapPoiKind::Stash:
            return "stash";
        case MapPoiKind::Boss:
            return "boss";
        case MapPoiKind::League:
            return "league";
        case MapPoiKind::Chest:
            return "chest";
        case MapPoiKind::Heist:
            return "heist cache";
        case MapPoiKind::Essence:
            return "essence";
        case MapPoiKind::Npc:
            return "NPC";
        case MapPoiKind::Quest:
            return "quest";
        case MapPoiKind::Lore:
            return "lore";
    }
    return "poi";
}

struct MapPoi {
    std::int32_t id = 0;
    GridPoint at{};
    MapPoiKind kind = MapPoiKind::Exit;
    // Its MinimapIcons.dat id (e.g. "AuguryEncounter"), empty when it has none.
    std::string icon;
    // Its minimap icon is hidden: the game knows of it but does not show it
    // yet (a portal that opens once the area is done). As of the last pass
    // that read it.
    bool hidden = false;
    // Activatable kinds, as of the last pass: the client lets you click it, it
    // has been opened, an encounter holds it shut (see kChestEncounter), and
    // for an essence how many clicks it has had (kTransitionableState).
    bool targetable = true;
    bool opened = false;
    bool encounter = false;
    std::uint8_t progress = 0;

    // The state a click can change, to tell whether one took.
    [[nodiscard]] unsigned state() const {
        return (targetable ? 1u : 0u) | (opened ? 2u : 0u) | (encounter ? 4u : 0u) |
               (hidden ? 8u : 0u) | (static_cast<unsigned>(progress) << 4);
    }
};

struct MonsterDebuff {
    std::string name;
    float remaining = 0.0f;
    float duration = 0.0f;
    std::int32_t source_id = 0;
};

// A live, hostile, attackable monster. A boss in an invulnerable phase is not
// attackable and is not listed, nor is one not in play yet (hidden_monster:
// frozen Legion monsters, ones still to emerge).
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
    // In the sleep list: beyond about kAwakeRange, as of the last map pass.
    bool asleep = false;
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
    // Every monster the client knows (within kKnownRange): the awake ones as
    // read this pass (about every 80ms), the sleeping ones as of the last map
    // pass (about once a second).
    std::vector<Monster> monsters;
    // Every ground item the client knows, read as the monsters are, plus the
    // ones seen in this area that are now beyond what it knows.
    std::vector<GroundItem> ground_items;
    // Live POIs plus ones remembered for this area.
    std::vector<MapPoi> pois;
    // Every door of the area seen so far, closed or opened.
    std::vector<Door> doors;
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

// Reads the player's cell every tick, the awake list about every 80ms, and on
// a map pass about once a second the sleep list too: the monsters, ground
// items, POIs and doors among them. Each entity's kind is read once per area,
// so static scenery is skipped after that; a door's cells are read once and
// whether it is closed on every pass that reads it. The walk grid is re-read
// every few seconds, with every door known opened in it.
class ActivityTracker {
   public:
    void reset();
    // Items known in `area` from before a reload: further out than the
    // lists read, they stay as last seen.
    void remember(std::uintptr_t area,
                  const std::unordered_map<std::int32_t, GroundItem>& items);
    const ActivitySnapshot& update(const Game& game,
                                   const GameObjectHandle& player,
                                   std::uintptr_t session, int near_range,
                                   std::chrono::steady_clock::time_point now);

   private:
    // What an entity id was found to be, for the entity at `address`. Its
    // path (POI or not), handle and components are read when first seen: an
    // entity's components do not change while it lives.
    struct Kind {
        std::uintptr_t address = 0;
        // The handle and components below are read (until then, retried).
        bool components_read = false;
        bool scenery = false;  // no Monster, WorldItem or door: never read again
        GameObjectHandle handle{};
        ComponentSet comps{};
    };

    // False when the lists cannot be read at all.
    bool scan(const Game& game, const GameObjectHandle& player,
              std::uintptr_t area, bool map_pass);
    // One scan, and the debug log lines for what it found.
    void scan_and_log(const Game& game, const GameObjectHandle& player,
                      std::uintptr_t area,
                      std::chrono::steady_clock::time_point now);
    // Classifies an entity, reading only what is not known yet. Null while
    // its components cannot be read.
    const Kind* classify(const Game& game, std::uintptr_t entity, std::int32_t id,
                         GridPoint at);
    // Reads the state of the POIs (whether hidden; for the activatable ones
    // also what a click changes): all on a map pass, else the ones within
    // kAwakeRange.
    void refresh_pois(const Game& game, bool map_pass);
    // Learns the door on first sight; else just whether it is closed. False
    // when it cannot be read.
    bool read_door(const Game& game, std::int32_t id, GridPoint at,
                   std::uintptr_t blockage);
    void refresh_walk(const Game& game, const GameObjectHandle& player,
                      std::uintptr_t area,
                      std::chrono::steady_clock::time_point now);

    ActivitySnapshot snap_{};
    std::uintptr_t area_ = 0;
    std::unordered_map<std::int32_t, Kind> kinds_;
    std::unordered_map<std::int32_t, MapPoi> pois_;
    // Every ground item seen in this area that is still there, as last read.
    std::unordered_map<std::int32_t, GroundItem> items_;
    // The sleeping monsters as of the last map pass.
    std::vector<Monster> sleeping_;
    std::unordered_map<std::int32_t, Door> doors_;
    // A door was found since the walk grid was read.
    bool doors_found_ = false;
    // Ground item ids already written to the debug log.
    std::unordered_set<std::int32_t> logged_items_;
    std::string logged_incomplete_;
    std::chrono::steady_clock::time_point next_scan_{};
    std::chrono::steady_clock::time_point next_map_{};
    std::chrono::steady_clock::time_point next_walk_{};
};

// An entity's cell (location cells); empty when unset (not placed yet).
[[nodiscard]] std::optional<GridPoint> read_cell(const Game& game, std::uintptr_t entity);
// GameObject id (kGameObjectId), 0 when unreadable. Seen live: ids from
// 0xC0000000 up (as unsigned) are the client's own entities (scenery,
// effects, projectiles), lower ones the server's.
[[nodiscard]] std::int32_t entity_id(const Game& game, std::uintptr_t entity);
// The session's Area*, 0 when there is none.
[[nodiscard]] std::uintptr_t read_session_area(const Game& game, std::uintptr_t session);

}  // namespace poe
