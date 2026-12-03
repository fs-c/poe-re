#pragma once

#include "game/game.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace poe {

// The stats the overlay uses, by their Stats.dat Id. Values are the game's
// final ones: the player's after gear, passives, flasks and buffs; a skill's
// as its tooltip shows them. An absent stat is 0, as in the game.
enum class Stat : std::uint8_t {
    MovementSpeed,     // movement_velocity_+%
    AttacksPerSecond,  // hundred_times_attacks_per_second (x100)
    TravelDistance,    // skill_maximum_travel_distance_+%
    DamagePerSecond,   // hundred_times_damage_per_second (x100, the tooltip's)
    Count
};

inline constexpr std::size_t kStatCount = static_cast<std::size_t>(Stat::Count);
inline constexpr std::array<std::string_view, kStatCount> kStatIds = {
    "movement_velocity_+%",
    "hundred_times_attacks_per_second",
    "skill_maximum_travel_distance_+%",
    "hundred_times_damage_per_second",
};

struct StatValues {
    std::array<int, kStatCount> values{};

    [[nodiscard]] int operator[](Stat s) const {
        return values[static_cast<std::size_t>(s)];
    }
};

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
