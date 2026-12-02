#include "sim/flask_auto.hpp"

#include <cstdio>

namespace poe::sim {
namespace {
using Clock = std::chrono::steady_clock;

// What one Watch looks after: a flask by its label, or, kept up, the buff
// it applies (with every other flask kept up that applies it).
std::string watch_key(const FlaskSlotSnapshot& slot, const FlaskRule& rule) {
    if (rule.mode == FlaskMode::KeepUp && slot.buff_def != 0) {
        char key[32];
        std::snprintf(key, sizeof(key), "buff %llx",
                      static_cast<unsigned long long>(slot.buff_def));
        return key;
    }
    return "flask " + slot.name;
}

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
    std::array<FlaskRule, kFlaskSlots> rules{};
    std::array<std::string, kFlaskSlots> keys{};
    for (const auto& slot : bar.slots) {
        const auto i = static_cast<std::size_t>(slot.index);
        if (slot.occupied && slot.name.empty()) {
            why[i] = "label not read";
        } else if (slot.occupied) {
            rules[i] = flask_rule(cfg, slot);
            keys[i] = watch_key(slot, rules[i]);
        }
    }

    std::unordered_map<std::string, Watch> kept;
    for (const auto& first : bar.slots) {
        const auto& key = keys[static_cast<std::size_t>(first.index)];
        // Each watch once, at its first slot.
        if (key.empty() || kept.contains(key)) {
            continue;
        }
        Watch& w = kept[key];
        if (const auto it = watch_.find(key); it != watch_.end()) {
            w = it->second;
        }
        const auto& rule = rules[static_cast<std::size_t>(first.index)];
        // Of its slots: the effect with the longest left, and the first
        // allowed to pay.
        const FlaskSlotSnapshot* effect = &first;
        const FlaskSlotSnapshot* payer = nullptr;
        bool held = false;
        for (const auto& slot : bar.slots) {
            const auto i = static_cast<std::size_t>(slot.index);
            if (keys[i] != key) {
                continue;
            }
            if (slot.effect_active && (!effect->effect_active ||
                                       slot.effect_remaining > effect->effect_remaining)) {
                effect = &slot;
            }
            const bool waits =
                rule.mode == FlaskMode::KeepUp && rules[i].near_enemies && !enemies_near;
            held |= waits && slot.can_pay();
            if (payer == nullptr && slot.can_pay() && !waits) {
                payer = &slot;
            }
        }

        const char* state = "";
        bool go = false;
        switch (rule.mode) {
            case FlaskMode::Off:
                w = {};
                state = "off";
                break;
            case FlaskMode::KeepUp: {
                // A tincture is a toggle: there is no expiry to anticipate.
                go = w.keep_up.tick(
                    {effect->effect_active, effect->effect_remaining, effect->effect_buff},
                    payer != nullptr, first.tincture ? 0.0f : cfg.jitter_s, false, rng_,
                    now);
                state = go                     ? w.keep_up.why()
                        : effect->effect_active ? "up"
                        : payer == nullptr && held ? "no enemies near"
                        : payer == nullptr     ? "no charges"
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
                } else if (effect->effect_active) {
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
            if (keys[static_cast<std::size_t>(slot.index)] == key) {
                why[static_cast<std::size_t>(slot.index)] = state;
            }
        }
    }
    watch_ = std::move(kept);
    return use;
}

}  // namespace poe::sim
