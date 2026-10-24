#include "sim/explore.hpp"

#include "game/actions.hpp"
#include "game/log.hpp"
#include "game/player.hpp"
#include "game/skills.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <utility>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Location cells. A click or a movement skill goes at most this far along the
// path, and only on a straight line the nav grid says is open. Casts aimed
// ~130 out are dropped by the game.
constexpr int kClickCap = 80;
constexpr auto kClickInterval = std::chrono::milliseconds(200);
// Location cells. Further than this from the leg means the player was moved
// off it (a fight, manual play) and the leg is planned again.
constexpr int kOffPath = 24;
constexpr int kArrive = 8;
// Path cells ahead that are searched for progress and for the click.
constexpr std::size_t kPathWindow = 64;
// Moving less than kStuckMove location cells for kStuckTime is stuck.
// kStuckLimit stucks on one stop skip it.
constexpr int kStuckMove = 6;
constexpr auto kStuckTime = std::chrono::milliseconds(2000);
constexpr int kStuckLimit = 3;
constexpr std::size_t kMaxDrawnPath = 512;
// Location cells. Movement skills go only along a straight open stretch at
// least this long; the game stops them at their own range. Shield Charge runs
// ~90 cells/s, twice walking, and goes ~60. Frostblink jumps ~40.
constexpr int kTravelMin = 48;
constexpr int kBlinkMin = 40;
// A cast issued while a blink lands is dropped.
constexpr auto kBlinkSettle = std::chrono::milliseconds(250);
// A travel skill this close to where it ends (aim or learned reach), or
// stopped this long, is about to end. The blink goes out then: once it has
// stopped, its recovery ignores casts. Position updates about every 33ms.
constexpr int kTravelEndLead = 10;
constexpr auto kTravelStall = std::chrono::milliseconds(70);
// A travel cast whose action has not shown up by then did not go out. A cast
// right after a travel skill waits out its ~0.4s recovery first (walking is
// allowed meanwhile).
constexpr auto kCastGrace = std::chrono::milliseconds(600);
// Minimum time between casts of one movement skill, until its cooldown shows.
constexpr auto kRecast = std::chrono::milliseconds(500);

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

// Location cells between two points `sq` apart.
int cells(long long sq) {
    return static_cast<int>(std::lround(std::sqrt(static_cast<double>(sq))));
}

// Bound movement skill `id` of the given kind, or null.
const SkillSnapshot* movement_skill(const SkillsSnapshot& skills,
                                    const std::string& id, bool blink) {
    if (id.empty()) {
        return nullptr;
    }
    for (const auto& skill : skills.skills) {
        if (skill.id_name == id && skill.flags != 0 &&
            (blink ? skill.blink : skill.travel)) {
            return &skill;
        }
    }
    return nullptr;
}

bool ready(const SkillSnapshot* skill, Clock::time_point next,
           Clock::time_point now) {
    return skill != nullptr && skill->usable && !skill->in_use &&
           !skill->on_cooldown && now >= next;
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
    travel_ = false;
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
    has_click_ = false;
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

void Explorer::launch(GridPoint from, std::optional<GridPoint> goal,
                      int radius) {
    job_cancel_ = std::make_shared<Cancel>(false);
    job_tour_ = !goal;
    job_ = std::async(
        std::launch::async,
        [walk = walk_, nav = nav_, coverage = coverage_, from, goal, radius,
         cancel = job_cancel_]() {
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
            r.path = find_path(*r.nav, from, to, cancel.get());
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

ExploreSnapshot Explorer::update(const ExploreConfig& cfg,
                                 const ActivitySnapshot& activity,
                                 const SkillsSnapshot* skills,
                                 Actions& actions,
                                 const Game& game,
                                 const PlayerSnapshot& player,
                                 Clock::time_point now,
                                 ExploreHold hold) {
    if (!activity.valid || !activity.walk || !activity.walk->valid) {
        if (running_) {
            note_ = "walk grid unreadable";
        }
        return snapshot();
    }
    track_walk(activity.walk);
    coverage_.stamp({activity.grid_x, activity.grid_y}, cfg.radius);
    take_job();
    if (running_) {
        step(cfg, activity, skills, actions, game, player, now, hold);
    }
    if (note_ != logged_note_) {
        logged_note_ = note_;
        dbg("explore: %s", note_.c_str());
    }
    return snapshot();
}

void Explorer::step(const ExploreConfig& cfg,
                    const ActivitySnapshot& activity,
                    const SkillsSnapshot* skills,
                    Actions& actions,
                    const Game& game,
                    const PlayerSnapshot& player,
                    Clock::time_point now,
                    ExploreHold hold) {
    const GridPoint pos{activity.grid_x, activity.grid_y};
    if (job_.valid()) {
        note_ = job_tour_ ? "planning route" : "planning leg";
        return;
    }
    if (!tour_) {
        launch(pos, std::nullopt, cfg.radius);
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
        launch(pos, tour_->stops[stop_].at, cfg.radius);
        note_ = "planning leg";
        return;
    }
    if (hold != ExploreHold::None) {
        // Combat or the player moves us. Resume from wherever that leaves us.
        switch (hold) {
            case ExploreHold::Fight:
                note_ = "fighting";
                break;
            case ExploreHold::Manual:
                note_ = "manual control";
                break;
            case ExploreHold::Paused:
                note_ = "game paused";
                break;
            case ExploreHold::None:
                break;
        }
        has_click_ = false;
        stuck_since_ = {};
        return;
    }
    const std::uint16_t key = skills != nullptr ? skills->move_key() : 0;
    if (key == 0) {
        note_ = "no Move skill bound";
        return;
    }
    follow(cfg, pos, *skills, actions, game, player, now);
}

std::optional<GridPoint> Explorer::straight_ahead(GridPoint pos,
                                                  int cap) const {
    const std::size_t last =
        (std::min)(path_.size() - 1, path_i_ + kPathWindow);
    for (std::size_t i = last + 1; i-- > path_i_;) {
        if (dist_sq(path_[i], pos) <= sq(cap) &&
            nav_->line_open(pos, path_[i])) {
            return path_[i];
        }
    }
    return std::nullopt;
}

void Explorer::cast(const SkillSnapshot& skill, GridPoint at, Actions& actions,
                    const Game& game, const PlayerSnapshot& player) {
    actions.use_skill(game, player, aimed_skill_use(skill, at.x, at.y));
    click_ = at;
    has_click_ = true;
}

void Explorer::click(GridPoint at, std::uint16_t move_key, Actions& actions,
                     const Game& game, const PlayerSnapshot& player,
                     Clock::time_point now) {
    click_ = at;
    has_click_ = true;
    if (now >= next_click_) {
        actions.move_to_grid(game, player, move_key, at.x, at.y, "explore");
        next_click_ = now + kClickInterval;
    }
}

bool Explorer::follow_travel(const SkillSnapshot* travel,
                             const SkillSnapshot* blink, GridPoint pos,
                             const SkillsSnapshot& skills, Actions& actions,
                             const Game& game, const PlayerSnapshot& player,
                             Clock::time_point now) {
    const bool live = travel != nullptr && skills.current_action != 0 &&
                      skills.current_skill_id == travel->id;
    if (live && !travel_seen_) {
        travel_seen_ = true;
        travel_pos_ = pos;
        travel_moved_ = now;
    }
    if (!live && (travel_seen_ || now - travel_at_ >= kCastGrace)) {
        travel_ = false;
        return false;
    }
    // Moving fast, or recovering at the end. Neither is stuck.
    stuck_since_ = {};
    note_ = "travel skill";
    if (!live) {
        return true;
    }
    if (pos != travel_pos_) {
        travel_pos_ = pos;
        travel_moved_ = now;
    }
    const int went = cells(dist_sq(pos, travel_from_));
    const int aimed = cells(dist_sq(travel_to_, travel_from_));
    const bool stalled = now - travel_moved_ >= kTravelStall;
    // Stopped on its own short of the aim: that is its reach. Only ever
    // raised, so a travel cut short (by a monster, or our own click) does
    // not shrink it.
    if (travel_reach_skill_ != travel->id) {
        travel_reach_skill_ = travel->id;
        travel_reach_ = 0;
    }
    if (stalled && !travel_ending_ && went < aimed - kTravelEndLead &&
        went > travel_reach_) {
        travel_reach_ = went;
        dbg("explore travel reach %d", travel_reach_);
    }
    // It ends where it was aimed or at its reach, whichever is nearer. Until
    // the reach is known, a stop is the end.
    const int ends_at =
        travel_reach_ > 0 ? (std::min)(aimed, travel_reach_) : aimed;
    if (went < ends_at - kTravelEndLead && !stalled) {
        return true;
    }
    if (!travel_ending_) {
        travel_ending_ = true;
        dbg("explore travel ending went %d of %d%s, blink %s", went, ends_at,
            stalled ? " (stopped)" : "",
            ready(blink, next_blink_, now) ? "ready" : "not ready");
    }
    const auto ahead = straight_ahead(pos, kClickCap);
    if (!ahead) {
        return true;
    }
    if (dist_sq(*ahead, pos) >= sq(kBlinkMin) &&
        ready(blink, next_blink_, now)) {
        cast(*blink, *ahead, actions, game, player);
        next_blink_ = now + kRecast;
        next_travel_ = (std::max)(next_travel_, now + kBlinkSettle);
        note_ = "travel skill into blink";
        dbg("explore blink out of travel at %d,%d to %d,%d", pos.x, pos.y,
            ahead->x, ahead->y);
        return true;
    }
    // Hold the move into the end, as a player holding the move input does:
    // the character walks on instead of standing through the recovery.
    click(*ahead, skills.move_key(), actions, game, player, now);
    note_ = "travel skill, walking on";
    return true;
}

void Explorer::follow(const ExploreConfig& cfg, GridPoint pos,
                      const SkillsSnapshot& skills, Actions& actions,
                      const Game& game, const PlayerSnapshot& player,
                      Clock::time_point now) {
    // Progress: the nearest leg cell a little way ahead.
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
        return;
    }
    path_i_ = nearest;
    if (dist_sq(pos, path_.back()) <= sq(kArrive)) {
        // Standing on the stop. What it was meant to see and has not is out
        // of reach of the plan; do not walk back for it.
        skip_stop();
        return;
    }

    const SkillSnapshot* travel =
        movement_skill(skills, cfg.travel_id, /*blink=*/false);
    const SkillSnapshot* blink =
        movement_skill(skills, cfg.blink_id, /*blink=*/true);
    if (travel_ && follow_travel(travel, blink, pos, skills, actions, game,
                                 player, now)) {
        return;
    }

    // The furthest leg cell within reach on a straight open line. A movement
    // skill goes there along it: the blink whenever it is ready, the travel
    // skill in between. Otherwise it is clicked.
    const auto ahead = straight_ahead(pos, kClickCap);
    if (!ahead) {
        note_ = "no straight line ahead";
        on_stuck();
        return;
    }
    const long long reach = dist_sq(*ahead, pos);
    if (reach >= sq(kBlinkMin) && ready(blink, next_blink_, now)) {
        cast(*blink, *ahead, actions, game, player);
        next_blink_ = now + kRecast;
        next_travel_ = (std::max)(next_travel_, now + kBlinkSettle);
        stuck_since_ = {};
        note_ = "blink";
        dbg("explore blink from %d,%d to %d,%d", pos.x, pos.y, ahead->x,
            ahead->y);
        return;
    }
    if (reach >= sq(kTravelMin) && ready(travel, next_travel_, now)) {
        cast(*travel, *ahead, actions, game, player);
        next_travel_ = now + kRecast;
        travel_ = true;
        travel_seen_ = false;
        travel_ending_ = false;
        travel_at_ = now;
        travel_from_ = pos;
        travel_to_ = *ahead;
        stuck_since_ = {};
        note_ = "travel skill";
        dbg("explore travel from %d,%d to %d,%d", pos.x, pos.y, ahead->x,
            ahead->y);
        return;
    }

    click(*ahead, skills.move_key(), actions, game, player, now);

    if (stuck_since_ == Clock::time_point{} ||
        dist_sq(pos, stuck_pos_) > sq(kStuckMove)) {
        stuck_pos_ = pos;
        stuck_since_ = now;
    } else if (now - stuck_since_ >= kStuckTime) {
        note_ = "stuck";
        on_stuck();
        return;
    }

    char buf[64];
    std::snprintf(buf, sizeof(buf), "walking to stop %zu/%zu", stop_ + 1,
                  tour_->stops.size());
    note_ = buf;
    if (stuck_count_ > 0) {
        std::snprintf(buf, sizeof(buf), " · retry %d", stuck_count_);
        note_ += buf;
    }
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
    s.has_click = has_click_;
    s.click = click_;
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
