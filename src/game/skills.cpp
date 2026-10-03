#include "game/skills.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cctype>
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
constexpr std::size_t kMaxNameChars = 96;

std::string utf8_from_wide(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                          static_cast<int>(wide.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        out.data(), bytes, nullptr, nullptr);
    return out;
}

bool printable_ascii(std::string_view s) {
    if (s.empty()) {
        return false;
    }
    for (unsigned char ch : s) {
        if (ch < 32 || ch > 126) {
            return false;
        }
    }
    return true;
}

std::string read_dat_string(const Game& game, std::uintptr_t ptr) {
    if (ptr == 0) {
        return {};
    }
    const auto b0 = game.read<std::uint8_t>(ptr);
    const auto b1 = game.read<std::uint8_t>(ptr + 1);
    if (!b0 || *b0 == 0) {
        return {};
    }
    if (b1 && *b1 == 0) {
        const auto wide = game.read_utf16(ptr, kMaxNameChars);
        if (!wide || wide->empty()) {
            return {};
        }
        for (wchar_t ch : *wide) {
            if (ch < 32 && ch != 9) {
                return {};
            }
        }
        return utf8_from_wide(*wide);
    }
    const auto ascii = game.read_ascii(ptr, kMaxNameChars);
    if (!ascii || !printable_ascii(*ascii)) {
        return {};
    }
    return *ascii;
}

bool finite_cd(float value) {
    return std::isfinite(value) && value > 0.02f && value < 600.0f;
}

struct BoundSlot {
    std::uintptr_t skill = 0;
    std::uintptr_t control = 0;
};

void read_bound_slots(const Game& game,
                      std::uintptr_t ingame_state,
                      BoundSlot* out,
                      std::uintptr_t& table_out) {
    table_out = 0;
    if (ingame_state == 0) {
        return;
    }
    const auto table =
        game.read<std::uintptr_t>(ingame_state + off::kInGameStateBoundSkills);
    if (!table || *table == 0) {
        return;
    }
    table_out = *table;
    for (std::uint32_t i = 0; i < off::kBoundSkillSlots; ++i) {
        const auto slot_ptr = game.read<std::uintptr_t>(
            *table + off::kBoundSkillTableSlots + i * 8);
        if (!slot_ptr || *slot_ptr == 0) {
            continue;
        }
        const auto skill =
            game.read<std::uintptr_t>(*slot_ptr + off::kBoundSkillSlotSkill);
        const auto control =
            game.read<std::uintptr_t>(*slot_ptr + off::kBoundSkillSlotControl);
        if (skill && *skill != 0) {
            out[i].skill = *skill;
            out[i].control = control ? *control : 0;
        }
    }
}

struct CooldownInfo {
    bool on_cooldown = false;
    float remaining = 0.0f;
    float duration = 0.0f;
};

CooldownInfo read_cooldown(const Game& game,
                           std::uintptr_t actor,
                           std::uint32_t key,
                           std::uint16_t flags) {
    CooldownInfo info{};
    const auto begin =
        game.read<std::uintptr_t>(actor + off::kActorCooldownsBegin);
    const auto end = game.read<std::uintptr_t>(actor + off::kActorCooldownsEnd);
    if (!begin || !end || *end < *begin) {
        return info;
    }
    const auto bytes = *end - *begin;
    if (bytes % off::kActorCooldownStride != 0) {
        return info;
    }
    auto count = bytes / off::kActorCooldownStride;
    if (count > kMaxCooldownRecords) {
        return info;
    }
    for (std::uint64_t i = 0; i < count; ++i) {
        const auto rec = *begin + i * off::kActorCooldownStride;
        const auto rec_key = game.read<std::uint32_t>(rec + off::kCooldownKey);
        const auto rec_flags =
            game.read<std::uint16_t>(rec + off::kCooldownFlags);
        if (!rec_key || *rec_key != key) {
            continue;
        }
        if (rec_flags && *rec_flags != flags) {
            continue;
        }
        const auto uses_begin =
            game.read<std::uintptr_t>(rec + off::kCooldownUsesBegin);
        const auto uses_end =
            game.read<std::uintptr_t>(rec + off::kCooldownUsesEnd);
        const auto max_uses =
            game.read<std::uint32_t>(rec + off::kCooldownMaxUses);
        if (!uses_begin || !uses_end || !max_uses || *uses_end < *uses_begin) {
            return info;
        }
        const auto use_bytes = *uses_end - *uses_begin;
        if (use_bytes % off::kCooldownUseStride != 0) {
            return info;
        }
        auto uses = use_bytes / off::kCooldownUseStride;
        if (uses > kMaxCooldownUses) {
            uses = kMaxCooldownUses;
        }
        info.on_cooldown = *max_uses > 0 && uses >= *max_uses;
        for (std::uint64_t u = 0; u < uses; ++u) {
            const auto entry = *uses_begin + u * off::kCooldownUseStride;
            const auto a = game.read<float>(entry);
            const auto b = game.read<float>(entry + 4);
            float remain = 0.0f;
            float dur = 0.0f;
            if (a && finite_cd(*a)) {
                remain = *a;
            }
            if (b && finite_cd(*b) && *b >= remain) {
                dur = *b;
            }
            if (remain > info.remaining) {
                info.remaining = remain;
                info.duration = dur;
            }
        }
        return info;
    }
    return info;
}

bool is_exerted_attack_display(const BuffSnapshot& b) {
    if (b.def_index == off::kBuffDefIndexExertedAttackDisplay) {
        return true;
    }
    return b.name == off::kBuffIdExertedAttackDisplay;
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

const BuffSnapshot* match_exert_buff(const BuffsSnapshot* buffs,
                                     std::int16_t skill_id,
                                     std::uint16_t skill_flags) {
    if (buffs == nullptr) {
        return nullptr;
    }
    const BuffSnapshot* id_best = nullptr;
    const BuffSnapshot* flags_best = nullptr;
    for (const auto& b : buffs->buffs) {
        if (!is_exerted_attack_display(b)) {
            continue;
        }
        const auto count = exert_charges(b);
        if (skill_id != 0 && b.skill_id == skill_id) {
            if (id_best == nullptr || count > exert_charges(*id_best)) {
                id_best = &b;
            }
        }
        if (skill_flags != 0 && b.skill_flags == skill_flags) {
            if (flags_best == nullptr || count > exert_charges(*flags_best)) {
                flags_best = &b;
            }
        }
    }
    if (id_best != nullptr) {
        return id_best;
    }
    return flags_best;
}

const BuffSnapshot* match_skill_buff(const BuffsSnapshot* buffs,
                                     std::int16_t skill_id) {
    if (buffs == nullptr || skill_id == 0 || skill_id == off::kSkillIdMove) {
        return nullptr;
    }
    const BuffSnapshot* best = nullptr;
    for (const auto& b : buffs->buffs) {
        if (b.skill_id != skill_id || b.name.empty() ||
            b.name == off::kBuffIdExertedAttackDisplay) {
            continue;
        }
        if (best == nullptr) {
            best = &b;
            continue;
        }
        const bool better_timed =
            b.timed() && (!best->timed() || b.timer > best->timer);
        const bool better_charges = b.charges > best->charges;
        if (better_timed || better_charges) {
            best = &b;
        }
    }
    return best;
}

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
    auto index_from_base = [&](std::uintptr_t base) -> std::uint32_t {
        if (*row < base) {
            return 0;
        }
        const auto delta = *row - base;
        if (delta % off::kActiveSkillTypeRowStride != 0) {
            return 0;
        }
        const auto idx = delta / off::kActiveSkillTypeRowStride;
        if (idx >= 512) {
            return 0;
        }
        return static_cast<std::uint32_t>(idx + 1);
    };
    if (const auto id = index_from_base(*slot)) {
        return id;
    }
    const auto base = game.read<std::uintptr_t>(*slot);
    if (!base || *base == 0) {
        return 0;
    }
    return index_from_base(*base);
}

bool has_type_id(const std::vector<std::uint32_t>& types, std::uint32_t want) {
    for (const auto id : types) {
        if (id == want) {
            return true;
        }
    }
    return false;
}

std::vector<std::uint32_t> read_skill_type_list(const Game& game,
                                               std::uintptr_t skill) {
    std::vector<std::uint32_t> out;
    const auto handle =
        game.read<std::uintptr_t>(skill + off::kSkillActiveRow);
    if (!handle || *handle == 0) {
        return out;
    }
    const auto row = game.read<std::uintptr_t>(*handle);
    if (!row || *row == 0) {
        return out;
    }
    const auto list =
        game.read<std::uintptr_t>(*row + off::kActiveSkillsTypeList);
    if (!list || *list == 0) {
        return out;
    }
    const auto count =
        game.read<std::uint64_t>(*list + off::kActiveSkillTypesCount);
    const auto begin =
        game.read<std::uintptr_t>(*list + off::kActiveSkillTypesBegin);
    if (!count || !begin || *count == 0 || *count > 32) {
        return out;
    }
    out.reserve(static_cast<std::size_t>(*count));
    for (std::uint64_t i = 0; i < *count; ++i) {
        const auto id = type_id_from_entry(
            game, *begin + i * off::kActiveSkillTypeStride);
        if (id != 0) {
            out.push_back(id);
        }
    }
    return out;
}

void classify_skill_types(SkillSnapshot& snap,
                          const std::vector<std::uint32_t>& types) {
    snap.warcry = has_type_id(types, off::kActiveSkillTypeWarcry);
    snap.aura =
        !snap.warcry &&
        (has_type_id(types, off::kActiveSkillTypeHasReservation) ||
         has_type_id(types, off::kActiveSkillTypeAura) ||
         has_type_id(types, off::kActiveSkillTypeHerald));
}

struct SkillRowInfo {
    std::string id_name;
    std::string name;
    bool warcry = false;
    bool aura = false;
};

std::vector<std::uint32_t> read_types_from_row(const Game& game,
                                              std::uintptr_t row) {
    std::vector<std::uint32_t> out;
    const auto list =
        game.read<std::uintptr_t>(row + off::kActiveSkillsTypeList);
    if (!list || *list == 0) {
        return out;
    }
    const auto count =
        game.read<std::uint64_t>(*list + off::kActiveSkillTypesCount);
    const auto begin =
        game.read<std::uintptr_t>(*list + off::kActiveSkillTypesBegin);
    if (!count || !begin || *count == 0 || *count > 32) {
        return out;
    }
    out.reserve(static_cast<std::size_t>(*count));
    for (std::uint64_t i = 0; i < *count; ++i) {
        const auto id = type_id_from_entry(
            game, *begin + i * off::kActiveSkillTypeStride);
        if (id != 0) {
            out.push_back(id);
        }
    }
    return out;
}

SkillRowInfo skill_row_info(const Game& game, std::uintptr_t row) {
    static std::unordered_map<std::uintptr_t, SkillRowInfo> cache;
    if (const auto it = cache.find(row); it != cache.end()) {
        return it->second;
    }
    SkillRowInfo info;
    const auto id_ptr = game.read<std::uintptr_t>(row + off::kActiveSkillsIdPtr);
    if (id_ptr && *id_ptr != 0) {
        info.id_name = read_dat_string(game, *id_ptr);
    }
    const auto disp_ptr =
        game.read<std::uintptr_t>(row + off::kActiveSkillsDisplayedNamePtr);
    if (disp_ptr && *disp_ptr != 0) {
        info.name = read_dat_string(game, *disp_ptr);
    }
    SkillSnapshot typed{};
    classify_skill_types(typed, read_types_from_row(game, row));
    info.warcry = typed.warcry;
    info.aura = typed.aura;
    cache.emplace(row, info);
    return info;
}

std::string format_type_ids(const std::vector<std::uint32_t>& types) {
    if (types.empty()) {
        return "-";
    }
    std::string out;
    for (const auto id : types) {
        if (!out.empty()) {
            out += ',';
        }
        out += std::to_string(id);
    }
    return out;
}

std::optional<SkillSnapshot> read_skill(const Game& game,
                                        std::uintptr_t addr,
                                        std::uintptr_t control) {
    if (addr == 0 || (addr & 7) != 0) {
        return std::nullopt;
    }
    const auto id = game.read<std::int16_t>(addr + off::kSkillId);
    const auto flags = game.read<std::uint16_t>(addr + off::kSkillFlags);
    const auto row_handle =
        game.read<std::uintptr_t>(addr + off::kSkillActiveRow);
    const auto usable = game.read<std::uint8_t>(addr + off::kSkillUsable);
    const auto in_use = game.read<std::uint8_t>(addr + off::kSkillInUse);
    if (!id || !flags || !row_handle || !usable || !in_use) {
        return std::nullopt;
    }

    SkillSnapshot snap{};
    snap.address = addr;
    snap.control = control;
    snap.id = *id;
    snap.flags = *flags;
    snap.usable = *usable != 0;
    snap.in_use = *in_use != 0;
    snap.action_index = off::kBoundSkillActionBase;

    if (*row_handle != 0) {
        const auto row = game.read<std::uintptr_t>(*row_handle);
        if (row && *row != 0) {
            const auto info = skill_row_info(game, *row);
            snap.id_name = info.id_name;
            snap.name = info.name;
            snap.warcry = info.warcry;
            snap.aura = info.aura;
        }
    }
    if (snap.name.empty()) {
        snap.name = snap.id_name;
    }
    if (snap.id == off::kSkillIdMove && snap.name.empty()) {
        snap.name = "Move";
    }
    return snap;
}

void read_actor_action(const Game& game, std::uintptr_t actor,
                       SkillsSnapshot& snap) {
    const auto flags = game.read<std::uint16_t>(actor + off::kActorActionFlags);
    const auto action = game.read<std::uintptr_t>(actor + off::kActorCurrentAction);
    if (!flags) {
        return;
    }
    if (action && *action != 0 && (*action & 7) == 0) {
        snap.current_action = *action;
        const auto skill_id =
            game.read<std::int16_t>(*action + off::kActionSkillId);
        if (skill_id) {
            snap.current_skill_id = *skill_id;
        }
        const auto skill = game.read<std::uintptr_t>(*action + off::kActionSkill);
        if (skill && *skill != 0 && (*skill & 7) == 0) {
            snap.current_skill = *skill;
        }
    }
    if ((*flags & off::kActorActionFlagUsingAbility) == 0) {
        return;
    }
    if (snap.current_skill_id == off::kSkillIdMove) {
        return;
    }
    snap.using_skill = true;
}

void log_actor_once(const Game& game, std::uintptr_t actor) {
    static bool once = false;
    if (once) {
        return;
    }
    once = true;
    if (actor == 0) {
        dbg("actor_vt missing");
        return;
    }
    const auto vt = game.read<std::uintptr_t>(actor);
    dbg("actor_vt actor=%p vt=%p image=%d", reinterpret_cast<void*>(actor),
        reinterpret_cast<void*>(vt.value_or(0)),
        vt && game.pointer_in_image(*vt) ? 1 : 0);
}

void log_skills_once(const Game& game, const SkillsSnapshot& snap) {
    static bool once = false;
    if (once) {
        return;
    }
    once = true;
    dbg("skills source=%s n=%zu actor=%p bound=%p",
        snap.source != nullptr ? snap.source : "none", snap.skills.size(),
        reinterpret_cast<void*>(snap.actor),
        reinterpret_cast<void*>(snap.bound_table));
    for (const auto& s : snap.skills) {
        const auto types = format_type_ids(read_skill_type_list(game, s.address));
        const char* name = !s.id_name.empty()
                               ? s.id_name.c_str()
                               : (!s.name.empty() ? s.name.c_str() : "?");
        dbg("skill_types slot=%d id=%d %s aura=%d warcry=%d types=%s",
            s.bound_slot, static_cast<int>(s.id), name, s.aura ? 1 : 0,
            s.warcry ? 1 : 0, types.c_str());
    }
}

bool has_skill_manager(const Game& game, std::uintptr_t actor) {
    const auto vt = game.read<std::uintptr_t>(actor);
    if (!vt || *vt == 0 || !game.pointer_in_image(*vt)) {
        return false;
    }
    const auto fn =
        game.read<std::uintptr_t>(*vt + off::kActorGetSkillManager);
    if (!fn || *fn == 0 || !game.pointer_in_image(*fn)) {
        return false;
    }
    // lea rax, [rcx+disp32]; ret  — Actor_GetSkillManager.
    std::uint8_t op[8]{};
    if (!game.read(*fn, op, sizeof(op))) {
        return false;
    }
    if (op[0] != 0x48 || op[1] != 0x8D || op[2] != 0x81 || op[7] != 0xC3) {
        return false;
    }
    const std::uint32_t disp =
        static_cast<std::uint32_t>(op[3]) |
        (static_cast<std::uint32_t>(op[4]) << 8) |
        (static_cast<std::uint32_t>(op[5]) << 16) |
        (static_cast<std::uint32_t>(op[6]) << 24);
    return disp == off::kActorSkillManager;
}

void read_detonate_mines(const Game& game, std::uintptr_t actor,
                         SkillsSnapshot& snap) {
    snap.detonate = {};
    if (actor == 0) {
        return;
    }
    const auto flag = game.read<std::uint8_t>(actor + off::kActorDetonateMines);
    const bool armed = flag && (*flag & off::kActorDetonateMinesBit) != 0;
    snap.detonate.armed = armed;
    if (!has_skill_manager(game, actor)) {
        return;
    }
    const auto manager = actor + off::kActorSkillManager;
    const auto begin = game.read<std::uintptr_t>(
        manager + off::kSkillManagerSkillsBegin);
    const auto end =
        game.read<std::uintptr_t>(manager + off::kSkillManagerSkillsEnd);
    if (!begin || !end || *end < *begin) {
        return;
    }
    const auto bytes = *end - *begin;
    if (bytes % off::kSkillManagerSkillStride != 0) {
        return;
    }
    auto count = bytes / off::kSkillManagerSkillStride;
    constexpr std::uint64_t kMaxGrantedSkills = 256;
    if (count > kMaxGrantedSkills) {
        return;
    }
    std::uintptr_t skill = 0;
    std::uintptr_t control = 0;
    for (std::uint64_t i = 0; i < count; ++i) {
        const auto entry = *begin + i * off::kSkillManagerSkillStride;
        const auto skill_ptr = game.read<std::uintptr_t>(entry);
        const auto control_ptr = game.read<std::uintptr_t>(entry + 8);
        if (!skill_ptr || *skill_ptr == 0 || (*skill_ptr & 7) != 0) {
            continue;
        }
        const auto id = game.read<std::int16_t>(*skill_ptr + off::kSkillId);
        if (!id || *id != off::kSkillIdDetonateMines) {
            continue;
        }
        skill = *skill_ptr;
        control = control_ptr ? *control_ptr : 0;
        break;
    }
    if (skill == 0 || control == 0) {
        return;
    }
    auto& d = snap.detonate;
    d.granted = true;
    d.skill = skill;
    d.control = control;
    const auto usable = game.read<std::uint8_t>(skill + off::kSkillUsable);
    const auto suppressed = game.read<std::uint8_t>(skill + off::kSkillInUse);
    const bool can_use = usable && suppressed && *usable != 0 && *suppressed == 0;
    const auto row_handle =
        game.read<std::uintptr_t>(skill + off::kSkillActiveRow);
    if (row_handle && *row_handle != 0) {
        const auto row = game.read<std::uintptr_t>(*row_handle);
        if (row && *row != 0) {
            const auto info = skill_row_info(game, *row);
            d.name = info.name.empty() ? info.id_name : info.name;
        }
    }
    // Same show rule as the actor sync that toggles the button: the deploy
    // bit is set and the skill is granted and not suppressed.
    d.button = armed && can_use;
}

}  // namespace

std::optional<SkillsSnapshot> read_skills(const Game& game,
                                          const GameObjectHandle& player_handle,
                                          std::uintptr_t ingame_state,
                                          const BuffsSnapshot* buffs) {
    SkillsSnapshot snap{};
    BoundSlot bound[off::kBoundSkillSlots]{};
    read_bound_slots(game, ingame_state, bound, snap.bound_table);

    const auto actor = get_component(game, player_handle, Component::Actor);
    if (actor && *actor != 0) {
        snap.actor = *actor;
        log_actor_once(game, *actor);
        read_actor_action(game, *actor, snap);
        if (snap.using_skill) {
            if (const auto animated =
                    get_component(game, player_handle, Component::Animated)) {
                const auto duration = game.read<float>(
                    *animated + off::kAnimatedClipDuration);
                const auto elapsed = game.read<float>(
                    *animated + off::kAnimatedClipElapsed);
                if (duration && elapsed && *duration > 0.02f &&
                    *duration <= 20.0f && *elapsed >= 0.0f &&
                    *elapsed <= *duration + 0.05f) {
                    snap.anim_duration = *duration;
                    snap.anim_elapsed = *elapsed;
                }
            }
        }
    } else {
        log_actor_once(game, 0);
    }

    snap.skills.reserve(off::kBoundSkillSlots);
    for (std::uint32_t i = 0; i < off::kBoundSkillSlots; ++i) {
        if (bound[i].skill == 0) {
            continue;
        }
        auto skill = read_skill(game, bound[i].skill, bound[i].control);
        if (!skill) {
            continue;
        }
        skill->bound_slot = static_cast<int>(i);
        skill->action_index = off::kBoundSkillActionBase + i;
        if (snap.actor != 0) {
            const auto key = game.read<std::uint32_t>(bound[i].skill +
                                                      off::kSkillCooldownKey);
            if (key) {
                const auto cd =
                    read_cooldown(game, snap.actor, *key, skill->flags);
                skill->on_cooldown = cd.on_cooldown;
                skill->cooldown_remaining = cd.remaining;
                skill->cooldown_duration = cd.duration;
            }
        }
        snap.source = "bound";
        snap.skills.push_back(std::move(*skill));
    }

    for (auto& s : snap.skills) {
        const auto* named = match_skill_buff(buffs, s.id);
        const auto* exert = match_exert_buff(buffs, s.id, s.flags);
        const bool exert_for_skill =
            exert != nullptr &&
            (s.warcry || (s.id != 0 && exert->skill_id == s.id));
        if (exert_for_skill) {
            s.warcry = true;
            s.aura = false;
            s.effect_exerts = true;
            s.effect_active = true;
            s.effect_buff = exert->address;
            s.effect_charges = exert_charges(*exert);
            s.effect_remaining = exert->timer;
            s.effect_duration = exert->max_time;
            if (named != nullptr && named->timed() && !exert->timed()) {
                s.effect_remaining = named->timer;
                s.effect_duration = named->max_time;
            }
        } else if (named != nullptr) {
            s.effect_active = true;
            s.effect_buff = named->address;
            s.effect_charges = named->charges;
            s.effect_remaining = named->timer;
            s.effect_duration = named->max_time;
        }
        s.aura_active = s.aura && s.effect_active;
    }

    if (snap.actor != 0) {
        read_detonate_mines(game, snap.actor, snap);
    }

    if (snap.skills.empty() && snap.actor == 0 && snap.bound_table == 0) {
        return std::nullopt;
    }
    log_skills_once(game, snap);
    return snap;
}

bool skill_buff_names_related(std::string_view skill_id,
                              std::string_view buff_name) {
    auto alnum = [](std::string_view s) {
        std::string out;
        out.reserve(s.size());
        for (unsigned char ch : s) {
            if (std::isalnum(ch) != 0) {
                out.push_back(static_cast<char>(std::tolower(ch)));
            }
        }
        return out;
    };
    const auto want = alnum(skill_id);
    const auto have = alnum(buff_name);
    if (want.size() < 4 || have.size() < 4) {
        return false;
    }
    if (have == want) {
        return true;
    }
    if (have.find(want) != std::string::npos) {
        return true;
    }
    // Buff token inside the skill id ("rage" in "bloodrage") is too loose.
    if (have.size() >= 6 && want.find(have) != std::string::npos) {
        return true;
    }
    return false;
}

}  // namespace poe
