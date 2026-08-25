#pragma once

#include "poe/handle.hpp"
#include "poe/process.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

namespace poe {

// Grid radius used for "enemies nearby" and the debug radar.
// ~16 tiles ≈ 174 world units (tile is 10.869565).
inline constexpr int kNearbyGridRange = 16;
inline constexpr float kTileWorld = 10.869565f;
inline constexpr int kMaxRadarHostiles = 64;

struct NearbyHostile {
    float x = 0.0f;
    float y = 0.0f;
    std::int32_t grid_x = 0;
    std::int32_t grid_y = 0;
    bool has_world = false;
};

struct ActivitySnapshot {
    bool valid = false;
    bool has_pos = false;
    bool moving = false;
    bool enemies_nearby = false;
    int enemy_count = 0;
    int awake_count = 0;
    int walked_count = 0;
    int handle_count = 0;
    int nearby_count = 0;
    int monster_count = 0;
    int min_dist_sq = -1;
    std::int32_t grid_x = 0;
    std::int32_t grid_y = 0;
    std::uint16_t alliance = 0;
    float x = 0.0f;
    float y = 0.0f;
    std::vector<NearbyHostile> hostiles;

    [[nodiscard]] bool in_combat() const {
        return valid && moving && enemies_nearby;
    }
};

// One-shot: moving is always false (needs two samples ~100ms apart).
ActivitySnapshot read_activity(const Process& proc,
                               const GameObjectHandle& player,
                               std::uintptr_t session);

// Displacement across scanner ticks (~100ms). Standing still drops `moving`.
class ActivityTracker {
public:
    void reset();
    ActivitySnapshot update(const Process& proc,
                            const GameObjectHandle& player,
                            std::uintptr_t session,
                            std::chrono::steady_clock::time_point now);

private:
    ActivitySnapshot last_{};
    std::chrono::steady_clock::time_point next_{};
    std::optional<float> last_x_;
    std::optional<float> last_y_;
    bool moving_ = false;
};

} // namespace poe
