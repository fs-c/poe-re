#pragma once

#include <algorithm>

// How the character gets around: walking and the movement skills it has.
// Pure data, no game reads, so the planner (worker thread, explore-plan-test)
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

// Measured in game (3.29, Shield Charge and Frostblink). The Mover replaces
// speeds and reaches with what it observes.
inline constexpr float kWalkSpeed = 45.0f;
inline constexpr float kTravelSpeed = 90.0f;
inline constexpr float kTravelReach = 60.0f;
inline constexpr float kTravelMinUse = 48.0f;
inline constexpr float kTravelCast = 0.07f;
inline constexpr float kTravelRecovery = 0.4f;
inline constexpr float kBlinkReach = 40.0f;
inline constexpr float kBlinkMinUse = 40.0f;
inline constexpr float kBlinkCast = 0.05f;

// Location cells. A click or a movement skill is aimed at most this far ahead:
// casts aimed ~130 out are dropped by the game.
inline constexpr int kAimCap = 80;

// What a move toward a point may use. Travel skills stop at monsters in the
// way, so a fight turns them off near a pack.
struct MoveOptions {
    bool travel = true;
    bool blink = true;
};

struct MoveModel {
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
