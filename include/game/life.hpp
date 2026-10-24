#pragma once

#include "game/game.hpp"
#include "game/offsets.hpp"

#include <cstdint>
#include <optional>

namespace poe {

struct VitalPool {
    std::int32_t reserved_flat = 0;
    std::int32_t reserved_scale = 0;  // units of 1/10000 of max
    std::int32_t max = 0;
    std::int32_t current = 0;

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

    [[nodiscard]] float unreserved_ratio() const {
        const std::int32_t cap = unreserved_max();
        if (cap <= 0) {
            return 0.0f;
        }
        return static_cast<float>(current) / static_cast<float>(cap);
    }
};

// The character's energy shield is spent against mana, not life. Then life
// alone is health and ES loss is not damage. A setting, not read from the game;
// the Sim sets it on the character's snapshot. Enemies never set it.
struct CharacterConfig {
    bool es_counts_against_mana = false;
};

struct LifeSnapshot {
    std::uintptr_t address = 0;
    VitalPool life{};
    VitalPool mana{};
    VitalPool es{};
    bool es_counts_against_mana = false;

    // Health is Life, plus ES unless ES counts against mana.
    [[nodiscard]] std::int32_t ehp_current() const {
        return life.current + health_es_current();
    }
    [[nodiscard]] std::int32_t ehp_unreserved_max() const {
        return life.unreserved_max() + health_es_unreserved_max();
    }
    [[nodiscard]] float ehp_unreserved_ratio() const {
        const std::int32_t cap = ehp_unreserved_max();
        if (cap <= 0) {
            return 0.0f;
        }
        return static_cast<float>(ehp_current()) / static_cast<float>(cap);
    }

   private:
    [[nodiscard]] std::int32_t health_es_current() const {
        return es_counts_against_mana ? 0 : es.current;
    }
    [[nodiscard]] std::int32_t health_es_unreserved_max() const {
        return es_counts_against_mana ? 0 : es.unreserved_max();
    }
};

std::optional<LifeSnapshot> read_life(const Game& game,
                                      std::uintptr_t life_addr);

}  // namespace poe
