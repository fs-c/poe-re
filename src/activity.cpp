#include "poe/activity.hpp"

#include "poe/offsets.hpp"

#include <cmath>
#include <cstdint>

namespace poe {
namespace {

constexpr int kMaxAwake = 4096;
constexpr float kMoveThreshold = 1.5f;
constexpr auto kSampleInterval = std::chrono::milliseconds(80);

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

bool is_nil_node(const Process& proc, std::uintptr_t node) {
    if (node == 0) {
        return true;
    }
    const auto is_nil = proc.read<std::uint8_t>(node + off::kTreeIsNil);
    return !is_nil || *is_nil != 0;
}

std::uintptr_t tree_left(const Process& proc, std::uintptr_t node) {
    const auto p = proc.read<std::uintptr_t>(node + off::kTreeLeft);
    return p ? *p : 0;
}

std::uintptr_t tree_right(const Process& proc, std::uintptr_t node) {
    const auto p = proc.read<std::uintptr_t>(node + off::kTreeRight);
    return p ? *p : 0;
}

std::uintptr_t tree_parent(const Process& proc, std::uintptr_t node) {
    const auto p = proc.read<std::uintptr_t>(node + off::kTreeParent);
    return p ? *p : 0;
}

std::uintptr_t tree_successor(const Process& proc, std::uintptr_t node) {
    const auto right = tree_right(proc, node);
    if (!is_nil_node(proc, right)) {
        auto cur = right;
        for (int i = 0; i < 64; ++i) {
            const auto left = tree_left(proc, cur);
            if (is_nil_node(proc, left)) {
                return cur;
            }
            cur = left;
        }
        return 0;
    }

    auto cur = node;
    auto parent = tree_parent(proc, cur);
    for (int i = 0; i < 64; ++i) {
        if (is_nil_node(proc, parent)) {
            return parent;
        }
        if (tree_right(proc, parent) != cur) {
            return parent;
        }
        cur = parent;
        parent = tree_parent(proc, cur);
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

std::optional<Grid> read_grid(const Process& proc, std::uintptr_t entity) {
    if (!plausible_ptr(entity)) {
        return std::nullopt;
    }
    const auto loc = proc.read<std::uintptr_t>(entity + off::kGameObjectLocation);
    if (!loc || !plausible_ptr(*loc)) {
        return std::nullopt;
    }
    return proc.read<Grid>(*loc + off::kLocationGridX);
}

std::optional<std::uint16_t> read_alliance(const Process& proc,
                                           std::uintptr_t entity) {
    const auto loc = proc.read<std::uintptr_t>(entity + off::kGameObjectLocation);
    if (!loc || !plausible_ptr(*loc)) {
        return std::nullopt;
    }
    return proc.read<std::uint16_t>(*loc + off::kLocationAlliance);
}

std::optional<Vec2> read_render_xy(const Process& proc,
                                   const GameObjectHandle& handle) {
    const auto render =
        get_component(proc, handle, proc.rva_to_va(off::kRenderTypeNameRva));
    if (!render || *render == 0) {
        return std::nullopt;
    }
    const auto xy = proc.read<Vec2>(*render + off::kRenderWorldXY);
    if (!xy || !std::isfinite(xy->x) || !std::isfinite(xy->y)) {
        return std::nullopt;
    }
    return xy;
}

bool has_component(const Process& proc,
                   const GameObjectHandle& handle,
                   std::uint64_t type_rva) {
    const auto c = get_component(proc, handle, proc.rva_to_va(type_rva));
    return c && *c != 0;
}

bool alive(const Process& proc, const GameObjectHandle& handle) {
    const auto life =
        get_component(proc, handle, proc.rva_to_va(off::kLifeTypeNameRva));
    if (!life || *life == 0) {
        return false;
    }
    const auto current = proc.read<std::int32_t>(
        *life + off::kLifePoolLife + off::kPoolCurrent);
    return current && *current > 0;
}

bool hostile_to(std::uint16_t a, std::uint16_t b) {
    return ((a ^ b) & 0x7FFF) != 0;
}

} // namespace

ActivitySnapshot read_activity(const Process& proc,
                               const GameObjectHandle& player,
                               std::uintptr_t session) {
    ActivitySnapshot snap{};
    if (player.address == 0 || session == 0) {
        return snap;
    }

    const auto area = proc.read<std::uintptr_t>(session + off::kSessionArea);
    if (!area || !plausible_ptr(*area)) {
        return snap;
    }

    const auto manager = *area + off::kAreaEntityManager;
    const auto head =
        proc.read<std::uintptr_t>(manager + off::kEntityMgrAwakeMap);
    const auto size =
        proc.read<std::uint64_t>(manager + off::kEntityMgrAwakeSize);
    if (!head || !size || !plausible_ptr(*head) || *size > kMaxAwake) {
        return snap;
    }
    snap.awake_count = static_cast<int>(*size);

    const auto pos = read_render_xy(proc, player);
    if (pos) {
        snap.has_pos = true;
        snap.x = pos->x;
        snap.y = pos->y;
    }

    const auto player_grid = read_grid(proc, player.address);
    const auto player_alliance = read_alliance(proc, player.address);
    if (player_grid && grid_set(*player_grid)) {
        snap.grid_x = player_grid->x;
        snap.grid_y = player_grid->y;
    }
    if (player_alliance) {
        snap.alliance = *player_alliance;
    }
    if (!player_grid || !grid_set(*player_grid) || !player_alliance) {
        snap.valid = true;
        return snap;
    }

    auto node = tree_left(proc, *head);
    for (int n = 0; n < kMaxAwake && node != 0 && node != *head &&
                    !is_nil_node(proc, node);
         ++n) {
        const auto entity_ptr =
            proc.read<std::uintptr_t>(node + off::kTreeHolderPtr);
        node = tree_successor(proc, node);
        if (!entity_ptr || !plausible_ptr(*entity_ptr) ||
            *entity_ptr == player.address) {
            continue;
        }
        ++snap.walked_count;
        auto handle = read_handle(proc, *entity_ptr);
        if (!handle) {
            continue;
        }
        ++snap.handle_count;
        const auto flags =
            proc.read<std::uint8_t>(handle->address + off::kGameObjectFlags);
        if (flags && (*flags & 1) != 0) {
            continue;
        }
        const auto grid = read_grid(proc, handle->address);
        if (!grid || !grid_set(*grid)) {
            continue;
        }
        const int dist = grid_dist_sq(*grid, *player_grid);
        if (snap.min_dist_sq < 0 || dist < snap.min_dist_sq) {
            snap.min_dist_sq = dist;
        }
        if (dist > kNearbyGridRange * kNearbyGridRange) {
            continue;
        }
        ++snap.nearby_count;
        if (!has_component(proc, *handle, off::kMonsterTypeNameRva)) {
            continue;
        }
        ++snap.monster_count;
        if (has_component(proc, *handle, off::kPetAiTypeNameRva) ||
            has_component(proc, *handle, off::kPlayerTypeNameRva)) {
            continue;
        }
        if (!alive(proc, *handle)) {
            continue;
        }
        const auto alliance = read_alliance(proc, handle->address);
        if (!alliance || !hostile_to(*alliance, *player_alliance)) {
            continue;
        }
        ++snap.enemy_count;
        snap.enemies_nearby = true;
        if (snap.hostiles.size() < static_cast<std::size_t>(kMaxRadarHostiles)) {
            NearbyHostile h{};
            h.grid_x = grid->x;
            h.grid_y = grid->y;
            if (const auto world = read_render_xy(proc, *handle)) {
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

    snap.valid = true;
    return snap;
}

void ActivityTracker::reset() {
    last_ = {};
    next_ = {};
    last_x_.reset();
    last_y_.reset();
    moving_ = false;
}

ActivitySnapshot ActivityTracker::update(
    const Process& proc,
    const GameObjectHandle& player,
    std::uintptr_t session,
    std::chrono::steady_clock::time_point now) {
    if (now < next_ && last_.valid) {
        last_.moving = moving_;
        return last_;
    }
    next_ = now + kSampleInterval;

    auto snap = read_activity(proc, player, session);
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
    last_ = snap;
    return snap;
}

} // namespace poe
