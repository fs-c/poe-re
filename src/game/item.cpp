#include "game/item.hpp"
#include "game/handle.hpp"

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

// Enough for any item's list of mods, and any mod's values.
constexpr std::size_t kMaxMods = 32;
constexpr std::size_t kMaxModValues = 8;

// A std::vector's [begin, end) as element count, when sane.
std::optional<std::pair<std::uintptr_t, std::size_t>> read_vector(
    const Game& game, std::uintptr_t vec, std::size_t stride, std::size_t max) {
    const auto begin = game.read<std::uintptr_t>(vec);
    const auto end = game.read<std::uintptr_t>(vec + 8);
    if (!begin || !end || *end < *begin || (*end - *begin) % stride != 0 ||
        (*end - *begin) / stride > max || (*end != *begin && !plausible_ptr(*begin))) {
        return std::nullopt;
    }
    return std::pair{*begin, (*end - *begin) / stride};
}

std::optional<std::vector<ItemMod>> read_mod_list(const Game& game, std::uintptr_t vec) {
    const auto list = read_vector(game, vec, off::kItemModStride, kMaxMods);
    if (!list) {
        return std::nullopt;
    }
    std::vector<ItemMod> mods;
    for (std::size_t i = 0; i < list->second; ++i) {
        const auto mod = list->first + i * off::kItemModStride;
        const auto row = game.read<std::uintptr_t>(mod + off::kItemModRow);
        // A Mods.dat row is 4-aligned at best: not a plausible_ptr.
        const auto id_ptr = row && *row != 0
                                ? game.read<std::uintptr_t>(*row + off::kModRowId)
                                : std::nullopt;
        const auto values = read_vector(game, mod + off::kItemModValues,
                                        sizeof(std::int32_t), kMaxModValues);
        ItemMod m;
        m.id = id_ptr ? game.read_dat_string(*id_ptr) : std::string{};
        if (m.id.empty() || !values) {
            return std::nullopt;
        }
        for (std::size_t v = 0; v < values->second; ++v) {
            const auto value = game.read<std::int32_t>(values->first + v * 4);
            if (!value) {
                return std::nullopt;
            }
            m.values.push_back(*value);
        }
        mods.push_back(std::move(m));
    }
    return mods;
}

}  // namespace

std::optional<ItemMods> read_item_mods(const Game& game, std::uintptr_t mods) {
    if (mods == 0) {
        return std::nullopt;
    }
    auto implicits = read_mod_list(game, mods + off::kModsImplicits);
    auto explicits = read_mod_list(game, mods + off::kModsExplicits);
    if (!implicits || !explicits) {
        return std::nullopt;
    }
    return ItemMods{std::move(*implicits), std::move(*explicits)};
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
