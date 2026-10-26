#include "sim/activate.hpp"
#include "sim/config.hpp"
#include "sim/door.hpp"
#include "sim/flask_auto.hpp"
#include "sim/keep_up.hpp"
#include "sim/loot.hpp"
#include "sim/skill_auto.hpp"
#include "test.hpp"

#include "game/offsets.hpp"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

using namespace poe;
using namespace poe::sim;

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

Clock::time_point t0() {
    return Clock::time_point{} + std::chrono::hours(1);
}

// ---- KeepUp -------------------------------------------------------------

void test_keep_up() {
    std::mt19937 rng(1);
    {
        KeepUp k;
        auto t = t0();
        check(!k.tick({}, false, 0.0f, false, rng, t), "keep up: waits while not allowed");
        check(k.tick({}, true, 0.0f, false, rng, t), "keep up: casts an unseen effect");
        // The effect shows, then runs out: cast again as it drops.
        t += milliseconds(100);
        check(!k.tick({true, 5.0f, 1}, true, 0.0f, false, rng, t), "keep up: holds while up");
        t += milliseconds(4900);
        check(!k.tick({true, 0.1f, 1}, true, 0.0f, false, rng, t),
              "keep up: no early cast without jitter");
        t += milliseconds(100);
        check(k.tick({}, true, 0.0f, false, rng, t), "keep up: casts as it drops");
    }
    {
        // A cast whose effect never shows is repeated after kConfirm.
        KeepUp k;
        auto t = t0();
        check(k.tick({}, true, 0.0f, false, rng, t), "confirm: first cast");
        t += milliseconds(300);
        check(!k.tick({}, true, 0.0f, false, rng, t), "confirm: waits for the effect");
        t += KeepUp::kConfirm;
        check(k.tick({}, true, 0.0f, false, rng, t), "confirm: casts again");
    }
    {
        // Latched: a skill with no effect is cast again when its cooldown ends,
        // not every kConfirm.
        KeepUp k;
        auto t = t0();
        check(k.tick({}, true, 0.0f, true, rng, t), "latch: first cast");
        t += std::chrono::seconds(2);
        check(!k.tick({}, true, 0.0f, true, rng, t), "latch: no cooldown seen, no recast");
        KeepUp::State cooling{};
        cooling.cooling_down = true;
        check(!k.tick(cooling, false, 0.0f, true, rng, t), "latch: cooldown");
        t += std::chrono::seconds(2);
        check(k.tick({}, true, 0.0f, true, rng, t), "latch: cast when the cooldown ends");
    }
    {
        // Two casts are never closer than kRecastPad.
        KeepUp k;
        auto t = t0();
        check(k.tick({}, true, 0.0f, false, rng, t), "pad: cast");
        t += milliseconds(800);
        check(k.tick({}, true, 0.0f, false, rng, t), "pad: recast after confirm");
        check(!k.tick({}, true, 0.0f, false, rng, t + milliseconds(10)),
              "pad: not again within the pad");
    }
    {
        // With jitter, some recasts go out before the effect ends.
        int early = 0;
        for (int i = 0; i < 50; ++i) {
            KeepUp k;
            auto t = t0();
            k.tick({}, true, 0.3f, false, rng, t);
            for (float left = 4.0f; left > 0.0f; left -= 0.05f) {
                t += milliseconds(50);
                if (k.tick({true, left, 7}, true, 0.3f, false, rng, t)) {
                    ++early;
                    break;
                }
            }
        }
        check(early > 5 && early < 45, "jitter: about half recast early (" +
                                            std::to_string(early) + "/50)");
    }
}

// ---- Flasks -------------------------------------------------------------

FlaskSlotSnapshot flask(int index, const char* base, int charges = 60) {
    FlaskSlotSnapshot s;
    s.index = index;
    s.occupied = true;
    s.name = base;
    s.base_name = base;
    s.charges = charges;
    s.charges_max = 60;
    s.per_use = 20;
    return s;
}

LifeSnapshot life_at(float fraction) {
    LifeSnapshot l;
    l.address = 1;
    l.life.max = 1000;
    l.life.current = static_cast<std::int32_t>(1000 * fraction);
    l.mana.max = 500;
    l.mana.current = 500;
    return l;
}

void test_flasks() {
    std::array<const char*, kFlaskSlots> why{};
    {
        check(default_flask_rule(flask(0, "Divine Life Flask")).mode == FlaskMode::OnLowLife,
              "flask defaults: life");
        check(default_flask_rule(flask(0, "Eternal Mana Flask")).mode == FlaskMode::OnLowMana,
              "flask defaults: mana");
        check(default_flask_rule(flask(0, "Quicksilver Flask")).mode == FlaskMode::KeepUp,
              "flask defaults: utility");
    }
    {
        // Two Quicksilvers are one flask: one use at a time, from the first
        // slot that can pay.
        FlaskBarSnapshot bar;
        for (int i = 0; i < kFlaskSlots; ++i) {
            bar.slots[static_cast<std::size_t>(i)].index = i;
        }
        bar.slots[1] = flask(1, "Quicksilver Flask", 10);
        bar.slots[3] = flask(3, "Quicksilver Flask");
        Config cfg;
        cfg.jitter_s = 0.0f;  // recast exactly as the effect drops
        cfg.flasks.push_back({"Quicksilver Flask", FlaskMode::KeepUp, 0.5f, 1.0f, false});
        FlaskAutomator a;
        const auto used = a.tick(cfg, bar, nullptr, false, t0(), why);
        check(used.size() == 1 && used[0] == 3, "same flask: one use, from the slot that pays");
        check(why[1] == why[3], "same flask: one status");
        // Its effect is up on both: nothing until it ends.
        for (auto* s : {&bar.slots[1], &bar.slots[3]}) {
            s->effect_active = true;
            s->effect_remaining = 4.0f;
            s->effect_buff = 9;
        }
        check(a.tick(cfg, bar, nullptr, false, t0() + milliseconds(100), why).empty(),
              "same flask: held while up");
        cfg.flasks[0].near_enemies = true;
        for (auto* s : {&bar.slots[1], &bar.slots[3]}) {
            s->effect_active = false;
        }
        check(a.tick(cfg, bar, nullptr, false, t0() + std::chrono::seconds(5), why).empty(),
              "keep up: waits for enemies");
        check(a.tick(cfg, bar, nullptr, true, t0() + std::chrono::seconds(5), why).size() == 1,
              "keep up: goes with enemies near");
    }
    {
        FlaskBarSnapshot bar;
        for (int i = 0; i < kFlaskSlots; ++i) {
            bar.slots[static_cast<std::size_t>(i)].index = i;
        }
        bar.slots[0] = flask(0, "Divine Life Flask");
        Config cfg;
        FlaskAutomator a;
        auto high = life_at(0.9f);
        auto low = life_at(0.3f);
        check(a.tick(cfg, bar, &high, true, t0(), why).empty(), "low life: not above");
        check(a.tick(cfg, bar, &low, true, t0(), why).size() == 1, "low life: below");
        check(a.tick(cfg, bar, &low, true, t0() + milliseconds(500), why).empty(),
              "low life: retrigger wait");
        check(a.tick(cfg, bar, &low, true, t0() + milliseconds(1100), why).size() == 1,
              "low life: again after the retrigger");
        bar.slots[0].effect_active = true;
        check(a.tick(cfg, bar, &low, true, t0() + std::chrono::seconds(5), why).empty(),
              "low life: not while its effect is up");
        cfg.flasks.push_back({"Divine Life Flask", FlaskMode::Off});
        bar.slots[0].effect_active = false;
        check(a.tick(cfg, bar, &low, true, t0() + std::chrono::seconds(9), why).empty(),
              "off: never");
    }
}

// ---- Skills -------------------------------------------------------------

SkillSnapshot skill(const char* id, std::int16_t skill_id) {
    SkillSnapshot s;
    s.address = static_cast<std::uintptr_t>(0x1000 + skill_id * 0x10);
    s.control = 1;
    s.id = skill_id;
    s.key = static_cast<std::uint16_t>(skill_id);
    s.id_name = id;
    s.name = id;
    s.granted = true;
    return s;
}

const char* why_of(const std::vector<SkillStatus>& why, const char* id) {
    for (const auto& w : why) {
        if (w.id == id) {
            return w.why;
        }
    }
    return "";
}

void test_skills() {
    ActivitySnapshot near;
    near.valid = true;
    near.near_range = 40;
    Monster m;
    m.id = 5;
    m.at = {10, 0};
    near.monsters.push_back(m);
    const ActivitySnapshot empty{};
    std::vector<SkillStatus> why;
    {
        SkillsSnapshot skills;
        skills.skills.push_back(skill("Shout", 10));
        Config cfg;
        cfg.skills.push_back({"Shout", SkillMode::OnInterval, 2.0f, true, true});
        SkillAutomator a;
        check(a.tick(cfg, skills, empty, nullptr, t0(), why).empty(), "interval: waits for enemies");
        check(a.tick(cfg, skills, near, nullptr, t0(), why).size() == 1, "interval: casts");
        check(a.tick(cfg, skills, near, nullptr, t0() + std::chrono::seconds(1), why).empty(),
              "interval: not before the interval");
        check(a.tick(cfg, skills, near, nullptr, t0() + std::chrono::seconds(2), why).size() == 1,
              "interval: again after it");
        skills.skills[0].suppressed = true;
        check(a.tick(cfg, skills, near, nullptr, t0() + std::chrono::seconds(9), why).empty() &&
                  std::string(why_of(why, "Shout")) == "suppressed",
              "suppressed: not cast");
        skills.skills[0].suppressed = false;
        skills.using_skill = true;
        check(a.tick(cfg, skills, near, nullptr, t0() + std::chrono::seconds(12), why).empty(),
              "wait for animation");
    }
    {
        // A toggle aura goes on while off and is left alone while on, enemies
        // or not.
        SkillsSnapshot skills;
        skills.skills.push_back(skill("Grace", 20));
        skills.skills[0].aura = true;
        Config cfg;
        cfg.skills.push_back({"Grace", SkillMode::KeepUp});
        SkillAutomator a;
        check(a.tick(cfg, skills, empty, nullptr, t0(), why).size() == 1, "aura: on");
        skills.skills[0].effect_active = true;
        check(a.tick(cfg, skills, empty, nullptr, t0() + std::chrono::seconds(3), why).empty(),
              "aura: left on");
    }
    {
        // A warcry is cast again once its exerts are spent.
        SkillsSnapshot skills;
        skills.skills.push_back(skill("Rallying", 30));
        skills.skills[0].warcry = true;
        Config cfg;
        cfg.skills.push_back({"Rallying", SkillMode::KeepUp});
        SkillAutomator a;
        check(a.tick(cfg, skills, near, nullptr, t0(), why).size() == 1, "warcry: cast");
        skills.skills[0].effect_charges = 4;
        skills.skills[0].effect_active = true;
        check(a.tick(cfg, skills, near, nullptr, t0() + std::chrono::seconds(1), why).empty(),
              "warcry: held while exerts remain");
        skills.skills[0].effect_charges = 0;
        check(a.tick(cfg, skills, near, nullptr, t0() + std::chrono::seconds(2), why).size() == 1,
              "warcry: again once spent");
    }
    {
        // A fall in life casts an OnDamage skill, once.
        SkillsSnapshot skills;
        skills.skills.push_back(skill("Molten", 40));
        Config cfg;
        cfg.skills.push_back({"Molten", SkillMode::OnDamage});
        SkillAutomator a;
        auto full = life_at(1.0f);
        auto hit = life_at(0.8f);
        check(a.tick(cfg, skills, empty, &full, t0(), why).empty(), "damage: none yet");
        check(a.tick(cfg, skills, empty, &hit, t0() + milliseconds(100), why).size() == 1,
              "damage: cast on a hit");
        check(a.tick(cfg, skills, empty, &hit, t0() + milliseconds(600), why).empty(),
              "damage: not again without a hit");
    }
}

// ---- Config and loot ----------------------------------------------------

void test_config_and_loot() {
    Config cfg;
    cfg.near_range = 1000;
    cfg.flasks.push_back({"", FlaskMode::KeepUp});
    cfg.skills.push_back({"Shout", static_cast<SkillMode>(99)});
    cfg.auto_play.danger_space = 0.5f;
    cfg.auto_play.danger_leave = 0.1f;
    sanitize(cfg);
    check(cfg.near_range == kNearRange.max, "sanitize: clamps");
    check(cfg.flasks.empty(), "sanitize: drops rules without a key");
    check(cfg.skills.size() == 1 && cfg.skills[0].mode == SkillMode::Off,
          "sanitize: unknown mode is off");
    check(cfg.auto_play.danger_leave >= cfg.auto_play.danger_space,
          "sanitize: leave at or above space");

    check(glob_match("*chaos orb*", "Chaos Orb"), "glob: case-insensitive");
    check(glob_match("Ex?lted*", "Exalted Orb"), "glob: ?");
    check(!glob_match("*Divine*", "Chaos Orb"), "glob: no match");
    AutoPlayConfig a;
    a.loot_rules.push_back({"", "*Currency*", kRarityNormal});
    GroundItem orb;
    orb.name = "Chaos Orb";
    orb.path = "Metadata/Items/Currency/CurrencyRerollRare";
    GroundItem armour;
    armour.name = "Holy Chainmail";
    armour.path = "Metadata/Items/Armours/BodyArmours/BodyStrInt7";
    armour.rarity = kRarityMagic;
    check(loot_wanted(a, orb) && !loot_wanted(a, armour), "loot: by path");
    a.loot_rules.push_back({});
    check(!loot_wanted(a, armour), "loot: a new row wants rares and up");
    armour.rarity = kRarityRare;
    check(loot_wanted(a, armour), "loot: a rare");
}

// A Looter clicking one item at 60 cells, the player staying `player_at` for the
// walk. Returns the clicks in `tries` rounds of click, walk end, judgement.
struct LootRun {
    Looter looter;
    AutoPlayConfig cfg;
    ActivitySnapshot activity;
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();

    LootRun() {
        cfg.loot = true;
        cfg.loot_rules.push_back({"", "*Currency*", kRarityNormal});
        GroundItem scroll;
        scroll.id = 7;
        scroll.at = {60, 0};
        scroll.name = "Portal Scroll";
        scroll.path = "Metadata/Items/Currency/CurrencyPortal";
        activity.ground_items.push_back(scroll);
    }

    // The click, the walk taken to be over, then the judgement.
    bool round(GridPoint player_at) {
        using namespace std::chrono_literals;
        const bool clicked = looter.tick(cfg, activity, {0, 0}, false, now).has_value();
        now += 160ms;
        looter.tick(cfg, activity, player_at, false, now);
        now += 640ms;
        return clicked;
    }
};

void test_looter() {
    {
        // Walks cut short far from the item are no failed pickups, and end up
        // leaving the item alone, without stopping the looting.
        LootRun run;
        check(run.round({0, 0}) && run.round({0, 0}) && run.round({0, 0}),
              "looter: a cut short walk is tried again");
        check(!run.round({0, 0}) && !run.looter.stopped(),
              "looter: left alone after three, looting goes on");
    }
    {
        // A walk that ended by the item, which is still there, did fail.
        LootRun run;
        check(run.round({58, 0}) && run.round({58, 0}) && !run.looter.stopped(),
              "looter: one failure goes on");
        run.round({58, 0});
        check(run.looter.stopped(), "looter: two failures stop it");
    }
}

// ---- Doors --------------------------------------------------------------

// A door with a passage of nibble `n` along row y, columns from..to inclusive.
Door make_door(std::int32_t id, int x0, int y0, int x1, int y1, int y, int from,
               int to, std::uint8_t n) {
    Door d;
    d.id = id;
    d.x0 = x0;
    d.y0 = y0;
    d.x1 = x1;
    d.y1 = y1;
    d.at = {(x0 + x1) / 2, (y0 + y1) / 2};
    auto cells = std::make_shared<std::vector<std::uint8_t>>(
        static_cast<std::size_t>(d.row_bytes() * (y1 - y0)));
    for (int x = from; x <= to; ++x) {
        auto& b = (*cells)[static_cast<std::size_t>((y - y0) * d.row_bytes() +
                                                    (x - (x0 & ~1)) / 2)];
        b = (x & 1) != 0 ? static_cast<std::uint8_t>((b & 0x0F) | (n << 4))
                         : static_cast<std::uint8_t>((b & 0xF0) | n);
    }
    d.passage = cells;
    return d;
}

std::shared_ptr<WalkMap> make_walk(int size) {
    auto w = std::make_shared<WalkMap>();
    w->width = size;
    w->height = size;
    w->tile_cols = size / kCellsPerTile;
    w->tile_rows = size / kCellsPerTile;
    w->bytes_per_row = size / 2;
    w->min_walk = 2;
    w->packed.assign(static_cast<std::size_t>(w->bytes_per_row * size), 0);
    return w;
}

void set_nibble(WalkMap& w, int x, int y, std::uint8_t n) {
    auto& b = w.packed[static_cast<std::size_t>(y * w.bytes_per_row + x / 2)];
    b = (x & 1) != 0 ? static_cast<std::uint8_t>((b & 0x0F) | (n << 4))
                     : static_cast<std::uint8_t>((b & 0xF0) | n);
}

void test_doors() {
    // Odd x0 and x1: the first and the last column share a byte with a column
    // outside the rect.
    const Door door = make_door(7, 11, 5, 19, 8, 6, 11, 18, 3);
    check(door.row_bytes() == 5, "door: row bytes from the even-aligned start");
    check(door.nibble(11, 6) == 3 && door.nibble(18, 6) == 3 &&
              door.nibble(14, 6) == 3,
          "door: passage cells");
    check(door.nibble(10, 6) == 0 && door.nibble(19, 6) == 0 &&
              door.nibble(14, 5) == 0 && door.nibble(14, 8) == 0,
          "door: nothing outside the passage");

    auto walk = make_walk(46);
    set_nibble(*walk, 14, 6, 4);
    set_nibble(*walk, 13, 6, 1);
    set_nibble(*walk, 10, 6, 4);
    set_nibble(*walk, 19, 6, 4);
    set_nibble(*walk, 12, 5, 1);
    check(!walk->walkable(12, 6), "door walk: a wall until opened");
    walk->open(door);
    check(walk->walkable(11, 6) && walk->walkable(12, 6) && walk->walkable(18, 6),
          "door walk: opened cells");
    check(walk->nibble(12, 6) == 3 && walk->nibble(13, 6) == 4,
          "door walk: the door's cells are added to the grid's");
    check(walk->nibble(14, 6) == 5, "door walk: a sum is held at 5");
    check(walk->nibble(10, 6) == 4 && walk->nibble(19, 6) == 4 &&
              walk->nibble(12, 5) == 1,
          "door walk: cells outside the passage stay");

    // The route and the opener.
    ActivitySnapshot act;
    act.walk = walk;
    act.doors.push_back(door);
    const std::vector<GridPoint> through = {{4, 6}, {30, 6}};
    const std::vector<GridPoint> beside = {{4, 20}, {30, 20}};
    const std::vector<GridPoint> short_of = {{0, 6}, {8, 6}};
    check(door_ahead(act, through) != nullptr, "door ahead: a leg through it");
    check(door_ahead(act, beside) == nullptr, "door ahead: a leg past it");
    check(door_ahead(act, short_of) == nullptr, "door ahead: a leg short of it");
    act.doors[0].closed = false;
    check(door_ahead(act, through) == nullptr, "door ahead: an open door");
    act.doors[0].closed = true;

    DoorOpener opener;
    auto t = t0();
    auto click = opener.tick(act, through, false, t);
    check(click && click->id == 7, "opener: clicks the door");
    check(!opener.tick(act, through, false, t + milliseconds(100)) &&
              !opener.note().empty(),
          "opener: holds after the click");
    check(!opener.tick(act, through, true, t + milliseconds(2000)) &&
              !opener.note().empty(),
          "opener: holds while walking to it");
    t += milliseconds(2000);
    check(!opener.tick(act, through, false, t + milliseconds(100)) &&
              !opener.note().empty(),
          "opener: the walk's end gets its time");
    t += milliseconds(100);
    for (int again = 2; again <= 3; ++again) {
        t += milliseconds(1600);
        click = opener.tick(act, through, false, t);
        check(click && click->id == 7, "opener: clicks again while shut");
    }
    t += milliseconds(1600);
    check(!opener.tick(act, through, false, t) && opener.note().empty(),
          "opener: gives up after three clicks");

    // A second closed door behind the one given up is still opened.
    act.doors.push_back(make_door(8, 21, 5, 29, 8, 6, 21, 28, 3));
    click = opener.tick(act, through, false, t);
    check(click && click->id == 8, "opener: the next door");

    // The opened door is no longer ahead.
    act.doors[0].closed = false;
    act.doors[1].closed = false;
    opener.reset();
    check(!opener.tick(act, through, false, t) && opener.note().empty(),
          "opener: nothing for an open door");
}

// ---- Activator ------------------------------------------------------------

// Location-cell floor for the Activator's line checks: open but for a wall
// across x = wall_x (none when negative).
struct Floor {
    int wall_x = -1;
};

bool floor_open(const void* ctx, int x, int /*y*/) {
    return x != static_cast<const Floor*>(ctx)->wall_x;
}

MapPoi chest_poi(std::int32_t id, MapPoiKind kind, int dx) {
    MapPoi poi;
    poi.id = id;
    poi.at = {20 + dx, 20};
    poi.kind = kind;
    return poi;
}

void test_activate() {
    const Floor open_floor;
    const NavGrid nav = NavGrid::build(400, 40, &floor_open, &open_floor);
    AutoPlayConfig cfg;
    ActivitySnapshot act;
    act.valid = true;
    const GridPoint pos{20, 20};
    auto t = t0();
    const auto tick = [&](Activator& a, bool fighting = false, bool busy = false,
                          GridPoint at = {20, 20}) {
        return a.tick(cfg, act, nav, at, fighting, busy, t);
    };
    // The walk there, then ticks until the click has had its time to show;
    // what the last of them did. The state the click changes is set before.
    const auto settle = [&](Activator& a, GridPoint at = {20, 20}) {
        t += milliseconds(100);
        tick(a, false, true, at);
        std::optional<MapPoi> step;
        for (int i = 0; i < 6 && !step; ++i) {
            t += milliseconds(100);
            step = tick(a, false, false, at);
        }
        return step;
    };
    // Ticks for `ms`; the first click.
    const auto run = [&](Activator& a, int ms, bool fighting = false) {
        std::optional<MapPoi> step;
        for (int i = 0; i < ms / 100 && !step; ++i) {
            t += milliseconds(100);
            step = tick(a, fighting);
        }
        return step;
    };
    const auto policy = [&](MapPoiKind kind) -> ActivatePolicy& {
        return cfg.activate[static_cast<std::size_t>(kind)].policy;
    };
    const auto stay_s = [&](MapPoiKind kind) -> int& {
        return cfg.activate[static_cast<std::size_t>(kind)].stay_s;
    };
    const auto clicks = [](const std::optional<MapPoi>& step, std::int32_t id) {
        return step && step->id == id;
    };

    {
        Activator a;
        act.pois = {chest_poi(1, MapPoiKind::Chest, 6)};
        check(!tick(a) && a.note().empty(), "activate: nothing while every kind is off");
        policy(MapPoiKind::Chest) = ActivatePolicy::OnTheWay;
        // The nearest of the kinds that are on; a spent, unclickable or far one
        // never.
        act.pois = {chest_poi(1, MapPoiKind::Chest, 7), chest_poi(2, MapPoiKind::Chest, 4),
                    chest_poi(3, MapPoiKind::Strongbox, 1), chest_poi(4, MapPoiKind::Chest, 2),
                    chest_poi(5, MapPoiKind::Chest, 3), chest_poi(6, MapPoiKind::Chest, 40)};
        act.pois[3].opened = true;
        act.pois[4].targetable = false;
        check(!tick(a, true), "activate: nothing while a monster is fought");
        auto step = tick(a);
        check(clicks(step, 2), "activate: the nearest chest that is on and unopened");
        check(!a.note().empty(), "activate: holds the route while walking");
        check(a.objectives(cfg, act).empty(), "activate: On the way ones are no objectives");

        // It opens: not clicked again, the next one is; the far one never.
        act.pois[1].opened = true;
        act.pois[1].targetable = false;
        step = settle(a);
        check(clicks(step, 1), "activate: on to the next after an opened one");
        act.pois[0].opened = true;
        step = settle(a);
        check(!step && a.note().empty(), "activate: not one out of range");
    }
    {
        // Not through a wall.
        const Floor walled{30};
        const NavGrid behind = NavGrid::build(400, 40, &floor_open, &walled);
        Activator a;
        act.pois = {chest_poi(1, MapPoiKind::Chest, 15)};
        check(!a.tick(cfg, act, behind, pos, false, false, t), "activate: not through a wall");
    }
    {
        // A click that changes nothing is tried kMaxFailures times, then left.
        Activator a;
        act.pois = {chest_poi(1, MapPoiKind::Chest, 6)};
        auto step = tick(a);
        int count = 0;
        while (step && count < 10) {
            ++count;
            step = settle(a);
        }
        check(count == 3, "activate: gives up after three clicks that did not take");
    }
    {
        // A walk that ended away from it says nothing about the click; a few
        // of them and it is left.
        Activator a;
        act.pois = {chest_poi(1, MapPoiKind::Chest, 20)};
        auto step = tick(a);
        int count = 0;
        while (step && count < 10) {
            ++count;
            step = settle(a, {20, 20});
        }
        check(count == 3, "activate: gives up after three walks cut short");
    }
    {
        // Three chests in a row that did not open: the kind's clicks do not
        // work, the fourth is left alone.
        Activator a;
        act.pois = {chest_poi(1, MapPoiKind::Chest, 2), chest_poi(2, MapPoiKind::Chest, 3),
                    chest_poi(3, MapPoiKind::Chest, 4), chest_poi(4, MapPoiKind::Chest, 5)};
        auto step = tick(a);
        int count = 0;
        while (step && count < 30) {
            ++count;
            step = settle(a);
        }
        check(count == 9, "activate: leaves a kind alone once three chests did not open");
    }
    {
        // An id of an earlier area is another chest by its place.
        Activator a;
        act.pois = {chest_poi(1, MapPoiKind::Chest, 6)};
        auto step = tick(a);
        while (step) {
            step = settle(a);
        }
        check(!step, "area: the first chest given up");
        act.pois = {chest_poi(1, MapPoiKind::Chest, 5)};
        act.pois[0].at.y = 25;
        check(clicks(tick(a), 1), "area: the same id elsewhere is a new chest");
    }
    {
        // A Seek strongbox is an objective until clicked; then it is stayed by
        // (and guarded) through its fight until it is open and nothing has
        // been fought for a while.
        Activator a;
        policy(MapPoiKind::Strongbox) = ActivatePolicy::Seek;
        act.pois = {chest_poi(1, MapPoiKind::Strongbox, 6),
                    chest_poi(2, MapPoiKind::Strongbox, 120)};
        auto objectives = a.objectives(cfg, act);
        check(objectives.size() == 2 && objectives[0].id == 1,
              "strongbox: both are objectives");
        check(clicks(tick(a), 1), "strongbox: clicked");
        check(a.guarding() && *a.guarding() == act.pois[0].at, "strongbox: guarded");
        act.pois[0].encounter = true;
        check(!settle(a) && !a.note().empty(), "strongbox: stayed by while its fight is on");
        objectives = a.objectives(cfg, act);
        check(objectives.size() == 1 && objectives[0].id == 2,
              "strongbox: no objective once it took");
        check(!run(a, 5000, true) && !a.note().empty(), "strongbox: still stayed by");
        act.pois[0].opened = true;
        act.pois[0].targetable = false;
        check(!run(a, 1500) && !a.note().empty(), "strongbox: open, a moment of quiet first");
        run(a, 1000);
        check(a.note().empty() && !a.guarding(), "strongbox: over once quiet");
    }
    {
        // A cursed treasure goes untargetable for its fight, then is clicked
        // again, not before the fight is over.
        Activator a;
        policy(MapPoiKind::Deepwater) = ActivatePolicy::Seek;
        act.pois = {chest_poi(1, MapPoiKind::Deepwater, 6)};
        act.pois[0].encounter = true;
        check(clicks(tick(a), 1), "cursed: first click");
        act.pois[0].targetable = false;
        check(!settle(a), "cursed: not while it fights");
        check(!run(a, 3000, true) && !a.note().empty(), "cursed: stayed by");
        act.pois[0].targetable = true;
        check(!tick(a, true), "cursed: not while a monster is still fought");
        t += milliseconds(100);
        check(clicks(tick(a), 1), "cursed: clicked again after the fight");
    }
    {
        // A shrine on the way is clicked once; it is spent when it is not
        // targetable.
        Activator a;
        policy(MapPoiKind::Shrine) = ActivatePolicy::OnTheWay;
        act.pois = {chest_poi(1, MapPoiKind::Shrine, 6)};
        check(clicks(tick(a), 1), "shrine: clicked");
        act.pois[0].targetable = false;
        check(!settle(a) && a.note().empty(), "shrine: spent after one click, not stayed by");
    }
    {
        // An essence takes three clicks, each at once after the one before;
        // then it is stayed by for the monsters it lets out.
        Activator a;
        policy(MapPoiKind::Essence) = ActivatePolicy::Seek;
        act.pois = {chest_poi(1, MapPoiKind::Essence, 6)};
        act.pois[0].progress = 1;
        check(clicks(tick(a), 1), "essence: first click");
        act.pois[0].progress = 2;
        check(clicks(settle(a), 1), "essence: clicked again at once");
        act.pois[0].progress = 3;
        check(clicks(settle(a), 1), "essence: and again");
        act.pois[0].progress = 4;
        act.pois[0].targetable = false;
        check(!settle(a) && !a.note().empty(), "essence: stayed by once done");
        check(!run(a, 4000, true) && !a.note().empty(), "essence: through the fight");
        run(a, 2500);
        check(a.note().empty(), "essence: over once quiet");
    }
    {
        // Staying ends after a while, whatever.
        Activator a;
        policy(MapPoiKind::Heist) = ActivatePolicy::Seek;
        act.pois = {chest_poi(1, MapPoiKind::Heist, 6)};
        act.pois[0].encounter = true;
        check(clicks(tick(a), 1), "stay: clicked");
        act.pois[0].encounter = false;
        settle(a);
        run(a, 59000, true);
        check(!a.note().empty(), "stay: stayed by for most of a minute");
        run(a, 2000, true);
        check(a.note().empty() && a.objectives(cfg, act).empty(),
              "stay: left, and not an objective again");
    }
    {
        // Looting after the fight does not extend the stay; a fight the Pilot
        // stirs for does, even on ticks that do not reach the Activator.
        Activator a;
        act.pois = {chest_poi(1, MapPoiKind::Strongbox, 6)};
        act.pois[0].encounter = true;
        check(clicks(tick(a), 1), "loot: strongbox clicked");
        settle(a);
        run(a, 3000, true);
        act.pois[0].opened = true;
        act.pois[0].targetable = false;
        act.pois[0].encounter = false;
        t += milliseconds(5000);
        a.stir(t);
        t += milliseconds(1500);
        tick(a);
        check(!a.note().empty(), "loot: still stayed by while the Pilot fights");
        t += milliseconds(5000);
        tick(a);
        check(a.note().empty() && !a.guarding(), "loot: over at once after a while away");
    }
    {
        // A kind with no stay is clicked and left.
        Activator a;
        stay_s(MapPoiKind::Strongbox) = 0;
        act.pois = {chest_poi(1, MapPoiKind::Strongbox, 6)};
        check(clicks(tick(a), 1), "no stay: clicked");
        check(!a.guarding(), "no stay: not guarded");
        stay_s(MapPoiKind::Strongbox) = 60;
    }
    {
        // A stay lasts as long as its kind says.
        Activator a;
        stay_s(MapPoiKind::Heist) = 10;
        act.pois = {chest_poi(1, MapPoiKind::Heist, 6)};
        act.pois[0].encounter = true;
        check(clicks(tick(a), 1), "stay 10s: clicked");
        act.pois[0].encounter = false;
        settle(a);
        run(a, 8000, true);
        check(!a.note().empty(), "stay 10s: stayed by");
        run(a, 2000, true);
        check(a.note().empty(), "stay 10s: left");
        stay_s(MapPoiKind::Heist) = 60;
    }
    {
        // Not spent, but nothing fought or clicked for a while: left.
        Activator a;
        act.pois = {chest_poi(1, MapPoiKind::Heist, 6)};
        act.pois[0].encounter = true;
        check(clicks(tick(a), 1), "idle: clicked");
        act.pois[0].encounter = false;
        settle(a);
        run(a, 6000);
        check(!a.note().empty(), "idle: stayed by at first");
        run(a, 2000);
        check(a.note().empty() && a.objectives(cfg, act).empty(), "idle: left, and done");
    }
}

}  // namespace

void test_automation() {
    test_keep_up();
    test_flasks();
    test_skills();
    test_config_and_loot();
    test_looter();
    test_doors();
    test_activate();
}
