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
// Input events held between two ticks.
constexpr std::size_t kMaxInputs = 4096;
// A tick slower than this is logged (at most every kSlowLogEvery) with its
// parts; the panel shows the slowest of the last kPeakHold.
constexpr float kSlowTickMs = 4.0f;
constexpr auto kSlowLogEvery = std::chrono::seconds(1);
constexpr auto kPeakHold = std::chrono::seconds(2);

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

void Sim::reset() {
    flasks_.reset();
    skills_.reset();
    pauser_.reset();
    activity_.reset();
    explorer_.reset();
    pilot_.reset();
    auto_play_ = false;
    watched_ = false;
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
    toggle_auto_play_ = !toggle_auto_play_;
}

void Sim::go_to(GridPoint at) {
    manual_at_.store(0, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(mu_);
    go_to_ = at;
}

void Sim::note_manual_input() {
    if (!paused_.load(std::memory_order_relaxed)) {
        manual_at_.store(Clock::now().time_since_epoch().count(),
                         std::memory_order_relaxed);
    }
}

void Sim::note_input(InputEvent e) {
    if (!recording_.load(std::memory_order_relaxed)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (inputs_.size() < kMaxInputs) {
        inputs_.push_back(e);
    }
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

void Sim::run_queued(const Controls& ctl) {
    std::vector<int> flasks;
    std::vector<SkillUse> skills;
    {
        std::lock_guard<std::mutex> lock(mu_);
        flasks.swap(queued_flasks_);
        skills.swap(queued_skills_);
    }
    for (const int slot : flasks) {
        ctl.actions.use_flask(ctl.player, slot);
    }
    for (const auto& use : skills) {
        ctl.actions.use_skill(ctl.player, use);
    }
}

void Sim::tick(const std::function<void()>& request_pause) {
    const auto started = Clock::now();
    FrameSnapshot snap;
    if (!ready()) {
        snap.status = "scanning the game";
        publish(std::move(snap));
        return;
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
    bool toggle = false;
    std::optional<GridPoint> go_to;
    std::vector<InputEvent> inputs;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg = cfg_;
        toggle = std::exchange(toggle_auto_play_, false);
        go_to = std::exchange(go_to_, std::nullopt);
        inputs.swap(inputs_);
    }
    recording_.store(cfg.auto_play.record, std::memory_order_relaxed);
    if (player->life) {
        player->life->es_counts_against_mana = cfg.es_counts_against_mana;
    }
    snap.status = "in an instance";
    snap.player = player;
    snap.camera = read_camera(game_, player->the_game);
    if (player->session != session_) {
        reset();
        session_ = player->session;
        publish(std::move(snap));
        return;
    }
    const LifeSnapshot* life = player->life ? &*player->life : nullptr;
    const Controls ctl{actions_, *player};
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
    snap.times.activity = ms(activity_from, Clock::now());
    if (snap.buffs) {
        snap.flasks = read_flask_bar(game_, player->session, *snap.buffs);
    }
    if (snap.flasks) {
        for (const int slot :
             flasks_.tick(cfg, *snap.flasks, life, snap.activity.near_hostiles(), now,
                          snap.flask_status)) {
            dbg("flask: %d (%s) used", slot + 1,
                snap.flasks->slots[static_cast<std::size_t>(slot)].base_name.c_str());
            ctl.actions.use_flask(*player, slot);
        }
    }
    snap.skills = read_skills(game_, player->handle, player->ingame_state,
                              snap.buffs ? &*snap.buffs : nullptr);
    if (snap.skills) {
        for (const auto& use :
             skills_.tick(cfg, *snap.skills, snap.activity, life, now, snap.skill_status)) {
            const auto it = std::find_if(
                snap.skills->skills.begin(), snap.skills->skills.end(),
                [&](const SkillSnapshot& s) { return s.address == use.skill; });
            dbg("skill: %s used",
                it != snap.skills->skills.end() ? it->name.c_str() : "detonate mines");
            ctl.actions.use_skill(*player, use);
        }
    } else {
        skills_.reset();
    }
    run_queued(ctl);

    // Auto-play. The route plans with the movement the Pilot has. The Pilot
    // neither fights nor moves while the game is paused or the player is in
    // control; planning carries on.
    if (toggle) {
        auto_play_ = !auto_play_;
        if (auto_play_) {
            explorer_.start();
        }
    }
    if (go_to) {
        auto_play_ = true;
        explorer_.go_to(*go_to);
    }
    // While recording without auto-play, the Explorer and the Pilot still run
    // (the Pilot decides, does not act), so the recording has what auto-play
    // would have done beside what the player did.
    const bool watching = !auto_play_ && cfg.auto_play.record;
    if (watching) {
        // Once: it ends itself when the area is explored or has no floor.
        if (!std::exchange(watched_, true)) {
            explorer_.start();
        }
    } else {
        watched_ = false;
        if (!auto_play_ && explorer_.running()) {
            explorer_.stop();
        }
    }
    float manual_left_s = 0.0f;
    if (const auto at = manual_at_.load(std::memory_order_relaxed);
        at != 0 && auto_play_) {
        const std::chrono::duration<float> idle =
            now - Clock::time_point(Clock::duration(at));
        manual_left_s = (std::max)(0.0f, cfg.auto_play.manual_pause_s - idle.count());
    }
    const auto* skills = snap.skills ? &*snap.skills : nullptr;
    const MoveSkills move =
        skills != nullptr ? movement_skills(*skills, cfg.auto_play.travel_id,
                                            cfg.auto_play.blink_id)
                          : MoveSkills{};
    const auto explore_from = Clock::now();
    explorer_.update(cfg.auto_play.radius, snap.activity, pilot_.model(move), now);
    // The Explorer ends auto-play when the area is explored.
    auto_play_ = auto_play_ && explorer_.running();
    const PilotHold hold = snap.paused          ? PilotHold::Paused
                           : watching           ? PilotHold::Watch
                           : manual_left_s > 0.0f ? PilotHold::Manual
                                                  : PilotHold::None;
    const auto pilot_from = Clock::now();
    snap.pilot = pilot_.tick(cfg.auto_play, snap.activity, skills, life, move,
                             explorer_, ctl, now, hold);
    const auto publish_from = Clock::now();
    snap.explore = explorer_.snapshot();
    snap.explore.running = auto_play_;
    snap.explore.manual_left_s = snap.paused ? 0.0f : manual_left_s;
    recorder_.tick(cfg.auto_play, snap, now, inputs);
    const auto done = Clock::now();
    auto& t = snap.times;
    t.player = ms(started, explore_from) - t.activity;
    t.explore = ms(explore_from, pilot_from);
    t.pilot = ms(pilot_from, publish_from);
    t.publish = ms(publish_from, done);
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
