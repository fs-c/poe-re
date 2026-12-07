#include "sim/explore.hpp"
#include "sim/beliefs.hpp"

#include "base/event_log.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <utility>

namespace poe::sim {
namespace {

// An "explore" event: `what` the Explorer did.
Event explore_event(const char* what) {
    auto e = events().event("explore");
    e.add("what", what);
    return e;
}

void write(Event&& e) {
    events().write(std::move(e));
}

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
    if (!job_) {
        return;
    }
    job_cancel_->store(true);
    if (job_->thread.joinable()) {
        job_->thread.join();
    }
    // One not made yet (Planning::NextTick) never is.
    job_.reset();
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
    skipped_new_.clear();
    tour_.reset();
    stop_state_.clear();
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
    auto e = explore_event("start");
    if (destination) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "going to %d,%d", destination->x, destination->y);
        replan_reason_ = buf;
        e.add("to", *destination);
    } else {
        replan_reason_ = tour_id_ == 0 ? "started" : "restarted";
    }
    write(std::move(e));
    tour_.reset();
    tour_wanted_.clear();
    followed_at_ = {};
    stop_ = 0;
    stuck_count_ = 0;
    wiggle_until_ = {};
    drop_path();
}

void Explorer::stop() {
    cancel_job();
    if (running_) {
        end("stopped");
    }
    running_ = false;
    destination_.reset();
    wiggle_until_ = {};
    drop_path();
    note_ = done_ ? "explored" : "stopped";
}

void Explorer::end(const char* why) {
    auto e = explore_event("end");
    e.add("why", why);
    write(std::move(e));
}

void Explorer::drop_path() {
    path_.clear();
    path_i_ = 0;
    stuck_since_ = {};
}

void Explorer::want_tour(const char* reason) {
    if (tour_wanted_.empty()) {
        tour_wanted_ = reason;
        auto e = explore_event("replan");
        e.add("why", reason);
        write(std::move(e));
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
    auto e = explore_event("replan");
    e.add("why", replan_reason_);
    write(std::move(e));
    coverage_.reset(walk->width, walk->height);
    skipped_.assign(static_cast<std::size_t>(coverage_.size()), 0);
}

void Explorer::restore(const std::shared_ptr<const WalkMap>& walk,
                       const std::vector<GridPoint>& seen,
                       const std::vector<GridPoint>& skipped) {
    track_walk(walk);
    for (const auto& p : seen) {
        coverage_.stamp(p, belief::kKnownRange);
    }
    for (const auto& p : skipped) {
        if (p.x >= 0 && p.y >= 0 && p.x < walk->width && p.y < walk->height) {
            skipped_[static_cast<std::size_t>(coverage_.cell_of(p))] = 1;
        }
    }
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
    auto make = [walk = walk_, nav = nav_, coverage = std::move(coverage), from, goal,
                 model = model_, destination = destination_, cancel = job_cancel_]() {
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
            if (goal) {
                r.path = straighten(*r.nav,
                                    find_path(*r.nav, from, *goal, cancel.get()),
                                    model, cancel.get());
                return r;
            }
            r.tour = plan_tour(*r.nav, coverage, from, belief::kKnownRange, model, destination,
                               cancel.get());
            if (r.tour && !r.tour->stops.empty()) {
                r.path = r.tour->legs.front();
            }
            return r;
        };
    job_.emplace();
    if (planning_ == Planning::Worker) {
        job_->out = std::make_shared<Job::Out>();
        job_->thread = std::thread([make = std::move(make), out = job_->out] {
            out->result = make();
            out->done.store(true, std::memory_order_release);
        });
    } else {
        job_->make = std::move(make);
    }
}

void Explorer::take_job() {
    if (!job_) {
        return;
    }
    JobResult r;
    if (job_->thread.joinable()) {
        if (!job_->out->done.load(std::memory_order_acquire)) {
            return;
        }
        job_->thread.join();
        r = std::move(job_->out->result);
    } else {
        // A deferred plan is made here, on the tick after it was asked for.
        r = job_->make();
    }
    job_.reset();
    if (!r.nav) {
        running_ = false;
        note_ = "walk grid has no floor";
        end(note_.c_str());
        return;
    }
    nav_ = std::move(r.nav);
    if (job_tour_) {
        if (!r.tour) {
            running_ = false;
            note_ = "no open floor near the player";
            end(note_.c_str());
            return;
        }
        if (r.tour->stops.empty() && destination_) {
            running_ = false;
            destination_.reset();
            note_ = "no way there";
            end(note_.c_str());
            return;
        }
        if (r.tour->stops.empty()) {
            done_ = true;
            running_ = false;
            note_ = "explored";
            end(note_.c_str());
            return;
        }
        tour_ = std::move(r.tour);
        stop_state_.assign(tour_->stops.size(), StopState::Pending);
        stop_ = 0;
        stuck_count_ = 0;
        wiggle_until_ = {};
        drop_path();
        ++tour_id_;
        tour_reason_ = replan_reason_.empty() ? "replanned" : replan_reason_;
        auto e = explore_event("tour");
        e.add("id", tour_id_).add("why", tour_reason_);
        e.add("stops", static_cast<std::int64_t>(tour_->stops.size()));
        e.add("first", tour_->stops.front().at);
        write(std::move(e));
    }
    if (!tour_ || stop_ >= tour_->stops.size()) {
        return;
    }
    if (r.path.empty()) {
        auto e = explore_event("no_way");
        add_stop(e);
        write(std::move(e));
        leave_stop(StopState::Skipped);
        return;
    }
    path_ = std::move(r.path);
    path_i_ = 0;
    auto e = explore_event("leg");
    add_stop(e);
    e.add("points", static_cast<std::int64_t>(path_.size()));
    write(std::move(e));
}

void Explorer::add_stop(Event& e) const {
    e.add("stop", static_cast<std::int64_t>(stop_ + 1));
    e.add("stops", static_cast<std::int64_t>(tour_->stops.size()));
    e.add("at", tour_->stops[stop_].at);
}

bool Explorer::stop_done(const TourStop& stop) const {
    if (stop.targets.empty()) {
        return false;  // a trip's end: stayed at
    }
    return std::all_of(stop.targets.begin(), stop.targets.end(), [&](int t) {
        return coverage_.covered(t) ||
               skipped_[static_cast<std::size_t>(t)] != 0;
    });
}

void Explorer::leave_stop(StopState state) {
    // Targets it did not get to see are given up.
    int unseen = 0;
    for (const int t : tour_->stops[stop_].targets) {
        if (!coverage_.covered(t)) {
            skipped_[static_cast<std::size_t>(t)] = 1;
            skipped_new_.push_back(Coverage::centre(t % coverage_.width(), t / coverage_.width()));
            ++unseen;
        }
    }
    stop_state_[stop_] = state;
    auto e = explore_event(state == StopState::Reached ? "reached" : "skipped");
    add_stop(e);
    e.add("unseen", unseen);
    write(std::move(e));
    ++stop_;
    stuck_count_ = 0;
    drop_path();
}

void Explorer::on_stuck(GridPoint pos, Clock::time_point now) {
    ++stuck_count_;
    auto e = explore_event("stuck");
    add_stop(e);
    e.add("n", stuck_count_).add("limit", kStuckLimit).add("why", note_);
    write(std::move(e));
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

void Explorer::update(const ActivitySnapshot& activity, const MoveModel& model,
                      Clock::time_point now) {
    model_ = model;
    if (!activity.valid || !activity.walk) {
        if (running_) {
            note_ = "walk grid unreadable";
        }
        return;
    }
    track_walk(activity.walk);
    const GridPoint pos = activity.pos;
    coverage_.stamp(pos, belief::kKnownRange);
    take_job();
    if (running_) {
        plan(pos, now);
    }
}

void Explorer::plan(GridPoint pos, Clock::time_point now) {
    if (job_) {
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
        auto e = explore_event("passed");
        add_stop(e);
        write(std::move(e));
        ++stop_;
        stuck_count_ = 0;
        drop_path();
    }
    if (stop_ >= tour_->stops.size() && destination_) {
        // Its stop is never left otherwise.
        running_ = false;
        destination_.reset();
        note_ = "could not get there";
        end(note_.c_str());
        drop_path();
        return;
    }
    if (stop_ >= tour_->stops.size()) {
        done_ = true;
        running_ = false;
        note_ = "explored";
        end(note_.c_str());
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
            auto e = explore_event("off_leg");
            e.add("cells", static_cast<int>(std::sqrt(static_cast<double>(nearest_d))));
            write(std::move(e));
            drop_path();
            return std::nullopt;
        }
    } else {
        path_i_ = nearest;
        if (dist_sq(pos, path_.back()) <= sq(kArrive)) {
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
        // With none a real step away (a click closer than kMinStep does not
        // move the player), the leg rounds a corner right here: neighbouring
        // leg points are joined by floor, not always by a line. The first leg
        // point a step on then, as World::step_to does off the route; the game
        // walks round what is in between.
        if (!aim || dist(*aim, pos) < kMinStep) {
            for (std::size_t i = path_i_; i <= last; ++i) {
                if (dist(path_[i], pos) >= kMinStep) {
                    aim = path_[i];
                    break;
                }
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
            s.stops.push_back({tour_->stops[i].at, static_cast<int>(i) + 1, state});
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
    if (!s.path.empty()) {
        s.tour_ahead.push_back(s.path.back());
    }
    // The current stop is where the leg ends; a stop after a pending one is
    // walked to by its planned walk, after any other straight from there.
    int last = -1;
    for (std::size_t i = 0; i < s.stops.size(); ++i) {
        const auto& stop = s.stops[i];
        if (stop.state != StopState::Pending) {
            continue;
        }
        if (stop.number != s.stop_current || s.tour_ahead.empty()) {
            if (!s.tour_ahead.empty() && stop.number == last + 1) {
                const auto& link = tour_->legs[i];
                const std::size_t stride = (std::max<std::size_t>)(
                    1, (link.size() + kMaxDrawnPath - 1) / kMaxDrawnPath);
                for (std::size_t k = 0; k < link.size(); k += stride) {
                    s.tour_ahead.push_back(link[k]);
                }
                if (!link.empty()) {
                    s.tour_ahead.push_back(link.back());
                }
            }
            s.tour_ahead.push_back(stop.at);
        }
        last = stop.number;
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
