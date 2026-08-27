#include "game/flask.hpp"
#include "game/buffs.hpp"
#include "game/inventory.hpp"
#include "game/log.hpp"
#include "game/offsets.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string>
#include <string_view>

namespace poe {
namespace {

std::optional<GameObjectHandle> handle_from_item(const Game& game,
                                                 std::uintptr_t item) {
    if (auto h = read_handle(game, item)) {
        return h;
    }
    // legacy: some inventory nodes store a pointer-to-handle instead of the handle.
    const auto inner = game.read<std::uintptr_t>(item);
    if (inner && *inner != 0) {
        auto h = read_handle(game, *inner);
        if (h) {
            static unsigned n = 0;
            dbg_legacy("handle_from_item inner", n);
        }
        return h;
    }
    return std::nullopt;
}

std::optional<std::uintptr_t> flask_inventory_from_component(
    const Game& game,
    const GameObjectHandle& player_handle,
    std::uintptr_t& inventories_out) {
    const auto inventories = get_inventories_component(game, player_handle);
    if (!inventories) {
        return std::nullopt;
    }
    inventories_out = *inventories;
    const auto snap = read_inventories(game, *inventories);
    if (!snap) {
        return std::nullopt;
    }
    const auto slot = find_inventory_slot(*snap, off::kInventoryTypeFlask);
    if (!slot) {
        return std::nullopt;
    }
    return slot->inventory;
}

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

std::string read_item_base_name(const Game& game,
                                const GameObjectHandle& handle) {
    // FlaskBar caches the display name on Mods once it has drawn the slot.
    if (const auto mods = get_component(
            game, handle, game.rva_to_va(off::kModsTypeNameRva))) {
        if (*mods != 0) {
            const auto ready =
                game.read<std::uint8_t>(*mods + off::kModsNameReady);
            if (ready && *ready != 0) {
                if (auto wide = read_std_wstring(
                        game, *mods, off::kModsDisplayName,
                        off::kModsDisplayNameSize, off::kModsDisplayNameCap);
                    wide && !wide->empty()) {
                    return utf8_from_wide(*wide);
                }
            }
        }
    }

    const auto base =
        get_component(game, handle, game.rva_to_va(off::kBaseTypeNameRva));
    if (!base || *base == 0) {
        return {};
    }
    const auto inner = game.read<std::uintptr_t>(*base + off::kBaseInner);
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

void fill_slot_from_item(const Game& game,
                         FlaskSlotSnapshot& slot,
                         std::uintptr_t item) {
    slot.occupied = true;
    slot.item = item;

    const auto handle = handle_from_item(game, item);
    if (!handle) {
        return;
    }
    slot.name = read_item_base_name(game, *handle);

    const auto flask_va = game.rva_to_va(off::kFlaskTypeNameRva);
    const auto charges_va = game.rva_to_va(off::kChargesTypeNameRva);
    const auto tincture_va = game.rva_to_va(off::kTinctureTypeNameRva);

    if (const auto flask = get_component(game, *handle, flask_va)) {
        slot.flask = *flask;
        if (const auto type =
                game.read<std::uintptr_t>(*flask + off::kFlaskTypePtr);
            type && *type != 0) {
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
    if (const auto tincture = get_component(game, *handle, tincture_va);
        tincture && *tincture != 0) {
        slot.tincture = true;
    }
    const auto charges = get_component(game, *handle, charges_va);
    if (!charges || *charges == 0) {
        return;
    }
    slot.charges = *charges;

    if (const auto current =
            game.read<std::int32_t>(*charges + off::kChargesCurrent)) {
        slot.current = *current;
    }
    if (const auto stats =
            game.read<std::uintptr_t>(*charges + off::kChargesStats)) {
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

std::optional<FlaskBarSnapshot> read_flask_bar(
    const Game& game,
    const GameObjectHandle& player_handle,
    std::uintptr_t session) {
    FlaskBarSnapshot snap{};
    for (int i = 0; i < static_cast<int>(off::kFlaskBarSlots); ++i) {
        snap.slots[static_cast<std::size_t>(i)].index = i;
    }

    auto inventory = flask_inventory_from_session(game, session);
    if (inventory) {
        snap.source = "session";
    } else {
        // legacy: Inventories component when the session FlaskBar cache is empty.
        inventory = flask_inventory_from_component(game, player_handle,
                                                   snap.inventories);
        if (inventory) {
            snap.source = "inventories";
            static unsigned n = 0;
            dbg_legacy("flask inventories", n);
        }
    }
    if (!inventory) {
        return std::nullopt;
    }

    snap.inventory = *inventory;
    if (const auto header =
            game.read<std::uintptr_t>(*inventory + off::kInventoryItemTree)) {
        snap.item_tree = *header;
    }

    auto items = read_inventory_items(game, *inventory);
    if (items.empty() && snap.source &&
        std::string_view(snap.source) == "session") {
        // legacy: session cache present but tree empty — retry Inventories.
        if (auto component_inv = flask_inventory_from_component(
                game, player_handle, snap.inventories)) {
            items = read_inventory_items(game, *component_inv);
            if (!items.empty()) {
                snap.source = "inventories";
                snap.inventory = *component_inv;
                static unsigned n = 0;
                dbg_legacy("flask session_empty retry", n);
            }
        }
    }
    for (const auto& item : items) {
        const int index = item.slot_index;
        if (index < 0 || index >= static_cast<int>(off::kFlaskBarSlots)) {
            continue;
        }
        fill_slot_from_item(game, snap.slots[static_cast<std::size_t>(index)],
                            item.entity);
        snap.slots[static_cast<std::size_t>(index)].index = index;
    }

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
        int best = -1;
        int best_score = 0;
        bool tie = false;
        for (std::size_t i = 0; i < flasks.slots.size(); ++i) {
            const auto& slot = flasks.slots[i];
            if (!slot.occupied) {
                continue;
            }
            int score = 0;
            if (slot.entity_id != 0 && buff.source_id == slot.entity_id) {
                score += 2;
            }
            if (slot.buff_def != 0 && buff.definition == slot.buff_def) {
                score += 4;
            }
            if (score > best_score) {
                best_score = score;
                best = static_cast<int>(i);
                tie = false;
            } else if (score > 0 && score == best_score) {
                tie = true;
            }
        }
        if (best < 0 || best_score == 0 || tie) {
            continue;
        }

        const auto i = static_cast<std::size_t>(best);
        auto& slot = flasks.slots[i];
        const bool def_match =
            slot.buff_def != 0 && buff.definition == slot.buff_def;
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
