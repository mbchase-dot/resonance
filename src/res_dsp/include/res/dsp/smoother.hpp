#pragma once
// Linear parameter ramp, used by every effect to avoid zipper noise.

#include <cmath>
#include <cstdint>

namespace res::dsp {

class LinearSmoother {
public:
    void prepare(double sample_rate, double ramp_ms) noexcept {
        ramp_frames_ = static_cast<std::uint32_t>(std::lround(sample_rate * ramp_ms / 1000.0));
        if (ramp_frames_ == 0) ramp_frames_ = 1;
    }

    void snap(double value) noexcept {
        current_ = target_ = value;
        step_ = 0.0;
        remaining_ = 0;
    }

    void set_target(double value) noexcept {
        target_ = value;
        remaining_ = ramp_frames_;
        step_ = (target_ - current_) / static_cast<double>(ramp_frames_);
    }

    double next() noexcept {
        if (remaining_ > 0) {
            current_ += step_;
            if (--remaining_ == 0) current_ = target_;
        }
        return current_;
    }

    // Same as calling next() `frames` times. frames must not exceed remaining() while ramping.
    void advance(std::uint32_t frames) noexcept {
        if (remaining_ == 0) return;
        current_ += step_ * static_cast<double>(frames);
        remaining_ -= frames;
        if (remaining_ == 0) current_ = target_;
    }

    bool ramping() const noexcept { return remaining_ > 0; }
    double current() const noexcept { return current_; }
    double target() const noexcept { return target_; }
    std::uint32_t remaining() const noexcept { return remaining_; }       // frames left in the ramp
    double step() const noexcept { return remaining_ > 0 ? step_ : 0.0; } // change per frame

private:
    double current_ = 0.0;
    double target_ = 0.0;
    double step_ = 0.0;
    std::uint32_t ramp_frames_ = 1;
    std::uint32_t remaining_ = 0;
};

} // namespace res::dsp
