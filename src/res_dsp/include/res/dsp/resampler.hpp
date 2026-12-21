#pragma once
// Polyphase windowed-sinc sample-rate converter (spike S4 candidate, "res" in the report).
// Rational ratio L/M (e.g. 44.1 -> 48 kHz = 160/147), Kaiser window, one coefficient table per
// phase. prepare() allocates; process() does not.
//
// Default quality: 128 taps as spike S4 recommends, Kaiser beta 15. Measured 48 -> 44.1 kHz
// (tests/test_resampler.cpp): a 23 kHz tone aliases at -152 dB, the worst from 22.75 kHz up is
// -145 dB. The filter is still falling between 22.05 and 22.7 kHz (-47 dB at 22.1, -84 dB at
// 22.5 kHz), but every alias of 48 -> 44.1 kHz lands above 20 kHz. Flat to 19 kHz, -0.15 dB at
// 20 kHz. (With the spike's beta 14 the 23 kHz alias is -139 dB, not the -144 dB it reported.)

#include <cstddef>
#include <cstdint>
#include <vector>

namespace res::dsp {

class Resampler {
public:
    struct Quality {
        int taps_per_phase = 128; // filter length in input samples (8 .. 4096)
        double kaiser_beta = 15.0; // 0 .. 40
        double passband = 0.95;    // cutoff as a fraction of the lower Nyquist, 0 < p <= 1
    };

    static constexpr std::uint32_t kMinRate = 4000;
    static constexpr std::uint32_t kMaxRate = 1'536'000;

    // Control thread. Returns false for rates outside kMinRate .. kMaxRate, unsupported ratios
    // (L or M > 2048 after reduction), no or more than kMaxChannels channels, or a quality out of
    // range. After a failed prepare(), or none, process() writes nothing and returns 0.
    bool prepare(std::uint32_t in_rate, std::uint32_t out_rate, std::uint32_t channels, Quality q);
    bool prepare(std::uint32_t in_rate, std::uint32_t out_rate, std::uint32_t channels) {
        return prepare(in_rate, out_rate, channels, Quality{});
    }

    // Upper bound on output frames for a given input block (for buffer sizing).
    std::size_t max_output(std::size_t in_frames) const noexcept;

    // Real-time thread. Planar in/out. Returns frames written (<= max_output(in_frames)).
    std::size_t process(const double* const* in, std::size_t in_frames, double* const* out) noexcept;

    void reset() noexcept;
    double latency_input_frames() const noexcept { return taps_ / 2.0; }
    std::uint32_t up() const noexcept { return L_; }
    std::uint32_t down() const noexcept { return M_; }

private:
    std::uint32_t L_ = 1, M_ = 1, channels_ = 0;
    int taps_ = 0; // 0 = not prepared
    std::vector<double> table_;   // [L][taps], reversed per phase for a forward dot product
    std::vector<double> history_; // [channels][2 * taps] ring (doubled to avoid wrap in the dot product)
    std::size_t hist_pos_ = 0;
    std::uint64_t phase_acc_ = 0; // position of the next output in units of 1/L input samples
};

} // namespace res::dsp
