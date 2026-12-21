#pragma once
// Polyphase windowed-sinc sample-rate converter (spike S4 candidate, "res" in the report).
// Rational ratio L/M (e.g. 44.1 -> 48 kHz = 160/147), Kaiser window, one coefficient table per
// phase. prepare() allocates; process() does not.
//
// Default quality: 128 taps as spike S4 recommends, Kaiser beta 15.5. The 128 is the length in
// samples of the lower rate: going down by M/L the filter has M/L times as many taps in input
// samples, because its cutoff is that much lower. Its shape in Hz, and its delay of 1.3 to 1.5 ms,
// are then the same for every ratio.
//
// Measured (tests/test_resampler.cpp): whatever a tone above the new Nyquist frequency leaves
// below 20 kHz is at -153 dB or less for 384, 192, 176.4, 96 and 88.2 kHz to 48 and to 44.1 kHz.
// (From 48 to 44.1 kHz nothing lands there.) Aliases of the first 700 Hz above it are stronger,
// because the filter is still falling there, but they land above 20 kHz (48 -> 44.1 kHz: -56 dB
// from 22.1, -109 dB from 22.5 kHz). Flat to 19 kHz, -0.1 dB at 20 kHz.
//
// CPU, x86-64 with SSE2, 10 ms of stereo: 20 us for 44.1 <-> 48 kHz, 48 us for 96 -> 48, 75 us
// for 192 -> 48 or 44.1, 140 us for 384 -> 48 kHz (1.4 % of a core).

#include <cstddef>
#include <cstdint>
#include <vector>

namespace res::dsp {

class Resampler {
public:
    struct Quality {
        int taps_per_phase = 128;  // filter length in samples of the lower rate (8 .. 4096)
        double kaiser_beta = 15.5; // 0 .. 40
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
