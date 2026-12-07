#include "sim/belief_check.hpp"
#include "sim/mover.hpp"
#include "sim/beliefs.hpp"

#include "base/json_line.hpp"
#include "sim/move_knowledge.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string_view>

namespace poe::sim {
namespace {

// A window closes this long after it opened: what a click did shows by then.
constexpr double kWindow = 0.6;
// After a swing ended, a hit of it may still show for this long (monsters'
// life is read every 80ms).
constexpr double kHitTail = 0.15;
// An Interact click's outcome is waited for this long.
constexpr double kTouchWait = 6.0;
// A key frame this long after the frame before it follows a gap (auto-play
// was off; as the Pilot takes a gap between ticks): what was open then is
// dropped.
constexpr double kGap = std::chrono::duration<double>(kTickGap).count();
// Walking is sampled over this long, as the Mover does.
constexpr double kPaceWindow = std::chrono::duration<double>(kWalkSample).count();

std::string text(const char* fmt, ...) {
    char buf[256];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return buf;
}

// The samples of one belief.
struct Samples {
    std::vector<double> v;
    int n = 0;
    int against = 0;
    std::vector<double> at;

    void count(bool bad, double t) {
        ++n;
        if (bad) {
            ++against;
            if (at.size() < 5) {
                at.push_back(t);
            }
        }
    }
    void add(double value, bool bad, double t) {
        v.push_back(value);
        count(bad, t);
    }
    [[nodiscard]] double q(double p) const {
        if (v.empty()) {
            return 0.0;
        }
        std::vector<double> sorted = v;
        std::sort(sorted.begin(), sorted.end());
        const auto i = static_cast<std::size_t>(p * static_cast<double>(sorted.size() - 1) + 0.5);
        return sorted[(std::min)(i, sorted.size() - 1)];
    }
    [[nodiscard]] std::string spread(const char* unit) const {
        return v.empty() ? std::string{}
                         : text("p50 %.3g, p95 %.3g, max %.3g %s", q(0.5), q(0.95), q(1.0), unit);
    }
};

float to_segment(GridPoint p, GridPoint a, GridPoint b) {
    const double vx = b.x - a.x;
    const double vy = b.y - a.y;
    const double len_sq = vx * vx + vy * vy;
    double t = len_sq > 0.0 ? ((p.x - a.x) * vx + (p.y - a.y) * vy) / len_sq : 0.0;
    t = t < 0.0 ? 0.0 : t > 1.0 ? 1.0 : t;
    const double dx = a.x + vx * t - p.x;
    const double dy = a.y + vy * t - p.y;
    return static_cast<float>(std::sqrt(dx * dx + dy * dy));
}

bool walk_open(const void* ctx, int x, int y) {
    return static_cast<const WalkMap*>(ctx)->walkable(x, y);
}

}  // namespace

const char* verdict_name(Verdict v) {
    switch (v) {
        case Verdict::NotExercised:
            return "not exercised";
        case Verdict::Holds:
            return "holds";
        case Verdict::Contradicted:
            return "CONTRADICTED";
    }
    return "";
}

struct BeliefChecker::State {
    // ---- The frame before ----
    bool have = false;
    double s = 0.0;
    GridPoint pos{};
    std::int16_t act = 0;
    bool using_skill = false;
    float anim = 0.0f;
    struct Mon {
        std::int32_t life = 0;
        float dist = 0.0f;
        bool hit = false;
    };
    std::unordered_map<std::int32_t, Mon> monsters;
    // The floor of each walk grid seen.
    std::shared_ptr<const WalkMap> walk;
    std::unordered_map<const WalkMap*, std::pair<std::shared_ptr<const WalkMap>, NavGrid>> navs;
    const NavGrid* nav = nullptr;

    // ---- What is open ----
    // A click at a standing player: does it take.
    struct Takes {
        double s0 = 0.0;
        double t0 = 0.0;
        GridPoint from{};
        float d = 0.0f;
    };
    std::optional<Takes> takes;
    // A click, until the next one elsewhere: the way the player goes.
    struct Leg {
        double s0 = 0.0;
        double t0 = 0.0;
        GridPoint from{};
        GridPoint to{};
        bool open_line = false;
        bool to_floor = false;
        bool moving = false;  // the player was walking when it was clicked
        float off = 0.0f;
        float progress = 0.0f;
    };
    std::optional<Leg> leg;
    // Walking: the stretch since the last sample.
    double pace_s = 0.0;
    double pace_len = 0.0;
    double moved_at = -1.0;
    // A cast of the attack.
    struct Swing {
        double s_cast = 0.0;
        double t = 0.0;
        std::int16_t id = 0;
        float attack_s = 0.0f;
        bool live_at_cast = false;
        bool idle_since = false;
        bool shown = false;
        double s_show = 0.0;
        float e0 = 0.0f;
        float clip_s = 0.0f;
        bool ended = false;
        double s_end = 0.0;
        double end_frac = 0.0;
        std::optional<double> move_frac;
        std::optional<double> hit_frac;
    };
    std::optional<Swing> swing;
    // An Interact click on an item or a POI.
    struct Touch {
        std::int32_t id = 0;
        bool item = false;
        GridPoint at{};
        unsigned state = 0;
        double s0 = 0.0;
        double t0 = 0.0;
        float d0 = 0.0f;
        // The Interact action has shown; the click was taken (that, or the
        // player got closer); the walk there is over (it stands, the action
        // gone): from then the outcome is waited for.
        bool shown = false;
        bool taken = false;
        bool arrived = false;
        double s_moving = 0.0;
    };
    std::vector<Touch> touches;
    // The walks still on are cut by whatever is handed over next.
    void cut_walks(std::int32_t but = 0) {
        std::erase_if(touches, [&](const Touch& k) { return !k.arrived && k.id != but; });
    }
    // A hit monster gone close by: dead, unless it comes back.
    struct Gone {
        double t = 0.0;
        bool back = false;
    };
    std::unordered_map<std::int32_t, Gone> gone;
    // Those of the streams before (ids repeat from area to area).
    std::vector<std::pair<std::int32_t, Gone>> gone_before;
    std::vector<std::pair<std::int32_t, double>> died;

    // ---- The samples ----
    Samples move_takes;
    Samples straight;
    Samples round;
    Samples min_step;
    Samples aim;
    float aim_took = 0.0f;
    float aim_dropped = 0.0f;
    Samples pace;
    Samples position;
    Samples attack_shows;
    Samples attack_time;
    Samples hit_at;
    struct SwingDone {
        double t = 0.0;
        double move_frac = 0.0;
        double end_frac = 0.0;
        bool hit = false;
    };
    std::vector<SwingDone> moved_swings;
    Samples interact_shows;
    Samples item_touch;
    Samples item_settles;
    Samples item_click;
    Samples poi_touch;
    Samples poi_settles;
    Samples known;

    void drop_open() {
        takes.reset();
        leg.reset();
        swing.reset();
        touches.clear();
        pace_s = 0.0;
        pace_len = 0.0;
        moved_at = -1.0;
    }

    void close_leg(double s) {
        if (!leg) {
            return;
        }
        const Leg l = *leg;
        leg.reset();
        if (l.open_line && l.progress >= 4.0f) {
            straight.add(l.off, l.off > belief::kStraightOff, l.t0);
        } else if (!l.open_line && l.to_floor && (l.moving || s - l.s0 >= kWindow / 2.0)) {
            round.add(l.progress, l.progress < 1.0f, l.t0);
        }
    }

    void close_swing() {
        if (!swing) {
            return;
        }
        const Swing w = *swing;
        swing.reset();
        if (!w.shown || !w.ended) {
            return;
        }
        // How long it lasts: uncut, by when it ended; cut by a move, by its
        // animation's clip.
        if (const double lasts = !w.move_frac        ? w.end_frac
                                 : w.clip_s > 0.0f ? static_cast<double>(w.clip_s / w.attack_s)
                                                   : 0.0;
            lasts > 0.0) {
            attack_time.add(lasts, lasts < 0.75 || lasts > 1.3, w.t);
        }
        if (w.move_frac) {
            moved_swings.push_back({w.t, *w.move_frac, w.end_frac, w.hit_frac.has_value()});
        }
        if (w.hit_frac) {
            hit_at.add(*w.hit_frac, std::abs(*w.hit_frac - belief::kHitAt) > 0.2, w.t);
        }
    }
};

BeliefChecker::BeliefChecker() : s_(std::make_unique<State>()) {}
BeliefChecker::~BeliefChecker() = default;

void BeliefChecker::died(std::int32_t id, double t) {
    s_->died.emplace_back(id, t);
}

void BeliefChecker::frame(const Frame& f) {
    State& st = *s_;
    ++frames_;
    const double s = f.seconds();
    const double t = f.t;
    const auto& a = f.activity;
    const bool playing = f.on && f.hold == PilotHold::None && a.valid && f.skills.has_value();
    if (f.n == 0 || (f.key && st.have && s - st.s > kGap) || !playing) {
        // A new stream, a gap, or not auto-play's doing: nothing carries over.
        st.drop_open();
        st.monsters.clear();
        st.have = false;
        if (f.n == 0) {
            st.gone_before.insert(st.gone_before.end(), st.gone.begin(), st.gone.end());
            st.gone.clear();
        }
        if (!playing) {
            return;
        }
    }
    const auto& skills = *f.skills;
    const GridPoint pos = a.pos;
    const std::int16_t act = skills.current_action != 0 ? skills.current_skill_id : std::int16_t{0};
    const bool using_skill = skills.using_skill && skills.current_action != 0;
    const bool fresh = !st.have;
    const double ds = fresh ? 0.0 : s - st.s;
    played_s_ += ds;

    if (a.walk != st.walk) {
        st.walk = a.walk;
        st.nav = nullptr;
        if (a.walk) {
            auto it = st.navs.find(a.walk.get());
            if (it == st.navs.end()) {
                it = st.navs
                         .emplace(a.walk.get(),
                                  std::pair{a.walk, NavGrid::build(a.walk->width, a.walk->height,
                                                                   &walk_open, a.walk.get())})
                         .first;
            }
            st.nav = &it->second.second;
        }
    }

    // ---- Monsters: who is new, who lost life, who is gone ----
    bool hit_now = false;
    const float reach = static_cast<float>(f.cfg.range) * 1.5f;
    std::unordered_map<std::int32_t, State::Mon> monsters;
    monsters.reserve(a.monsters.size());
    for (const auto& m : a.monsters) {
        State::Mon now{m.life, dist(pos, m.at), m.life < m.life_max};
        const auto before = st.monsters.find(m.id);
        if (before == st.monsters.end()) {
            if (!fresh && !f.key) {
                const int d = square_dist(pos, m.at);
                st.known.add(d, d > belief::kKnownRange + 2, t);
            }
            if (const auto it = st.gone.find(m.id); it != st.gone.end()) {
                it->second.back = true;
            }
        } else {
            now.hit = now.hit || before->second.hit || m.life < before->second.life;
            hit_now = hit_now || m.life < before->second.life;
        }
        monsters.emplace(m.id, now);
    }
    if (!fresh && !f.key) {
        for (const auto& [id, m] : st.monsters) {
            if (monsters.contains(id)) {
                continue;
            }
            if (m.hit && m.dist <= belief::kKillNear) {
                st.gone.try_emplace(id, State::Gone{t, false});
            }
            hit_now = hit_now || m.dist <= reach;
        }
    }
    st.monsters = std::move(monsters);

    // ---- What is open, as of this tick ----
    if (!fresh) {
        const float step = dist(st.pos, pos);
        // A window that closed before this frame closed with the player where
        // the frame before had it: nothing was written in between because
        // nothing changed.
        const auto at_close = [&](double s0) { return s - s0 > kWindow ? st.pos : pos; };
        if (st.takes) {
            const auto& k = *st.takes;
            const float progress = dist(k.from, at_close(k.s0));
            const bool over = s - k.s0 >= kWindow;
            if (k.d < kMinStep) {
                if (progress > 1.0f || over) {
                    st.min_step.add(k.d, progress > 1.0f, k.t0);
                    st.takes.reset();
                }
            } else if (k.d > kAimFurthest) {
                if (progress > belief::kMoveTakesCells || over) {
                    const bool took = progress > belief::kMoveTakesCells;
                    st.aim.add(k.d, took && k.d >= belief::kAimDropped, k.t0);
                    if (took) {
                        st.aim_took = (std::max)(st.aim_took, k.d);
                    } else {
                        st.aim_dropped = st.aim_dropped > 0.0f ? (std::min)(st.aim_dropped, k.d)
                                                               : k.d;
                    }
                    st.takes.reset();
                }
            } else if (progress > belief::kMoveTakesCells || over) {
                st.move_takes.add((s - k.s0) * 1000.0, progress <= belief::kMoveTakesCells, k.t0);
                st.takes.reset();
            }
        }
        if (st.leg) {
            auto& l = *st.leg;
            const GridPoint p = at_close(l.s0);
            l.progress = (std::max)(l.progress, dist(l.from, p));
            if (l.open_line) {
                l.off = (std::max)(l.off, to_segment(p, l.from, l.to));
            }
            if (s - l.s0 >= kWindow) {
                st.close_leg(s);
            }
        }
        // Walking: the pace, and how often the position is another.
        const bool walking = act == kSkillIdMove && st.act == kSkillIdMove;
        if (walking) {
            st.pace_s += ds;
            st.pace_len += step;
            if (st.pace_s >= kPaceWindow) {
                const float expected =
                    kWalkSpeed * stat_scale(skills.player_stats[Stat::MovementSpeed]) / 1.2f;
                st.pace.add(st.pace_len / st.pace_s / expected, false, t);
                st.pace_s = 0.0;
                st.pace_len = 0.0;
            }
            if (step > 0.0f) {
                if (st.moved_at >= 0.0) {
                    st.position.add((s - st.moved_at) * 1000.0, false, t);
                }
                st.moved_at = s;
            }
        } else {
            st.pace_s = 0.0;
            st.pace_len = 0.0;
            st.moved_at = -1.0;
        }

        if (st.swing) {
            auto& w = *st.swing;
            const bool live = act == w.id && using_skill;
            const bool again = skills.anim_elapsed + 1e-4f < st.anim;
            if (w.ended) {
                if (hit_now && !w.hit_frac) {
                    w.hit_frac = (s - w.s_show + w.e0) / w.attack_s;
                }
                if (s - w.s_end > kHitTail) {
                    st.close_swing();
                }
            } else if (!w.shown) {
                w.idle_since = w.idle_since || !live;
                if (live && (!w.live_at_cast || w.idle_since || again)) {
                    w.shown = true;
                    w.s_show = s;
                    w.e0 = skills.anim_elapsed;
                    w.clip_s = skills.anim_duration;
                    st.attack_shows.add((s - w.s_cast) * 1000.0,
                                        s - w.s_cast >
                                            std::chrono::duration<double>(belief::kAttackShows)
                                                .count(),
                                        w.t);
                } else if (s - w.s_cast > 1.0) {
                    st.attack_shows.add(1000.0, true, w.t);
                    st.swing.reset();
                }
            } else {
                const double frac = (s - w.s_show + w.e0) / w.attack_s;
                if (hit_now && !w.hit_frac) {
                    w.hit_frac = frac;
                }
                if (!live || again) {
                    w.ended = true;
                    w.s_end = s;
                    w.end_frac = frac;
                }
            }
        }

        const bool interacting = act == kSkillIdInteract;
        const double shows_s = std::chrono::duration<double>(belief::kInteractShows).count();
        for (auto it = st.touches.begin(); it != st.touches.end();) {
            auto& k = *it;
            const float away = dist(pos, k.at);
            if (!k.arrived) {
                if (interacting && !k.shown) {
                    k.shown = true;
                    st.interact_shows.add((s - k.s0) * 1000.0, s - k.s0 > shows_s, k.t0);
                }
                k.taken = k.taken || interacting || away < k.d0 - belief::kMoveTakesCells;
                if (interacting || step > 0.0f) {
                    k.s_moving = s;
                } else if (k.taken) {
                    k.arrived = true;
                }
            }
            bool done = false;
            if (k.item) {
                done = std::none_of(a.ground_items.begin(), a.ground_items.end(),
                                    [&](const GroundItem& g) { return g.id == k.id; });
            } else {
                const auto poi = std::find_if(a.pois.begin(), a.pois.end(),
                                              [&](const MapPoi& p) { return p.id == k.id; });
                done = poi == a.pois.end() || poi->state() != k.state;
            }
            if (done) {
                const double settled = (s - k.s_moving) * 1000.0;
                if (k.item) {
                    st.item_touch.add(away, away > belief::kItemReach, k.t0);
                    st.item_settles.add(
                        settled,
                        s - k.s_moving >
                            std::chrono::duration<double>(belief::kItemSettles).count(),
                        k.t0);
                    st.item_click.add(k.d0, false, k.t0);
                } else {
                    st.poi_touch.add(away, away > belief::kPoiReach, k.t0);
                    st.poi_settles.add(
                        settled,
                        s - k.s_moving > std::chrono::duration<double>(belief::kPoiSettles).count(),
                        k.t0);
                }
                if (!k.shown) {
                    // Done without the action ever showing: at once (it was
                    // right there), or the walk did not show as Interact.
                    st.interact_shows.add((s - k.s0) * 1000.0, s - k.s0 > shows_s, k.t0);
                }
            } else if (!k.taken && s - k.s0 >= kWindow) {
                // Neither the action nor a step closer: the click was not taken.
                st.interact_shows.add(kWindow * 1000.0, true, k.t0);
                if (k.item) {
                    st.item_click.add(k.d0, true, k.t0);
                }
                done = true;
            }
            it = done || s - k.s0 > kTouchWait ? st.touches.erase(it) : it + 1;
        }
    }

    // ---- What this tick handed over ----
    const SkillSnapshot* attack = skills.find(f.cfg.attack_id);
    for (const auto& c : f.calls) {
        if (c.what == ControlCall::What::Flask) {
            continue;  // flask.free
        }
        if (c.what == ControlCall::What::Move) {
            const bool swinging = st.swing && !st.swing->ended;
            if (st.swing && st.swing->shown && !st.swing->ended && !st.swing->move_frac) {
                st.swing->move_frac =
                    (s - st.swing->s_show + st.swing->e0) / st.swing->attack_s;
            }
            if (swinging || using_skill || st.nav == nullptr) {
                continue;
            }
            // A move takes the game off the walk to what was clicked.
            st.cut_walks();
            const float d = dist(pos, c.at);
            const bool to_floor = st.nav->open(c.at);
            if (!st.takes && act == 0 && to_floor) {
                st.takes = State::Takes{s, t, pos, d};
            } else if (st.takes && (st.takes->d < kMinStep ||
                                    st.takes->d > kAimFurthest)) {
                // Another click: what the first one alone did is not seen.
                st.takes.reset();
            }
            if (!(st.leg && st.leg->to == c.at)) {
                st.close_leg(s);
                st.leg = State::Leg{s,        t,     pos, c.at, st.nav->line_open(pos, c.at),
                                    to_floor, act == kSkillIdMove};
            }
            continue;
        }
        // A cast or an Interact click replaces the move.
        st.takes.reset();
        st.close_leg(s);
        st.leg.reset();
        if (c.what == ControlCall::What::Cast) {
            st.cut_walks();
            if (attack == nullptr || c.arg != attack->id || (st.swing && !st.swing->ended)) {
                continue;
            }
            st.close_swing();
            State::Swing w;
            w.s_cast = s;
            w.t = t;
            w.id = attack->id;
            w.attack_s = attack_time(*attack);
            w.live_at_cast = act == attack->id && using_skill;
            st.swing = w;
            continue;
        }
        st.cut_walks(c.arg);
        if (std::any_of(st.touches.begin(), st.touches.end(),
                        [&](const State::Touch& k) { return k.id == c.arg; })) {
            continue;
        }
        State::Touch k;
        k.id = c.arg;
        k.s0 = s;
        k.t0 = t;
        k.s_moving = s;
        if (const auto it = std::find_if(a.ground_items.begin(), a.ground_items.end(),
                                         [&](const GroundItem& g) { return g.id == c.arg; });
            it != a.ground_items.end()) {
            k.item = true;
            k.at = it->at;
        } else if (const auto poi = std::find_if(a.pois.begin(), a.pois.end(),
                                                 [&](const MapPoi& p) { return p.id == c.arg; });
                   poi != a.pois.end()) {
            k.at = poi->at;
            k.state = poi->state();
        } else {
            continue;  // a door: not measured yet
        }
        k.d0 = dist(pos, k.at);
        st.touches.push_back(k);
    }

    st.have = true;
    st.s = s;
    st.pos = pos;
    st.act = act;
    st.using_skill = using_skill;
    st.anim = skills.anim_elapsed;
}

std::vector<BeliefResult> BeliefChecker::results() const {
    const State& st = *s_;
    std::vector<BeliefResult> out;
    const auto put = [&](std::string_view id, const Samples& samples, std::string measured) {
        for (const auto& b : beliefs()) {
            if (id != b.id) {
                continue;
            }
            BeliefResult r;
            r.belief = &b;
            r.n = samples.n;
            r.against = samples.against;
            r.at = samples.at;
            r.measured = std::move(measured);
            r.verdict = r.against >= kMinAgainst &&
                                static_cast<double>(r.against) >
                                    kTolerance * static_cast<double>(r.n)
                            ? Verdict::Contradicted
                            : r.n >= kMinSamples ? Verdict::Holds
                                                 : Verdict::NotExercised;
            out.push_back(std::move(r));
            return;
        }
    };

    put("move.takes", st.move_takes, st.move_takes.spread("ms until it had moved"));
    put("move.straight", st.straight, st.straight.spread("cells off the line"));
    put("move.round", st.round, st.round.spread("cells walked after the click"));
    put("move.min_step", st.min_step,
        st.min_step.n > 0 ? text("%d clicks nearer than %.0f, %d moved the player",
                                 st.min_step.n, static_cast<double>(kMinStep),
                                 st.min_step.against)
                          : std::string{});
    put("move.aim_cap", st.aim,
        st.aim.n == 0 ? std::string{}
                      : text("of %d clicks beyond the cap, the furthest that took: %s; the "
                             "nearest that did not: %s",
                             st.aim.n,
                             st.aim_took > 0.0f
                                 ? text("%.0f", static_cast<double>(st.aim_took)).c_str()
                                 : "none",
                             st.aim_dropped > 0.0f
                                 ? text("%.0f", static_cast<double>(st.aim_dropped)).c_str()
                                 : "none"));
    // The pace by its median: a stretch that ends at a wall is slow.
    Samples pace = st.pace;
    if (const double mid = pace.q(0.5); pace.n > 0 && (mid < 0.8 || mid > 1.25)) {
        pace.against = pace.n;
    }
    put("move.pace", pace,
        pace.n > 0 ? text("p50 %.2f of the pace believed (%.0f at +20%%), p90 %.2f", pace.q(0.5),
                          static_cast<double>(kWalkSpeed), pace.q(0.9))
                   : std::string{});

    put("attack.shows", st.attack_shows, st.attack_shows.spread("ms from the cast"));
    put("attack.time", st.attack_time, st.attack_time.spread("of the attack time"));
    put("attack.hit_at", st.hit_at, st.hit_at.spread("of the attack time"));
    // A move during a swing: the hit landed all the same, or the swing went
    // on at least to where hits land.
    const double lands = st.hit_at.n > 0 ? st.hit_at.q(0.5) : belief::kHitAt;
    Samples holds;
    for (const auto& w : st.moved_swings) {
        if (w.move_frac < lands - 0.1) {
            holds.add(w.end_frac, !w.hit && w.end_frac < lands - 0.15, w.t);
        }
    }
    put("attack.holds_move", holds,
        holds.n > 0 ? text("swings with a move before the hit ended %s (hits land at %.2f)",
                           holds.spread("of the attack time in").c_str(), lands)
                    : std::string{});

    put("interact.shows", st.interact_shows,
        st.interact_shows.spread("ms from the click to the action or a step"));
    put("item.touch", st.item_touch, st.item_touch.spread("cells from the item when it went"));
    put("item.settles", st.item_settles,
        st.item_settles.spread("ms from the walk's end until the item went"));
    put("item.click_range", st.item_click,
        st.item_click.spread("cells from the item at the click"));
    put("poi.touch", st.poi_touch, st.poi_touch.spread("cells from the POI when it changed"));
    put("poi.settles", st.poi_settles,
        st.poi_settles.spread("ms from the walk's end until it changed"));

    put("monster.known_range", st.known, st.known.spread("cells out when first listed"));
    Samples gone;
    int confirmed = 0;
    std::vector<std::pair<std::int32_t, State::Gone>> all_gone = st.gone_before;
    all_gone.insert(all_gone.end(), st.gone.begin(), st.gone.end());
    for (const auto& [id, g] : all_gone) {
        gone.count(g.back, g.t);
        confirmed += std::any_of(st.died.begin(), st.died.end(), [&, id = id](const auto& d) {
            return d.first == id && std::abs(d.second - g.t) <= 2.0;
        })
                         ? 1
                         : 0;
    }
    put("monster.gone_dead", gone,
        gone.n == 0          ? std::string{}
        : st.died.empty() ? text("%d gone, %d came back", gone.n, gone.against)
                          : text("%d gone, %d came back, %d with a \"died\" event", gone.n,
                                 gone.against, confirmed));

    // How often the position changes, by its median: standing between two
    // steps is not the tick.
    Samples position = st.position;
    const double every = std::chrono::duration<double, std::milli>(belief::kPositionEvery).count();
    if (const double mid = position.q(0.5);
        position.n > 0 && (mid < every * 0.5 || mid > every * 2.0)) {
        position.against = position.n;
    }
    put("tick.position", position, position.spread("ms between positions while walking"));
    return out;
}

LogRead check_log(BeliefChecker& checker, const std::filesystem::path& dir,
                  const std::vector<std::filesystem::path>& files) {
    LogRead out;
    FrameReader reader([&](const std::string& file) {
        std::ifstream in(dir / file, std::ios::binary);
        return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
    });
    for (const auto& path : files) {
        std::ifstream in(path, std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            // The kind is in the header every line begins with.
            const std::string_view head(line.data(), (std::min)(line.size(), std::size_t{80}));
            const bool frame = head.find("\"ev\":\"frame\"") != std::string_view::npos;
            if (!frame && head.find("\"ev\":\"died\"") == std::string_view::npos) {
                continue;
            }
            const auto json = JsonLine::parse(line);
            if (!json) {
                continue;
            }
            if (!frame) {
                checker.died(static_cast<std::int32_t>(json->integer("id").value_or(0)),
                             json->t());
            } else if (const auto read = reader.read(*json); read == FrameReader::Read::Frame) {
                checker.frame(reader.frame());
            } else if (read == FrameReader::Read::Bad) {
                ++out.unread;
                out.why = reader.error();
            }
        }
    }
    return out;
}

std::string format_results(const std::vector<BeliefResult>& results) {
    std::vector<const BeliefResult*> order;
    for (const auto verdict : {Verdict::Contradicted, Verdict::Holds, Verdict::NotExercised}) {
        for (const auto& r : results) {
            if (r.verdict == verdict) {
                order.push_back(&r);
            }
        }
    }
    std::string out;
    for (const auto* r : order) {
        out += text("%-14s %-20s %5d samples, %d against", verdict_name(r->verdict), r->belief->id,
                    r->n, r->against);
        if (!r->measured.empty()) {
            out += ": " + r->measured;
        }
        out += "\n";
        if (r->verdict == Verdict::Contradicted) {
            out += std::string("               believed: ") + r->belief->claim + "\n";
            out += std::string("               used by:  ") + r->belief->used_by + "\n";
            if (!r->at.empty()) {
                out += "               against it at t =";
                for (const double t : r->at) {
                    out += text(" %.2f", t);
                }
                out += "\n";
            }
        }
    }
    return out;
}

}  // namespace poe::sim
