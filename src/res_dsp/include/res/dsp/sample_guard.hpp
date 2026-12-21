#pragma once
// Keeps garbage samples out of anything with memory. One NaN or infinite sample would
// otherwise stay in a filter's feedback path for good.

#include <cmath>

namespace res::dsp {

// +120 dBFS. No real audio is this loud, and values this large could overflow in a long EQ chain.
inline constexpr double kMaxSample = 1e6;

// x, or silence if x is NaN, infinite or absurdly large (the comparison is false for NaN).
inline double audio_or_zero(double x) noexcept { return std::abs(x) <= kMaxSample ? x : 0.0; }

} // namespace res::dsp
