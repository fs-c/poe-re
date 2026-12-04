#pragma once

#include "sim/decide.hpp"
#include "sim/movement.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

// The learning mode: the movement skills tried in a fixed plan, so that what
// auto-play would otherwise only meet by chance (aims short of and past what
// a skill reaches, a travel cast at set times after a travel use ended or a
// blink was cast) is measured. Each trial is one cast the Mover makes and records, a chain two
// (MoveRecord, logged as "travel" and "blink" with "trial": true).

namespace poe::sim {

// What the Trainer goes by of the Mover and the skills, one tick.
struct TrainerMover {
    bool measuring = false;  // a use is out or being measured
    int trials_started = 0;
    int trials_done = 0;
    bool has_travel = false;
    bool has_blink = false;
    bool blink_ready = false;
};

// Proposes one task (TaskKind::Learn) while it has trials left and no monster
// is in the way: the next trial whose line from here is open far enough,
// carried out with the Move input after it toward the far end of that line
// (from where it is cast; put back when the line is no longer open from
// where the player has got to); else a walk to the spot nearby from which
// the most are, not one already gone to in vain.
class Trainer {
   public:
    // In every kAngles direction (the first run found no difference between
    // them): the travel skill at every distance of kTravelDists; a chain of
    // two aimed kChainDist (past its reach), the second every one of
    // kChainAfter after the first ended; the blink at every one of
    // kBlinkDists; and the blink aimed kBlinkChainDist, then the travel skill
    // aimed kChainDist every one of kBlinkChainAfter after the blink.
    static constexpr int kAngles = 4;
    static constexpr float kTravelDists[] = {30.0f, 45.0f, 60.0f, 90.0f};
    static constexpr float kChainDist = 75.0f;
    static constexpr float kChainAfter[] = {0.0f, 0.2f, 0.4f, 0.5f, 0.6f, 0.8f};
    static constexpr float kBlinkDists[] = {30.0f, 60.0f};
    static constexpr float kBlinkChainDist = 60.0f;
    static constexpr float kBlinkChainAfter[] = {0.3f, 0.6f, 1.0f, 1.5f};

    // A new plan (in a fixed shuffled order), or none.
    void start();
    void stop() { *this = Trainer{}; }
    [[nodiscard]] bool on() const { return on_; }
    // The plan is over: every trial done, or the rest impossible here.
    [[nodiscard]] bool done() const { return on_ && done_; }

    void propose(const World& w, const TrainerMover& m, std::vector<Task>& tasks);
    // Its task, carried out.
    [[nodiscard]] Intent run(const World& w) const;

    [[nodiscard]] int total() const { return total_; }
    [[nodiscard]] int left() const {
        return static_cast<int>(pending_.size()) + (current_ ? 1 : 0);
    }
    [[nodiscard]] const std::string& note() const { return note_; }

   private:
    // How far along the line toward `t` from `from` must be open.
    [[nodiscard]] float needs(const MoveTrial& t, const World& w) const;
    [[nodiscard]] bool can_do(const MoveTrial& t, const World& w, GridPoint from) const;
    // The spot within reach from which the most of what is left can be
    // done; none when nowhere.
    [[nodiscard]] std::optional<GridPoint> find_spot(const World& w) const;
    void finish(const char* why);

    bool on_ = false;
    bool done_ = false;
    int total_ = 0;
    std::vector<MoveTrial> pending_;
    // The trial on, cast once the Mover's count passes started_from_; the end
    // of its line, walked toward after it.
    std::optional<MoveTrial> current_;
    int started_from_ = 0;
    bool started_ = false;
    std::chrono::steady_clock::time_point picked_at_{};
    GridPoint far_{};
    std::optional<GridPoint> spot_;
    // Spots gone to from which nothing could be done.
    std::vector<GridPoint> tried_;
    std::string note_;
};

}  // namespace poe::sim
