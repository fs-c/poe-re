#pragma once

#include "model/life.hpp"

namespace poe::sim {

// Pauses once when health falls to the threshold (a fraction of unreserved
// health, see LifeSnapshot), and not again until it has been above it: not
// while the game is paused already, and not straight after unpausing still
// low.
class LowLifePauser {
   public:
    void reset() { armed_ = true; }

    [[nodiscard]] bool tick(bool enabled, float threshold, const LifeSnapshot& life,
                            bool paused) {
        if (!enabled || life.ehp_unreserved_max() <= 0) {
            return false;
        }
        if (life.ehp_unreserved_ratio() > threshold) {
            armed_ = true;
            return false;
        }
        const bool fire = armed_ && !paused;
        armed_ = false;
        return fire;
    }

   private:
    bool armed_ = true;
};

}  // namespace poe::sim
