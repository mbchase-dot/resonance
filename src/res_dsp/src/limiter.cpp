#include "res/dsp/limiter.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace res::dsp {

namespace {
constexpr std::array<ParamInfo, 3> kParams{{
    {TruePeakLimiter::kCeilingDb, "Ceiling", "dBTP", -12.0, 0.0, -1.0, 0.0},
    {TruePeakLimiter::kReleaseMs, "Release", "ms", 10.0, 1000.0, 100.0, 0.0},
    {TruePeakLimiter::kLookaheadMs, "Look-ahead", "ms", 0.5, 5.0, 1.5, 0.0},
}};

double bessel_i0(double x) {
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 30; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
    }
    return sum;
}
} // namespace

bool TruePeakLimiter::prepare(const StreamSpec& spec, Arena& arena) {
    spec_ = spec;
    lookahead_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(spec.sample_rate * lookahead_ms_ / 1000.0)));
    const std::uint32_t ch = spec.channels;
    delay_len_ = lookahead_ + kDetectDelay;
    delay_ = arena.allocate<double>(static_cast<std::size_t>(delay_len_) * ch);
    hist_ = arena.allocate<double>(static_cast<std::size_t>(kTapsPerPhase) * ch);
    minq_cap_ = lookahead_ + 2;
    minq_val_ = arena.allocate<double>(minq_cap_);
    minq_idx_ = arena.allocate<std::uint64_t>(minq_cap_);
    box_ = arena.allocate<double>(lookahead_);
    if (!delay_ || !hist_ || !minq_val_ || !minq_idx_ || !box_) return false;

    // Polyphase windowed-sinc interpolator (Kaiser, beta 8), cutoff just below the original Nyquist.
    const int n = kOversample * kTapsPerPhase;
    const double beta = 8.0, center = (n - 1) / 2.0, cutoff = 0.95 / kOversample;
    for (int i = 0; i < n; ++i) {
        const double x = i - center;
        const double sinc = x == 0.0 ? 1.0 : std::sin(std::numbers::pi * 2 * cutoff * x) / (std::numbers::pi * 2 * cutoff * x);
        const double r = 2.0 * i / (n - 1) - 1.0;
        const double w = bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / bessel_i0(beta);
        phases_[i % kOversample][i / kOversample] = 2 * cutoff * kOversample * sinc * w;
    }
    release_coeff_ = std::exp(-1.0 / (spec.sample_rate * release_ms_ / 1000.0));
    reset();
    return true;
}

void TruePeakLimiter::reset() noexcept {
    const std::uint32_t ch = spec_.channels;
    std::fill(delay_, delay_ + static_cast<std::size_t>(delay_len_) * ch, 0.0);
    std::fill(hist_, hist_ + static_cast<std::size_t>(kTapsPerPhase) * ch, 0.0);
    std::fill(box_, box_ + lookahead_, 1.0);
    box_sum_ = static_cast<double>(lookahead_);
    delay_pos_ = hist_pos_ = box_pos_ = 0;
    minq_head_ = minq_tail_ = 0;
    t_ = 0;
    env_ = last_gain_ = 1.0;
}

void TruePeakLimiter::set_param(ParamId id, double v) noexcept {
    switch (id) {
    case kCeilingDb: ceiling_ = std::pow(10.0, std::clamp(v, -12.0, 0.0) / 20.0); break;
    case kReleaseMs:
        release_ms_ = std::clamp(v, 10.0, 1000.0);
        if (spec_.sample_rate > 0) release_coeff_ = std::exp(-1.0 / (spec_.sample_rate * release_ms_ / 1000.0));
        break;
    case kLookaheadMs: lookahead_ms_ = std::clamp(v, 0.5, 5.0); break; // takes effect on next prepare()
    default: break;
    }
}

void TruePeakLimiter::process(Block& block) noexcept {
    const std::uint32_t ch = std::min(block.channel_count(), spec_.channels);
    const std::uint32_t frames = block.frames();
    for (std::uint32_t i = 0; i < frames; ++i) {
        // 1. Push input into the interpolation history and estimate the true peak of this frame.
        double peak = 0.0;
        for (std::uint32_t c = 0; c < ch; ++c) {
            double* h = hist_ + static_cast<std::size_t>(c) * kTapsPerPhase;
            h[hist_pos_] = block.channel(c)[i];
            for (int p = 0; p < kOversample; ++p) {
                double acc = 0.0;
                std::uint32_t idx = hist_pos_;
                for (int k = 0; k < kTapsPerPhase; ++k) {
                    acc += phases_[p][k] * h[idx];
                    idx = idx == 0 ? kTapsPerPhase - 1 : idx - 1;
                }
                peak = std::max(peak, std::abs(acc));
            }
            // The sample at the interpolator's centre, aligned with the oversampled estimate.
            peak = std::max(peak, std::abs(h[(hist_pos_ + kTapsPerPhase - kDetectDelay) % kTapsPerPhase]));
        }
        hist_pos_ = (hist_pos_ + 1) % kTapsPerPhase;

        // 2. Required gain, sliding minimum over the look-ahead window.
        const double need = peak > ceiling_ ? ceiling_ / peak : 1.0;
        while (minq_head_ != minq_tail_) {
            const std::uint32_t last = (minq_tail_ + minq_cap_ - 1) % minq_cap_;
            if (minq_val_[last] < need) break;
            minq_tail_ = last;
        }
        minq_val_[minq_tail_] = need;
        minq_idx_[minq_tail_] = t_;
        minq_tail_ = (minq_tail_ + 1) % minq_cap_;
        while (minq_idx_[minq_head_] + lookahead_ < t_) minq_head_ = (minq_head_ + 1) % minq_cap_;
        const double held = minq_val_[minq_head_];
        ++t_;

        // 3. Instant attack, exponential release, then box average over the look-ahead.
        env_ = held < env_ ? held : held + release_coeff_ * (env_ - held);
        if (env_ > 1.0 - 1e-9) env_ = 1.0; // settle exactly, so quiet audio passes unaltered
        box_sum_ += env_ - box_[box_pos_];
        box_[box_pos_] = env_;
        box_pos_ = (box_pos_ + 1) % lookahead_;
        if (box_pos_ == 0) { // re-sum once per window to cancel floating-point drift
            box_sum_ = 0.0;
            for (std::uint32_t k = 0; k < lookahead_; ++k) box_sum_ += box_[k];
        }
        const double g = std::min(box_sum_ / static_cast<double>(lookahead_), 1.0);
        last_gain_ = g;

        // 4. Delay the audio by the look-ahead and apply the gain.
        for (std::uint32_t c = 0; c < ch; ++c) {
            double& slot = delay_[static_cast<std::size_t>(c) * delay_len_ + delay_pos_];
            const double delayed = slot;
            slot = block.channel(c)[i];
            block.channel(c)[i] = delayed * g;
        }
        delay_pos_ = (delay_pos_ + 1) % delay_len_;
    }
}

double TruePeakLimiter::gain_reduction_db() const noexcept { return -20.0 * std::log10(std::max(last_gain_, 1e-9)); }

EffectInfo TruePeakLimiter::info() const {
    return {"core.limiter", "Limiter", kParams, {}, kCeilingDb, lookahead_ + kDetectDelay};
}

} // namespace res::dsp
