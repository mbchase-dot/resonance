#pragma once
// True-peak limiter (DSP-3). Always last in the chain.
//
// - Peak detection on a 4x oversampled estimate (polyphase windowed-sinc) with a sine fit
//   around each crest, so inter-sample peaks are caught, not just sample peaks. The estimate
//   is within 0.01 dB for content up to 0.44 of the sample rate (21 kHz at 48 kHz). Above
//   that it reads low: full-band white noise can come out up to about 0.6 dB over the ceiling
//   between samples (never on a sample).
// - Look-ahead (default 1.5 ms; 0.5 ms in low-latency mode): the gain reaches its target
//   exactly when the peak leaves the delay line, so there is no overshoot and no clipping.
// - Gain path: sliding-window minimum (attack is instant within the look-ahead), exponential
//   release, then a box average over the look-ahead so gain changes are smooth.
// Audio whose true peak stays at or under the ceiling passes bit-identical (delayed).
// Linked across channels so the stereo image does not shift.

#include <cstdint>

#include "res/dsp/effect.hpp"

namespace res::dsp {

class TruePeakLimiter final : public Effect {
public:
    static constexpr ParamId kCeilingDb = 0;   // -12 .. 0 dBTP, default -1
    static constexpr ParamId kReleaseMs = 1;   // 10 .. 1000 ms, default 100
    static constexpr ParamId kLookaheadMs = 2; // 0.5 .. 5 ms, default 1.5 (applied at prepare)

    static constexpr int kOversample = 4;
    static constexpr int kTapsPerPhase = 32;
    // Group delay of the interpolator in input samples: peaks are known this late,
    // so the audio is delayed by look-ahead + kDetectDelay.
    static constexpr std::uint32_t kDetectDelay = kTapsPerPhase / 2;

    bool prepare(const StreamSpec& spec, Arena& arena) override;
    void process(Block& block) noexcept override;
    void set_param(ParamId id, double value) noexcept override;
    void reset() noexcept override;
    std::uint32_t tail_samples() const override { return lookahead_ + kDetectDelay; }
    EffectInfo info() const override;

    double gain_reduction_db() const noexcept; // for the meter (0 = no reduction)
    std::uint32_t latency_frames() const noexcept { return lookahead_ + kDetectDelay; }

private:
    // Pushes one sample into the channel's history; returns the true peak between the
    // samples kDetectDelay and kDetectDelay - 1 frames ago.
    double frame_peak(double x, std::uint32_t channel) noexcept;

    StreamSpec spec_{};
    double ceiling_ = 0.891250938;  // -1 dB
    double release_ms_ = 100.0;
    double lookahead_ms_ = 1.5;
    double release_coeff_ = 0.0;
    std::uint32_t lookahead_ = 0;   // frames

    std::uint32_t delay_len_ = 0; // lookahead_ + kDetectDelay
    // Per channel: delay line (delay_len_), interpolation history (kTapsPerPhase, stored twice so
    // a window is always contiguous) and the last oversampled point.
    double* delay_ = nullptr;
    double* hist_ = nullptr;
    double* last_point_ = nullptr;
    std::uint32_t delay_pos_ = 0;
    std::uint32_t hist_pos_ = 0;
    // Half of each symmetric filter: phase 2 (the half-sample point), and the even and odd parts
    // of phase 1. Phase 3 is phase 1 mirrored, and phase 0 is the sample itself.
    struct Taps { double half, even, odd; };
    Taps taps_[kTapsPerPhase / 2]{};

    // Sliding-window minimum over lookahead_ + 2 values (monotonic deque in a ring).
    double* minq_val_ = nullptr;
    std::uint64_t* minq_idx_ = nullptr;
    std::uint32_t minq_head_ = 0, minq_tail_ = 0, minq_cap_ = 0;
    std::uint64_t t_ = 0;

    double env_ = 1.0;              // after release
    // Box average over lookahead_ samples.
    double* box_ = nullptr;
    std::uint32_t box_pos_ = 0;
    double box_sum_ = 0.0;
    double last_gain_ = 1.0;
};

} // namespace res::dsp
