#pragma once

#include "game/flask.hpp"
#include "game/life.hpp"
#include "sim/config.hpp"
#include "sim/keep_up.hpp"

#include <array>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe::sim {

// Uses flasks by their rules. Flasks of one base are one flask (same_flask):
// one rule, one effect, used from the first of their slots that can pay.
//   KeepUp     a flask is recast around its effect's expiry (KeepUp); a
//              tincture is used while its effect is off. With
//              `near_enemies`, only while enemies are near.
//   OnLowLife  while unreserved life (mana) is at or below the threshold and
//   OnLowMana  the effect is off, at most every `retrigger_s`.
class FlaskAutomator {
   public:
    void reset();

    // Slots to use now. `why` gets each slot's state for the HUD.
    [[nodiscard]] std::vector<int> tick(const Config& cfg,
                                        const FlaskBarSnapshot& bar,
                                        const LifeSnapshot* life,
                                        bool enemies_near, std::chrono::steady_clock::time_point now,
                                        std::array<const char*, kFlaskSlots>& why);

   private:
    struct Watch {
        KeepUp keep_up;
        std::chrono::steady_clock::time_point last_use{};
    };

    std::unordered_map<std::string, Watch> watch_;  // by base
    std::mt19937 rng_{std::random_device{}()};
};

}  // namespace poe::sim
