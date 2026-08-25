#pragma once

#include "poe/handle.hpp"
#include "poe/life.hpp"
#include "poe/process.hpp"

#include <atomic>
#include <cstdint>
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
    std::uintptr_t session = 0;
};

std::optional<PlayerSnapshot> read_player(const Process& proc,
                                          std::uintptr_t player_addr);

// Session-holder AOB in .text → g_SessionHolder → session+0xC810 → Player*.
std::optional<PlayerSnapshot> find_local_player(const Process& proc);
std::vector<std::uintptr_t> scan_session_holder(const Process& proc);
[[nodiscard]] bool escape_menu_on_stack(const Process& proc,
                                        const PlayerSnapshot& snap);

// AOB once (ensure_globals), then refresh() follows those globals.
class LocalPlayerLocator {
   public:
    void reset();
    bool ensure_globals(const Process& proc);
    std::optional<PlayerSnapshot> refresh(const Process& proc);
    [[nodiscard]] bool ready() const {
        return ready_.load(std::memory_order_acquire);
    }

   private:
    std::uintptr_t image_base_ = 0;
    std::vector<std::uintptr_t> session_holder_globals_;
    std::vector<std::uintptr_t> the_game_globals_;
    std::atomic<bool> ready_{false};
};

}  // namespace poe
