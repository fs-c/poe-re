#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"
#include "model/buffs.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace poe {

std::optional<BuffsSnapshot> read_buffs(const Game& game,
                                        const GameObjectHandle& handle);

// A buff with BuffDefinitions Id `id` is on the Buffs component `buffs`;
// nothing when its list cannot be read.
std::optional<bool> has_buff(const Game& game, std::uintptr_t buffs, std::string_view id);

}  // namespace poe
