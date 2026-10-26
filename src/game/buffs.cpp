#include "game/buffs.hpp"

#include "game/offsets.hpp"

#include <cmath>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <utility>

namespace poe {
namespace {

constexpr std::size_t kMaxBuffs = 128;
constexpr std::size_t kMaxMagnitudes = 16;

float finite_time(float value) {
    return std::isfinite(value) && value >= 0.0f && value < 86400.0f ? value
                                                                     : 0.0f;
}

int read_def_index(const Game& game, std::uintptr_t definition,
                   std::uintptr_t loader) {
    if (definition == 0 || loader == 0) {
        return -1;
    }
    const auto slot =
        game.read<std::uintptr_t>(loader + off::kBuffLoaderTablePtr);
    const auto base =
        slot && *slot != 0 ? game.read<std::uintptr_t>(*slot) : std::nullopt;
    if (!base || *base == 0 || definition < *base) {
        return -1;
    }
    const auto delta = definition - *base;
    if (delta % off::kBuffDefStride != 0 || delta / off::kBuffDefStride > 0x20000) {
        return -1;
    }
    return static_cast<int>(delta / off::kBuffDefStride);
}

// Definition rows are stable for the process, so their names are read once.
const std::string& definition_name(const Game& game, std::uintptr_t definition) {
    static std::unordered_map<std::uintptr_t, std::string> names;
    if (const auto it = names.find(definition); it != names.end()) {
        return it->second;
    }
    const auto ptr = game.read<std::uintptr_t>(definition + off::kBuffDefNamePtr);
    return names
        .emplace(definition,
                 ptr && *ptr != 0 ? game.read_dat_string(*ptr) : std::string{})
        .first->second;
}

std::optional<BuffSnapshot> read_buff(const Game& game, std::uintptr_t addr) {
    if (!plausible_ptr(addr)) {
        return std::nullopt;
    }
    const auto definition =
        game.read<std::uintptr_t>(addr + off::kBuffDefinition);
    const auto charges = game.read<std::uint16_t>(addr + off::kBuffCharges);
    const auto flags = game.read<std::uint8_t>(addr + off::kBuffFlags);
    const auto source = game.read<std::int32_t>(addr + off::kBuffSourceId);
    const auto max_time = game.read<float>(addr + off::kBuffMaxTime);
    const auto timer = game.read<float>(addr + off::kBuffTimer);
    if (!definition || *definition == 0 || !charges || !flags || !source ||
        !max_time || !timer) {
        return std::nullopt;
    }

    BuffSnapshot snap{};
    snap.address = addr;
    snap.definition = *definition;
    snap.def_index = read_def_index(
        game, *definition,
        game.read<std::uintptr_t>(addr + off::kBuffLoader).value_or(0));
    snap.name = definition_name(game, *definition);
    snap.charges = *charges;
    snap.skill_key = game.read<std::uint16_t>(addr + off::kBuffSkillKey).value_or(0);
    snap.skill_id = game.read<std::int16_t>(addr + off::kBuffSkillId).value_or(0);
    snap.source_id = *source;
    snap.max_time = finite_time(*max_time);
    snap.timer = finite_time(*timer);
    snap.hidden = (*flags & off::kBuffFlagHidden) != 0;
    snap.invisible =
        game.read<std::uint8_t>(*definition + off::kBuffDefInvisible).value_or(0) != 0;

    const auto mag_begin =
        game.read<std::uintptr_t>(addr + off::kBuffMagnitudesBegin);
    const auto mag_end =
        game.read<std::uintptr_t>(addr + off::kBuffMagnitudesEnd);
    if (mag_begin && mag_end && *mag_end >= *mag_begin &&
        (*mag_end - *mag_begin) % 4 == 0) {
        const auto count =
            (std::min)(static_cast<std::size_t>((*mag_end - *mag_begin) / 4),
                       kMaxMagnitudes);
        snap.magnitudes.resize(count);
        if (!game.read(*mag_begin, snap.magnitudes.data(), count * 4)) {
            snap.magnitudes.clear();
        }
    }
    return snap;
}

// The Buff* list of a Buffs component into `ptrs`; its length, nothing when
// it cannot be read.
std::optional<std::size_t> buff_list(const Game& game, std::uintptr_t buffs,
                                     std::uintptr_t (&ptrs)[kMaxBuffs]) {
    const auto begin = game.read<std::uintptr_t>(buffs + off::kBuffsListBegin);
    const auto end = game.read<std::uintptr_t>(buffs + off::kBuffsListEnd);
    if (!begin || !end || *end < *begin || (*end - *begin) % 8 != 0 ||
        (*end - *begin) / 8 > kMaxBuffs) {
        return std::nullopt;
    }
    const auto count = static_cast<std::size_t>((*end - *begin) / 8);
    if (count > 0 && !game.read(*begin, ptrs, count * 8)) {
        return std::nullopt;
    }
    return count;
}

}  // namespace

std::optional<BuffsSnapshot> read_buffs(const Game& game,
                                        const GameObjectHandle& handle) {
    const auto buffs = component(game, handle, Component::Buffs);
    if (buffs == 0) {
        return std::nullopt;
    }
    std::uintptr_t ptrs[kMaxBuffs];
    const auto count = buff_list(game, buffs, ptrs);
    if (!count) {
        return std::nullopt;
    }
    BuffsSnapshot snap;
    snap.buffs.reserve(*count);
    for (std::size_t i = 0; i < *count; ++i) {
        if (auto buff = read_buff(game, ptrs[i])) {
            snap.buffs.push_back(std::move(*buff));
        }
    }
    return snap;
}

std::optional<bool> has_buff(const Game& game, std::uintptr_t buffs, std::string_view id) {
    std::uintptr_t ptrs[kMaxBuffs];
    const auto count = buff_list(game, buffs, ptrs);
    if (!count) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < *count; ++i) {
        const auto definition = plausible_ptr(ptrs[i])
                                    ? game.read<std::uintptr_t>(ptrs[i] + off::kBuffDefinition)
                                    : std::nullopt;
        if (definition && *definition != 0 && definition_name(game, *definition) == id) {
            return true;
        }
    }
    return false;
}

}  // namespace poe
