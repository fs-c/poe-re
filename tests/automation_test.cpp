#include "sim/config.hpp"
#include "sim/flask_auto.hpp"
#include "sim/keep_up.hpp"
#include "sim/loot.hpp"
#include "sim/skill_auto.hpp"
#include "test.hpp"

#include "game/offsets.hpp"

#include <chrono>
#include <string>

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

}  // namespace

void test_automation() {
    test_keep_up();
    test_flasks();
    test_skills();
    test_config_and_loot();
}
