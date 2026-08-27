#include "game/buffs.hpp"

#include "game/offsets.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace poe {
namespace {

constexpr std::size_t kMaxBuffs = 128;
constexpr std::size_t kMaxMagnitudes = 16;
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

bool finite_time(float value) {
    return std::isfinite(value) && value >= 0.0f && value < 86400.0f;
}

std::optional<BuffSnapshot> read_buff(const Game& game, std::uintptr_t addr) {
    if (addr == 0 || (addr & 7) != 0) {
        return std::nullopt;
    }

    const auto definition =
        game.read<std::uintptr_t>(addr + off::kBuffDefinition);
    const auto charges = game.read<std::uint16_t>(addr + off::kBuffCharges);
    const auto flags = game.read<std::uint8_t>(addr + off::kBuffFlags);
    const auto source = game.read<std::int32_t>(addr + off::kBuffSourceId);
    const auto max_time = game.read<float>(addr + off::kBuffMaxTime);
    const auto timer = game.read<float>(addr + off::kBuffTimer);
    if (!definition || !charges || !flags || !source || !max_time || !timer) {
        return std::nullopt;
    }

    BuffSnapshot snap{};
    snap.address = addr;
    snap.definition = *definition;
    snap.charges = *charges;
    snap.flags = *flags;
    snap.hidden = (*flags & off::kBuffFlagHidden) != 0;
    snap.source_id = *source;
    if (finite_time(*max_time)) {
        snap.max_time = *max_time;
    }
    if (finite_time(*timer)) {
        snap.timer = *timer;
    }

    if (*definition != 0) {
        const auto name_ptr =
            game.read<std::uintptr_t>(*definition + off::kBuffDefNamePtr);
        if (name_ptr && *name_ptr != 0) {
            snap.name = read_dat_string(game, *name_ptr);
        }
        const auto invisible =
            game.read<std::uint8_t>(*definition + off::kBuffDefInvisible);
        if (invisible) {
            snap.invisible = *invisible != 0;
        }
    }

    const auto mag_begin =
        game.read<std::uintptr_t>(addr + off::kBuffMagnitudesBegin);
    const auto mag_end =
        game.read<std::uintptr_t>(addr + off::kBuffMagnitudesEnd);
    if (mag_begin && mag_end && *mag_end >= *mag_begin &&
        (*mag_end - *mag_begin) % 4 == 0) {
        const auto bytes = *mag_end - *mag_begin;
        auto count = bytes / 4;
        if (count > kMaxMagnitudes) {
            count = kMaxMagnitudes;
        }
        snap.magnitudes.reserve(count);
        for (std::uint64_t i = 0; i < count; ++i) {
            if (const auto v = game.read<std::int32_t>(*mag_begin + i * 4)) {
                snap.magnitudes.push_back(*v);
            }
        }
    }

    return snap;
}

}  // namespace

std::optional<BuffsSnapshot> read_buffs(const Game& game,
                                        const GameObjectHandle& handle) {
    const auto component =
        get_component(game, handle, game.rva_to_va(off::kBuffsTypeNameRva));
    if (!component || *component == 0) {
        return std::nullopt;
    }

    const auto begin =
        game.read<std::uintptr_t>(*component + off::kBuffsListBegin);
    const auto end = game.read<std::uintptr_t>(*component + off::kBuffsListEnd);
    if (!begin || !end) {
        return std::nullopt;
    }

    BuffsSnapshot snap{};
    snap.address = *component;
    if (*end < *begin || (*end - *begin) % 8 != 0) {
        return snap;
    }

    const auto count = (*end - *begin) / 8;
    if (count > kMaxBuffs) {
        return std::nullopt;
    }

    snap.buffs.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t i = 0; i < count; ++i) {
        const auto ptr = game.read<std::uintptr_t>(*begin + i * 8);
        if (!ptr || *ptr == 0) {
            continue;
        }
        if (auto buff = read_buff(game, *ptr)) {
            snap.buffs.push_back(std::move(*buff));
        }
    }
    return snap;
}

}  // namespace poe
