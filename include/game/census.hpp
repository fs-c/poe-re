#pragma once

#include "base/event_log.hpp"
#include "game/game.hpp"
#include "model/census.hpp"
#include "model/grid.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe {

// Writes to the event log every entity of the area as it appears, sleeps,
// wakes and goes ("entity"), monsters and other entities with Life as they die
// ("died"). Every entity counts, the client's
// own scenery and effects too. The awake list is read every kAwakeEvery, the
// sleep list every kSleepEvery.
//
// On a reload it goes on from the event log (resume): the area it was in, and
// the entities logged there, which are not logged again when still there.
class EntityCensus {
   public:
    static constexpr auto kAwakeEvery = std::chrono::milliseconds(100);
    static constexpr auto kSleepEvery = std::chrono::milliseconds(1000);

    void reset();
    // `lines`: the area's lines (EventLog::take_resume), its "area" line first.
    void resume(const std::vector<std::string>& lines);
    // Area_Tick, after Core::enter (which logs the area). `pos` is the
    // player's cell.
    void tick(const Game& game, std::uintptr_t area, GridPoint pos,
              std::chrono::steady_clock::time_point now, EventSink& log);

   private:
    struct Info {
        std::string path;
        GridPoint at{};
        std::uintptr_t life = 0;  // Life component, 0 when none
        bool alive = false;
    };

    void apply(const Game& game, const std::vector<CensusBook::Change>& changes,
               const std::unordered_map<std::uint32_t, std::uintptr_t>& address,
               GridPoint pos, EventSink& log);

    std::uintptr_t area_ = 0;
    CensusBook book_;
    std::unordered_map<std::uint32_t, Info> info_;
    std::chrono::steady_clock::time_point next_awake_{};
    std::chrono::steady_clock::time_point next_sleep_{};
};

}  // namespace poe
