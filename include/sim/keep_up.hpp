#pragma once

#include <chrono>
#include <cstdint>
#include <random>

namespace poe::sim {

// Least time between two casts of one thing, whatever else allows it: a cast
// takes a tick or two to show.
inline constexpr auto kRecastPad = std::chrono::milliseconds(250);

// Keeps one effect up (a flask's or a skill's buff): casts again around its
// expiry, offset by a delay drawn from N(0, jitter) per instance of the
// effect (negative: that long before it ends; positive: that long after),
// and right away while it has never been seen. After a cast that the effect
// does not follow within kConfirm, it casts again.
//
// `latch` is for skills whose effect may be nothing but their cooldown: while
// none has been seen, a cast waits for the cooldown it starts and casts
// again once that ends, rather than every kConfirm.
class KeepUp {
   public:
    static constexpr auto kConfirm = std::chrono::milliseconds(750);

    struct State {
        bool active = false;
        float remaining = 0.0f;
        std::uintptr_t instance = 0;  // the buff; a new one is a new effect
        bool cooling_down = false;    // latch only
    };

    // True to cast now. `allowed`: everything outside this effect allows a
    // cast now (charges, cooldown, gates).
    bool tick(const State& effect, bool allowed, float jitter_s, bool latch,
              std::mt19937& rng, std::chrono::steady_clock::time_point now);

    // Why the last tick did not cast, or that it did.
    [[nodiscard]] const char* why() const { return why_; }
    [[nodiscard]] std::chrono::steady_clock::time_point last_cast() const { return last_cast_; }

   private:
    bool cast(std::chrono::steady_clock::time_point now);

    bool seen_ = false;
    bool armed_ = false;
    bool cast_ = false;  // cast for this instance (or this drop)
    bool dropped_ = false;
    float delay_s_ = 0.0f;
    float last_remaining_ = 0.0f;
    std::uintptr_t instance_ = 0;
    std::chrono::steady_clock::time_point dropped_at_{};
    std::chrono::steady_clock::time_point last_cast_{};
    const char* why_ = "";
};

// A jitter delay: N(0, sigma) seconds, cut at 3 sigma.
[[nodiscard]] float sample_jitter(float sigma_s, std::mt19937& rng);

}  // namespace poe::sim
