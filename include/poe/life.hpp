#pragma once

#include "poe/offsets.hpp"
#include "poe/pattern.hpp"
#include "poe/process.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace poe {

struct VitalPool {
    std::uintptr_t address = 0;
    std::uintptr_t vtable = 0;
    std::uintptr_t owner_life = 0;
    std::int32_t reserved_flat = 0;
    std::int32_t reserved_scale = 0;  // units of 1/10000 of max
    std::int32_t max = 0;
    std::int32_t current = 0;

    [[nodiscard]] bool looks_sane(std::int32_t max_cap) const {
        if (max < 0 || max > max_cap) {
            return false;
        }
        if (current < 0 || current > max + 5000) {
            return false;
        }
        return true;
    }

    // Matches GetVitalPoolDisplayedValue (0x1401F1590). This is the slice the
    // HUD paints as reserved overlay — not empty, but unavailable.
    [[nodiscard]] std::int32_t reserved() const {
        const float scaled = static_cast<float>(reserved_scale) *
                             static_cast<float>(max) * 0.0001f;
        auto from_scale = static_cast<std::int32_t>(scaled);
        if (scaled > 0.0f && static_cast<float>(from_scale) != scaled) {
            ++from_scale;
        }
        std::int32_t value = from_scale + reserved_flat;
        if (value < 0) {
            value = 0;
        }
        if (max > 0 && value > max) {
            value = max;
        }
        return value;
    }

    [[nodiscard]] std::int32_t unreserved_max() const {
        const std::int32_t value = max - reserved();
        return value < 0 ? 0 : value;
    }

    // Usable pool that is not currently filled. Distinct from reserved().
    [[nodiscard]] std::int32_t unused() const {
        const std::int32_t value = unreserved_max() - current;
        return value < 0 ? 0 : value;
    }

    [[nodiscard]] float ratio() const {
        if (max <= 0) {
            return 0.0f;
        }
        return static_cast<float>(current) / static_cast<float>(max);
    }

    [[nodiscard]] float reserved_ratio() const {
        if (max <= 0) {
            return 0.0f;
        }
        return static_cast<float>(reserved()) / static_cast<float>(max);
    }
};

struct LifeSnapshot {
    std::uintptr_t address = 0;
    std::uintptr_t vtable = 0;
    std::uintptr_t reservation_source = 0;
    std::uintptr_t stat_source = 0;
    VitalPool life{};
    VitalPool mana{};
    VitalPool es{};

    // Life + ES against the unreserved caps (what the HUD treats as usable).
    [[nodiscard]] std::int32_t ehp_current() const {
        return life.current + es.current;
    }
    [[nodiscard]] std::int32_t ehp_unreserved_max() const {
        return life.unreserved_max() + es.unreserved_max();
    }
    [[nodiscard]] float ehp_unreserved_ratio() const {
        const std::int32_t cap = ehp_unreserved_max();
        if (cap <= 0) {
            return 0.0f;
        }
        return static_cast<float>(ehp_current()) / static_cast<float>(cap);
    }
};

std::optional<VitalPool> read_pool(const Process& proc,
                                   std::uintptr_t pool_addr);
std::optional<LifeSnapshot> read_life(const Process& proc,
                                      std::uintptr_t life_addr);

bool matches_life_signature(const Process& proc, const LifeSnapshot& snap);
std::vector<LifeSnapshot> scan_life_components(const Process& proc,
                                               std::int32_t min_life_max);
std::vector<std::uintptr_t> scan_life_ctor(const Process& proc);

}  // namespace poe
