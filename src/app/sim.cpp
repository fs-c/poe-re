#include "app/sim.hpp"

#include "game/activity.hpp"
#include "game/buffs.hpp"
#include "game/flask.hpp"
#include "game/game_ui.hpp"
#include "game/player.hpp"
#include "game/skills.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxQueued = 8;
// The mouse moving is logged at most this often.
constexpr auto kInputMoveEvery = std::chrono::milliseconds(50);
// A tick slower than this is logged (at most every kSlowLogEvery) with its
// parts; the panel shows the slowest of the last kPeakHold.
constexpr float kSlowTickMs = 4.0f;
constexpr auto kSlowLogEvery = std::chrono::seconds(1);
constexpr auto kPeakHold = std::chrono::seconds(2);
// Movement records to learn from at load: at most this many, from at most
// this much of the newest event log.
constexpr std::size_t kSeedMoves = 1000;
constexpr std::uint64_t kSeedBytes = 512ull << 20;

float ms(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<float, std::milli>(to - from).count();
}

}  // namespace

void Sim::scan() {
    if (game_.ready()) {
        locator_.scan(game_);
        actions_.resolve();
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (moves_read_) {
            return;
        }
        moves_read_ = true;
    }
    const auto from = Clock::now();
    auto lines = recent_events(default_event_dir(),
                               std::vector<std::string>(kMoveKinds.begin(), kMoveKinds.end()),
                               kSeedMoves, kSeedBytes);
    auto e = events().event("scan");
    e.add("what", "moves").add("records", static_cast<std::int64_t>(lines.size()));
    e.add("ms", ms(from, Clock::now()));
    events().write(std::move(e));
    std::lock_guard<std::mutex> lock(mu_);
    move_lines_ = std::move(lines);
}

bool Sim::ready() const {
    return locator_.ready() && actions_.ready();
}

void Sim::publish(FrameSnapshot snap) {
    snap.action_note = actions_.note();
    auto shared = std::make_shared<const FrameSnapshot>(std::move(snap));
    std::lock_guard<std::mutex> lock(mu_);
    snap_ = std::move(shared);
}

std::shared_ptr<const FrameSnapshot> Sim::snapshot() const {
    std::lock_guard<std::mutex> lock(mu_);
    return snap_;
}

Config Sim::config() const {
    std::lock_guard<std::mutex> lock(mu_);
    return cfg_;
}

void Sim::set_config(Config cfg) {
    sanitize(cfg);
    std::lock_guard<std::mutex> lock(mu_);
    cfg_ = std::move(cfg);
}

// Telling auto-play something takes the player's hold off it.
void Sim::toggle_auto_play() {
    manual_at_.store(0, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(mu_);
    commands_.auto_play.toggle = !commands_.auto_play.toggle;
}

void Sim::go_to(GridPoint at) {
    manual_at_.store(0, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(mu_);
    commands_.auto_play.go_to = at;
}

void Sim::toggle_learning() {
    manual_at_.store(0, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(mu_);
    commands_.auto_play.toggle_learning = !commands_.auto_play.toggle_learning;
}

void Sim::note_manual_input() {
    if (!paused_.load(std::memory_order_relaxed)) {
        manual_at_.store(Clock::now().time_since_epoch().count(),
                         std::memory_order_relaxed);
    }
}

void Sim::note_input(const InputEvent& e) {
    if (e.kind == InputEvent::Kind::Move) {
        const auto now = Clock::now();
        if (now - input_moved_ < kInputMoveEvery) {
            return;
        }
        input_moved_ = now;
    }
    log_input(e);
}

void Sim::use_flask(int slot) {
    std::lock_guard<std::mutex> lock(mu_);
    if (slot >= 0 && slot < kFlaskSlots && commands_.flasks.size() < kMaxQueued) {
        commands_.flasks.push_back(slot);
    }
}

void Sim::use_skill(SkillUse use) {
    std::lock_guard<std::mutex> lock(mu_);
    if (commands_.skills.size() < kMaxQueued) {
        commands_.skills.push_back(use);
    }
}

void Sim::toggle_pause() {
    const auto snap = snapshot();
    if (snap->player) {
        actions_.toggle_pause(*snap->player);
    }
}

std::optional<Sim::LiveView> Sim::live_view() const {
    const auto snap = snapshot();
    if (!snap->player) {
        return std::nullopt;
    }
    const auto camera = read_camera(game_, snap->player->the_game);
    const auto xy = read_world_xy(game_, snap->player->handle);
    if (!camera || !xy) {
        return std::nullopt;
    }
    return LiveView{*camera, xy->first, xy->second};
}

void Sim::tick(const std::function<void()>& request_pause) {
    const auto started = Clock::now();
    if (!ready()) {
        FrameSnapshot snap;
        snap.status = "scanning the game";
        publish(std::move(snap));
        return;
    }
    std::vector<std::string> move_lines;
    {
        std::lock_guard<std::mutex> lock(mu_);
        move_lines = std::exchange(move_lines_, {});
    }
    if (!move_lines.empty()) {
        core_.seed_moves(move_lines);
    }
    // What the ActivityTracker knew of the area before a reload.
    std::optional<Resume> known;
    if (!loaded_) {
        loaded_ = true;
        const auto lines = events_.take_resume();
        census_.resume(lines);
        core_.resume_from(lines);
        known = core_.resuming();
    }
    auto player = locator_.refresh(game_);
    if (!player) {
        core_.leave();
        FrameSnapshot snap;
        snap.status = "not in an instance";
        publish(std::move(snap));
        return;
    }
    Config cfg;
    Commands commands;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg = cfg_;
        commands = std::exchange(commands_, {});
    }
    events_.configure(static_cast<std::uint64_t>(cfg.event_log_cap_mb) << 20);

    TickInput in;
    in.now = Clock::now();
    in.area = read_session_area(game_, player->session);
    in.paused = escape_menu_on_stack(game_, *player);
    paused_.store(in.paused, std::memory_order_relaxed);
    if (in.paused) {
        manual_at_.store(0, std::memory_order_relaxed);
    }
    if (const auto at = manual_at_.load(std::memory_order_relaxed); at != 0) {
        in.manual_at = Clock::time_point(Clock::duration(at));
    }
    in.life = std::exchange(player->life, std::nullopt);
    in.game_ui = read_game_ui(game_, player->the_game, player->ingame_state);
    in.buffs = read_buffs(game_, player->handle);

    const auto activity_from = Clock::now();
    if (known && known->address == in.area) {
        activity_.remember(in.area, known->items, known->pois);
    }
    in.activity = activity_.update(game_, player->handle, player->session, cfg.near_range, in.now);
    // The area first, so that what the census logs is the new area's.
    const bool another = core_.enter(in.area, in.activity.pos);
    census_.tick(game_, in.area, in.activity.pos, in.now);
    const float activity_ms = ms(activity_from, Clock::now());

    auto camera = read_camera(game_, player->the_game);
    if (another && ticked_) {
        // Another area: this tick only forgets the last. The first one after
        // a load (a reload's) goes on, so no tick is lost.
        FrameSnapshot snap;
        snap.status = "in an instance";
        snap.player = std::move(player);
        snap.camera = std::move(camera);
        publish(std::move(snap));
        return;
    }
    ticked_ = true;
    if (in.buffs) {
        in.flasks = read_flask_bar(game_, player->session, *in.buffs);
    }
    if (!stat_ids_.ready() && in.now >= stat_ids_retry_) {
        stat_ids_retry_ = in.now + std::chrono::seconds(5);
        stat_ids_.resolve(game_);
    }
    in.skills = read_skills(game_, player->handle, player->ingame_state,
                            in.buffs ? &*in.buffs : nullptr, stat_ids_);
    const float read_ms = ms(started, Clock::now()) - activity_ms;

    GameControls ctl{actions_, *player};
    CoreTick out = core_.tick(cfg, std::move(commands), std::move(in), ctl);
    if (out.pause) {
        request_pause();
    }
    FrameSnapshot snap = std::move(out.snap);
    snap.player = std::move(player);
    snap.camera = std::move(camera);
    snap.event_log = events_.path();

    const auto done = Clock::now();
    auto& t = snap.times;
    t.player += read_ms;
    t.activity = activity_ms;
    t.total = ms(started, done);
    if (t.total >= peak_ms_ || done - peak_at_ >= kPeakHold) {
        peak_ms_ = t.total;
        peak_at_ = done;
    }
    t.peak = peak_ms_;
    if (t.total >= kSlowTickMs && done - slow_logged_ >= kSlowLogEvery) {
        slow_logged_ = done;
        auto e = events().event("perf");
        e.add("what", "tick").add("ms", t.total).add("player", t.player);
        e.add("activity", t.activity).add("explore", t.explore).add("pilot", t.pilot);
        e.add("publish", t.publish);
        events().write(std::move(e));
    }
    publish(std::move(snap));
}

}  // namespace poe::sim
