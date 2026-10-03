#include "sim/skill_auto.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"

#include <algorithm>
#include <cstdio>

namespace poe {
namespace {

constexpr auto kRecastCooldown = std::chrono::milliseconds(250);
// Mine detonate is mashed, not kept on a buff timer. One area tick is
// enough; this only stops a second QueueSkill before the first lands.
constexpr auto kDetonateRepeat = std::chrono::milliseconds(40);
constexpr auto kKeepUpConfirm = std::chrono::milliseconds(750);
// A hit stays armed this long so cooldown or an animation can finish.
constexpr auto kDamageTakenLatch = std::chrono::milliseconds(1000);
// Life spent by the cast itself shows up on a later sample.
constexpr auto kDamageTakenCostGuard = std::chrono::milliseconds(400);

bool can_use(const SkillSnapshot& skill) {
    if (skill.address == 0 || skill.control == 0) {
        return false;
    }
    if (!skill.usable) {
        return false;
    }
    if (skill.on_cooldown || skill.cooldown_remaining > 0.05f) {
        return false;
    }
    if (skill.id == off::kSkillIdMove) {
        return false;
    }
    return true;
}

std::chrono::milliseconds delay_after_drop(float delay_s) {
    if (delay_s <= 0.0f) {
        return std::chrono::milliseconds{0};
    }
    return std::chrono::milliseconds{static_cast<int>(delay_s * 1000.0f + 0.5f)};
}

// Toggle auras stay on until cancelled; recasting while up turns them off.
bool is_toggle_aura(const SkillSnapshot& skill) {
    return skill.aura && !skill.warcry;
}

bool duration_keep_up_active(const SkillSnapshot& skill) {
    return skill.effect_active || skill.aura_active;
}

const NearbyDebuff* match_rare_debuff(const NearbyRare& rare,
                                      const SkillSnapshot& skill,
                                      std::int32_t player_id) {
    const NearbyDebuff* named = nullptr;
    const NearbyDebuff* sourced = nullptr;
    for (const auto& d : rare.debuffs) {
        const bool id_hit = skill_buff_names_related(skill.id_name, d.name);
        const bool name_hit = skill_buff_names_related(skill.name, d.name);
        if (!id_hit && !name_hit) {
            continue;
        }
        if (player_id != 0 && d.source_id == player_id) {
            if (sourced == nullptr || d.remaining > sourced->remaining) {
                sourced = &d;
            }
        }
        if (named == nullptr || d.remaining > named->remaining) {
            named = &d;
        }
    }
    if (sourced != nullptr) {
        return sourced;
    }
    return named;
}

float rare_dist_sq(const NearbyRare& rare, const ActivitySnapshot& activity) {
    if (rare.has_world && activity.has_pos) {
        const float dx = rare.x - activity.x;
        const float dy = rare.y - activity.y;
        return dx * dx + dy * dy;
    }
    const float dx = static_cast<float>(rare.grid_x - activity.grid_x);
    const float dy = static_cast<float>(rare.grid_y - activity.grid_y);
    return dx * dx + dy * dy;
}

const NearbyRare* pick_keep_up_rare(const ActivitySnapshot& activity,
                                    const SkillSnapshot& skill,
                                    bool uncursed_only) {
    const NearbyRare* best = nullptr;
    const NearbyDebuff* best_d = nullptr;
    float best_dist = 0.0f;
    for (const auto& rare : activity.rares) {
        if (!rare.has_world && rare.grid_x == 0 && rare.grid_y == 0) {
            continue;
        }
        const auto* d = match_rare_debuff(rare, skill, activity.player_id);
        if (uncursed_only && d != nullptr) {
            continue;
        }
        const float dist = rare_dist_sq(rare, activity);
        if (best == nullptr) {
            best = &rare;
            best_d = d;
            best_dist = dist;
            continue;
        }
        if (!uncursed_only && d != nullptr && best_d != nullptr) {
            if (d->remaining + 0.05f < best_d->remaining) {
                best = &rare;
                best_d = d;
                best_dist = dist;
                continue;
            }
            if (d->remaining > best_d->remaining + 0.05f) {
                continue;
            }
        }
        const bool a_unique = rare.rarity == kRarityUnique;
        const bool b_unique = best->rarity == kRarityUnique;
        if (a_unique != b_unique) {
            if (a_unique) {
                best = &rare;
                best_d = d;
                best_dist = dist;
            }
            continue;
        }
        if (dist < best_dist) {
            best = &rare;
            best_d = d;
            best_dist = dist;
        }
    }
    if (best == nullptr && uncursed_only) {
        return pick_keep_up_rare(activity, skill, false);
    }
    return best;
}

SkillUseIntent targeted_intent(const SkillSnapshot& skill,
                               const NearbyRare& rare) {
    SkillUseIntent i{};
    i.skill = skill.address;
    i.control = skill.control;
    i.action_index = skill.action_index;
    i.skill_id = skill.flags;
    i.grid_x = rare.grid_x;
    i.grid_y = rare.grid_y;
    if (rare.has_world) {
        i.world_x = rare.x;
        i.world_y = rare.y;
    } else {
        i.world_x = (static_cast<float>(rare.grid_x) + 0.5f) * kTileWorld;
        i.world_y = (static_cast<float>(rare.grid_y) + 0.5f) * kTileWorld;
    }
    i.targeted = true;
    return i;
}

void keep_note(std::string& note,
               const SkillSnapshot& skill,
               bool seen_effect,
               bool fired,
               bool gated,
               bool global_anim,
               bool rule_anim,
               bool low_mana,
               bool using_skill,
               const char* reason) {
    char buf[480];
    std::snprintf(
        buf, sizeof(buf),
        "keep %s: %s use=%d cd=%d/%.2f/%.2f fx=%d/%.2f aura=%d/%d war=%d ch=%u "
        "seen=%d fired=%d gate=%d ganim=%d ranim=%d mana=%d using=%d",
        skill.id_name.c_str(), reason, skill.usable ? 1 : 0,
        skill.on_cooldown ? 1 : 0, skill.cooldown_remaining,
        skill.cooldown_duration, skill.effect_active ? 1 : 0,
        skill.effect_remaining, skill.aura ? 1 : 0, skill.aura_active ? 1 : 0,
        skill.warcry ? 1 : 0, static_cast<unsigned>(skill.effect_charges),
        seen_effect ? 1 : 0, fired ? 1 : 0, gated ? 1 : 0, global_anim ? 1 : 0,
        rule_anim ? 1 : 0, low_mana ? 1 : 0, using_skill ? 1 : 0);
    note = buf;
}

void damage_note(std::string& note,
                 const SkillSnapshot& skill,
                 int damage,
                 bool pending,
                 const char* reason) {
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "%s: %s dmg=%d use=%d cd=%.2f fx=%d pending=%d",
                  skill.id_name.c_str(), reason, damage, skill.usable ? 1 : 0,
                  skill.cooldown_remaining, skill.effect_active ? 1 : 0,
                  pending ? 1 : 0);
    note = buf;
}

void rares_note(std::string& note,
                const SkillSnapshot& skill,
                const ActivitySnapshot& activity,
                bool seen_effect,
                bool fired,
                const char* reason) {
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "%s: %s rares=%d/%d ids=%zu key=%u id=%d usable=%d cd=%.2f "
                  "seen=%d fired=%d",
                  skill.id_name.c_str(), reason, activity.rare_count,
                  activity.unique_count, activity.rares.size(),
                  static_cast<unsigned>(skill.flags),
                  static_cast<int>(skill.id), skill.usable ? 1 : 0,
                  skill.cooldown_remaining, seen_effect ? 1 : 0,
                  fired ? 1 : 0);
    note = buf;
}

bool skill_diag_due() {
    static auto next = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (now < next) {
        return false;
    }
    next = now + std::chrono::seconds(2);
    return true;
}

void log_skill_rule(bool beat, const SkillSnapshot& skill, const SkillAutoRule& rule,
                    bool near_hostiles, bool gated) {
    char line[240];
    std::snprintf(line, sizeof(line),
                  "skill '%s' mode=%d near=%d hostiles=%d gated=%d aura=%d",
                  skill.id_name.c_str(), static_cast<int>(rule.mode),
                  rule.near_enemies ? 1 : 0, near_hostiles ? 1 : 0, gated ? 1 : 0,
                  is_toggle_aura(skill) ? 1 : 0);
    static std::unordered_map<std::string, std::string> last;
    auto& prev = last[skill.id_name];
    if (!beat && prev == line) {
        return;
    }
    prev = line;
    dbg("%s", line);
}

}  // namespace

void SkillAutomator::reset() {
    watch_.clear();
    vitals_ = {};
    damage_ignore_until_ = {};
    last_detonate_ = {};
    debug_note_.clear();
}

float SkillAutomator::sample_delay(float sigma_s) {
    if (!(sigma_s > 0.0005f)) {
        return 0.0f;
    }
    std::normal_distribution<float> dist(0.0f, sigma_s);
    const float cap = 3.0f * sigma_s;
    return std::clamp(dist(rng_), -cap, cap);
}

std::vector<SkillUseIntent> SkillAutomator::evaluate(
    const SkillAutoConfig& cfg, const SkillsSnapshot& skills,
    std::chrono::steady_clock::time_point now,
    const ActivitySnapshot& activity, float jitter_sigma_s,
    const LifeSnapshot* life) {
    std::vector<SkillUseIntent> fire;
    std::unordered_map<std::string, bool> seen;
    seen.reserve(skills.skills.size());
    const bool near_hostiles = activity.near_hostiles();
    const bool skill_beat = skill_diag_due();
    static bool skill_announced = false;
    if (!skill_announced) {
        skill_announced = true;
        dbg("skill diag");
    }
    if (skill_beat) {
        dbg("skill rules=%zu hostiles=%d enemies=%d", cfg.rules.size(), near_hostiles ? 1 : 0,
            activity.enemy_count);
    }
    const float min_mana = std::clamp(cfg.min_mana, kSkillAutoMinManaMin,
                                      kSkillAutoMinManaMax);
    const bool low_mana =
        cfg.require_min_mana && life != nullptr &&
        life->mana.unreserved_max() > 0 &&
        life->mana.unreserved_ratio() < min_mana;
    debug_note_.clear();

    int damage = 0;
    bool took_damage = false;
    if (life == nullptr || life->address == 0) {
        vitals_ = {};
    } else {
        const auto& pool_life = life->life;
        const auto& pool_es = life->es;
        const auto life_reserved = pool_life.reserved();
        const auto es_reserved = pool_es.reserved();
        if (vitals_.valid && vitals_.address == life->address &&
            vitals_.life_max == pool_life.max &&
            vitals_.es_max == pool_es.max &&
            vitals_.life_reserved == life_reserved &&
            vitals_.es_reserved == es_reserved) {
            const int life_drop = vitals_.life - pool_life.current;
            const int es_drop = vitals_.es - pool_es.current;
            if (life_drop > 0) {
                damage += life_drop;
            }
            if (es_drop > 0) {
                damage += es_drop;
            }
            took_damage = damage > 0;
        }
        vitals_.valid = true;
        vitals_.address = life->address;
        vitals_.life = pool_life.current;
        vitals_.es = pool_es.current;
        vitals_.life_max = pool_life.max;
        vitals_.es_max = pool_es.max;
        vitals_.life_reserved = life_reserved;
        vitals_.es_reserved = es_reserved;
    }
    // Snapshot before this pass. A cast below arms the guard for the next
    // sample, and every skill this frame still sees the hit that just landed.
    const auto damage_ignore_until = damage_ignore_until_;

    for (const auto& skill : skills.skills) {
        if (skill.id_name.empty() || skill.id == off::kSkillIdMove) {
            continue;
        }
        seen[skill.id_name] = true;
        const auto rule = cfg.rule_for(skill.id_name);
        Watch& w = watch_[skill.id_name];
        if (skill.address != w.skill) {
            w = {};
            w.skill = skill.address;
        }

        if (rule.mode == SkillAutoMode::Off) {
            w = {};
            w.skill = skill.address;
            continue;
        }

        const bool cooling = now - w.last_fire < kRecastCooldown;
        const bool gated = rule.near_enemies && !near_hostiles;
        log_skill_rule(skill_beat, skill, rule, near_hostiles, gated);
        const bool wait_anim = cfg.wait_for_animation && skills.using_skill;
        const bool busy =
            !can_use(skill) || cooling || wait_anim || low_mana;

        if (rule.mode == SkillAutoMode::OnInterval) {
            if (busy || gated) {
                continue;
            }
            const auto wait =
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<float>(rule.interval_s));
            if (w.last_fire != std::chrono::steady_clock::time_point{} &&
                now - w.last_fire < wait) {
                continue;
            }
            w.last_fire = now;
            w.fired = true;
            fire.push_back(
                SkillUseIntent{skill.address, skill.control, skill.action_index});
            continue;
        }

        if (rule.mode == SkillAutoMode::OnDamageTaken) {
            if (took_damage && now >= damage_ignore_until) {
                w.hit_at = now;
            }
            const bool pending =
                w.hit_at != std::chrono::steady_clock::time_point{} &&
                now - w.hit_at <= kDamageTakenLatch &&
                (w.last_fire == std::chrono::steady_clock::time_point{} ||
                 w.hit_at > w.last_fire);
            auto skip = [&](const char* reason) {
                damage_note(debug_note_, skill, damage, pending, reason);
            };
            if (!pending) {
                skip(life == nullptr ? "no life" : "idle");
                continue;
            }
            if (duration_keep_up_active(skill)) {
                skip("buff up");
                continue;
            }
            if (!can_use(skill)) {
                skip(skill.usable ? (skill.on_cooldown ? "cooldown" : "unusable")
                                  : "not granted");
                continue;
            }
            if (cooling) {
                skip("recast pad");
                continue;
            }
            if (wait_anim) {
                skip("anim");
                continue;
            }
            if (low_mana) {
                skip("low mana");
                continue;
            }
            w.last_fire = now;
            w.hit_at = {};
            w.fired = true;
            damage_ignore_until_ = now + kDamageTakenCostGuard;
            fire.push_back(SkillUseIntent{skill.address, skill.control,
                                          skill.action_index});
            skip("fire");
            continue;
        }

        if (rule.mode == SkillAutoMode::KeepUpOnRares) {
            auto skip = [&](const char* reason) {
                rares_note(debug_note_, skill, activity, w.seen_effect, w.fired,
                           reason);
            };
            if (!can_use(skill)) {
                skip(skill.usable ? (skill.on_cooldown ? "cooldown" : "unusable")
                                  : "not granted");
                continue;
            }
            if (cooling) {
                skip("recast pad");
                continue;
            }
            if (wait_anim) {
                skip("anim");
                continue;
            }
            if (low_mana) {
                skip("low mana");
                continue;
            }
            if (!activity.near_rares()) {
                skip("no rares");
                continue;
            }
            bool matched = false;
            float min_remain = 0.0f;
            float max_duration = 0.0f;
            for (const auto& rare : activity.rares) {
                const auto* d =
                    match_rare_debuff(rare, skill, activity.player_id);
                if (d == nullptr) {
                    continue;
                }
                if (!matched || d->remaining < min_remain) {
                    min_remain = d->remaining;
                }
                if (d->duration > max_duration) {
                    max_duration = d->duration;
                }
                matched = true;
            }
            if (matched) {
                w.seen_effect = true;
                if (max_duration > w.last_duration) {
                    w.last_duration = max_duration;
                }
            }

            const float hold_s =
                w.last_duration > 0.5f ? w.last_duration : rule.interval_s;
            auto hold_elapsed = [&]() {
                if (w.last_fire == std::chrono::steady_clock::time_point{}) {
                    return true;
                }
                const auto wait = std::chrono::duration_cast<
                    std::chrono::steady_clock::duration>(
                    std::chrono::duration<float>(hold_s));
                return now - w.last_fire >= wait;
            };

            if (matched && min_remain > 0.35f) {
                w.last_remaining = min_remain;
                skip("curse up");
                continue;
            }

            w.last_remaining = 0.0f;
            if (w.fired && now - w.last_fire < kKeepUpConfirm) {
                skip("confirm");
                continue;
            }
            w.fired = false;
            w.armed = false;
            if (!hold_elapsed()) {
                skip("duration");
                continue;
            }

            const auto* target = pick_keep_up_rare(activity, skill, !matched);
            if (target == nullptr) {
                skip("no grid");
                continue;
            }
            w.last_fire = now;
            w.fired = true;
            fire.push_back(targeted_intent(skill, *target));
            rares_note(debug_note_, skill, activity, w.seen_effect, w.fired,
                       "fire");
            continue;
        }

        // KeepUp.
        if (skill.effect_charges > 0 || skill.effect_exerts) {
            w.seen_charges = true;
        }
        const bool global_anim = cfg.wait_for_animation && skills.using_skill;
        const bool rule_anim = rule.wait_for_animation && skills.using_skill;
        auto keep_log = [&](const char* reason) {
            keep_note(debug_note_, skill, w.seen_effect, w.fired, gated,
                      global_anim, rule_anim, low_mana, skills.using_skill,
                      reason);
        };

        if (is_toggle_aura(skill)) {
            if (skill.aura_active) {
                w.fired = false;
                w.seen_effect = true;
                keep_log("aura on");
                continue;
            }
            if (w.fired && now - w.last_fire < kKeepUpConfirm) {
                keep_log("aura confirm");
                continue;
            }
            w.fired = false;
            if (busy) {
                keep_log("aura wait");
                continue;
            }
            w.last_fire = now;
            w.fired = true;
            keep_log("aura fire");
            fire.push_back(
                SkillUseIntent{skill.address, skill.control, skill.action_index});
            continue;
        }

        if (skill.warcry) {
            if (skill.effect_charges > 0) {
                if (w.buff != 0 && skill.effect_buff != 0 &&
                    skill.effect_buff != w.buff) {
                    w.fired = false;
                } else if (w.fired &&
                           skill.effect_charges > w.last_charges) {
                    w.fired = false;
                }
                w.buff = skill.effect_buff;
                w.seen_effect = true;
                w.last_charges = skill.effect_charges;
                w.dropped = false;
                keep_log("warcry up");
                continue;
            }
            w.last_charges = 0;
            w.buff = 0;
            if (w.fired) {
                if (now - w.last_fire < kKeepUpConfirm) {
                    keep_log("warcry confirm");
                    continue;
                }
                w.fired = false;
            }
            if (busy || gated) {
                keep_log(gated ? "warcry hostiles" : "warcry wait");
                continue;
            }
            w.last_fire = now;
            w.fired = true;
            keep_log("warcry fire");
            fire.push_back(
                SkillUseIntent{skill.address, skill.control, skill.action_index});
            continue;
        }

        const bool active = duration_keep_up_active(skill);
        if (active) {
            if (w.buff != 0 && skill.effect_buff != 0 &&
                skill.effect_buff != w.buff) {
                w.fired = false;
                w.armed = false;
                w.dropped = false;
            } else if (w.fired &&
                       skill.effect_remaining > w.last_remaining + 0.25f) {
                w.fired = false;
                w.armed = false;
                w.dropped = false;
            }
            w.buff = skill.effect_buff;
            w.seen_effect = true;
            w.last_remaining = skill.effect_remaining;
            if (w.fired) {
                keep_log("buff held");
                continue;
            }
            if (!w.armed) {
                w.delay_s = sample_delay(jitter_sigma_s);
                w.armed = true;
            }
            if (w.delay_s < 0.0f && skill.effect_remaining <= -w.delay_s &&
                !busy && !gated) {
                w.last_fire = now;
                w.fired = true;
                keep_log("buff fire");
                fire.push_back(SkillUseIntent{skill.address, skill.control,
                                              skill.action_index});
                continue;
            }
            keep_log("buff up");
            continue;
        }

        w.last_remaining = 0.0f;
        w.buff = 0;
        if (!w.seen_effect) {
            // No associated effect. Recast only after this cast's cooldown
            // was observed, so a skill with neither a buff nor a cooldown
            // is not repeated. Warcries never reach here.
            const bool cooling =
                skill.on_cooldown || skill.cooldown_remaining > 0.05f;
            if (cooling) {
                w.fired = false;
                keep_log("cd cooling");
                continue;
            }
            if (w.fired) {
                keep_log("cd latch");
                continue;
            }
            const bool wait_anim =
                rule.wait_for_animation && skills.using_skill;
            const bool pad =
                w.last_fire != std::chrono::steady_clock::time_point{} &&
                now - w.last_fire < kRecastCooldown;
            if (!can_use(skill) || pad || wait_anim || low_mana || gated) {
                keep_log(gated        ? "cd hostiles"
                         : wait_anim  ? "cd anim"
                         : low_mana   ? "cd mana"
                         : pad        ? "cd pad"
                                      : "cd unusable");
                continue;
            }
            w.last_fire = now;
            w.fired = true;
            keep_log("cd fire");
            fire.push_back(SkillUseIntent{skill.address, skill.control,
                                          skill.action_index});
            continue;
        }
        if (w.fired) {
            if (now - w.last_fire < kKeepUpConfirm) {
                keep_log("drop confirm");
                continue;
            }
            w.seen_effect = false;
            w.armed = false;
            w.dropped = false;
            w.fired = false;
            keep_log("drop clear");
            continue;
        }
        if (busy) {
            keep_log("drop wait");
            continue;
        }
        if (!w.dropped) {
            w.dropped = true;
            w.dropped_at = now;
        }
        if (now < w.dropped_at + delay_after_drop(w.delay_s) || gated) {
            keep_log(gated ? "drop hostiles" : "drop delay");
            continue;
        }
        w.last_fire = now;
        w.fired = true;
        w.seen_effect = false;
        keep_log("drop fire");
        fire.push_back(
            SkillUseIntent{skill.address, skill.control, skill.action_index});
    }

    for (auto it = watch_.begin(); it != watch_.end();) {
        if (seen.find(it->first) == seen.end()) {
            it = watch_.erase(it);
        } else {
            ++it;
        }
    }

    const auto& mines = skills.detonate;
    const bool detonating =
        skills.using_skill &&
        skills.current_skill_id == off::kSkillIdDetonateMines;
    if (cfg.detonate_mines && mines.button && mines.skill != 0 &&
        mines.control != 0 && !detonating &&
        now - last_detonate_ >= kDetonateRepeat) {
        last_detonate_ = now;
        fire.push_back(SkillUseIntent{mines.skill, mines.control,
                                       off::kDetonateMinesAction});
    }
    return fire;
}

}  // namespace poe
