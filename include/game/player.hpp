#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"
#include "game/life.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>

namespace poe {

// The local player, and the game objects reached through it that the Sim and
// the game calls need.
struct PlayerSnapshot {
    GameObjectHandle handle{};
    std::wstring name;
    std::optional<LifeSnapshot> life;
    std::uintptr_t session = 0;  // ClientInstanceSession*
    std::uintptr_t the_game = 0;
    std::uintptr_t ingame_state = 0;
    // EscapeMenuController*, the shared_ptr slot on TheGame that holds it,
    // and its vtable.
    std::uintptr_t escape_menu = 0;
    std::uintptr_t escape_slot = 0;
    std::uintptr_t escape_vtable = 0;
};

// The gameplay camera.
struct CameraSnapshot {
    // Radians. The built-in minimap treats yaw + pi/4 as "up" (yaw 0 looks
    // toward +X+Y).
    float yaw = 0.0f;
    // Height of the ground under the player, world units.
    float ground_z = 0.0f;
    // Row-major, row vectors: clip = (x, y, z, 1) * view * proj.
    std::array<float, 16> view{};
    std::array<float, 16> proj{};

    // World position to pixels of a w x h window. False when behind the camera.
    [[nodiscard]] bool project(float x, float y, float z, float w, float h,
                               float* sx, float* sy) const {
        float c[4];
        for (int j = 0; j < 4; ++j) {
            c[j] = x * view[j] + y * view[4 + j] + z * view[8 + j] + view[12 + j];
        }
        float clip[4];
        for (int j = 0; j < 4; ++j) {
            clip[j] = c[0] * proj[j] + c[1] * proj[4 + j] + c[2] * proj[8 + j] +
                      c[3] * proj[12 + j];
        }
        if (clip[3] <= 1.0f) {
            return false;
        }
        *sx = (clip[0] / clip[3] * 0.5f + 0.5f) * w;
        *sy = (0.5f - clip[1] / clip[3] * 0.5f) * h;
        return true;
    }
};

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
