#pragma once
// Keeps garbage samples out of anything with memory. One NaN or infinite sample would
// otherwise stay in a filter's feedback path for good.

#include <cmath>
#include <limits>

namespace res::dsp {

// +120 dBFS. No real audio is this loud, and values this large could overflow in a long EQ chain.
inline constexpr double kMaxSample = 1e6;

// x held within +-kMaxSample, so a signal that is far too loud reaches the limiter as a loud
// signal and not as silence. NaN and infinity say nothing about the signal: they become silence.
inline double clean_sample(double x) noexcept {
    const double size = std::abs(x);
    if (size <= kMaxSample) return x;
    return size <= std::numeric_limits<double>::max() ? std::copysign(kMaxSample, x) : 0.0;
}

} // namespace res::dsp
