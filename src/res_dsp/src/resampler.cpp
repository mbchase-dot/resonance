#include "res/dsp/resampler.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>

namespace res::dsp {

namespace {
double bessel_i0(double x) {
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 50; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}
} // namespace

bool Resampler::prepare(std::uint32_t in_rate, std::uint32_t out_rate, std::uint32_t channels, Quality q) {
    const std::uint32_t g = std::gcd(in_rate, out_rate);
    L_ = out_rate / g;
    M_ = in_rate / g;
    if (L_ > 2048 || M_ > 2048 || channels == 0) return false;
    channels_ = channels;
    taps_ = std::max(8, q.taps_per_phase);

    // Prototype low-pass at the upsampled rate (in_rate * L), cutoff at passband * lower Nyquist.
    const std::size_t n = static_cast<std::size_t>(taps_) * L_;
    const double fc = q.passband * 0.5 * std::min(1.0, static_cast<double>(L_) / M_) / L_; // cycles/sample
    const double centre = (static_cast<double>(n) - 1.0) / 2.0;
    const double i0b = bessel_i0(q.kaiser_beta);
    std::vector<double> proto(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double x = static_cast<double>(i) - centre;
        const double s = x == 0.0 ? 2 * fc : std::sin(2 * std::numbers::pi * fc * x) / (std::numbers::pi * x);
        const double r = 2.0 * static_cast<double>(i) / (static_cast<double>(n) - 1.0) - 1.0;
        proto[i] = s * bessel_i0(q.kaiser_beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b * L_;
    }
    // Phase p uses proto[p + k*L], k = 0..taps-1, applied to x[base - k]. Store reversed so the
    // inner loop walks history forwards.
    table_.assign(n, 0.0);
    for (std::uint32_t p = 0; p < L_; ++p)
        for (int k = 0; k < taps_; ++k)
            table_[static_cast<std::size_t>(p) * taps_ + static_cast<std::size_t>(taps_ - 1 - k)] =
                proto[p + static_cast<std::size_t>(k) * L_];

    history_.assign(static_cast<std::size_t>(channels_) * 2 * taps_, 0.0);
    reset();
    return true;
}

void Resampler::reset() noexcept {
    std::fill(history_.begin(), history_.end(), 0.0);
    hist_pos_ = 0;
    phase_acc_ = 0;
}

std::size_t Resampler::max_output(std::size_t in_frames) const noexcept {
    return (in_frames * L_) / M_ + 2;
}

std::size_t Resampler::process(const double* const* in, std::size_t in_frames, double* const* out) noexcept {
    const std::size_t taps = static_cast<std::size_t>(taps_);
    std::size_t produced = 0;
    for (std::size_t i = 0; i < in_frames; ++i) {
        // Append one input frame to every channel's doubled ring.
        for (std::uint32_t c = 0; c < channels_; ++c) {
            double* h = history_.data() + static_cast<std::size_t>(c) * 2 * taps;
            h[hist_pos_] = h[hist_pos_ + taps] = in[c][i];
        }
        hist_pos_ = (hist_pos_ + 1) % taps;
        // Emit every output whose position falls within this input sample.
        while (phase_acc_ < L_) {
            const double* coef = table_.data() + phase_acc_ * taps;
            for (std::uint32_t c = 0; c < channels_; ++c) {
                const double* h = history_.data() + static_cast<std::size_t>(c) * 2 * taps + hist_pos_;
                double acc = 0.0;
                for (std::size_t k = 0; k < taps; ++k) acc += coef[k] * h[k];
                out[c][produced] = acc;
            }
            ++produced;
            phase_acc_ += M_;
        }
        phase_acc_ -= L_;
    }
    return produced;
}

} // namespace res::dsp
