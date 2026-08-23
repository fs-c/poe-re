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
};

struct FlaskBarSnapshot {
    std::uintptr_t inventories = 0;
    std::uintptr_t inventory = 0;
    std::uintptr_t item_tree = 0;
    const char* source = nullptr;
    std::array<FlaskSlotSnapshot, 5> slots{};
};

std::optional<FlaskBarSnapshot> read_flask_bar(const Process& proc, const GameObjectHandle& player_handle,
                                               std::uintptr_t session);

} // namespace poe
