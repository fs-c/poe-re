#pragma once

#include "poe/game.hpp"
#include "poe/player.hpp"

#include <cstdint>
#include <mutex>
#include <string>

namespace poe::overlay {

class Actions {
   public:
    using UseFlaskSlotFn = std::uint8_t (*)(void* session, std::uint32_t slot);
    // state is a by-value MSVC shared_ptr {obj*, control*}; callee destroys it.
    using PushGameStateFn = void (*)(void* game,
                                     void* state_shared_ptr,
                                     bool deferred);
    using PopGameStateFn = void (*)(void* game,
                                    std::uint32_t count,
                                    bool deferred);
    using SessionUnpauseFn = void (*)(void* session);
    using QueueSkillFn = void (*)(void* state_controller,
                                  std::uint32_t action_index,
                                  void* skill_shared_ptr);

    struct SkillUse {
        std::uintptr_t skill = 0;
        std::uintptr_t control = 0;
        std::uint32_t action_index = 0;
    };

    bool resolve(const Game& game);
    void use_flask(const Game& game, std::uint32_t slot);
    void use_skill(const Game& game, SkillUse use);
    void open_pause(const Game& game);

    [[nodiscard]] bool ready() const;
    [[nodiscard]] std::string note() const;

   private:
    void set_note(std::string text);

    LocalPlayerLocator locator_;
    UseFlaskSlotFn use_flask_ = nullptr;
    PushGameStateFn push_state_ = nullptr;
    PopGameStateFn pop_state_ = nullptr;
    SessionUnpauseFn session_unpause_ = nullptr;
    QueueSkillFn queue_skill_ = nullptr;
    std::string note_ = "resolving...";
    mutable std::mutex mu_;
};

}  // namespace poe::overlay
