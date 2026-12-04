#include "toy_world.hpp"

#include "game/json_line.hpp"
#include "game/offsets.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>

namespace poe::sim {
namespace {

// The player's entity id, and what the snapshots have for addresses: any
// non-zero value says "there is one".
constexpr std::int32_t kPlayerId = 1;
constexpr std::uintptr_t kSome = 0x1000;
constexpr std::uint16_t kMoveKey = 1;
constexpr std::uint16_t kAttackKey = 2;

double dist_to(double ax, double ay, double bx, double by) {
    return std::sqrt((ax - bx) * (ax - bx) + (ay - by) * (ay - by));
}

double centre(std::int32_t cell) {
    return static_cast<double>(cell) + 0.5;
}

}  // namespace

std::shared_ptr<WalkMap> ToyWorld::room(int w, int h, int margin) {
    auto walk = std::make_shared<WalkMap>();
    walk->width = w;
    walk->height = h;
    walk->bytes_per_row = (w + 1) / 2;
    walk->min_walk = 1;
    // Floor is 5, the most the game's grid has.
    walk->packed.assign(static_cast<std::size_t>(walk->bytes_per_row) * h, 0x55);
    wall(*walk, 0, 0, w, margin);
    wall(*walk, 0, h - margin, w, h);
    wall(*walk, 0, 0, margin, h);
    wall(*walk, w - margin, 0, w, h);
    return walk;
}

void ToyWorld::wall(WalkMap& walk, int x0, int y0, int x1, int y1) {
    for (int y = (std::max)(y0, 0); y < (std::min)(y1, walk.height); ++y) {
        for (int x = (std::max)(x0, 0); x < (std::min)(x1, walk.width); ++x) {
            auto& b = walk.packed[static_cast<std::size_t>(y) * walk.bytes_per_row + x / 2];
            b = static_cast<std::uint8_t>((x & 1) != 0 ? b & 0x0F : b & 0xF0);
        }
    }
}

std::optional<ToyWorld::Layout> ToyWorld::layout(const std::string& stem) {
    std::ifstream meta(stem + ".json");
    std::ifstream bytes(stem + ".walk", std::ios::binary);
    if (!meta || !bytes) {
        return std::nullopt;
    }
    std::string text((std::istreambuf_iterator<char>(meta)), {});
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
    }
    const auto json = JsonLine::parse(text);
    if (!json) {
        return std::nullopt;
    }
    const auto w = json->integer("width");
    const auto h = json->integer("height");
    const auto row = json->integer("bytes_per_row");
    const auto min_walk = json->integer("min_walk");
    const auto start = json->point("start");
    if (!w || !h || !row || !min_walk || !start) {
        return std::nullopt;
    }
    Layout l;
    l.walk = std::make_shared<WalkMap>();
    l.walk->width = static_cast<int>(*w);
    l.walk->height = static_cast<int>(*h);
    l.walk->bytes_per_row = static_cast<int>(*row);
    l.walk->min_walk = static_cast<std::uint8_t>(*min_walk);
    l.walk->packed.assign(std::istreambuf_iterator<char>(bytes), {});
    if (l.walk->packed.size() < static_cast<std::size_t>(*row) * static_cast<std::size_t>(*h)) {
        return std::nullopt;
    }
    l.start = *start;
    return l;
}

ToyWorld::ToyWorld(std::shared_ptr<const WalkMap> walk, GridPoint start)
    : walk_(std::move(walk)), px_(centre(start.x)), py_(centre(start.y)) {
    SkillSnapshot move;
    move.address = kSome;
    move.control = kSome;
    move.id = off::kSkillIdMove;
    move.key = kMoveKey;
    move.id_name = "Move";
    move.name = "Move";
    move.granted = true;
    SkillSnapshot hit;
    hit.address = kSome + 1;
    hit.control = kSome;
    hit.id = kAttackSkill;
    hit.key = kAttackKey;
    hit.id_name = kAttackId;
    hit.name = "Toy Attack";
    hit.granted = true;
    skills_.skills = {move, hit};
    life_now_ = life_max;
    lowest_life = life_max;
    snapshot();
}

std::int32_t ToyWorld::add_monster(GridPoint at, std::uint8_t rarity, int life) {
    ToyMonster m;
    m.id = next_id_++;
    m.x = centre(at.x);
    m.y = centre(at.y);
    m.rarity = rarity;
    m.life = life;
    m.life_max = life;
    monsters_.push_back(std::move(m));
    snapshot();
    return monsters_.back().id;
}

ToyMonster* ToyWorld::monster(std::int32_t id) {
    for (auto& m : monsters_) {
        if (m.id == id) {
            return &m;
        }
    }
    return nullptr;
}

std::int32_t ToyWorld::add_item(GridPoint at, std::string name, std::uint8_t rarity,
                                std::string path) {
    Item it;
    it.item.id = next_id_++;
    it.item.at = at;
    it.item.name = std::move(name);
    it.item.rarity = rarity;
    it.item.path = std::move(path);
    items_.push_back(std::move(it));
    snapshot();
    return items_.back().item.id;
}

std::int32_t ToyWorld::add_chest(GridPoint at, MapPoiKind kind, std::vector<std::string> drops) {
    Chest c;
    c.poi.id = next_id_++;
    c.poi.at = at;
    c.poi.kind = kind;
    c.drops = std::move(drops);
    chests_.push_back(std::move(c));
    snapshot();
    return chests_.back().poi.id;
}

ToyWorld::Clock::time_point ToyWorld::now() const {
    // Not zero: a zero time point means "never" throughout the Sim.
    return Clock::time_point{} + std::chrono::hours(1) +
           std::chrono::microseconds(static_cast<std::int64_t>(tick_) * 1000000 / 30);
}

void ToyWorld::place(GridPoint at) {
    px_ = centre(at.x);
    py_ = centre(at.y);
    act_ = Act::Idle;
    held_move_.reset();
    snapshot();
}

void ToyWorld::cast(const SkillSnapshot& skill, GridPoint at) {
    calls.push_back({tick_, 'c', at, 0});
    furthest_aim = (std::max)(furthest_aim, dist(pos(), at));
    if (skill.id == kAttackSkill) {
        pending_.push_back({'c', at, 0});
    }
}

void ToyWorld::move(std::uint16_t move_key, GridPoint at) {
    calls.push_back({tick_, 'm', at, 0});
    furthest_aim = (std::max)(furthest_aim, dist(pos(), at));
    if (move_key == kMoveKey) {
        pending_.push_back({'m', at, 0});
    }
}

void ToyWorld::interact(std::int32_t entity_id, GridPoint at) {
    calls.push_back({tick_, 'i', at, entity_id});
    pending_.push_back({'i', at, entity_id});
}

int ToyWorld::count(char what) const {
    return static_cast<int>(std::count_if(calls.begin(), calls.end(),
                                          [&](const Call& c) { return c.what == what; }));
}

bool ToyWorld::was_killed(std::int32_t id) const {
    return std::find(killed.begin(), killed.end(), id) != killed.end();
}

bool ToyWorld::was_picked_up(std::int32_t id) const {
    return std::find(picked_up.begin(), picked_up.end(), id) != picked_up.end();
}

bool ToyWorld::was_opened(std::int32_t id) const {
    return std::find(opened.begin(), opened.end(), id) != opened.end();
}

void ToyWorld::set_out(GridPoint to) {
    way_.clear();
    way_i_ = 0;
    const GridPoint from = pos();
    if (!walk_->walkable(to.x, to.y)) {
        return;
    }
    // Straight, where every cell under the line is floor.
    const double tx = centre(to.x);
    const double ty = centre(to.y);
    const double d = dist_to(px_, py_, tx, ty);
    bool straight = true;
    for (double at = 0.0; at < d && straight; at += 0.25) {
        straight = walk_->walkable(static_cast<int>(px_ + (tx - px_) * at / d),
                                   static_cast<int>(py_ + (ty - py_) * at / d));
    }
    if (straight) {
        way_.push_back(to);
        return;
    }
    // Round what is in between: the shortest way over the cells of the box
    // about both ends, kWalkRound wider (a diagonal step needs both cells
    // beside it open, as in the walk grid's own graph).
    const int x0 = (std::min)(from.x, to.x) - kWalkRound;
    const int y0 = (std::min)(from.y, to.y) - kWalkRound;
    const int w = (std::max)(from.x, to.x) + kWalkRound - x0 + 1;
    const int h = (std::max)(from.y, to.y) + kWalkRound - y0 + 1;
    const auto index = [&](GridPoint p) { return (p.y - y0) * w + (p.x - x0); };
    std::vector<int> prev(static_cast<std::size_t>(w) * h, -1);
    std::vector<GridPoint> queue{to};
    prev[static_cast<std::size_t>(index(to))] = index(to);
    constexpr int kSteps[8][2] = {{1, 0}, {-1, 0}, {0, 1},  {0, -1},
                                  {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
    // From the click back to the player, so the way reads forward.
    for (std::size_t head = 0; head < queue.size() && prev[static_cast<std::size_t>(index(from))] < 0;
         ++head) {
        const GridPoint p = queue[head];
        for (const auto& s : kSteps) {
            const GridPoint q{p.x + s[0], p.y + s[1]};
            if (q.x < x0 || q.y < y0 || q.x >= x0 + w || q.y >= y0 + h ||
                prev[static_cast<std::size_t>(index(q))] >= 0 || !walk_->walkable(q.x, q.y) ||
                (s[0] != 0 && s[1] != 0 &&
                 (!walk_->walkable(p.x + s[0], p.y) || !walk_->walkable(p.x, p.y + s[1])))) {
                continue;
            }
            prev[static_cast<std::size_t>(index(q))] = index(p);
            queue.push_back(q);
        }
    }
    if (prev[static_cast<std::size_t>(index(from))] < 0) {
        return;
    }
    for (int at = index(from); at != index(to);) {
        at = prev[static_cast<std::size_t>(at)];
        way_.push_back({x0 + at % w, y0 + at / w});
    }
}

bool ToyWorld::walk_on(double len) {
    while (len > 1e-9 && way_i_ < way_.size()) {
        const double tx = centre(way_[way_i_].x);
        const double ty = centre(way_[way_i_].y);
        const double d = dist_to(px_, py_, tx, ty);
        const double step = (std::min)(len, d);
        if (d > 1e-9) {
            px_ += (tx - px_) / d * step;
            py_ += (ty - py_) / d * step;
            walked += step;
            len -= step;
        }
        if (step >= d) {
            ++way_i_;
        }
    }
    return way_i_ < way_.size();
}

void ToyWorld::hit_lands() {
    for (auto& m : monsters_) {
        if (dist_to(m.x, m.y, centre(target_.x), centre(target_.y)) <= attack.radius) {
            m.life -= static_cast<int>(
                std::lround(static_cast<float>(attack.damage) * (1.0f - m.resist)));
        }
    }
    for (auto it = monsters_.begin(); it != monsters_.end();) {
        if (it->life > 0) {
            ++it;
            continue;
        }
        killed.push_back(it->id);
        if (!it->drop.empty()) {
            Item drop;
            drop.item.id = next_id_++;
            drop.item.at = {static_cast<int>(it->x), static_cast<int>(it->y)};
            drop.item.name = it->drop;
            drop.item.path = "Metadata/Items/Currency/CurrencyToy";
            items_.push_back(std::move(drop));
        }
        it = monsters_.erase(it);
    }
}

void ToyWorld::arrive() {
    for (auto it = items_.begin(); it != items_.end(); ++it) {
        if (it->item.id == interact_id_) {
            picked_up.push_back(it->item.id);
            items_.erase(it);
            return;
        }
    }
    for (auto& c : chests_) {
        if (c.poi.id == interact_id_ && !c.poi.opened) {
            c.poi.opened = true;
            c.poi.targetable = false;
            opened.push_back(c.poi.id);
            for (const auto& name : c.drops) {
                Item drop;
                drop.item.id = next_id_++;
                drop.item.at = c.poi.at;
                drop.item.name = name;
                drop.item.path = "Metadata/Items/Currency/CurrencyToy";
                items_.push_back(std::move(drop));
            }
            return;
        }
    }
}

void ToyWorld::step() {
    // The calls of the tick, in order: the last one stands.
    for (const auto& p : std::exchange(pending_, {})) {
        if (p.what == 'm') {
            if (act_ == Act::Swing) {
                held_move_ = p.at;
            } else {
                act_ = Act::Walk;
                set_out(p.at);
            }
        } else if (p.what == 'c') {
            if (act_ == Act::Swing) {
                ++dropped_casts;
            } else {
                act_ = Act::Swing;
                target_ = p.at;
                swing_s_ = 0.0f;
                swing_hit_ = false;
                held_move_.reset();
            }
        } else if (act_ != Act::Swing) {
            act_ = Act::Interact;
            target_ = p.at;
            interact_id_ = p.entity;
            set_out(p.at);
        }
    }

    const double stride = static_cast<double>(walk_speed) * kTick;
    switch (act_) {
        case Act::Idle:
            break;
        case Act::Walk:
            if (!walk_on(stride)) {
                act_ = Act::Idle;
            }
            break;
        case Act::Swing:
            swing_s_ += kTick;
            if (!swing_hit_ && swing_s_ >= attack.time_s * attack.hit_at) {
                swing_hit_ = true;
                hit_lands();
            }
            if (swing_hit_ && held_move_) {
                // The move held through the swing cuts what is left of it.
                act_ = Act::Walk;
                set_out(*held_move_);
                held_move_.reset();
            } else if (swing_s_ >= attack.time_s) {
                act_ = Act::Idle;
            }
            break;
        case Act::Interact: {
            const auto there = [&] {
                return dist_to(px_, py_, centre(target_.x), centre(target_.y)) <= kTouch;
            };
            // There, or no way on (the walk was cut short).
            if (there() || !walk_on(stride)) {
                if (there()) {
                    arrive();
                }
                act_ = Act::Idle;
            }
            break;
        }
    }

    double hurt = 0.0;
    for (auto& m : monsters_) {
        const double d = dist_to(m.x, m.y, px_, py_);
        if (m.speed > 0.0f && d <= m.aggro && d > kMelee * 0.8) {
            const double step = (std::min)(static_cast<double>(m.speed) * kTick, d);
            const double nx = m.x + (px_ - m.x) / d * step;
            const double ny = m.y + (py_ - m.y) / d * step;
            if (walk_->walkable(static_cast<int>(nx), static_cast<int>(ny))) {
                m.x = nx;
                m.y = ny;
            }
        }
        if (dist_to(m.x, m.y, px_, py_) <= kMelee) {
            hurt += static_cast<double>(m.hit) * kTick;
        }
    }
    life_now_ = (std::min)(static_cast<double>(life_max),
                           life_now_ - hurt + static_cast<double>(regen) * kTick);
    life_now_ = (std::max)(life_now_, 0.0);
    lowest_life = (std::min)(lowest_life, static_cast<int>(life_now_));

    ++tick_;
    snapshot();
}

void ToyWorld::snapshot() {
    const GridPoint at = pos();
    activity_.valid = true;
    activity_.player_id = kPlayerId;
    activity_.pos = at;
    activity_.walk = walk_;
    activity_.monsters.clear();
    activity_.awake = 0;
    for (const auto& m : monsters_) {
        const GridPoint p{static_cast<int>(m.x), static_cast<int>(m.y)};
        const int d = square_dist(p, at);
        if (d > kKnownRange) {
            continue;
        }
        Monster out;
        out.id = m.id;
        out.at = p;
        out.rarity = m.rarity;
        out.life = m.life;
        out.life_max = m.life_max;
        out.asleep = d > kAwakeRange;
        activity_.awake += out.asleep ? 0 : 1;
        activity_.monsters.push_back(std::move(out));
    }
    activity_.ground_items.clear();
    for (auto& it : items_) {
        it.seen = it.seen || square_dist(it.item.at, at) <= kKnownRange;
        if (it.seen) {
            activity_.ground_items.push_back(it.item);
        }
    }
    activity_.pois.clear();
    for (auto& c : chests_) {
        c.seen = c.seen || square_dist(c.poi.at, at) <= kKnownRange;
        if (c.seen) {
            activity_.pois.push_back(c.poi);
        }
    }

    skills_.current_action = act_ == Act::Idle ? 0 : kSome;
    skills_.current_skill_id = act_ == Act::Walk       ? off::kSkillIdMove
                               : act_ == Act::Swing    ? kAttackSkill
                               : act_ == Act::Interact ? off::kSkillIdInteract
                                                       : std::int16_t{0};
    skills_.using_skill = act_ == Act::Swing;
    skills_.anim_elapsed = act_ == Act::Swing ? swing_s_ : 0.0f;
    skills_.anim_duration = act_ == Act::Swing ? attack.time_s : 0.0f;
    auto& hit = skills_.skills[1];
    hit.stats.values[static_cast<std::size_t>(Stat::AttacksPerSecond)] =
        static_cast<int>(std::lround(100.0f / attack.time_s));
    hit.stats.values[static_cast<std::size_t>(Stat::DamagePerSecond)] =
        static_cast<int>(std::lround(100.0f * static_cast<float>(attack.damage) / attack.time_s));

    life_.address = kSome;
    life_.life.max = life_max;
    life_.life.current = static_cast<std::int32_t>(life_now_);
}

ToyRun::ToyRun(ToyWorld& w) : world(w) {
    cfg.attack_id = ToyWorld::kAttackId;
}

void ToyRun::tick(const AutoPlayCommands& commands, PilotHold hold) {
    frame = auto_play.tick(cfg, commands, world.activity(), &world.skills(), &world.life(),
                           world, world.now(), hold);
    world.step();
}

bool ToyRun::explore(float max_s) {
    AutoPlayCommands on;
    on.toggle = true;
    tick(on);
    return until([&] { return !auto_play.on(); }, max_s);
}

}  // namespace poe::sim
