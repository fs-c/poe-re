#pragma once

#include "base/event_log.hpp"
#include "model/grid.hpp"
#include "model/activity.hpp"
#include "sim/decide.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// A reload goes on where the last overlay left off, from the event log: the
// lines of the area it was in (EventLog::take_resume) are folded into the
// state to put back. Only state that folds from events is put back (a union,
// or the last value); what is planned (the tour, the leg) is planned again.
//
// The Sim's own events for it:
//   skipped  cells the route gave up (`cells`, their centres), "v" 1
//   memo     an entity memo changed (Pilot's EntityMemory), "v" 1: its task
//            `kind`, `id`, `place`, `failures`, `cut_short`, `engaged`,
//            `gave_up` (when it is), `invested` (seconds played on it),
//            `stalls`, `stalled_for` (seconds still left alone)
//   resume   what a reload put back, or why nothing (`dropped`); the kinds
//            not folded (`dropped_kinds`)
// A kind of another "v" is not folded: that part of the state is dropped,
// never read in part (AGENTS.md).

namespace poe::sim {

inline constexpr int kSkippedVersion = 1;
inline constexpr int kMemoVersion = 1;

// A memo as logged.
struct LoggedMemo {
    TaskKey key;
    int failures = 0;
    int cut_short = 0;
    bool engaged = false;
    std::string gave_up;  // empty for none
    float invested_s = -1.0f;  // < 0: never acted on
    int stalls = 0;
    float stalled_s = 0.0f;
};

struct Resume {
    // The area: its address, number, and walk grid size (0 when not logged).
    std::uintptr_t address = 0;
    int area = 0;
    int walk_w = 0;
    int walk_h = 0;
    // Auto-play: running, where to instead of exploring, and in the learning
    // mode.
    bool running = false;
    std::optional<GridPoint> destination;
    bool learning = false;
    // Where the player was (coverage is stamped from these).
    std::vector<GridPoint> seen;
    std::vector<GridPoint> skipped;
    // As of the last line: invested and stalled_s count the time from each
    // memo's line to it.
    std::vector<LoggedMemo> memos;
    // The ground items still there and the POIs, as last logged (Observer):
    // what the ActivityTracker knew of beyond the lists it reads.
    std::vector<GroundItem> items;
    std::vector<MapPoi> pois;
    // The kinds not folded, with why.
    std::vector<std::string> dropped;
};

// `lines`: the area's lines, its "area" line first. Empty when there is none.
[[nodiscard]] std::optional<Resume> fold_resume(const std::vector<std::string>& lines);

// The memo to put back. Unplayed time (the reload) is not time invested.
[[nodiscard]] Memo memo_from(const LoggedMemo& m, std::chrono::steady_clock::time_point now);

// Writes a "memo" event for each memo that changed since the last tick.
class MemoLog {
   public:
    void tick(const EntityMemory& memory, std::chrono::steady_clock::time_point now,
              EventSink& log);
    // `memory` as it is now counts as logged (put back from the log).
    void adopt(const EntityMemory& memory);

   private:
    struct Seen {
        int failures = 0;
        int cut_short = 0;
        bool engaged = false;
        const char* gave_up = nullptr;
        bool acted = false;
        int stalls = 0;

        friend bool operator==(const Seen&, const Seen&) = default;
    };
    static Seen seen(const Memo& m);

    std::unordered_map<TaskKey, Seen, TaskKeyHash> logged_;
};

// A "skipped" event, for cells the route gave up.
void log_skipped(EventSink& log, const std::vector<GridPoint>& cells);

}  // namespace poe::sim
