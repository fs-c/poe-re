#pragma once

#include "game/game.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace poe {

struct GameObjectHandle {
    std::uintptr_t address = 0;
    std::uintptr_t object_ref = 0;
    std::uintptr_t game_object = 0;
    std::uintptr_t slots = 0;
};

std::optional<GameObjectHandle> read_handle(const Game& game,
                                            std::uintptr_t handle_addr);

// FindComponentTypeInMap: key is the runtime address of the type-name literal.
std::optional<std::uintptr_t> get_component(const Game& game,
                                            const GameObjectHandle& handle,
                                            std::uintptr_t type_name_va);

std::optional<std::wstring> read_std_wstring(const Game& game,
                                             std::uintptr_t obj,
                                             std::uint32_t name_off,
                                             std::uint32_t size_off,
                                             std::uint32_t cap_off);

}  // namespace poe
