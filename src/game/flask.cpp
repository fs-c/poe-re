#include "game/flask.hpp"

#include "game/handle.hpp"
#include "game/item.hpp"
#include "game/offsets.hpp"
#include "game/std_map.hpp"

#include <string>

namespace poe {
namespace {

static_assert(kFlaskSlots == static_cast<int>(off::kFlaskBarSlots));

std::uintptr_t flask_inventory_from_session(const Game& game,
                                            std::uintptr_t session) {
    const auto cache = session + off::kSessionInventoryCache;
    const auto begin =
        game.read<std::uintptr_t>(cache + off::kSessionInvMapBegin);
    const auto end = game.read<std::uintptr_t>(cache + off::kSessionInvMapEnd);
    if (session == 0 || !begin || !end || *end < *begin ||
        (*end - *begin) % off::kSessionInvMapStride != 0) {
        return 0;
    }
    const auto count = (*end - *begin) / off::kSessionInvMapStride;
    if (count > 256) {
        return 0;
    }
    for (std::uint64_t i = 0; i < count; ++i) {
        const auto inv = game.read<std::uintptr_t>(
            *begin + i * off::kSessionInvMapStride + off::kSessionInvMapPtr);
        if (!inv || *inv == 0) {
            continue;
        }
        const auto type = game.read<std::int32_t>(*inv + off::kInventoryTypeId);
        if (type &&
            *type == static_cast<std::int32_t>(off::kInventoryTypeFlask)) {
            return *inv;
        }
    }
    return 0;
}

// FlaskBar caches the magic/rare label on Mods once it has drawn the slot.
std::string read_display_name(const Game& game, std::uintptr_t mods) {
    const auto ready = mods != 0
                           ? game.read<std::uint8_t>(mods + off::kModsNameReady)
                           : std::nullopt;
    if (!ready || *ready == 0) {
        return {};
    }
    const auto wide =
        read_std_wstring(game, mods, off::kModsDisplayName,
                         off::kModsDisplayNameSize, off::kModsDisplayNameCap);
    return wide ? utf8_from_wide(*wide) : std::string{};
}

void fill_slot(const Game& game, FlaskSlotSnapshot& slot, std::uintptr_t item) {
    slot.occupied = true;
    const auto handle = read_handle(game, item);
    if (!handle) {
        return;
    }
    const auto comps = read_components(game, *handle);
    slot.base_name = read_item_type_name(game, comps.get(Component::Base));
    const auto mods = comps.get(Component::Mods);
    const auto rarity =
        mods != 0 ? game.read<std::int32_t>(mods + off::kModsRarity) : std::nullopt;
    // A normal flask's label is its base; others wait for the bar's label.
    slot.name = rarity && *rarity == kRarityNormal ? slot.base_name
                                                   : read_display_name(game, mods);
    slot.tincture = comps.get(Component::Tincture) != 0;
    slot.entity_id =
        game.read<std::int32_t>(handle->game_object + off::kGameObjectId)
            .value_or(0);
    if (const auto flask = comps.get(Component::Flask)) {
        if (const auto type = game.read<std::uintptr_t>(flask + off::kFlaskTypePtr);
            type && *type != 0) {
            slot.buff_def =
                game.read<std::uintptr_t>(*type + off::kFlaskTypeBuffDef)
                    .value_or(0);
        }
    }
    if (const auto charges = comps.get(Component::Charges)) {
        slot.charges =
            game.read<std::int32_t>(charges + off::kChargesCurrent).value_or(0);
        if (const auto stats =
                game.read<std::uintptr_t>(charges + off::kChargesStats);
            stats && *stats != 0) {
            slot.charges_max =
                game.read<std::int32_t>(*stats + off::kChargesStatsMax).value_or(0);
            slot.per_use =
                game.read<std::int32_t>(*stats + off::kChargesStatsPerUse)
                    .value_or(0);
        }
    }
}

// The buff that is this slot's effect: one its item applied (two life flasks
// of one base apply buffs of one definition), timed unless a tincture's
// (tinctures drain on hit). The longest left.
const BuffSnapshot* slot_effect(const FlaskSlotSnapshot& slot,
                                const BuffsSnapshot& buffs) {
    const BuffSnapshot* best = nullptr;
    for (const auto& buff : buffs.buffs) {
        if (slot.entity_id == 0 || buff.source_id != slot.entity_id ||
            (!slot.tincture && !buff.timed())) {
            continue;
        }
        if (best == nullptr || buff.timer > best->timer) {
            best = &buff;
        }
    }
    return best;
}

}  // namespace

std::optional<FlaskBarSnapshot> read_flask_bar(const Game& game,
                                               std::uintptr_t session,
                                               const BuffsSnapshot& buffs) {
    const auto inventory = flask_inventory_from_session(game, session);
    const auto tree =
        inventory != 0
            ? game.read<std::uintptr_t>(inventory + off::kInventoryItemTree)
            : std::nullopt;
    if (!tree) {
        return std::nullopt;
    }
    FlaskBarSnapshot snap{};
    for (int i = 0; i < kFlaskSlots; ++i) {
        snap.slots[static_cast<std::size_t>(i)].index = i;
    }
    // FlaskBar_UpdateSlotFromItem: holder = node value, item = *holder,
    // slot = *(int*)(holder+8).
    walk_std_map(game, *tree, 16, [&](const StdMapNode& node) {
        const auto item =
            game.read<std::uintptr_t>(node.value + off::kInvHolderItem);
        const auto slot =
            game.read<std::int32_t>(node.value + off::kInvHolderSlot);
        if (node.value != 0 && item && *item != 0 && slot && *slot >= 0 &&
            *slot < kFlaskSlots) {
            fill_slot(game, snap.slots[static_cast<std::size_t>(*slot)], *item);
        }
    });

    for (auto& slot : snap.slots) {
        if (const auto* effect = slot_effect(slot, buffs)) {
            slot.effect_active = true;
            slot.effect_remaining = effect->timer;
            slot.effect_buff = effect->address;
        }
    }
    // One flask, one effect: two plain Quicksilvers share one movement buff.
    for (auto& slot : snap.slots) {
        for (const auto& other : snap.slots) {
            if (other.effect_active && same_flask(slot, other) &&
                (!slot.effect_active ||
                 other.effect_remaining > slot.effect_remaining)) {
                slot.effect_active = true;
                slot.effect_remaining = other.effect_remaining;
                slot.effect_buff = other.effect_buff;
            }
        }
    }
    return snap;
}

}  // namespace poe
