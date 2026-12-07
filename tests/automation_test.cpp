#include "sim/config.hpp"
#include "sim/door.hpp"
#include "sim/flask_auto.hpp"
#include "sim/keep_up.hpp"
#include "sim/loot.hpp"
#include "sim/skill_auto.hpp"
#include "test.hpp"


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

// A flask with explicit mods of these Ids.
FlaskSlotSnapshot flask(int index, const char* base, int charges = 60,
                        std::initializer_list<const char*> mods = {}) {
    FlaskSlotSnapshot s;
    s.index = index;
    s.occupied = true;
    s.name = base;
    s.base_name = base;
    for (const char* id : mods) {
        s.mods.explicits.push_back({id, {50}});
    }
    s.key = flask_key(s.base_name, s.mods);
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
        FlaskAutomator a(1);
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
        FlaskAutomator a(1);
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
    {
        // Two life flasks of one base with other mods are two flasks: a slow
        // one against steady damage, an instant one as a safeguard.
        FlaskBarSnapshot bar;
        for (int i = 0; i < kFlaskSlots; ++i) {
            bar.slots[static_cast<std::size_t>(i)].index = i;
        }
        bar.slots[0] = flask(0, "Divine Life Flask", 60, {"FlaskInstantRecoveryOnLowLife1"});
        bar.slots[1] = flask(1, "Divine Life Flask", 60,
                             {"FlaskExtraLifeCostsMana1", "FlaskIncreasedHealingCharges1"});
        check(bar.slots[1].key ==
                  "Divine Life Flask: FlaskExtraLifeCostsMana1, FlaskIncreasedHealingCharges1",
              "flask key: base and sorted mod ids");
        auto reordered = flask(4, "Divine Life Flask", 0,
                               {"FlaskIncreasedHealingCharges1", "FlaskExtraLifeCostsMana1"});
        reordered.mods.explicits[0].values = {99};
        check(same_flask(reordered, bar.slots[1]), "same flask: whatever the order and rolls");
        check(!same_flask(bar.slots[0], bar.slots[1]), "same flask: not with other mods");
        Config cfg;
        cfg.flasks.push_back({bar.slots[0].key, FlaskMode::OnLowLife, 0.3f, 1.0f});
        cfg.flasks.push_back({bar.slots[1].key, FlaskMode::OnLowLife, 0.7f, 1.0f});
        check(default_flask_rule(bar.slots[0]).key == bar.slots[0].key, "flask rule: by key");
        FlaskAutomator a(1);
        auto mid = life_at(0.5f);
        auto low = life_at(0.2f);
        auto used = a.tick(cfg, bar, &mid, true, t0(), why);
        check(used.size() == 1 && used[0] == 1, "two life flasks: the slow one first");
        check(std::string(why[0]) == "above threshold", "two life flasks: own thresholds");
        bar.slots[1].effect_active = true;
        bar.slots[1].effect_remaining = 5.0f;
        used = a.tick(cfg, bar, &low, true, t0() + std::chrono::seconds(2), why);
        check(used.size() == 1 && used[0] == 0,
              "two life flasks: the instant one while the slow one is up");
    }
    {
        // Two Quicksilvers with other mods kept up keep up one effect:
        // they take turns.
        FlaskBarSnapshot bar;
        for (int i = 0; i < kFlaskSlots; ++i) {
            bar.slots[static_cast<std::size_t>(i)].index = i;
        }
        bar.slots[2] = flask(2, "Quicksilver Flask", 60, {"FlaskIncreasedDuration2"});
        bar.slots[3] = flask(3, "Quicksilver Flask", 60, {"FlaskBuffMovementSpeedWhileHealing1"});
        bar.slots[2].buff_def = bar.slots[3].buff_def = 7;
        Config cfg;
        cfg.jitter_s = 0.0f;
        cfg.flasks.push_back({bar.slots[2].key, FlaskMode::KeepUp, 0.5f, 1.0f, false});
        cfg.flasks.push_back({bar.slots[3].key, FlaskMode::KeepUp, 0.5f, 1.0f, false});
        FlaskAutomator a(1);
        auto used = a.tick(cfg, bar, nullptr, false, t0(), why);
        check(used.size() == 1 && used[0] == 2, "one buff kept up: one use");
        bar.slots[2].effect_active = true;
        bar.slots[2].effect_remaining = 4.0f;
        bar.slots[2].effect_buff = 9;
        check(a.tick(cfg, bar, nullptr, false, t0() + milliseconds(500), why).empty(),
              "one buff kept up: held while the other's is up");
        bar.slots[2].charges = 0;
        bar.slots[2].effect_active = false;
        used = a.tick(cfg, bar, nullptr, false, t0() + std::chrono::seconds(5), why);
        check(used.size() == 1 && used[0] == 3, "one buff kept up: the next pays");
    }
    {
        // A flask whose mods are unreadable is left alone.
        FlaskBarSnapshot bar;
        for (int i = 0; i < kFlaskSlots; ++i) {
            bar.slots[static_cast<std::size_t>(i)].index = i;
        }
        bar.slots[0] = flask(0, "Divine Life Flask");
        bar.slots[0].key.clear();
        Config cfg;
        FlaskAutomator a(1);
        auto low = life_at(0.1f);
        check(a.tick(cfg, bar, &low, true, t0(), why).empty() &&
                  std::string(why[0]) == "mods unreadable",
              "flask without mods read: left alone");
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
        SkillAutomator a(1);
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
        SkillAutomator a(1);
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
        SkillAutomator a(1);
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
        SkillAutomator a(1);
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
    cfg.auto_play.flee_health = 0.5f;
    cfg.auto_play.recover_health = 0.3f;
    cfg.auto_play.careful_health = 0.2f;
    sanitize(cfg);
    check(cfg.near_range == kNearRange.max, "sanitize: clamps");
    check(cfg.flasks.empty(), "sanitize: drops rules without a key");
    check(cfg.skills.size() == 1 && cfg.skills[0].mode == SkillMode::Off,
          "sanitize: unknown mode is off");
    check(cfg.auto_play.recover_health >= cfg.auto_play.flee_health &&
              cfg.auto_play.careful_health >= cfg.auto_play.flee_health,
          "sanitize: recover and careful at or above flee");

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
    check(loot_worth(a, orb) && !loot_worth(a, armour), "loot: by path");
    a.loot_rules.push_back({});
    check(!loot_worth(a, armour), "loot: a new row wants rares and up");
    armour.rarity = kRarityRare;
    check(loot_worth(a, armour) == a.loot_rules[1].worth, "loot: a rare");
    a.loot_rules[0].worth = 50.0f;
    check(loot_worth(a, orb) == 50.0f, "loot: worth the most a matching row says");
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

    // Door 7 is at 15,6.
    const GridPoint at_door{13, 6};
    const GridPoint near{-5, 6};
    const GridPoint far{-40, 6};
    DoorOpener opener;
    EntityMemory memory;
    auto t = t0();
    check(!opener.tick(act, through, far, false, t, memory) && opener.note().empty(),
          "opener: the route walks closer first");
    auto click = opener.tick(act, through, near, false, t, memory);
    check(click && click->id == 7, "opener: clicks the door when near");
    check(!opener.tick(act, through, near, false, t + milliseconds(100), memory) &&
              !opener.note().empty(),
          "opener: holds after the click");
    check(!opener.tick(act, through, at_door, true, t + milliseconds(2000), memory) &&
              !opener.note().empty(),
          "opener: holds while walking to it");
    t += milliseconds(2000);
    check(!opener.tick(act, through, at_door, false, t + milliseconds(100), memory) &&
              !opener.note().empty(),
          "opener: the walk's end gets its time");
    t += milliseconds(100);

    // Taken away (a fight) and back, and walks cut short, count as no failure.
    t += milliseconds(1600);
    check(!opener.tick(act, through, far, false, t, memory) && opener.note().empty(),
          "opener: a click left by a detour is dropped");
    click = opener.tick(act, through, near, false, t, memory);
    check(click && click->id == 7, "opener: clicks again when back");
    for (int cut = 1; cut <= 2; ++cut) {
        t += milliseconds(1600);
        click = opener.tick(act, through, near, false, t, memory);
        check(click && click->id == 7, "opener: clicks again after a walk cut short");
    }

    for (int again = 1; again <= 2; ++again) {
        t += milliseconds(1600);
        click = opener.tick(act, through, at_door, false, t, memory);
        check(click && click->id == 7, "opener: clicks again while shut");
    }
    t += milliseconds(1600);
    check(!opener.tick(act, through, at_door, false, t, memory) && opener.note().empty(),
          "opener: gives up after three clicks at the door");

    // A second closed door behind the one given up is still opened.
    act.doors.push_back(make_door(8, 21, 5, 29, 8, 6, 21, 28, 3));
    click = opener.tick(act, through, GridPoint{25, 6}, false, t, memory);
    check(click && click->id == 8, "opener: the next door");

    // The opened door is no longer ahead.
    act.doors[0].closed = false;
    act.doors[1].closed = false;
    opener.reset();
    check(!opener.tick(act, through, at_door, false, t, memory) && opener.note().empty(),
          "opener: nothing for an open door");
}

}  // namespace

void test_automation() {
    test_keep_up();
    test_flasks();
    test_skills();
    test_config_and_loot();
    test_doors();
}
