#include "sim/keep_up.hpp"

#include <algorithm>

namespace poe::sim {
namespace {
using Clock = std::chrono::steady_clock;
}  // namespace

float sample_jitter(float sigma_s, std::mt19937& rng) {
    if (!(sigma_s > 0.0005f)) {
        return 0.0f;
    }
    std::normal_distribution<float> dist(0.0f, sigma_s);
    return std::clamp(dist(rng), -3.0f * sigma_s, 3.0f * sigma_s);
}

bool KeepUp::cast(Clock::time_point now) {
    last_cast_ = now;
    cast_ = true;
    why_ = "cast";
    return true;
}

bool KeepUp::tick(const State& effect, bool allowed, float jitter_s, bool latch,
                  std::mt19937& rng, Clock::time_point now) {
    allowed = allowed && now - last_cast_ >= kRecastPad;
    if (effect.active) {
        // A new instance, or this one refreshed by our cast: a new effect.
        if ((instance_ != 0 && effect.instance != 0 && effect.instance != instance_) ||
            (cast_ && effect.remaining > last_remaining_ + 0.25f)) {
            cast_ = false;
            armed_ = false;
            dropped_ = false;
        }
        instance_ = effect.instance;
        seen_ = true;
        last_remaining_ = effect.remaining;
        if (!armed_) {
            delay_s_ = sample_jitter(jitter_s, rng);
            armed_ = true;
        }
        if (!cast_ && allowed && delay_s_ < 0.0f &&
            effect.remaining <= -delay_s_) {
            return cast(now);
        }
        why_ = "up";
        return false;
    }

    instance_ = 0;
    last_remaining_ = 0.0f;
    if (cast_ && (seen_ || !latch)) {
        if (now - last_cast_ < kConfirm) {
            why_ = "waiting for the effect";
            return false;
        }
        // It did not show (or was gone at once): start over.
        seen_ = false;
        armed_ = false;
        dropped_ = false;
        cast_ = false;
    }
    if (!seen_) {
        if (latch && effect.cooling_down) {
            cast_ = false;
            why_ = "cooldown";
            return false;
        }
        if (latch && cast_) {
            why_ = "cast, no effect or cooldown seen";
            return false;
        }
        if (!allowed) {
            why_ = "down, waiting";
            return false;
        }
        return cast(now);
    }
    if (!dropped_) {
        dropped_ = true;
        dropped_at_ = now;
    }
    const auto delay = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<float>((std::max)(delay_s_, 0.0f)));
    if (now < dropped_at_ + delay) {
        why_ = "down, jitter delay";
        return false;
    }
    if (!allowed) {
        why_ = "down, waiting";
        return false;
    }
    seen_ = false;
    return cast(now);
}

}  // namespace poe::sim
