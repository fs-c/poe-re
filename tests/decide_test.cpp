#include "sim/activate.hpp"
#include "sim/combat.hpp"
#include "sim/decide.hpp"
#include "sim/explore_plan.hpp"
#include "sim/loot.hpp"
#include "sim/move_knowledge.hpp"
#include "sim/observer.hpp"
#include "sim/trainer.hpp"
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
// negative), wall_w wide, with a gap in it from gap_y0 to gap_y1.
struct Floor {
    int wall_x = -1;
    int gap_y0 = 0;
    int gap_y1 = 0;
    int wall_w = 1;
};

bool floor_open(const void* ctx, int x, int y) {
    const auto* f = static_cast<const Floor*>(ctx);
    return x < f->wall_x || x >= f->wall_x + f->wall_w || (y >= f->gap_y0 && y < f->gap_y1);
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

    // Steps: never further than a click goes, never a step that stays put.
    const auto far = w.step_to({190, 20});
    check(far && std::abs(dist(*far, {20, 20}) - static_cast<float>(kAimCap)) <= 1.5f &&
              far->y == 20,
          "step: a far goal on a straight line, kAimCap of the way");
    const Floor thick{100, 150, 170, 4};
    const auto pinned_nav = make_nav(200, 200, thick);
    DistanceField pinned_field;
    pinned_field.build(pinned_nav, {101, 100}, 400.0f);
    const World pinned{cfg, act, *pinned_nav, t0(), {101, 100}, pinned_field, ahead, MoveModel{}};
    const auto out = pinned.step_to({40, 100});
    check(out && dist(*out, {101, 100}) >= 8.0f, "step: off a wall the player stands in");
}

void test_stall() {
    StallWatch s;
    auto t = t0();
    const TaskKey chest{TaskKind::Activate, 5, {10, 10}};
    check(!s.tick(chest, true, {0, 0}, t), "stall: first move");
    check(!s.tick(chest, true, {1, 0}, t + milliseconds(300)), "stall: not yet");
    check(s.tick(chest, true, {2, 0}, t + milliseconds(700)), "stall: moves that go nowhere");
    t += milliseconds(1000);
    check(!s.tick(chest, true, {0, 0}, t), "stall: watched again");
    check(!s.tick(chest, true, {10, 0}, t + milliseconds(700)), "stall: not while moving");
    check(!s.tick(chest, false, {10, 0}, t + milliseconds(1400)) &&
              !s.tick(chest, true, {10, 0}, t + milliseconds(1500)),
          "stall: anything but a move starts over");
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
    LifeSnapshot life;
    life.life.max = 1000;
    life.life.current = 1000;
    const auto find = [](const std::vector<Task>& tasks, std::int32_t id) -> const Task* {
        for (const auto& t : tasks) {
            if (t.key.id == id) {
                return &t;
            }
        }
        return nullptr;
    };
    // One tick: observe, then the tasks. `life` as set.
    const auto tick = [&](Combat& c, bool with_attack = true,
                          std::optional<GridPoint> guard = std::nullopt) {
        p.act.pos = p.pos;
        c.observe(p.cfg, p.act, &life, nullptr, p.nav.get(), p.memory, p.t, {});
        World w = p.world();
        w.attack = with_attack ? &attack : nullptr;
        w.careful = c.careful();
        w.guard = guard;
        std::vector<Task> tasks;
        const bool fighting = c.propose(w, p.memory, tasks);
        return std::make_pair(tasks, fighting);
    };
    const auto run = [&](Combat& c, const Task& task) {
        World w = p.world();
        w.attack = &attack;
        w.careful = c.careful();
        return c.run(w, task, p.memory);
    };

    {
        Combat c;
        auto [tasks, fighting] = tick(c);
        check(find(tasks, 1) == nullptr, "combat: an ignored one is no task");
        check(find(tasks, 2) != nullptr && find(tasks, 2)->worth == 3.0f && fighting,
              "combat: a Kill one, worth its rule");
        check(find(tasks, 3) == nullptr, "combat: an On the way one out of range is none");
        p.act.monsters[2].at = {80, 20};
        std::tie(tasks, fighting) = tick(c);
        check(find(tasks, 3) != nullptr, "combat: an On the way one in range is one attack");
        std::tie(tasks, fighting) = tick(c, false);
        check(find(tasks, 3) == nullptr, "combat: no attack, no On the way one");

        // The attack goes out; once it has taken longer than it is worth it is
        // given up.
        std::tie(tasks, fighting) = tick(c);
        const Intent hit = run(c, *find(tasks, 2));
        check(hit.what == Intent::Do::Cast && hit.skill == &attack, "combat: attacks in range");
        p.t += milliseconds(3100);
        std::tie(tasks, fighting) = tick(c);
        check(find(tasks, 2) != nullptr && find(tasks, 2)->why_not != nullptr,
              "combat: given up once it took longer than it is worth");

        // Given up, or ignored by the rules: still hit back while it hits.
        life.life.current = 950;
        p.t += milliseconds(100);
        std::tie(tasks, fighting) = tick(c);
        check(find(tasks, 2) != nullptr && find(tasks, 2)->why_not == nullptr,
              "self-defence: a given up one that hits");
        check(find(tasks, 1) != nullptr && find(tasks, 1)->why_not == nullptr,
              "self-defence: an ignored one in range");
        p.t += milliseconds(2000);
        std::tie(tasks, fighting) = tick(c);
        check(find(tasks, 1) == nullptr, "self-defence: over once nothing hits");
        // A scratch is not worth more than a second of exploring.
        life.life.current = 949;
        p.t += milliseconds(100);
        std::tie(tasks, fighting) = tick(c);
        check(find(tasks, 1) != nullptr && find(tasks, 1)->worth < find(tasks, 1)->cost_s,
              "self-defence: a scratch is worth less than exploring");
        p.t += milliseconds(2000);
        std::tie(tasks, fighting) = tick(c);

        // By the POI stayed by: every one, the given up one too, without limit.
        std::tie(tasks, fighting) = tick(c, true, GridPoint{60, 20});
        check(find(tasks, 1) != nullptr && find(tasks, 1)->why_not == nullptr &&
                  find(tasks, 2) != nullptr && find(tasks, 2)->why_not == nullptr &&
                  find(tasks, 2)->worth >= 100.0f,
              "guard: every monster by it, given up or not, without limit");
        p.t += milliseconds(30000);
        std::tie(tasks, fighting) = tick(c, true, GridPoint{60, 20});
        check(find(tasks, 2) != nullptr && find(tasks, 2)->why_not == nullptr,
              "guard: never given up");
    }
    {
        // Packs: a Kill one is priced with the Kill ones within pack_radius,
        // their worths against the detour and all their kill times.
        Combat c;
        life.life.current = 1000;
        p.cfg.pack_radius = 40;
        p.act.monsters = {monster(10, {200, 20}, kRarityMagic),
                          monster(11, {220, 20}, kRarityMagic),
                          monster(12, {210, 40}, kRarityNormal),
                          monster(13, {300, 20}, kRarityMagic)};
        auto [tasks, fighting] = tick(c);
        const Task* packed = find(tasks, 10);
        const Task* alone = find(tasks, 13);
        check(packed != nullptr && packed->worth == 6.0f && alone != nullptr &&
                  alone->worth == 3.0f,
              "pack: worth of the Kill ones within the radius");
        const float packed_cost = packed->cost_s;
        p.cfg.pack_radius = 0;
        std::tie(tasks, fighting) = tick(c);
        const Task* single = find(tasks, 10);
        check(single != nullptr && single->worth == 3.0f, "pack: radius 0 prices each alone");
        check(single != nullptr && std::abs(packed_cost - single->cost_s - 1.5f) < 0.01f,
              "pack: one detour, the kill times of all of them");
    }
    {
        // Stances: flee below flee_health until recover_health with nothing
        // coming in; careful below careful_health.
        Combat c;
        life.life.current = 1000;
        p.act.monsters = {monster(5, {150, 20}, kRarityMagic)};
        auto [tasks, fighting] = tick(c);
        check(!c.careful() && (tasks.empty() || tasks[0].key.kind != TaskKind::Leave),
              "stance: at ease at full health");
        life.life.current = 690;
        p.t += milliseconds(1500);
        std::tie(tasks, fighting) = tick(c);
        p.t += milliseconds(1500);
        std::tie(tasks, fighting) = tick(c);
        check(c.careful() && tasks[0].key.kind != TaskKind::Leave,
              "stance: careful below careful_health");
        check(find(tasks, 5) != nullptr && find(tasks, 5)->why_not != nullptr,
              "careful: no new fight with one out of range");
        life.life.current = 350;
        p.t += milliseconds(100);
        std::tie(tasks, fighting) = tick(c);
        check(tasks[0].key.kind == TaskKind::Leave && tasks[0].tier == Tier::Safety,
              "stance: flee below flee_health");
        life.life.current = 600;
        p.t += milliseconds(1500);
        std::tie(tasks, fighting) = tick(c);
        check(tasks[0].key.kind == TaskKind::Leave, "stance: still fleeing short of recover");
        life.life.current = 750;
        p.t += milliseconds(1500);
        std::tie(tasks, fighting) = tick(c);
        check(tasks.empty() || tasks[0].key.kind != TaskKind::Leave,
              "stance: done fleeing back at recover_health");

        // Damage that would empty health within 2s flees at any health.
        Combat d;
        life.life.current = 1000;
        tick(d);
        life.life.current = 600;
        p.t += milliseconds(100);
        std::tie(tasks, fighting) = tick(d);
        check(tasks[0].key.kind == TaskKind::Leave, "stance: flee from a burst");
    }
    {
        // Gliding: the attack, no move until it shows, then a step away from
        // it (in range) while it swings and after; the next attack glide_s
        // after the swing ends.
        Combat c;
        p.cfg.glide_s = 0.35f;
        life.life.current = 1000;
        p.pos = {100, 100};
        p.act.monsters = {monster(6, {110, 100}, kRarityMagic)};
        auto [tasks, fighting] = tick(c);
        Intent in = run(c, *find(tasks, 6));
        check(in.what == Intent::Do::Cast, "glide: attacks first");
        SkillsSnapshot sk;
        check(c.swinging(sk, p.t) && !c.can_move(), "glide: no move before the attack shows");
        sk.current_action = 1;
        sk.using_skill = true;
        p.t += milliseconds(50);
        check(c.swinging(sk, p.t) && c.can_move(), "glide: moves once the attack shows");
        std::tie(tasks, fighting) = tick(c);
        in = run(c, *find(tasks, 6));
        check(in.what == Intent::Do::Move && in.at.x < 100 && !in.move.travel,
              "glide: steps away from it while it swings");
        sk = SkillsSnapshot{};
        p.t += milliseconds(250);
        check(!c.swinging(sk, p.t), "glide: the swing ends with the hit");
        std::tie(tasks, fighting) = tick(c);
        in = run(c, *find(tasks, 6));
        check(in.what == Intent::Do::Move, "glide: on the move right after the hit");
        p.t += milliseconds(400);
        std::tie(tasks, fighting) = tick(c);
        in = run(c, *find(tasks, 6));
        check(in.what == Intent::Do::Cast, "glide: the next attack glide_s after the hit");

        // A fast attack with no glide: over as its clip ends, however short,
        // and the next goes out at once. The last swing's clip, finished and
        // still live as the next is cast, is not taken for the next one.
        p.cfg.glide_s = 0.0f;
        tick(c);
        sk.current_action = 1;
        sk.using_skill = true;
        sk.anim_duration = 0.15f;
        sk.anim_elapsed = 0.15f;
        p.t += milliseconds(30);
        check(c.swinging(sk, p.t), "fast: the last clip, done, is not this swing");
        sk.anim_elapsed = 0.03f;
        p.t += milliseconds(30);
        check(c.swinging(sk, p.t) && c.can_move(), "fast: the swing shows");
        sk.anim_elapsed = 0.12f;
        p.t += milliseconds(90);
        check(!c.swinging(sk, p.t), "fast: over as the clip ends, before the start grace");
        std::tie(tasks, fighting) = tick(c);
        in = run(c, *find(tasks, 6));
        check(in.what == Intent::Do::Cast, "fast: the next attack right away");
        p.pos = {20, 20};
    }
    {
        // A crowd is no worry until it shows it is one: at ease among them,
        // errands by them are no risk. Once hurt, careful (a while after
        // too), and an errand into them is a risk.
        Combat c;
        life.life.current = 1000;
        p.pos = {100, 100};
        p.act.monsters = {};
        for (int i = 0; i < 5; ++i) {
            p.act.monsters.push_back(monster(10 + i, {108, 96 + 2 * i}, kRarityNormal));
        }
        auto [tasks, fighting] = tick(c);
        check(!c.careful() && (tasks.empty() || tasks[0].key.kind != TaskKind::Leave),
              "crowd: at ease while they do nothing");
        Task near = make_task(TaskKind::Activate, 1, 5.0f, 1.0f);
        near.at = {108, 100};
        Task far = make_task(TaskKind::Activate, 2, 5.0f, 1.0f);
        far.at = {100, 180};
        check(c.errand_risk(p.act, near) == c.errand_risk(p.act, far),
              "crowd: an errand by them no risk while at ease");
        life.life.current = 650;
        p.t += milliseconds(100);
        tick(c);
        check(c.careful(), "crowd: careful once hurt");
        check(c.errand_risk(p.act, near) > c.errand_risk(p.act, far) + 5.0f,
              "crowd: then an errand into them is a risk");
        life.life.current = 1000;
        p.act.monsters = {};
        p.t += milliseconds(1000);
        tick(c);
        check(c.careful(), "crowd: still careful a moment after");
        p.t += milliseconds(2600);
        tick(c);
        check(!c.careful(), "crowd: at ease once it has passed");
        p.pos = {20, 20};
    }
    {
        // Walking: round a body in the way, not into it.
        p.act.monsters = {monster(50, {110, 100}, kRarityNormal)};
        const GridPoint at = sidestep(p.act, *nav, {100, 100}, {180, 100});
        check(at.y != 100 && at.x > 100, "sidestep: round one in the way");
        check(sidestep(p.act, *nav, {100, 100}, {100, 180}) == GridPoint{100, 180},
              "sidestep: straight on when the way is clear");
    }
    {
        // One monster on top of the player, by a wall: no crowd, not pinned;
        // it glides off instead.
        const auto walled = make_nav(400, 200, Floor{104, 0, 0, 10});
        Play q(walled);
        q.cfg = p.cfg;
        q.pos = {100, 100};
        q.act.pos = q.pos;
        q.act.monsters = {monster(40, {102, 104}, kRarityUnique)};
        Combat c;
        c.observe(q.cfg, q.act, &life, nullptr, q.nav.get(), q.memory, q.t, {});
        World w = q.world();
        w.attack = &attack;
        std::vector<Task> tasks;
        c.propose(w, q.memory, tasks);
        check(!tasks.empty() && tasks[0].key.kind != TaskKind::Leave,
              "pinned: not by one monster, wall or not");
    }
    {
        // Monsters all round: no flight while they do nothing; once they hit,
        // fleeing (at any health). With no gap it fights its way out; with one
        // it goes through it.
        Combat c;
        life.life.current = 1000;
        p.pos = {100, 100};
        p.act.monsters = {};
        for (int i = 0; i < 8; ++i) {
            const float a = 6.2831853f * static_cast<float>(i) / 8.0f;
            p.act.monsters.push_back(
                monster(30 + i,
                        {100 + static_cast<int>(std::lround(std::cos(a) * 6.0f)),
                         100 + static_cast<int>(std::lround(std::sin(a) * 6.0f))},
                        kRarityNormal));
        }
        auto [tasks, fighting] = tick(c);
        check(tasks.empty() || tasks[0].key.kind != TaskKind::Leave,
              "pinned: no flight while they do nothing");
        life.life.current = 900;
        p.t += milliseconds(100);
        std::tie(tasks, fighting) = tick(c);
        check(!tasks.empty() && tasks[0].key.kind == TaskKind::Leave,
              "pinned: flees once they hit, at any health");
        Intent in = run(c, tasks[0]);
        check(in.what == Intent::Do::Cast && in.mode == PilotMode::Leave,
              "pinned: no gap, fights its way out");
        // Those to the west gone: out that way.
        std::vector<Monster> east;
        for (const auto& m : p.act.monsters) {
            if (m.at.x >= 100) {
                east.push_back(m);
            }
        }
        p.act.monsters = east;
        Combat d;
        std::tie(tasks, fighting) = tick(d);
        life.life.current = 300;
        p.t += milliseconds(100);
        std::tie(tasks, fighting) = tick(d);
        in = run(d, tasks[0]);
        check(in.what == Intent::Do::Move && in.mode == PilotMode::Leave && in.at.x < 100,
              "flee: through the gap");
        p.pos = {20, 20};
    }
    {
        // Fleeing goes back the way it came.
        Combat c;
        life.life.current = 1000;
        p.act.monsters = {};
        for (int x = 20; x <= 200; x += 10) {
            p.pos = {x, 100};
            p.t += milliseconds(200);
            tick(c);
        }
        p.act.monsters = {monster(7, {225, 100}, kRarityMagic), monster(8, {215, 120}, kRarityMagic)};
        life.life.current = 300;
        p.t += milliseconds(100);
        auto [tasks, fighting] = tick(c);
        const Intent in = run(c, tasks[0]);
        check(in.what == Intent::Do::Move && in.mode == PilotMode::Leave && in.at.x < 200,
              "flee: back along the trail, away from them");
        p.pos = {20, 20};
    }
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

    // The click, the walk (ending at `player_at`) taken to be over, then the
    // judgement.
    bool round(GridPoint player_at) {
        using namespace std::chrono_literals;
        p.pos = {0, 0};
        const bool clicked = clicks(p.step(looter), 7);
        p.t += 160ms;
        p.pos = player_at;
        p.step(looter);
        p.t += 160ms;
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
        check(!run.round({0, 0}) && !Looter::stopped(run.p.memory),
              "looter: left alone after three, looting goes on");
    }
    {
        // A walk that ended by the item, which is still there, did fail.
        LootRun run;
        check(run.round({58, 0}) && run.round({58, 0}) && !Looter::stopped(run.p.memory),
              "looter: one failure goes on");
        run.round({58, 0});
        check(Looter::stopped(run.p.memory), "looter: two failures stop it");
    }
    {
        // Something else winning by the item is no failed pickup.
        LootRun run;
        for (int i = 0; i < 2; ++i) {
            using namespace std::chrono_literals;
            run.p.pos = {0, 0};
            check(clicks(run.p.step(run.looter), 7), "looter preempted: clicked");
            run.p.pos = {58, 0};
            run.looter.preempted(run.p.pos);
            run.p.t += 700ms;
        }
        run.p.step(run.looter);
        check(!Looter::stopped(run.p.memory), "looter: preempted by the item is no failure");
    }
    {
        // A walk that does not show as Interact is still on while the player
        // gets closer.
        LootRun run;
        check(clicks(run.p.step(run.looter), 7), "looter walk: clicked");
        for (int i = 0; i < 30; ++i) {
            run.p.t += milliseconds(33);
            run.p.pos.x += 2;
            run.p.step(run.looter);
        }
        check(run.looter.walking(), "looter walk: on while getting closer");
        run.p.t += milliseconds(200);
        run.p.step(run.looter);
        check(!run.looter.walking(), "looter walk: over once it stops");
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
    // One tick as the Pilot runs it: the Activator's tasks, exploring, a fight
    // while `fighting`; what the winner did.
    std::vector<std::int32_t> offered_ids;
    const auto tick = [&](Activator& a, bool fighting = false,
                          bool busy = false) -> std::pair<TaskKey, Intent> {
        p.fighting = fighting;
        p.interacting = busy;
        const World w = p.world();
        std::vector<Task> tasks;
        a.propose(w, p.memory, tasks);
        offered_ids.clear();
        for (const auto& t : tasks) {
            if (t.key.kind == TaskKind::Activate) {
                offered_ids.push_back(t.key.id);
            }
        }
        tasks.push_back(explore_task());
        if (fighting) {
            tasks.push_back(make_task(TaskKind::Kill, 99, 1.5f, 1.0f));
        }
        const auto d = p.arbiter.choose(std::move(tasks), Lock::Free, p.t);
        const Task& task = d.tasks[static_cast<std::size_t>(d.chosen)];
        if (task.key.kind == TaskKind::Explore || task.key.kind == TaskKind::Kill) {
            return {task.key, Intent{}};
        }
        return {task.key, a.run(w, task, p.memory)};
    };
    // Left: neither stayed by nor clicked.
    const auto left = [](const std::pair<TaskKey, Intent>& step) {
        return step.first.kind != TaskKind::Guard && step.second.what != Intent::Do::Interact;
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
    // The POIs offered on the last tick, wanted now or not.
    const auto offered = [&] { return offered_ids; };
    const auto fresh = [&] {
        p.memory.reset();
        p.arbiter.reset();
    };

    {
        Activator a;
        p.act.pois = {chest_poi(1, MapPoiKind::Chest, 6)};
        check(exploring(tick(a)) && offered().empty(),
              "activate: nothing while every kind is off");
        policy(MapPoiKind::Chest) = ActivatePolicy::On;
        // Every one of a kind that is on, unopened and clickable is a task,
        // priced by its detour.
        p.act.pois = {chest_poi(1, MapPoiKind::Chest, 7), chest_poi(2, MapPoiKind::Chest, 4),
                      chest_poi(3, MapPoiKind::Strongbox, 1), chest_poi(4, MapPoiKind::Chest, 2),
                      chest_poi(5, MapPoiKind::Chest, 3), chest_poi(6, MapPoiKind::Chest, 40)};
        p.act.pois[3].opened = true;
        p.act.pois[4].targetable = false;
        check(!clicks(tick(a, true), 2), "activate: nothing while a monster is fought");
        check(offered() == std::vector<std::int32_t>{1, 2, 6}, "activate: the wanted ones offered");
        p.t += milliseconds(400);
        auto step = tick(a);
        check(clicks(step, 2), "activate: the nearest clicked");

        // It opens: not clicked again, the next one is; a far one is not
        // worth the detour.
        p.act.pois[1].opened = true;
        p.act.pois[1].targetable = false;
        step = settle(a);
        check(clicks(step, 1), "activate: on to the next after an opened one");
        p.act.pois[0].opened = true;
        step = settle(a);
        check(exploring(step), "activate: a far one is not worth its detour");
    }
    {
        // Not through a wall.
        fresh();
        Play walled(make_nav(400, 40, Floor{30, 0, 0}));
        walled.cfg = cfg;
        walled.act.pois = {chest_poi(1, MapPoiKind::Chest, 15)};
        Activator a;
        const World w = walled.world();
        std::vector<Task> tasks;
        a.propose(w, walled.memory, tasks);
        check(std::none_of(tasks.begin(), tasks.end(),
                           [&](const Task& t) {
                               return a.run(w, t, walled.memory).what == Intent::Do::Interact;
                           }),
              "activate: not through a wall");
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
        // A strongbox is a task until clicked; then it is stayed by (and
        // guarded) through its fight until it is open and nothing has been
        // fought for a while. Nothing else is clicked meanwhile.
        fresh();
        Activator a;
        policy(MapPoiKind::Strongbox) = ActivatePolicy::On;
        p.act.pois = {chest_poi(1, MapPoiKind::Strongbox, 6),
                      chest_poi(2, MapPoiKind::Strongbox, 120)};
        check(clicks(tick(a), 1), "strongbox: clicked");
        check(offered() == std::vector<std::int32_t>{1, 2}, "strongbox: both offered");
        check(a.guarding() && *a.guarding() == p.act.pois[0].at, "strongbox: guarded");
        p.act.pois[0].encounter = true;
        auto step = settle(a);
        check(step.first.kind == TaskKind::Guard, "strongbox: stayed by while its fight is on");
        check(offered() == std::vector<std::int32_t>{2}, "strongbox: not offered once it took");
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
        // A chest an encounter holds shut (as the cursed treasures did) goes
        // untargetable for its fight, then is clicked again, not before the
        // fight is over.
        fresh();
        Activator a;
        policy(MapPoiKind::Heist) = ActivatePolicy::On;
        p.act.pois = {chest_poi(1, MapPoiKind::Heist, 6)};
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
        policy(MapPoiKind::Shrine) = ActivatePolicy::On;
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
        policy(MapPoiKind::Essence) = ActivatePolicy::On;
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
        policy(MapPoiKind::Heist) = ActivatePolicy::On;
        p.act.pois = {chest_poi(1, MapPoiKind::Heist, 6)};
        p.act.pois[0].encounter = true;
        check(clicks(tick(a), 1), "stay: clicked");
        p.act.pois[0].encounter = false;
        settle(a);
        check(run(a, 59000, true).first.kind == TaskKind::Guard,
              "stay: stayed by for most of a minute");
        check(left(run(a, 2000, true)) && offered().empty(),
              "stay: left, and not offered again");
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
        check(left(run(a, 2000, true)), "stay 10s: left");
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
        check(exploring(run(a, 2000)) && offered().empty(), "idle: left, and done");
    }
}

}  // namespace

void test_move_knowledge() {
    // A leap cast fresh (0.333s) and chained (0.46s): only the chained is
    // its use time.
    MoveKnowledge k;
    MoveRecord r;
    r.skill = 7;
    r.out = true;
    r.attack_s = 0.649f;
    r.from = {0, 0};
    r.takeoff = {0, 0};
    r.aim = {75, 0};
    r.went = 53.0f;
    r.flight_s = 0.333f;
    r.since_travel = 0.53f;
    k.learn(r);
    check(k.travel(7).use.count() == 0, "knowledge: a fresh use is not the use time");
    check(k.travel(7).reach.count() == 1, "knowledge: aimed past it, a sample of the reach");
    r.since_travel = 0.0f;
    r.flight_s = 0.46f;
    k.learn(r);
    check(k.travel(7).use.count() == 1 && k.travel(7).use.value() > kTravelUse,
          "knowledge: a chained use is");
    check(k.travel(8).use.value() == kTravelUse, "knowledge: another skill, the priors");
    // Held by the recovery: over when it went out, less the usual delay.
    r.after_land = 0.0f;
    r.takeoff_s = 0.194f;
    k.learn(r);
    check(k.travel(7).recover.count() == 1 && k.travel(7).recover.value() < kTravelRecover,
          "knowledge: a held cast is a sample of the recovery");
    // Not held, later than the estimate: no news.
    r.after_land = 0.3f;
    r.takeoff_s = 0.035f;
    k.learn(r);
    check(k.travel(7).recover.count() == 1, "knowledge: a late cast is not");
    // Aimed short of its reach: the share of the aim.
    r.aim = {30, 0};
    r.went = 26.0f;
    k.learn(r);
    check(k.travel(7).share.count() == 1, "knowledge: aimed short, a sample of the share");
    // Read back from its log line.
    const auto line = read_move(
        R"({"t":1.0,"area":1,"ev":"travel","v":1,"trial":true,"skill":7,"from":[0,0],)"
        R"("aim":[75,0],"aimed":75,"out":true,"since_travel":0.1,"attack_s":0.649,)"
        R"("takeoff_s":0.035,"takeoff":[0,0],"flight_s":0.46,"blinked":false,)"
        R"("stalled":false,"stood_s":0.13,"landed":[54,0],"went":54,"move_speed":20,)"
        R"("travel_distance":0,"window_s":1.0,"end":[70,0]})");
    check(line && !line->blink && line->skill == 7 && line->since_travel > 0.0f &&
              line->since_blink < 0.0f && line->after_land < 0.0f && line->went == 54.0f,
          "knowledge: a record read back from the log");
    check(!read_move(R"({"t":1.0,"area":1,"ev":"travel","trial":true,"skill":7})"),
          "knowledge: a record of another version is not");
}

void test_trainer() {
    AutoPlayConfig cfg;
    ActivitySnapshot act;
    MoveModel model;
    model.travel = {true, 120.0f, 62.0f, kTravelMinUse, kTravelCast, 0.1f, 0.0f};
    model.blink = {true, 0.0f, 55.0f, kBlinkMinUse, kBlinkCast, 0.0f, 3.0f};

    // Open ground: a trial, cast as it says, walked on along its line.
    const auto open = make_nav(500, 500);
    DistanceField around;
    around.build(open, {250, 250}, 300.0f);
    DistanceField ahead;
    const World w{cfg, act, *open, t0(), {250, 250}, around, ahead, model};
    Trainer tr;
    tr.start();
    check(tr.total() == 4 * (4 + 6 + 2 + 4), "trainer: every direction, distance and chain");
    TrainerMover m{false, 0, 0, true, true, true};
    std::vector<Task> tasks;
    tr.propose(w, m, tasks);
    check(tasks.size() == 1 && tasks[0].key.kind == TaskKind::Learn, "trainer: a trial on offer");
    const Intent in = tr.run(w);
    check(in.what == Intent::Do::Move && in.trial != nullptr && !in.move.travel &&
              !in.move.blink,
          "trainer: the trial goes to the Mover, nothing else is cast");
    const MoveTrial trial = *in.trial;
    check(std::abs(dist(along(w.pos, trial.angle_deg, trial.dist), w.pos) - trial.dist) <= 1.0f,
          "trainer: aimed as far out as the trial says");
    check(dist(in.at, w.pos) > trial.dist || trial.blink,
          "trainer: walks on past where it lands");
    const int left = tr.left();
    // Cast, measured, done: the next one.
    m = {true, 1, 0, true, true, true};
    tasks.clear();
    tr.propose(w, m, tasks);
    check(tr.run(w).trial == nullptr, "trainer: not cast again while measured");
    m = {false, 1, 1, true, true, true};
    tasks.clear();
    tr.propose(w, m, tasks);
    check(tr.left() == left - 1 && tr.run(w).trial != nullptr, "trainer: on to the next");

    // Fighting: no trials.
    World fight = w;
    fight.fighting = true;
    tasks.clear();
    tr.propose(fight, m, tasks);
    check(tasks.empty(), "trainer: none while fighting");

    // Walled in: to open ground, else over.
    const auto boxed = make_nav(40, 40);
    DistanceField near_wall;
    near_wall.build(boxed, {20, 20}, 300.0f);
    const World cramped{cfg, act, *boxed, t0(), {20, 20}, near_wall, ahead, model};
    Trainer stuck;
    stuck.start();
    tasks.clear();
    stuck.propose(cramped, {false, 0, 0, true, true, true}, tasks);
    check(stuck.done(), "trainer: over when nowhere is open enough");

    // Picked in the open, the player then somewhere its line is not: put
    // back, not cast into the wall.
    Trainer drift;
    drift.start();
    tasks.clear();
    drift.propose(w, {false, 0, 0, true, true, true}, tasks);
    check(drift.run(w).trial != nullptr, "trainer: picked in the open");
    tasks.clear();
    drift.propose(cramped, {false, 0, 0, true, true, true}, tasks);
    check(drift.run(cramped).trial == nullptr && drift.left() == drift.total(),
          "trainer: put back when its line is no longer open");

    const Floor wall{100, 0, 0, 1};
    const auto half = make_nav(500, 500, wall);
    DistanceField by_wall;
    by_wall.build(half, {95, 250}, 300.0f);
    const World edge{cfg, act, *half, t0(), {95, 250}, by_wall, ahead, model};
    Trainer walk;
    walk.start();
    tasks.clear();
    walk.propose(edge, {false, 0, 0, true, true, true}, tasks);
    const Intent go = walk.run(edge);
    check(!walk.done() && tasks.size() == 1, "trainer: what cannot be done here is done elsewhere");
    check(go.trial != nullptr || (go.what == Intent::Do::Move && go.at.x < 95),
          "trainer: a trial that fits, or away from the wall");

    // Without a blink bound, only the travel skill's.
    Trainer no_blink;
    no_blink.start();
    tasks.clear();
    no_blink.propose(w, {false, 0, 0, true, false, false}, tasks);
    check(no_blink.left() == 4 * (4 + 6), "trainer: no blink, no blink trials");
}

void test_decide() {
    test_move_knowledge();
    test_trainer();
    test_arbiter();
    test_distance_field();
    test_stall();
    test_combat();
    test_looter();
    test_activate();
}
