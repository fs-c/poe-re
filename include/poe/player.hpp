#pragma once

#include "poe/handle.hpp"
#include "poe/life.hpp"
#include "poe/process.hpp"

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
    std::uintptr_t session = 0;
};

std::optional<PlayerSnapshot> read_player(const Process& proc, std::uintptr_t player_addr);

// Session-holder AOB in .text → g_SessionHolder → session+0xC810 → Player*.
std::optional<PlayerSnapshot> find_local_player(const Process& proc);
std::vector<std::uintptr_t> scan_session_holder(const Process& proc);

// Scans AOB once, then follows the cached globals on later refresh() calls.
class LocalPlayerLocator {
public:
    void reset();
    std::optional<PlayerSnapshot> refresh(const Process& proc);
    [[nodiscard]] bool has_globals() const { return !session_holder_globals_.empty(); }

private:
    bool ensure_globals(const Process& proc);

    std::uintptr_t image_base_ = 0;
    std::vector<std::uintptr_t> session_holder_globals_;
    std::vector<std::uintptr_t> the_game_globals_;
};

} // namespace poe
