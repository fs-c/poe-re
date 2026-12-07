#include "sim/trainer.hpp"

#include "base/event_log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Worth a second of it, against exploring's 1: the learning mode does this.
constexpr float kLearnWorth = 5.0f;
// Incoming damage (fraction of health per second) that stops trials.
constexpr float kLearnDanger = 0.01f;
// After a travel skill lands the Move input walks on this far along the
// line; a blink's line is open this far beyond it.
constexpr float kWalkOn = 30.0f;
constexpr float kBlinkPast = 5.0f;
// A trial whose skill has not gone out by then is given up.
constexpr auto kCastWait = std::chrono::seconds(6);
// Spots tried: this far apart, this far out at most, not this close.
constexpr int kSpotStep = 15;
constexpr int kSpotReach = 120;
constexpr float kSpotNear = 6.0f;
// A line is open this far, in steps of kOpenStep, at most.
constexpr int kOpenStep = 10;
constexpr int kOpenMax = 200;

// A "learn" event: `what` the learning mode did, with the trial's fields
// when there is one.
Event learn_event(const char* what, const MoveTrial* t = nullptr) {
    auto e = events().event("learn");
    e.add("what", what);
    if (t != nullptr) {
        e.add("skill", t->blink ? "blink" : "travel").add("angle", t->angle_deg);
        e.add("dist", t->dist);
        if (t->chain()) {
            e.add("chain_s", t->chain_s).add("chain_dist", t->chain_dist);
        }
    }
    return e;
}

std::string describe(const MoveTrial& t) {
    char buf[96];
    if (t.blink && t.chain()) {
        std::snprintf(buf, sizeof(buf), "blink %.0f at %d°, travel %.1fs after", t.dist,
                      t.angle_deg, t.chain_s);
    } else if (t.blink) {
        std::snprintf(buf, sizeof(buf), "blink %.0f at %d°", t.dist, t.angle_deg);
    } else if (t.chain()) {
        std::snprintf(buf, sizeof(buf), "travel %.0f at %d°, again %.1fs after", t.dist,
                      t.angle_deg, t.chain_s);
    } else {
        std::snprintf(buf, sizeof(buf), "travel %.0f at %d°", t.dist, t.angle_deg);
    }
    return buf;
}

}  // namespace

void Trainer::start() {
    *this = Trainer{};
    on_ = true;
    for (int a = 0; a < kAngles; ++a) {
        const int angle = a * 360 / kAngles;
        for (const float d : kTravelDists) {
            MoveTrial t;
            t.angle_deg = angle;
            t.dist = d;
            pending_.push_back(t);
        }
        for (const float after : kChainAfter) {
            MoveTrial t;
            t.angle_deg = angle;
            t.dist = kChainDist;
            t.chain_s = after;
            t.chain_dist = kChainDist;
            pending_.push_back(t);
        }
        for (const float after : kBlinkChainAfter) {
            MoveTrial t;
            t.blink = true;
            t.angle_deg = angle;
            t.dist = kBlinkChainDist;
            t.chain_s = after;
            t.chain_dist = kChainDist;
            pending_.push_back(t);
        }
        for (const float d : kBlinkDists) {
            MoveTrial t;
            t.blink = true;
            t.angle_deg = angle;
            t.dist = d;
            pending_.push_back(t);
        }
    }
    // A fixed order that mixes them, so that what changes as it goes (buffs,
    // flasks, the ground) does not line up with one kind.
    std::uint32_t rng = 0x2545f491u;
    for (std::size_t i = pending_.size(); i > 1; --i) {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        std::swap(pending_[i - 1], pending_[rng % i]);
    }
    total_ = static_cast<int>(pending_.size());
    note_ = "starting";
    auto e = learn_event("start");
    e.add("trials", total_);
    events().write(std::move(e));
}

void Trainer::finish(const char* why) {
    done_ = true;
    current_.reset();
    spot_.reset();
    note_ = why;
    auto e = learn_event("done");
    e.add("done", total_ - left()).add("trials", total_).add("why", why);
    events().write(std::move(e));
}

float Trainer::needs(const MoveTrial& t, const World& w) const {
    const float travel = w.model.travel.reach;
    const float blink = w.model.blink.reach;
    if (t.chain()) {
        // Where the first lands, walking on until the second, which is aimed
        // as far again and walked on after.
        const float lands = (std::min)(t.dist, t.blink ? blink : travel);
        const float second = lands + w.model.walk.speed * t.chain_s;
        return (std::max)(second + t.chain_dist,
                          second + (std::min)(t.chain_dist, travel) + kWalkOn);
    }
    if (t.blink) {
        return (std::max)(t.dist, blink) + kBlinkPast;
    }
    // It lands at the aim or as far as it goes, then walks on.
    return (std::max)(t.dist, (std::min)(t.dist, travel) + kWalkOn);
}

bool Trainer::can_do(const MoveTrial& t, const World& w, GridPoint from) const {
    return w.nav.line_open(from, along(from, t.angle_deg, needs(t, w)));
}

std::optional<GridPoint> Trainer::find_spot(const World& w) const {
    std::optional<GridPoint> best;
    int best_n = 0;
    float best_d = 0.0f;
    for (int dy = -kSpotReach; dy <= kSpotReach; dy += kSpotStep) {
        for (int dx = -kSpotReach; dx <= kSpotReach; dx += kSpotStep) {
            const GridPoint c{w.pos.x + dx, w.pos.y + dy};
            if (dist(c, w.pos) > static_cast<float>(kSpotReach) ||
                dist(c, w.pos) < kSpotNear || !w.nav.open(c) ||
                std::any_of(tried_.begin(), tried_.end(), [&](GridPoint p) {
                    return dist(c, p) < static_cast<float>(kSpotStep);
                })) {
                continue;
            }
            const auto d = w.around.to(c);
            if (!d) {
                continue;
            }
            // How far each direction is open from there.
            int open[kAngles] = {};
            for (int a = 0; a < kAngles; ++a) {
                for (int len = kOpenStep; len <= kOpenMax; len += kOpenStep) {
                    if (!w.nav.line_open(c, along(c, a * 360 / kAngles,
                                                  static_cast<float>(len)))) {
                        break;
                    }
                    open[a] = len;
                }
            }
            int n = 0;
            for (const auto& t : pending_) {
                n += needs(t, w) <= static_cast<float>(open[t.angle_deg * kAngles / 360]) ? 1 : 0;
            }
            if (n > best_n || (n == best_n && n > 0 && *d < best_d)) {
                best = c;
                best_n = n;
                best_d = *d;
            }
        }
    }
    return best;
}

void Trainer::propose(const World& w, const TrainerMover& m, std::vector<Task>& tasks) {
    if (!on_ || done_ || w.fighting || w.danger > kLearnDanger) {
        return;
    }
    if (current_ && !started_ && m.trials_started > started_from_) {
        started_ = true;
    }
    if (current_ && started_ && !m.measuring && m.trials_done >= m.trials_started) {
        current_.reset();
    }
    if (current_ && !started_ && w.now - picked_at_ >= kCastWait) {
        events().write(learn_event("not_out", &*current_));
        current_.reset();
    }
    // Not cast yet, and the player has moved on (walking on from the last
    // one, it drifts): its line from here, where it will be cast, or back to
    // the rest.
    if (current_ && !started_ && !can_do(*current_, w, w.pos)) {
        auto e = learn_event("put_back", &*current_);
        e.add("from", w.pos);
        events().write(std::move(e));
        pending_.push_back(*current_);
        current_.reset();
    }
    if (!current_ && !m.measuring) {
        std::optional<GridPoint> arrived;
        if (spot_ && dist(*spot_, w.pos) <= kSpotNear) {
            arrived = spot_;
            spot_.reset();
        }
        // Without the skill, its trials are never done.
        std::erase_if(pending_, [&](const MoveTrial& t) {
            return t.blink ? !m.has_blink : !m.has_travel;
        });
        // The next that can be done from here; a blink waiting to be ready
        // only when nothing else can.
        auto pick = pending_.end();
        auto wait = pending_.end();
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (!can_do(*it, w, w.pos)) {
                continue;
            }
            if (it->blink && !m.blink_ready) {
                wait = wait == pending_.end() ? it : wait;
                continue;
            }
            pick = it;
            break;
        }
        pick = pick == pending_.end() ? wait : pick;
        if (pick != pending_.end()) {
            MoveTrial t = *pick;
            pending_.erase(pick);
            current_ = t;
            started_ = false;
            started_from_ = m.trials_started;
            picked_at_ = w.now;
            spot_.reset();
            note_ = "trial " + std::to_string(total_ - left() + 1) + "/" +
                    std::to_string(total_) + ": " + describe(t);
            auto e = learn_event("trial", &t);
            e.add("n", total_ - left() + 1).add("trials", total_).add("from", w.pos);
            events().write(std::move(e));
        } else if (pending_.empty()) {
            finish("every trial done");
            return;
        } else if (!spot_) {
            // Nothing from the spot it went to: not that one again.
            if (arrived) {
                tried_.push_back(*arrived);
            }
            spot_ = find_spot(w);
            if (!spot_) {
                finish("no open ground nearby for the rest");
                return;
            }
            note_ = "to open ground at " + std::to_string(spot_->x) + "," +
                    std::to_string(spot_->y);
            auto e = learn_event("spot");
            e.add("at", *spot_).add("left", static_cast<std::int64_t>(pending_.size()));
            events().write(std::move(e));
        }
    }
    if (current_ && !started_) {
        // Its line from where it will be cast.
        far_ = along(w.pos, current_->angle_deg, needs(*current_, w));
    }
    Task t;
    t.key = {TaskKind::Learn, 0, {}};
    t.at = current_ ? far_ : spot_ ? *spot_ : w.pos;
    t.label = note_;
    t.worth = kLearnWorth;
    t.cost_s = 1.0f;
    tasks.push_back(std::move(t));
}

Intent Trainer::run(const World& w) const {
    Intent in;
    in.mode = PilotMode::Learn;
    in.note = note_;
    if (current_) {
        // Cast as the trial says, then walk on along its line; nothing else.
        in.what = Intent::Do::Move;
        in.at = far_;
        in.move = {false, false};
        in.trial = started_ ? nullptr : &*current_;
        return in;
    }
    if (spot_) {
        // Walking, to get there exactly.
        if (const auto step = w.step_to(*spot_)) {
            in.what = Intent::Do::Move;
            in.at = *step;
            in.move = {false, false};
        }
    }
    return in;
}

}  // namespace poe::sim
