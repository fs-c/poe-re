#pragma once

#include "sim/beliefs.hpp"
#include "sim/explore_plan.hpp"
#include "sim/frame_log.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// Measures the beliefs (sim/beliefs.hpp) from frames (sim/frame_log.hpp):
// every time a run puts one to the test (a click at a standing player, a
// swing with a move handed over during it, an item clicked and gone), what
// the game did about it is a sample, for the belief or against it.
//
// The same checker reads the toy world's frames (tests/belief_test.cpp: the
// toy world does what the beliefs say, and one that does not is told) and
// the game's (`tools/beliefs.sh`, over the event log of a session). A belief
// the frames never put to the test is not exercised, which is not holding.

namespace poe::sim {

enum class Verdict : std::uint8_t {
    NotExercised,  // too few samples to say
    Holds,
    Contradicted,
};
[[nodiscard]] const char* verdict_name(Verdict v);

struct BeliefResult {
    const Belief* belief = nullptr;
    Verdict verdict = Verdict::NotExercised;
    // Times the frames put it to the test, and how many of them went
    // against it.
    int n = 0;
    int against = 0;
    // What the frames show, in the belief's own unit.
    std::string measured;
    // When a few of those against it happened: the events' `t`.
    std::vector<double> at;
};

class BeliefChecker {
   public:
    // Samples needed to say a belief holds; the share of them that may go
    // against one that does (a cut-short walk, a monster in the way), and how
    // many at least before it is called contradicted.
    static constexpr int kMinSamples = 5;
    static constexpr double kTolerance = 0.1;
    static constexpr int kMinAgainst = 2;

    BeliefChecker();
    ~BeliefChecker();
    BeliefChecker(const BeliefChecker&) = delete;
    BeliefChecker& operator=(const BeliefChecker&) = delete;

    // The frames, in order.
    void frame(const Frame& f);
    // A monster's death as the census saw it (a "died" event): its id and
    // the event's `t`. Any time before results().
    void died(std::int32_t id, double t);

    // Every belief the checker measures, in the registry's order.
    [[nodiscard]] std::vector<BeliefResult> results() const;

    [[nodiscard]] std::int64_t frames() const { return frames_; }
    // Seconds of auto-play playing (not held, the area read) the frames cover.
    [[nodiscard]] double played_s() const { return played_s_; }

   private:
    struct State;
    std::unique_ptr<State> s_;
    std::int64_t frames_ = 0;
    double played_s_ = 0.0;
};

// One session's files of an event log (in order) through `checker`: its
// "frame" lines, and the census's "died" events. Walk grids are read from
// `dir`. Frames that cannot be read (another version) are counted, not read
// in part.
struct LogRead {
    std::int64_t unread = 0;
    std::string why;
};
LogRead check_log(BeliefChecker& checker, const std::filesystem::path& dir,
                  const std::vector<std::filesystem::path>& files);

// The results as a table, one belief a line, those against first.
[[nodiscard]] std::string format_results(const std::vector<BeliefResult>& results);

}  // namespace poe::sim
