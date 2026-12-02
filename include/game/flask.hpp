#pragma once

#include "game/buffs.hpp"
#include "game/game.hpp"
#include "game/item.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace poe {

inline constexpr int kFlaskSlots = 5;

struct FlaskSlotSnapshot {
    int index = -1;
    bool occupied = false;
    bool tincture = false;
    // The label the flask bar shows (affixed for magic flasks), else the base
    // type ("Divine Life Flask").
    std::string name;
    std::string base_name;
    // Its implicit and explicit mods.
    ItemMods mods;
    // What the flask is: its base and the Ids of its mods ("Divine Life
    // Flask: FlaskExtraLifeCostsMana1, FlaskInstantRecoveryOnLowLife1"),
    // whatever their rolls. Empty when its mods are unreadable.
    std::string key;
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

// Flasks (and tinctures) with one key are one flask: one rule, one effect,
// used from one slot at a time. Two of one base with other mods (an instant
// and a slow life flask) are two.
[[nodiscard]] inline bool same_flask(const FlaskSlotSnapshot& a,
                                     const FlaskSlotSnapshot& b) {
    return a.occupied && b.occupied && !a.key.empty() && a.key == b.key;
}

// The key of a flask of base `base_name` with `mods`.
[[nodiscard]] inline std::string flask_key(const std::string& base_name,
                                           const ItemMods& mods) {
    std::vector<std::string> ids;
    for (const auto* list : {&mods.implicits, &mods.explicits}) {
        for (const auto& m : *list) {
            ids.push_back(m.id);
        }
    }
    std::sort(ids.begin(), ids.end());
    std::string key = base_name;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        key += (i == 0 ? ": " : ", ") + ids[i];
    }
    return key;
}

struct FlaskBarSnapshot {
    std::array<FlaskSlotSnapshot, kFlaskSlots> slots{};
};

// The bar with each slot's effect matched against the player's buffs.
std::optional<FlaskBarSnapshot> read_flask_bar(const Game& game,
                                               std::uintptr_t session,
                                               const BuffsSnapshot& buffs);

}  // namespace poe
