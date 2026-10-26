#include "sim/activate.hpp"
#include "sim/combat.hpp"
#include "sim/decide.hpp"
#include "sim/explore_plan.hpp"
#include "sim/loot.hpp"
#include "test.hpp"

#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace poe;
using namespace poe::sim;

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

Clock::time_point t0() {
    return Clock::time_point{} + std::chrono::hours(1);
}

// Location-cell floor: open but for a wall across x = wall_x (none when
// negative), with a gap in it from gap_y0 to gap_y1.
struct Floor {
    int wall_x = -1;
    int gap_y0 = 0;
    int gap_y1 = 0;
};

bool floor_open(const void* ctx, int x, int y) {
    const auto* f = static_cast<const Floor*>(ctx);
    return x != f->wall_x || (y >= f->gap_y0 && y < f->gap_y1);
}

std::shared_ptr<const NavGrid> make_nav(int w, int h, const Floor& floor = {}) {
    return std::make_shared<NavGrid>(NavGrid::build(w, h, &floor_open, &floor));
}

Task make_task(TaskKind kind, std::int32_t id, float worth, float cost,
               Tier tier = Tier::Normal) {
    Task t;
    t.key = {kind, id, {}};
    t.tier = tier;
    t.worth = worth;
    t.cost_s = cost;
    return t;
}

Task explore_task() {
    return make_task(TaskKind::Explore, 0, 1.0f, 1.0f);
}

TaskKind chosen_kind(const DecisionTrace& d) {
    return d.tasks[static_cast<std::size_t>(d.chosen)].key.kind;
}

// One part's tasks against exploring, as the Pilot runs them.
struct Play {
    AutoPlayConfig cfg;
    ActivitySnapshot act;
    std::shared_ptr<const NavGrid> nav;
    DistanceField around;
    DistanceField ahead;
    EntityMemory memory;
    Arbiter arbiter;
    Clock::time_point t = t0();
    GridPoint pos{20, 20};
    bool fighting = false;
    bool interacting = false;

    explicit Play(std::shared_ptr<const NavGrid> n) : nav(std::move(n)) { act.valid = true; }

    World world() {
        around.build(nav, pos, 300.0f);
        World w{cfg, act, *nav, t, pos, around, ahead, MoveModel{}};
        w.can_cast = true;
        w.interacting = interacting;
        w.fighting = fighting;
        return w;
    }

    // The winner, and what it did when it was the part's.
    template <typename Part>
    std::pair<TaskKey, Intent> step(Part& part) {
        const World w = world();
        std::vector<Task> tasks;
        part.propose(w, memory, tasks);
        tasks.push_back(explore_task());
        const auto d = arbiter.choose(std::move(tasks), Lock::Free, t);
        const Task& task = d.tasks[static_cast<std::size_t>(d.chosen)];
        if (task.key.kind == TaskKind::Explore) {
            return {task.key, Intent{}};
        }
        return {task.key, part.run(w, task, memory)};
    }
};

bool clicks(const std::pair<TaskKey, Intent>& step, std::int32_t id) {
    return step.second.what == Intent::Do::Interact && step.second.entity == id;
}

bool exploring(const std::pair<TaskKey, Intent>& step) {
    return step.first.kind == TaskKind::Explore;
}

// ---- Arbiter --------------------------------------------------------------

void test_arbiter() {
    Arbiter a;
    auto t = t0();
    auto d = a.choose({explore_task()}, Lock::Free, t);
    check(chosen_kind(d) == TaskKind::Explore, "arbiter: exploring alone");

    // A task just started keeps going a moment; then the better one wins.
    d = a.choose({explore_task(), make_task(TaskKind::Loot, 1, 5.0f, 1.0f)}, Lock::Free,
                 t + milliseconds(100));
    check(chosen_kind(d) == TaskKind::Explore, "arbiter: committed at first");
    t += milliseconds(400);
    d = a.choose({explore_task(), make_task(TaskKind::Loot, 1, 5.0f, 1.0f)}, Lock::Free, t);
    check(chosen_kind(d) == TaskKind::Loot, "arbiter: the better one after the commit");

    // A challenger has to beat it by the margin.
    t += milliseconds(400);
    d = a.choose({explore_task(), make_task(TaskKind::Loot, 1, 5.0f, 1.0f),
                  make_task(TaskKind::Kill, 2, 6.0f, 1.0f)},
                 Lock::Free, t);
    check(chosen_kind(d) == TaskKind::Loot, "arbiter: kept within the margin");
    d = a.choose({explore_task(), make_task(TaskKind::Loot, 1, 5.0f, 1.0f),
                  make_task(TaskKind::Kill, 2, 7.0f, 1.0f)},
                 Lock::Free, t);
    check(chosen_kind(d) == TaskKind::Kill, "arbiter: switched past the margin");

    // Cutting an Interact walk takes a wider margin.
    t += milliseconds(400);
    const std::vector<Task> walk = {explore_task(), make_task(TaskKind::Kill, 2, 7.0f, 1.0f),
                                    make_task(TaskKind::Loot, 3, 12.0f, 1.0f)};
    d = a.choose(walk, Lock::Costly, t);
    check(chosen_kind(d) == TaskKind::Kill, "arbiter: a costly cut needs more");
    d = a.choose(walk, Lock::Free, t);
    check(chosen_kind(d) == TaskKind::Loot, "arbiter: a free one does not");

    // Safety outranks, at once.
    d = a.choose({walk[2], make_task(TaskKind::Leave, 0, 1.0f, 1.0f, Tier::Safety)},
                 Lock::Free, t + milliseconds(10));
    check(chosen_kind(d) == TaskKind::Leave, "arbiter: safety outranks");

    // Never: one listed only to say why not, one worth less than its risk.
    Arbiter b;
    Task listed = make_task(TaskKind::Loot, 4, 50.0f, 1.0f);
    listed.why_not = "no way there";
    Task risky = make_task(TaskKind::Activate, 5, 5.0f, 1.0f);
    risky.risk = 6.0f;
    d = b.choose({explore_task(), listed, risky}, Lock::Free, t);
    check(chosen_kind(d) == TaskKind::Explore, "arbiter: not one that is not wanted");
    check(d.tasks[2].rate < 0.0f, "arbiter: risk comes off the worth");
}

// ---- Walking distances -----------------------------------------------------

void test_distance_field() {
    const auto open = make_nav(200, 200);
    DistanceField f;
    f.build(open, {20, 20}, 400.0f);
    const auto straight = f.to({120, 20});
    check(straight && std::abs(*straight - 100.0f) <= 6.0f, "field: straight across");
    const auto diagonal = f.to({120, 120});
    check(diagonal && std::abs(*diagonal - 140.0f) <= 8.0f, "field: diagonal");
    const auto path = f.path({120, 120});
    check(!path.empty() && dist(path.front(), {20, 20}) <= 4.0f &&
              dist(path.back(), {120, 120}) <= 4.0f,
          "field: the way there");
    f.build(open, {20, 20}, 50.0f);
    check(!f.to({120, 20}), "field: not beyond its reach");

    // Round a wall, through its gap.
    const Floor gap{100, 150, 170};
    const auto walled = make_nav(200, 200, gap);
    f.build(walled, {20, 20}, 600.0f);
    const auto round = f.to({120, 20});
    check(round && *round > 250.0f, "field: round the wall");
    const Floor shut{100, 0, 0};
    f.build(make_nav(200, 200, shut), {20, 20}, 600.0f);
    check(!f.to({120, 20}) && f.path({120, 20}).empty(), "field: no way through");

    // A detour is the walk the route does not do.
    DistanceField around;
    DistanceField ahead;
    around.build(open, {20, 20}, 400.0f);
    ahead.build(open, {180, 20}, 400.0f);
    AutoPlayConfig cfg;
    ActivitySnapshot act;
    const World w{cfg, act, *open, t0(), {20, 20}, around, ahead, MoveModel{}};
    const auto on = w.detour({100, 20});
    const auto off = w.detour({100, 60});
    check(on && *on <= 8.0f, "detour: none on the route");
    check(off && std::abs(*off - 18.9f) <= 4.0f, "detour: there and back");
    check(w.detour({100, 60}, 40.0f) < off, "detour: less to get within reach");
}

// ---- Combat ------------------------------------------------------------------

Monster monster(std::int32_t id, GridPoint at, std::uint8_t rarity) {
    Monster m;
    m.id = id;
    m.at = at;
    m.rarity = rarity;
    m.life = 1000;
    m.life_max = 1000;
    return m;
}

void test_combat() {
    const auto nav = make_nav(400, 200);
    Play p(nav);
    p.cfg.targets[kRarityNormal] = {TargetPolicy::Ignore, 0.0f};
    p.cfg.targets[kRarityMagic] = {TargetPolicy::Kill, 3.0f};
    p.cfg.targets[kRarityRare] = {TargetPolicy::OnTheWay, 0.0f};
    SkillSnapshot attack;
    attack.granted = true;
    attack.control = 1;
    attack.name = "Attack";
    p.act.pos = p.pos;
    p.act.monsters = {monster(1, {60, 20}, kRarityNormal), monster(2, {70, 20}, kRarityMagic),
                      monster(3, {200, 20}, kRarityRare)};
    Combat c;
    const auto propose = [&](bool with_attack) {
        c.observe(p.act, nullptr, 3.0f, p.memory, p.t, {});
        World w = p.world();
        w.attack = with_attack ? &attack : nullptr;
        std::vector<Task> tasks;
        const bool fighting = c.propose(w, p.memory, tasks);
        return std::make_pair(tasks, fighting);
    };
    const auto find = [](const std::vector<Task>& tasks, std::int32_t id) -> const Task* {
        for (const auto& t : tasks) {
            if (t.key.id == id) {
                return &t;
            }
        }
        return nullptr;
    };
    auto [tasks, fighting] = propose(true);
    check(find(tasks, 1) == nullptr, "combat: an ignored one is no task");
    check(find(tasks, 2) != nullptr && find(tasks, 2)->worth == 3.0f && fighting,
          "combat: a Kill one, worth its rule");
    check(find(tasks, 3) == nullptr, "combat: an On the way one out of range is none");
    p.act.monsters[2].at = {80, 20};
    std::tie(tasks, fighting) = propose(true);
    check(find(tasks, 3) != nullptr, "combat: an On the way one in range is one attack");
    std::tie(tasks, fighting) = propose(false);
    check(find(tasks, 3) == nullptr, "combat: no attack, no On the way one");

    // The attack goes out; once it has taken longer than it is worth it is given up.
    std::tie(tasks, fighting) = propose(true);
    World w = p.world();
    w.attack = &attack;
    const Intent hit = c.run(w, *find(tasks, 2), p.memory);
    check(hit.what == Intent::Do::Cast && hit.skill == &attack, "combat: attacks in range");
    p.t += milliseconds(3100);
    std::tie(tasks, fighting) = propose(true);
    check(find(tasks, 2) != nullptr && find(tasks, 2)->why_not != nullptr,
          "combat: given up once it took longer than it is worth");

    // Every monster near the POI stayed by is fought.
    Combat guard;
    p.act.monsters = {monster(4, {60, 20}, kRarityNormal)};
    guard.observe(p.act, nullptr, 3.0f, p.memory, p.t, {});
    World gw = p.world();
    gw.guard = GridPoint{50, 20};
    std::vector<Task> guarded;
    guard.propose(gw, p.memory, guarded);
    check(find(guarded, 4) != nullptr, "combat: a normal one by the guarded POI");

    // Leaving: from danger_leave until the damage is down to danger_space.
    Combat hurt;
    LifeSnapshot life;
    life.life.max = 1000;
    life.life.current = 1000;
    std::vector<Task> leave;
    const auto tick = [&](int current, Clock::time_point at) {
        life.life.current = current;
        hurt.observe(p.act, &life, 3.0f, p.memory, at, {});
        leave.clear();
        World lw = p.world();
        lw.now = at;
        hurt.propose(lw, p.memory, leave);
        return !leave.empty() && leave[0].key.kind == TaskKind::Leave;
    };
    check(!tick(1000, p.t), "leave: not while unhurt");
    check(tick(400, p.t + milliseconds(100)), "leave: at danger_leave");
    check(tick(400, p.t + milliseconds(1500)), "leave: until the damage is down");
    check(!tick(400, p.t + milliseconds(2300)), "leave: over once it is");
}

// ---- Looter ------------------------------------------------------------------

// An item at 60 cells and a player who clicks it, then stays at `player_at`
// for the walk. Returns whether it clicked.
struct LootRun {
    Play p{make_nav(200, 40)};
    Looter looter;

    LootRun() {
        p.pos = {0, 0};
        p.cfg.loot = true;
        p.cfg.loot_rules.push_back({"", "*Currency*", kRarityNormal});
        GroundItem scroll;
        scroll.id = 7;
        scroll.at = {60, 0};
        scroll.name = "Portal Scroll";
        scroll.path = "Metadata/Items/Currency/CurrencyPortal";
        p.act.ground_items.push_back(scroll);
    }

    // The click, the walk taken to be over, then the judgement.
    bool round(GridPoint player_at) {
        using namespace std::chrono_literals;
        p.pos = {0, 0};
        const bool clicked = clicks(p.step(looter), 7);
        p.t += 160ms;
        p.pos = player_at;
        p.step(looter);
        p.t += 640ms;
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
    {
        // Far off, worth less than the detour: not gone for.
        LootRun run;
        run.p.cfg.loot_rules[0].worth = 1.0f;
        check(!run.round({0, 0}), "looter: not worth the walk");
    }
}

// ---- Activator ---------------------------------------------------------------

MapPoi chest_poi(std::int32_t id, MapPoiKind kind, int dx) {
    MapPoi poi;
    poi.id = id;
    poi.at = {20 + dx, 20};
    poi.kind = kind;
    return poi;
}

void test_activate() {
    Play p(make_nav(400, 40));
    auto& cfg = p.cfg;
    const auto policy = [&](MapPoiKind kind) -> ActivatePolicy& {
        return cfg.activate[static_cast<std::size_t>(kind)].policy;
    };
    const auto stay_s = [&](MapPoiKind kind) -> int& {
        return cfg.activate[static_cast<std::size_t>(kind)].stay_s;
    };
    const auto tick = [&](Activator& a, bool fighting = false, bool busy = false) {
        p.fighting = fighting;
        p.interacting = busy;
        return p.step(a);
    };
    // The walk there, then ticks until the click has had its time to show;
    // what the last of them did. The state the click changes is set before.
    const auto settle = [&](Activator& a) {
        p.t += milliseconds(100);
        tick(a, false, true);
        std::pair<TaskKey, Intent> step;
        for (int i = 0; i < 6; ++i) {
            p.t += milliseconds(100);
            step = tick(a);
            if (step.second.what == Intent::Do::Interact) {
                break;
            }
        }
        return step;
    };
    // Ticks for `ms`; the first click, else the last tick.
    const auto run = [&](Activator& a, int ms, bool fighting = false) {
        std::pair<TaskKey, Intent> step;
        for (int i = 0; i < ms / 100; ++i) {
            p.t += milliseconds(100);
            step = tick(a, fighting);
            if (step.second.what == Intent::Do::Interact) {
                break;
            }
        }
        return step;
    };
    const auto fresh = [&] {
        p.memory.reset();
        p.arbiter.reset();
    };

    {
        Activator a;
        p.act.pois = {chest_poi(1, MapPoiKind::Chest, 6)};
        check(exploring(tick(a)), "activate: nothing while every kind is off");
        policy(MapPoiKind::Chest) = ActivatePolicy::OnTheWay;
        // The nearest of the kinds that are on; a spent, unclickable or far one
        // never.
        p.act.pois = {chest_poi(1, MapPoiKind::Chest, 7), chest_poi(2, MapPoiKind::Chest, 4),
                      chest_poi(3, MapPoiKind::Strongbox, 1), chest_poi(4, MapPoiKind::Chest, 2),
                      chest_poi(5, MapPoiKind::Chest, 3), chest_poi(6, MapPoiKind::Chest, 40)};
        p.act.pois[3].opened = true;
        p.act.pois[4].targetable = false;
        check(exploring(tick(a, true)), "activate: nothing while a monster is fought");
        p.t += milliseconds(400);
        auto step = tick(a);
        check(clicks(step, 2), "activate: the nearest chest that is on and unopened");
        check(a.objectives(cfg, p.act, p.memory).empty(),
              "activate: On the way ones are no objectives");

        // It opens: not clicked again, the next one is; the far one never.
        p.act.pois[1].opened = true;
        p.act.pois[1].targetable = false;
        step = settle(a);
        check(clicks(step, 1), "activate: on to the next after an opened one");
        p.act.pois[0].opened = true;
        step = settle(a);
        check(exploring(step), "activate: not one worth less than the walk");
    }
    {
        // Not through a wall.
        fresh();
        Play walled(make_nav(400, 40, Floor{30, 0, 0}));
        walled.cfg = cfg;
        walled.act.pois = {chest_poi(1, MapPoiKind::Chest, 15)};
        Activator a;
        check(exploring(walled.step(a)), "activate: not through a wall");
    }
    {
        // A click that changes nothing is tried kMaxFailures times, then left.
        fresh();
        Activator a;
        p.act.pois = {chest_poi(1, MapPoiKind::Chest, 6)};
        auto step = tick(a);
        int count = 0;
        while (clicks(step, 1) && count < 10) {
            ++count;
            step = settle(a);
        }
        check(count == 3, "activate: gives up after three clicks that did not take");
    }
    {
        // A walk that ended away from it says nothing about the click; a few
        // of them and it is left.
        fresh();
        Activator a;
        cfg.activate[static_cast<std::size_t>(MapPoiKind::Chest)].worth = 5.0f;
        p.act.pois = {chest_poi(1, MapPoiKind::Chest, 20)};
        auto step = tick(a);
        int count = 0;
        while (clicks(step, 1) && count < 10) {
            ++count;
            step = settle(a);
        }
        check(count == 3, "activate: gives up after three walks cut short");
        cfg.activate[static_cast<std::size_t>(MapPoiKind::Chest)].worth = 1.0f;
    }
    {
        // Three chests in a row that did not open: the kind's clicks do not
        // work, the fourth is left alone.
        fresh();
        Activator a;
        p.act.pois = {chest_poi(1, MapPoiKind::Chest, 2), chest_poi(2, MapPoiKind::Chest, 3),
                      chest_poi(3, MapPoiKind::Chest, 4), chest_poi(4, MapPoiKind::Chest, 5)};
        auto step = tick(a);
        int count = 0;
        while (step.second.what == Intent::Do::Interact && count < 30) {
            ++count;
            step = settle(a);
        }
        check(count == 9, "activate: leaves a kind alone once three chests did not open");
    }
    {
        // An id of an earlier area is another chest by its place.
        fresh();
        Activator a;
        p.act.pois = {chest_poi(1, MapPoiKind::Chest, 6)};
        auto step = tick(a);
        while (clicks(step, 1)) {
            step = settle(a);
        }
        p.act.pois = {chest_poi(1, MapPoiKind::Chest, 5)};
        p.act.pois[0].at.y = 25;
        p.t += milliseconds(500);
        check(clicks(tick(a), 1), "area: the same id elsewhere is a new chest");
    }
    {
        // A Seek strongbox is an objective until clicked; then it is stayed by
        // (and guarded) through its fight until it is open and nothing has
        // been fought for a while. Nothing else is clicked meanwhile.
        fresh();
        Activator a;
        policy(MapPoiKind::Strongbox) = ActivatePolicy::Seek;
        p.act.pois = {chest_poi(1, MapPoiKind::Strongbox, 6),
                      chest_poi(2, MapPoiKind::Strongbox, 120)};
        auto objectives = a.objectives(cfg, p.act, p.memory);
        check(objectives.size() == 2 && objectives[0].id == 1,
              "strongbox: both are objectives");
        check(clicks(tick(a), 1), "strongbox: clicked");
        check(a.guarding() && *a.guarding() == p.act.pois[0].at, "strongbox: guarded");
        p.act.pois[0].encounter = true;
        auto step = settle(a);
        check(step.first.kind == TaskKind::Guard, "strongbox: stayed by while its fight is on");
        objectives = a.objectives(cfg, p.act, p.memory);
        check(objectives.size() == 1 && objectives[0].id == 2,
              "strongbox: no objective once it took");
        check(run(a, 5000, true).first.kind == TaskKind::Guard, "strongbox: still stayed by");
        p.act.pois[0].opened = true;
        p.act.pois[0].targetable = false;
        check(run(a, 1500).first.kind == TaskKind::Guard,
              "strongbox: open, a moment of quiet first");
        step = run(a, 1000);
        check(!a.guarding() && !(step.first.kind == TaskKind::Guard),
              "strongbox: over once quiet");
    }
    {
        // A cursed treasure goes untargetable for its fight, then is clicked
        // again, not before the fight is over.
        fresh();
        Activator a;
        policy(MapPoiKind::Deepwater) = ActivatePolicy::Seek;
        p.act.pois = {chest_poi(1, MapPoiKind::Deepwater, 6)};
        p.act.pois[0].encounter = true;
        check(clicks(tick(a), 1), "cursed: first click");
        p.act.pois[0].targetable = false;
        check(!clicks(settle(a), 1), "cursed: not while it fights");
        check(run(a, 3000, true).first.kind == TaskKind::Guard, "cursed: stayed by");
        p.act.pois[0].targetable = true;
        check(!clicks(tick(a, true), 1), "cursed: not while a monster is still fought");
        p.t += milliseconds(100);
        check(clicks(tick(a), 1), "cursed: clicked again after the fight");
    }
    {
        // A shrine on the way is clicked once; it is spent when it is not
        // targetable.
        fresh();
        Activator a;
        policy(MapPoiKind::Shrine) = ActivatePolicy::OnTheWay;
        p.act.pois = {chest_poi(1, MapPoiKind::Shrine, 6)};
        check(clicks(tick(a), 1), "shrine: clicked");
        p.act.pois[0].targetable = false;
        check(exploring(settle(a)), "shrine: spent after one click, not stayed by");
    }
    {
        // An essence takes three clicks, each at once after the one before;
        // then it is stayed by for the monsters it lets out.
        fresh();
        Activator a;
        policy(MapPoiKind::Essence) = ActivatePolicy::Seek;
        p.act.pois = {chest_poi(1, MapPoiKind::Essence, 6)};
        p.act.pois[0].progress = 1;
        check(clicks(tick(a), 1), "essence: first click");
        p.act.pois[0].progress = 2;
        check(clicks(settle(a), 1), "essence: clicked again at once");
        p.act.pois[0].progress = 3;
        check(clicks(settle(a), 1), "essence: and again");
        p.act.pois[0].progress = 4;
        p.act.pois[0].targetable = false;
        check(settle(a).first.kind == TaskKind::Guard, "essence: stayed by once done");
        check(run(a, 4000, true).first.kind == TaskKind::Guard, "essence: through the fight");
        check(exploring(run(a, 2500)), "essence: over once quiet");
    }
    {
        // Staying ends after a while, whatever.
        fresh();
        Activator a;
        policy(MapPoiKind::Heist) = ActivatePolicy::Seek;
        p.act.pois = {chest_poi(1, MapPoiKind::Heist, 6)};
        p.act.pois[0].encounter = true;
        check(clicks(tick(a), 1), "stay: clicked");
        p.act.pois[0].encounter = false;
        settle(a);
        check(run(a, 59000, true).first.kind == TaskKind::Guard,
              "stay: stayed by for most of a minute");
        check(exploring(run(a, 2000, true)) && a.objectives(cfg, p.act, p.memory).empty(),
              "stay: left, and not an objective again");
    }
    {
        // Looting after the fight does not extend the stay; fighting does.
        fresh();
        Activator a;
        p.act.pois = {chest_poi(1, MapPoiKind::Strongbox, 6)};
        p.act.pois[0].encounter = true;
        check(clicks(tick(a), 1), "loot: strongbox clicked");
        settle(a);
        run(a, 3000, true);
        p.act.pois[0].opened = true;
        p.act.pois[0].targetable = false;
        p.act.pois[0].encounter = false;
        p.t += milliseconds(5000);
        tick(a, true);
        p.t += milliseconds(1500);
        check(tick(a).first.kind == TaskKind::Guard, "loot: still stayed by after a fight");
        p.t += milliseconds(5000);
        check(exploring(tick(a)) && !a.guarding(), "loot: over at once after a while away");
    }
    {
        // A kind with no stay is clicked and left.
        fresh();
        Activator a;
        stay_s(MapPoiKind::Strongbox) = 0;
        p.act.pois = {chest_poi(1, MapPoiKind::Strongbox, 6)};
        check(clicks(tick(a), 1), "no stay: clicked");
        check(!a.guarding(), "no stay: not guarded");
        stay_s(MapPoiKind::Strongbox) = 60;
    }
    {
        // A stay lasts as long as its kind says.
        fresh();
        Activator a;
        stay_s(MapPoiKind::Heist) = 10;
        p.act.pois = {chest_poi(1, MapPoiKind::Heist, 6)};
        p.act.pois[0].encounter = true;
        check(clicks(tick(a), 1), "stay 10s: clicked");
        p.act.pois[0].encounter = false;
        settle(a);
        check(run(a, 8000, true).first.kind == TaskKind::Guard, "stay 10s: stayed by");
        check(exploring(run(a, 2000, true)), "stay 10s: left");
        stay_s(MapPoiKind::Heist) = 60;
    }
    {
        // Not spent, but nothing fought or clicked for a while: left.
        fresh();
        Activator a;
        p.act.pois = {chest_poi(1, MapPoiKind::Heist, 6)};
        p.act.pois[0].encounter = true;
        check(clicks(tick(a), 1), "idle: clicked");
        p.act.pois[0].encounter = false;
        settle(a);
        check(run(a, 6000).first.kind == TaskKind::Guard, "idle: stayed by at first");
        check(exploring(run(a, 2000)) && a.objectives(cfg, p.act, p.memory).empty(),
              "idle: left, and done");
    }
}

}  // namespace

void test_decide() {
    test_arbiter();
    test_distance_field();
    test_combat();
    test_looter();
    test_activate();
}
