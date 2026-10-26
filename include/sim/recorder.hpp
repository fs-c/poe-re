#pragma once

#include "sim/config.hpp"
#include "sim/snapshot.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe::sim {

// Input that reached the window (the player's), for the recording.
struct InputEvent {
    enum class Kind : std::uint8_t { Key, KeyUp, Down, Up, Move, Wheel };
    std::chrono::steady_clock::time_point at;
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

// Writes down a run, auto-play's or the player's own, for tools/trace.py:
// recordings/<start time>.jsonl beside the DLL, one JSON object a line, `t` in
// seconds since the start:
//   start  when, and the auto-play settings
//   area   a walk grid (as poe_mem.py export-layout writes one: <stem>.json
//          and <stem>.walk beside the recording), on the first tick and when
//          the grid's size changes
//   tour   each tour planned: why, and its stops
//   tick   every tick the game is not paused: where the player is, its health
//          and action; with auto-play on, every task with its worth, time,
//          risk and rate (or why not), which was chosen and why, the lock, what
//          was handed to the game, the route's progress (mode "off" and no
//          tasks when the player plays alone)
//   world  about 4 times a second what auto-play would see: the monsters and
//          ground items around, and the POIs whose state changed since the last
//          line, so a player's kills, pickups and opened chests can be read off
//   input  each key press and release, mouse button and wheel notch that reached
//          the game window, and the mouse moving (every 50 ms at most), with
//          where it was; "ui" when the overlay took it. Auto-play's own moves
//          and clicks go through the game, not the window, so these are the
//          player's alone: what they pressed, to read beside the tick lines
//   log    every debug log line meanwhile (kills, clicks, pickups, legs)
//   stop   the run is over
// A run starts with recording on and ends when it is turned off.
class Recorder {
   public:
    Recorder() = default;
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    // Every tick, before `snap` is published: sets its `recording`.
    void tick(const AutoPlayConfig& cfg, FrameSnapshot& snap,
              std::chrono::steady_clock::time_point now,
              const std::vector<InputEvent>& inputs);

   private:
    void open(const AutoPlayConfig& cfg, std::chrono::steady_clock::time_point now);
    void close();
    void write_area(const WalkMap& walk, GridPoint pos);
    void write_tour(const ExploreSnapshot& explore);
    void write_tick(const FrameSnapshot& snap);
    void write_world(const ActivitySnapshot& activity);
    void write_input(const InputEvent& e);
    [[nodiscard]] double seconds(std::chrono::steady_clock::time_point at) const;

    std::FILE* file_ = nullptr;
    std::string path_;
    // Without the extension: area files are named from it.
    std::wstring stem_;
    std::chrono::steady_clock::time_point start_{};
    std::chrono::steady_clock::time_point flushed_{};
    std::chrono::steady_clock::time_point world_at_{};
    std::chrono::steady_clock::time_point move_at_{};
    // The state of each POI as last written, by id.
    std::unordered_map<std::int32_t, unsigned> pois_;
    int areas_ = 0;
    int walk_w_ = 0;
    int walk_h_ = 0;
    int tour_ = -1;
};

}  // namespace poe::sim
