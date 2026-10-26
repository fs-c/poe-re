#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace poe {

struct BuffSnapshot {
    std::uintptr_t address = 0;
    std::uintptr_t definition = 0;  // BuffDefinitions row
    int def_index = -1;             // its row index, -1 when unknown
    std::string name;               // BuffDefinitions Id
    std::uint16_t charges = 0;
    // The source skill's Skill+0x40 key and SkillId, on skill buffs.
    std::uint16_t skill_key = 0;
    std::int16_t skill_id = 0;
    std::int32_t source_id = 0;  // entity id of what applied it
    float max_time = 0.0f;
    float timer = 0.0f;  // seconds left
    bool hidden = false;
    bool invisible = false;
    std::vector<std::int32_t> magnitudes;

    [[nodiscard]] bool timed() const {
        return max_time > 0.05f && timer >= 0.0f && timer <= max_time + 1.0f;
    }
};

struct BuffsSnapshot {
    std::vector<BuffSnapshot> buffs;
};

std::optional<BuffsSnapshot> read_buffs(const Game& game,
                                        const GameObjectHandle& handle);

// A buff with BuffDefinitions Id `id` is on the Buffs component `buffs`;
// nothing when its list cannot be read.
std::optional<bool> has_buff(const Game& game, std::uintptr_t buffs, std::string_view id);

}  // namespace poe
