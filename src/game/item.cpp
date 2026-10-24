#include "game/item.hpp"

#include "game/offsets.hpp"

namespace poe {
namespace {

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
    if (row && *row != 0) {
        if (auto name = read_ptr_name(game, *row, off::kBaseItemTypeNamePtr);
            !name.empty()) {
            return name;
        }
    }
    return {};
}

const char* item_rarity_name(std::int32_t rarity) {
    switch (rarity) {
        case 0:
            return "Normal";
        case 1:
            return "Magic";
        case 2:
            return "Rare";
        case 3:
            return "Unique";
        default:
            return "?";
    }
}

std::optional<GroundItem> read_ground_item(const Game& game,
                                           std::uintptr_t world_item) {
    const auto item_addr =
        game.read<std::uintptr_t>(world_item + off::kWorldItemItem);
    if (!item_addr || !plausible_ptr(*item_addr)) {
        return std::nullopt;
    }
    const auto handle = read_handle(game, *item_addr);
    if (!handle) {
        return std::nullopt;
    }
    const auto comps = read_components(game, *handle);
    const auto mods = comps.get(Component::Mods);
    // Currency and the like have no Mods component and are Normal.
    const auto rarity = mods != 0
                            ? game.read<std::int32_t>(mods + off::kModsRarity)
                            : std::optional<std::int32_t>(0);

    GroundItem item;
    item.name = read_item_type_name(game, comps.get(Component::Base));
    if (rarity && *rarity >= 0 && *rarity <= 3) {
        item.rarity = *rarity;
    }
    if (const auto path = read_entity_path(game, handle->address)) {
        item.path = utf8_from_wide(*path);
    }
    if (item.name.empty()) {
        return std::nullopt;
    }
    return item;
}

}  // namespace poe
