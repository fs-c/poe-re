#include "sim/explore.hpp"

#include "game/log.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <utility>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Location cells. Further than this from the leg means the player was moved
// off it (a fight, manual play) and the leg is planned again.
constexpr int kOffPath = 24;
constexpr int kArrive = 8;
// Path points ahead that are searched for progress and for the aim.
constexpr std::size_t kPathWindow = 64;
// Moving less than kStuckMove location cells for kStuckTime is stuck.
// kStuckLimit stucks on one stop skip it.
constexpr int kStuckMove = 6;
constexpr auto kStuckTime = std::chrono::milliseconds(2000);
constexpr int kStuckLimit = 3;
// Getting unstuck: walk towards points all around, kWiggleDist cells out,
// each for kWiggleStep, before the leg is planned again.
constexpr int kWiggleDirs = 8;
constexpr float kWiggleDist = 14.0f;
constexpr auto kWiggleStep = std::chrono::milliseconds(400);
constexpr std::size_t kMaxDrawnPath = 512;
// The tour is planned again at most this often, and after the route was not
// followed for kDetour.
constexpr auto kReplanEvery = std::chrono::seconds(10);
constexpr auto kDetour = std::chrono::seconds(5);
// Rejoining the leg: leg points this far on are looked at, every few, and
// one is only walked back to within this many location cells.
constexpr std::size_t kRejoinWindow = 256;
constexpr std::size_t kRejoinStride = 4;
constexpr float kRejoinMax = 200.0f;

bool walk_open(const void* ctx, int x, int y) {
    return static_cast<const WalkMap*>(ctx)->walkable(x, y);
}

long long sq(long long v) {
    return v * v;
}

}  // namespace

Explorer::~Explorer() {
    cancel_job();
}

void Explorer::cancel_job() {
    if (!job_.valid()) {
        return;
    }
    job_cancel_->store(true);
    job_.wait();
    job_ = {};
}

void Explorer::reset() {
    cancel_job();
    running_ = false;
    done_ = false;
    destination_.reset();
    note_.clear();
    walk_.reset();
    nav_.reset();
    coverage_ = {};
    skipped_.clear();
    tour_.reset();
    stop_state_.clear();
    objectives_.clear();
    planned_.clear();
    tour_id_ = 0;
    tour_reason_.clear();
    tour_wanted_.clear();
    tour_at_ = {};
    followed_at_ = {};
    stop_ = 0;
    stuck_count_ = 0;
    wiggle_until_ = {};
    drop_path();
}

void Explorer::start() {
    if (running_ && !destination_) {
        return;
    }
    begin(std::nullopt);
}

void Explorer::go_to(GridPoint at) {
    begin(at);
}

void Explorer::begin(std::optional<GridPoint> destination) {
    // A plan in the works is for the other goal.
    cancel_job();
    running_ = true;
    done_ = false;
    destination_ = destination;
    if (destination) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "going to %d,%d", destination->x, destination->y);
        replan_reason_ = buf;
    } else {
        replan_reason_ = tour_id_ == 0 ? "started" : "restarted";
    }
    dbg("explore: %s", replan_reason_.c_str());
    tour_.reset();
    tour_wanted_.clear();
    followed_at_ = {};
    planned_.clear();
    stop_ = 0;
    stuck_count_ = 0;
    wiggle_until_ = {};
    drop_path();
}

void Explorer::stop() {
    cancel_job();
    running_ = false;
    destination_.reset();
    wiggle_until_ = {};
    drop_path();
    note_ = done_ ? "explored" : "stopped";
    dbg("explore: stop requested (%s)", note_.c_str());
}

void Explorer::drop_path() {
    path_.clear();
    path_i_ = 0;
    stuck_since_ = {};
}

void Explorer::want_tour(const char* reason) {
    if (tour_wanted_.empty()) {
        tour_wanted_ = reason;
        dbg("explore: tour to be planned again (%s)", reason);
    }
}

void Explorer::track_walk(const std::shared_ptr<const WalkMap>& walk) {
    if (walk == walk_) {
        return;
    }
    const bool resized = !walk_ || walk_->width != walk->width ||
                         walk_->height != walk->height;
    walk_ = walk;
    // A new area arrives after a reset, with no walk grid. Read again, the
    // same area differs by a few cells at doors the game has opened, which the
    // grid had open already: nothing is planned again for that.
    if (!resized) {
        return;
    }
    // New floor. Nav grid and tour are rebuilt.
    cancel_job();
    nav_.reset();
    drop_path();
    tour_.reset();
    stop_ = 0;
    replan_reason_ = "new area layout";
    dbg("explore: %s", replan_reason_.c_str());
    coverage_.reset(walk->width, walk->height);
    skipped_.assign(static_cast<std::size_t>(coverage_.size()), 0);
}

void Explorer::launch(GridPoint from, std::optional<GridPoint> goal) {
    job_cancel_ = std::make_shared<Cancel>(false);
    job_tour_ = !goal;
    // Cells given up count as seen: a new tour leaves them out.
    Coverage coverage = coverage_;
    for (std::size_t c = 0; c < skipped_.size(); ++c) {
        if (skipped_[c] != 0) {
            coverage.mark(static_cast<int>(c));
        }
    }
    job_ = std::async(
        std::launch::async,
        [walk = walk_, nav = nav_, coverage = std::move(coverage), from, goal,
         radius = radius_, model = model_, objectives = objectives_,
         destination = destination_, cancel = job_cancel_]() {
            JobResult r;
            r.nav = nav;
            r.objectives = objectives;
            if (!r.nav) {
                auto built = std::make_shared<NavGrid>(
                    NavGrid::build(walk->width, walk->height, &walk_open,
                                   walk.get(), cancel.get()));
                if (built->empty()) {
                    return r;
                }
                r.nav = std::move(built);
            }
            if (goal) {
                r.path = straighten(*r.nav,
                                    find_path(*r.nav, from, *goal, cancel.get()),
                                    model, cancel.get());
                return r;
            }
            r.tour = plan_tour(*r.nav, coverage, from, radius, model,
                               objectives, destination, cancel.get());
            if (r.tour && !r.tour->stops.empty()) {
                r.path = r.tour->legs.front();
            }
            return r;
        });
}

void Explorer::take_job() {
    if (!job_.valid() ||
        job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }
    JobResult r = job_.get();
    if (!r.nav) {
        running_ = false;
        note_ = "walk grid has no floor";
        return;
    }
    nav_ = std::move(r.nav);
    if (job_tour_) {
        if (!r.tour) {
            running_ = false;
            note_ = "no open floor near the player";
            return;
        }
        if (r.tour->stops.empty() && destination_) {
            running_ = false;
            destination_.reset();
            note_ = "no way there";
            return;
        }
        if (r.tour->stops.empty()) {
            done_ = true;
            running_ = false;
            note_ = "explored";
            dbg("explore: explored");
            return;
        }
        tour_ = std::move(r.tour);
        planned_ = std::move(r.objectives);
        stop_state_.assign(tour_->stops.size(), StopState::Pending);
        stop_ = 0;
        stuck_count_ = 0;
        wiggle_until_ = {};
        drop_path();
        ++tour_id_;
        tour_reason_ = replan_reason_.empty() ? "replanned" : replan_reason_;
        dbg("explore: tour %d (%s): %zu stops, first at %d,%d", tour_id_,
            tour_reason_.c_str(), tour_->stops.size(),
            tour_->stops.front().at.x, tour_->stops.front().at.y);
    }
    if (!tour_ || stop_ >= tour_->stops.size()) {
        return;
    }
    if (r.path.empty()) {
        dbg("explore: no way to stop %zu/%zu", stop_ + 1, tour_->stops.size());
        leave_stop(StopState::Skipped);
        return;
    }
    path_ = std::move(r.path);
    path_i_ = 0;
    dbg("explore: leg to stop %zu/%zu at %d,%d: %zu points", stop_ + 1,
        tour_->stops.size(), tour_->stops[stop_].at.x, tour_->stops[stop_].at.y,
        path_.size());
}

bool Explorer::stop_done(const TourStop& stop) const {
    if (stop.objective.id != 0) {
        return std::find(objectives_.begin(), objectives_.end(), stop.objective) ==
               objectives_.end();
    }
    if (stop.targets.empty()) {
        return false;  // a trip's end: stayed at
    }
    return std::all_of(stop.targets.begin(), stop.targets.end(), [&](int t) {
        return coverage_.covered(t) ||
               skipped_[static_cast<std::size_t>(t)] != 0;
    });
}

void Explorer::insert_objectives(GridPoint pos) {
    for (const Objective& o : objectives_) {
        if (std::find(planned_.begin(), planned_.end(), o) != planned_.end()) {
            continue;
        }
        auto& stops = tour_->stops;
        // A trip ends at its destination.
        const auto [i, cells] = cheapest_insertion(stops, stop_, pos, o.at, !destination_);
        if (model_.time(cells) > o.worth) {
            continue;  // not worth it from here; a later tour may differ
        }
        planned_.push_back(o);
        const GridPoint prev = i == stop_ ? pos : stops[i - 1].at;
        // Drawn straight until walked: the legs are planned when they come up.
        stops.insert(stops.begin() + static_cast<std::ptrdiff_t>(i), {o.at, {}, o});
        tour_->legs.insert(tour_->legs.begin() + static_cast<std::ptrdiff_t>(i),
                           {prev, o.at});
        if (i + 1 < stops.size()) {
            tour_->legs[i + 1] = {o.at, stops[i + 1].at};
        }
        stop_state_.insert(stop_state_.begin() + static_cast<std::ptrdiff_t>(i),
                           StopState::Pending);
        dbg("explore: objective #%d at %d,%d (worth %.0f, adds %.1fs) is stop %zu/%zu", o.id,
            o.at.x, o.at.y, o.worth, model_.time(cells), i + 1, stops.size());
        want_tour("an objective turned up");
        if (i == stop_) {
            // The leg there instead of to the stop that was next.
            if (job_.valid() && !job_tour_) {
                cancel_job();
            }
            stuck_count_ = 0;
            drop_path();
        }
    }
}

void Explorer::leave_stop(StopState state) {
    // Targets it did not get to see are given up.
    int unseen = 0;
    for (const int t : tour_->stops[stop_].targets) {
        if (!coverage_.covered(t)) {
            skipped_[static_cast<std::size_t>(t)] = 1;
            ++unseen;
        }
    }
    stop_state_[stop_] = state;
    dbg("explore: stop %zu/%zu %s%s", stop_ + 1, tour_->stops.size(),
        state == StopState::Reached ? "reached" : "skipped",
        unseen > 0 ? ", unseen cells given up" : "");
    ++stop_;
    stuck_count_ = 0;
    drop_path();
}

void Explorer::on_stuck(GridPoint pos, Clock::time_point now) {
    ++stuck_count_;
    dbg("explore: stuck %d/%d on stop %zu/%zu (%s)", stuck_count_, kStuckLimit,
        stop_ + 1, tour_->stops.size(), note_.c_str());
    // Whatever is in the way is towards the stop: try away from it first.
    wiggle_from_ = now;
    wiggle_until_ = now + kWiggleDirs * kWiggleStep;
    wiggle_base_ = std::atan2(static_cast<float>(path_.back().y - pos.y),
                              static_cast<float>(path_.back().x - pos.x)) +
                   3.14159265f;
    // The leg is planned again once the wiggling is over.
    if (stuck_count_ >= kStuckLimit) {
        leave_stop(StopState::Skipped);
    }
}

std::optional<GridPoint> Explorer::wiggle(GridPoint pos, Clock::time_point now) {
    if (now >= wiggle_until_ || !nav_) {
        wiggle_until_ = {};
        drop_path();
        return std::nullopt;
    }
    note_ = "unsticking";
    const int step = static_cast<int>((now - wiggle_from_) / kWiggleStep);
    for (int k = 0; k < kWiggleDirs; ++k) {
        const float a = wiggle_base_ + 6.2831853f *
                                           static_cast<float>((step + k) % kWiggleDirs) /
                                           kWiggleDirs;
        const GridPoint p{pos.x + static_cast<int>(std::lround(std::cos(a) * kWiggleDist)),
                          pos.y + static_cast<int>(std::lround(std::sin(a) * kWiggleDist))};
        if (nav_->open(p) && nav_->line_open(pos, p)) {
            return p;
        }
    }
    return std::nullopt;
}

void Explorer::update(int radius, const ActivitySnapshot& activity,
                      const MoveModel& model, std::vector<Objective> objectives,
                      Clock::time_point now) {
    radius_ = radius;
    model_ = model;
    objectives_ = std::move(objectives);
    if (!activity.valid || !activity.walk) {
        if (running_) {
            note_ = "walk grid unreadable";
        }
        return;
    }
    track_walk(activity.walk);
    const GridPoint pos = activity.pos;
    coverage_.stamp(pos, radius);
    take_job();
    if (running_ && tour_) {
        insert_objectives(pos);
    }
    if (running_) {
        plan(pos, now);
    }
    if (note_ != logged_note_) {
        logged_note_ = note_;
        dbg("explore: %s", note_.c_str());
    }
}

void Explorer::plan(GridPoint pos, Clock::time_point now) {
    if (job_.valid()) {
        if (path_.empty()) {
            note_ = job_tour_ ? "planning route" : "planning leg";
        }
        return;
    }
    if (!tour_) {
        launch(pos, std::nullopt);
        tour_at_ = now;
        note_ = "planning route";
        return;
    }
    if (!tour_wanted_.empty() && now - tour_at_ >= kReplanEvery) {
        // Planned in the background; the old tour is followed meanwhile.
        replan_reason_ = tour_wanted_;
        tour_wanted_.clear();
        launch(pos, std::nullopt);
        tour_at_ = now;
        return;
    }
    while (stop_ < tour_->stops.size() && stop_done(tour_->stops[stop_])) {
        stop_state_[stop_] = StopState::Passed;
        dbg("explore: stop %zu/%zu %s", stop_ + 1, tour_->stops.size(),
            tour_->stops[stop_].objective.id != 0 ? "no longer wanted"
                                                   : "seen on the way");
        ++stop_;
        stuck_count_ = 0;
        drop_path();
    }
    if (stop_ >= tour_->stops.size() && destination_) {
        // Its stop is never left otherwise.
        running_ = false;
        destination_.reset();
        note_ = "could not get there";
        drop_path();
        return;
    }
    if (stop_ >= tour_->stops.size()) {
        done_ = true;
        running_ = false;
        note_ = "explored";
        dbg("explore: explored");
        drop_path();
        return;
    }
    if (path_.empty()) {
        launch(pos, tour_->stops[stop_].at);
        note_ = "planning leg";
    }
}

std::optional<GridPoint> Explorer::rejoin(GridPoint pos, int cap,
                                          const DistanceField& around) const {
    // The leg point where walking back and then on along the leg is least.
    const std::size_t end = (std::min)(path_.size(), path_i_ + kRejoinWindow);
    float along = 0.0f;
    float best_score = 0.0f;
    std::optional<GridPoint> best;
    for (std::size_t i = path_i_; i < end; ++i) {
        if (i > path_i_) {
            along += dist(path_[i - 1], path_[i]);
        }
        if ((i - path_i_) % kRejoinStride != 0 && i + 1 != end) {
            continue;
        }
        const auto back = around.to(path_[i]);
        if (!back || *back > kRejoinMax) {
            continue;
        }
        if (const float score = *back - along; !best || score < best_score) {
            best_score = score;
            best = path_[i];
        }
    }
    if (!best) {
        return std::nullopt;
    }
    if (nav_->line_open(pos, *best) && dist(pos, *best) <= static_cast<float>(cap)) {
        return best;
    }
    const auto way = around.path(*best);
    for (std::size_t i = way.size(); i-- > 0;) {
        if (dist(way[i], pos) <= static_cast<float>(cap) && nav_->line_open(pos, way[i])) {
            return way[i];
        }
    }
    return std::nullopt;
}

std::pair<std::size_t, long long> Explorer::nearest_on_leg(GridPoint pos) const {
    // Progress: the nearest leg point a little way ahead.
    const std::size_t end = (std::min)(path_.size(), path_i_ + kPathWindow);
    std::size_t nearest = path_i_;
    long long nearest_d = LLONG_MAX;
    for (std::size_t i = path_i_; i < end; ++i) {
        const long long d = dist_sq(pos, path_[i]);
        if (d < nearest_d) {
            nearest_d = d;
            nearest = i;
        }
    }
    return {nearest, nearest_d};
}

void Explorer::watch(GridPoint pos) {
    if (!running_ || path_.empty()) {
        return;
    }
    const auto [nearest, nearest_d] = nearest_on_leg(pos);
    if (nearest_d > sq(kOffPath)) {
        // Gone elsewhere: the leg is planned again from where they are.
        drop_path();
        return;
    }
    path_i_ = nearest;
    if (dist_sq(pos, path_.back()) <= sq(kArrive)) {
        leave_stop(StopState::Reached);
    }
}

std::optional<GridPoint> Explorer::follow(GridPoint pos, int cap, bool carried,
                                          const DistanceField& around,
                                          Clock::time_point now) {
    if (!running_) {
        return std::nullopt;
    }
    if (tour_ && followed_at_ != Clock::time_point{} && now - followed_at_ >= kDetour) {
        want_tour("after a detour");
    }
    followed_at_ = now;
    if (wiggle_until_ != Clock::time_point{}) {
        return wiggle(pos, now);
    }
    if (path_.empty()) {
        return std::nullopt;
    }
    const auto [nearest, nearest_d] = nearest_on_leg(pos);
    std::optional<GridPoint> aim;
    const bool off = nearest_d > sq(kOffPath);
    if (off) {
        aim = rejoin(pos, cap, around);
        if (!aim) {
            note_ = "back to route";
            dbg("explore: %d cells off the leg, no way back to it, planning it again",
                static_cast<int>(std::sqrt(static_cast<double>(nearest_d))));
            drop_path();
            return std::nullopt;
        }
    } else {
        path_i_ = nearest;
        if (dist_sq(pos, path_.back()) <= sq(kArrive)) {
            if (tour_->stops[stop_].objective.id != 0) {
                // By the objective: it is the Pilot's until it is done.
                note_ = "at the objective";
                stuck_since_ = {};
                return std::nullopt;
            }
            if (tour_->stops[stop_].targets.empty()) {
                // At the destination: stay, back here after a fight.
                note_ = "at the destination";
                stuck_since_ = {};
                return std::nullopt;
            }
            // Standing on the stop. What it was meant to see and has not is
            // out of reach of the plan; do not walk back for it.
            leave_stop(StopState::Reached);
            return std::nullopt;
        }
        // The furthest leg point within reach on a straight open line.
        const std::size_t last = (std::min)(path_.size() - 1, path_i_ + kPathWindow);
        for (std::size_t i = last + 1; i-- > path_i_;) {
            if (dist_sq(path_[i], pos) <= sq(cap) && nav_->line_open(pos, path_[i])) {
                aim = path_[i];
                break;
            }
        }
    }
    if (!aim) {
        note_ = "no straight line ahead";
        on_stuck(pos, now);
        return std::nullopt;
    }

    if (carried || stuck_since_ == Clock::time_point{} ||
        dist_sq(pos, stuck_pos_) > sq(kStuckMove)) {
        stuck_pos_ = pos;
        stuck_since_ = now;
    } else if (now - stuck_since_ >= kStuckTime) {
        note_ = "stuck";
        on_stuck(pos, now);
        return std::nullopt;
    }

    char buf[64];
    std::snprintf(buf, sizeof(buf), "%s stop %zu/%zu", off ? "back to the leg to" : "to",
                  stop_ + 1, tour_->stops.size());
    note_ = buf;
    if (stuck_count_ > 0) {
        std::snprintf(buf, sizeof(buf), " · retry %d", stuck_count_);
        note_ += buf;
    }
    return aim;
}

std::optional<Objective> Explorer::objective_step() const {
    if (!running_ || !tour_ || stop_ >= tour_->stops.size()) {
        return std::nullopt;
    }
    const TourStop& stop = tour_->stops[stop_];
    if (stop.objective.id == 0 || stop_done(stop)) {
        return std::nullopt;
    }
    return stop.objective;
}

std::vector<GridPoint> Explorer::ahead(float reach) const {
    std::vector<GridPoint> out;
    float walked = 0.0f;
    for (std::size_t i = path_i_; i < path_.size() && walked <= reach; ++i) {
        if (i > path_i_) {
            walked += dist(path_[i - 1], path_[i]);
        }
        out.push_back(path_[i]);
    }
    return out;
}

ExploreSnapshot Explorer::snapshot() const {
    ExploreSnapshot s;
    s.running = running_;
    s.done = done_;
    s.note = note_;
    s.radius = radius_;
    s.tour = tour_id_;
    s.tour_reason = tour_reason_;
    s.stuck = stuck_count_;
    s.destination = destination_;
    if (tour_) {
        s.stop_total = static_cast<int>(tour_->stops.size());
        for (std::size_t i = 0; i < tour_->stops.size(); ++i) {
            StopState state = stop_state_[i];
            // Seen on the way, not yet noticed by the next plan().
            if (state == StopState::Pending && stop_done(tour_->stops[i])) {
                state = StopState::Passed;
            }
            if (state == StopState::Pending) {
                if (s.stop_current == 0) {
                    s.stop_current = static_cast<int>(i) + 1;
                }
                ++s.stops_left;
            }
            ExploreStop stop{tour_->stops[i].at, static_cast<int>(i) + 1, state,
                             tour_->stops[i].objective.id != 0, {}};
            if (state == StopState::Pending) {
                const auto& link = tour_->legs[i];
                const std::size_t stride = (std::max<std::size_t>)(
                    1, (link.size() + kMaxDrawnPath - 1) / kMaxDrawnPath);
                for (std::size_t k = 0; k < link.size(); k += stride) {
                    stop.link.push_back(link[k]);
                }
                if (!link.empty()) {
                    stop.link.push_back(link.back());
                }
            }
            s.stops.push_back(std::move(stop));
        }
    }
    if (path_i_ < path_.size()) {
        for (std::size_t i = path_i_ + 1; i < path_.size(); ++i) {
            s.leg_left +=
                std::sqrt(static_cast<float>(dist_sq(path_[i - 1], path_[i])));
        }
        const std::size_t left = path_.size() - path_i_;
        const std::size_t stride = (left + kMaxDrawnPath - 1) / kMaxDrawnPath;
        for (std::size_t i = path_i_; i < path_.size(); i += stride) {
            s.path.push_back(path_[i]);
        }
        s.path.push_back(path_.back());
    }
    s.cover_w = coverage_.width();
    s.cover_h = coverage_.height();
    s.cover.resize(static_cast<std::size_t>(coverage_.size()));
    s.owner.assign(static_cast<std::size_t>(coverage_.size()), 0);
    if (tour_) {
        for (std::size_t i = 0; i < tour_->stops.size(); ++i) {
            for (const int t : tour_->stops[i].targets) {
                s.owner[static_cast<std::size_t>(t)] =
                    static_cast<std::uint16_t>(i + 1);
            }
        }
    }
    for (int c = 0; c < coverage_.size(); ++c) {
        const bool reachable =
            tour_ && tour_->reachable[static_cast<std::size_t>(c)] != 0;
        CoverState state = CoverState::None;
        if (skipped_[static_cast<std::size_t>(c)] != 0) {
            state = CoverState::Skipped;
        } else if (coverage_.covered(c)) {
            state = !tour_ || reachable ? CoverState::Covered : CoverState::None;
        } else if (reachable) {
            state = CoverState::Open;
            ++s.open_left;
        }
        if (state == CoverState::Covered && tour_) {
            ++s.covered;
        }
        s.cover[static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(state);
    }
    return s;
}

}  // namespace poe::sim
