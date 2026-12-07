#include "game/activity.hpp"
#include "sim/beliefs.hpp"
#include "game/item.hpp"

#include "game/buffs.hpp"
#include "base/log.hpp"
#include "game/offsets.hpp"
#include "game/std_map.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>

namespace poe {
namespace {

constexpr int kMaxAwake = 4096;
constexpr int kMaxSleep = 16384;
constexpr std::size_t kMaxMonsters = 256;
constexpr std::size_t kMaxGroundItems = 256;
// Ground items remembered for the area; the furthest are forgotten first.
constexpr std::size_t kMaxItems = 2048;
constexpr std::size_t kMaxPois = 4096;
// Within this (square_dist) an entity is in the awake list: they go to sleep
// from about sim::belief::kAwakeRange.
constexpr int kSureAwake = sim::belief::kAwakeRange - 25;
// Location cells: the widest rect a door is believed to rewrite.
constexpr int kMaxDoorSize = 256;
constexpr auto kScanInterval = std::chrono::milliseconds(80);
constexpr auto kMapInterval = std::chrono::milliseconds(1000);
constexpr auto kWalkInterval = std::chrono::milliseconds(5000);

static_assert(off::kLocationGridY == off::kLocationGridX + 4);

bool has(std::wstring_view path, std::wstring_view needle) {
    return path.find(needle) != std::wstring_view::npos;
}

constexpr std::wstring_view kChestsDir = L"Metadata/Chests/";

// A path below Metadata/Chests/: league chests by their folder, the rest plain
// chests (barrels, crates and pots too).
MapPoiKind classify_chest(std::wstring_view rest) {
    if (has(rest, L"StrongBox")) {
        return MapPoiKind::Strongbox;
    }
    if (rest.starts_with(L"LeagueHeist/")) {
        return MapPoiKind::Heist;
    }
    return MapPoiKind::Chest;
}

// What the path alone tells: chests and bosses. Everything else is known by
// its minimap icon (classify_icon).
std::optional<MapPoiKind> classify_path(std::wstring_view path) {
    if (path.empty() || has(path, L"/Effects/")) {
        return std::nullopt;
    }
    if (path.starts_with(kChestsDir)) {
        return classify_chest(path.substr(kChestsDir.size()));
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
    }
    return std::nullopt;
}

// A MinimapIcons.dat id as a POI; nullopt for the icons of players, allies,
// loot filter marks and map arrows, and for an id that could not be read. Any
// other icon not named here is League.
std::optional<MapPoiKind> classify_icon(std::string_view icon) {
    using K = MapPoiKind;
    if (icon.empty() || icon.starts_with("LootFilter") || icon.ends_with("MapArrowL") ||
        icon.ends_with("MapArrowR") || icon == "PCMapArrow") {
        return std::nullopt;
    }
    static constexpr std::pair<std::string_view, std::optional<MapPoiKind>> kIcons[] = {
        {"MyPlayer", std::nullopt},  {"PartyMember", std::nullopt},
        {"PartyLeader", std::nullopt}, {"OtherPlayer", std::nullopt},
        {"MissionAlly", std::nullopt}, {"Entrance", K::Exit},
        {"EntrancePortal", K::Portal}, {"Portal", K::Portal},
        {"VaalSideArea", K::Exit},    {"Labyrinth", K::Exit},
        {"Waypoint", K::Waypoint},    {"YellowWaypoint", K::Waypoint},
        {"DelveWaypoint", K::Waypoint}, {"Shrine", K::Shrine},
        {"StashPlayer", K::Stash},    {"StashGuild", K::Stash},
        {"Strongbox", K::Strongbox},  {"Essence", K::Essence},
        {"HeistSumgglersCache", K::Heist}, {"NPC", K::Npc},
        {"QuestObject", K::Quest},    {"QuestItem", K::Quest},
        {"StoryGlyph", K::Lore},
    };
    for (const auto& [name, kind] : kIcons) {
        if (icon == name) {
            return kind;
        }
    }
    return MapPoiKind::League;
}

// The MinimapIcons.dat id of the icon, empty when it cannot be read.
std::string icon_id(const Game& game, std::uintptr_t minimap_icon) {
    const auto row = game.read<std::uintptr_t>(minimap_icon + off::kMinimapIconRow);
    // A MinimapIcons.dat row is 4-aligned at best, its id string 2-aligned:
    // neither is a plausible_ptr.
    const auto id = row && *row != 0 ? game.read<std::uintptr_t>(*row) : std::nullopt;
    return id && *id != 0 ? game.read_dat_string(*id) : std::string{};
}

std::uintptr_t location(const Game& game, std::uintptr_t entity) {
    const auto loc = game.read<std::uintptr_t>(entity + off::kGameObjectLocation);
    return loc && plausible_ptr(*loc) ? *loc : 0;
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

std::shared_ptr<WalkMap> read_walk_map(const Game& game, std::uintptr_t area,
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

std::uintptr_t read_session_area(const Game& game, std::uintptr_t session) {
    const auto area = session != 0
                          ? game.read<std::uintptr_t>(session + session_area_offset())
                          : std::nullopt;
    return area && plausible_ptr(*area) ? *area : 0;
}

void ActivityTracker::reset() {
    *this = ActivityTracker{};
}

bool ActivityTracker::read_door(const Game& game, std::int32_t id, GridPoint at,
                                std::uintptr_t blockage) {
    const auto closed = game.read<std::uint8_t>(blockage + off::kBlockageClosed);
    if (!closed) {
        return false;
    }
    if (const auto known = doors_.find(id); known != doors_.end()) {
        known->second.closed = *closed != 0;
        return true;
    }
    struct Rect {
        std::int32_t x0, y0, x1, y1;
    };
    const auto rect = game.read<Rect>(blockage + off::kBlockageRect);
    const auto begin = game.read<std::uintptr_t>(blockage + off::kBlockageOpenBegin);
    const auto end = game.read<std::uintptr_t>(blockage + off::kBlockageOpenEnd);
    if (!rect || !begin || !end || rect->x1 <= rect->x0 || rect->y1 <= rect->y0 ||
        rect->x1 - rect->x0 > kMaxDoorSize || rect->y1 - rect->y0 > kMaxDoorSize ||
        !plausible_ptr(*begin)) {
        dbg("door #%d at %d,%d: rect or cells unreadable", id, at.x, at.y);
        return false;
    }
    Door door;
    door.id = id;
    door.at = at;
    door.x0 = rect->x0;
    door.y0 = rect->y0;
    door.x1 = rect->x1;
    door.y1 = rect->y1;
    door.closed = *closed != 0;
    // Layer 0, then layer 1 (not used).
    const auto layer = static_cast<std::size_t>(door.row_bytes()) *
                       static_cast<std::size_t>(door.y1 - door.y0);
    if (*end < *begin || *end - *begin != 2 * layer) {
        dbg("door #%d at %d,%d: %llu bytes of cells, expected %zu", id, at.x, at.y,
            static_cast<unsigned long long>(*end - *begin), 2 * layer);
        return false;
    }
    auto cells = std::make_shared<std::vector<std::uint8_t>>(layer);
    if (!game.read(*begin, cells->data(), cells->size())) {
        return false;
    }
    door.passage = std::move(cells);
    dbg("door #%d at %d,%d: %d,%d..%d,%d, %s", id, at.x, at.y, door.x0, door.y0,
        door.x1, door.y1, door.closed ? "closed" : "open");
    doors_[id] = std::move(door);
    doors_found_ = true;
    return true;
}

const ActivityTracker::Kind* ActivityTracker::classify(const Game& game,
                                                       std::uintptr_t entity,
                                                       std::int32_t id, GridPoint at) {
    const auto add_poi = [&](MapPoiKind kind) {
        if (pois_.size() < kMaxPois || pois_.contains(id)) {
            pois_[id] = {id, at, kind, {}};
        }
    };
    auto it = kinds_.find(id);
    if (it == kinds_.end() || it->second.address != entity) {
        // New, or the id names another entity now.
        it = kinds_.insert_or_assign(id, Kind{entity}).first;
        pois_.erase(id);
        doors_.erase(id);
        items_.erase(id);
    }
    if (!it->second.path_read) {
        if (const auto path = read_entity_path(game, entity)) {
            it->second.path_read = true;
            if (const auto kind = classify_path(*path)) {
                add_poi(*kind);
                if (activatable(*kind)) {
                    dbg("poi: #%d at %d,%d %ls", id, at.x, at.y, path->c_str());
                }
            }
        }
    }
    // A POI is where its entity is now (a boss walks).
    if (const auto poi = pois_.find(id); poi != pois_.end()) {
        poi->second.at = at;
    }
    Kind& kind = it->second;
    if (!kind.components_read) {
        const auto handle = read_handle(game, entity);
        if (!handle) {
            return nullptr;
        }
        const auto comps = read_components(game, *handle);
        if (!comps.read) {
            return nullptr;
        }
        const auto blockage = comps.get(Component::TriggerableBlockage);
        if (blockage != 0 && !read_door(game, id, at, blockage)) {
            return nullptr;  // tried again on the next pass
        }
        kind.components_read = true;
        kind.handle = *handle;
        kind.comps = comps;
        kind.scenery = comps.get(Component::Monster) == 0 &&
                       comps.get(Component::WorldItem) == 0 && blockage == 0;
        // The icon names what the path does not; a chest or boss keeps its
        // kind (a quest chest is still opened like a chest).
        if (const auto icon = kind.comps.get(Component::MinimapIcon); icon != 0) {
            std::string name = icon_id(game, icon);
            const auto by_icon = classify_icon(name);
            if (!pois_.contains(id) && by_icon) {
                add_poi(*by_icon);
            }
            if (const auto poi = pois_.find(id); poi != pois_.end()) {
                poi->second.icon = std::move(name);
            }
        }
    }
    return &kind;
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
    std::unordered_set<std::int32_t> seen_items;
    std::vector<Monster> sleeping;
    // One entity of the awake list, or (map pass) of the sleep list.
    const auto visit = [&](std::uintptr_t entity, bool awake) {
        if (!plausible_ptr(entity) || entity == player.address) {
            return;
        }
        const auto at = read_cell(game, entity);
        if (!at) {
            return;
        }
        const auto id = entity_id(game, entity);
        const Kind* kind = id != 0 ? classify(game, entity, id, *at) : nullptr;
        if (kind == nullptr || kind->scenery) {
            return;
        }
        const auto& comps = kind->comps;
        if (const auto blockage = comps.get(Component::TriggerableBlockage)) {
            read_door(game, id, *at, blockage);
            return;
        }
        if (const auto world_item = comps.get(Component::WorldItem)) {
            if (seen_items.size() < kMaxGroundItems) {
                if (auto item = read_ground_item(game, world_item)) {
                    item->id = id;
                    item->at = *at;
                    seen_items.insert(id);
                    items_[id] = std::move(*item);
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
            !attackable(game, comps.get(Component::Targetable)) ||
            (comps.get(Component::Buffs) != 0 &&
             has_buff(game, comps.get(Component::Buffs), off::kBuffIdHiddenMonster)
                 .value_or(true))) {
            return;
        }
        auto& out = awake ? snap.monsters : sleeping;
        if (out.size() >= kMaxMonsters) {
            return;
        }
        Monster m;
        m.id = id;
        m.at = *at;
        m.asleep = !awake;
        m.rarity = rarity_at(game, comps.get(Component::ObjectMagicProperties));
        m.life = life_pool(game, life, off::kPoolCurrent);
        m.life_max = life_pool(game, life, off::kPoolMax);
        if (m.rarity >= kRarityRare && snap.in_near_range(m)) {
            read_debuffs(game, kind->handle, m);
        }
        out.push_back(std::move(m));
    };
    int visited = 0;
    walk_std_map(game, *head, kMaxAwake, [&](const StdMapNode& node) {
        ++visited;
        visit(node.value, true);
    });
    // The map holds exactly `size` nodes: fewer visited means the walk broke off.
    if (visited < snap.awake) {
        snap.incomplete = "entity walk stopped at " + std::to_string(visited) +
                          " of " + std::to_string(snap.awake);
    }
    bool slept = false;  // the sleep list was read whole
    if (map_pass) {
        const auto sleep_head = game.read<std::uintptr_t>(manager + off::kEntityMgrSleepMap);
        const auto sleep_size = game.read<std::uint64_t>(manager + off::kEntityMgrSleepSize);
        if (sleep_head && sleep_size && plausible_ptr(*sleep_head) &&
            *sleep_size <= static_cast<std::uint64_t>(kMaxSleep)) {
            std::uint64_t sleep_visited = 0;
            walk_std_map(game, *sleep_head, kMaxSleep, [&](const StdMapNode& node) {
                ++sleep_visited;
                visit(node.value, false);
            });
            slept = sleep_visited == *sleep_size;
        }
        sleeping_ = std::move(sleeping);
    }
    // The sleeping ones, unless awake since.
    std::unordered_set<std::int32_t> awake_ids;
    for (const auto& m : snap.monsters) {
        awake_ids.insert(m.id);
    }
    for (const auto& m : sleeping_) {
        if (!awake_ids.contains(m.id)) {
            snap.monsters.push_back(m);
        }
    }
    // An item not read this pass is gone where the lists read would have had
    // it: within kSureAwake on a complete pass, anywhere the client knows of
    // once the sleep list was read too. Further out it is as last seen.
    for (auto it = items_.begin(); it != items_.end();) {
        const int d = square_dist(it->second.at, snap.pos);
        const bool gone = !seen_items.contains(it->first) && snap.incomplete.empty() &&
                          (d <= kSureAwake || (slept && d <= sim::belief::kKnownRange));
        it = gone ? items_.erase(it) : std::next(it);
    }
    while (items_.size() > kMaxItems) {
        items_.erase(std::max_element(items_.begin(), items_.end(), [&](const auto& a,
                                                                        const auto& b) {
            return dist_sq(a.second.at, snap.pos) < dist_sq(b.second.at, snap.pos);
        }));
    }
    for (const auto& [id, item] : items_) {
        snap.ground_items.push_back(item);
    }
    snap.doors.clear();
    for (const auto& [id, door] : doors_) {
        snap.doors.push_back(door);
    }
    // The POIs, with their state as of this pass.
    refresh_pois(game, map_pass);
    snap.pois.clear();
    for (const auto& [id, poi] : pois_) {
        snap.pois.push_back(poi);
    }
    return true;
}

void ActivityTracker::refresh_pois(const Game& game, bool map_pass) {
    for (auto it = pois_.begin(); it != pois_.end();) {
        auto& [id, poi] = *it;
        if (!map_pass && square_dist(poi.at, snap_.pos) > sim::belief::kAwakeRange) {
            ++it;
            continue;
        }
        const auto kind = kinds_.find(id);
        // The entity is gone (broken, freed): the slot names another one by
        // now. An activatable POI is learned again if it is still in the
        // lists; the others are remembered as last read.
        if (kind == kinds_.end() || entity_id(game, kind->second.address) != id) {
            if (!activatable(poi.kind)) {
                ++it;
                continue;
            }
            if (kind != kinds_.end()) {
                kinds_.erase(kind);
            }
            it = pois_.erase(it);
            continue;
        }
        ++it;
        if (!kind->second.components_read) {
            continue;
        }
        const auto& comps = kind->second.comps;
        const auto read_u8 = [&](Component type, std::uint32_t offset) {
            const auto base = comps.get(type);
            return base != 0 ? game.read<std::uint8_t>(base + offset) : std::nullopt;
        };
        if (const auto hidden = read_u8(Component::MinimapIcon, off::kMinimapIconHidden)) {
            poi.hidden = *hidden != 0;
        }
        if (!activatable(poi.kind)) {
            continue;
        }
        const auto on = read_u8(Component::Targetable, off::kTargetableIsTargetable);
        if (!on) {
            continue;
        }
        if (poi.kind == MapPoiKind::Essence) {
            const auto progress = read_u8(Component::Transitionable, off::kTransitionableState);
            if (!progress) {
                continue;
            }
            poi.progress = *progress;
        } else if (poi.kind != MapPoiKind::Shrine) {
            const auto opened = read_u8(Component::Chest, off::kChestOpened);
            const auto encounter = read_u8(Component::Chest, off::kChestEncounter);
            if (!opened || !encounter) {
                continue;
            }
            poi.opened = *opened != 0;
            poi.encounter = *encounter != 0;
        }
        poi.targetable = *on != 0;
    }
}

void ActivityTracker::refresh_walk(const Game& game, const GameObjectHandle& player,
                                   std::uintptr_t area,
                                   std::chrono::steady_clock::time_point now) {
    if (snap_.walk && now < next_walk_ && !doors_found_) {
        return;
    }
    const auto min_walk = read_min_walk(game, player.address);
    auto walk = min_walk ? read_walk_map(game, area, *min_walk) : nullptr;
    // Every closed door opened: a route may cross one, and opening it changes
    // nothing. (A door that opened since the last scan is added twice, which
    // can only widen the passage by a cell; the next scan sets it right.)
    if (walk) {
        for (const auto& [id, door] : doors_) {
            if (door.closed) {
                walk->open(door);
            }
        }
    }
    // A failed re-read keeps the last map of this area.
    if (walk || !snap_.walk) {
        snap_.walk = std::move(walk);
        doors_found_ = false;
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
    if (now >= next_scan_ || !snap_.valid) {
        scan_and_log(game, player, area, now);
    }
    // After the scan: it finds the doors the walk grid is read with.
    refresh_walk(game, player, area, now);
    return snap_;
}

void ActivityTracker::remember(std::uintptr_t area, const std::vector<GroundItem>& items,
                               const std::vector<MapPoi>& pois) {
    if (area != area_) {
        reset();
        area_ = area;
    }
    for (const auto& item : items) {
        items_.try_emplace(item.id, item);
        logged_items_.insert(item.id);
    }
    for (const auto& poi : pois) {
        pois_.try_emplace(poi.id, poi);
    }
}

void ActivityTracker::scan_and_log(const Game& game, const GameObjectHandle& player,
                                   std::uintptr_t area,
                                   std::chrono::steady_clock::time_point now) {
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
}

}  // namespace poe
