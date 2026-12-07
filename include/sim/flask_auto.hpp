#pragma once

#include "model/flask.hpp"
#include "model/life.hpp"
#include "sim/config.hpp"
#include "sim/keep_up.hpp"

#include <array>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe::sim {

// Uses flasks by their rules. Flasks with one key (base and mods) are one flask
// (same_flask): one rule, one effect, used from the first of their slots that
// can pay. A flask whose mods are unreadable is left alone.
//   KeepUp     a flask is recast around its effect's expiry (KeepUp); a
//              tincture is used while its effect is off. With
//              `near_enemies`, only while enemies are near. Flasks kept up
//              that apply one buff (two Quicksilvers, whatever their
//              affixes) keep up one effect, which does not stack: they take
//              turns, from the first slot allowed to pay.
//   OnLowLife  while unreserved life (mana) is at or below the threshold and
//   OnLowMana  the effect is off, at most every `retrigger_s`.
class FlaskAutomator {
   public:
    // `seed` is for the jitter of recasts: a test gives one to play the same
    // every time.
    explicit FlaskAutomator(std::uint32_t seed = std::random_device{}()) : rng_(seed) {}

    // Another area: what it kept track of is forgotten (not the jitter's seed).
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

    std::unordered_map<std::string, Watch> watch_;  // by flask key, or buff kept up
    std::mt19937 rng_;
};

}  // namespace poe::sim
