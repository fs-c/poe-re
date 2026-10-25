#pragma once

#include "game/buffs.hpp"
#include "game/game.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace poe {

inline constexpr int kFlaskSlots = 5;

struct FlaskSlotSnapshot {
    int index = -1;
    bool occupied = false;
    bool tincture = false;
    // The label the flask bar shows (affixed for magic flasks), and the base
    // type ("Quicksilver Flask").
    std::string name;
    std::string base_name;
    std::int32_t entity_id = 0;
    // The buff its Flasks.dat row applies, 0 for tinctures.
    std::uintptr_t buff_def = 0;
    std::int32_t charges = 0;
    std::int32_t charges_max = 0;
    std::int32_t per_use = 0;
    // Its effect is on the player, and how long it has left. Flasks of one
    // base share it (see same_flask).
    bool effect_active = false;
    float effect_remaining = 0.0f;
    std::uintptr_t effect_buff = 0;

    [[nodiscard]] bool can_pay() const {
        if (!occupied) {
            return false;
        }
        if (per_use > 0) {
            return charges >= per_use;
        }
        return tincture || charges > 0;
    }
};

// Flasks (and tinctures) of the same base are one flask: one rule, one
// effect, used from one slot at a time.
[[nodiscard]] inline bool same_flask(const FlaskSlotSnapshot& a,
                                     const FlaskSlotSnapshot& b) {
    return a.occupied && b.occupied && !a.base_name.empty() &&
           a.base_name == b.base_name;
}

struct FlaskBarSnapshot {
    std::array<FlaskSlotSnapshot, kFlaskSlots> slots{};
};

// The bar with each slot's effect matched against the player's buffs.
std::optional<FlaskBarSnapshot> read_flask_bar(const Game& game,
                                               std::uintptr_t session,
                                               const BuffsSnapshot& buffs);

}  // namespace poe
