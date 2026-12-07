#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"
#include "model/activity.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace poe {

// Reads the player's cell every tick, the awake list about every 80ms, and on
// a map pass about once a second the sleep list too: the monsters, ground
// items, POIs and doors among them. Each entity's kind is read once per area,
// so static scenery is skipped after that; a door's cells are read once and
// whether it is closed on every pass that reads it. The walk grid is re-read
// every few seconds, with every door known opened in it.
class ActivityTracker {
   public:
    void reset();
    // Ground items and POIs known in `area` from before a reload (the event
    // log, Resume): further out than the lists read, they stay as last seen.
    void remember(std::uintptr_t area, const std::vector<GroundItem>& items,
                  const std::vector<MapPoi>& pois);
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
        // Its path was read and classified (until then, retried).
        bool path_read = false;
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
    // belief::kAwakeRange.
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
