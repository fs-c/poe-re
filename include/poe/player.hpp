#pragma once

#include "poe/handle.hpp"
#include "poe/life.hpp"
#include "poe/process.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace poe {

struct PlayerSnapshot {
    std::uintptr_t address = 0;
    std::uintptr_t vtable = 0;
    std::uintptr_t handle_ptr = 0;
    GameObjectHandle handle{};
    std::wstring name;
    std::optional<LifeSnapshot> life;
    std::uintptr_t ingame_state = 0;
    std::uintptr_t session = 0;
};

std::optional<PlayerSnapshot> read_player(const Process& proc, std::uintptr_t player_addr);

// InGameState+0x2C8 → ClientInstanceSession+0xC810 → Player*
std::optional<PlayerSnapshot> find_local_player(const Process& proc);

} // namespace poe
