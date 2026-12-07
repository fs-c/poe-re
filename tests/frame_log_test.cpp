#include "base/json_line.hpp"
#include "sim/frame_log.hpp"
#include "test.hpp"
#include "toy_world.hpp"

#include <chrono>
#include <string>
#include <vector>

// Frames (sim/frame_log.hpp): what is written of auto-play's ticks reads back
// as the ticks were, and is enough to play them again.

using namespace poe;
using namespace poe::sim;

namespace {

// A hall with something of everything a frame carries.
struct Scene {
    ToyWorld world{ToyWorld::room(900, 300), {60, 150}};
    std::int32_t rare = 0;

    Scene() {
        world.add_item({300, 100}, "Chaos Orb");
        world.add_chest({450, 200}, MapPoiKind::Chest, {"Exalted Orb"});
        rare = world.add_monster({600, 150}, kRarityRare, 300);
        world.monster(rare)->drop = "Divine Orb";
        const auto pack = world.add_monster({640, 170}, kRarityMagic, 200);
        world.monster(pack)->aggro = 120.0f;
        world.monster(pack)->speed = 20.0f;
        world.monster(pack)->hit = 40.0f;
    }

    static void configure(ToyRun& run) {
        run.cfg.loot = true;
        run.cfg.loot_rules.push_back({"*Orb*", "", kRarityNormal, 10.0f});
        run.cfg.activate[static_cast<std::size_t>(MapPoiKind::Chest)] = {ActivatePolicy::On,
                                                                         5.0f, 0};
    }
};

bool same(const ActivitySnapshot& a, const ActivitySnapshot& b) {
    if (a.valid != b.valid || a.incomplete != b.incomplete || a.player_id != b.player_id ||
        a.pos != b.pos || a.near_range != b.near_range ||
        a.monsters.size() != b.monsters.size() ||
        a.ground_items.size() != b.ground_items.size() || a.pois.size() != b.pois.size() ||
        a.doors.size() != b.doors.size() || (a.walk == nullptr) != (b.walk == nullptr)) {
        return false;
    }
    for (std::size_t i = 0; i < a.monsters.size(); ++i) {
        const auto& x = a.monsters[i];
        const auto& y = b.monsters[i];
        if (x.id != y.id || x.at != y.at || x.rarity != y.rarity || x.life != y.life ||
            x.life_max != y.life_max || x.asleep != y.asleep) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a.ground_items.size(); ++i) {
        const auto& x = a.ground_items[i];
        const auto& y = b.ground_items[i];
        if (x.id != y.id || x.at != y.at || x.name != y.name || x.rarity != y.rarity ||
            x.path != y.path) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a.pois.size(); ++i) {
        const auto& x = a.pois[i];
        const auto& y = b.pois[i];
        if (x.id != y.id || x.at != y.at || x.kind != y.kind || x.icon != y.icon ||
            x.state() != y.state()) {
            return false;
        }
    }
    return a.walk == nullptr ||
           (a.walk->width == b.walk->width && a.walk->height == b.walk->height &&
            a.walk->min_walk == b.walk->min_walk && a.walk->packed == b.walk->packed);
}

bool same(const SkillsSnapshot& a, const SkillsSnapshot& b) {
    if ((a.current_action != 0) != (b.current_action != 0) ||
        a.current_skill_id != b.current_skill_id || a.using_skill != b.using_skill ||
        a.anim_elapsed != b.anim_elapsed || a.anim_duration != b.anim_duration ||
        a.player_stats.values != b.player_stats.values || a.skills.size() != b.skills.size() ||
        a.move_key() != b.move_key()) {
        return false;
    }
    for (std::size_t i = 0; i < a.skills.size(); ++i) {
        const auto& x = a.skills[i];
        const auto& y = b.skills[i];
        if (x.id != y.id || x.key != y.key || x.id_name != y.id_name || x.name != y.name ||
            x.ready() != y.ready() || x.travel != y.travel || x.blink != y.blink ||
            x.cooldown_base != y.cooldown_base || x.stats.values != y.stats.values) {
            return false;
        }
    }
    return true;
}

bool same(const LifeSnapshot& a, const LifeSnapshot& b) {
    return a.ehp_current() == b.ehp_current() &&
           a.ehp_unreserved_max() == b.ehp_unreserved_max() && a.mana.current == b.mana.current;
}

// Every tick of a run that fights, loots and opens a chest reads back as it
// was given to auto-play, with the calls it made.
void test_reads_back() {
    Scene scene;
    ToyWorld& world = scene.world;
    ToyTape tape;
    ToyRun run(world, &tape);
    Scene::configure(run);
    FrameReader reader = tape.reader();

    int ticks = 0;
    int read = 0;
    int idle = 0;
    int keys = 0;
    bool all_same = true;
    bool calls_same = true;
    bool numbered = true;
    ToyWorld::Clock::time_point first_now{};
    AutoPlayCommands on;
    on.toggle = true;
    for (bool first = true; first || (run.auto_play().on() && world.seconds() < 120.0f);
         first = false) {
        // The tick as auto-play is about to be given it.
        const ActivitySnapshot activity = world.activity();
        const SkillsSnapshot skills = world.skills();
        const LifeSnapshot life = world.life();
        const auto now = world.now();
        const std::size_t calls_before = world.calls.size();
        const std::size_t lines_before = tape.lines.size();
        run.tick(first ? on : AutoPlayCommands{});
        ++ticks;
        if (tape.lines.size() == lines_before) {
            continue;
        }
        const auto line = JsonLine::parse(tape.lines.back());
        if (!line || reader.read(*line) != FrameReader::Read::Frame) {
            all_same = false;
            continue;
        }
        const Frame& f = reader.frame();
        ++read;
        idle += static_cast<int>(f.idle.size());
        keys += f.key ? 1 : 0;
        numbered = numbered && f.n == ticks - 1;
        if (read == 1) {
            first_now = now;
        }
        all_same = all_same && same(f.activity, activity) && f.skills &&
                   same(*f.skills, skills) && f.life && same(*f.life, life) &&
                   std::chrono::microseconds(f.us) ==
                       std::chrono::duration_cast<std::chrono::microseconds>(now - first_now);
        // What it handed the world this tick.
        std::vector<ControlCall> made;
        for (std::size_t i = calls_before; i < world.calls.size(); ++i) {
            const auto& c = world.calls[i];
            made.push_back({c.what == 'c'   ? ControlCall::What::Cast
                            : c.what == 'm' ? ControlCall::What::Move
                                            : ControlCall::What::Interact,
                            c.what == 'i' ? c.entity : f.calls.size() > made.size()
                                                           ? f.calls[made.size()].arg
                                                           : 0,
                            c.at});
        }
        calls_same = calls_same && made == f.calls;
    }
    check(!run.auto_play().on() && world.was_killed(scene.rare) && world.picked_up.size() == 3 &&
              world.opened.size() == 1,
          "frames: the run fights, loots and opens");
    check(read > 100 && all_same, "frames: each reads back as the tick was");
    check(calls_same, "frames: with the calls made");
    check(numbered && read + idle == ticks, "frames: every tick is counted, written or idle");
    check(keys == 1, "frames: one key frame");
    std::size_t bytes = 0;
    for (const auto& l : tape.lines) {
        bytes += l.size() + 1;
    }
    std::printf("frames           %d ticks, %d written, %zu bytes (%.0f a second)\n", ticks, read,
                bytes, static_cast<double>(bytes) / static_cast<double>(world.seconds()));
}

// Auto-play given a run's frames again makes the same calls: a frame is all
// that goes into a tick.
void test_plays_again() {
    Scene scene;
    ToyTape tape;
    {
        ToyRun run(scene.world, &tape);
        Scene::configure(run);
        run.explore(120.0f);
    }
    FrameReader reader = tape.reader();
    AutoPlay again(Planning::NextTick);
    int differ = 0;
    int calls = 0;
    int ticks = 0;
    Frame before;
    for (const auto& text : tape.lines) {
        const auto line = JsonLine::parse(text);
        if (!line) {
            ++differ;
            continue;
        }
        before = reader.frame();
        if (reader.read(*line) != FrameReader::Read::Frame) {
            ++differ;
            continue;
        }
        const Frame& f = reader.frame();
        // The ticks not written: as the frame before, a little later.
        for (const auto us : f.idle) {
            RecordingControls none;
            again.tick(before.cfg, {}, before.activity,
                       before.skills ? &*before.skills : nullptr,
                       before.life ? &*before.life : nullptr, none, Frame::time_of(us),
                       before.hold);
            differ += none.calls.empty() ? 0 : 1;
            ++ticks;
        }
        RecordingControls made;
        again.tick(f.cfg, f.commands, f.activity, f.skills ? &*f.skills : nullptr,
                   f.life ? &*f.life : nullptr, made, f.now(), f.hold);
        differ += made.calls == f.calls ? 0 : 1;
        calls += static_cast<int>(f.calls.size());
        ++ticks;
        if (again.on() != f.on) {
            ++differ;
        }
    }
    check(calls > 50 && differ == 0,
          "frames: played again, the same calls (" + std::to_string(differ) + " of " +
              std::to_string(ticks) + " ticks differ)");
}

void test_refuses_what_it_cannot_read() {
    Scene scene;
    ToyTape tape;
    ToyRun run(scene.world, &tape);
    AutoPlayCommands on;
    on.toggle = true;
    run.tick(on);
    run.until([&] { return tape.lines.size() >= 5; }, 10.0f);
    check(tape.lines.size() >= 5, "frames: a few written");
    if (tape.lines.size() < 5) {
        return;
    }
    // Without its key frame a frame says only what changed.
    FrameReader late = tape.reader();
    check(late.read(*JsonLine::parse(tape.lines[2])) == FrameReader::Read::Skipped,
          "frames: one without its key frame is skipped");
    check(late.read(*JsonLine::parse(tape.lines[0])) == FrameReader::Read::Frame &&
              late.read(*JsonLine::parse(tape.lines[1])) == FrameReader::Read::Frame,
          "frames: read from a key frame on");
    // Another version is not read in part.
    std::string other = tape.lines[1];
    const auto v = other.find("\"v\":1");
    check(v != std::string::npos, "frames: say their version");
    if (v != std::string::npos) {
        other.replace(v, 5, "\"v\":9");
        check(late.read(*JsonLine::parse(other)) == FrameReader::Read::Bad &&
                  late.error().find("version") != std::string::npos,
              "frames: one of another version is refused");
        check(late.read(*JsonLine::parse(tape.lines[2])) == FrameReader::Read::Skipped,
              "frames: and those after it, until a key frame");
    }
    // A config without one of its fields is not filled in with nothing.
    std::string partial = tape.lines[0];
    const auto careful = partial.find("\"careful\":");
    check(careful != std::string::npos, "frames: the key frame has the config");
    if (careful != std::string::npos) {
        const auto comma = partial.find(',', careful);
        partial.erase(careful, comma - careful + 1);
        FrameReader fresh = tape.reader();
        check(fresh.read(*JsonLine::parse(partial)) == FrameReader::Read::Bad,
              "frames: a config short of a field is refused");
    }
}

// Auto-play off: nothing is written; on again, a key frame.
void test_writes_while_on() {
    Scene scene;
    ToyTape tape;
    ToyRun run(scene.world, &tape);
    run.until([] { return false; }, 1.0f);
    check(tape.lines.empty(), "frames: none while auto-play is off");
    AutoPlayCommands toggle;
    toggle.toggle = true;
    run.tick(toggle);
    run.until([] { return false; }, 1.0f);
    run.tick(toggle);
    const auto after_off = tape.lines.size();
    run.until([] { return false; }, 1.0f);
    check(after_off > 1 && tape.lines.size() == after_off, "frames: none once it is off again");
    run.tick(toggle);
    check(tape.lines.size() == after_off + 1 &&
              JsonLine::parse(tape.lines.back())->boolean("key").value_or(false),
          "frames: on again, a key frame");
    run.tick(toggle);

    // Standing at a destination nothing changes: those ticks are counted,
    // not written.
    AutoPlayCommands go;
    go.go_to = scene.world.pos();
    run.tick(go);
    run.until([] { return false; }, 1.0f);
    const auto standing = tape.lines.size();
    run.until([] { return false; }, 5.0f);
    const auto written = tape.lines.size() - standing;
    std::int64_t idle = 0;
    for (std::size_t i = standing; i < tape.lines.size(); ++i) {
        idle += static_cast<std::int64_t>(
            JsonLine::parse(tape.lines[i])->integers("idle").value_or(std::vector<std::int64_t>{}).size());
    }
    check(written <= 4 && idle >= 120, "frames: ticks on which nothing changes are only counted");
}

// What a frame costs the tick, in a crowded area: printed, the game waits
// for the tick.
void time_a_crowded_area() {
    ToyWorld world(ToyWorld::room(700, 700), {350, 350});
    for (int i = 0; i < 300; ++i) {
        world.add_monster({120 + (i % 20) * 22, 120 + (i / 20) * 30}, kRarityNormal, 100);
    }
    for (int i = 0; i < 500; ++i) {
        world.add_item({110 + (i % 25) * 18, 110 + (i / 25) * 22}, "Scroll of Wisdom");
    }
    for (int i = 0; i < 40; ++i) {
        world.add_chest({130 + (i % 8) * 60, 130 + (i / 8) * 90});
    }
    FrameWriter writer;
    AutoPlayConfig cfg;
    const std::vector<ControlCall> none;
    std::size_t bytes = 0;
    const int ticks = 600;
    const auto from = std::chrono::steady_clock::now();
    for (int i = 0; i < ticks; ++i) {
        // The player walks; nothing else changes.
        world.place({350 + i % 50, 350});
        Event e;
        const auto written =
            writer.write(e, FrameTick{cfg, {}, PilotHold::None, world.activity(), &world.skills(),
                                      &world.life(), world.now(), none, true, PilotMode::Route});
        if (written.frame) {
            bytes += std::move(e).finish().size();
        }
        world.step();
    }
    const double us = std::chrono::duration<double, std::micro>(
                          std::chrono::steady_clock::now() - from)
                          .count() /
                      ticks;
    std::printf("frames           %.0f us a tick with 300 monsters, 500 items, 40 POIs "
                "(%zu bytes a tick)\n",
                us, bytes / ticks);
}

}  // namespace

void test_frame_log() {
    time_a_crowded_area();
    test_reads_back();
    test_plays_again();
    test_refuses_what_it_cannot_read();
    test_writes_while_on();
}
