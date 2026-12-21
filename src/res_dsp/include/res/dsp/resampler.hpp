#pragma once
// Polyphase windowed-sinc sample-rate converter (spike S4 candidate, "res" in the report).
// Rational ratio L/M (e.g. 44.1 -> 48 kHz = 160/147), Kaiser window, one coefficient table per
// phase. prepare() allocates; process() does not.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace res::dsp {

class Resampler {
public:
    struct Quality {
        int taps_per_phase = 64; // filter length in input samples (at the lower rate)
        double kaiser_beta = 12.0;
        double passband = 0.91;  // cutoff as a fraction of the lower Nyquist
    };

    // Control thread. Returns false for unsupported ratios (L or M > 2048 after reduction).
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
    int taps_ = 0;
    std::vector<double> table_;   // [L][taps], reversed per phase for a forward dot product
    std::vector<double> history_; // [channels][2 * taps] ring (doubled to avoid wrap in the dot product)
    std::size_t hist_pos_ = 0;
    std::uint64_t phase_acc_ = 0; // position of the next output in units of 1/L input samples
};

} // namespace res::dsp
