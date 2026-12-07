#pragma once

#include "model/grid.hpp"
#include "sim/learned.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

// How the character gets around: walking and the movement skills it has.
// Pure data, no game reads, so the planner (worker thread, sim-test)
// prices paths with the same numbers the Mover moves by.
//
// Distances are location cells, times seconds.

namespace poe::sim {

// One way of moving along a straight open stretch.
struct MoveSpec {
    bool usable = false;
    // While moving. A blink is instant: speed 0.
    float speed = 0.0f;
    // Furthest one use goes. 0 for walking.
    float reach = 0.0f;
    // Shortest stretch it is used on.
    float min_use = 0.0f;
    // From the cast until it moves.
    float cast_s = 0.0f;
    // After it ends, before the next skill can start. Walking is allowed
    // meanwhile.
    float recovery_s = 0.0f;
    // Per use, 0 without a cooldown.
    float cooldown_s = 0.0f;
};

// What the game's stats leave to measure of the movement skills, which
// MoveKnowledge estimates as it goes (Estimate) from these priors and scales
// by the stats of the moment. Measured by the learning mode (sessions
// 20261203-231851: a leap, attack time 0.649s, +20% movement speed, blink at
// +28% travel distance); how each scales with its stat is not yet verified.
//   travel: with the Move input held through it, a use goes 0.87 of the way
//           to its aim, at most 53 cells. Its action ends 0.51 of the skill's
//           attack time after it showed up (0.333s), but 0.70 (0.43-0.47s:
//           it stands ~0.13s first) when cast within 0.42s of the last use
//           ending or after a blink (0.26-0.9s seen), as nearly every use
//           in play is: the use time is that one's. Then a cast is held
//           until 0.25 of the attack time (0.16s) after it ended. Seconds
//           for a skill without attack speed
//   blink:  reach in cells at +0% travel distance (48-53 at +28%)
inline constexpr float kTravelUse = 0.70f;
inline constexpr float kTravelShare = 0.87f;
inline constexpr float kTravelReachBase = 53.0f;
inline constexpr float kTravelRecover = 0.25f;
inline constexpr float kBlinkBase = 39.0f;

// Defaults for tests and tools that plan without the game (3.29, Shield
// Charge and Frostblink). Walking at 45 is also where MoveKnowledge starts
// (measured at +20% movement speed); it follows the pace as it changes.
inline constexpr float kWalkSpeed = 45.0f;
inline constexpr float kTravelSpeed = 90.0f;
inline constexpr float kTravelReach = 60.0f;
inline constexpr float kTravelMinUse = 48.0f;
// From a cast until its action shows up (0.035s measured), when not held.
inline constexpr float kTravelCast = 0.035f;
inline constexpr float kTravelRecovery = 0.4f;
inline constexpr float kBlinkReach = 40.0f;
inline constexpr float kBlinkMinUse = 40.0f;
inline constexpr float kBlinkCast = 0.05f;

// Location cells. A click or a movement skill aimed too far out is dropped by
// the game (casts aimed ~130 out were): aims go out to MoveModel::aim_cap,
// which the Mover learns, from this far, known to go out.
inline constexpr int kAimCap = 80;
// A cast aimed this much further than the furthest one that went out finds
// out whether the game takes it (MoveKnowledge::aim_cap): the furthest aim
// auto-play makes is the aim cap and this, and a cell's rounding.
inline constexpr float kAimProbe = 10.0f;
inline constexpr float kAimFurthest = static_cast<float>(kAimCap) + kAimProbe + 2.0f;

// A move toward a point closer than this does not move the player (the click
// lands where it stands).
inline constexpr float kMinStep = 8.0f;

// What a move toward a point may use. Travel skills stop at monsters in the
// way, so a fight turns them off near a pack.
struct MoveOptions {
    bool travel = true;
    bool blink = true;
};

// What one use of a movement skill did, for the event log ("travel",
// "blink"). A travel skill's is measured from its cast to kAfterLand after
// it ended, or until the next travel cast or another skill going out first;
// a blink's until it has landed.
struct MoveRecord {
    bool blink = false;
    bool trial = false;  // the learning mode's
    float chain_s = -1.0f;   // a chain trial's second cast: when it was planned
    std::int16_t skill = 0;  // its SkillId
    GridPoint from{};
    GridPoint aim{};
    float attack_s = 0.0f;     // the skill's attack time
    int move_speed = 0;        // movement_velocity_+%
    int travel_distance = 0;   // the skill's skill_maximum_travel_distance_+%
    // Cast this long after the last travel use ended, with no other cast
    // between (so held by its recovery, or not); else negative.
    float after_land = -1.0f;
    // Cast this long after the last travel use ended, and after the last
    // blink was cast, whatever went between; negative for none.
    float since_travel = -1.0f;
    float since_blink = -1.0f;
    bool out = false;  // its action showed up; else it was dropped
    float takeoff_s = 0.0f;  // from the cast until its action showed up
    GridPoint takeoff{};
    float flight_s = 0.0f;   // from then until its action ended
    GridPoint landed{};
    float went = 0.0f;       // from takeoff to landed (a blink: its jump)
    bool blinked = false;    // a blink cut it short
    bool stalled = false;    // it stopped short (a monster in the way)
    // Standing still (kTravelStall or longer at a time) once it first moved.
    float stood_s = 0.0f;
    float window_s = 0.0f;   // the whole measurement
    GridPoint end{};         // where the player was at its end
};

// `d` cells from `from` at `angle_deg` (0 along +x, 90 along +y).
[[nodiscard]] inline GridPoint along(GridPoint from, int angle_deg, float d) {
    const double a = static_cast<double>(angle_deg) * 3.14159265358979 / 180.0;
    return {from.x + static_cast<int>(std::lround(std::cos(a) * d)),
            from.y + static_cast<int>(std::lround(std::sin(a) * d))};
}

// One trial of the learning mode: a movement skill cast `dist` cells out at
// `angle_deg` from where it is cast. A chain casts the travel skill again
// `chain_s` after the first use ended (a travel skill's) or was cast (a
// blink's), `chain_dist` out along the same line from there.
struct MoveTrial {
    bool blink = false;
    int angle_deg = 0;
    float dist = 0.0f;
    float chain_s = -1.0f;
    float chain_dist = 0.0f;

    [[nodiscard]] bool chain() const { return chain_s >= 0.0f; }
};

struct MoveModel {
    // How far out a click or cast is aimed at most.
    float aim_cap = static_cast<float>(kAimCap);
    MoveSpec walk{true, kWalkSpeed};
    MoveSpec travel;
    MoveSpec blink;

    // Average speed along a straight open stretch of `len`, each skill used
    // whenever it is worth it. A travel skill repeats: a use covers its reach,
    // then recovers while walking. A blink adds its reach once per cooldown.
    [[nodiscard]] float speed(float len) const {
        float v = walk.speed;
        if (travel.usable && travel.speed > 0.0f && travel.reach > 0.0f &&
            len >= travel.min_use) {
            const float cycle_len = travel.reach + travel.recovery_s * walk.speed;
            const float cycle_s = travel.cast_s + travel.reach / travel.speed +
                                  travel.recovery_s;
            v = (std::max)(v, cycle_len / cycle_s);
        }
        if (blink.usable && blink.cooldown_s > 0.0f && len >= blink.min_use) {
            v += blink.reach / blink.cooldown_s;
        }
        return v;
    }

    // Seconds to cover a straight open stretch of `len`.
    [[nodiscard]] float time(float len) const {
        return len <= 0.0f ? 0.0f : len / speed(len);
    }
};

}  // namespace poe::sim
