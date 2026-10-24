#include "sim/explore.hpp"

#include "game/log.hpp"

#include <algorithm>
#include <climits>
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
constexpr std::size_t kMaxDrawnPath = 512;

bool walk_open(const void* ctx, int x, int y) {
    return static_cast<const WalkMap*>(ctx)->walkable(x, y);
}

long long dist_sq(GridPoint a, GridPoint b) {
    const long long dx = static_cast<long long>(a.x) - b.x;
    const long long dy = static_cast<long long>(a.y) - b.y;
    return dx * dx + dy * dy;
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
    note_.clear();
    walk_.reset();
    nav_.reset();
    coverage_ = {};
    skipped_.clear();
    tour_.reset();
    stop_ = 0;
    stuck_count_ = 0;
    drop_path();
}

void Explorer::start() {
    if (running_) {
        return;
    }
    running_ = true;
    done_ = false;
    tour_.reset();
    stop_ = 0;
    stuck_count_ = 0;
    drop_path();
}

void Explorer::stop() {
    cancel_job();
    running_ = false;
    drop_path();
    note_ = done_ ? "explored" : "stopped";
}

void Explorer::drop_path() {
    path_.clear();
    path_i_ = 0;
    stuck_since_ = {};
}

void Explorer::track_walk(const std::shared_ptr<const WalkMap>& walk) {
    if (walk == walk_) {
        return;
    }
    const bool resized = !walk_ || walk_->width != walk->width ||
                         walk_->height != walk->height;
    const bool changed = resized || walk_->packed != walk->packed;
    walk_ = walk;
    if (!changed) {
        return;
    }
    // New floor, or doors changed it. Nav grid and tour are rebuilt; what
    // was covered stays covered.
    cancel_job();
    nav_.reset();
    tour_.reset();
    stop_ = 0;
    drop_path();
    if (resized) {
        coverage_.reset(walk->width, walk->height);
        skipped_.assign(static_cast<std::size_t>(coverage_.size()), 0);
    }
}

void Explorer::launch(GridPoint from, std::optional<GridPoint> goal) {
    job_cancel_ = std::make_shared<Cancel>(false);
    job_tour_ = !goal;
    job_ = std::async(
        std::launch::async,
        [walk = walk_, nav = nav_, coverage = coverage_, from, goal,
         radius = radius_, model = model_, cancel = job_cancel_]() {
            JobResult r;
            r.nav = nav;
            if (!r.nav) {
                auto built = std::make_shared<NavGrid>(
                    NavGrid::build(walk->width, walk->height, &walk_open,
                                   walk.get(), cancel.get()));
                if (built->empty()) {
                    return r;
                }
                r.nav = std::move(built);
            }
            GridPoint to = goal.value_or(GridPoint{});
            if (!goal) {
                r.tour = plan_tour(*r.nav, coverage, from, radius,
                                   cancel.get());
                if (!r.tour || r.tour->stops.empty()) {
                    return r;
                }
                to = r.tour->stops.front().at;
            }
            r.path = straighten(*r.nav, find_path(*r.nav, from, to, cancel.get()),
                                model, cancel.get());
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
        tour_ = std::move(r.tour);
        stop_ = 0;
        stuck_count_ = 0;
    }
    if (!tour_ || stop_ >= tour_->stops.size()) {
        return;
    }
    if (r.path.empty()) {
        skip_stop();
        return;
    }
    path_ = std::move(r.path);
    path_i_ = 0;
}

bool Explorer::stop_done(const TourStop& stop) const {
    return std::all_of(stop.targets.begin(), stop.targets.end(), [&](int t) {
        return coverage_.covered(t) ||
               skipped_[static_cast<std::size_t>(t)] != 0;
    });
}

void Explorer::skip_stop() {
    for (const int t : tour_->stops[stop_].targets) {
        if (!coverage_.covered(t)) {
            skipped_[static_cast<std::size_t>(t)] = 1;
        }
    }
    ++stop_;
    stuck_count_ = 0;
    drop_path();
}

void Explorer::on_stuck() {
    ++stuck_count_;
    if (stuck_count_ >= kStuckLimit) {
        skip_stop();
        return;
    }
    drop_path();
}

void Explorer::update(const ExploreConfig& cfg,
                      const ActivitySnapshot& activity,
                      const MoveModel& model) {
    radius_ = cfg.radius;
    model_ = model;
    if (!activity.valid || !activity.walk || !activity.walk->valid) {
        if (running_) {
            note_ = "walk grid unreadable";
        }
        return;
    }
    track_walk(activity.walk);
    const GridPoint pos{activity.grid_x, activity.grid_y};
    coverage_.stamp(pos, cfg.radius);
    take_job();
    if (running_) {
        plan(pos);
    }
    if (note_ != logged_note_) {
        logged_note_ = note_;
        dbg("explore: %s", note_.c_str());
    }
}

void Explorer::plan(GridPoint pos) {
    if (job_.valid()) {
        note_ = job_tour_ ? "planning route" : "planning leg";
        return;
    }
    if (!tour_) {
        launch(pos, std::nullopt);
        note_ = "planning route";
        return;
    }
    while (stop_ < tour_->stops.size() && stop_done(tour_->stops[stop_])) {
        ++stop_;
        stuck_count_ = 0;
        drop_path();
    }
    if (stop_ >= tour_->stops.size()) {
        done_ = true;
        running_ = false;
        note_ = "explored";
        drop_path();
        return;
    }
    if (path_.empty()) {
        launch(pos, tour_->stops[stop_].at);
        note_ = "planning leg";
    }
}

std::optional<GridPoint> Explorer::follow(GridPoint pos, int cap, bool carried,
                                          Clock::time_point now) {
    if (!running_ || job_.valid() || path_.empty()) {
        return std::nullopt;
    }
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
    if (nearest_d > sq(kOffPath)) {
        note_ = "back to route";
        drop_path();
        return std::nullopt;
    }
    path_i_ = nearest;
    if (dist_sq(pos, path_.back()) <= sq(kArrive)) {
        // Standing on the stop. What it was meant to see and has not is out
        // of reach of the plan; do not walk back for it.
        skip_stop();
        return std::nullopt;
    }

    // The furthest leg point within reach on a straight open line.
    std::optional<GridPoint> aim;
    const std::size_t last = (std::min)(path_.size() - 1, path_i_ + kPathWindow);
    for (std::size_t i = last + 1; i-- > path_i_;) {
        if (dist_sq(path_[i], pos) <= sq(cap) && nav_->line_open(pos, path_[i])) {
            aim = path_[i];
            break;
        }
    }
    if (!aim) {
        note_ = "no straight line ahead";
        on_stuck();
        return std::nullopt;
    }

    if (carried || stuck_since_ == Clock::time_point{} ||
        dist_sq(pos, stuck_pos_) > sq(kStuckMove)) {
        stuck_pos_ = pos;
        stuck_since_ = now;
    } else if (now - stuck_since_ >= kStuckTime) {
        note_ = "stuck";
        on_stuck();
        return std::nullopt;
    }

    char buf[64];
    std::snprintf(buf, sizeof(buf), "to stop %zu/%zu", stop_ + 1,
                  tour_->stops.size());
    note_ = buf;
    if (stuck_count_ > 0) {
        std::snprintf(buf, sizeof(buf), " · retry %d", stuck_count_);
        note_ += buf;
    }
    return aim;
}

ExploreSnapshot Explorer::snapshot() const {
    ExploreSnapshot s;
    s.running = running_;
    s.done = done_;
    s.note = note_;
    if (tour_) {
        for (std::size_t i = stop_; i < tour_->stops.size(); ++i) {
            if (!stop_done(tour_->stops[i])) {
                s.stops.push_back(tour_->stops[i].at);
            }
        }
        s.stops_left = static_cast<int>(s.stops.size());
    }
    if (path_i_ < path_.size()) {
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
