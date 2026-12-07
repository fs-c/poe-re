#pragma once

#include "model/activity.hpp"
#include "sim/movement.hpp"

#include <chrono>
#include <span>

// What we hold the game to do about what auto-play hands it: the beliefs.
//
// Auto-play cannot ask the game whether a click took. It goes by beliefs: "a
// swing's action shows within a quarter of a second", "an item is picked up
// from within ten cells". Each used to be a constant where it was used, and
// the toy world (tests/toy_world.hpp) said the same again in its own words,
// with nothing to tell whether either was so.
//
// Here each is said once: its id, the claim, how we know (or that we do not),
// what relies on it, and the number, which the code that relies on it takes
// from here. The toy world models the game by these numbers and nothing
// else. And each that auto-play's frames (sim/frame_log.hpp) can show is
// measured from them by the BeliefChecker (sim/belief_check.hpp), which says
// for a run whether it held: in sim-test on the toy world's frames (the toy
// world does what it claims), and with `tools/beliefs.sh` on the frames of a
// session played in the game (the game does too).
//
// A belief is about the game. What we would rather (how much a rare is
// worth, how long to stay) is a setting or a constant of its part, not a
// belief. When the game shows a belief wrong: correct it here (and so the toy
// world), or better, make its part measure it as it plays (sim/learned.hpp),
// with the number here only its prior.

namespace poe::sim {

struct Belief {
    const char* id;
    // What the game does.
    const char* claim;
    // How we know: "measured" (how, when), "seen", or "assumed".
    const char* source;
    // What goes by it.
    const char* used_by;
    // The BeliefChecker measures it from frames.
    bool checked;
};

namespace belief {

using Ms = std::chrono::milliseconds;

// ---- Moves ---------------------------------------------------------------
// A Move click that takes has the player this far (location cells) within
// this long.
inline constexpr float kMoveTakesCells = 3.0f;
inline constexpr Ms kMoveTakes{600};
// A click or cast aimed this far out is dropped (kAimCap goes out; what is
// between the two is not known: the Mover finds out, MoveKnowledge::aim_cap).
inline constexpr float kAimDropped = 130.0f;
// How far out of its way the game goes round what is between the player and
// a click.
inline constexpr int kWalkRound = 24;
// Off the straight line to a click on open floor, at most.
inline constexpr float kStraightOff = 3.0f;

// ---- The attack ----------------------------------------------------------
// A cast's action shows within this, or it did not go out.
inline constexpr Ms kAttackShows{250};
// How far through an attack its hit lands.
inline constexpr float kHitAt = 0.6f;

// ---- Interact ------------------------------------------------------------
// The Interact action shows this long after its click at the latest (it does
// not always show at all on the walk to an item).
inline constexpr Ms kInteractShows{150};
// The game picks an item up, opens a chest, with the player this close
// (location cells); the walk there is the game's, from the click within the
// click range.
inline constexpr float kTouch = 3.0f;
// A walk that ended within this of it reached it.
inline constexpr float kItemReach = 10.0f;
inline constexpr float kPoiReach = 10.0f;
inline constexpr float kDoorReach = 15.0f;
// After the walk ended, the outcome shows within this: the item is off the
// ground, the POI's state has changed, the door is open.
inline constexpr Ms kItemSettles{600};
inline constexpr Ms kPoiSettles{400};
inline constexpr Ms kDoorSettles{1500};
// An Interact click from this far is taken; the game walks the rest.
inline constexpr float kItemClickRange = 60.0f;
inline constexpr float kPoiClickRange = 24.0f;
inline constexpr float kDoorClickRange = 24.0f;

// ---- Monsters ------------------------------------------------------------
// What the client knows, as squares about the player (square_dist, location
// cells): the server's entities arrive in the EntityManager's sleep list
// within kKnownRange, move to the awake list within kAwakeRange (and back to
// sleep beyond it), and are dropped some way beyond kKnownRange. Nothing
// further out is known. Sleeping monsters stay where they were (9 in 10 had
// not moved when they woke).
inline constexpr int kKnownRange = 250;
inline constexpr int kAwakeRange = 175;
// A monster not listed for this long is gone; dead when it was hit and was
// this close (well inside kAwakeRange: it did not just fall asleep).
inline constexpr Ms kMonsterGone{500};
inline constexpr float kKillNear = 120.0f;

// ---- Movement skills -----------------------------------------------------
// A travel skill's cast shows as the player's action within this, or it did
// not go out.
inline constexpr Ms kTravelShows{600};
// A cast issued within this of a blink is dropped (it is landing).
inline constexpr Ms kBlinkSettle{250};
// A travel use is chained (its action ends at the chained use time, see
// movement.hpp) when cast within this many seconds of the last travel use
// ending, or of a blink: the longest seen.
inline constexpr float kChainedAfterTravel = 0.42f;
inline constexpr float kChainedAfterBlink = 0.9f;

// ---- The tick ------------------------------------------------------------
// The player's position is another about this often while it moves.
inline constexpr Ms kPositionEvery{33};

}  // namespace belief

inline constexpr Belief kBeliefs[] = {
    // ---- Moves ----
    {"move.takes",
     "A Move click at a standing player, between kMinStep and the aim cap out, has the player "
     "more than kMoveTakesCells on within kMoveTakes.",
     "assumed",
     "StallWatch (decide.cpp), the Explorer's stuck handling; the toy world: every click takes, "
     "moving from the next tick",
     true},
    {"move.straight",
     "Where the floor is open on the straight line to a click, the player walks that line "
     "(within kStraightOff of it).",
     "assumed",
     "World::step_to, Explorer::follow, every part that clicks along NavGrid::line_open; the "
     "toy world",
     true},
    {"move.round",
     "A click with no open line to it is walked to all the same: the game finds a way round, at "
     "least kWalkRound cells out of the straight way.",
     "assumed (the route's corner clicks lean on it: Explorer::follow's second loop)",
     "Explorer::follow, World::step_to; the toy world",
     true},
    {"move.min_step",
     "A Move click nearer than kMinStep does not move the player.",
     "seen, not measured",
     "World::step_to, Explorer::follow, kArrive",
     true},
    {"move.aim_cap",
     "A click or cast aimed too far out is dropped: kAimCap goes out, kAimDropped does not.",
     "seen; the Mover learns the cap for casts as it plays (MoveKnowledge::aim_cap)",
     "MoveModel::aim_cap, every aim",
     true},
    {"move.pace",
     "Walking is kWalkSpeed cells a second at +20% movement speed.",
     "measured (learning mode, sessions 20261203-231851); the Mover learns the pace as it "
     "plays (MoveKnowledge::walked), this is its prior",
     "MoveModel::walk, the planner's prices; the toy world's walk_speed",
     true},
    {"move.held",
     "A click every 200 ms is a held Move: the player walks on between them. Another skill or "
     "an Interact click going out replaces it.",
     "assumed",
     "Mover::click, Mover::interrupted",
     false},
    // ---- The attack ----
    {"attack.shows",
     "A cast of the attack shows as the player's action (its SkillId, UsingAbility) within "
     "kAttackShows.",
     "assumed",
     "Combat::swinging; the toy world: from the next tick",
     true},
    {"attack.time",
     "The attack's action lasts its attack time: 100 / hundred_times_attacks_per_second.",
     "assumed",
     "Combat::swinging (by the animation's clip), attack_time(); the toy world",
     true},
    {"attack.hit_at",
     "The attack's hit lands kHitAt of the way through it.",
     "assumed (the toy world's guess: no part of the Sim goes by the number)",
     "the toy world",
     true},
    {"attack.holds_move",
     "A Move handed over during an attack does not cut it before its hit: the game holds the "
     "move until the hit has landed, then walks.",
     "assumed",
     "Combat's glide, the Pilot (moves go out during a swing); the toy world",
     true},
    {"attack.drops_cast",
     "A cast during an attack is dropped.",
     "assumed",
     "the Pilot's Lock::Atomic, SkillRule::wait_for_animation; the toy world",
     false},
    {"flask.free",
     "Using a flask cuts nothing: a held Move, a swing or a walk to an Interact click go on.",
     "assumed",
     "the BeliefChecker (flask calls in frames are not taken to replace a move)",
     false},
    // ---- Interact ----
    {"interact.shows",
     "An Interact click shows as the Interact action within kInteractShows.",
     "seen (\"a tick or two\"; walking to an item does not always show as Interact)",
     "Looter (kStart), Activator, DoorOpener: whether the walk is still on",
     true},
    {"item.touch",
     "An item is picked up with the player within kItemReach of it (the toy world: kTouch).",
     "assumed",
     "Looter: a walk that ended further off was cut short, not a failed pickup; the toy world",
     true},
    {"item.settles",
     "A picked up item is off the ground list within kItemSettles of the walk to it ending.",
     "assumed (\"the ground list refreshes every 80ms and the server confirms a little after\")",
     "Looter::judge",
     true},
    {"item.click_range",
     "An Interact click on an item within kItemClickRange is taken, no open line needed: the "
     "game walks the rest.",
     "assumed",
     "Looter::run",
     true},
    {"poi.touch",
     "A chest opens (its state changes) with the player within kPoiReach of it.",
     "assumed",
     "Activator::judge; the toy world",
     true},
    {"poi.settles",
     "A clicked POI's state has changed within kPoiSettles of the walk to it ending.",
     "assumed (\"its state shows within a scan pass (80ms) of the click\")",
     "Activator::judge",
     true},
    {"door.opens",
     "An Interact click on a closed door within kDoorClickRange walks there and opens it "
     "within kDoorSettles, the player ending within kDoorReach of it.",
     "assumed",
     "DoorOpener",
     false},
    {"item.redrop",
     "A full inventory drops a picked up item again as a new entity of the same name, within "
     "30 cells.",
     "assumed",
     "Looter::judge",
     false},
    // ---- Movement skills ----
    {"travel.shows",
     "A cast of the travel skill shows as the player's action within kTravelShows, or it did "
     "not go out.",
     "assumed",
     "Mover (a travel cast not shown by then is taken as not gone out)",
     false},
    {"blink.settle",
     "A cast issued within kBlinkSettle of a blink is dropped.",
     "assumed",
     "Mover (no cast while a blink lands)",
     false},
    {"travel.chained",
     "A travel cast within kChainedAfterTravel of the last travel use ending, or "
     "kChainedAfterBlink of a blink, is chained: its action ends at the chained use time.",
     "measured (learning mode, sessions 20261203-231851: the longest seen)",
     "MoveKnowledge (which use time a record is a sample of)",
     false},
    // ---- Monsters ----
    {"monster.known_range",
     "The client learns of a monster within kKnownRange of the player (the square about it), "
     "nothing further out.",
     "measured (tools/events.py range: 9000 arrivals, none beyond 252)",
     "Coverage (the Explorer counts that square as seen), the planner; the toy world",
     true},
    {"monster.awake_range",
     "A monster is awake within kAwakeRange and asleep beyond it.",
     "measured (tools/events.py range, from the census's events: frames are too coarse for "
     "it, sleeping monsters are read once a second)",
     "ActivityTracker (kSureAwake), Combat (kKillNear is well inside it); the toy world",
     false},
    {"monster.gone_dead",
     "A monster we hit that is gone from the list within kKillNear of the player is dead: it "
     "does not come back.",
     "assumed (burrowing, teleporting and phased monsters would count as kills)",
     "Combat::track: the kill, and what it teaches of the damage dealt",
     true},
    // ---- The tick ----
    {"tick.position",
     "The player's position is another about every kPositionEvery while it moves.",
     "seen, not measured",
     "Mover (kTravelStall, kBlinkJump), Looter (kCloser); the toy world's tick",
     true},
};

[[nodiscard]] inline std::span<const Belief> beliefs() {
    return kBeliefs;
}

}  // namespace poe::sim
