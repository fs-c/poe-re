#include "game/activity.hpp"

#include "game/buffs.hpp"
#include "game/log.hpp"
#include "game/offsets.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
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
// POIs that arrive with the instance are not a stream-radius sample.
constexpr auto kPoiStreamSettle = std::chrono::seconds(3);

#pragma pack(push, 1)
struct MapNode {
    std::uintptr_t left = 0;
    std::uintptr_t parent = 0;
    std::uintptr_t right = 0;
    std::uint8_t color = 0;
    std::uint8_t is_nil = 1;
    std::uint8_t pad[6]{};
    std::int32_t key_a = 0;
    std::int32_t key_b = 0;
    std::uintptr_t value = 0;
};
#pragma pack(pop)
static_assert(sizeof(MapNode) == 0x30);
static_assert(offsetof(MapNode, is_nil) == off::kTreeIsNil);
static_assert(offsetof(MapNode, value) == off::kTreeHolderPtr);

struct Grid {
    std::int32_t x = 0;
    std::int32_t y = 0;
};

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

bool plausible_ptr(std::uintptr_t p) {
    return p >= 0x10000 && (p >> 47) == 0 && (p & 7) == 0;
}

std::optional<MapNode> read_node(const Game& game, std::uintptr_t node) {
    if (!plausible_ptr(node)) {
        return std::nullopt;
    }
    return game.read<MapNode>(node);
}

bool node_nil(const MapNode& node) {
    return node.is_nil != 0;
}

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

std::uintptr_t tree_successor(const Game& game,
                              std::uintptr_t node,
                              const MapNode& cur) {
    if (const auto right = read_node(game, cur.right);
        right && !node_nil(*right)) {
        auto addr = cur.right;
        auto next = *right;
        for (int i = 0; i < 64; ++i) {
            const auto left = read_node(game, next.left);
            if (!left || node_nil(*left)) {
                return addr;
            }
            addr = next.left;
            next = *left;
        }
        return 0;
    }

    auto addr = node;
    auto next = cur;
    for (int i = 0; i < 64; ++i) {
        const auto parent = read_node(game, next.parent);
        if (!parent || node_nil(*parent)) {
            return next.parent;
        }
        if (parent->right != addr) {
            return next.parent;
        }
        addr = next.parent;
        next = *parent;
    }
    return 0;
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

std::optional<std::wstring> read_entity_path(const Game& game,
                                             std::uintptr_t entity) {
    const auto details = game.read<std::uintptr_t>(entity + off::kEntityDetails);
    if (!details || !plausible_ptr(*details)) {
        return std::nullopt;
    }
    return read_std_wstring(game, *details, off::kEntityDetailsPath,
                            off::kEntityDetailsPathSize,
                            off::kEntityDetailsPathCap, 192);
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
        if (poi_class != nullptr && entity_id != 0) {
        const auto it = poi_class->find(entity_id);
        if (it != poi_class->end() && it->second.address == handle.address &&
            !it->second.is_poi && it->second.not_monster) {
            return;
        }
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

std::optional<Vec2> read_render_xy(const Game& game,
                                   const GameObjectHandle& handle) {
    const auto render =
        get_component(game, handle, Component::Render);
    if (!render || *render == 0) {
        return std::nullopt;
    }
    const auto xy = game.read<Vec2>(*render + off::kRenderWorldXY);
    if (!xy || !std::isfinite(xy->x) || !std::isfinite(xy->y)) {
        return std::nullopt;
    }
    return xy;
}

bool life_alive(const Game& game, std::uintptr_t life) {
    if (life == 0) {
        return false;
    }
    const auto current =
        game.read<std::int32_t>(life + off::kLifePoolLife + off::kPoolCurrent);
    return current && *current > 0;
}

// Same VitalPool max fields as the player life reader. Energy shield is part
// of the pool so an energy-shield boss still counts as heavy.
std::int32_t life_pool_max(const Game& game, std::uintptr_t life) {
    if (life == 0) {
        return 0;
    }
    const auto life_max =
        game.read<std::int32_t>(life + off::kLifePoolLife + off::kPoolMax);
    const auto es_max =
        game.read<std::int32_t>(life + off::kLifePoolEs + off::kPoolMax);
    std::int64_t sum = 0;
    if (life_max && *life_max > 0) {
        sum += *life_max;
    }
    if (es_max && *es_max > 0) {
        sum += *es_max;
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

// In-range living hostiles that failed attackable(), plus rares and uniques.
// +48 is 24 bytes at Targetable+0x48, so +0x50 is byte 8 and +0x5A is byte 18.
struct AttackProbe {
    std::int32_t id = 0;
    std::uint8_t rarity = 0;
    std::uint8_t flags = 0;
    bool has_tgt = false;
    bool ok = false;
    std::uint8_t raw[24]{};
};

void log_attack_probes(int enemies, int rejected, int no_tgt,
                       const AttackProbe* probes, int n) {
    static bool announced = false;
    if (!announced) {
        announced = true;
        dbg("activity diag");
    }
    const auto now = std::chrono::steady_clock::now();
    static auto next = std::chrono::steady_clock::time_point{};
    static int last_enemies = -1;
    static int last_rejected = -1;
    static int last_no_tgt = -1;
    const bool changed = enemies != last_enemies || rejected != last_rejected ||
                         no_tgt != last_no_tgt;
    const bool due = now >= next;
    const bool interesting = enemies > 0 || rejected > 0;
    if (!changed && !(due && interesting)) {
        return;
    }
    last_enemies = enemies;
    last_rejected = rejected;
    last_no_tgt = no_tgt;
    next = now + std::chrono::seconds(2);
    dbg("activity enemies=%d rejected=%d no_tgt=%d", enemies, rejected, no_tgt);
    for (int i = 0; i < n; ++i) {
        const auto& p = probes[i];
        char hex[49];
        for (int b = 0; b < 24; ++b) {
            std::snprintf(hex + b * 2, 3, "%02x", p.raw[b]);
        }
        const unsigned plus50 = p.has_tgt ? p.raw[8] : 0;
        const unsigned plus5a = p.has_tgt ? p.raw[0x12] : 0;
        dbg("activity id=%d r=%u ok=%d tgt=%d flags=%02x +50=%02x +5a=%02x +48=%s",
            p.id, static_cast<unsigned>(p.rarity), p.ok ? 1 : 0, p.has_tgt ? 1 : 0,
            p.flags, plus50, plus5a, hex);
    }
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
        d.buff = b.address;
        d.source_id = b.source_id;
        rare.debuffs.push_back(std::move(d));
    }
}

std::shared_ptr<const WalkMap> read_walk_map(const Game& game,
                                              std::uintptr_t area) {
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
    map->packed.resize(static_cast<std::size_t>(need));
    if (!game.read(*begin, map->packed.data(), map->packed.size())) {
        return {};
    }
    map->valid = true;
    return map;
}

}  // namespace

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
    if (player.address == 0 || session == 0) {
        return snap;
    }

    const auto area_off = session_area_offset();
    if (area_off == 0) {
        return snap;
    }
    const auto area = game.read<std::uintptr_t>(session + area_off);
    if (!area || !plausible_ptr(*area)) {
        return snap;
    }

    const auto manager = *area + off::kAreaEntityManager;
    const auto head =
        game.read<std::uintptr_t>(manager + off::kEntityMgrAwakeMap);
    const auto size =
        game.read<std::uint64_t>(manager + off::kEntityMgrAwakeSize);
    if (!head || !size || !plausible_ptr(*head) || *size > kMaxAwake) {
        return snap;
    }
    snap.awake_count = static_cast<int>(*size);

    const auto pos = read_render_xy(game, player);
    if (pos) {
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
    if (const auto id =
            game.read<std::int32_t>(player.game_object + off::kGameObjectId)) {
        snap.player_id = *id;
    }
    if (!player_grid || !grid_set(*player_grid) || !player_alliance) {
        snap.valid = true;
        return snap;
    }

    std::array<AttackProbe, 12> probes{};
    int probe_n = 0;
    int rejected = 0;
    int no_tgt = 0;

    const auto head_node = read_node(game, *head);
    auto node_addr = head_node ? head_node->left : 0;
    auto node = read_node(game, node_addr);
    for (int n = 0; n < kMaxAwake && node && node_addr != 0 &&
                    node_addr != *head && !node_nil(*node);
         ++n) {
        const auto entity = node->value;
        const auto next = tree_successor(game, node_addr, *node);
        node_addr = next;
        node = read_node(game, next);
        if (!plausible_ptr(entity) || entity == player.address) {
            continue;
        }
        ++snap.walked_count;
        const auto flags =
            game.read<std::uint8_t>(entity + off::kGameObjectFlags);
        if (flags && (*flags & 1) != 0) {
            continue;
        }
        const auto grid = read_grid(game, entity);
        if (!grid || !grid_set(*grid)) {
            continue;
        }
        const int dist = grid_dist_sq(*grid, *player_grid);
        if (snap.min_dist_sq < 0 || dist < snap.min_dist_sq) {
            snap.min_dist_sq = dist;
        }
        const bool in_range = dist <= nearby_grid_range * nearby_grid_range;
        if (in_range) {
            ++snap.nearby_count;
        }
        if (!map_pass && !in_range) {
            continue;
        }
        if (map_pass && !in_range) {
            if (const auto id =
                    game.read<std::int32_t>(entity + off::kGameObjectId);
                id && cached_static(poi_class, *id, entity)) {
                note_seen(scan, game, entity);
                continue;
            }
        }
        auto handle = read_handle(game, entity);
        if (!handle) {
            continue;
        }
        ++snap.handle_count;
        if (map_pass) {
            note_seen(scan, game, handle->address);
            note_poi(game, snap, *handle, *grid, true, scan, poi_class);
        }
        const auto comps = read_components(game, *handle);
        if (comps.get(Component::Monster) == 0) {
            if (map_pass) {
                if (const auto id = game.read<std::int32_t>(
                        handle->address + off::kGameObjectId)) {
                    mark_not_monster(poi_class, *id, handle->address);
                }
            }
            continue;
        }
        ++snap.monster_count;
        if (comps.get(Component::PetAi) != 0 ||
            comps.get(Component::Player) != 0) {
            continue;
        }
        const auto life = comps.get(Component::Life);
        if (!life_alive(game, life)) {
            continue;
        }
        const auto pool = life_pool_max(game, life);
        const auto alliance = read_alliance(game, handle->address);
        if (!alliance || !hostile_to(*alliance, *player_alliance)) {
            continue;
        }
        const auto tgt = comps.get(Component::Targetable);
        const bool ok = attackable(game, tgt);
        const auto rarity =
            rarity_at(game, comps.get(Component::ObjectMagicProperties));
        if (in_range) {
            if (!ok) {
                ++rejected;
            }
            if (tgt == 0) {
                ++no_tgt;
            }
            if ((!ok || rarity >= kRarityRare) &&
                probe_n < static_cast<int>(probes.size())) {
                auto& p = probes[static_cast<std::size_t>(probe_n++)];
                p.rarity = rarity;
                p.has_tgt = tgt != 0;
                p.ok = ok;
                if (const auto id = game.read<std::int32_t>(
                        handle->game_object + off::kGameObjectId)) {
                    p.id = *id;
                }
                if (const auto flag = game.read<std::uint8_t>(
                        handle->address + off::kGameObjectFlags)) {
                    p.flags = *flag;
                }
                if (tgt != 0) {
                    game.read(tgt + 0x48, p.raw, sizeof(p.raw));
                }
            }
        }
        if (!ok) {
            continue;
        }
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
        if (!in_range) {
            continue;
        }
        ++snap.enemy_count;
        snap.enemies_nearby = true;
        if (rarity == kRarityUnique) {
            ++snap.unique_count;
        } else if (rarity == kRarityRare) {
            ++snap.rare_count;
        }
        const auto render = comps.get(Component::Render);
        if (rarity >= kRarityRare &&
            snap.rares.size() < static_cast<std::size_t>(kMaxNearbyRares)) {
            NearbyRare rare{};
            rare.rarity = rarity;
            rare.grid_x = grid->x;
            rare.grid_y = grid->y;
            if (const auto id = game.read<std::int32_t>(handle->game_object +
                                                        off::kGameObjectId)) {
                rare.entity_id = *id;
            }
            if (const auto world = render_xy_at(game, render)) {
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
            if (const auto world = render_xy_at(game, render)) {
                h.x = world->x;
                h.y = world->y;
                h.has_world = true;
            } else {
                h.x = (static_cast<float>(grid->x) + 0.5f) * kTileWorld;
                h.y = (static_cast<float>(grid->y) + 0.5f) * kTileWorld;
            }
            snap.hostiles.push_back(h);
        }
    }

    if (map_pass) {
        const auto sleep_head =
            game.read<std::uintptr_t>(manager + off::kEntityMgrSleepMap);
        const auto sleep_size =
            game.read<std::uint64_t>(manager + off::kEntityMgrSleepSize);
        if (sleep_head && sleep_size && plausible_ptr(*sleep_head) &&
            *sleep_size <= static_cast<std::uint64_t>(kMaxSleep)) {
            if (scan != nullptr) {
                scan->sleep_seen = true;
            }
            if (*sleep_size > 0) {
                const auto sleep_head_node = read_node(game, *sleep_head);
                auto sleep_addr = sleep_head_node ? sleep_head_node->left : 0;
                auto sleep_node = read_node(game, sleep_addr);
                for (int n = 0;
                     n < kMaxSleep && sleep_node && sleep_addr != 0 &&
                     sleep_addr != *sleep_head && !node_nil(*sleep_node);
                     ++n) {
                    const auto entity = sleep_node->value;
                    const auto next =
                        tree_successor(game, sleep_addr, *sleep_node);
                    sleep_addr = next;
                    sleep_node = read_node(game, next);
                    if (!plausible_ptr(entity) || entity == player.address) {
                        continue;
                    }
                    const auto flags = game.read<std::uint8_t>(
                        entity + off::kGameObjectFlags);
                    if (flags && (*flags & 1) != 0) {
                        continue;
                    }
                    if (const auto id = game.read<std::int32_t>(
                            entity + off::kGameObjectId);
                        id && cached_static(poi_class, *id, entity)) {
                        note_seen(scan, game, entity);
                        continue;
                    }
                    const auto grid = read_grid(game, entity);
                    if (!grid || !grid_set(*grid)) {
                        continue;
                    }
                    auto handle = read_handle(game, entity);
                    if (!handle) {
                        continue;
                    }
                    note_seen(scan, game, handle->address);
                    note_poi(game, snap, *handle, *grid, false, scan,
                             poi_class);
                    if (const auto id = game.read<std::int32_t>(
                            handle->address + off::kGameObjectId)) {
                        mark_not_monster(poi_class, *id, handle->address);
                    }
                }
            }
        }
    }

    log_attack_probes(snap.enemy_count, rejected, no_tgt, probes.data(), probe_n);

    snap.valid = true;
    if (scan != nullptr) {
        scan->complete = true;
    }
    return snap;
}

void ActivityTracker::reset() {
    last_ = {};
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
    poi_area_ = 0;
    poi_settle_until_ = {};
    poi_measuring_ = false;
    poi_stream_max_ = -1;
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

void ActivityTracker::refresh_walk(
    const Game& game,
    std::uintptr_t session,
    std::chrono::steady_clock::time_point now) {
    const auto area = read_session_area(game, session);
    if (area == 0) {
        walk_.reset();
        walk_area_ = 0;
        return;
    }
    if (walk_ && area == walk_area_ && now < walk_next_) {
        return;
    }
    if (auto next = read_walk_map(game, area)) {
        walk_ = std::move(next);
        walk_area_ = area;
        walk_next_ = now + kWalkRefresh;
    } else if (area != walk_area_) {
        walk_.reset();
        walk_area_ = 0;
    }
}

namespace {

const char* poi_kind_name(MapPoiKind kind) {
    switch (kind) {
    case MapPoiKind::Exit:
        return "exit";
    case MapPoiKind::Strongbox:
        return "strongbox";
    case MapPoiKind::Shrine:
        return "shrine";
    case MapPoiKind::Stash:
        return "stash";
    case MapPoiKind::Boss:
        return "boss";
    case MapPoiKind::Essence:
        return "essence";
    case MapPoiKind::Breach:
        return "breach";
    case MapPoiKind::Harvest:
        return "harvest";
    case MapPoiKind::Expedition:
        return "expedition";
    case MapPoiKind::Ritual:
        return "ritual";
    case MapPoiKind::Legion:
        return "legion";
    case MapPoiKind::Blight:
        return "blight";
    case MapPoiKind::Abyss:
        return "abyss";
    case MapPoiKind::Delirium:
        return "delirium";
    case MapPoiKind::Incursion:
        return "incursion";
    case MapPoiKind::Heist:
        return "heist";
    }
    return "poi";
}

int grid_dist(std::int32_t ax, std::int32_t ay, std::int32_t bx,
              std::int32_t by) {
    const auto dx = static_cast<long long>(ax) - bx;
    const auto dy = static_cast<long long>(ay) - by;
    return static_cast<int>(std::lround(
        std::sqrt(static_cast<double>(dx * dx + dy * dy))));
}

int grid_cheb(std::int32_t ax, std::int32_t ay, std::int32_t bx,
              std::int32_t by) {
    return (std::max)(std::abs(ax - bx), std::abs(ay - by));
}

}  // namespace

void ActivityTracker::remember_pois(
    ActivitySnapshot& snap,
    const EntityScan* scan,
    std::uintptr_t area,
    std::chrono::steady_clock::time_point now) {
    if (area != poi_area_) {
        poi_cache_.clear();
        poi_area_ = area;
        poi_measuring_ = false;
        poi_stream_max_ = -1;
        poi_settle_until_ = now + kPoiStreamSettle;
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
        const bool sample = poi_measuring_ && scan->sleep_seen && snap.valid;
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
                const int shift =
                    grid_cheb(it->grid_x, it->grid_y, poi.grid_x, poi.grid_y);
                const auto was_x = it->grid_x;
                const auto was_y = it->grid_y;
                *it = poi;
                if (shift > 2 && snap.valid) {
                    dbg("poi stream %s move dist=%d cheb=%d poi=%d,%d "
                        "was=%d,%d you=%d,%d id=%d",
                        poi_kind_name(poi.kind),
                        grid_dist(poi.grid_x, poi.grid_y, snap.grid_x,
                                  snap.grid_y),
                        grid_cheb(poi.grid_x, poi.grid_y, snap.grid_x,
                                  snap.grid_y),
                        poi.grid_x, poi.grid_y, was_x, was_y, snap.grid_x,
                        snap.grid_y, poi.entity_id);
                }
                continue;
            }
            if (poi_cache_.size() >= static_cast<std::size_t>(kMaxCachedPois)) {
                continue;
            }
            poi_cache_.push_back(poi);
            if (!snap.valid) {
                continue;
            }
            const int dist = grid_dist(poi.grid_x, poi.grid_y, snap.grid_x,
                                       snap.grid_y);
            const int cheb = grid_cheb(poi.grid_x, poi.grid_y, snap.grid_x,
                                       snap.grid_y);
            if (!sample) {
                dbg("poi stream %s present dist=%d cheb=%d poi=%d,%d "
                    "you=%d,%d id=%d",
                    poi_kind_name(poi.kind), dist, cheb, poi.grid_x, poi.grid_y,
                    snap.grid_x, snap.grid_y, poi.entity_id);
                continue;
            }
            if (dist > poi_stream_max_) {
                poi_stream_max_ = dist;
            }
            dbg("poi stream %s dist=%d cheb=%d max=%d poi=%d,%d you=%d,%d id=%d",
                poi_kind_name(poi.kind), dist, cheb, poi_stream_max_,
                poi.grid_x, poi.grid_y, snap.grid_x, snap.grid_y,
                poi.entity_id);
        }
        if (!poi_measuring_ && now >= poi_settle_until_ && scan->sleep_seen) {
            poi_measuring_ = true;
            dbg("poi stream baseline n=%d",
                static_cast<int>(poi_cache_.size()));
        }
    }
    snap.pois = poi_cache_;
    snap.poi_stream_max = poi_stream_max_;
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
        map_next_ = {};
    }
    const bool map_due = !last_.valid || area != poi_area_ || now >= map_next_;
    if (now < next_ && last_.valid && last_.nearby_range == nearby_grid_range &&
        !map_due) {
        last_.moving = moving_;
        refresh_walk(game, session, now);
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
    refresh_walk(game, session, now);
    snap.walk = walk_;
    if (map_due && snap.valid) {
        map_next_ = now + kMapInterval;
    }
    remember_pois(snap, map_due ? &scan : nullptr, area, now);
    last_ = std::move(snap);
    return last_;
}

}  // namespace poe
