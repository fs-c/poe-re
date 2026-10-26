#pragma once

#include "game/actions.hpp"
#include "game/skills.hpp"
#include "sim/explore_plan.hpp"
#include "sim/movement.hpp"

#include <chrono>
#include <cstdint>
#include <string_view>

namespace poe::sim {

// Location cells. A click or a movement skill is aimed at most this far ahead:
// casts aimed ~130 out are dropped by the game.
inline constexpr int kAimCap = 80;

// The bound movement skills auto-play was given. Either may be null.
struct MoveSkills {
    const SkillSnapshot* travel = nullptr;
    const SkillSnapshot* blink = nullptr;
};

MoveSkills movement_skills(const SkillsSnapshot& skills, std::string_view travel_id,
                           std::string_view blink_id);

// What a move toward a point may use. Travel skills stop at monsters in the
// way, so a fight turns them off near a pack.
struct MoveOptions {
    bool travel = true;
    bool blink = true;
};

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
// Speeds and reaches are measured as it goes and handed to the planner by
// model().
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
    // was aimed, whether its action has shown up or its end has been reached,
    // and where and when the player last moved.
    bool travel_ = false;
    bool travel_live_ = false;
    bool travel_seen_ = false;
    bool travel_ending_ = false;
    std::chrono::steady_clock::time_point travel_at_{};
    std::chrono::steady_clock::time_point travel_seen_at_{};
    GridPoint travel_seen_pos_{};
    GridPoint travel_from_{};
    GridPoint travel_to_{};
    GridPoint travel_pos_{};
    std::chrono::steady_clock::time_point travel_moved_{};

    // Measured. Speeds in cells per second, reaches in cells. The travel
    // reach is per skill id: the furthest one went before stopping on its own.
    float walk_speed_ = kWalkSpeed;
    float travel_speed_ = kTravelSpeed;
    std::int16_t travel_skill_ = 0;
    float travel_reach_ = 0.0f;
    float blink_reach_ = kBlinkReach;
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
