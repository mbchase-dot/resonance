#pragma once
// Pre-amp auto-protection (architecture section 4): lowers the pre-amp by the EQ's largest boost,
// so a full-scale tone at any frequency still fits after the EQ.
//
// Control thread only (these functions allocate). Send the result to the pre-amp's
// GainEffect::kGainDb like any other parameter.
//
//   auto f = eq.filters();                       // or build the list from a profile
//   const double db = auto_preamp_db(f, 48000);  // e.g. -6.0 for a +6 dB peak
//
// Pass every filter the signal goes through in one list (parametric, then graphic, then
// correction): the peak of the combined curve is not the sum of the stages' peaks. When the
// channels have different curves, call it per channel and use the lowest result. With separate
// mid and side curves a stereo signal can still come out up to 3 dB hotter than either curve;
// the limiter at the end of the chain covers that.

#include <optional>
#include <span>

#include "res/dsp/biquad.hpp"

namespace res::dsp {

// Largest gain in dB of the filters in series, at any frequency from 0 Hz to Nyquist. Never
// below 0. Accurate to 0.001 dB however narrow the peak is: the search follows the filters'
// poles and zeros instead of a fixed frequency grid. Always finite: filters with NaN or infinite
// values are left out and values outside the EQ's range count as the nearest limit, as in the EQ.
double max_boost_db(std::span<const FilterSpec> filters, double sample_rate);

// Pre-amp gain in dB: -max_boost_db(), or override_db when the user set their own value.
double auto_preamp_db(std::span<const FilterSpec> filters, double sample_rate,
                      std::optional<double> override_db = std::nullopt);

} // namespace res::dsp
