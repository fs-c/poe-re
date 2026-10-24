#pragma once

#include "game/game.hpp"
#include "game/player.hpp"
#include "game/skills.hpp"

#include <cstdint>
#include <mutex>
#include <string>

namespace poe {

// QueueSkill input. `targeted` writes the hover world XY first (area curses).
struct SkillUse {
    std::uintptr_t skill = 0;
    std::uintptr_t control = 0;
    std::uint32_t action_index = 0;
    std::int32_t grid_x = 0;
    std::int32_t grid_y = 0;
    float world_x = 0.0f;
    float world_y = 0.0f;
    bool targeted = false;
};

// One cast of `skill` with the hover on a location cell.
[[nodiscard]] SkillUse aimed_skill_use(const SkillSnapshot& skill,
                                       std::int32_t grid_x,
                                       std::int32_t grid_y);

class Actions {
   public:
    using UseFlaskSlotFn = std::uint8_t (*)(void* session, std::uint32_t slot);
    using PopGameStateFn = void (*)(void* game,
                                    std::uint32_t count,
                                    bool deferred);
    using QueueSkillFn = void (*)(void* state_controller,
                                  std::uint32_t action_index,
                                  void* skill_shared_ptr);
    // Hover_SetEntity(hover, &saved_entity). See kHoverSetEntityAob.
    using ClearHoverEntityFn = void (*)(void* hover, void* entity);
    using UseSkillAtTargetFn = void (*)(void* session,
                                        std::uint16_t skill_key,
                                        std::int32_t entity_id,
                                        const std::int32_t* grid,
                                        std::uint16_t flags,
                                        std::uint8_t extra);

    bool resolve(const Game& game);
    void use_flask(const Game& game,
                   const PlayerSnapshot& player,
                   std::uint32_t slot);
    void use_skill(const Game& game,
                   const PlayerSnapshot& player,
                   const SkillUse& use);
    // Ground-target Session_UseSkillAtTarget. skill_key is Skill+0x40.
    // entity id 0 uses grid as absolute Location cells.
    void move_to_grid(const Game& game,
                      const PlayerSnapshot& player,
                      std::uint16_t skill_key,
                      std::int32_t grid_x,
                      std::int32_t grid_y,
                      const char* label = "move");
    // Left click on a ground item: walk to it and pick it up (Interact on the
    // WorldItem entity `entity_id`).
    void pick_up(const Game& game,
                 const PlayerSnapshot& player,
                 std::int32_t entity_id,
                 std::int32_t grid_x,
                 std::int32_t grid_y);
    void open_pause(const Game& game, const PlayerSnapshot& player);

    [[nodiscard]] bool ready() const;
    [[nodiscard]] std::string note() const;

   private:
    void set_note(std::string text);
    void use_at_target(const Game& game,
                       const PlayerSnapshot& player,
                       std::uint16_t skill_key,
                       std::int32_t entity_id,
                       std::int32_t grid_x,
                       std::int32_t grid_y,
                       const char* label);

    UseFlaskSlotFn use_flask_ = nullptr;
    PopGameStateFn pop_state_ = nullptr;
    QueueSkillFn queue_skill_ = nullptr;
    ClearHoverEntityFn clear_hover_ = nullptr;
    UseSkillAtTargetFn use_at_target_ = nullptr;
    std::string note_ = "resolving...";
    mutable std::mutex mu_;
};

}  // namespace poe
