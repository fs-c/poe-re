#pragma once

#include "base/event_log.hpp"
#include "model/activity.hpp"
#include "model/skills.hpp"
#include "sim/config.hpp"
#include "sim/explore_plan.hpp"
#include "sim/movement.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// How auto-play decides what to do. Every part (combat, loot, chests, the
// route) proposes Tasks; the Arbiter picks one; the part that proposed it
// carries it out as an Intent, which the Pilot hands to the game.
//
// Tasks are priced in one currency: worth in points, where a second of
// exploring is worth 1, against the time they take from here (cost_s). What
// they put at stake (risk) comes off the worth. Safety outranks scoring.

namespace poe::sim {

enum class TaskKind : std::uint8_t {
    Leave,     // away from the monsters (safety)
    Kill,      // a monster: stay by it until dead, or one attack on the way
    Loot,      // an item on the ground
    Activate,  // a chest, strongbox, shrine, ... to click
    Guard,     // stay by a clicked POI while its monsters come
    Explore,   // on along the route
    Learn,     // a trial of the learning mode (Trainer)
    // Not a task: a closed door opened on the way (DoorOpener), keyed for
    // its memo only.
    Door,
};
[[nodiscard]] const char* task_kind_name(TaskKind kind);
// By its name; empty for none.
[[nodiscard]] std::optional<TaskKind> task_kind_named(std::string_view name);

// Which task this is from tick to tick: its kind and entity (0 for none).
// Entity ids repeat across areas, so things that do not move (items, chests)
// carry their place too; monsters do not.
struct TaskKey {
    TaskKind kind = TaskKind::Explore;
    std::int32_t id = 0;
    GridPoint place{};

    friend bool operator==(const TaskKey&, const TaskKey&) = default;
};

struct TaskKeyHash {
    std::size_t operator()(const TaskKey& k) const;
};

// A higher tier wins outright; within a tier tasks are scored.
enum class Tier : std::uint8_t {
    Normal = 0,
    Safety = 1,
};

// What the action in flight allows.
enum class Lock : std::uint8_t {
    Free,    // nothing on: any winner takes over
    Costly,  // cutting it throws work away (an Interact walk): a wider margin
    Atomic,  // it cannot be cut (a swing, a travel skill out): the decision is
             // made; a swing lets moves through (the game holds them until
             // its hit lands), a travel skill is finished toward the winner
};
[[nodiscard]] const char* lock_name(Lock lock);

struct Task {
    TaskKey key;
    Tier tier = Tier::Normal;
    GridPoint at{};     // where it happens
    std::string label;  // "rare #812", "Chaos Orb"
    float worth = 0.0f;
    float cost_s = 0.0f;  // time left to get it done
    float risk = 0.0f;    // points at stake doing it
    // Listed only to show why it is not wanted now: never chosen.
    const char* why_not = nullptr;
    // Set by the Arbiter: (worth - risk) / cost_s.
    float rate = 0.0f;
};

// What the Pilot did this tick, for the HUD.
enum class PilotMode : std::uint8_t {
    Off,      // auto-play is not running
    Paused,   // the game is paused
    Manual,   // the player is in control
    Waiting,// it cannot act yet (see the note)
    Leave,
    Attack,
    Stay,
    Space,  // stay, keeping further out while taking damage
    Door,   // opening a closed door on the way
    Loot,
    Activate,  // clicking a chest or strongbox open, or staying by one
    Route,
    Learn,  // the learning mode's trials
};
[[nodiscard]] const char* pilot_mode_name(PilotMode mode);
// By its name; Off for none.
[[nodiscard]] PilotMode pilot_mode_named(std::string_view name);

// What carrying out a task does this tick.
struct Intent {
    enum class Do : std::uint8_t {
        Wait,      // nothing (the game is walking, a click settles)
        Move,      // toward `at`, on a straight open line
        Cast,      // `skill` at `at`
        Interact,  // click `entity` at `at`: the game walks there
        Route,     // whatever following the route does
    };
    Do what = Do::Wait;
    PilotMode mode = PilotMode::Waiting;
    GridPoint at{};
    MoveOptions move{};
    const SkillSnapshot* skill = nullptr;
    std::int32_t entity = 0;
    // A Move that casts a movement skill as this says (Mover::go).
    const MoveTrial* trial = nullptr;
    std::string note;
};

[[nodiscard]] const char* intent_name(Intent::Do what);

// Every task, scored, and which won and why.
struct DecisionTrace {
    std::vector<Task> tasks;
    int chosen = -1;
    const char* why = "";
    Lock lock = Lock::Free;
};

// Picks one task. The safety tier wins outright. Within a tier the highest
// rate wins, but the task on keeps going for kCommit after it started, and
// after that until another's rate beats its own by kSwitchMargin (kCutMargin
// while cutting it would throw work away). Its rate is priced on what is left
// of it, so a task nearly done is hard to beat. A task worth nothing (or less)
// after its risk is never chosen.
class Arbiter {
   public:
    void reset() { *this = Arbiter{}; }

    // Scores `tasks` (their rate) and picks one.
    DecisionTrace choose(std::vector<Task> tasks, Lock lock,
                         std::chrono::steady_clock::time_point now);

    [[nodiscard]] const std::optional<TaskKey>& current() const { return current_; }

   private:
    std::optional<TaskKey> current_;
    std::chrono::steady_clock::time_point since_{};
};

// Why an entity is left alone for good (Memo::gave_up): one of these, so that
// a reason read back from the event log is the same pointer.
inline constexpr char kGaveUpCutShort[] = "walks there cut short";
inline constexpr char kGaveUpClicks[] = "clicks did not take";
inline constexpr char kGaveUpStayed[] = "stayed by";
inline constexpr char kGaveUpBudget[] = "taking longer than it is worth";
inline constexpr char kGaveUpStalled[] = "moving there got nowhere";
// Kinds as a whole: pickups that did not take in a row (a full inventory
// drops what it picks up again), POIs of one kind given up in a row.
inline constexpr char kGaveUpPickups[] = "pickups did not take";
inline constexpr char kGaveUpKind[] = "clicks on its kind do not take";
// The reason of that text; null for a text of no reason this build knows.
[[nodiscard]] const char* gave_up_named(std::string_view text);

// What has happened with an entity, for every part alike: how many times
// acting on it did not take or was cut short, whether it took and is running
// its course, why it is left alone for good, and when it was first acted on.
struct Memo {
    int failures = 0;
    int cut_short = 0;
    bool engaged = false;
    const char* gave_up = nullptr;
    std::chrono::steady_clock::time_point first{};  // zero when never
    // Times moving toward it got the player nowhere, and until when it is
    // left alone for the last one.
    int stalls = 0;
    std::chrono::steady_clock::time_point stalled_until{};

    // Seconds since it was first acted on, 0 when never.
    [[nodiscard]] float invested_s(std::chrono::steady_clock::time_point now) const;
};

// What came of one try at an entity, a click and the game's walk to it: it
// took, it did not (with the player there), or the walk was cut short (which
// says nothing of the click).
enum class Try : std::uint8_t { Took, Failed, CutShort };
// Counts a try on its memo: one that took clears the counts; failures and
// walks cut short count up, and at `max_failures` or `max_cut_short` it is
// given up for good (kGaveUpClicks, kGaveUpCutShort). True when this try gave
// it up.
bool count_try(Memo& m, Try t, int max_failures, int max_cut_short);

// An "interact" event, of a click at something and what came of it (Looter,
// DoorOpener, Activator): `what` (try, took, missed, cut_short, gave_up,
// gave_up_kind, stay, leave) with `on` ("item", "door" or a POI's poi_name)
// #`id` at `at`; the caller adds the rest, and writes it.
[[nodiscard]] Event interact_event(const char* what, const char* on, int id, GridPoint at);

// A part's kind as a whole has a memo too, under id 0 (no entity has it):
// looting, `kind_key(TaskKind::Loot)`, and each POI kind,
// `kind_key(TaskKind::Activate, kind)`.
[[nodiscard]] inline TaskKey kind_key(TaskKind kind, int sub = 0) {
    return {kind, 0, {sub, 0}};
}

class EntityMemory {
   public:
    using Map = std::unordered_map<TaskKey, Memo, TaskKeyHash>;

    void reset() { memos_.clear(); }
    Memo& operator[](const TaskKey& key) { return memos_[key]; }
    [[nodiscard]] const Memo* find(const TaskKey& key) const;
    [[nodiscard]] const Map& all() const { return memos_; }
    // Time not played (paused, manual) is not time invested.
    void shift(std::chrono::steady_clock::duration gap);

   private:
    Map memos_;
};

// What every part decides from, one tick.
struct World {
    const AutoPlayConfig& cfg;
    const ActivitySnapshot& activity;
    const NavGrid& nav;
    std::chrono::steady_clock::time_point now;
    // Where decisions are made from: the player, or where the travel skill
    // that is out lands.
    GridPoint pos{};
    // Walking from `pos`, and from the route a little way on (empty without
    // a route): what a detour costs.
    const DistanceField& around;
    const DistanceField& ahead;
    MoveModel model;
    // Incoming damage, fraction of health per second; Combat's careful stance.
    float danger = 0.0f;
    bool careful = false;
    // A cast (an attack, an Interact click) now is not dropped.
    bool can_cast = false;
    // The Interact action is live: the game walks the player to something.
    bool interacting = false;
    const SkillSnapshot* attack = nullptr;
    // Unit direction of the route ahead; 0,0 without one.
    float route_dx = 0.0f;
    float route_dy = 0.0f;
    // The POI stayed by, every monster near it fought.
    std::optional<GridPoint> guard{};
    // A monster the rules want killed is in reach.
    bool fighting = false;

    // Location cells of walking the route does not do: to within `within` of
    // `p` and back onto the route. Nothing when there is no way there.
    [[nodiscard]] std::optional<float> detour(GridPoint p, float within = 0.0f) const;
    [[nodiscard]] float time_s(float cells) const { return model.time(cells); }
    // Where to walk now to get to `goal`: on a straight open line from `pos`,
    // itself or model.aim_cap of the way (a click further out is dropped);
    // else the furthest point of the way there (around) on one within the
    // aim cap, not one a step away short of the goal; standing where no line
    // gets anywhere (against a wall), the furthest point of the way within
    // it. Nothing when there is no way.
    [[nodiscard]] std::optional<GridPoint> step_to(GridPoint goal) const;
};

// Moves that get the player nowhere. Ticked with the task carried out each
// tick: one whose Move intents keep the player within kStallMove cells for
// kStall has stalled (the Pilot leaves it alone a while).
class StallWatch {
   public:
    // True on the tick `key` is found stalled. `moving`: its intent was a Move.
    bool tick(const TaskKey& key, bool moving, GridPoint pos,
              std::chrono::steady_clock::time_point now);

   private:
    std::optional<TaskKey> key_;
    GridPoint from_{};
    std::chrono::steady_clock::time_point since_{};
};

}  // namespace poe::sim
