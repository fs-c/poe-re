#pragma once

#include "game/game.hpp"
#include "model/stats.hpp"

#include <array>
#include <cstdint>
#include <optional>

namespace poe {

// Each stat's id: its row in Data/Stats.dat plus one, read from the game's
// resource cache (offsets.hpp kResourceCacheAob) once the file is loaded.
class StatIds {
   public:
    // Until it succeeds: finds Data/Stats.dat and every one of kStatIds in it.
    bool resolve(const Game& game);
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] int id(Stat s) const { return ids_[static_cast<std::size_t>(s)]; }

   private:
    std::uintptr_t cache_global_ = 0;
    std::array<int, kStatCount> ids_{};
    bool ready_ = false;
};

// A stat container's values (offsets.hpp kStatContainerPairsBegin: the Stats
// component's, a skill's). Nothing when unreadable.
std::optional<StatValues> read_stats(const Game& game, std::uintptr_t container,
                                     const StatIds& ids);

}  // namespace poe
