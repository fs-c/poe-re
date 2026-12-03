#include "game/skills.hpp"

#include "game/offsets.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace poe {
namespace {

constexpr std::size_t kMaxCooldownRecords = 64;
constexpr std::size_t kMaxCooldownUses = 8;
constexpr std::size_t kMaxGrantedSkills = 256;

bool finite_cd(float value) {
    return std::isfinite(value) && value > 0.02f && value < 600.0f;
}

struct BoundSlot {
    std::uintptr_t skill = 0;
    std::uintptr_t control = 0;
};

void read_bound_slots(const Game& game, std::uintptr_t ingame_state,
                      BoundSlot* out) {
    const auto table =
        ingame_state != 0
            ? game.read<std::uintptr_t>(ingame_state + off::kInGameStateBoundSkills)
            : std::nullopt;
    if (!table || *table == 0) {
        return;
    }
    for (std::uint32_t i = 0; i < off::kBoundSkillSlots; ++i) {
        const auto slot = game.read<std::uintptr_t>(
            *table + off::kBoundSkillTableSlots + i * 8);
        if (!slot || *slot == 0) {
            continue;
        }
        out[i].skill =
            game.read<std::uintptr_t>(*slot + off::kBoundSkillSlotSkill).value_or(0);
        out[i].control =
            game.read<std::uintptr_t>(*slot + off::kBoundSkillSlotControl)
                .value_or(0);
    }
}

// Cooldown record of the skill with this Skill+0x40 key, on the actor's skill
// manager.
void read_cooldown(const Game& game, std::uintptr_t manager, SkillSnapshot& skill) {
    const auto begin =
        game.read<std::uintptr_t>(manager + off::kSkillManagerCooldownsBegin);
    const auto end =
        game.read<std::uintptr_t>(manager + off::kSkillManagerCooldownsEnd);
    if (!begin || !end || *end < *begin ||
        (*end - *begin) % off::kSkillManagerCooldownStride != 0 ||
        (*end - *begin) / off::kSkillManagerCooldownStride > kMaxCooldownRecords) {
        return;
    }
    for (auto rec = *begin; rec < *end; rec += off::kSkillManagerCooldownStride) {
        const auto key = game.read<std::uint16_t>(rec + off::kCooldownSkillKey);
        if (!key || *key != skill.key) {
            continue;
        }
        if (const auto ms = game.read<std::uint32_t>(rec + off::kCooldownMs);
            ms && *ms > 0 && *ms < 600000) {
            skill.cooldown_base = static_cast<float>(*ms) / 1000.0f;
        }
        const auto uses_begin =
            game.read<std::uintptr_t>(rec + off::kCooldownUsesBegin);
        const auto uses_end = game.read<std::uintptr_t>(rec + off::kCooldownUsesEnd);
        const auto max_uses = game.read<std::uint32_t>(rec + off::kCooldownMaxUses);
        if (!uses_begin || !uses_end || !max_uses || *uses_end < *uses_begin ||
            (*uses_end - *uses_begin) % off::kCooldownUseStride != 0) {
            return;
        }
        const auto uses = (std::min)(
            static_cast<std::size_t>((*uses_end - *uses_begin) /
                                     off::kCooldownUseStride),
            kMaxCooldownUses);
        skill.on_cooldown = *max_uses > 0 && uses >= *max_uses;
        for (std::size_t u = 0; u < uses; ++u) {
            const auto entry = *uses_begin + u * off::kCooldownUseStride;
            const float remain = game.read<float>(entry).value_or(0.0f);
            const float duration = game.read<float>(entry + 4).value_or(0.0f);
            if (finite_cd(remain) && remain > skill.cooldown_remaining) {
                skill.cooldown_remaining = remain;
                skill.cooldown_duration =
                    finite_cd(duration) && duration >= remain ? duration : 0.0f;
            }
        }
        return;
    }
}

bool is_exerted_attack_display(const BuffSnapshot& b) {
    return b.def_index == off::kBuffDefIndexExertedAttackDisplay ||
           b.name == off::kBuffIdExertedAttackDisplay;
}

std::uint16_t exert_charges(const BuffSnapshot& b) {
    if (b.charges > 0) {
        return b.charges;
    }
    for (const auto mag : b.magnitudes) {
        if (mag > 0 && mag <= 64) {
            return static_cast<std::uint16_t>(mag);
        }
    }
    return 0;
}

// The exerted-attacks buff of this skill: matched by SkillId, else by key;
// the one with the most exerts left.
const BuffSnapshot* match_exert_buff(const BuffsSnapshot& buffs,
                                     const SkillSnapshot& skill) {
    const BuffSnapshot* by_id = nullptr;
    const BuffSnapshot* by_key = nullptr;
    const auto more = [](const BuffSnapshot* best, const BuffSnapshot& b) {
        return best == nullptr || exert_charges(b) > exert_charges(*best);
    };
    for (const auto& b : buffs.buffs) {
        if (!is_exerted_attack_display(b)) {
            continue;
        }
        if (skill.id != 0 && b.skill_id == skill.id && more(by_id, b)) {
            by_id = &b;
        }
        if (skill.key != 0 && b.skill_key == skill.key && more(by_key, b)) {
            by_key = &b;
        }
    }
    return by_id != nullptr ? by_id : by_key;
}

// The skill's own buff: same SkillId, preferring timed and longest left, or
// more charges.
const BuffSnapshot* match_skill_buff(const BuffsSnapshot& buffs,
                                     std::int16_t skill_id) {
    if (skill_id == 0 || skill_id == off::kSkillIdMove) {
        return nullptr;
    }
    const BuffSnapshot* best = nullptr;
    for (const auto& b : buffs.buffs) {
        if (b.skill_id != skill_id || b.name.empty() ||
            is_exerted_attack_display(b)) {
            continue;
        }
        if (best == nullptr ||
            (b.timed() && (!best->timed() || b.timer > best->timer)) ||
            b.charges > best->charges) {
            best = &b;
        }
    }
    return best;
}

void apply_effect(SkillSnapshot& s, const BuffsSnapshot& buffs) {
    const auto* named = match_skill_buff(buffs, s.id);
    const auto* exert = match_exert_buff(buffs, s);
    if (exert != nullptr && (s.warcry || (s.id != 0 && exert->skill_id == s.id))) {
        s.warcry = true;
        s.aura = false;
        s.effect_exerts = true;
        s.effect_active = true;
        s.effect_buff = exert->address;
        s.effect_charges = exert_charges(*exert);
        const auto* timer = named != nullptr && named->timed() && !exert->timed()
                                ? named
                                : exert;
        s.effect_remaining = timer->timer;
        s.effect_duration = timer->max_time;
    } else if (named != nullptr) {
        s.effect_active = true;
        s.effect_buff = named->address;
        s.effect_charges = named->charges;
        s.effect_remaining = named->timer;
        s.effect_duration = named->max_time;
    }
}

// 1-based ActiveSkillType id of a {row*, loader*} entry, 0 when unknown.
std::uint32_t type_id_from_entry(const Game& game, std::uintptr_t entry) {
    const auto row = game.read<std::uintptr_t>(entry);
    const auto loader = game.read<std::uintptr_t>(entry + 8);
    if (!row || !loader || *row == 0 || *loader == 0) {
        return 0;
    }
    const auto slot =
        game.read<std::uintptr_t>(*loader + off::kBuffLoaderTablePtr);
    if (!slot || *slot == 0) {
        return 0;
    }
    const auto index_from = [&](std::uintptr_t base) -> std::uint32_t {
        if (*row < base || (*row - base) % off::kActiveSkillTypeRowStride != 0) {
            return 0;
        }
        const auto idx = (*row - base) / off::kActiveSkillTypeRowStride;
        return idx < 512 ? static_cast<std::uint32_t>(idx + 1) : 0;
    };
    if (const auto id = index_from(*slot)) {
        return id;
    }
    const auto base = game.read<std::uintptr_t>(*slot);
    return base && *base != 0 ? index_from(*base) : 0;
}

struct SkillRowInfo {
    std::string id_name;
    std::string name;
    bool aura = false;
    bool warcry = false;
    bool travel = false;
    bool blink = false;
};

SkillRowInfo read_row_info(const Game& game, std::uintptr_t row) {
    SkillRowInfo info;
    if (const auto id = game.read<std::uintptr_t>(row + off::kActiveSkillsIdPtr);
        id && *id != 0) {
        info.id_name = game.read_dat_string(*id);
    }
    if (const auto name =
            game.read<std::uintptr_t>(row + off::kActiveSkillsDisplayedNamePtr);
        name && *name != 0) {
        info.name = game.read_dat_string(*name);
    }
    std::vector<std::uint32_t> types;
    const auto list = game.read<std::uintptr_t>(row + off::kActiveSkillsTypeList);
    if (list && *list != 0) {
        const auto count =
            game.read<std::uint64_t>(*list + off::kActiveSkillTypesCount);
        const auto begin =
            game.read<std::uintptr_t>(*list + off::kActiveSkillTypesBegin);
        if (count && begin && *count <= 32) {
            for (std::uint64_t i = 0; i < *count; ++i) {
                types.push_back(type_id_from_entry(
                    game, *begin + i * off::kActiveSkillTypeStride));
            }
        }
    }
    const auto has = [&](std::uint32_t want) {
        return std::find(types.begin(), types.end(), want) != types.end();
    };
    info.warcry = has(off::kActiveSkillTypeWarcry);
    info.blink = has(off::kActiveSkillTypeBlink);
    info.travel = !info.blink && has(off::kActiveSkillTypeTravel);
    info.aura = !info.warcry && (has(off::kActiveSkillTypeHasReservation) ||
                                 has(off::kActiveSkillTypeAura) ||
                                 has(off::kActiveSkillTypeHerald));
    return info;
}

// ActiveSkills rows are stable for the process, so each is read once. The
// Sim's tick is the only caller.
const SkillRowInfo& row_info(const Game& game, std::uintptr_t skill) {
    static std::unordered_map<std::uintptr_t, SkillRowInfo> cache;
    const auto handle = game.read<std::uintptr_t>(skill + off::kSkillActiveRow);
    const auto row = handle && *handle != 0 ? game.read<std::uintptr_t>(*handle)
                                            : std::nullopt;
    const auto key = row.value_or(0);
    if (const auto it = cache.find(key); it != cache.end()) {
        return it->second;
    }
    return cache.emplace(key, key != 0 ? read_row_info(game, key) : SkillRowInfo{})
        .first->second;
}

std::optional<SkillSnapshot> read_skill(const Game& game, std::uintptr_t addr,
                                        std::uintptr_t control) {
    if (!plausible_ptr(addr)) {
        return std::nullopt;
    }
    const auto id = game.read<std::int16_t>(addr + off::kSkillId);
    const auto key = game.read<std::uint16_t>(addr + off::kSkillKey);
    const auto granted = game.read<std::uint8_t>(addr + off::kSkillGranted);
    const auto suppressed = game.read<std::uint8_t>(addr + off::kSkillSuppressed);
    if (!id || !key || !granted || !suppressed) {
        return std::nullopt;
    }
    SkillSnapshot snap{};
    snap.address = addr;
    snap.control = control;
    snap.id = *id;
    snap.key = *key;
    snap.granted = *granted != 0;
    snap.suppressed = *suppressed != 0;
    const auto& info = row_info(game, addr);
    snap.id_name = info.id_name;
    snap.name = !info.name.empty()       ? info.name
                : !info.id_name.empty()  ? info.id_name
                : *id == off::kSkillIdMove ? "Move"
                                           : "";
    snap.aura = info.aura;
    snap.warcry = info.warcry;
    snap.travel = info.travel;
    snap.blink = info.blink;
    return snap;
}

void read_actor_action(const Game& game, std::uintptr_t actor,
                       const GameObjectHandle& player, SkillsSnapshot& snap) {
    const auto flags = game.read<std::uint16_t>(actor + off::kActorActionFlags);
    const auto action = game.read<std::uintptr_t>(actor + off::kActorCurrentAction);
    if (!flags || !action || !plausible_ptr(*action)) {
        return;
    }
    snap.current_action = *action;
    snap.current_skill_id =
        game.read<std::int16_t>(*action + off::kActionSkillId).value_or(0);
    snap.using_skill = (*flags & off::kActorActionFlagUsingAbility) != 0 &&
                       snap.current_skill_id != off::kSkillIdMove;
    if (!snap.using_skill) {
        return;
    }
    const auto animated = component(game, player, Component::Animated);
    const auto duration =
        game.read<float>(animated + off::kAnimatedClipDuration).value_or(0.0f);
    const auto elapsed =
        game.read<float>(animated + off::kAnimatedClipElapsed).value_or(-1.0f);
    if (animated != 0 && duration > 0.02f && duration <= 20.0f &&
        elapsed >= 0.0f && elapsed <= duration + 0.05f) {
        snap.anim_duration = duration;
        snap.anim_elapsed = elapsed;
    }
}

// Actor_GetSkillManager is `lea rax, [rcx+disp32]; ret` on skilled actors
// (the player); the base Actor's slot returns 0. The manager, or 0.
std::uintptr_t skill_manager(const Game& game, std::uintptr_t actor) {
    const auto vt = game.read<std::uintptr_t>(actor);
    const auto fn = vt && game.pointer_in_image(*vt)
                        ? game.read<std::uintptr_t>(*vt + off::kActorGetSkillManager)
                        : std::nullopt;
    std::uint8_t op[8]{};
    if (!fn || !game.pointer_in_image(*fn) || !game.read(*fn, op, sizeof(op)) ||
        op[0] != 0x48 || op[1] != 0x8D || op[2] != 0x81 || op[7] != 0xC3) {
        return 0;
    }
    const std::uint32_t disp = static_cast<std::uint32_t>(op[3]) |
                               (static_cast<std::uint32_t>(op[4]) << 8) |
                               (static_cast<std::uint32_t>(op[5]) << 16) |
                               (static_cast<std::uint32_t>(op[6]) << 24);
    return disp == off::kActorSkillManager ? actor + off::kActorSkillManager : 0;
}

void read_detonate_mines(const Game& game, std::uintptr_t actor,
                         std::uintptr_t manager, SkillsSnapshot& snap) {
    auto& d = snap.detonate;
    const auto flag = game.read<std::uint8_t>(actor + off::kActorDetonateMines);
    d.armed = flag && (*flag & off::kActorDetonateMinesBit) != 0;
    const auto begin =
        game.read<std::uintptr_t>(manager + off::kSkillManagerSkillsBegin);
    const auto end = game.read<std::uintptr_t>(manager + off::kSkillManagerSkillsEnd);
    if (!begin || !end || *end < *begin ||
        (*end - *begin) % off::kSkillManagerSkillStride != 0 ||
        (*end - *begin) / off::kSkillManagerSkillStride > kMaxGrantedSkills) {
        return;
    }
    for (auto entry = *begin; entry < *end; entry += off::kSkillManagerSkillStride) {
        const auto skill = game.read<std::uintptr_t>(entry).value_or(0);
        const auto id = plausible_ptr(skill)
                            ? game.read<std::int16_t>(skill + off::kSkillId)
                            : std::nullopt;
        if (!id || *id != off::kSkillIdDetonateMines) {
            continue;
        }
        const auto read = read_skill(
            game, skill, game.read<std::uintptr_t>(entry + 8).value_or(0));
        if (!read || read->control == 0) {
            return;
        }
        d.granted = true;
        d.skill = read->address;
        d.control = read->control;
        // The actor sync shows the button when mines are out and the skill
        // is ready.
        d.button = d.armed && read->ready();
        return;
    }
}

constexpr std::string_view kMoveLockoutBuff = "instant_movement_skill_delay";

}  // namespace

std::optional<SkillsSnapshot> read_skills(const Game& game,
                                          const GameObjectHandle& player,
                                          std::uintptr_t ingame_state,
                                          const BuffsSnapshot* buffs,
                                          const StatIds& stat_ids) {
    const auto actor = component(game, player, Component::Actor);
    if (actor == 0) {
        return std::nullopt;
    }
    SkillsSnapshot snap{};
    read_actor_action(game, actor, player, snap);
    const auto manager = skill_manager(game, actor);

    BoundSlot bound[off::kBoundSkillSlots]{};
    read_bound_slots(game, ingame_state, bound);
    for (std::uint32_t i = 0; i < off::kBoundSkillSlots; ++i) {
        auto skill = read_skill(game, bound[i].skill, bound[i].control);
        if (!skill) {
            continue;
        }
        skill->bound_slot = static_cast<int>(i);
        skill->action_index = off::kBoundSkillActionBase + i;
        if (manager != 0) {
            read_cooldown(game, manager, *skill);
        }
        if (buffs != nullptr) {
            apply_effect(*skill, *buffs);
        }
        if (const auto container =
                game.read<std::uintptr_t>(skill->address + off::kSkillStatsContainer)) {
            skill->stats = read_stats(game, *container, stat_ids).value_or(StatValues{});
        }
        snap.skills.push_back(std::move(*skill));
    }
    if (manager != 0) {
        read_detonate_mines(game, actor, manager, snap);
    }
    if (const auto stats = component(game, player, Component::Stats); stats != 0) {
        if (const auto container =
                game.read<std::uintptr_t>(stats + off::kStatsComponentContainer)) {
            snap.player_stats =
                read_stats(game, *container, stat_ids).value_or(StatValues{});
        }
    }
    if (buffs != nullptr) {
        for (const auto& b : buffs->buffs) {
            if (b.name == kMoveLockoutBuff && b.timed()) {
                snap.move_lockout = b.timer;
                snap.move_lockout_max = b.max_time;
            }
        }
    }
    return snap;
}

std::uint16_t SkillsSnapshot::move_key() const {
    for (const auto& skill : skills) {
        if (skill.id == off::kSkillIdMove && skill.key != 0) {
            return skill.key;
        }
    }
    return 0;
}

const SkillSnapshot* SkillsSnapshot::find(std::string_view id_name) const {
    if (id_name.empty()) {
        return nullptr;
    }
    for (const auto& skill : skills) {
        if (skill.id != off::kSkillIdMove && skill.id_name == id_name) {
            return &skill;
        }
    }
    return nullptr;
}

}  // namespace poe
