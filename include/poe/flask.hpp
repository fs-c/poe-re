#pragma once

#include "poe/handle.hpp"
#include "poe/process.hpp"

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
    std::uintptr_t item = 0;
    std::uintptr_t flask = 0;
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

struct FlaskBarSnapshot {
    std::uintptr_t inventories = 0;
    std::uintptr_t inventory = 0;
    std::uintptr_t item_tree = 0;
    const char* source = nullptr;
    std::array<FlaskSlotSnapshot, 5> slots{};
};

struct BuffsSnapshot;

std::optional<FlaskBarSnapshot> read_flask_bar(const Process& proc, const GameObjectHandle& player_handle,
                                               std::uintptr_t session);

// Assign each timed buff to at most one flask slot (source_id + flask buff def).
void apply_flask_effects(FlaskBarSnapshot& flasks, const BuffsSnapshot& buffs);

} // namespace poe
