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
    // The label the flask bar shows, which names the flask: its base type
    // ("Divine Life Flask"), with the affixes of a magic one, or a unique's
    // name. Empty until the bar has labelled a magic or unique flask.
    std::string name;
    std::string base_name;
    // Its item's entity id: the source of the buffs it applies.
    std::int32_t entity_id = 0;
    // The buff its Flasks.dat row applies, 0 for tinctures. Flasks of one
    // base share it.
    std::uintptr_t buff_def = 0;
    std::int32_t charges = 0;
    std::int32_t charges_max = 0;
    std::int32_t per_use = 0;
    // Its effect (a buff its item applied) is on the player, and how long it
    // has left. Slots of one flask share it (see same_flask).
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

// Flasks (and tinctures) with the same label are one flask: one rule, one
// effect, used from one slot at a time. Two of one base with other affixes
// (an instant and a slow life flask) are two.
[[nodiscard]] inline bool same_flask(const FlaskSlotSnapshot& a,
                                     const FlaskSlotSnapshot& b) {
    return a.occupied && b.occupied && !a.name.empty() && a.name == b.name;
}

struct FlaskBarSnapshot {
    std::array<FlaskSlotSnapshot, kFlaskSlots> slots{};
};

// The bar with each slot's effect matched against the player's buffs.
std::optional<FlaskBarSnapshot> read_flask_bar(const Game& game,
                                               std::uintptr_t session,
                                               const BuffsSnapshot& buffs);

}  // namespace poe
