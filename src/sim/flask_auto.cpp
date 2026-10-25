#include "sim/flask_auto.hpp"

#include <algorithm>

namespace poe::sim {
namespace {
using Clock = std::chrono::steady_clock;
}  // namespace

void FlaskAutomator::reset() {
    watch_.clear();
}

std::vector<int> FlaskAutomator::tick(const Config& cfg,
                                      const FlaskBarSnapshot& bar,
                                      const LifeSnapshot* life,
                                      bool enemies_near, Clock::time_point now,
                                      std::array<const char*, kFlaskSlots>& why) {
    std::vector<int> use;
    why.fill("");
    std::unordered_map<std::string, Watch> kept;
    for (const auto& first : bar.slots) {
        if (!first.occupied || first.base_name.empty()) {
            continue;
        }
        // Each flask once, at its first slot.
        if (std::any_of(bar.slots.begin(), bar.slots.begin() + first.index,
                        [&](const FlaskSlotSnapshot& s) { return same_flask(s, first); })) {
            continue;
        }
        const FlaskSlotSnapshot* payer = nullptr;
        for (const auto& slot : bar.slots) {
            if ((slot.index == first.index || same_flask(slot, first)) &&
                payer == nullptr && slot.can_pay()) {
                payer = &slot;
            }
        }
        const auto rule = flask_rule(cfg, first);
        Watch& w = kept[first.base_name];
        if (const auto it = watch_.find(first.base_name); it != watch_.end()) {
            w = it->second;
        }

        const char* state = "";
        bool go = false;
        switch (rule.mode) {
            case FlaskMode::Off:
                w = {};
                state = "off";
                break;
            case FlaskMode::KeepUp: {
                const bool gated = rule.near_enemies && !enemies_near;
                // A tincture is a toggle: there is no expiry to anticipate.
                go = w.keep_up.tick(
                    {first.effect_active, first.effect_remaining, first.effect_buff},
                    payer != nullptr && !gated, first.tincture ? 0.0f : cfg.jitter_s,
                    false, rng_, now);
                state = go                 ? w.keep_up.why()
                        : first.effect_active ? "up"
                        : payer == nullptr ? "no charges"
                        : gated            ? "no enemies near"
                                           : w.keep_up.why();
                break;
            }
            case FlaskMode::OnLowLife:
            case FlaskMode::OnLowMana: {
                const VitalPool* pool =
                    life == nullptr ? nullptr
                    : rule.mode == FlaskMode::OnLowLife ? &life->life
                                                        : &life->mana;
                const auto wait = std::chrono::duration_cast<Clock::duration>(
                    std::chrono::duration<float>(rule.retrigger_s));
                if (pool == nullptr || pool->unreserved_max() <= 0) {
                    state = "pool unreadable";
                } else if (pool->unreserved_ratio() > rule.threshold) {
                    state = "above threshold";
                } else if (first.effect_active) {
                    state = "up";
                } else if (payer == nullptr) {
                    state = "no charges";
                } else if (now - w.last_use < wait) {
                    state = "retrigger wait";
                } else {
                    go = true;
                    state = "used";
                }
                break;
            }
        }
        if (go && payer != nullptr) {
            w.last_use = now;
            use.push_back(payer->index);
        }
        for (const auto& slot : bar.slots) {
            if (slot.index == first.index || same_flask(slot, first)) {
                why[static_cast<std::size_t>(slot.index)] = state;
            }
        }
    }
    watch_ = std::move(kept);
    return use;
}

}  // namespace poe::sim
