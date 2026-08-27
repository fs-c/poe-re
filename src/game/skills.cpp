#include "game/skills.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cctype>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>

namespace poe {
namespace {

constexpr std::size_t kMaxSkills = 96;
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

std::string alnum_lower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        if (std::isalnum(ch) != 0) {
            out.push_back(static_cast<char>(std::tolower(ch)));
        }
    }
    return out;
}

bool looks_like_aura_id(std::string_view id) {
    // legacy: aura/warcry classification from ActiveSkills id/name substrings.
    const auto n = alnum_lower(id);
    if (n.empty()) {
        return false;
    }
    static constexpr std::string_view kHints[] = {
        "aura",         "herald",        "banner",         "purityof",
        "discipline",   "determination", "grace",          "haste",
        "hatred",       "wrath",         "anger",          "vitality",
        "clarity",      "precision",     "pride",          "zealotry",
        "malevolence",  "arcticarmour",  "tempestshield",  "fleshandstone",
        "petrifiedblood", "skitterbots", "defiancebanner", "dreadbanner",
        "warbanner",    "spellslinger",  "automation",     "calltoarms",
        "bloodandsand", "fleshstone",
    };
    for (const auto hint : kHints) {
        if (n.find(hint) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool looks_like_warcry_id(std::string_view id) {
    const auto n = alnum_lower(id);
    if (n.empty()) {
        return false;
    }
    if (n.find("warcry") != std::string::npos) {
        return true;
    }
    static constexpr std::string_view kCries[] = {
        "enduringcry",    "rallyingcry",   "intimidatingcry",
        "infernalcry",    "seismiccry",    "ancestralcry",
        "generalscry",    "battlemagecry", "vengefulcry",
    };
    for (const auto cry : kCries) {
        if (n.find(cry) != std::string::npos) {
            return true;
        }
    }
    return n.size() >= 6 && n.rfind("cry") == n.size() - 3;
}

bool names_related(std::string_view skill_id, std::string_view buff_name) {
    // legacy: skill-to-buff match by alnum containment instead of definition pointer.
    const auto want = alnum_lower(skill_id);
    const auto have = alnum_lower(buff_name);
    if (want.size() < 4 || have.size() < 4) {
        return false;
    }
    if (have == want) {
        return true;
    }
    if (have.find(want) != std::string::npos) {
        return true;
    }
    if (want.find(have) != std::string::npos) {
        return true;
    }
    return false;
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
            if (b && finite_cd(*b)) {
                // legacy: two floats on the use record; guess remaining vs duration.
                if (remain > 0.0f && *b >= remain) {
                    dur = *b;
                } else if (remain == 0.0f) {
                    remain = *b;
                    static unsigned n = 0;
                    dbg_legacy("cooldown remain_from_b", n);
                } else {
                    dur = *b;
                    static unsigned n = 0;
                    dbg_legacy("cooldown dur_lt_remain", n);
                }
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

const BuffSnapshot* match_skill_buff(const BuffsSnapshot* buffs,
                                     std::string_view id_name,
                                     std::string_view display_name) {
    if (buffs == nullptr) {
        return nullptr;
    }
    const BuffSnapshot* best = nullptr;
    for (const auto& b : buffs->buffs) {
        if (b.name.empty()) {
            continue;
        }
        const bool id_hit = names_related(id_name, b.name);
        const bool name_hit = names_related(display_name, b.name);
        if (!id_hit && !name_hit) {
            continue;
        }
        if (best == nullptr) {
            best = &b;
            static unsigned n = 0;
            if (n < 8) {
                dbg("legacy skill_buff %.*s <-> %.*s",
                    static_cast<int>(id_name.size()), id_name.data(),
                    static_cast<int>(b.name.size()), b.name.data());
            }
            dbg_legacy("skill_buff name_match", n);
            continue;
        }
        const bool better_timed =
            b.timed() && (!best->timed() || b.timer > best->timer);
        const bool better_charges = b.charges > best->charges;
        if (id_hit && !names_related(id_name, best->name)) {
            best = &b;
        } else if (better_timed || better_charges) {
            best = &b;
        }
    }
    return best;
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
            const auto id_ptr =
                game.read<std::uintptr_t>(*row + off::kActiveSkillsIdPtr);
            if (id_ptr && *id_ptr != 0) {
                snap.id_name = read_dat_string(game, *id_ptr);
            }
            const auto disp_ptr = game.read<std::uintptr_t>(
                *row + off::kActiveSkillsDisplayedNamePtr);
            if (disp_ptr && *disp_ptr != 0) {
                snap.name = read_dat_string(game, *disp_ptr);
            }
        }
    }
    if (snap.name.empty()) {
        snap.name = snap.id_name;
    }
    if (snap.id == off::kSkillIdMove && snap.name.empty()) {
        snap.name = "Move";
    }
    snap.aura = looks_like_aura_id(snap.id_name) || looks_like_aura_id(snap.name);
    snap.warcry =
        looks_like_warcry_id(snap.id_name) || looks_like_warcry_id(snap.name);
    if (snap.warcry) {
        snap.aura = false;
        static unsigned n = 0;
        if (n < 8) {
            dbg("legacy warcry_id %s", snap.id_name.c_str());
        }
        dbg_legacy("warcry_id", n);
    } else if (snap.aura) {
        static unsigned n = 0;
        if (n < 8) {
            dbg("legacy aura_id %s", snap.id_name.c_str());
        }
        dbg_legacy("aura_id", n);
    }
    return snap;
}

}  // namespace

std::optional<SkillsSnapshot> read_skills(const Game& game,
                                          const GameObjectHandle& player_handle,
                                          std::uintptr_t ingame_state,
                                          const BuffsSnapshot* buffs) {
    SkillsSnapshot snap{};
    BoundSlot bound[off::kBoundSkillSlots]{};
    read_bound_slots(game, ingame_state, bound, snap.bound_table);

    const auto actor = get_component(game, player_handle,
                                     game.rva_to_va(off::kActorTypeNameRva));
    if (actor && *actor != 0) {
        snap.actor = *actor;
        const auto begin =
            game.read<std::uintptr_t>(*actor + off::kActorSkillsBegin);
        const auto end =
            game.read<std::uintptr_t>(*actor + off::kActorSkillsEnd);
        if (begin && end && *end >= *begin &&
            (*end - *begin) % off::kActorSkillStride == 0) {
            auto count = (*end - *begin) / off::kActorSkillStride;
            if (count > kMaxSkills) {
                return std::nullopt;
            }
            snap.skills.reserve(static_cast<std::size_t>(count));
            snap.source = "actor";
            for (std::uint64_t i = 0; i < count; ++i) {
                const auto entry = *begin + i * off::kActorSkillStride;
                const auto ptr = game.read<std::uintptr_t>(entry);
                const auto ctrl = game.read<std::uintptr_t>(entry + 8);
                if (!ptr || *ptr == 0) {
                    continue;
                }
                auto skill = read_skill(game, *ptr, ctrl ? *ctrl : 0);
                if (!skill) {
                    continue;
                }
                const auto key =
                    game.read<std::uint32_t>(*ptr + off::kSkillCooldownKey);
                if (key) {
                    const auto cd =
                        read_cooldown(game, *actor, *key, skill->flags);
                    skill->on_cooldown = cd.on_cooldown;
                    skill->cooldown_remaining = cd.remaining;
                    skill->cooldown_duration = cd.duration;
                }
                snap.skills.push_back(std::move(*skill));
            }
        }
    }

    for (std::uint32_t i = 0; i < off::kBoundSkillSlots; ++i) {
        if (bound[i].skill == 0) {
            continue;
        }
        SkillSnapshot* found = nullptr;
        for (auto& s : snap.skills) {
            if (s.address == bound[i].skill) {
                found = &s;
                break;
            }
        }
        if (found != nullptr) {
            found->bound_slot = static_cast<int>(i);
            found->action_index = off::kBoundSkillActionBase + i;
            if (found->control == 0) {
                found->control = bound[i].control;
            }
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
        if (snap.source == nullptr) {
            // legacy: skill exists on the bar but was missing from the Actor vector.
            snap.source = "bound";
            static unsigned n = 0;
            if (n < 8) {
                dbg("legacy bound_only %s", skill->id_name.c_str());
            }
            dbg_legacy("bound_only", n);
        }
        snap.skills.push_back(std::move(*skill));
    }

    for (auto& s : snap.skills) {
        if (const auto* b = match_skill_buff(buffs, s.id_name, s.name)) {
            s.effect_active = true;
            s.effect_buff = b->address;
            s.effect_charges = b->charges;
            s.effect_remaining = b->timer;
            s.effect_duration = b->max_time;
        }
        s.aura_active = s.aura && (s.effect_active || s.in_use);
    }

    if (snap.skills.empty() && snap.actor == 0 && snap.bound_table == 0) {
        return std::nullopt;
    }
    return snap;
}

}  // namespace poe
