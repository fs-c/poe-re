#include "sim/skill_auto.hpp"


#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>
#include <string_view>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Mine detonate is mashed, not kept on a buff timer. This only stops a
// second QueueSkill before the first lands.
constexpr auto kDetonateRepeat = std::chrono::milliseconds(40);
// A hit stays pending this long so a cooldown or an animation can end.
constexpr auto kDamageLatch = std::chrono::milliseconds(1000);
// Life spent by a cast itself shows up on a later sample.
constexpr auto kDamageCostGuard = std::chrono::milliseconds(400);
// A curse with this little left is about to end.
constexpr float kCurseEnding = 0.35f;

// A buff name that belongs to a skill id or name ("Vulnerability",
// "curse_vulnerability"): letters and digits, case-insensitive. A buff name
// inside the skill's ("rage" in "bloodrage") is too loose below six letters.
bool names_related(std::string_view skill, std::string_view buff) {
    const auto alnum = [](std::string_view s) {
        std::string out;
        for (unsigned char ch : s) {
            if (std::isalnum(ch) != 0) {
                out.push_back(static_cast<char>(std::tolower(ch)));
            }
        }
        return out;
    };
    const auto want = alnum(skill);
    const auto have = alnum(buff);
    return want.size() >= 4 && have.size() >= 4 &&
           (have.find(want) != std::string::npos ||
            (have.size() >= 6 && want.find(have) != std::string::npos));
}

// The skill's curse on a monster: by name, preferring ours, then the one with
// the most left.
const MonsterDebuff* curse_on(const Monster& m, const SkillSnapshot& skill,
                              std::int32_t player_id) {
    const MonsterDebuff* any = nullptr;
    const MonsterDebuff* ours = nullptr;
    for (const auto& d : m.debuffs) {
        if (!names_related(skill.id_name, d.name) && !names_related(skill.name, d.name)) {
            continue;
        }
        if (player_id != 0 && d.source_id == player_id &&
            (ours == nullptr || d.remaining > ours->remaining)) {
            ours = &d;
        }
        if (any == nullptr || d.remaining > any->remaining) {
            any = &d;
        }
    }
    return ours != nullptr ? ours : any;
}

// Who to curse: the one whose curse ends soonest, then uniques, then the
// nearest. With `uncursed_only`, one without the curse when there is one.
const Monster* curse_target(const ActivitySnapshot& activity,
                            const SkillSnapshot& skill, bool uncursed_only) {
    const Monster* best = nullptr;
    const MonsterDebuff* best_curse = nullptr;
    for (const auto& m : activity.monsters) {
        if (m.rarity < kRarityRare || !activity.in_near_range(m)) {
            continue;
        }
        const auto* curse = curse_on(m, skill, activity.player_id);
        if (uncursed_only && curse != nullptr) {
            continue;
        }
        bool better = best == nullptr;
        if (!better && curse != nullptr && best_curse != nullptr &&
            std::abs(curse->remaining - best_curse->remaining) > 0.05f) {
            better = curse->remaining < best_curse->remaining;
        } else if (!better && (m.rarity == kRarityUnique) !=
                                  (best->rarity == kRarityUnique)) {
            better = m.rarity == kRarityUnique;
        } else if (!better) {
            better = dist_sq(m.at, activity.pos) < dist_sq(best->at, activity.pos);
        }
        if (better) {
            best = &m;
            best_curse = curse;
        }
    }
    if (best == nullptr && uncursed_only) {
        return curse_target(activity, skill, false);
    }
    return best;
}

}  // namespace

void SkillAutomator::reset() {
    const std::mt19937 rng = rng_;
    *this = SkillAutomator{};
    rng_ = rng;
}

int SkillAutomator::damage_taken(const LifeSnapshot* life) {
    if (life == nullptr || life->address == 0) {
        vitals_.reset();
        return 0;
    }
    int damage = 0;
    // A changed max or reservation (gear, auras) is not damage.
    if (vitals_ && vitals_->address == life->address &&
        vitals_->life.max == life->life.max && vitals_->es.max == life->es.max &&
        vitals_->life.reserved() == life->life.reserved() &&
        vitals_->es.reserved() == life->es.reserved()) {
        damage += (std::max)(vitals_->life.current - life->life.current, 0);
        if (!life->es_counts_against_mana) {
            damage += (std::max)(vitals_->es.current - life->es.current, 0);
        }
    }
    vitals_ = Vitals{life->address, life->life, life->es};
    return damage;
}

std::vector<SkillUse> SkillAutomator::tick(const Config& cfg,
                                           const SkillsSnapshot& skills,
                                           const ActivitySnapshot& activity,
                                           const LifeSnapshot* life,
                                           Clock::time_point now,
                                           std::vector<SkillStatus>& why) {
    std::vector<SkillUse> use;
    why.clear();
    const bool enemies_near = activity.near_hostiles();
    const bool low_mana = cfg.hold_at_low_mana && life != nullptr &&
                          life->mana.unreserved_max() > 0 &&
                          life->mana.unreserved_ratio() < cfg.min_mana;
    const bool hit = damage_taken(life) > 0 && now >= damage_ignore_until_;
    std::unordered_map<std::string, Watch> kept;

    for (const auto& s : skills.skills) {
        if (s.id_name.empty() || s.id == kSkillIdMove) {
            continue;
        }
        const auto rule = skill_rule(cfg, s.id_name);
        Watch& w = kept[s.id_name];
        if (const auto it = watch_.find(s.id_name);
            it != watch_.end() && it->second.skill == s.address) {
            w = it->second;
        }
        w.skill = s.address;

        const bool gated = rule.near_enemies && !enemies_near;
        const char* blocker = !s.granted                ? "not granted"
                              : s.suppressed            ? "suppressed"
                              : !s.ready()              ? "cooldown"
                              : now - w.last_cast < kRecastPad ? "just cast"
                              : rule.wait_for_animation && skills.using_skill
                                  ? "another skill in use"
                              : low_mana ? "low mana"
                                         : nullptr;
        const char* state = "";
        std::optional<SkillUse> cast;
        switch (rule.mode) {
            case SkillMode::Off:
                w = Watch{s.address};
                state = "off";
                break;

            case SkillMode::KeepUp: {
                // Toggle auras and warcries have no expiry to anticipate.
                const bool toggle = s.aura && !s.warcry;
                KeepUp::State effect{s.effect_active, s.effect_remaining,
                                     s.effect_buff};
                if (s.warcry) {
                    effect.active = s.effect_charges > 0;
                    effect.remaining = static_cast<float>(s.effect_charges);
                }
                effect.cooling_down = s.on_cooldown || s.cooldown_remaining > 0.05f;
                const bool timed = !toggle && !s.warcry;
                if (w.keep_up.tick(effect, blocker == nullptr && (toggle || !gated),
                                   timed ? cfg.jitter_s : 0.0f, timed, rng_, now)) {
                    cast = skill_use(s);
                }
                state = cast || effect.active ? w.keep_up.why()
                        : blocker != nullptr  ? blocker
                        : gated && !toggle    ? "no enemies near"
                                              : w.keep_up.why();
                break;
            }

            case SkillMode::OnInterval: {
                const auto interval = std::chrono::duration_cast<Clock::duration>(
                    std::chrono::duration<float>(rule.interval_s));
                if (blocker != nullptr) {
                    state = blocker;
                } else if (gated) {
                    state = "no enemies near";
                } else if (w.last_cast != Clock::time_point{} &&
                           now - w.last_cast < interval) {
                    state = "interval";
                } else {
                    cast = skill_use(s);
                }
                break;
            }

            case SkillMode::OnDamage: {
                if (hit) {
                    w.hit_at = now;
                }
                const bool pending = w.hit_at != Clock::time_point{} &&
                                     now - w.hit_at <= kDamageLatch &&
                                     w.hit_at > w.last_cast;
                if (!pending) {
                    state = "no hit";
                } else if (s.effect_active) {
                    state = "buff up";
                } else if (blocker != nullptr) {
                    state = blocker;
                } else {
                    cast = skill_use(s);
                    w.hit_at = {};
                    damage_ignore_until_ = now + kDamageCostGuard;
                }
                break;
            }

            case SkillMode::OnRares: {
                if (blocker != nullptr) {
                    state = blocker;
                    break;
                }
                if (!activity.near_hostiles(kRarityRare)) {
                    state = "no rares near";
                    break;
                }
                bool cursed = false;
                float least_left = 0.0f;
                for (const auto& m : activity.monsters) {
                    const auto* curse = m.rarity >= kRarityRare &&
                                                activity.in_near_range(m)
                                            ? curse_on(m, s, activity.player_id)
                                            : nullptr;
                    if (curse == nullptr) {
                        continue;
                    }
                    least_left = cursed ? (std::min)(least_left, curse->remaining)
                                        : curse->remaining;
                    w.curse_duration = (std::max)(w.curse_duration, curse->duration);
                    cursed = true;
                }
                if (cursed) {
                    w.curse_cast = false;
                }
                const auto hold = std::chrono::duration_cast<Clock::duration>(
                    std::chrono::duration<float>(
                        w.curse_duration > 0.5f ? w.curse_duration : rule.interval_s));
                const Monster* target = nullptr;
                if (cursed && least_left > kCurseEnding) {
                    state = "curse up";
                } else if (w.curse_cast && now - w.last_cast < KeepUp::kConfirm) {
                    state = "waiting for the curse";
                } else if (w.last_cast != Clock::time_point{} &&
                           now - w.last_cast < hold) {
                    state = "curse duration";
                } else if ((target = curse_target(activity, s, !cursed)) == nullptr) {
                    state = "no target";
                } else {
                    cast = skill_use(s, target->at);
                    w.curse_cast = true;
                }
                break;
            }
        }
        if (cast) {
            w.last_cast = now;
            use.push_back(*cast);
            state = "cast";
        }
        why.push_back({s.id_name, state});
    }
    watch_ = std::move(kept);

    const auto& mines = skills.detonate;
    const bool detonating = skills.using_skill &&
                            skills.current_skill_id == kSkillIdDetonateMines;
    if (cfg.detonate_mines && mines.button && !detonating &&
        now - last_detonate_ >= kDetonateRepeat) {
        last_detonate_ = now;
        use.push_back({mines.skill, mines.control, kDetonateMinesAction, std::nullopt,
                       kSkillIdDetonateMines});
    }
    return use;
}

}  // namespace poe::sim
