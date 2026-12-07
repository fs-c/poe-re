#pragma once

#include "model/controls.hpp"
#include "model/skills.hpp"
#include "sim/move_knowledge.hpp"
#include "sim/movement.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace poe::sim {

// The bound movement skills by their ids (AutoPlayConfig).
MoveSkills movement_skills(const SkillsSnapshot& skills, std::string_view travel_id,
                           std::string_view blink_id);

// Measuring: walking is sampled over this long (MoveKnowledge::walked).
inline constexpr auto kWalkSample = std::chrono::milliseconds(300);

// Gets the character to a point: clicks Move, or casts a movement skill
// along the way when it is allowed, ready, and the MoveModel says the stretch
// is long enough for it. Every goal moves through here, the route and a
// fight alike.
//
// A travel skill it cast is followed to its end with the Move input held, so
// that it ends as soon as the game lets it and the character walks on (the
// learning mode measured that faster than letting it land). When it is
// about to end (near where it lands, or stopped) a ready blink goes out. The
// next one goes out as the recovery ends.
//
// What it knows of how the character moves (MoveKnowledge) it learns from
// the record of each use it makes, and keeps through reset(); model() hands
// it to the planner.
class Mover {
   public:
    // Forgets the area's state, not what it knows.
    void reset();

    // The model to plan with: the bound skills, priced with what is known.
    [[nodiscard]] MoveModel model(const MoveSkills& skills) const {
        return known_.model(skills);
    }
    // Records of uses from before (the event log), learned from.
    void seed(const std::vector<MoveRecord>& records);

    // Every tick, before go(): tracks a travel cast and measures movement.
    void observe(GridPoint pos, const SkillsSnapshot& skills,
                 const MoveSkills& move, std::chrono::steady_clock::time_point now);

    // A travel skill it cast is out, or may still come out.
    [[nodiscard]] bool travelling() const { return travel_; }
    // Where that travel skill ends: where it was aimed, or as far as it has
    // gone before that way.
    [[nodiscard]] GridPoint lands_at() const;

    // A skill (or an Interact click) cast now is not dropped: no travel skill is
    // out, or in its recovery, and no blink is landing.
    [[nodiscard]] bool can_cast(std::chrono::steady_clock::time_point now) const {
        return !travel_ && now >= cast_free_;
    }

    // Toward `aim`, which is on a straight open line from `pos`. With a
    // `trial`, while nothing is being measured: its skill is cast as it says
    // once ready (standing meanwhile), whatever `opts` allow.
    void go(GridPoint pos, GridPoint aim, const MoveSkills& move,
            MoveOptions opts, const SkillsSnapshot& skills, Controls& ctl,
            std::chrono::steady_clock::time_point now,
            const MoveTrial* trial = nullptr);

    // Another skill went out and replaced the held move: click again now.
    void interrupted(std::chrono::steady_clock::time_point now);

    // What the last go() did, for the HUD and the log.
    [[nodiscard]] const char* note() const { return note_; }

    // A use of a movement skill is out or being measured, or a trial's
    // second cast is due.
    [[nodiscard]] bool measuring() const {
        return travel_ || rec_open_ || chain_.has_value() ||
               blink_at_ != std::chrono::steady_clock::time_point{};
    }
    // Trials cast, and trials whose record is done.
    [[nodiscard]] int trials_started() const { return trials_started_; }
    [[nodiscard]] int trials_done() const { return trials_done_; }
    // The records done since the last call.
    [[nodiscard]] std::vector<MoveRecord> take_records() { return std::move(records_); }
    // How the estimates stand, for the HUD.
    [[nodiscard]] std::string estimates_note() const { return known_.note(travel_skill_); }

   private:
    void blink(GridPoint pos, GridPoint aim, const MoveSkills& move,
               Controls& ctl, std::chrono::steady_clock::time_point now,
               bool trial = false);
    void cast_travel(GridPoint pos, GridPoint aim, const MoveSkills& move,
                     Controls& ctl, std::chrono::steady_clock::time_point now,
                     bool trial, float chain_s = -1.0f);
    // A use of the travel skill ended: when the next cast may go.
    void travel_ended(const SkillSnapshot& skill, std::chrono::steady_clock::time_point now);
    // Ends the record of the travel cast, and learns from it.
    void close_record(GridPoint pos, std::chrono::steady_clock::time_point now);
    void click(GridPoint at, std::uint16_t move_key, Controls& ctl,
               std::chrono::steady_clock::time_point now);
    // While a travel cast is out: finish it toward `aim`.
    void finish_travel(GridPoint pos, GridPoint aim, const MoveSkills& move,
                       MoveOptions opts, const SkillsSnapshot& skills,
                       Controls& ctl,
                       std::chrono::steady_clock::time_point now);
    // The chain trial is given up, for `why` (a "move" event).
    void drop_chain(const char* why);
    // A chain trial's second cast, when due.
    void chain_cast(GridPoint pos, GridPoint aim, const MoveSkills& move,
                    const SkillsSnapshot& skills, Controls& ctl,
                    std::chrono::steady_clock::time_point now);
    [[nodiscard]] static bool ready(const SkillSnapshot* skill,
                                    std::chrono::steady_clock::time_point next,
                                    std::chrono::steady_clock::time_point now);

    MoveKnowledge known_;
    // The travel skill last cast (whose estimates the HUD shows).
    std::int16_t travel_skill_ = 0;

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
    bool travel_stalled_ = false;  // stood still once it moved
    std::chrono::steady_clock::time_point travel_at_{};
    std::chrono::steady_clock::time_point travel_seen_at_{};
    GridPoint travel_seen_pos_{};
    GridPoint travel_from_{};
    GridPoint travel_to_{};
    GridPoint travel_pos_{};
    std::chrono::steady_clock::time_point travel_moved_{};
    // When the last travel use ended (zero once something else went out, so
    // that a cast is timed by its recovery), and when it ended or the last
    // blink was cast whatever went since.
    std::chrono::steady_clock::time_point landed_at_{};
    std::chrono::steady_clock::time_point travel_end_at_{};
    std::chrono::steady_clock::time_point blink_cast_at_{};
    // A blink went out while the travel skill was, cutting its use short.
    bool travel_blinked_ = false;

    // A chain trial's second cast: this long after the first ended (`from`,
    // zero until then), `dist` out at `angle_deg`.
    struct Chain {
        float after_s = 0.0f;
        int angle_deg = 0;
        float dist = 0.0f;
        std::chrono::steady_clock::time_point from{};
    };
    std::optional<Chain> chain_;
    // The record of the last travel cast, open while it is measured: when
    // it was cast, until when it is measured once it has ended (zero before),
    // and standing still: since when the player has not moved.
    MoveRecord rec_;
    bool rec_open_ = false;
    std::chrono::steady_clock::time_point rec_at_{};
    std::chrono::steady_clock::time_point rec_until_{};
    GridPoint rec_pos_{};
    std::chrono::steady_clock::time_point still_since_{};
    MoveRecord blink_rec_;
    std::chrono::steady_clock::time_point blink_rec_at_{};
    std::vector<MoveRecord> records_;
    int trials_started_ = 0;
    int trials_done_ = 0;
    // Walking: where and when the current sample started, 0 when not walking.
    GridPoint walk_from_{};
    std::chrono::steady_clock::time_point walk_at_{};
    bool clicked_ = false;
    // A blink that went out: when; the player's last cell, and its jump
    // (from, to) once seen.
    std::chrono::steady_clock::time_point blink_at_{};
    GridPoint blink_last_{};
    bool blink_jumped_ = false;
    GridPoint blink_jump_from_{};
    GridPoint blink_jump_to_{};
};

}  // namespace poe::sim
