#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace poe {

struct FlaskSlotSnapshot {
    int index = -1;
    bool occupied = false;
    bool tincture = false;
    std::string name;
    std::string base_name;
    std::uintptr_t item = 0;
    std::uintptr_t flask = 0;
    std::uintptr_t flask_type = 0;
    std::uintptr_t charges = 0;
    std::int32_t current = 0;
    std::int32_t max = 0;
    std::int32_t per_use = 0;
    std::int32_t uses = 0;
    std::int32_t entity_id = 0;
    std::uintptr_t buff_def = 0;
    std::uintptr_t effect_buff = 0;
    bool effect_active = false;
    float effect_remaining = 0.0f;
};

// Same flask effect for keep-up sharing. Affixed HUD names are ignored.
enum class FlaskEquiv : int {
    None = 0,
    BaseName,
    FlaskType,
    BuffDef,
};

[[nodiscard]] inline const char* flask_equiv_label(FlaskEquiv e) {
    switch (e) {
        case FlaskEquiv::BaseName:
            return "base name";
        case FlaskEquiv::FlaskType:
            return "flask type";
        case FlaskEquiv::BuffDef:
            return "buff def";
        default:
            return "none";
    }
}

[[nodiscard]] inline FlaskEquiv flask_equiv(const FlaskSlotSnapshot& a,
                                            const FlaskSlotSnapshot& b) {
    if (!a.occupied || !b.occupied || a.tincture || b.tincture) {
        return FlaskEquiv::None;
    }
    if (!a.base_name.empty() && a.base_name == b.base_name) {
        return FlaskEquiv::BaseName;
    }
    if (a.flask_type != 0 && b.flask_type != 0) {
        return a.flask_type == b.flask_type ? FlaskEquiv::FlaskType
                                            : FlaskEquiv::None;
    }
    if (a.buff_def != 0 && a.buff_def == b.buff_def) {
        return FlaskEquiv::BuffDef;
    }
    return FlaskEquiv::None;
}

struct FlaskBarSnapshot {
    std::uintptr_t inventory = 0;
    std::uintptr_t item_tree = 0;
    std::array<FlaskSlotSnapshot, 5> slots{};
};

struct BuffsSnapshot;

std::optional<FlaskBarSnapshot> read_flask_bar(
    const Game& game,
    const GameObjectHandle& player_handle,
    std::uintptr_t session);

// Apply each timed flask buff to every slot of that flask type (two
// Quicksilvers share one movement buff). Source id still binds a buff to a
// specific item when the type pointer is missing.
void apply_flask_effects(FlaskBarSnapshot& flasks, const BuffsSnapshot& buffs);

}  // namespace poe
