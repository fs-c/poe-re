#pragma once

#include "game/game.hpp"
#include "game/player.hpp"

#include <cstdint>
#include <mutex>
#include <string>

namespace poe {

class Actions {
   public:
    using UseFlaskSlotFn = std::uint8_t (*)(void* session, std::uint32_t slot);
    using PopGameStateFn = void (*)(void* game,
                                    std::uint32_t count,
                                    bool deferred);
    using QueueSkillFn = void (*)(void* state_controller,
                                  std::uint32_t action_index,
                                  void* skill_shared_ptr);

    struct SkillUse {
        std::uintptr_t skill = 0;
        std::uintptr_t control = 0;
        std::uint32_t action_index = 0;
    };

    bool resolve(const Game& game);
    void use_flask(const Game& game,
                   const PlayerSnapshot& player,
                   std::uint32_t slot);
    void use_skill(const Game& game,
                   const PlayerSnapshot& player,
                   SkillUse use);
    void open_pause(const Game& game, const PlayerSnapshot& player);

    [[nodiscard]] bool ready() const;
    [[nodiscard]] std::string note() const;

   private:
    void set_note(std::string text);

    UseFlaskSlotFn use_flask_ = nullptr;
    PopGameStateFn pop_state_ = nullptr;
    QueueSkillFn queue_skill_ = nullptr;
    std::string note_ = "resolving...";
    mutable std::mutex mu_;
};

}  // namespace poe
