#pragma once

#include "model/activity.hpp"
#include "model/controls.hpp"
#include "base/event_log.hpp"
#include "base/json_line.hpp"
#include "model/life.hpp"
#include "model/skills.hpp"
#include "sim/auto_play.hpp"
#include "sim/config.hpp"
#include "sim/pilot.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// Frames: auto-play's ticks as they were, in the event log. A frame is what
// AutoPlay::tick was given (the config, the commands, the area as read, the
// skills, life, the time) and every call the tick handed the game (Controls:
// auto-play's, the flask and skill automation's, the UI's), so that what the
// game did about a call can be measured afterwards (sim/belief_check.hpp),
// on the game's frames and on the toy world's alike.
//
// What a stream of frames does not hold, so that it plays again the same only
// from a fresh start (n 0 after an area change, Planning::NextTick): what
// auto-play brought into it (movement records seeded from the log, state put
// back on a reload: the "travel", "blink" and "resume" events), what it saw
// while it was off (coverage, Combat's observations), and when a tour planned
// on the worker thread was taken.
//
// A "frame" event, "v" kFrameVersion. Only what changed since the frame
// before is written; a key frame ("key": true) has everything. A tick on
// which nothing changed and nothing was handed over is not written: the next
// frame counts it in "idle". Frames are written while auto-play is on; the
// first after it was off, the first of an area and one every kKeyEvery are key
// frames.
//   n        the tick's number in its stream (0: a new stream, auto-play as
//            new: another area, an overlay just loaded)
//   us       the tick's time (the Sim's clock), microseconds from the stream's
//            first tick
//   idle     the ticks since the last frame that were not written: for each,
//            the microseconds from it to the next tick
//   cfg      the AutoPlayConfig
//   cmd      the commands of the tick: {toggle, learning, go}
//   hold     why the Pilot was held: "", "manual", "paused"
//   on, mode auto-play on after the tick, and the Pilot's mode
//   activity {valid, inc, pid, near}: ActivitySnapshot's valid, incomplete,
//            player_id, near_range
//   pos      the player's cell
//   act      [the action's SkillId, using_skill, an action is live]
//   anim     [anim_elapsed, anim_duration]
//   life, mana, es
//            each [current, max, reserved_flat, reserved_scale]; `life` empty
//            when it was not read. `esm`: es_counts_against_mana
//   sk       the skills were read; `skills` those that changed, each {i (its
//            place on the bar), id, key, name, label, flags (granted 1,
//            suppressed 2, on cooldown 4, castable 8, travel 16, blink 32),
//            cd, stats}; `nsk` how many there are. `pstats` the player's stats
//   mon      the monsters that changed, 7 numbers each: id, x, y, life,
//            life_max, rarity, asleep. `mon_gone` the ids no longer listed
//   items    ground items new or changed {id, at, name, rarity, path};
//            `items_gone`
//   pois     POIs new or changed {id, at, kind, icon, state (MapPoi::state)};
//            `pois_gone`
//   doors    doors new or changed {id, at, rect, closed, passage (hex, when
//            new)}; `doors_gone`
//   walk     the walk grid, when it is another: {file, w, h, row, min}; its
//            packed nibbles are the side file (as the Observer's "walk")
//   calls    what was handed to the game, auto-play's and the automation's
//            alike, 4 numbers each: what (0 cast, 1 move, 2 interact, 3
//            flask), its argument (the SkillId, the Move key, the entity id,
//            the slot), x, y (-1, -1: a cast without an aim, a flask)
// Not in a frame, because auto-play does not read it: a skill's buff and
// cooldown times, monsters' debuffs, ActivitySnapshot::awake. Monsters, items
// and POIs read back are in the order they were first written. An item's
// name and path and a POI's icon are written when it is first listed (they
// are its entity's, and do not change).

namespace poe::sim {

inline constexpr int kFrameVersion = 1;

// One call made on Controls.
struct ControlCall {
    enum class What : std::uint8_t { Cast = 0, Move = 1, Interact = 2, Flask = 3 };
    static constexpr std::uint8_t kWhats = 4;
    What what = What::Move;
    // Cast: the skill's SkillId. Move: the Move key. Interact: the entity id.
    // Flask: the slot.
    std::int32_t arg = 0;
    // Where it was aimed: kNoAim for a cast without an aim, and a flask.
    GridPoint at{};

    friend bool operator==(const ControlCall&, const ControlCall&) = default;
};
inline constexpr GridPoint kNoAim{-1, -1};

// Controls that keep every call, and pass it on (when there is something to
// pass it on to).
class RecordingControls final : public Controls {
   public:
    explicit RecordingControls(Controls* to = nullptr) : to_(to) {}

    void use_skill(const SkillUse& use) override {
        calls.push_back({ControlCall::What::Cast, use.id, use.aim.value_or(kNoAim)});
        if (to_ != nullptr) {
            to_->use_skill(use);
        }
    }
    void use_flask(int slot) override {
        calls.push_back({ControlCall::What::Flask, slot, kNoAim});
        if (to_ != nullptr) {
            to_->use_flask(slot);
        }
    }
    void move(std::uint16_t move_key, GridPoint at) override {
        calls.push_back({ControlCall::What::Move, move_key, at});
        if (to_ != nullptr) {
            to_->move(move_key, at);
        }
    }
    void interact(std::int32_t entity_id, GridPoint at) override {
        calls.push_back({ControlCall::What::Interact, entity_id, at});
        if (to_ != nullptr) {
            to_->interact(entity_id, at);
        }
    }

    std::vector<ControlCall> calls;

   private:
    Controls* to_;
};

// One tick, for the writer.
struct FrameTick {
    const AutoPlayConfig& cfg;
    const AutoPlayCommands& commands;
    PilotHold hold = PilotHold::None;
    const ActivitySnapshot& activity;
    const SkillsSnapshot* skills = nullptr;
    const LifeSnapshot* life = nullptr;
    std::chrono::steady_clock::time_point now;
    const std::vector<ControlCall>& calls;
    // After the tick.
    bool on = false;
    PilotMode mode = PilotMode::Off;
};

// The name of a walk grid's side file: by its content.
[[nodiscard]] std::string walk_file_name(const WalkMap& walk);

class FrameWriter {
   public:
    static constexpr auto kKeyEvery = std::chrono::seconds(60);
    // Idle ticks counted before a frame is written for them alone.
    static constexpr std::size_t kMaxIdle = 64;

    // Another stream: the next frame is number 0.
    void reset() { *this = FrameWriter{}; }
    // Ticks are not being written for a while (auto-play is off): the next
    // frame is a key frame.
    void pause() { key_due_ = true; }

    struct Written {
        // Fields were added to the event: write it.
        bool frame = false;
        // The walk grid's side file to write with it (EventLog::write_file),
        // empty for none.
        std::string walk_file;
    };
    // Adds the tick's fields to `e`, an event of kind "frame".
    Written write(Event& e, const FrameTick& tick);

    // What the last frame said of an entity (a print of it), and the pass
    // that last listed it.
    struct Seen {
        std::uint64_t print = 0;
        std::uint64_t pass = 0;
    };

   private:
    struct MonsterRow {
        GridPoint at{};
        std::int32_t life = 0;
        std::int32_t life_max = 0;
        std::uint8_t rarity = 0;
        bool asleep = false;
        std::uint64_t pass = 0;
    };

    bool started_ = false;
    bool key_due_ = true;
    std::int64_t n_ = 0;
    std::uint64_t pass_ = 0;
    std::chrono::steady_clock::time_point epoch_{};
    std::chrono::steady_clock::time_point key_at_{};
    std::vector<std::int64_t> idle_;

    // A print of what the last frame said of each field (0: nothing yet).
    std::uint64_t cfg_ = 0;
    std::uint64_t hold_ = 0;
    std::uint64_t state_ = 0;  // on, mode
    std::uint64_t area_ = 0;   // activity
    std::uint64_t pos_ = 0;
    std::uint64_t act_ = 0;
    std::uint64_t anim_ = 0;
    std::uint64_t life_ = 0;
    std::uint64_t mana_ = 0;
    std::uint64_t es_ = 0;
    std::uint64_t esm_ = 0;
    std::uint64_t sk_ = 0;
    std::uint64_t pstats_ = 0;
    bool had_skills_ = false;
    bool had_life_ = false;
    std::vector<std::uint64_t> skills_;
    std::unordered_map<std::int32_t, MonsterRow> monsters_;
    std::unordered_map<std::int32_t, Seen> items_;
    std::unordered_map<std::int32_t, Seen> pois_;
    std::unordered_map<std::int32_t, Seen> doors_;
    std::shared_ptr<const WalkMap> walk_;
    std::string walk_file_;
};

// A frame read back: the tick as AutoPlay::tick was given it.
struct Frame {
    // The event's own header: seconds since the session began.
    double t = 0.0;
    std::int64_t n = 0;
    std::int64_t us = 0;
    bool key = false;
    // The ticks before it that were not written (their `us`).
    std::vector<std::int64_t> idle;
    AutoPlayConfig cfg;
    AutoPlayCommands commands;
    PilotHold hold = PilotHold::None;
    ActivitySnapshot activity;
    // Unset when they were not read.
    std::optional<SkillsSnapshot> skills;
    std::optional<LifeSnapshot> life;
    std::vector<ControlCall> calls;
    bool on = false;
    PilotMode mode = PilotMode::Off;

    // `us` as a time for AutoPlay (never zero: that means "never").
    [[nodiscard]] static std::chrono::steady_clock::time_point time_of(std::int64_t us) {
        return std::chrono::steady_clock::time_point{} + std::chrono::hours(1) +
               std::chrono::microseconds(us);
    }
    [[nodiscard]] std::chrono::steady_clock::time_point now() const { return time_of(us); }
    [[nodiscard]] double seconds() const { return static_cast<double>(us) / 1e6; }
};

// Reads a stream of frames back, one line at a time.
class FrameReader {
   public:
    // The packed nibbles of a walk grid's side file; empty when it is not to
    // be had (the frame's walk grid is then null).
    using WalkLoader = std::function<std::vector<std::uint8_t>(const std::string& file)>;

    explicit FrameReader(WalkLoader walks = {}) : walks_(std::move(walks)) {}

    enum class Read : std::uint8_t {
        Frame,    // frame() is the tick of this line
        Skipped,  // a frame with no key frame before it to go by
        Bad,      // not a frame of kFrameVersion, or one that cannot be read:
                  // error() says why; frames are skipped until the next key
    };
    Read read(const JsonLine& line);

    [[nodiscard]] const Frame& frame() const { return frame_; }
    [[nodiscard]] const std::string& error() const { return error_; }

   private:
    Read bad(std::string why);

    WalkLoader walks_;
    Frame frame_;
    bool synced_ = false;
    std::string error_;
    std::unordered_map<std::string, std::shared_ptr<const WalkMap>> walk_cache_;
};

}  // namespace poe::sim
