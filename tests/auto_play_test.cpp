#include "base/event_log.hpp"
#include "base/json_line.hpp"
#include "sim/observer.hpp"
#include "test.hpp"
#include "toy_world.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// Auto-play, whole, playing in a ToyWorld: the Explorer's route, the Pilot's
// decisions and what the Mover, Combat, the Looter and the Activator hand
// the game, tick by tick, as the Sim runs them. Each scenario says what
// auto-play is to get done there, not how.

using namespace poe;
using namespace poe::sim;

namespace {

// What a run did, gathered while it plays.
struct Seen {
    std::vector<PilotMode> modes;  // each once, in the order first seen
    int stuck = 0;                 // the most stucks on one stop
    bool unsticking = false;

    void note(const FrameSnapshot& f) {
        if (std::find(modes.begin(), modes.end(), f.pilot.mode) == modes.end()) {
            modes.push_back(f.pilot.mode);
        }
        stuck = (std::max)(stuck, f.explore.stuck);
        unsticking = unsticking || f.explore.note == "unsticking";
    }
    [[nodiscard]] bool mode(PilotMode m) const {
        return std::find(modes.begin(), modes.end(), m) != modes.end();
    }
};

int skipped_cells(const ExploreSnapshot& e) {
    return static_cast<int>(std::count(e.cover.begin(), e.cover.end(),
                                       static_cast<std::uint8_t>(CoverState::Skipped)));
}

// Explores until auto-play goes off, at most `max_s`.
bool explore(ToyRun& run, Seen& seen, float max_s) {
    AutoPlayCommands on;
    on.toggle = true;
    run.tick(on);
    return run.until(
        [&] {
            seen.note(run.frame);
            return !run.auto_play().on();
        },
        max_s);
}

// The area is explored: nothing open, nothing given up, never stuck.
void check_explored(const std::string& name, bool done, const ToyRun& run, const Seen& seen) {
    const auto& e = run.frame.explore;
    check(done && e.done && e.note == "explored", name + ": explored");
    check(e.open_left == 0 && skipped_cells(e) == 0, name + ": every reachable cell seen");
    check(seen.stuck == 0 && !seen.unsticking, name + ": never stuck");
    // The Mover probes a little beyond the aim cap it knows to go out.
    check(run.world.furthest_aim <= kAimFurthest,
          name + ": no click further out than the game takes");
    check(run.world.dropped_casts == 0, name + ": no cast during a swing");
}

// A wide room with a wall across most of it.
std::shared_ptr<WalkMap> two_halls() {
    auto walk = ToyWorld::room(700, 500);
    ToyWorld::wall(*walk, 340, 0, 350, 300);
    return walk;
}

std::shared_ptr<WalkMap> hall() {
    return ToyWorld::room(900, 300);
}

void test_explores() {
    ToyWorld world(two_halls(), {60, 60});
    {
        ToyRun run(world);
        Seen seen;
        const bool done = explore(run, seen, 120.0f);
        check_explored("explore", done, run, seen);
        // Round the wall and back at walking pace is about 560 cells.
        check(world.seconds() < 20.0f, "explore: at walking pace");
        check(world.count('c') == 0 && world.count('i') == 0, "explore: only moves");
    }

    // The same ticks again: the same calls.
    ToyWorld again(two_halls(), {60, 60});
    ToyRun rerun(again);
    Seen unused;
    explore(rerun, unused, 120.0f);
    check(again.calls == world.calls && !world.calls.empty(), "explore: plays the same again");
}

// The leg rounds a corner where its next point is not on an open line from
// the one before: a passage up whose right wall falls away as a staircase,
// and a trip along that staircase. (Explorer::follow aimed at the cell the
// player stood on there, until it counted as stuck.)
void test_rounds_a_corner() {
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
    ToyWorld world(walk, {303, 600});
    ToyRun run(world);
    Seen seen;
    AutoPlayCommands go;
    go.go_to = GridPoint{599, 352};
    run.tick(go);
    const bool there = run.until(
        [&] {
            seen.note(run.frame);
            return run.frame.explore.note == "at the destination";
        },
        60.0f);
    check(there && dist(world.pos(), {599, 352}) <= 10.0f, "corner: gets there");
    check(seen.stuck == 0 && !seen.unsticking, "corner: never stuck");
    // 390 cells as the crow walks it.
    check(world.walked < 460.0 && world.seconds() < 10.5f, "corner: without standing about");
}

void test_kills_by_the_rules() {
    ToyWorld world(hall(), {60, 150});
    const auto rare = world.add_monster({300, 100}, kRarityRare, 600);
    const auto normal = world.add_monster({320, 180}, kRarityNormal, 100);
    const auto magic = world.add_monster({500, 200}, kRarityMagic, 200);
    ToyRun run(world);
    Seen seen;
    const bool done = explore(run, seen, 120.0f);
    check_explored("kill", done, run, seen);
    check(world.was_killed(rare) && world.was_killed(magic), "kill: the rare and the magic one");
    check(!world.was_killed(normal), "kill: not the normal one (Ignore)");
    check(seen.mode(PilotMode::Attack) && seen.mode(PilotMode::Stay), "kill: attacks and glides");
    check(world.lowest_life == world.life_max, "kill: unhurt by monsters that stand");
}

// A rare that takes a tenth of what the tooltip says: looks worth it, is not.
void test_gives_up_what_takes_too_long() {
    ToyWorld world(hall(), {60, 150});
    const auto tough = world.add_monster({300, 150}, kRarityRare, 500);
    world.monster(tough)->resist = 0.9f;
    ToyRun run(world);
    Seen seen;
    const bool done = explore(run, seen, 120.0f);
    check_explored("give up", done, run, seen);
    check(!world.was_killed(tough) && world.count('c') > 0, "give up: fought, not killed");
    // Walking the hall takes 13 s; the fight may take what a rare is worth
    // (and a little: the estimate needs its window first).
    const float worth = run.cfg.targets[kRarityRare].worth;
    check(world.seconds() < 13.0f + 1.5f * worth, "give up: within what the rare is worth");
    check(world.seconds() > 13.0f + 0.25f * worth, "give up: not at the first swing");
}

// Health drops below the careful mark in the middle of a fight, with nothing
// more coming in: being careful makes the rare worth less for the moment, not
// something to give up for good in half the time it is worth. (The time it
// may take was counted against the halved worth.)
void test_careful_does_not_give_up_early() {
    ToyWorld world(hall(), {60, 150});
    // About six seconds of the eight a rare is worth, and priced so from the
    // start: it takes a third less of a hit than the tooltip says, which is
    // about what the first guess of the damage that lands assumes.
    const auto rare = world.add_monster({300, 150}, kRarityRare, 600);
    world.monster(rare)->resist = 0.35f;
    ToyRun run(world);
    Seen seen;
    bool careful = false;
    int ticks_in = 0;
    bool hurt = false;
    AutoPlayCommands on;
    on.toggle = true;
    run.tick(on);
    const bool done = run.until(
        [&] {
            seen.note(run.frame);
            careful = careful || run.frame.pilot.careful;
            if (world.monster(rare) != nullptr && world.monster(rare)->life < 600 &&
                ticks_in < 50) {
                // Down to 60% over the first seconds of the fight, slowly
                // enough not to flee from.
                ++ticks_in;
                hurt = true;
                world.hurt(8);
            }
            return !run.auto_play().on();
        },
        120.0f);
    check(done && hurt && careful, "careful: hurt in the middle of the fight");
    check(world.was_killed(rare), "careful: the rare is killed within what it is worth");
}

// A rare that chases and hits, and would take longer to kill than it is
// worth: not gone for, but not walked on from while it hits either. An attack
// at it in reach is self-defence, whatever its kill is priced at.
void test_defends_itself_against_what_is_not_worth_killing() {
    ToyWorld world(hall(), {60, 150});
    const auto rare = world.add_monster({300, 150}, kRarityRare, 900);
    world.monster(rare)->aggro = 200.0f;
    world.monster(rare)->speed = 60.0f;
    world.monster(rare)->hit = 90.0f;
    ToyRun run(world);
    Seen seen;
    const bool done = explore(run, seen, 120.0f);
    check(done && seen.mode(PilotMode::Attack), "self-defence: hits back");
    check(world.was_killed(rare), "self-defence: until it is dead");
    check(world.lowest_life > static_cast<int>(run.cfg.flee_health * 1000.0f),
          "self-defence: before it comes to fleeing");
}

// The lines of the run's tape with every one of `parts` in them.
std::size_t lines_with(const ToyRun& run, std::initializer_list<std::string_view> parts) {
    return static_cast<std::size_t>(
        std::count_if(run.tape.events.begin(), run.tape.events.end(), [&](const std::string& l) {
            return std::all_of(parts.begin(), parts.end(), [&](std::string_view p) {
                return l.find(p) != std::string::npos;
            });
        }));
}

void test_loots_what_the_rules_want() {
    ToyWorld world(hall(), {60, 150});
    const auto orb = world.add_item({300, 100}, "Chaos Orb");
    const auto scroll = world.add_item({400, 200}, "Scroll of Wisdom");
    const auto rare = world.add_monster({600, 150}, kRarityRare, 300);
    world.monster(rare)->drop = "Exalted Orb";
    ToyRun run(world);
    run.cfg.loot = true;
    run.cfg.loot_rules.push_back({"*Orb*", "", kRarityNormal, 10.0f});
    Seen seen;
    const bool done = explore(run, seen, 120.0f);
    check_explored("loot", done, run, seen);
    check(world.was_picked_up(orb), "loot: the orb on the ground");
    check(!world.was_picked_up(scroll), "loot: not what no rule wants");
    check(world.was_killed(rare) && world.picked_up.size() == 2, "loot: what the rare dropped");
    check(world.count('i') == 2, "loot: one click an item");
    // What the parts did, as events (events() is the run's tape).
    check(lines_with(run, {R"("ev":"interact")", R"("what":"try")", R"("on":"item")"}) == 2 &&
              lines_with(run, {R"("ev":"interact")", R"("what":"took")", R"("on":"item")"}) == 2,
          "loot: each click and its pickup an interact event");
    check(lines_with(run, {R"("ev":"explore")", R"("what":"start")"}) == 1 &&
              lines_with(run, {R"("ev":"explore")", R"("what":"end")", R"("why":"explored")"}) == 1,
          "loot: exploring started and ended as explore events");
    check(lines_with(run, {R"("ev":"combat")", R"("what":"attack")"}) > 0,
          "loot: the attacks as combat events");
}

void test_opens_chests() {
    ToyWorld world(hall(), {60, 150});
    const auto chest = world.add_chest({300, 100}, MapPoiKind::Chest, {"Chaos Orb"});
    const auto left = world.add_chest({500, 200}, MapPoiKind::Strongbox);
    ToyRun run(world);
    run.cfg.loot = true;
    run.cfg.loot_rules.push_back({"*Orb*", "", kRarityNormal, 10.0f});
    run.cfg.activate[static_cast<std::size_t>(MapPoiKind::Chest)] = {ActivatePolicy::On, 5.0f, 0};
    Seen seen;
    const bool done = explore(run, seen, 120.0f);
    check_explored("chest", done, run, seen);
    check(world.was_opened(chest), "chest: opened");
    check(!world.was_opened(left), "chest: not a kind that is Off");
    check(world.picked_up.size() == 1, "chest: what it held is picked up");
}

// A unique that starts on top of the player, hits hard and is slower than
// the player walks: fought, fled from below flee_health, and lived through.
void test_flees_and_lives() {
    ToyWorld world(ToyWorld::room(1200, 900), {400, 450});
    const auto unique = world.add_monster({404, 450}, kRarityUnique, 3000);
    world.monster(unique)->aggro = 150.0f;
    world.monster(unique)->speed = 30.0f;
    world.monster(unique)->hit = 300.0f;
    world.regen = 60.0f;
    ToyRun run(world);
    Seen seen;
    const bool done = explore(run, seen, 240.0f);
    check(done && run.frame.explore.done, "flee: the area is explored in the end");
    check(seen.mode(PilotMode::Attack), "flee: fights first");
    check(seen.mode(PilotMode::Leave), "flee: flees when health is low");
    check(world.lowest_life > 0, "flee: lives");
    check(world.lowest_life < static_cast<int>(run.cfg.flee_health * 1000.0f) + 150,
          "flee: not before health is low");
    check(world.dropped_casts == 0, "flee: no cast during a swing");
}

void test_goes_to_and_stays() {
    ToyWorld world(hall(), {60, 150});
    ToyRun run(world);
    AutoPlayCommands go;
    go.go_to = GridPoint{700, 200};
    run.tick(go);
    const bool there = run.until(
        [&] { return run.frame.explore.note == "at the destination"; }, 60.0f);
    check(there && dist(world.pos(), {700, 200}) <= 10.0f, "go to: gets there");
    check(run.auto_play().on(), "go to: stays on there");
    run.until([] { return false; }, 2.0f);
    check(run.auto_play().on() && dist(world.pos(), {700, 200}) <= 10.0f, "go to: stays there");
    AutoPlayCommands off;
    off.toggle = true;
    run.tick(off);
    const auto after = world.calls.size();
    run.until([] { return false; }, 1.0f);
    check(!run.auto_play().on() && world.calls.size() == after, "go to: toggled off, nothing more");
}

// While the player is in control, or the game paused, nothing is handed over.
void test_holds() {
    ToyWorld world(hall(), {60, 150});
    world.add_monster({200, 150}, kRarityRare, 600);
    ToyRun run(world);
    AutoPlayCommands on;
    on.toggle = true;
    run.tick(on);
    run.until([&] { return world.count('m') > 3; }, 10.0f);
    const auto calls = world.calls.size();
    for (int i = 0; i < 60; ++i) {
        run.tick({}, i < 30 ? PilotHold::Manual : PilotHold::Paused);
    }
    check(world.calls.size() == calls, "hold: no calls while held");
    check(run.frame.pilot.mode == PilotMode::Paused && run.auto_play().on(),
          "hold: on, and says why it waits");
    const bool again = run.until([&] { return world.calls.size() > calls; }, 2.0f);
    check(again, "hold: plays on after it");
}

// The lines a reload takes from the event log (EventLog::take_resume): the
// area's, from its "area" line on.
std::vector<std::string> area_lines(const ToyTape& tape) {
    std::size_t from = tape.events.size();
    for (std::size_t i = 0; i < tape.events.size(); ++i) {
        if (tape.events[i].find(R"("ev":"area")") != std::string::npos) {
            from = i;
        }
    }
    return {tape.events.begin() + static_cast<std::ptrdiff_t>(from), tape.events.end()};
}

// A reload goes on where the last overlay left off: a new Core, from the
// event log, in the same world.
void test_goes_on_after_a_reload() {
    {
        ToyWorld world(two_halls(), {60, 60});
        ToyTape tape;
        int covered = 0;
        {
            ToyRun run(world, &tape);
            AutoPlayCommands on;
            on.toggle = true;
            run.tick(on);
            run.until([] { return false; }, 5.0f);
            covered = run.frame.explore.covered;
            check(run.auto_play().on() && covered > 0, "reload: explored some first");
        }
        ToyRun again(world, &tape);
        again.core.resume_from(area_lines(tape));
        again.until([] { return false; }, 0.5f);
        check(again.auto_play().on() && again.frame.explore.covered >= covered,
              "reload: exploring again, with what was seen");
        Seen seen;
        const bool done = again.until(
            [&] {
                seen.note(again.frame);
                return !again.auto_play().on();
            },
            120.0f);
        check_explored("reload", done, again, seen);
    }
    {
        // A monster given up stays given up.
        ToyWorld world(hall(), {60, 150});
        const auto tough = world.add_monster({300, 150}, kRarityRare, 500);
        world.monster(tough)->resist = 0.9f;
        ToyTape tape;
        {
            ToyRun run(world, &tape);
            run.explore(0.0f);
            run.until(
                [&] {
                    const auto* m = run.core.auto_play().memory().find(
                        TaskKey{TaskKind::Kill, tough, {}});
                    return m != nullptr && m->gave_up != nullptr;
                },
                120.0f);
        }
        const auto casts = world.count('c');
        ToyRun again(world, &tape);
        again.core.resume_from(area_lines(tape));
        again.tick();
        const auto* m = again.core.auto_play().memory().find(TaskKey{TaskKind::Kill, tough, {}});
        check(m != nullptr && m->gave_up != nullptr, "reload: what was given up is remembered");
        again.until([&] { return !again.auto_play().on(); }, 60.0f);
        check(world.count('c') - casts <= 2, "reload: and not fought again");
    }
}

// Every change of what auto-play goes with is in the event log, whole: the
// task, why, what else was on offer and what was not wanted.
void test_logs_its_decisions() {
    const auto dir = std::filesystem::temp_directory_path() / "poe-re-decisions";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    ToyWorld world(hall(), {60, 150});
    const auto rare = world.add_monster({300, 100}, kRarityRare, 600);
    const auto tough = world.add_monster({500, 150}, kRarityRare, 500);
    world.monster(tough)->resist = 0.9f;
    {
        EventLog log;
        log.start(dir, LogProcess{11, 11});
        ToyRun run(world, &log);
        run.explore(120.0f);
        log.stop();
    }
    std::vector<JsonLine> decisions;
    bool all_parse = true;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        std::ifstream in(entry.path(), std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            if (line.find(R"("ev":"decision")") == std::string::npos) {
                continue;
            }
            auto parsed = JsonLine::parse(line);
            all_parse = all_parse && parsed.has_value();
            if (parsed) {
                decisions.push_back(std::move(*parsed));
            }
        }
    }
    std::filesystem::remove_all(dir, ec);
    check(all_parse && decisions.size() >= 3, "decisions: logged, each a JSON line");
    const auto with = [&](const char* key, const std::string& text) {
        return std::count_if(decisions.begin(), decisions.end(), [&](const JsonLine& l) {
            return l.str(key).value_or("").find(text) != std::string::npos;
        });
    };
    const auto raw_with = [&](const char* key, const std::string& text) {
        return std::count_if(decisions.begin(), decisions.end(), [&](const JsonLine& l) {
            return l.text(key).find(text) != std::string::npos;
        });
    };
    check(raw_with("chosen", "\"kind\":\"kill\"") >= 2 &&
              raw_with("chosen", "#" + std::to_string(rare)) >= 1,
          "decisions: the kills, by monster");
    check(raw_with("chosen", "\"kind\":\"explore\"") >= 1 && with("why", "best") >= 1,
          "decisions: exploring, and why");
    check(raw_with("tasks", "\"kind\":\"explore\"") == static_cast<long>(decisions.size()),
          "decisions: what else was on offer");
    check(raw_with("not", kGaveUpBudget) >= 1, "decisions: what was not wanted, and why not");
    check(with("did", "cast") + with("did", "move") + with("did", "wait") ==
              static_cast<long>(decisions.size()),
          "decisions: what was handed to the game");
}

#ifdef POE_LAYOUTS_DIR
// The layouts exported from the game (tools/poe_mem.py export-layout).
void test_explores_layouts() {
    for (const char* name : {"prison-a1", "cavern-of-wrath-a1", "beacon-a6",
                             "ruined-square-a5", "live"}) {
        const auto layout = ToyWorld::layout(std::string(POE_LAYOUTS_DIR "/") + name);
        check(layout.has_value(), std::string(name) + ": the layout reads");
        if (!layout) {
            continue;
        }
        ToyWorld world(layout->walk, layout->start);
        ToyRun run(world);
        Seen seen;
        const bool done = explore(run, seen, 900.0f);
        check_explored(name, done, run, seen);
        std::printf("%-20s %5.0f s  %6.0f cells walked  %4d cover cells\n", name,
                    static_cast<double>(world.seconds()), world.walked,
                    run.frame.explore.covered);
    }
}
#endif

}  // namespace

void test_auto_play() {
    test_explores();
    test_rounds_a_corner();
    test_kills_by_the_rules();
    test_gives_up_what_takes_too_long();
    test_careful_does_not_give_up_early();
    test_defends_itself_against_what_is_not_worth_killing();
    test_loots_what_the_rules_want();
    test_opens_chests();
    test_flees_and_lives();
    test_goes_to_and_stays();
    test_holds();
    test_goes_on_after_a_reload();
    test_logs_its_decisions();
#ifdef POE_LAYOUTS_DIR
    test_explores_layouts();
#endif
}
