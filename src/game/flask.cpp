#include "game/flask.hpp"
#include "game/buffs.hpp"
#include "game/std_map.hpp"
#include "game/offsets.hpp"

#include <string>

namespace poe {
namespace {

std::optional<std::uintptr_t> flask_inventory_from_session(
    const Game& game,
    std::uintptr_t session) {
    if (session == 0) {
        return std::nullopt;
    }
    const auto cache = session + off::kSessionInventoryCache;
    const auto begin =
        game.read<std::uintptr_t>(cache + off::kSessionInvMapBegin);
    const auto end = game.read<std::uintptr_t>(cache + off::kSessionInvMapEnd);
    if (!begin || !end || *end < *begin) {
        return std::nullopt;
    }
    const auto bytes = *end - *begin;
    if (bytes % off::kSessionInvMapStride != 0) {
        return std::nullopt;
    }
    const auto count = bytes / off::kSessionInvMapStride;
    if (count == 0 || count > 256) {
        return std::nullopt;
    }

    for (std::uint64_t i = 0; i < count; ++i) {
        const auto entry = *begin + i * off::kSessionInvMapStride;
        const auto inv =
            game.read<std::uintptr_t>(entry + off::kSessionInvMapPtr);
        if (!inv || *inv == 0) {
            continue;
        }
        const auto type = game.read<std::int32_t>(*inv + off::kInventoryTypeId);
        if (type &&
            *type == static_cast<std::int32_t>(off::kInventoryTypeFlask)) {
            return *inv;
        }
    }
    return std::nullopt;
}

std::string read_wchar_string(const Game& game, std::uintptr_t ptr) {
    if (ptr == 0) {
        return {};
    }
    const auto wide = game.read_utf16(ptr, 64);
    if (!wide || wide->empty()) {
        return {};
    }
    for (wchar_t ch : *wide) {
        if (ch < 32 && ch != 9 && ch != 10 && ch != 13) {
            return {};
        }
    }
    return utf8_from_wide(*wide);
}

std::string read_ptr_name(const Game& game,
                          std::uintptr_t obj,
                          std::uint32_t off) {
    const auto p = game.read<std::uintptr_t>(obj + off);
    if (!p || *p == 0) {
        return {};
    }
    return read_wchar_string(game, *p);
}

std::string read_item_type_name(const Game& game, std::uintptr_t base) {
    if (base == 0) {
        return {};
    }
    const auto inner = game.read<std::uintptr_t>(base + off::kBaseInner);
    if (!inner || *inner == 0) {
        return {};
    }

    // BaseInfo+0x48 is the localized wchar_t* (this patch). Packed row+0x20 is
    // the same string.
    if (auto name = read_ptr_name(game, *inner, off::kBaseInfoNamePtr);
        !name.empty()) {
        return name;
    }

    const auto row = game.read<std::uintptr_t>(*inner + off::kBaseInnerRow);
    if (row && *row != 0) {
        if (auto name = read_ptr_name(game, *row, off::kBaseItemTypeNamePtr);
            !name.empty()) {
            return name;
        }
    }
    return {};
}

std::string read_item_display_name(const Game& game,
                                   std::uintptr_t mods,
                                   const std::string& type_name) {
    // FlaskBar caches the magic/rare label on Mods once it has drawn the slot.
    if (mods == 0) {
        return type_name;
    }
    const auto ready = game.read<std::uint8_t>(mods + off::kModsNameReady);
    if (!ready || *ready == 0) {
        return type_name;
    }
    const auto wide =
        read_std_wstring(game, mods, off::kModsDisplayName,
                         off::kModsDisplayNameSize, off::kModsDisplayNameCap);
    if (!wide || wide->empty()) {
        return type_name;
    }
    return utf8_from_wide(*wide);
}

void fill_slot_from_item(const Game& game,
                         FlaskSlotSnapshot& slot,
                         std::uintptr_t item) {
    slot.occupied = true;
    slot.item = item;

    const auto handle = read_handle(game, item);
    if (!handle) {
        return;
    }
    const auto comps = read_components(game, *handle);
    slot.base_name = read_item_type_name(game, comps.get(Component::Base));
    slot.name = read_item_display_name(game, comps.get(Component::Mods),
                                       slot.base_name);

    if (const auto flask = comps.get(Component::Flask); flask != 0) {
        if (const auto type =
                game.read<std::uintptr_t>(flask + off::kFlaskTypePtr);
            type && *type != 0) {
            slot.flask_type = *type;
            if (const auto def =
                    game.read<std::uintptr_t>(*type + off::kFlaskTypeBuffDef)) {
                slot.buff_def = *def;
            }
        }
    }
    if (const auto id =
            game.read<std::int32_t>(handle->game_object + off::kGameObjectId)) {
        slot.entity_id = *id;
    }
    slot.tincture = comps.get(Component::Tincture) != 0;
    const auto charges = comps.get(Component::Charges);
    if (charges == 0) {
        return;
    }

    if (const auto current =
            game.read<std::int32_t>(charges + off::kChargesCurrent)) {
        slot.current = *current;
    }
    if (const auto stats =
            game.read<std::uintptr_t>(charges + off::kChargesStats)) {
        if (*stats != 0) {
            if (const auto max =
                    game.read<std::int32_t>(*stats + off::kChargesStatsMax)) {
                slot.max = *max;
            }
            if (const auto per_use = game.read<std::int32_t>(
                    *stats + off::kChargesStatsPerUse)) {
                slot.per_use = *per_use;
            }
        }
    }
    if (slot.per_use > 0) {
        slot.uses = slot.current / slot.per_use;
    }
}

}  // namespace

std::optional<FlaskBarSnapshot> read_flask_bar(const Game& game,
                                               std::uintptr_t session) {
    FlaskBarSnapshot snap{};
    for (int i = 0; i < static_cast<int>(off::kFlaskBarSlots); ++i) {
        snap.slots[static_cast<std::size_t>(i)].index = i;
    }

    const auto inventory = flask_inventory_from_session(game, session);
    if (!inventory) {
        return std::nullopt;
    }
    const auto tree =
        game.read<std::uintptr_t>(*inventory + off::kInventoryItemTree);
    if (!tree) {
        return snap;
    }

    // FlaskBar_UpdateSlotFromItem: holder = node value, item = *holder,
    // slot = *(int*)(holder+8).
    walk_std_map(game, *tree, 16, [&](const StdMapNode& node) {
        if (node.value == 0) {
            return;
        }
        const auto item =
            game.read<std::uintptr_t>(node.value + off::kInvHolderItem);
        const auto slot =
            game.read<std::int32_t>(node.value + off::kInvHolderSlot);
        if (!item || *item == 0 || !slot || *slot < 0 ||
            *slot >= static_cast<int>(off::kFlaskBarSlots)) {
            return;
        }
        fill_slot_from_item(game, snap.slots[static_cast<std::size_t>(*slot)],
                            *item);
    });
    return snap;
}

void apply_flask_effects(FlaskBarSnapshot& flasks, const BuffsSnapshot& buffs) {
    std::array<bool, 5> from_def{};
    for (auto& slot : flasks.slots) {
        slot.effect_active = false;
        slot.effect_remaining = 0.0f;
        slot.effect_buff = 0;
    }

    for (const auto& buff : buffs.buffs) {
        if (!buff.timed()) {
            continue;
        }
        for (std::size_t i = 0; i < flasks.slots.size(); ++i) {
            auto& slot = flasks.slots[i];
            if (!slot.occupied) {
                continue;
            }
            const bool def_match =
                slot.buff_def != 0 && buff.definition == slot.buff_def;
            const bool src_match =
                slot.entity_id != 0 && buff.source_id == slot.entity_id;
            if (!def_match && !src_match) {
                continue;
            }
            if (slot.effect_active && from_def[i] && !def_match) {
                continue;
            }
            if (!slot.effect_active || (def_match && !from_def[i]) ||
                buff.timer > slot.effect_remaining) {
                slot.effect_active = true;
                slot.effect_remaining = buff.timer;
                slot.effect_buff = buff.address;
                from_def[i] = def_match;
            }
        }
    }

    for (std::size_t i = 0; i < flasks.slots.size(); ++i) {
        auto& slot = flasks.slots[i];
        if (slot.effect_active || !slot.occupied) {
            continue;
        }
        for (std::size_t j = 0; j < flasks.slots.size(); ++j) {
            if (i == j) {
                continue;
            }
            const auto& other = flasks.slots[j];
            if (!other.effect_active || flask_equiv(slot, other) == FlaskEquiv::None) {
                continue;
            }
            slot.effect_active = true;
            slot.effect_remaining = other.effect_remaining;
            slot.effect_buff = other.effect_buff;
            break;
        }
    }

    // Tincture duration may not pass timed() (drains on hit, not a flask
    // timer). Fall back to any buff sourced from the item so Keep Up can see
    // the active state and avoid toggling the tincture off.
    for (auto& slot : flasks.slots) {
        if (!slot.tincture || slot.effect_active || slot.entity_id == 0) {
            continue;
        }
        for (const auto& buff : buffs.buffs) {
            if (buff.source_id != slot.entity_id) {
                continue;
            }
            slot.effect_active = true;
            slot.effect_remaining = buff.timer;
            slot.effect_buff = buff.address;
            break;
        }
    }
}

}  // namespace poe
