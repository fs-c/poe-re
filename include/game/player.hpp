#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"
#include "model/player.hpp"

#include <atomic>
#include <cstdint>
#include <optional>
#include <utility>

namespace poe {

// Empty when the controller is missing.
std::optional<CameraSnapshot> read_camera(const Game& game,
                                          std::uintptr_t the_game);

// World position of the entity's Render component.
[[nodiscard]] std::optional<std::pair<float, float>> read_world_xy(
    const Game& game, const GameObjectHandle& entity);

[[nodiscard]] bool escape_menu_on_stack(const Game& game,
                                        const PlayerSnapshot& snap);

// Finds the globals once (scan(), scanner thread), then refresh() follows
// them (the Sim's tick).
class LocalPlayerLocator {
   public:
    // AOB scans; true once everything was found.
    bool scan(const Game& game);
    [[nodiscard]] bool ready() const {
        return ready_.load(std::memory_order_acquire);
    }
    // Empty when not ready or not in an instance.
    std::optional<PlayerSnapshot> refresh(const Game& game) const;

   private:
    std::uintptr_t escape_vtable_ = 0;
    std::uintptr_t session_holder_global_ = 0;
    std::uintptr_t the_game_global_ = 0;
    std::atomic<bool> ready_{false};
};

}  // namespace poe
