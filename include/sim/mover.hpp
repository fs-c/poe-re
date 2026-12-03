#pragma once

#include "game/actions.hpp"
#include "game/skills.hpp"
#include "sim/explore_plan.hpp"
#include "sim/movement.hpp"

#include <chrono>
#include <cstdint>
#include <string_view>

namespace poe::sim {

// The bound movement skills auto-play was given (either may be null), and the
// player's stats.
struct MoveSkills {
    const SkillSnapshot* travel = nullptr;
    const SkillSnapshot* blink = nullptr;
    StatValues player;
};

MoveSkills movement_skills(const SkillsSnapshot& skills, std::string_view travel_id,
                           std::string_view blink_id);

// Gets the character to a point: clicks Move, or casts a movement skill
// along the way when it is allowed, ready, and the MoveModel says the stretch
// is long enough for it. Every goal moves through here, the route and a
// fight alike.
//
// A travel skill it cast is followed to its end: when it is about to end (near
// where it was aimed or its learned reach, or stopped) a ready blink goes out,
// which cuts recovery such as a slam's; otherwise Move is clicked, as a held
// move input does, so the character walks on. Meanwhile nothing else should
// be cast.
//
// The game's stats give speeds and reaches up to a constant of the game
// (movement.hpp kWalkBase, kTravelUse, kBlinkBase), which it learns as it
// goes; model() hands the result to the planner.
class Mover {
   public:
    void reset();

    // The model to plan with: the bound skills, priced with what was measured.
    [[nodiscard]] MoveModel model(const MoveSkills& skills) const;

    // Every tick, before go(): tracks a travel cast and measures movement.
    void observe(GridPoint pos, const SkillsSnapshot& skills,
                 const MoveSkills& move, std::chrono::steady_clock::time_point now);

    // A travel skill it cast is out, or may still come out.
    [[nodiscard]] bool travelling() const { return travel_; }
    // Where that travel skill ends: where it was aimed, or as far as its
    // learned reach goes that way.
    [[nodiscard]] GridPoint lands_at() const;

    // A skill (or an Interact click) cast now is not dropped: no travel skill is
    // out, or in its recovery, and no blink is landing.
    [[nodiscard]] bool can_cast(std::chrono::steady_clock::time_point now) const {
        return !travel_ && now >= cast_free_;
    }

    // Toward `aim`, which is on a straight open line from `pos`.
    void go(GridPoint pos, GridPoint aim, const MoveSkills& move,
            MoveOptions opts, const SkillsSnapshot& skills, const Controls& ctl,
            std::chrono::steady_clock::time_point now);

    // Another skill went out and replaced the held move: click again now.
    void interrupted();

    // What the last go() did, for the HUD and the log.
    [[nodiscard]] const char* note() const { return note_; }

   private:
    void blink(GridPoint pos, GridPoint aim, const MoveSkills& move,
               const Controls& ctl, std::chrono::steady_clock::time_point now);
    void click(GridPoint at, std::uint16_t move_key, const Controls& ctl,
               std::chrono::steady_clock::time_point now);
    // While a travel cast is out: finish it toward `aim`.
    void finish_travel(GridPoint pos, GridPoint aim, const MoveSkills& move,
                       MoveOptions opts, const SkillsSnapshot& skills,
                       const Controls& ctl,
                       std::chrono::steady_clock::time_point now);
    // Where the travel cast that is out started moving, or was cast from
    // until its action shows up.
    [[nodiscard]] GridPoint takeoff() const {
        return travel_seen_ ? travel_seen_pos_ : travel_from_;
    }
    [[nodiscard]] static bool ready(const SkillSnapshot* skill,
                                    std::chrono::steady_clock::time_point next,
                                    std::chrono::steady_clock::time_point now);

    const char* note_ = "";
    std::chrono::steady_clock::time_point next_click_{};
    std::chrono::steady_clock::time_point next_travel_{};
    std::chrono::steady_clock::time_point next_blink_{};
    // Casts are dropped until then (a travel skill's recovery, a blink landing).
    std::chrono::steady_clock::time_point cast_free_{};

    // The travel cast that is out: when and where from it went out, where it
    // was aimed, whether its action has shown up (when, and where: its
    // takeoff) or its end has been reached, and where and when the player
    // last moved.
    bool travel_ = false;
    bool travel_live_ = false;
    bool travel_seen_ = false;
    bool travel_flying_ = false;  // moved since its action showed up
    bool travel_ending_ = false;
    std::chrono::steady_clock::time_point travel_at_{};
    std::chrono::steady_clock::time_point travel_seen_at_{};
    GridPoint travel_seen_pos_{};
    GridPoint travel_from_{};
    GridPoint travel_to_{};
    GridPoint travel_pos_{};
    std::chrono::steady_clock::time_point travel_moved_{};

    // Learned constants of the game (movement.hpp). The travel reach is per
    // skill id: the furthest one went before stopping on its own.
    Learned walk_base_{kWalkBase};
    Learned travel_use_{kTravelUse};
    Learned blink_base_{kBlinkBase};
    std::int16_t travel_skill_ = 0;
    float travel_reach_ = 0.0f;
    // A blink went out while the travel skill was, cutting its use short.
    bool travel_blinked_ = false;
    // The game's lockout after a movement skill, as last read.
    float move_lockout_ = kTravelRecovery;
    // Walking: where and when the current sample started, 0 when not walking.
    GridPoint walk_from_{};
    std::chrono::steady_clock::time_point walk_at_{};
    bool clicked_ = false;
    // A blink that went out: from where, and when.
    GridPoint blink_from_{};
    std::chrono::steady_clock::time_point blink_at_{};
    float blink_far_ = 0.0f;
};

}  // namespace poe::sim
