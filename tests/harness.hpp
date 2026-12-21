#pragma once
// QA-1 offline harness: frequency sweep (via impulse response + DFT) and null tests for any
// Effect. Used by tests; catches a wrong filter design or an unexpected change in output.

#include <functional>
#include <vector>

#include "res/dsp/effect.hpp"

namespace res::test {

// Runs `seconds` of silence so parameter ramps and fades finish before measuring.
void settle(dsp::Effect& fx, const dsp::StreamSpec& spec, double seconds = 0.5);

// Impulse response of a prepared effect (left channel), `frames` long.
std::vector<double> impulse_response(dsp::Effect& fx, const dsp::StreamSpec& spec, std::uint32_t frames);

// Magnitude in dB of an impulse response at frequency f.
double ir_magnitude_db(const std::vector<double>& ir, double f, double fs);

// Largest |measured - expected| in dB over 20 Hz .. min(20 kHz, 0.45 fs), 1/12-octave steps.
double sweep_max_deviation_db(dsp::Effect& fx, const dsp::StreamSpec& spec,
                              const std::function<double(double)>& expected_db, std::uint32_t ir_frames = 1 << 16);

// Runs the same noise through two prepared effects; returns the peak difference in dBFS
// (-400 when identical).
double null_residual_dbfs(dsp::Effect& a, dsp::Effect& b, const dsp::StreamSpec& spec, int blocks = 50);

// Level in dB (0 = sine of amplitude 1) of the component at frequency f, by direct correlation
// under a Kaiser window (beta 30, sidelobes below -230 dB), so a strong tone does not hide a weak
// one more than about 10 fs / x.size() away.
double tone_level_db(const std::vector<double>& x, double f, double fs);

} // namespace res::test
