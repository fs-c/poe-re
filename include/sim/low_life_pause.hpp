#pragma once

#include "game/life.hpp"

namespace poe {

struct LowLifePauseConfig {
    bool enabled = false;
    // Fraction of unreserved health (see LifeSnapshot). Fires once on the
    // falling edge.
    float threshold = 0.35f;
};

class LowLifePauser {
   public:
    void reset() { armed_ = true; }

    // True when health has just dropped to/below threshold. Stays quiet while
    // already paused (so we do not toggle the menu closed) and until the pool
    // recovers above the line — unpausing still-low does not immediately
    // re-fire.
    [[nodiscard]] bool evaluate(const LowLifePauseConfig& cfg,
                                const LifeSnapshot& snap,
                                bool already_paused) {
        if (!cfg.enabled) {
            return false;
        }
        const std::int32_t cap = snap.ehp_unreserved_max();
        if (cap <= 0) {
            return false;
        }
        const bool low = snap.ehp_unreserved_ratio() <= cfg.threshold;
        if (!low) {
            armed_ = true;
            return false;
        }
        if (already_paused) {
            armed_ = false;
            return false;
        }
        if (!armed_) {
            return false;
        }
        armed_ = false;
        return true;
    }

   private:
    bool armed_ = true;
};

}  // namespace poe
