#pragma once

#include <algorithm>
#include <array>
#include <cstddef>

// Two kinds of what is learned from what auto-play observes: what changes
// with the situation (the walking pace with flasks and buffs, the share of
// tooltip damage that lands on these monsters), followed closely (Learned);
// and constants of the game, measured by the learning mode and only
// corrected by play (Estimate).

namespace poe::sim {

// What changes with the situation, learned from samples: the median of the
// last kSamples, the default until there are kMinSamples. A few bad samples
// (cut short, bumped into something) do not move it.
class Learned {
   public:
    static constexpr std::size_t kSamples = 15;
    static constexpr std::size_t kMinSamples = 3;

    explicit Learned(float prior) : value_(prior) {}

    void add(float sample) {
        ring_[count_ % kSamples] = sample;
        ++count_;
        const std::size_t n = (std::min)(count_, kSamples);
        if (n >= kMinSamples) {
            std::array<float, kSamples> sorted = ring_;
            std::nth_element(sorted.begin(), sorted.begin() + n / 2, sorted.begin() + n);
            value_ = sorted[n / 2];
        }
    }
    [[nodiscard]] float value() const { return value_; }
    [[nodiscard]] std::size_t count() const { return count_; }

   private:
    float value_;
    std::array<float, kSamples> ring_{};
    std::size_t count_ = 0;
};

// A constant of the game as the Mover goes by it: a prior (measured in a
// learning run), moved toward each sample by kStep of the difference, the
// difference counted up to kCap of the value. One bad sample (cut short,
// bumped into something) moves it little; a lasting change (gear, a gem
// level, a patch) moves it within a dozen or so samples. A sample beyond the
// cap is one the model did not expect: add() says so, for the log.
class Estimate {
   public:
    static constexpr float kStep = 0.15f;
    static constexpr float kCap = 0.25f;

    explicit Estimate(float prior) : value_(prior) {}

    // False when the sample is beyond the cap.
    bool add(float sample) {
        const float cap = kCap * (value_ < 0.0f ? -value_ : value_);
        const float d = sample - value_;
        value_ += kStep * (std::clamp)(d, -cap, cap);
        ++count_;
        return d >= -cap && d <= cap;
    }
    [[nodiscard]] float value() const { return value_; }
    [[nodiscard]] std::size_t count() const { return count_; }

   private:
    float value_;
    std::size_t count_ = 0;
};

}  // namespace poe::sim
