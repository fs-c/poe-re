#pragma once

#include "game/controls.hpp"
#include "game/game.hpp"
#include "game/grid.hpp"
#include "game/player.hpp"
#include "game/skills.hpp"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

namespace poe {

// One cast of a bound skill (QueueSkill). With `aim`, the hover is put on
// that cell first.
struct SkillUse {
    std::uintptr_t skill = 0;
    std::uintptr_t control = 0;
    std::uint32_t action_index = 0;
    std::optional<GridPoint> aim;
};

[[nodiscard]] inline SkillUse skill_use(const SkillSnapshot& skill,
                                        std::optional<GridPoint> aim = {}) {
    return {skill.address, skill.control, skill.action_index, aim};
}

// The game functions the overlay calls. Found once (resolve, scanner thread);
// every call is guarded against faults, and refuses while the area is not
// live (it is null or freed during an instance swap). The game calls run on
// the Sim's tick, toggle_pause on the window thread.
class Actions {
   public:
    explicit Actions(const Game& game) : game_(game) {}

    bool resolve();
    [[nodiscard]] bool ready() const;

    void use_flask(const PlayerSnapshot& player, int slot);
    void use_skill(const PlayerSnapshot& player, const SkillUse& use);
    // Session_UseSkillAtTarget on the ground: Move, by its Skill+0x40 key.
    void move_to(const PlayerSnapshot& player, std::uint16_t move_key,
                 GridPoint at);
    // A left click on an entity (Interact): walk to it and pick it up or use it.
    void interact(const PlayerSnapshot& player, std::int32_t entity_id,
                  GridPoint at);
    // Opens the escape menu (pausing the game), or closes it when it is open.
    void toggle_pause(const PlayerSnapshot& player);

    // What the last call did, for the HUD.
    [[nodiscard]] std::string note() const;

   private:
    using UseFlaskSlotFn = std::uint8_t (*)(void* session, std::uint32_t slot);
    using PopGameStateFn = void (*)(void* game, std::uint32_t count,
                                    bool deferred);
    using QueueSkillFn = void (*)(void* state_controller,
                                  std::uint32_t action_index,
                                  void* skill_shared_ptr);
    // Hover_SetEntity(hover, &saved_entity). See kHoverSetEntityAob.
    using HoverSetEntityFn = void (*)(void* hover, void* entity);
    using UseSkillAtTargetFn = void (*)(void* session, std::uint16_t skill_key,
                                        std::int32_t entity_id,
                                        const std::int32_t* grid,
                                        std::uint16_t flags, std::uint8_t extra);

    struct Fns {
        UseFlaskSlotFn use_flask = nullptr;
        PopGameStateFn pop_state = nullptr;
        QueueSkillFn queue_skill = nullptr;
        HoverSetEntityFn hover_set_entity = nullptr;
        UseSkillAtTargetFn use_at_target = nullptr;
    };

    [[nodiscard]] Fns fns() const;
    void set_note(const char* fmt, ...);
    // Puts the skill hover on a cell, clearing a hovered entity.
    bool aim_hover(const PlayerSnapshot& player, GridPoint at,
                   HoverSetEntityFn set_entity);
    void use_at_target(const PlayerSnapshot& player, std::uint16_t skill_key,
                       std::int32_t entity_id, GridPoint at, const char* label);
    void open_escape_menu(const PlayerSnapshot& player);

    const Game& game_;
    mutable std::mutex mu_;
    Fns fns_;
    bool ready_ = false;
    std::string note_ = "resolving...";
};

// Controls that call the game, for one tick's player.
class GameControls final : public Controls {
   public:
    GameControls(Actions& actions, const PlayerSnapshot& player)
        : actions_(actions), player_(player) {}

    void cast(const SkillSnapshot& skill, GridPoint at) override {
        actions_.use_skill(player_, skill_use(skill, at));
    }
    void move(std::uint16_t move_key, GridPoint at) override {
        actions_.move_to(player_, move_key, at);
    }
    void interact(std::int32_t entity_id, GridPoint at) override {
        actions_.interact(player_, entity_id, at);
    }

   private:
    Actions& actions_;
    const PlayerSnapshot& player_;
};

}  // namespace poe
