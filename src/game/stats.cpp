#include "game/stats.hpp"

#include "base/event_log.hpp"
#include "game/offsets.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace poe {
namespace {

constexpr std::wstring_view kStatsDat = L"Data/Stats.dat";
// A container holds a few hundred stats; anything far beyond is not one.
constexpr std::size_t kMaxPairs = 8192;

// The file object of Data/Stats.dat in the resource cache, 0 when not loaded.
std::uintptr_t find_stats_dat(const Game& game, std::uintptr_t cache) {
    for (std::uint32_t shard = 0; shard < off::kResourceCacheShards; ++shard) {
        const auto at = cache + shard * off::kResourceCacheShardStride;
        const auto begin = game.read<std::uintptr_t>(at);
        const auto end = game.read<std::uintptr_t>(at + 8);
        if (!begin || !end || *end < *begin) {
            continue;
        }
        for (auto e = *begin; e < *end; e += off::kResourceCacheEntryStride) {
            const auto file = game.read<std::uintptr_t>(e + off::kResourceCacheEntryObject);
            if (!file || !plausible_ptr(*file)) {
                continue;
            }
            const auto len = game.read<std::uint64_t>(*file + off::kDatFileNameLength);
            if (!len || *len != kStatsDat.size()) {
                continue;
            }
            const auto name_ptr = game.read<std::uintptr_t>(*file + off::kDatFileName);
            const auto name =
                name_ptr ? game.read_utf16(*name_ptr, kStatsDat.size()) : std::nullopt;
            if (name && *name == kStatsDat) {
                return *file;
            }
        }
    }
    return 0;
}

}  // namespace

bool StatIds::resolve(const Game& game) {
    if (ready_) {
        return true;
    }
    if (cache_global_ == 0) {
        const auto hit = game.find_unique_code(off::kResourceCacheAob, "ResourceCache");
        cache_global_ = hit ? game.resolve_rip_rel32(*hit + off::kResourceCacheAobStore, 3, 7)
                                  .value_or(0)
                            : 0;
        if (cache_global_ == 0) {
            return false;
        }
    }
    const auto cache = game.read<std::uintptr_t>(cache_global_);
    const auto file = cache && *cache != 0 ? find_stats_dat(game, *cache) : 0;
    const auto table = file != 0 ? game.read<std::uintptr_t>(file + off::kDatFileTable)
                                 : std::nullopt;
    const auto rows = table ? game.read<std::uintptr_t>(*table + off::kDatTableRowsBegin)
                            : std::nullopt;
    const auto rows_end = table ? game.read<std::uintptr_t>(*table + off::kDatTableRowsEnd)
                                : std::nullopt;
    if (!rows || !rows_end || *rows_end <= *rows ||
        (*rows_end - *rows) % off::kStatsDatRowSize != 0) {
        auto e = events().event("scan");
        e.add("what", "stats").add("ok", false).add("why", "Data/Stats.dat not found");
        e.hex("file", file);
        events().write(std::move(e));
        return false;
    }
    const auto count = (*rows_end - *rows) / off::kStatsDatRowSize;
    std::array<int, kStatCount> ids{};
    std::size_t found = 0;
    for (std::size_t row = 0; row < count && found < kStatCount; ++row) {
        const auto id_ptr = game.read<std::uintptr_t>(*rows + row * off::kStatsDatRowSize);
        if (!id_ptr) {
            continue;
        }
        const auto name = game.read_dat_string(*id_ptr, 64);
        for (std::size_t i = 0; i < kStatCount; ++i) {
            if (ids[i] == 0 && name == kStatIds[i]) {
                ids[i] = static_cast<int>(row) + 1;
                ++found;
            }
        }
    }
    for (std::size_t i = 0; i < kStatCount; ++i) {
        if (ids[i] == 0) {
            auto e = events().event("scan");
            e.add("what", "stats").add("ok", false).add("why", "a stat not in Data/Stats.dat");
            e.add("stat", kStatIds[i]).add("rows", std::uint64_t{count});
            events().write(std::move(e));
            return false;
        }
    }
    ids_ = ids;
    ready_ = true;
    auto e = events().event("scan");
    e.add("what", "stats").add("ok", true).add("ids", std::uint64_t{kStatCount});
    e.add("rows", std::uint64_t{count});
    events().write(std::move(e));
    return true;
}

std::optional<StatValues> read_stats(const Game& game, std::uintptr_t container,
                                     const StatIds& ids) {
    if (!ids.ready() || container == 0) {
        return std::nullopt;
    }
    const auto begin = game.read<std::uintptr_t>(container + off::kStatContainerPairsBegin);
    const auto end = game.read<std::uintptr_t>(container + off::kStatContainerPairsEnd);
    using Pair = std::pair<std::int32_t, std::int32_t>;
    if (!begin || !end || *end < *begin || (*end - *begin) % sizeof(Pair) != 0 ||
        (*end - *begin) / sizeof(Pair) > kMaxPairs) {
        return std::nullopt;
    }
    std::vector<Pair> pairs((*end - *begin) / sizeof(Pair));
    if (!pairs.empty() && !game.read(*begin, pairs.data(), pairs.size() * sizeof(Pair))) {
        return std::nullopt;
    }
    StatValues out;
    for (std::size_t i = 0; i < kStatCount; ++i) {
        const int id = ids.id(static_cast<Stat>(i));
        const auto it = std::lower_bound(
            pairs.begin(), pairs.end(), id,
            [](const Pair& p, int key) { return p.first < key; });
        if (it != pairs.end() && it->first == id) {
            out.values[i] = it->second;
        }
    }
    return out;
}

}  // namespace poe
