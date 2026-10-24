#include "game/activity.hpp"

#include "game/buffs.hpp"
#include "game/log.hpp"
#include "game/offsets.hpp"
#include "game/std_map.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace poe {
namespace {

constexpr int kMaxAwake = 4096;
constexpr int kMaxSleep = 16384;
constexpr float kMoveThreshold = 1.5f;
constexpr auto kSampleInterval = std::chrono::milliseconds(80);
constexpr auto kMapInterval = std::chrono::milliseconds(1000);
constexpr auto kWalkRefresh = std::chrono::milliseconds(5000);

struct Grid {
    std::int32_t x = 0;
    std::int32_t y = 0;
};
static_assert(off::kLocationGridY == off::kLocationGridX + 4);

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

bool cached_static(const std::unordered_map<std::int32_t, PoiClass>* cache,
                   std::int32_t id,
                   std::uintptr_t address) {
    if (cache == nullptr || id == 0) {
        return false;
    }
    const auto it = cache->find(id);
    return it != cache->end() && it->second.address == address &&
           !it->second.is_poi && it->second.not_monster;
}

void mark_not_monster(std::unordered_map<std::int32_t, PoiClass>* cache,
                      std::int32_t id,
                      std::uintptr_t address) {
    if (cache == nullptr || id == 0) {
        return;
    }
    auto& slot = (*cache)[id];
    if (slot.address != 0 && slot.address != address) {
        slot = {};
    }
    slot.address = address;
    slot.not_monster = true;
}

bool grid_set(Grid g) {
    return g.x != static_cast<std::int32_t>(0x80000000u) &&
           g.y != static_cast<std::int32_t>(0x80000000u);
}

int grid_dist_sq(Grid a, Grid b) {
    const std::int64_t dx = static_cast<std::int64_t>(a.x) - b.x;
    const std::int64_t dy = static_cast<std::int64_t>(a.y) - b.y;
    const std::int64_t d = dx * dx + dy * dy;
    if (d > 0x7fffffff) {
        return 0x7fffffff;
    }
    return static_cast<int>(d);
}

bool path_has(std::wstring_view path, std::wstring_view needle) {
    return path.find(needle) != std::wstring_view::npos;
}

std::optional<MapPoiKind> classify_path(std::wstring_view path) {
    if (path.empty() || path_has(path, L"/Effects/")) {
        return std::nullopt;
    }
    if (path_has(path, L"AreaTransition") || path_has(path, L"Waypoint") ||
        path_has(path, L"TownPortal") || path_has(path, L"MapPortal")) {
        return MapPoiKind::Exit;
    }
    if (path_has(path, L"StrongBox") || path_has(path, L"Strongbox")) {
        return MapPoiKind::Strongbox;
    }
    if (path_has(path, L"Shrine")) {
        return MapPoiKind::Shrine;
    }
    if (path_has(path, L"Stash") && !path_has(path, L"StashSkin")) {
        return MapPoiKind::Stash;
    }
    if (path_has(path, L"Monolith")) {
        return MapPoiKind::Essence;
    }
    const bool monster = path_has(path, L"/Monsters/");
    if (monster) {
        const auto slash = path.rfind(L'/');
        const auto leaf =
            slash == std::wstring_view::npos ? path : path.substr(slash + 1);
        const bool boss_leaf = path_has(leaf, L"Boss") &&
                               !path_has(leaf, L"Minion") &&
                               !path_has(leaf, L"Add");
        if (!path_has(path, L"Minion") && !path_has(path, L"Marker") &&
            (boss_leaf || path_has(path, L"/Boss") ||
             path_has(path, L"MapBoss") || path_has(path, L"UniqueBoss"))) {
            return MapPoiKind::Boss;
        }
        return std::nullopt;
    }
    if (path_has(path, L"Breach")) {
        return MapPoiKind::Breach;
    }
    if (path_has(path, L"Harvest")) {
        return MapPoiKind::Harvest;
    }
    if (path_has(path, L"Expedition")) {
        return MapPoiKind::Expedition;
    }
    if (path_has(path, L"Ritual")) {
        return MapPoiKind::Ritual;
    }
    if (path_has(path, L"Legion")) {
        return MapPoiKind::Legion;
    }
    if (path_has(path, L"Blight")) {
        return MapPoiKind::Blight;
    }
    if (path_has(path, L"Abyss")) {
        return MapPoiKind::Abyss;
    }
    if (path_has(path, L"Delirium") || path_has(path, L"Affliction")) {
        return MapPoiKind::Delirium;
    }
    if (path_has(path, L"Incursion")) {
        return MapPoiKind::Incursion;
    }
    if (path_has(path, L"Heist")) {
        return MapPoiKind::Heist;
    }
    return std::nullopt;
}

void note_seen(EntityScan* scan, const Game& game, std::uintptr_t entity) {
    if (scan == nullptr) {
        return;
    }
    const auto id = game.read<std::int32_t>(entity + off::kGameObjectId);
    if (id && *id != 0) {
        scan->ids.push_back(*id);
    }
}

void note_poi(const Game& game,
              ActivitySnapshot& snap,
              const GameObjectHandle& handle,
              Grid grid,
              bool allow_transition_component,
              EntityScan* scan,
              std::unordered_map<std::int32_t, PoiClass>* poi_class) {
    std::int32_t entity_id = 0;
    if (const auto id =
            game.read<std::int32_t>(handle.address + off::kGameObjectId)) {
        entity_id = *id;
    }
    if (cached_static(poi_class, entity_id, handle.address)) {
        return;
    }

    std::optional<MapPoiKind> kind;
    if (const auto path = read_entity_path(game, handle.address)) {
        kind = classify_path(*path);
    }
    if (!kind && allow_transition_component &&
        has_component(game, handle, Component::AreaTransition)) {
        kind = MapPoiKind::Exit;
    }
    if (poi_class != nullptr && entity_id != 0) {
        PoiClass classified;
        if (const auto it = poi_class->find(entity_id);
            it != poi_class->end() && it->second.address == handle.address) {
            classified.not_monster = it->second.not_monster;
        }
        classified.address = handle.address;
        classified.is_poi = kind.has_value();
        if (kind) {
            classified.kind = *kind;
        }
        (*poi_class)[entity_id] = classified;
    }
    if (!kind) {
        return;
    }
    if (scan != nullptr && entity_id != 0) {
        scan->poi_ids.push_back(entity_id);
    }
    if (snap.pois.size() >= static_cast<std::size_t>(kMaxMapPois)) {
        return;
    }
    for (const auto& existing : snap.pois) {
        if (entity_id != 0 && existing.entity_id == entity_id) {
            return;
        }
        if (entity_id == 0 && existing.entity_id == 0 &&
            existing.grid_x == grid.x && existing.grid_y == grid.y &&
            existing.kind == *kind) {
            return;
        }
    }
    MapPoi poi;
    poi.grid_x = grid.x;
    poi.grid_y = grid.y;
    poi.entity_id = entity_id;
    poi.kind = *kind;
    snap.pois.push_back(poi);
}

std::optional<Grid> read_grid(const Game& game, std::uintptr_t entity) {
    if (!plausible_ptr(entity)) {
        return std::nullopt;
    }
    const auto loc =
        game.read<std::uintptr_t>(entity + off::kGameObjectLocation);
    if (!loc || !plausible_ptr(*loc)) {
        return std::nullopt;
    }
    return game.read<Grid>(*loc + off::kLocationGridX);
}

std::optional<std::uint16_t> read_alliance(const Game& game,
                                           std::uintptr_t entity) {
    const auto loc =
        game.read<std::uintptr_t>(entity + off::kGameObjectLocation);
    if (!loc || !plausible_ptr(*loc)) {
        return std::nullopt;
    }
    return game.read<std::uint16_t>(*loc + off::kLocationAlliance);
}

bool life_alive(const Game& game, std::uintptr_t life) {
    if (life == 0) {
        return false;
    }
    const auto current =
        game.read<std::int32_t>(life + off::kLifePoolLife + off::kPoolCurrent);
    return current && *current > 0;
}

// Life plus energy shield, the VitalPool field at `field` (max or current)
// of both. 0 when neither could be read.
std::int32_t life_pool(const Game& game, std::uintptr_t life,
                       std::uint32_t field) {
    if (life == 0) {
        return 0;
    }
    const auto hp = game.read<std::int32_t>(life + off::kLifePoolLife + field);
    const auto es = game.read<std::int32_t>(life + off::kLifePoolEs + field);
    std::int64_t sum = 0;
    if (hp && *hp > 0) {
        sum += *hp;
    }
    if (es && *es > 0) {
        sum += *es;
    }
    if (sum <= 0) {
        return 0;
    }
    if (sum > 0x7fffffffLL) {
        return 0x7fffffff;
    }
    return static_cast<std::int32_t>(sum);
}

bool hostile_to(std::uint16_t a, std::uint16_t b) {
    return ((a ^ b) & 0x7FFF) != 0;
}

// Targetable_IsValidTarget: +0x50 clear or +0x5A set means the client will
// not treat the entity as something you can attack. Boss invuln phases
// clear +0x50 while the monster is still alive and hostile.
bool attackable(const Game& game, std::uintptr_t targetable) {
    if (targetable == 0) {
        return false;
    }
    const auto on =
        game.read<std::uint8_t>(targetable + off::kTargetableIsTargetable);
    if (!on || *on == 0) {
        return false;
    }
    const auto hidden = game.read<std::uint8_t>(
        targetable + off::kTargetableHiddenFromPlayer);
    return hidden && *hidden == 0;
}

std::uint8_t rarity_at(const Game& game, std::uintptr_t omp) {
    if (omp == 0) {
        return 0;
    }
    const auto rarity = game.read<std::int32_t>(omp + off::kObjectMagicRarity);
    if (!rarity || *rarity < 0 || *rarity > 3) {
        return 0;
    }
    return static_cast<std::uint8_t>(*rarity);
}

std::optional<Vec2> render_xy_at(const Game& game, std::uintptr_t render) {
    if (render == 0) {
        return std::nullopt;
    }
    const auto xy = game.read<Vec2>(render + off::kRenderWorldXY);
    if (!xy || !std::isfinite(xy->x) || !std::isfinite(xy->y)) {
        return std::nullopt;
    }
    return xy;
}

void fill_rare_debuffs(const Game& game, const GameObjectHandle& handle,
                       NearbyRare& rare) {
    const auto buffs = read_buffs(game, handle);
    if (!buffs) {
        return;
    }
    rare.debuffs.reserve(buffs->buffs.size());
    for (const auto& b : buffs->buffs) {
        if (b.name.empty()) {
            continue;
        }
        NearbyDebuff d{};
        d.name = b.name;
        d.remaining = b.timer;
        d.duration = b.max_time;
        d.source_id = b.source_id;
        rare.debuffs.push_back(std::move(d));
    }
}

std::shared_ptr<const WalkMap> read_walk_map(const Game& game,
                                              std::uintptr_t area,
                                              std::uint8_t min_walk) {
    const std::uintptr_t tilemap = area + off::kAreaTileMap;
    const auto cols = game.read<std::int32_t>(tilemap + off::kTileMapCols);
    const auto rows = game.read<std::int32_t>(tilemap + off::kTileMapRows);
    const auto bytes_per_row =
        game.read<std::int32_t>(tilemap + off::kTileMapBytesPerRow);
    const auto begin =
        game.read<std::uintptr_t>(tilemap + off::kTileMapWalkBegin);
    const auto end = game.read<std::uintptr_t>(tilemap + off::kTileMapWalkEnd);
    if (!cols || !rows || !bytes_per_row || !begin || !end) {
        return {};
    }
    if (*cols < 1 || *cols > 4096 || *rows < 1 || *rows > 4096 ||
        *bytes_per_row < 1 || *bytes_per_row > 65536) {
        return {};
    }
    if (!plausible_ptr(*begin) || *end < *begin) {
        return {};
    }
    const int loc_w = *cols * off::kLocationCellsPerTile;
    const int loc_h = *rows * off::kLocationCellsPerTile;
    if (*bytes_per_row < (loc_w + 1) / 2) {
        return {};
    }
    const auto nbytes = *end - *begin;
    const auto need = static_cast<std::uint64_t>(*bytes_per_row) *
                      static_cast<std::uint64_t>(loc_h);
    if (nbytes < need || need > 32ull * 1024ull * 1024ull) {
        return {};
    }

    auto map = std::make_shared<WalkMap>();
    map->tile_cols = *cols;
    map->tile_rows = *rows;
    map->width = loc_w;
    map->height = loc_h;
    map->bytes_per_row = *bytes_per_row;
    map->min_walk = min_walk;
    map->packed.resize(static_cast<std::size_t>(need));
    if (!game.read(*begin, map->packed.data(), map->packed.size())) {
        return {};
    }
    map->valid = true;
    return map;
}

std::uintptr_t read_session_area(const Game& game, std::uintptr_t session) {
    const auto area_off = session_area_offset();
    if (area_off == 0 || session == 0) {
        return 0;
    }
    const auto area = game.read<std::uintptr_t>(session + area_off);
    if (!area || !plausible_ptr(*area)) {
        return 0;
    }
    return *area;
}

// Lowest walk nibble the entity stands on: its size class + 1.
std::optional<std::uint8_t> read_min_walk(const Game& game,
                                          std::uintptr_t entity) {
    const auto loc =
        game.read<std::uintptr_t>(entity + off::kGameObjectLocation);
    if (!loc || !plausible_ptr(*loc)) {
        return std::nullopt;
    }
    const auto size = game.read<std::int8_t>(*loc + off::kLocationSize);
    if (!size || *size < 0 || *size > 14) {
        return std::nullopt;
    }
    return static_cast<std::uint8_t>(*size + 1);
}

std::int32_t read_entity_id(const Game& game, std::uintptr_t entity) {
    return game.read<std::int32_t>(entity + off::kGameObjectId).value_or(0);
}

// Bit 0 of the entity flags: position not set yet.
bool position_unset(const Game& game, std::uintptr_t entity) {
    const auto flags = game.read<std::uint8_t>(entity + off::kGameObjectFlags);
    return flags && (*flags & 1) != 0;
}

}  // namespace

std::optional<std::pair<float, float>> read_world_xy(
    const Game& game, const GameObjectHandle& player) {
    const auto render = get_component(game, player, Component::Render);
    if (const auto pos = render_xy_at(game, render.value_or(0))) {
        return std::make_pair(pos->x, pos->y);
    }
    return std::nullopt;
}

ActivitySnapshot read_activity(
    const Game& game,
    const GameObjectHandle& player,
    std::uintptr_t session,
    int nearby_grid_range,
    EntityScan* scan,
    bool map_pass,
    std::unordered_map<std::int32_t, PoiClass>* poi_class) {
    ActivitySnapshot snap{};
    nearby_grid_range =
        std::clamp(nearby_grid_range, kNearbyGridRangeMin, kNearbyGridRangeMax);
    snap.nearby_range = nearby_grid_range;
    if (player.address == 0) {
        return snap;
    }
    const auto area = read_session_area(game, session);
    if (area == 0) {
        return snap;
    }

    const auto manager = area + off::kAreaEntityManager;
    const auto head =
        game.read<std::uintptr_t>(manager + off::kEntityMgrAwakeMap);
    const auto size =
        game.read<std::uint64_t>(manager + off::kEntityMgrAwakeSize);
    if (!head || !size || !plausible_ptr(*head) || *size > kMaxAwake) {
        snap.incomplete = "awake list unreadable";
        return snap;
    }
    snap.awake_count = static_cast<int>(*size);

    const auto render = get_component(game, player, Component::Render);
    if (const auto pos = render_xy_at(game, render.value_or(0))) {
        snap.has_pos = true;
        snap.x = pos->x;
        snap.y = pos->y;
    }

    const auto player_grid = read_grid(game, player.address);
    const auto player_alliance = read_alliance(game, player.address);
    if (player_grid && grid_set(*player_grid)) {
        snap.grid_x = player_grid->x;
        snap.grid_y = player_grid->y;
    }
    if (player_alliance) {
        snap.alliance = *player_alliance;
    }
    snap.player_id = read_entity_id(game, player.game_object);
    if (!player_grid || !grid_set(*player_grid) || !player_alliance) {
        snap.valid = true;
        snap.incomplete = !player_alliance ? "player alliance unreadable"
                                           : "player cell unreadable";
        return snap;
    }

    const int range_sq = nearby_grid_range * nearby_grid_range;
    const int fight_sq = kFightRange * kFightRange;
    int visited = 0;
    walk_std_map(game, *head, kMaxAwake, [&](const StdMapNode& node) {
        ++visited;
        const auto entity = node.value;
        if (!plausible_ptr(entity) || entity == player.address) {
            return;
        }
        ++snap.walked_count;
        if (position_unset(game, entity)) {
            return;
        }
        const auto grid = read_grid(game, entity);
        if (!grid || !grid_set(*grid)) {
            return;
        }
        const int dist_sq = grid_dist_sq(*grid, *player_grid);
        const bool in_range = dist_sq <= range_sq;
        const bool in_fight = dist_sq <= fight_sq;
        if (in_range) {
            ++snap.nearby_count;
        } else if (!map_pass && !in_fight) {
            return;
        } else if (cached_static(poi_class, read_entity_id(game, entity),
                                 entity)) {
            note_seen(scan, game, entity);
            return;
        }
        const auto handle = read_handle(game, entity);
        if (!handle) {
            return;
        }
        if (map_pass) {
            note_seen(scan, game, handle->address);
            note_poi(game, snap, *handle, *grid, true, scan, poi_class);
        }
        const auto comps = read_components(game, *handle);
        if (const auto world_item = comps.get(Component::WorldItem);
            world_item != 0) {
            if (snap.ground_items.size() <
                static_cast<std::size_t>(kMaxGroundItems)) {
                if (auto item = read_ground_item(game, world_item)) {
                    item->id = read_entity_id(game, handle->address);
                    item->grid_x = grid->x;
                    item->grid_y = grid->y;
                    snap.ground_items.push_back(std::move(*item));
                }
            }
            if (map_pass) {
                mark_not_monster(poi_class,
                                 read_entity_id(game, handle->address),
                                 handle->address);
            }
            return;
        }
        if (comps.get(Component::Monster) == 0) {
            if (map_pass) {
                mark_not_monster(poi_class,
                                 read_entity_id(game, handle->address),
                                 handle->address);
            }
            return;
        }
        if (comps.get(Component::PetAi) != 0 ||
            comps.get(Component::Player) != 0) {
            return;
        }
        const auto life = comps.get(Component::Life);
        if (!life_alive(game, life)) {
            return;
        }
        const auto alliance = read_alliance(game, handle->address);
        if (!alliance || !hostile_to(*alliance, *player_alliance) ||
            !attackable(game, comps.get(Component::Targetable))) {
            return;
        }
        const auto pool = life_pool(game, life, off::kPoolMax);
        const auto rarity =
            rarity_at(game, comps.get(Component::ObjectMagicProperties));
        if (map_pass &&
            snap.map_hostiles.size() <
                static_cast<std::size_t>(kMaxMapHostiles)) {
            NearbyHostile mark{};
            mark.grid_x = grid->x;
            mark.grid_y = grid->y;
            mark.rarity = rarity;
            mark.life_max = pool;
            snap.map_hostiles.push_back(mark);
        }
        if (in_fight && snap.fight.size() <
                            static_cast<std::size_t>(kMaxFightHostiles)) {
            NearbyHostile f{};
            f.grid_x = grid->x;
            f.grid_y = grid->y;
            f.rarity = rarity;
            f.life_max = pool;
            f.life = life_pool(game, life, off::kPoolCurrent);
            f.id = read_entity_id(game, handle->address);
            snap.fight.push_back(f);
        }
        if (!in_range) {
            return;
        }
        ++snap.enemy_count;
        snap.enemies_nearby = true;
        if (rarity == kRarityUnique) {
            ++snap.unique_count;
        } else if (rarity == kRarityRare) {
            ++snap.rare_count;
        }
        const auto world = render_xy_at(game, comps.get(Component::Render));
        if (rarity >= kRarityRare &&
            snap.rares.size() < static_cast<std::size_t>(kMaxNearbyRares)) {
            NearbyRare rare{};
            rare.rarity = rarity;
            rare.grid_x = grid->x;
            rare.grid_y = grid->y;
            if (world) {
                rare.x = world->x;
                rare.y = world->y;
                rare.has_world = true;
            }
            fill_rare_debuffs(game, *handle, rare);
            snap.rares.push_back(std::move(rare));
        }
        if (snap.hostiles.size() <
            static_cast<std::size_t>(kMaxRadarHostiles)) {
            NearbyHostile h{};
            h.grid_x = grid->x;
            h.grid_y = grid->y;
            h.rarity = rarity;
            h.life_max = pool;
            if (world) {
                h.x = world->x;
                h.y = world->y;
                h.has_world = true;
            } else {
                h.x = (static_cast<float>(grid->x) + 0.5f) * kTileWorld;
                h.y = (static_cast<float>(grid->y) + 0.5f) * kTileWorld;
            }
            snap.hostiles.push_back(h);
        }
    });

    // The map holds exactly `size` nodes: fewer visited means the walk broke off.
    if (visited < snap.awake_count) {
        snap.incomplete = "entity walk stopped at " + std::to_string(visited) +
                          " of " + std::to_string(snap.awake_count);
    }

    if (map_pass) {
        const auto sleep_head =
            game.read<std::uintptr_t>(manager + off::kEntityMgrSleepMap);
        const auto sleep_size =
            game.read<std::uint64_t>(manager + off::kEntityMgrSleepSize);
        if (sleep_head && sleep_size && plausible_ptr(*sleep_head) &&
            *sleep_size <= static_cast<std::uint64_t>(kMaxSleep)) {
            walk_std_map(game, *sleep_head, kMaxSleep,
                         [&](const StdMapNode& node) {
                const auto entity = node.value;
                if (!plausible_ptr(entity) || entity == player.address ||
                    position_unset(game, entity)) {
                    return;
                }
                const auto id = read_entity_id(game, entity);
                if (cached_static(poi_class, id, entity)) {
                    note_seen(scan, game, entity);
                    return;
                }
                const auto grid = read_grid(game, entity);
                if (!grid || !grid_set(*grid)) {
                    return;
                }
                const auto handle = read_handle(game, entity);
                if (!handle) {
                    return;
                }
                note_seen(scan, game, handle->address);
                note_poi(game, snap, *handle, *grid, false, scan, poi_class);
                mark_not_monster(poi_class, id, handle->address);
            });
        }
    }

    snap.valid = true;
    if (scan != nullptr) {
        scan->complete = true;
    }
    return snap;
}

void ActivityTracker::reset() {
    last_ = {};
    logged_incomplete_.clear();
    next_ = {};
    map_next_ = {};
    walk_next_ = {};
    last_x_.reset();
    last_y_.reset();
    moving_ = false;
    walk_area_ = 0;
    walk_.reset();
    poi_cache_.clear();
    poi_class_.clear();
    logged_items_.clear();
    poi_area_ = 0;
}

void ActivityTracker::refresh_walk(
    const Game& game,
    const GameObjectHandle& player,
    std::uintptr_t session,
    std::chrono::steady_clock::time_point now) {
    const auto area = read_session_area(game, session);
    const auto min_walk = read_min_walk(game, player.address);
    if (area == 0 || !min_walk) {
        walk_.reset();
        walk_area_ = 0;
        return;
    }
    if (walk_ && area == walk_area_ && now < walk_next_) {
        return;
    }
    if (auto next = read_walk_map(game, area, *min_walk)) {
        walk_ = std::move(next);
        walk_area_ = area;
        walk_next_ = now + kWalkRefresh;
    } else if (area != walk_area_) {
        walk_.reset();
        walk_area_ = 0;
    }
}

void ActivityTracker::remember_pois(ActivitySnapshot& snap, const EntityScan* scan,
                                    std::uintptr_t area) {
    if (area != poi_area_) {
        poi_cache_.clear();
        poi_area_ = area;
    }
    if (scan != nullptr && scan->complete) {
        const std::unordered_set<std::int32_t> seen(scan->ids.begin(),
                                                    scan->ids.end());
        const std::unordered_set<std::int32_t> live(scan->poi_ids.begin(),
                                                    scan->poi_ids.end());
        std::erase_if(poi_cache_, [&](const MapPoi& poi) {
            return poi.entity_id != 0 && seen.contains(poi.entity_id) &&
                   !live.contains(poi.entity_id);
        });
        for (const auto& poi : snap.pois) {
            auto it = poi_cache_.end();
            if (poi.entity_id != 0) {
                it = std::find_if(poi_cache_.begin(), poi_cache_.end(),
                                  [&](const MapPoi& cached) {
                                      return cached.entity_id == poi.entity_id;
                                  });
            } else {
                it = std::find_if(
                    poi_cache_.begin(), poi_cache_.end(),
                    [&](const MapPoi& cached) {
                        return cached.entity_id == 0 &&
                               cached.kind == poi.kind &&
                               cached.grid_x == poi.grid_x &&
                               cached.grid_y == poi.grid_y;
                    });
            }
            if (it != poi_cache_.end()) {
                *it = poi;
                continue;
            }
            if (poi_cache_.size() >= static_cast<std::size_t>(kMaxCachedPois)) {
                continue;
            }
            poi_cache_.push_back(poi);
        }
    }
    snap.pois = poi_cache_;
}

ActivitySnapshot ActivityTracker::update(
    const Game& game,
    const GameObjectHandle& player,
    std::uintptr_t session,
    std::chrono::steady_clock::time_point now,
    int nearby_grid_range) {
    nearby_grid_range =
        std::clamp(nearby_grid_range, kNearbyGridRangeMin, kNearbyGridRangeMax);
    const auto area = read_session_area(game, session);
    if (area != poi_area_) {
        poi_class_.clear();
        poi_cache_.clear();
        logged_items_.clear();
        map_next_ = {};
    }
    const bool map_due = !last_.valid || area != poi_area_ || now >= map_next_;
    if (now < next_ && last_.valid && last_.nearby_range == nearby_grid_range &&
        !map_due) {
        last_.moving = moving_;
        // Hostiles keep their 80ms sample; the player's cell is read every
        // tick so movement skills see where a charge or blink has got to.
        if (const auto grid = read_grid(game, player.address);
            grid && grid_set(*grid)) {
            last_.grid_x = grid->x;
            last_.grid_y = grid->y;
        }
        refresh_walk(game, player, session, now);
        last_.walk = walk_;
        return last_;
    }
    if (now >= next_ || !last_.valid ||
        last_.nearby_range != nearby_grid_range) {
        next_ = now + kSampleInterval;
    }

    EntityScan scan;
    auto snap = read_activity(game, player, session, nearby_grid_range,
                              map_due ? &scan : nullptr, map_due,
                              map_due ? &poi_class_ : nullptr);
    if (!map_due) {
        snap.pois = last_.pois;
        snap.map_hostiles = last_.map_hostiles;
    }
    if (snap.valid && snap.has_pos) {
        if (last_x_ && last_y_) {
            const float dx = snap.x - *last_x_;
            const float dy = snap.y - *last_y_;
            moving_ = std::hypot(dx, dy) >= kMoveThreshold;
        } else {
            moving_ = false;
        }
        last_x_ = snap.x;
        last_y_ = snap.y;
    } else if (!snap.valid) {
        moving_ = false;
        last_x_.reset();
        last_y_.reset();
    }
    snap.moving = moving_;
    for (const auto& item : snap.ground_items) {
        if (item.id != 0 && logged_items_.insert(item.id).second) {
            dbg("loot: %s %s at (%d,%d) id %d %s", item_rarity_name(item.rarity),
                item.name.c_str(), item.grid_x, item.grid_y, item.id,
                item.path.c_str());
        }
    }
    if (snap.incomplete != logged_incomplete_) {
        logged_incomplete_ = snap.incomplete;
        dbg("activity: %s", snap.incomplete.empty()
                                ? "pass complete again"
                                : ("incomplete pass: " + snap.incomplete).c_str());
    }
    refresh_walk(game, player, session, now);
    snap.walk = walk_;
    if (map_due && snap.valid) {
        map_next_ = now + kMapInterval;
    }
    remember_pois(snap, map_due ? &scan : nullptr, area);
    last_ = std::move(snap);
    return last_;
}

}  // namespace poe
