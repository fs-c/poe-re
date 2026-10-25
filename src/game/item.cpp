#include "game/item.hpp"

#include "game/offsets.hpp"

namespace poe {
namespace {

std::string read_wchar_string(const Game& game, std::uintptr_t ptr) {
    const auto wide = ptr != 0 ? game.read_utf16(ptr, 64) : std::nullopt;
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
    return read_wchar_string(game,
                             game.read<std::uintptr_t>(obj + off).value_or(0));
}

}  // namespace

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
    return row && *row != 0 ? read_ptr_name(game, *row, off::kBaseItemTypeNamePtr)
                            : std::string{};
}

std::optional<GroundItem> read_ground_item(const Game& game,
                                           std::uintptr_t world_item) {
    const auto item_addr =
        game.read<std::uintptr_t>(world_item + off::kWorldItemItem);
    const auto handle = item_addr && plausible_ptr(*item_addr)
                            ? read_handle(game, *item_addr)
                            : std::nullopt;
    if (!handle) {
        return std::nullopt;
    }
    const auto comps = read_components(game, *handle);
    // Currency and the like have no Mods component and are Normal.
    const auto mods = comps.get(Component::Mods);
    const auto rarity = mods != 0
                            ? game.read<std::int32_t>(mods + off::kModsRarity)
                            : std::optional<std::int32_t>(kRarityNormal);
    GroundItem item;
    item.name = read_item_type_name(game, comps.get(Component::Base));
    if (item.name.empty() || !rarity || *rarity < kRarityNormal ||
        *rarity > kRarityUnique) {
        return std::nullopt;
    }
    item.rarity = static_cast<std::uint8_t>(*rarity);
    if (const auto path = read_entity_path(game, handle->address)) {
        item.path = utf8_from_wide(*path);
    }
    return item;
}

}  // namespace poe
