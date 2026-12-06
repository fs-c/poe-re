#include "game/json_line.hpp"
#include "sim/belief_check.hpp"
#include "sim/beliefs.hpp"
#include "test.hpp"
#include "toy_world.hpp"

#include "game/event_log.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// The beliefs (sim/beliefs.hpp), measured from frames (BeliefChecker): the
// toy world does what the beliefs say; a toy world that does not (its
// quirks) is told, belief by belief. So the checker that reads the game's
// frames is known to see what it is to see.

using namespace poe;
using namespace poe::sim;

namespace {

using Quirk = std::function<void(ToyWorld&)>;

void feed(BeliefChecker& checker, const ToyTape& tape) {
    FrameReader reader = tape.reader();
    for (const auto& line : tape.lines) {
        if (reader.read(*JsonLine::parse(line)) == FrameReader::Read::Frame) {
            checker.frame(reader.frame());
        }
    }
}

// A long hall: chests along the way, then items, then monsters.
void play_hall(BeliefChecker& checker, const Quirk& quirk) {
    ToyWorld world(ToyWorld::room(1900, 300), {60, 150});
    for (int i = 0; i < 6; ++i) {
        world.add_chest({150 + 60 * i, 150}, MapPoiKind::Chest);
    }
    for (int i = 0; i < 7; ++i) {
        world.add_item({560 + 60 * i, 150}, "Exalted Orb");
    }
    for (int i = 0; i < 8; ++i) {
        const auto id = world.add_monster({1050 + 90 * i, 110 + (i % 2) * 80},
                                          i % 3 == 0 ? kRarityRare : kRarityMagic,
                                          i % 3 == 0 ? 600 : 300);
        world.monster(id)->drop = i % 2 == 0 ? "Chaos Orb" : "";
    }
    if (quirk) {
        quirk(world);
    }
    ToyTape tape;
    ToyRun run(world, &tape);
    run.cfg.loot = true;
    run.cfg.loot_rules.push_back({"*Orb*", "", kRarityNormal, 10.0f});
    run.cfg.activate[static_cast<std::size_t>(MapPoiKind::Chest)] = {ActivatePolicy::On, 10.0f, 0};
    run.explore(150.0f);
    feed(checker, tape);
}

// Clicks auto-play never makes on purpose, so that what the game does about
// them is seen: handed to the world by a script, with frames as auto-play's.
// (In the game, the learning mode's trials are the place for these.)
void play_probes(BeliefChecker& checker, const Quirk& quirk) {
    auto walk = ToyWorld::room(600, 600);
    // A short wall: 20 by 20 cells, a way round it well within kWalkRound.
    ToyWorld::wall(*walk, 290, 290, 310, 310);
    ToyWorld world(walk, {100, 100});
    if (quirk) {
        quirk(world);
    }
    ToyTape tape;
    FrameWriter writer;
    AutoPlayConfig cfg;
    cfg.attack_id = ToyWorld::kAttackId;
    const auto tick = [&](std::optional<GridPoint> click) {
        std::vector<ControlCall> calls;
        if (click) {
            world.move(world.skills().move_key(), *click);
            calls.push_back({ControlCall::What::Move, world.skills().move_key(), *click});
        }
        Event e;
        e.add("t", static_cast<double>(world.seconds())).add("area", 1).add("ev", "frame");
        const auto written =
            writer.write(e, FrameTick{cfg, {}, PilotHold::None, world.activity(), &world.skills(),
                                      &world.life(), world.now(), calls, true, PilotMode::Route});
        if (written.frame) {
            if (!written.walk_file.empty()) {
                tape.walks.try_emplace(written.walk_file, world.activity().walk->packed);
            }
            tape.lines.push_back(std::move(e).finish());
        }
        world.step();
    };
    // From `from`, standing, one click at `at`; then what comes of it.
    const auto probe = [&](GridPoint from, GridPoint at) {
        world.place(from);
        tick(std::nullopt);
        tick(at);
        for (int i = 0; i < 24; ++i) {
            tick(std::nullopt);
        }
    };
    for (int i = 0; i < 6; ++i) {
        probe({270, 300 + i}, {330, 300});           // round the wall
        probe({100, 100 + 10 * i}, {104, 100 + 10 * i});  // nearer than a step
        probe({100, 100 + 10 * i}, {240, 100 + 10 * i});  // further than is taken
    }
    feed(checker, tape);
}

// A trip along a staircase wall: clicks round corners with no open line
// (tests/auto_play_test.cpp, test_rounds_a_corner).
void play_corner(BeliefChecker& checker, const Quirk& quirk) {
    auto walk = ToyWorld::room(700, 700);
    for (int y = 0; y < 700; ++y) {
        for (int x = 0; x < 700; ++x) {
            const bool open =
                x >= 295 && y > 300 && (y >= 500 ? x <= 311 : x <= 311 + 2 * (500 - y));
            if (!open) {
                ToyWorld::wall(*walk, x, y, x + 1, y + 1);
            }
        }
    }
    for (int trip = 0; trip < 4; ++trip) {
        ToyWorld world(walk, {303, 600});
        if (quirk) {
            quirk(world);
        }
        ToyTape tape;
        ToyRun run(world, &tape);
        AutoPlayCommands go;
        go.go_to = GridPoint{599 - 20 * trip, 352 + 10 * trip};
        run.tick(go);
        run.until([&] { return run.frame.explore.note == "at the destination"; }, 15.0f);
        feed(checker, tape);
    }
}

std::vector<BeliefResult> measure(const Quirk& quirk = {}) {
    BeliefChecker checker;
    play_hall(checker, quirk);
    play_corner(checker, quirk);
    play_probes(checker, quirk);
    return checker.results();
}

const BeliefResult* find(const std::vector<BeliefResult>& results, std::string_view id) {
    for (const auto& r : results) {
        if (id == r.belief->id) {
            return &r;
        }
    }
    return nullptr;
}

// The toy world, as it is: every belief the checker measures holds in it,
// and its runs put every one to the test.
void test_the_toy_world_does_as_believed() {
    const auto results = measure();
    std::printf("%s", format_results(results).c_str());
    for (const auto& b : beliefs()) {
        const auto* r = find(results, b.id);
        check((r != nullptr) == b.checked,
              std::string(b.id) + ": measured exactly when the registry says so");
        if (r != nullptr) {
            check(r->verdict != Verdict::Contradicted,
                  std::string(b.id) + ": holds in the toy world (" + r->measured + ")");
        }
    }
    for (const char* id :
         {"move.takes", "move.straight", "move.round", "move.min_step", "move.aim_cap",
          "move.pace", "attack.shows", "attack.time",
          "attack.hit_at", "attack.holds_move", "interact.shows", "item.touch", "item.settles",
          "item.click_range", "poi.touch", "poi.settles", "monster.known_range",
          "monster.gone_dead", "tick.position"}) {
        const auto* r = find(results, id);
        check(r != nullptr && r->verdict == Verdict::Holds,
              std::string(id) + ": put to the test by the toy world's runs");
    }
}

// A toy world that differs from the beliefs in one way: that belief is
// contradicted.
void test_a_game_that_differs_is_told() {
    struct Case {
        const char* what;
        Quirk quirk;
        std::vector<const char*> contradicts;
    };
    const Case cases[] = {
        {"calls take effect late", [](ToyWorld& w) { w.quirks.late_ticks = 9; },
         {"attack.shows", "interact.shows"}},
        {"no way round to a click", [](ToyWorld& w) { w.quirks.no_way_round = true; },
         {"move.round"}},
        {"walking drifts off the line", [](ToyWorld& w) { w.quirks.drift = 7.0f; },
         {"move.straight"}},
        {"a move cuts a swing", [](ToyWorld& w) { w.quirks.move_cuts_swing = true; },
         {"attack.holds_move"}},
        {"a swing takes longer than its attack time",
         [](ToyWorld& w) { w.quirks.swing_stretch = 1.6f; }, {"attack.time"}},
        {"the hit lands early", [](ToyWorld& w) { w.attack.hit_at = 0.2f; }, {"attack.hit_at"}},
        {"things are taken from far", [](ToyWorld& w) { w.quirks.touch = 16.0f; },
         {"item.touch", "poi.touch"}},
        {"a pickup shows late", [](ToyWorld& w) { w.quirks.pickup_s = 1.0f; }, {"item.settles"}},
        {"monsters burrow", [](ToyWorld& w) { w.quirks.burrows = true; }, {"monster.gone_dead"}},
        {"monsters are known from further", [](ToyWorld& w) { w.quirks.known_range = 300; },
         {"monster.known_range"}},
        {"the player walks faster", [](ToyWorld& w) { w.walk_speed = 80.0f; }, {"move.pace"}},
        {"any click moves the player", [](ToyWorld& w) { w.quirks.min_step = 0.0f; },
         {"move.min_step"}},
        {"clicks far out are taken", [](ToyWorld& w) { w.quirks.aim_dropped = 1000.0f; },
         {"move.aim_cap"}},
    };
    for (const auto& c : cases) {
        const auto results = measure(c.quirk);
        for (const char* id : c.contradicts) {
            const auto* r = find(results, id);
            check(r != nullptr && r->verdict == Verdict::Contradicted,
                  std::string(c.what) + ": " + id + " is contradicted (" +
                      (r != nullptr ? std::string(verdict_name(r->verdict)) + ", " + r->measured
                                    : std::string("not measured")) +
                      ")");
        }
    }
}

// The way a session in the game is measured: frames written to an event log
// as the Sim writes them, its files read back (belief-check's check_log).
void test_measures_an_event_log() {
    const auto dir = std::filesystem::temp_directory_path() / "poe-re-beliefs";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    {
        ToyWorld world(ToyWorld::room(900, 300), {60, 150});
        for (int i = 0; i < 6; ++i) {
            world.add_item({200 + 60 * i, 150}, "Exalted Orb");
        }
        const auto rare = world.add_monster({300, 110}, kRarityRare, 600);
        EventLog log;
        log.start(dir, LogProcess{12, 12});
        ToyRun run(world);
        run.log = &log;
        run.cfg.loot = true;
        run.cfg.loot_rules.push_back({"*Orb*", "", kRarityNormal, 10.0f});
        run.explore(120.0f);
        // The census's part.
        auto died = log.event("died");
        died.add("id", rare);
        log.write(std::move(died));
        log.stop();
        check(world.was_killed(rare) && world.picked_up.size() == 6, "log: the run played");
    }
    std::vector<std::filesystem::path> files;
    bool walk = false;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.path().extension() == ".jsonl") {
            files.push_back(entry.path());
        }
        walk = walk || entry.path().filename().string().starts_with("walk-");
    }
    BeliefChecker checker;
    const LogRead read = check_log(checker, dir, files);
    const auto results = checker.results();
    std::filesystem::remove_all(dir, ec);
    check(files.size() == 1 && walk, "log: a session file and the walk grid beside it");
    check(read.unread == 0 && checker.frames() > 300 && checker.played_s() > 10.0,
          "log: its frames read back");
    const auto holds = [&](const char* id) {
        const auto* r = find(results, id);
        return r != nullptr && r->verdict == Verdict::Holds;
    };
    check(holds("move.straight") && holds("item.touch") && holds("attack.shows"),
          "log: beliefs measured from it");
    const auto* gone = find(results, "monster.gone_dead");
    check(gone != nullptr && gone->n == 1 &&
              gone->measured.find("1 with a \"died\" event") != std::string::npos,
          "log: the census's deaths are matched");
}

}  // namespace

void test_beliefs() {
    test_the_toy_world_does_as_believed();
    test_a_game_that_differs_is_told();
    test_measures_an_event_log();
}
