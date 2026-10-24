#include "sim/sim.hpp"

#include "game/actions.hpp"
#include "game/buffs.hpp"
#include "game/flask.hpp"
#include "game/skills.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace poe::sim {

void Sim::reset_automators() {
    flask_automator_.reset();
    skill_automator_.reset();
    low_life_pauser_.reset();
    activity_tracker_.reset();
    explorer_.reset();
    combat_.reset();
}

void Sim::publish(FrameSnapshot snap) {
    std::lock_guard<std::mutex> lock(mu_);
    snap_ = std::move(snap);
}

FrameSnapshot Sim::snapshot() const {
    std::lock_guard<std::mutex> lock(mu_);
    return snap_;
}

std::optional<PlayerSnapshot> Sim::pause_player() const {
    std::lock_guard<std::mutex> lock(mu_);
    return snap_.player;
}

FlaskAutoConfig Sim::flask_config() const {
    std::lock_guard<std::mutex> lock(mu_);
    return flask_auto_;
}

void Sim::set_flask_config(FlaskAutoConfig cfg) {
    for (auto& rule : cfg.slot) {
        rule.mode = flask_auto_sanitize(static_cast<int>(rule.mode));
        rule.threshold = std::clamp(rule.threshold, kFlaskAutoThresholdMin,
                                    kFlaskAutoThresholdMax);
        rule.retrigger_s = std::clamp(rule.retrigger_s, kFlaskAutoRetriggerMin,
                                      kFlaskAutoRetriggerMax);
    }
    std::lock_guard<std::mutex> lock(mu_);
    flask_auto_ = std::move(cfg);
}

SkillAutoConfig Sim::skill_config() const {
    std::lock_guard<std::mutex> lock(mu_);
    return skill_auto_;
}

void Sim::set_skill_config(SkillAutoConfig cfg) {
    for (auto& [id, rule] : cfg.rules) {
        (void)id;
        rule.mode = skill_auto_sanitize(static_cast<int>(rule.mode));
        rule.interval_s = std::clamp(rule.interval_s, kSkillAutoIntervalMin,
                                     kSkillAutoIntervalMax);
    }
    cfg.min_mana = std::clamp(cfg.min_mana, kSkillAutoMinManaMin,
                              kSkillAutoMinManaMax);
    std::lock_guard<std::mutex> lock(mu_);
    skill_auto_ = std::move(cfg);
}

LowLifePauseConfig Sim::pause_config() const {
    std::lock_guard<std::mutex> lock(mu_);
    return low_life_pause_;
}

void Sim::set_pause_config(LowLifePauseConfig cfg) {
    std::lock_guard<std::mutex> lock(mu_);
    low_life_pause_ = cfg;
}

ActivityConfig Sim::activity_config() const {
    std::lock_guard<std::mutex> lock(mu_);
    return activity_cfg_;
}

void Sim::set_activity_config(ActivityConfig cfg) {
    cfg.nearby_grid_range = std::clamp(
        cfg.nearby_grid_range, kNearbyGridRangeMin, kNearbyGridRangeMax);
    std::lock_guard<std::mutex> lock(mu_);
    activity_cfg_ = cfg;
}

void Sim::toggle_auto_play() {
    std::lock_guard<std::mutex> lock(mu_);
    toggle_auto_play_ = !toggle_auto_play_;
}

void Sim::note_manual_input() {
    if (paused_.load(std::memory_order_relaxed)) {
        return;
    }
    manual_at_.store(std::chrono::steady_clock::now().time_since_epoch().count(),
                     std::memory_order_relaxed);
}

ExploreConfig Sim::explore_config() const {
    std::lock_guard<std::mutex> lock(mu_);
    return explore_cfg_;
}

void Sim::set_explore_config(ExploreConfig cfg) {
    cfg.radius = std::clamp(cfg.radius, kExploreRadiusMin, kExploreRadiusMax);
    cfg.manual_pause_s =
        std::clamp(cfg.manual_pause_s, kManualPauseMin, kManualPauseMax);
    std::lock_guard<std::mutex> lock(mu_);
    explore_cfg_ = cfg;
}

CombatConfig Sim::combat_config() const {
    std::lock_guard<std::mutex> lock(mu_);
    return combat_cfg_;
}

bool Sim::take_config_dirty() {
    std::lock_guard<std::mutex> lock(mu_);
    const bool dirty = config_dirty_;
    config_dirty_ = false;
    return dirty;
}

void Sim::set_combat_config(CombatConfig cfg) {
    cfg.style = play_style_from_int(static_cast<int>(cfg.style));
    cfg.aura_cells = clamp_rf_aura(cfg.aura_cells);
    cfg.attack_pause_s =
        std::clamp(cfg.attack_pause_s, kAttackPauseMin, kAttackPauseMax);
    std::lock_guard<std::mutex> lock(mu_);
    combat_cfg_ = std::move(cfg);
}

void Sim::scan_globals() {
    if (!game_.ready()) {
        return;
    }
    locator_.ensure_globals(game_);
}

void Sim::tick(Actions& actions, const std::function<void()>& request_pause) {
    FrameSnapshot snap;
    snap.image_base = game_.image_base();
    snap.action_note = actions.note();

    if (!game_.ready() || !locator_.ready()) {
        snap.status = "waiting for instance";
        reset_automators();
        last_session_ = 0;
        publish(std::move(snap));
        return;
    }

    const auto player = locator_.refresh(game_);
    if (!player) {
        reset_automators();
        last_session_ = 0;
        snap.status = "not in an instance";
        publish(std::move(snap));
        return;
    }

    snap.player = player;
    snap.status = "in instance";
    if (const auto yaw = read_camera_yaw(game_, player->the_game)) {
        snap.has_camera_yaw = true;
        snap.camera_yaw = *yaw;
    }

    if (player->session != last_session_) {
        reset_automators();
        last_session_ = player->session;
        publish(std::move(snap));
        return;
    }

    const bool paused = escape_menu_on_stack(game_, *player);
    paused_.store(paused, std::memory_order_relaxed);
    if (paused) {
        manual_at_.store(0, std::memory_order_relaxed);
    }
    if (request_pause && player->life) {
        LowLifePauseConfig pause_cfg;
        {
            std::lock_guard<std::mutex> lock(mu_);
            pause_cfg = low_life_pause_;
        }
        if (low_life_pauser_.evaluate(pause_cfg, *player->life, paused)) {
            request_pause();
        }
    }

    snap.flasks = read_flask_bar(game_, player->session);
    snap.buffs = read_buffs(game_, player->handle);
    if (snap.flasks && snap.buffs) {
        apply_flask_effects(*snap.flasks, *snap.buffs);
    }

    const auto now = std::chrono::steady_clock::now();
    FlaskAutoConfig cfg;
    SkillAutoConfig skill_cfg;
    int nearby_range = kNearbyGridRange;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg = flask_auto_;
        skill_cfg = skill_auto_;
        nearby_range = activity_cfg_.nearby_grid_range;
    }
    snap.activity = activity_tracker_.update(
        game_, player->handle, player->session, now, nearby_range);

    if (snap.flasks && snap.buffs) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (flask_automator_.follow(flask_auto_, *snap.flasks)) {
                config_dirty_ = true;
            }
            cfg = flask_auto_;
        }
        for (int slot : flask_automator_.evaluate(
                 cfg, *snap.flasks, now, snap.activity.near_hostiles(),
                 player->life ? &*player->life : nullptr)) {
            actions.use_flask(game_, *player, static_cast<std::uint32_t>(slot));
        }
    }

    snap.skills = read_skills(game_, player->handle, player->ingame_state,
                              snap.buffs ? &*snap.buffs : nullptr);
    if (snap.skills) {
        for (const auto& use : skill_automator_.evaluate(
                 skill_cfg, *snap.skills, now, snap.activity,
                 cfg.jitter_sigma_s,
                 player->life ? &*player->life : nullptr)) {
            actions.use_skill(game_, *player, use);
        }
        snap.skill_auto_note = skill_automator_.debug_note();
    } else {
        skill_automator_.reset();
    }

    CombatConfig combat_cfg;
    ExploreConfig explore_cfg;
    bool toggle = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        combat_cfg = combat_cfg_;
        explore_cfg = explore_cfg_;
        toggle = std::exchange(toggle_auto_play_, false);
    }
    if (toggle) {
        if (explorer_.running()) {
            explorer_.stop();
        } else {
            explorer_.start();
        }
    }
    // The player took over: neither fight nor walk until they let go.
    float manual_left_s = 0.0f;
    if (const auto at = manual_at_.load(std::memory_order_relaxed);
        at != 0 && explorer_.running()) {
        const std::chrono::duration<float> idle =
            now - std::chrono::steady_clock::time_point(
                      std::chrono::steady_clock::duration(at));
        manual_left_s = std::max(0.0f, explore_cfg.manual_pause_s - idle.count());
    }
    const bool manual = manual_left_s > 0.0f;
    // Neither fights nor walks while the game is paused or the player is in
    // control. Planning carries on. Combat also waits out a travel skill the
    // explorer cast: nothing can be attacked mid-charge, and its moves would
    // fight the explorer's over how the charge ends.
    const auto* skills = snap.skills ? &*snap.skills : nullptr;
    const CombatAction combat = combat_.evaluate(
        combat_cfg, snap.activity, skills,
        explorer_.running() && !paused && !manual && !explorer_.travelling(),
        now);
    snap.combat = combat.snapshot();
    const ExploreHold hold = paused           ? ExploreHold::Paused
                             : manual         ? ExploreHold::Manual
                             : combat.engaged ? ExploreHold::Fight
                                              : ExploreHold::None;
    snap.explore = explorer_.update(explore_cfg, snap.activity, skills,
                                    actions, game_, *player, now, hold);
    snap.explore.manual_left_s = paused ? 0.0f : manual_left_s;
    if (combat.attack) {
        actions.use_skill(game_, *player, combat.attack_use);
    } else if (combat.move) {
        actions.move_to_grid(game_, *player, combat.move_key, combat.move_x,
                             combat.move_y, combat.move_label);
    }

    snap.action_note = actions.note();
    publish(std::move(snap));
}

}  // namespace poe::sim
