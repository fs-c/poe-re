#pragma once

#include <algorithm>
#include <array>
#include <cstddef>

// What the game's stats leave to measure is a constant of the game (walking
// speed at +0%, the share of tooltip damage that lands), learned from what
// auto-play observes and scaled by the stats of the moment.

namespace poe::sim {

// A game constant learned from samples: the median of the last kSamples, the
// default until there are kMinSamples. A few bad samples (cut short, bumped
// into something) do not move it.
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

}  // namespace poe::sim
