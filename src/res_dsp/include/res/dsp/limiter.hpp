#pragma once
// True-peak limiter (DSP-3). Always last in the chain.
//
// - Peak detection between the samples: a 96-tap filter finds the half-sample points, two short
//   ones the quarter-sample points and, around a peak, the eighth-sample points; a sine fit then
//   gives the crest. The 96 taps matter for sound close to the Nyquist frequency (noise, cymbals,
//   clipped masters, naive square waves), where a short filter reads up to 1.9 dB low.
// - Result: the true peak stays at or under the ceiling, full-band material included, read by a
//   16x meter with 128 taps per point (Kaiser window, beta 9). Steady tones land 0.06 to 0.09 dB
//   under it (up to 0.23 dB in low-latency mode). Right at the Nyquist frequency no two meters
//   agree: on white noise or clipped full-band mixes, longer or much shorter ones can still read
//   up to 0.6 dB over.
// - Look-ahead (default 1.5 ms; 0.5 ms in low-latency mode): the gain reaches its target before
//   the peak leaves the delay line, so there is no overshoot and no clipping.
// - Latency: look-ahead + kDetectDelay (49 frames). At 48 kHz that is 121 frames = 2.52 ms, or
//   73 frames = 1.52 ms in low-latency mode. At 44.1 kHz 2.61 / 1.61 ms, at 96 kHz 2.01 / 1.01 ms,
//   at 192 kHz 1.76 / 0.76 ms.
// - Gain path: sliding-window minimum (attack is instant within the look-ahead), exponential
//   release, then two box averages in a row over the look-ahead, so the gain moves without kinks
//   and hardly moves while the peak passes.
// - Audio too quiet to need the detector (samples more than 12 dB under the ceiling) skips it.
// Audio whose true peak stays at or under the ceiling passes bit-identical (delayed).
// Linked across channels so the stereo image does not shift.

#include <array>
#include <cstddef>
#include <cstdint>

#include "res/dsp/effect.hpp"

namespace res::dsp {

class TruePeakLimiter final : public Effect {
public:
    static constexpr ParamId kCeilingDb = 0;   // -12 .. 0 dBTP, default -1
    static constexpr ParamId kReleaseMs = 1;   // 10 .. 1000 ms, default 100
    static constexpr ParamId kLookaheadMs = 2; // 0.5 .. 5 ms, default 1.5 (applied at prepare)

    static constexpr std::uint32_t kTaps = 96; // of the half-sample filter
    // Peaks are known this many frames late, so the audio is delayed by look-ahead + kDetectDelay.
    static constexpr std::uint32_t kDetectDelay = kTaps / 2 + 1;

    bool prepare(const StreamSpec& spec, Arena& arena) override;
    void process(Block& block) noexcept override;
    void set_param(ParamId id, double value) noexcept override;
    void reset() noexcept override;
    std::uint32_t tail_samples() const override { return latency_frames(); }
    EffectInfo info() const override;

    double gain_reduction_db() const noexcept; // for the meter (0 = no reduction)
    std::uint32_t latency_frames() const noexcept { return lookahead_ + kDetectDelay; }

private:
    static constexpr std::uint32_t kChunk = 64; // frames processed at a time
    static constexpr std::uint32_t kHalfTaps = kTaps / 2;
    static constexpr std::uint32_t kExtraMids = 6; // half-sample points needed from before a chunk

    // Average of the last `length` values, which start out as 1.
    struct BoxAverage {
        double* values = nullptr;
        std::uint32_t length = 1, pos = 0;
        double sum = 1.0;

        void open() noexcept; // all values 1
        double push(double v) noexcept;
    };

    struct Channel {
        double* history = nullptr;             // input, newest sample at end_ - 1
        std::array<double, kExtraMids> mids{}; // the last half-sample points
        bool mids_ready = false;               // false after a stretch that skipped them
        std::uint32_t quiet_frames = 0;        // newest samples in a row under quiet_level_
    };

    void append(Block& block, std::uint32_t start, std::uint32_t frames, std::uint32_t channels) noexcept;
    bool find_peaks(Channel& c, std::uint32_t frames, double* peaks) const noexcept;
    double next_gain(double peak) noexcept;
    void set_quiet_level() noexcept;

    StreamSpec spec_{};
    double ceiling_ = 0.891250938;  // -1 dB
    double release_ms_ = 100.0;
    double lookahead_ms_ = 1.5;
    double release_coeff_ = 0.0;
    std::uint32_t lookahead_ = 0;   // frames

    std::array<double, kHalfTaps> half_taps_{}; // one side of the symmetric half-sample filter
    double points_bound_ = 1.0;     // no point is higher than this times the highest sample around it
    double quiet_level_ = 0.0;      // samples up to here cannot add up to a peak at the ceiling

    std::array<Channel, kMaxChannels> channels_{};
    std::uint32_t keep_ = 0;        // frames of history that must stay available
    std::uint32_t capacity_ = 0;    // frames each history buffer holds
    std::uint32_t end_ = 0;         // where the next input sample goes

    // Sliding-window minimum of the wanted gain (monotonic deque in a ring).
    double* minq_val_ = nullptr;
    std::uint64_t* minq_idx_ = nullptr;
    std::uint32_t minq_head_ = 0, minq_tail_ = 0, minq_cap_ = 0;
    std::uint64_t t_ = 0;

    double env_ = 1.0;              // after release
    std::uint32_t attack_ = 1;      // frames the two averages span together
    BoxAverage box1_, box2_;
    std::uint32_t open_frames_ = 0; // frames in a row with env_ at 1, up to attack_
    double aim_ = 1.0, steep_margin_ = 0.0; // how far below the ceiling peaks are taken
    double last_gain_ = 1.0;
};

} // namespace res::dsp
