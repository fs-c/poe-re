#pragma once

#include "base/event_log.hpp"
#include "base/json_line.hpp"
#include "sim/movement.hpp"
#include "sim/snapshot.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace poe::sim {

// Input that reached the game window: the player's own (auto-play's moves and
// clicks go through the game, not the window).
struct InputEvent {
    enum class Kind : std::uint8_t { Key, KeyUp, Down, Up, Move, Wheel };
    Kind kind = Kind::Key;
    // A virtual key, a mouse button (1 left, 2 right, 3 middle, 4+ side), or
    // the wheel's notches.
    int code = 0;
    // Client pixels; mouse only.
    int x = 0;
    int y = 0;
    // The overlay took it.
    bool ui = false;
};

// An "input" event. Window thread.
void log_input(EventSink& log, const InputEvent& e);

// What a use of a movement skill did (Mover): a "travel" or "blink" event,
// "v" kMoveVersion, with every MoveRecord field (positions in location cells,
// times in seconds); `trial` for the learning mode's, `skill` its SkillId;
// `since_travel`, `since_blink`, `chain_s` and a travel cast's `after_land`
// only when there is one. Read back (read_move) to seed MoveKnowledge.
inline constexpr int kMoveVersion = 1;
inline constexpr std::array<std::string_view, 2> kMoveKinds = {"travel", "blink"};
void log_move(EventSink& log, const MoveRecord& r);
// A "travel" or "blink" line of kMoveVersion as its record; none for any
// other line.
[[nodiscard]] std::optional<MoveRecord> read_move(std::string_view line);

// An "item" event (Observer) read back: its id, and the item unless it is
// gone. A "poi" event: the POI as it was then. None for another line.
struct ItemEvent {
    std::int32_t id = 0;
    std::optional<GroundItem> item;
};
[[nodiscard]] std::optional<ItemEvent> read_item(const JsonLine& line);
[[nodiscard]] std::optional<MapPoi> read_poi(const JsonLine& line);

// What auto-play decided (Pilot): a "decision" event, "v" kDecisionVersion.
//   chosen   the task it went with ({kind, id, label, worth, cost, risk,
//            rate}; `safety` for the safety tier), absent when there was
//            nothing to do
//   why      why that one (Arbiter), `lock` what the action in flight allowed
//   mode, note, did, at
//            what carrying it out came to this tick: the Pilot's mode and
//            note, what it handed the game (wait, move, cast, interact) and
//            where
//   careful, danger, health, threat, crowd, enclosed
//            Combat's stance and what it goes by (PilotSnapshot)
//   offered, vetoed
//            how many tasks could have been chosen, and how many were listed
//            only with why not
//   tasks    the best kDecisionTasks of those on offer by rate, the chosen
//            one among them
//   not      the first kDecisionTasks of those not wanted ({kind, id, label,
//            why_not})
inline constexpr int kDecisionVersion = 1;
inline constexpr std::size_t kDecisionTasks = 8;
void log_decision(EventSink& log, const PilotSnapshot& pilot);

// Writes to the event log what each tick's snapshot shows changing:
//   player    the player's cell, at most every kMoveEvery
//   vitals    life, mana and energy shield, when one crosses a 5% step of its
//             max or a max changes
//   action    the action the player is doing (its SkillId), whether it is a
//             skill being used, and the player's cell then (so a movement
//             skill's takeoff and landing)
//   buff      a buff gained or lost by the player, with the entity id of
//             what applied it (`source`); gained, a timed one's `duration`
//   flask     a flask bar slot's flask changed: its label, key (base and
//             mods), base and item entity id (the `source` of the buffs it
//             applies)
//   item      a ground item first read, or gone (as the tracker sees them:
//             with its name and rarity)
//   poi       a POI found or its state changed (opened, an encounter, ...)
//   door      a door found, opened or closed
//   walk      the area's walk grid, once per area, as a side file
//             walk-<hash>.bin (poe_mem.py export-layout's packing)
//   autoplay  auto-play started or stopped, its destination (`to`, when going
//             somewhere instead of exploring; `learning` in the learning
//             mode), and the Pilot's mode changing
//   decision  the task auto-play chose changing, or Combat's careful stance
//             (log_decision)
//   ui        the game's menus: a game state above the in-game one (the Esc
//             menu, `state`) and the open panels, each as "<index under the
//             UI root>@x,y wxh" (UI reference space, 1600 high)
//
// On a reload it goes on from what it logged (resume): only what changed since
// is logged.
class Observer {
   public:
    static constexpr auto kMoveEvery = std::chrono::milliseconds(100);

    // `lines`: the area's lines (EventLog::take_resume), its "area" line first.
    void resume(const std::vector<std::string>& lines);

    void tick(const FrameSnapshot& snap, std::chrono::steady_clock::time_point now,
              EventSink& log);

   private:
    void reset(int area);

    int area_ = -1;
    GridPoint pos_{-1, -1};
    std::chrono::steady_clock::time_point moved_at_{};
    // Life, mana, ES: current in 5% steps of max, and max.
    std::array<int, 6> vitals_{};
    std::int16_t skill_ = 0;
    bool using_ = false;
    std::set<std::pair<std::string, std::int32_t>> buffs_;  // name, source
    std::array<std::string, kFlaskSlots> flasks_{};  // key
    std::unordered_map<std::int32_t, GroundItem> items_;

    std::unordered_map<std::int32_t, unsigned> pois_;
    std::unordered_map<std::int32_t, bool> doors_;
    bool walk_written_ = false;
    bool running_ = false;
    bool learning_ = false;
    std::optional<GridPoint> to_;
    PilotMode mode_ = PilotMode::Off;
    // The task last logged as chosen, and the stance with it.
    std::optional<TaskKey> chosen_;
    bool careful_ = false;
    std::pair<bool, std::vector<std::string>> ui_;  // state above, panels
};

}  // namespace poe::sim
