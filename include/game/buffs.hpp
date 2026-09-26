#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace poe {

struct BuffSnapshot {
    std::uintptr_t address = 0;
    std::uintptr_t definition = 0;
    std::uintptr_t loader = 0;
    std::string name;
    std::uint16_t charges = 0;
    std::uint16_t skill_flags = 0;  // Skill+0x40
    std::int16_t skill_id = 0;      // Skill+0x42
    int def_index = -1;             // BuffDefinitions row, 0-based
    std::int32_t source_id = 0;
    float max_time = 0.0f;
    float timer = 0.0f;
    std::uint8_t flags = 0;
    bool hidden = false;
    bool invisible = false;
    std::vector<std::int32_t> magnitudes;

    [[nodiscard]] bool timed() const {
        return max_time > 0.05f && timer >= 0.0f && timer <= max_time + 1.0f;
    }
};

struct BuffsSnapshot {
    std::uintptr_t address = 0;
    std::vector<BuffSnapshot> buffs;
};

std::optional<BuffsSnapshot> read_buffs(const Game& game,
                                        const GameObjectHandle& handle);

}  // namespace poe
