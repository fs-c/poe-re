#include "game/activity.hpp"

#include "game/buffs.hpp"
#include "game/log.hpp"
#include "game/offsets.hpp"
#include "game/std_map.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>

namespace poe {
namespace {

constexpr int kMaxAwake = 4096;
constexpr int kMaxSleep = 16384;
constexpr std::size_t kMaxMonsters = 256;
constexpr std::size_t kMaxGroundItems = 256;
constexpr std::size_t kMaxPois = 1024;
constexpr auto kScanInterval = std::chrono::milliseconds(80);
constexpr auto kMapInterval = std::chrono::milliseconds(1000);
constexpr auto kWalkInterval = std::chrono::milliseconds(5000);

static_assert(off::kLocationGridY == off::kLocationGridX + 4);

bool has(std::wstring_view path, std::wstring_view needle) {
    return path.find(needle) != std::wstring_view::npos;
}

std::optional<MapPoiKind> classify_path(std::wstring_view path) {
    if (path.empty() || has(path, L"/Effects/")) {
        return std::nullopt;
    }
    if (has(path, L"AreaTransition") || has(path, L"Waypoint") ||
        has(path, L"TownPortal") || has(path, L"MapPortal")) {
        return MapPoiKind::Exit;
    }
    if (has(path, L"StrongBox") || has(path, L"Strongbox")) {
        return MapPoiKind::Strongbox;
    }
    if (has(path, L"Shrine")) {
        return MapPoiKind::Shrine;
    }
    if (has(path, L"Stash") && !has(path, L"StashSkin")) {
        return MapPoiKind::Stash;
    }
    if (has(path, L"/Monsters/")) {
        const auto slash = path.rfind(L'/');
        const auto leaf = slash == std::wstring_view::npos ? path : path.substr(slash + 1);
        const bool boss_leaf =
            has(leaf, L"Boss") && !has(leaf, L"Minion") && !has(leaf, L"Add");
        if (!has(path, L"Minion") && !has(path, L"Marker") &&
            (boss_leaf || has(path, L"/Boss") || has(path, L"MapBoss") ||
             has(path, L"UniqueBoss"))) {
            return MapPoiKind::Boss;
        }
        return std::nullopt;
    }
    for (const auto* league :
         {L"Monolith", L"Breach", L"Harvest", L"Expedition", L"Ritual", L"Legion",
          L"Blight", L"Abyss", L"Delirium", L"Affliction", L"Incursion", L"Heist"}) {
        if (has(path, league)) {
            return MapPoiKind::League;
        }
    }
    return std::nullopt;
}

std::uintptr_t location(const Game& game, std::uintptr_t entity) {
    const auto loc = game.read<std::uintptr_t>(entity + off::kGameObjectLocation);
    return loc && plausible_ptr(*loc) ? *loc : 0;
}

// The entity's cell; empty when unset (not placed yet).
std::optional<GridPoint> read_cell(const Game& game, std::uintptr_t entity) {
    constexpr auto kUnset = static_cast<std::int32_t>(0x80000000u);
    const auto flags = game.read<std::uint8_t>(entity + off::kGameObjectFlags);
    const auto loc = location(game, entity);
    const auto cell = flags && (*flags & 1) == 0 && loc != 0
                          ? game.read<GridPoint>(loc + off::kLocationGridX)
                          : std::nullopt;
    if (!cell || cell->x == kUnset || cell->y == kUnset) {
        return std::nullopt;
    }
    return cell;
}

std::int32_t entity_id(const Game& game, std::uintptr_t entity) {
    return game.read<std::int32_t>(entity + off::kGameObjectId).value_or(0);
}

std::optional<std::uint16_t> alliance(const Game& game, std::uintptr_t entity) {
    const auto loc = location(game, entity);
    return loc != 0 ? game.read<std::uint16_t>(loc + off::kLocationAlliance)
                    : std::nullopt;
}

// Life plus energy shield at `field` (max or current) of both pools.
std::int32_t life_pool(const Game& game, std::uintptr_t life,
                       std::uint32_t field) {
    const auto hp = game.read<std::int32_t>(life + off::kLifePoolLife + field);
    const auto es = game.read<std::int32_t>(life + off::kLifePoolEs + field);
    const std::int64_t sum = (std::max)(hp.value_or(0), 0) +
                             static_cast<std::int64_t>((std::max)(es.value_or(0), 0));
    return static_cast<std::int32_t>((std::min)(sum, std::int64_t{0x7fffffff}));
}

// Targetable_IsValidTarget: +0x50 clear or +0x5A set means the client will
// not treat the entity as something you can attack. Boss invulnerability
// phases clear +0x50 while the monster is still alive and hostile.
bool attackable(const Game& game, std::uintptr_t targetable) {
    const auto on = game.read<std::uint8_t>(targetable + off::kTargetableIsTargetable);
    const auto hidden =
        game.read<std::uint8_t>(targetable + off::kTargetableHiddenFromPlayer);
    return targetable != 0 && on && *on != 0 && hidden && *hidden == 0;
}

std::uint8_t rarity_at(const Game& game, std::uintptr_t omp) {
    const auto rarity = omp != 0
                            ? game.read<std::int32_t>(omp + off::kObjectMagicRarity)
                            : std::nullopt;
    return rarity && *rarity >= kRarityNormal && *rarity <= kRarityUnique
               ? static_cast<std::uint8_t>(*rarity)
               : kRarityNormal;
}

std::uintptr_t read_session_area(const Game& game, std::uintptr_t session) {
    const auto area = session != 0
                          ? game.read<std::uintptr_t>(session + session_area_offset())
                          : std::nullopt;
    return area && plausible_ptr(*area) ? *area : 0;
}

std::shared_ptr<const WalkMap> read_walk_map(const Game& game, std::uintptr_t area,
                                             std::uint8_t min_walk) {
    const std::uintptr_t tilemap = area + off::kAreaTileMap;
    const auto cols = game.read<std::int32_t>(tilemap + off::kTileMapCols);
    const auto rows = game.read<std::int32_t>(tilemap + off::kTileMapRows);
    const auto bytes_per_row =
        game.read<std::int32_t>(tilemap + off::kTileMapBytesPerRow);
    const auto begin = game.read<std::uintptr_t>(tilemap + off::kTileMapWalkBegin);
    const auto end = game.read<std::uintptr_t>(tilemap + off::kTileMapWalkEnd);
    if (!cols || !rows || !bytes_per_row || !begin || !end || *cols < 1 ||
        *cols > 4096 || *rows < 1 || *rows > 4096 || *bytes_per_row < 1 ||
        *bytes_per_row > 65536 || !plausible_ptr(*begin) || *end < *begin) {
        return {};
    }
    auto map = std::make_shared<WalkMap>();
    map->tile_cols = *cols;
    map->tile_rows = *rows;
    map->width = *cols * kCellsPerTile;
    map->height = *rows * kCellsPerTile;
    map->bytes_per_row = *bytes_per_row;
    map->min_walk = min_walk;
    const auto need = static_cast<std::uint64_t>(*bytes_per_row) *
                      static_cast<std::uint64_t>(map->height);
    if (*bytes_per_row < (map->width + 1) / 2 || *end - *begin < need ||
        need > 32ull * 1024ull * 1024ull) {
        return {};
    }
    map->packed.resize(static_cast<std::size_t>(need));
    if (!game.read(*begin, map->packed.data(), map->packed.size())) {
        return {};
    }
    return map;
}

// Lowest walk nibble the entity stands on: its size class + 1.
std::optional<std::uint8_t> read_min_walk(const Game& game, std::uintptr_t entity) {
    const auto loc = location(game, entity);
    const auto size = loc != 0 ? game.read<std::int8_t>(loc + off::kLocationSize)
                               : std::nullopt;
    if (!size || *size < 0 || *size > 14) {
        return std::nullopt;
    }
    return static_cast<std::uint8_t>(*size + 1);
}

void read_debuffs(const Game& game, const GameObjectHandle& handle, Monster& m) {
    const auto buffs = read_buffs(game, handle);
    if (!buffs) {
        return;
    }
    for (const auto& b : buffs->buffs) {
        if (!b.name.empty()) {
            m.debuffs.push_back({b.name, b.timer, b.max_time, b.source_id});
        }
    }
}

}  // namespace

void ActivityTracker::reset() {
    *this = ActivityTracker{};
}

bool ActivityTracker::classify(const Game& game, std::uintptr_t entity,
                               std::int32_t id, GridPoint at, bool awake) {
    const auto add_poi = [&](MapPoiKind kind) {
        if (pois_.size() < kMaxPois || pois_.contains(id)) {
            pois_[id] = {id, at, kind};
        }
    };
    auto it = kinds_.find(id);
    if (it == kinds_.end() || it->second.address != entity) {
        // New, or the id names another entity now.
        it = kinds_.insert_or_assign(id, Kind{entity}).first;
        pois_.erase(id);
        if (const auto path = read_entity_path(game, entity)) {
            if (const auto kind = classify_path(*path)) {
                add_poi(*kind);
            }
        }
    }
    Kind& kind = it->second;
    if (awake && !kind.components_read) {
        kind.components_read = true;
        if (const auto handle = read_handle(game, entity)) {
            const auto comps = read_components(game, *handle);
            kind.scenery = comps.get(Component::Monster) == 0 &&
                           comps.get(Component::WorldItem) == 0;
            if (!pois_.contains(id) && comps.get(Component::AreaTransition) != 0) {
                add_poi(MapPoiKind::Exit);
            }
        }
    }
    return kind.scenery;
}

bool ActivityTracker::scan(const Game& game, const GameObjectHandle& player,
                           std::uintptr_t area, bool map_pass) {
    auto& snap = snap_;
    snap.incomplete.clear();
    snap.monsters.clear();
    snap.ground_items.clear();
    const auto manager = area + off::kAreaEntityManager;
    const auto head = game.read<std::uintptr_t>(manager + off::kEntityMgrAwakeMap);
    const auto size = game.read<std::uint64_t>(manager + off::kEntityMgrAwakeSize);
    const auto player_alliance = alliance(game, player.address);
    if (!head || !size || !plausible_ptr(*head) || *size > kMaxAwake) {
        snap.incomplete = "awake list unreadable";
        return false;
    }
    if (!player_alliance) {
        snap.incomplete = "player alliance unreadable";
        return false;
    }
    snap.awake = static_cast<int>(*size);
    std::vector<Monster> area_monsters;
    const long long scan_sq = static_cast<long long>(kScanRange) * kScanRange;
    int visited = 0;
    walk_std_map(game, *head, kMaxAwake, [&](const StdMapNode& node) {
        ++visited;
        const auto entity = node.value;
        if (!plausible_ptr(entity) || entity == player.address) {
            return;
        }
        const auto at = read_cell(game, entity);
        if (!at) {
            return;
        }
        const bool in_scan = dist_sq(*at, snap.pos) <= scan_sq;
        if (!in_scan && !map_pass) {
            return;
        }
        const auto id = entity_id(game, entity);
        if (id == 0 || classify(game, entity, id, *at, true)) {
            return;
        }
        const auto handle = read_handle(game, entity);
        if (!handle) {
            return;
        }
        const auto comps = read_components(game, *handle);
        if (const auto world_item = comps.get(Component::WorldItem)) {
            if (in_scan && snap.ground_items.size() < kMaxGroundItems) {
                if (auto item = read_ground_item(game, world_item)) {
                    item->id = id;
                    item->at = *at;
                    snap.ground_items.push_back(std::move(*item));
                }
            }
            return;
        }
        const auto life = comps.get(Component::Life);
        const auto hostile = alliance(game, entity);
        if (comps.get(Component::Monster) == 0 || comps.get(Component::PetAi) != 0 ||
            comps.get(Component::Player) != 0 || life == 0 || !hostile ||
            ((*hostile ^ *player_alliance) & 0x7FFF) == 0 ||
            game.read<std::int32_t>(life + off::kLifePoolLife + off::kPoolCurrent)
                    .value_or(0) <= 0 ||
            !attackable(game, comps.get(Component::Targetable))) {
            return;
        }
        Monster m;
        m.id = id;
        m.at = *at;
        m.rarity = rarity_at(game, comps.get(Component::ObjectMagicProperties));
        if (map_pass && area_monsters.size() < kMaxMonsters * 4) {
            area_monsters.push_back(m);
        }
        if (!in_scan || snap.monsters.size() >= kMaxMonsters) {
            return;
        }
        m.life = life_pool(game, life, off::kPoolCurrent);
        m.life_max = life_pool(game, life, off::kPoolMax);
        if (m.rarity >= kRarityRare && snap.in_near_range(m)) {
            read_debuffs(game, *handle, m);
        }
        snap.monsters.push_back(std::move(m));
    });
    // The map holds exactly `size` nodes: fewer visited means the walk broke off.
    if (visited < snap.awake) {
        snap.incomplete = "entity walk stopped at " + std::to_string(visited) +
                          " of " + std::to_string(snap.awake);
    }
    if (!map_pass) {
        return true;
    }
    snap.area_monsters = std::move(area_monsters);

    // Sleeping entities (distant transitions, strongboxes, bosses) only count
    // as POIs.
    const auto sleep_head = game.read<std::uintptr_t>(manager + off::kEntityMgrSleepMap);
    const auto sleep_size = game.read<std::uint64_t>(manager + off::kEntityMgrSleepSize);
    if (sleep_head && sleep_size && plausible_ptr(*sleep_head) &&
        *sleep_size <= static_cast<std::uint64_t>(kMaxSleep)) {
        walk_std_map(game, *sleep_head, kMaxSleep, [&](const StdMapNode& node) {
            const auto entity = node.value;
            const auto at = plausible_ptr(entity) ? read_cell(game, entity)
                                                  : std::nullopt;
            const auto id = at ? entity_id(game, entity) : 0;
            if (id != 0) {
                classify(game, entity, id, *at, false);
            }
        });
    }
    snap.pois.clear();
    for (const auto& [id, poi] : pois_) {
        snap.pois.push_back(poi);
    }
    return true;
}

void ActivityTracker::refresh_walk(const Game& game, const GameObjectHandle& player,
                                   std::uintptr_t area,
                                   std::chrono::steady_clock::time_point now) {
    if (snap_.walk && now < next_walk_) {
        return;
    }
    const auto min_walk = read_min_walk(game, player.address);
    auto walk = min_walk ? read_walk_map(game, area, *min_walk) : nullptr;
    // A failed re-read keeps the last map of this area.
    if (walk || !snap_.walk) {
        snap_.walk = std::move(walk);
    }
    next_walk_ = now + kWalkInterval;
}

const ActivitySnapshot& ActivityTracker::update(
    const Game& game, const GameObjectHandle& player, std::uintptr_t session,
    int near_range, std::chrono::steady_clock::time_point now) {
    const auto area = read_session_area(game, session);
    if (area != area_) {
        reset();
        area_ = area;
    }
    const auto pos = read_cell(game, player.address);
    if (area == 0 || !pos) {
        snap_.valid = false;
        return snap_;
    }
    // The player's cell every tick, so a movement skill is followed as it
    // carries the player.
    snap_.pos = *pos;
    snap_.near_range = near_range;
    snap_.player_id = entity_id(game, player.game_object);
    refresh_walk(game, player, area, now);
    if (now < next_scan_ && snap_.valid) {
        return snap_;
    }
    const bool map_pass = now >= next_map_ || !snap_.valid;
    next_scan_ = now + kScanInterval;
    if (map_pass) {
        next_map_ = now + kMapInterval;
    }
    snap_.valid = scan(game, player, area, map_pass);

    for (const auto& item : snap_.ground_items) {
        if (logged_items_.insert(item.id).second) {
            dbg("loot: %s %s at %d,%d id %d %s", kRarityNames[item.rarity],
                item.name.c_str(), item.at.x, item.at.y, item.id, item.path.c_str());
        }
    }
    if (snap_.incomplete != logged_incomplete_) {
        logged_incomplete_ = snap_.incomplete;
        dbg("activity: %s", snap_.incomplete.empty()
                                ? "pass complete again"
                                : ("incomplete pass: " + snap_.incomplete).c_str());
    }
    return snap_;
}

}  // namespace poe
