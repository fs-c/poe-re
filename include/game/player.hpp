#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"
#include "game/life.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace poe {

struct PlayerSnapshot {
    std::uintptr_t address = 0;
    std::uintptr_t vtable = 0;
    std::uintptr_t handle_ptr = 0;
    GameObjectHandle handle{};
    std::wstring name;
    std::optional<LifeSnapshot> life;
    std::uintptr_t ingame_state = 0;
    std::uintptr_t the_game = 0;
    std::uintptr_t escape_menu = 0;  // EscapeMenuController*
    std::uintptr_t escape_slot = 0;  // shared_ptr slot on TheGame
    std::uintptr_t escape_vtable = 0;
    std::uintptr_t session = 0;
};

std::optional<PlayerSnapshot> read_player(const Game& game,
                                          std::uintptr_t player_addr);

// Yaw of the gameplay camera, radians. Empty when the controller is missing.
std::optional<float> read_camera_yaw(const Game& game,
                                     std::uintptr_t the_game);

[[nodiscard]] bool escape_menu_on_stack(const Game& game,
                                        const PlayerSnapshot& snap);

// AOB once (ensure_globals), then refresh() follows those globals.
class LocalPlayerLocator {
   public:
    void reset();
    bool ensure_globals(const Game& game);
    std::optional<PlayerSnapshot> refresh(const Game& game);
    [[nodiscard]] bool ready() const {
        return ready_.load(std::memory_order_acquire);
    }

   private:
    std::uintptr_t image_base_ = 0;
    std::uintptr_t escape_vtable_ = 0;
    std::vector<std::uintptr_t> session_holder_globals_;
    std::vector<std::uintptr_t> the_game_globals_;
    std::atomic<bool> ready_{false};
    std::mutex mu_;
};

}  // namespace poe
