#include "sim/sim.hpp"

#include "game/buffs.hpp"
#include "game/flask.hpp"
#include "game/log.hpp"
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
// How long a reload waits for its area's walk grid to resume there.
constexpr auto kResumeWait = std::chrono::seconds(10);

float ms(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<float, std::milli>(to - from).count();
}

}  // namespace

void Sim::scan() {
    if (game_.ready()) {
        locator_.scan(game_);
        actions_.resolve();
    }
}

bool Sim::ready() const {
    return locator_.ready() && actions_.ready();
}

void Sim::seed_moves(std::vector<std::string> lines) {
    std::lock_guard<std::mutex> lock(mu_);
    move_lines_ = std::move(lines);
}

void Sim::reset() {
    flasks_.reset();
    skills_.reset();
    pauser_.reset();
    activity_.reset();
    auto_play_.reset();
    frames_.reset();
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

void Sim::toggle_auto_play() {
    std::lock_guard<std::mutex> lock(mu_);
    commands_.toggle = !commands_.toggle;
}

void Sim::go_to(GridPoint at) {
    manual_at_.store(0, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(mu_);
    commands_.go_to = at;
}

void Sim::toggle_learning() {
    manual_at_.store(0, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(mu_);
    commands_.toggle_learning = !commands_.toggle_learning;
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
    log_input(events_, e);
}

void Sim::use_flask(int slot) {
    std::lock_guard<std::mutex> lock(mu_);
    if (slot >= 0 && slot < kFlaskSlots && queued_flasks_.size() < kMaxQueued) {
        queued_flasks_.push_back(slot);
    }
}

void Sim::use_skill(SkillUse use) {
    std::lock_guard<std::mutex> lock(mu_);
    if (queued_skills_.size() < kMaxQueued) {
        queued_skills_.push_back(use);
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

void Sim::run_queued(const PlayerSnapshot& player) {
    std::vector<int> flasks;
    std::vector<SkillUse> skills;
    {
        std::lock_guard<std::mutex> lock(mu_);
        flasks.swap(queued_flasks_);
        skills.swap(queued_skills_);
    }
    for (const int slot : flasks) {
        actions_.use_flask(player, slot);
    }
    for (const auto& use : skills) {
        actions_.use_skill(player, use);
    }
}

void Sim::resume(std::uintptr_t area, const ActivitySnapshot& activity, Clock::time_point now) {
    const Resume& r = *resume_;
    auto e = events_.event("resume");
    if (area != r.address) {
        e.add("dropped", "another area");
    } else if ((!activity.valid || !activity.walk) && now < resume_by_) {
        return;  // not yet
    } else if (!activity.valid || !activity.walk) {
        e.add("dropped", "walk grid not read");
    } else if (r.walk_w != 0 &&
               (activity.walk->width != r.walk_w || activity.walk->height != r.walk_h)) {
        e.add("dropped", "another walk grid");
    } else {
        auto_play_.restore(activity.walk, r.seen, r.skipped);
        if (r.running) {
            std::vector<std::pair<TaskKey, Memo>> memos;
            for (const auto& m : r.memos) {
                memos.emplace_back(m.key, memo_from(m, now));
            }
            auto_play_.resume(r.destination, memos);
            memo_log_.adopt(auto_play_.memory());
        }
        e.add("seen", static_cast<std::int64_t>(r.seen.size()));
        e.add("skipped", static_cast<std::int64_t>(r.skipped.size()));
        e.add("running", r.running);
        if (r.destination) {
            e.add("to", *r.destination);
        }
        e.add("memos", static_cast<std::int64_t>(r.running ? r.memos.size() : 0));
        if (!r.dropped.empty()) {
            e.add("dropped_kinds", r.dropped);
        }
        dbg("resume: %zu positions, %zu cells given up, %zu memos, auto-play %s", r.seen.size(),
            r.skipped.size(), r.memos.size(), r.running ? "on" : "off");
    }
    events_.write(std::move(e));
    resume_.reset();
}

void Sim::tick(const std::function<void()>& request_pause) {
    const auto started = Clock::now();
    FrameSnapshot snap;
    if (!ready()) {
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
        std::vector<MoveRecord> records;
        for (const auto& l : move_lines) {
            if (auto r = read_move(l)) {
                records.push_back(*r);
            }
        }
        auto_play_.seed_moves(records);
    }
    if (!resume_taken_) {
        resume_taken_ = true;
        const auto lines = events_.take_resume();
        census_.resume(lines);
        observer_.resume(lines);
        resume_ = fold_resume(lines);
        resume_by_ = Clock::now() + kResumeWait;
    }
    auto player = locator_.refresh(game_);
    if (!player) {
        reset();
        session_ = 0;
        snap.status = "not in an instance";
        publish(std::move(snap));
        return;
    }
    Config cfg;
    AutoPlayCommands commands;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg = cfg_;
        commands = std::exchange(commands_, {});
    }
    events_.configure(static_cast<std::uint64_t>(cfg.event_log_cap_mb) << 20);
    if (player->life) {
        player->life->es_counts_against_mana = cfg.es_counts_against_mana;
    }
    snap.status = "in an instance";
    snap.player = player;
    snap.camera = read_camera(game_, player->the_game);
    snap.game_ui = read_game_ui(game_, player->the_game, player->ingame_state);
    if (player->session != session_) {
        // Another area: this tick only forgets the last. The first one after
        // a load (a reload's) goes on, so no tick is lost.
        const bool fresh = session_ == 0;
        reset();
        session_ = player->session;
        if (!fresh) {
            publish(std::move(snap));
            return;
        }
        if (resume_ && read_session_area(game_, player->session) == resume_->address) {
            activity_.remember(resume_->address, observer_.items());
        }
    }
    const LifeSnapshot* life = player->life ? &*player->life : nullptr;
    GameControls ctl{actions_, *player};
    const auto now = Clock::now();

    snap.paused = escape_menu_on_stack(game_, *player);
    paused_.store(snap.paused, std::memory_order_relaxed);
    if (snap.paused) {
        manual_at_.store(0, std::memory_order_relaxed);
    }
    if (life != nullptr &&
        pauser_.tick(cfg.pause_at_low_health, cfg.pause_threshold, *life, snap.paused)) {
        dbg("pause: health at %.0f%%", life->ehp_unreserved_ratio() * 100.0f);
        request_pause();
    }

    snap.buffs = read_buffs(game_, player->handle);
    const auto activity_from = Clock::now();
    snap.activity =
        activity_.update(game_, player->handle, player->session, cfg.near_range, now);
    const auto area = read_session_area(game_, player->session);
    census_.tick(game_, area, snap.activity.pos, now, events_);
    snap.times.activity = ms(activity_from, Clock::now());
    if (snap.buffs) {
        snap.flasks = read_flask_bar(game_, player->session, *snap.buffs);
    }
    if (snap.flasks) {
        for (const int slot :
             flasks_.tick(cfg, *snap.flasks, life, snap.activity.near_hostiles(), now,
                          snap.flask_status)) {
            dbg("flask: %d (%s) used", slot + 1,
                snap.flasks->slots[static_cast<std::size_t>(slot)].name.c_str());
            actions_.use_flask(*player, slot);
        }
    }
    if (!stat_ids_.ready() && now >= stat_ids_retry_) {
        stat_ids_retry_ = now + std::chrono::seconds(5);
        stat_ids_.resolve(game_);
    }
    snap.skills = read_skills(game_, player->handle, player->ingame_state,
                              snap.buffs ? &*snap.buffs : nullptr, stat_ids_);
    if (snap.skills) {
        for (const auto& use :
             skills_.tick(cfg, *snap.skills, snap.activity, life, now, snap.skill_status)) {
            const auto it = std::find_if(
                snap.skills->skills.begin(), snap.skills->skills.end(),
                [&](const SkillSnapshot& s) { return s.address == use.skill; });
            dbg("skill: %s used",
                it != snap.skills->skills.end() ? it->name.c_str() : "detonate mines");
            actions_.use_skill(*player, use);
        }
    } else {
        skills_.reset();
    }
    run_queued(*player);

    if (resume_ && area != 0) {
        resume(area, snap.activity, now);
    }

    // Auto-play. The Pilot neither fights nor moves while the game is paused
    // or the player is in control; planning carries on.
    float manual_left_s = 0.0f;
    if (const auto at = manual_at_.load(std::memory_order_relaxed);
        at != 0 && (auto_play_.on() || commands.toggle || commands.go_to)) {
        const std::chrono::duration<float> idle =
            now - Clock::time_point(Clock::duration(at));
        manual_left_s = (std::max)(0.0f, cfg.auto_play.manual_pause_s - idle.count());
    }
    const PilotHold hold = snap.paused            ? PilotHold::Paused
                           : manual_left_s > 0.0f ? PilotHold::Manual
                                                  : PilotHold::None;
    const auto auto_play_from = Clock::now();
    // The tick, and its frame for the event log: what it was given and what
    // it handed the game (sim/frame_log.hpp).
    auto frame_event = events_.event("frame");
    RecordedTick recorded =
        record_tick(auto_play_, frames_, frame_event, cfg.auto_play, commands, snap.activity,
                    snap.skills ? &*snap.skills : nullptr, life, ctl, now, hold);
    AutoPlayFrame frame = std::move(recorded.frame);
    if (recorded.written.frame) {
        if (!recorded.written.walk_file.empty() && snap.activity.walk) {
            events_.write_file(recorded.written.walk_file, snap.activity.walk->packed);
        }
        events_.write(std::move(frame_event));
    }
    if (frame.went_to) {
        auto e = events_.event("go_to");
        e.add("pos", *frame.went_to);
        events_.write(std::move(e));
    }
    if (const auto cells = auto_play_.take_skipped(); !cells.empty()) {
        log_skipped(events_, cells);
    }
    memo_log_.tick(auto_play_.memory(), now, events_);
    for (const auto& r : auto_play_.take_move_records()) {
        log_move(events_, r);
    }
    const auto publish_from = Clock::now();
    snap.pilot = std::move(frame.pilot);
    snap.explore = std::move(frame.explore);
    snap.explore.manual_left_s = snap.paused || !auto_play_.on() ? 0.0f : manual_left_s;
    if (!resume_) {
        // Until then it would log the state before the resume.
        observer_.tick(snap, now, events_);
    }
    snap.event_log = events_.path();
    const auto done = Clock::now();
    auto& t = snap.times;
    t.player = ms(started, auto_play_from) - t.activity;
    t.explore = frame.explore_ms;
    t.pilot = frame.pilot_ms;
    t.publish = frame.snapshot_ms + ms(publish_from, done);
    t.total = ms(started, done);
    if (t.total >= peak_ms_ || done - peak_at_ >= kPeakHold) {
        peak_ms_ = t.total;
        peak_at_ = done;
    }
    t.peak = peak_ms_;
    if (t.total >= kSlowTickMs && done - slow_logged_ >= kSlowLogEvery) {
        slow_logged_ = done;
        dbg("perf: tick %.1f ms (player %.1f, activity %.1f, explore %.1f, pilot %.1f, "
            "publish %.1f)",
            t.total, t.player, t.activity, t.explore, t.pilot, t.publish);
    }
    publish(std::move(snap));
}

}  // namespace poe::sim
