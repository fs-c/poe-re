#include "sim/sim.hpp"

#include "game/actions.hpp"
#include "game/activity.hpp"
#include "game/log.hpp"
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
    pilot_.reset();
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

std::optional<Sim::LiveView> Sim::live_view() const {
    const auto player = pause_player();
    if (!player || !game_.ready()) {
        return std::nullopt;
    }
    LiveView view;
    const auto camera = read_camera(game_, player->the_game);
    const auto xy = read_world_xy(game_, player->handle);
    if (!camera || !xy) {
        return std::nullopt;
    }
    view.camera = *camera;
    view.x = xy->first;
    view.y = xy->second;
    return view;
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

CharacterConfig Sim::character_config() const {
    std::lock_guard<std::mutex> lock(mu_);
    return character_;
}

void Sim::set_character_config(CharacterConfig cfg) {
    std::lock_guard<std::mutex> lock(mu_);
    character_ = cfg;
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

PilotConfig Sim::pilot_config() const {
    std::lock_guard<std::mutex> lock(mu_);
    return pilot_cfg_;
}

bool Sim::take_config_dirty() {
    std::lock_guard<std::mutex> lock(mu_);
    const bool dirty = config_dirty_;
    config_dirty_ = false;
    return dirty;
}

void Sim::set_pilot_config(PilotConfig cfg) {
    cfg.range_cells = clamp_attack_range(cfg.range_cells);
    cfg.attack_pause_s =
        std::clamp(cfg.attack_pause_s, kAttackPauseMin, kAttackPauseMax);
    cfg.dps_window_s =
        std::clamp(cfg.dps_window_s, kDpsWindowMin, kDpsWindowMax);
    for (auto& rule : cfg.rules) {
        rule.policy = target_policy_from_int(static_cast<int>(rule.policy));
        rule.budget_s = std::clamp(rule.budget_s, 0.0f, kBudgetMax);
    }
    cfg.loot.range_cells =
        std::clamp(cfg.loot.range_cells, kLootRangeMin, kLootRangeMax);
    for (auto& rule : cfg.loot.rules) {
        rule.min_rarity = std::clamp(rule.min_rarity, 0, 3);
    }
    if (cfg.loot.rules.size() > static_cast<std::size_t>(kMaxLootRules)) {
        cfg.loot.rules.resize(static_cast<std::size_t>(kMaxLootRules));
    }
    cfg.danger_space = std::clamp(cfg.danger_space, kDangerMin, kDangerMax);
    cfg.danger_leave =
        std::clamp(cfg.danger_leave, cfg.danger_space, kDangerMax);
    std::lock_guard<std::mutex> lock(mu_);
    pilot_cfg_ = std::move(cfg);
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

    auto player = locator_.refresh(game_);
    if (!player) {
        reset_automators();
        last_session_ = 0;
        snap.status = "not in an instance";
        publish(std::move(snap));
        return;
    }
    if (player->life) {
        player->life->es_counts_against_mana =
            character_config().es_counts_against_mana;
    }

    snap.player = player;
    snap.status = "in instance";
    snap.camera = read_camera(game_, player->the_game);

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
            dbg("flask: slot %d used", slot + 1);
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
            const auto it = std::find_if(
                snap.skills->skills.begin(), snap.skills->skills.end(),
                [&](const SkillSnapshot& k) { return k.address == use.skill; });
            dbg("skill: %s used", it != snap.skills->skills.end()
                                      ? it->name.c_str()
                                      : "unknown skill");
            actions.use_skill(game_, *player, use);
        }
        snap.skill_auto_note = skill_automator_.debug_note();
    } else {
        skill_automator_.reset();
    }

    PilotConfig pilot_cfg;
    ExploreConfig explore_cfg;
    bool toggle = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        pilot_cfg = pilot_cfg_;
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
        manual_left_s = (std::max)(0.0f, explore_cfg.manual_pause_s - idle.count());
    }
    const bool manual = manual_left_s > 0.0f;
    // The route plans with the movement the Pilot has. The Pilot neither
    // fights nor moves while the game is paused or the player is in control;
    // planning carries on.
    const auto* skills = snap.skills ? &*snap.skills : nullptr;
    const MoveSkills move =
        skills != nullptr
            ? movement_skills(*skills, explore_cfg.travel_id, explore_cfg.blink_id)
            : MoveSkills{};
    explorer_.update(explore_cfg, snap.activity, pilot_.model(move));
    const PilotHold hold = paused   ? PilotHold::Paused
                           : manual ? PilotHold::Manual
                                    : PilotHold::None;
    snap.pilot = pilot_.tick(pilot_cfg, snap.activity, skills,
                             player->life ? &*player->life : nullptr, move,
                             explorer_, actions, game_, *player, now, hold);
    snap.explore = explorer_.snapshot();
    snap.explore.manual_left_s = paused ? 0.0f : manual_left_s;

    snap.action_note = actions.note();
    publish(std::move(snap));
}

}  // namespace poe::sim
