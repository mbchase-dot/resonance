#include "res/dsp/limiter.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "res/dsp/sample_guard.hpp"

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

// Points above this share of the ceiling get the crest estimate: a crest is at most
// 1 / cos(22.5 deg) = 1.082 times the nearest of points a quarter sample apart.
constexpr double kRefineAbove = 0.9;

// Once limiting, aim 0.05 dB below the ceiling: the moving gain and what the detector cannot
// see add a few hundredths of a dB.
constexpr double kMargin = 0.99426; // -0.05 dB

// Frames held by the sliding minimum on top of the look-ahead: the crest between two samples
// must hold the gain down for both of them.
constexpr std::uint32_t kWindowExtra = 2;

// Amplitude of the sine through three equally spaced points of which the middle is the largest.
// Exact for a steady tone of any frequency.
double sine_crest(double left, double mid, double right) noexcept {
    const double cos_step = (left + right) / (2.0 * mid);
    const double sin2_step = 1.0 - cos_step * cos_step;
    if (sin2_step < 1e-12) return std::abs(mid);
    const double d = 0.5 * (right - left);
    return std::sqrt(mid * mid + d * d / sin2_step);
}
} // namespace

bool TruePeakLimiter::prepare(const StreamSpec& spec, Arena& arena) {
    spec_ = spec;
    lookahead_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(spec.sample_rate * lookahead_ms_ / 1000.0)));
    const std::uint32_t ch = spec.channels;
    delay_len_ = lookahead_ + kDetectDelay;
    delay_ = arena.allocate<double>(static_cast<std::size_t>(delay_len_) * ch);
    hist_ = arena.allocate<double>(static_cast<std::size_t>(2 * kTapsPerPhase) * ch);
    last_point_ = arena.allocate<double>(ch);
    minq_cap_ = lookahead_ + kWindowExtra + 1;
    minq_val_ = arena.allocate<double>(minq_cap_);
    minq_idx_ = arena.allocate<std::uint64_t>(minq_cap_);
    box_ = arena.allocate<double>(lookahead_);
    if (!delay_ || !hist_ || !last_point_ || !minq_val_ || !minq_idx_ || !box_) return false;

    // Windowed-sinc interpolator (Kaiser, beta 7: images 70 dB down). Its cutoff is the input's
    // Nyquist frequency, 0.5 / kOversample cycles per sample at the oversampled rate, and it is
    // centred on a tap, so phase 0 is a pure delay (kDetectDelay) and needs no computing.
    constexpr double beta = 7.0, half_span = kOversample * kTapsPerPhase / 2.0, cutoff = 0.5 / kOversample;
    const auto tap = [=](int k, int phase) { // k = 0 is the oldest sample
        const double x = half_span - kOversample * (k + 1) + phase; // never 0 for phase > 0
        const double arg = 2.0 * std::numbers::pi * cutoff * x, r = x / half_span;
        return std::sin(arg) / arg * bessel_i0(beta * std::sqrt(1.0 - r * r)) / bessel_i0(beta);
    };
    for (int k = 0; k < kTapsPerPhase / 2; ++k) {
        const double t1 = tap(k, 1), t3 = tap(k, 3); // t3 is phase 1's tap at the mirrored position
        taps_[k] = {tap(k, 2), 0.5 * (t1 + t3), 0.5 * (t1 - t3)};
    }
    release_coeff_ = std::exp(-1.0 / (spec.sample_rate * release_ms_ / 1000.0));
    reset();
    return true;
}

void TruePeakLimiter::reset() noexcept {
    const std::uint32_t ch = spec_.channels;
    std::fill(delay_, delay_ + static_cast<std::size_t>(delay_len_) * ch, 0.0);
    std::fill(hist_, hist_ + static_cast<std::size_t>(2 * kTapsPerPhase) * ch, 0.0);
    std::fill(last_point_, last_point_ + ch, 0.0);
    std::fill(box_, box_ + lookahead_, 1.0);
    box_sum_ = static_cast<double>(lookahead_);
    delay_pos_ = hist_pos_ = box_pos_ = 0;
    minq_head_ = minq_tail_ = 0;
    t_ = 0;
    env_ = last_gain_ = 1.0;
}

void TruePeakLimiter::set_param(ParamId id, double v) noexcept {
    if (!std::isfinite(v)) return; // keep the last good value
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

double TruePeakLimiter::frame_peak(double x, std::uint32_t channel) noexcept {
    // The history is stored twice, so its last kTapsPerPhase samples are always contiguous.
    double* h = hist_ + static_cast<std::size_t>(channel) * 2 * kTapsPerPhase;
    h[hist_pos_] = h[hist_pos_ + kTapsPerPhase] = x;
    const double* oldest = h + hist_pos_ + 1;

    // Interleaved accumulators, so the additions don't all wait on each other.
    std::array<double, 2> half{}, even{}, odd{};
    for (int k = 0; k < kTapsPerPhase / 2; k += 2) {
        for (int j = 0; j < 2; ++j) {
            const double a = oldest[k + j], b = oldest[kTapsPerPhase - 1 - k - j];
            const Taps& t = taps_[k + j];
            const auto lane = static_cast<std::size_t>(j);
            half[lane] += t.half * (a + b);
            even[lane] += t.even * (a + b);
            odd[lane] += t.odd * (a - b);
        }
    }
    const double e = even[0] + even[1], o = odd[0] + odd[1];

    // Four points a quarter sample apart, with a neighbour on each side.
    const double* centre = oldest + kTapsPerPhase - 1 - kDetectDelay;
    const double pts[kOversample + 2] = {last_point_[channel], centre[0], e + o, half[0] + half[1], e - o, centre[1]};
    last_point_[channel] = e - o;

    double peak = 0.0;
    for (int i = 1; i <= kOversample; ++i) {
        const double m = std::abs(pts[i]);
        peak = std::max(peak, m);
        // The crest can lie between two points, up to 0.7 dB above them near Nyquist.
        if (m > kRefineAbove * ceiling_ && m >= std::abs(pts[i - 1]) && m >= std::abs(pts[i + 1]))
            peak = std::max(peak, sine_crest(pts[i - 1], pts[i], pts[i + 1]));
    }
    return peak;
}

void TruePeakLimiter::process(Block& block) noexcept {
    const std::uint32_t ch = std::min(block.channel_count(), spec_.channels);
    const std::uint32_t frames = block.frames();
    for (std::uint32_t i = 0; i < frames; ++i) {
        // 1. True peak of this frame, linked across channels.
        double peak = 0.0;
        for (std::uint32_t c = 0; c < ch; ++c) {
            double& x = block.channel(c)[i];
            x = audio_or_zero(x);
            peak = std::max(peak, frame_peak(x, c));
        }
        hist_pos_ = (hist_pos_ + 1) % kTapsPerPhase;

        // 2. Required gain, sliding minimum over the look-ahead window.
        const double need = peak > ceiling_ ? kMargin * ceiling_ / peak : 1.0;
        while (minq_head_ != minq_tail_) {
            const std::uint32_t last = (minq_tail_ + minq_cap_ - 1) % minq_cap_;
            if (minq_val_[last] < need) break;
            minq_tail_ = last;
        }
        minq_val_[minq_tail_] = need;
        minq_idx_[minq_tail_] = t_;
        minq_tail_ = (minq_tail_ + 1) % minq_cap_;
        while (minq_idx_[minq_head_] + lookahead_ + kWindowExtra <= t_) minq_head_ = (minq_head_ + 1) % minq_cap_;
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
