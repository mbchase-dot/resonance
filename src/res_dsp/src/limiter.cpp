#include "res/dsp/limiter.hpp"

#include <algorithm>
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

// One side of the symmetric filter that finds the points halfway between the samples of the
// doubled rate (the quarter-sample points). That signal only fills half its band, so 5 taps a
// side are flat within 0.0007 dB over all of it (least-maximum-error design).
constexpr std::array<double, 5> kQuarterFilter{0.6155306737648681, -0.1559138297612976, 0.0524051005953193,
                                               -0.0142307438601194, 0.0022458084143926};

// The same for the points an eighth of a sample from the known ones, where the signal fills only
// a quarter of its band: flat within 0.0004 dB.
constexpr std::array<double, 3> kEighthFilter{0.5904079793373213, -0.1046235917158492, 0.0142349800847162};

// Points above this share of the ceiling get the crest estimate: a crest is at most
// 1 / cos(22.5 deg) = 1.082 times the nearest of points a quarter sample apart.
constexpr double kRefineAbove = 0.9;

// find_peaks() places a peak to within one sample either way. The gain is at its target kSettle
// frames before that sample and stays there kHold frames, to one frame after it.
constexpr std::uint32_t kSettle = 1, kHold = 2;

// Amplitude of the sine through three equally spaced points of which the middle is the largest.
// Exact for a steady tone of any frequency.
double sine_crest(double left, double mid, double right) noexcept {
    const double cos_step = (left + right) / (2.0 * mid);
    const double sin2_step = 1.0 - cos_step * cos_step;
    if (sin2_step < 1e-12) return std::abs(mid);
    const double d = 0.5 * (right - left);
    return std::sqrt(mid * mid + d * d / sin2_step);
}

// The crest around p[0], the largest of p[-1], p[0] and p[1]. The points are a quarter sample
// apart, too far for a sine fit when several frequencies meet, so the fit uses the points halfway
// between them.
double crest(const double* p) noexcept {
    const auto halfway = [](const double* a) {
        return kEighthFilter[0] * (a[0] + a[1]) + kEighthFilter[1] * (a[-1] + a[2]) + kEighthFilter[2] * (a[-2] + a[3]);
    };
    const double left = halfway(p - 1), right = halfway(p), size = std::abs(p[0]);
    if (std::abs(left) > size) return sine_crest(p[-1], left, p[0]);
    if (std::abs(right) > size) return sine_crest(p[0], right, p[1]);
    return std::max(size, sine_crest(left, p[0], right));
}
} // namespace

void TruePeakLimiter::BoxAverage::open() noexcept {
    std::fill(values, values + length, 1.0);
    sum = static_cast<double>(length);
}

double TruePeakLimiter::BoxAverage::push(double v) noexcept {
    sum += v - values[pos];
    values[pos] = v;
    if (++pos == length) { // re-sum once per window to cancel floating-point drift
        pos = 0;
        sum = 0.0;
        for (std::uint32_t k = 0; k < length; ++k) sum += values[k];
    }
    return sum / static_cast<double>(length);
}

bool TruePeakLimiter::prepare(const StreamSpec& spec, Arena& arena) {
    if (spec.channels > kMaxChannels) return false;
    spec_ = spec;
    lookahead_ = std::max(kSettle + 1, static_cast<std::uint32_t>(std::lround(spec.sample_rate * lookahead_ms_ / 1000.0)));
    attack_ = lookahead_ - kSettle;
    box1_.length = attack_ / 2 + 1; // the two lengths add up to attack_ + 1, which spans attack_ frames
    box2_.length = attack_ + 1 - box1_.length;
    box1_.values = arena.allocate<double>(box1_.length);
    box2_.values = arena.allocate<double>(box2_.length);
    minq_cap_ = attack_ + kHold + 1;
    minq_val_ = arena.allocate<double>(minq_cap_);
    minq_idx_ = arena.allocate<std::uint64_t>(minq_cap_);
    if (!box1_.values || !box2_.values || !minq_val_ || !minq_idx_) return false;

    keep_ = std::max(latency_frames(), kTaps + kExtraMids);
    capacity_ = keep_ + 4 * kChunk;
    for (std::uint32_t c = 0; c < spec.channels; ++c) {
        channels_[c].history = arena.allocate<double>(capacity_);
        if (!channels_[c].history) return false;
    }

    // Windowed sinc (Kaiser, beta 5) at the half-sample point, with the cutoff at the input's
    // Nyquist frequency.
    constexpr double beta = 5.0;
    double sum = 0.0;
    for (std::uint32_t k = 0; k < kHalfTaps; ++k) {
        const double x = k + 0.5, r = x / kHalfTaps;
        half_taps_[k] = std::sin(std::numbers::pi * x) / (std::numbers::pi * x) * bessel_i0(beta * std::sqrt(1.0 - r * r)) / bessel_i0(beta);
        sum += 2.0 * std::abs(half_taps_[k]);
    }
    double quarter_sum = 0.0;
    for (const double g : kQuarterFilter) quarter_sum += std::abs(g);
    points_bound_ = std::max(sum, quarter_sum * (1.0 + sum)); // each quarter tap weighs a sample and a half-sample point

    // Once limiting, aim a little below the ceiling: the detector cannot see everything, and a
    // gain that moves bends the peaks it passes over, more so the shorter the look-ahead. Aim
    // lower still for a peak that makes the gain drop steeply. All measured on noise bursts and
    // clipped mixes. Steady sound lands 0.07 dB under the ceiling with a 1.5 ms look-ahead and
    // 0.19 dB with 0.5 ms (at 48 kHz).
    const double per_attack2 = 1.0 / (static_cast<double>(attack_) * attack_);
    aim_ = std::pow(10.0, -std::min(0.06 + 70.0 * per_attack2, 0.25) / 20.0);
    steep_margin_ = std::min(44.0 * per_attack2, 0.1);
    release_coeff_ = std::exp(-1.0 / (spec.sample_rate * release_ms_ / 1000.0));
    reset();
    return true;
}

void TruePeakLimiter::reset() noexcept {
    for (std::uint32_t c = 0; c < spec_.channels; ++c) {
        Channel& ch = channels_[c];
        std::fill(ch.history, ch.history + capacity_, 0.0);
        ch.mids_ready = false;
        ch.quiet_frames = 0;
    }
    end_ = keep_;
    set_quiet_level();
    box1_.open();
    box2_.open();
    box1_.pos = box2_.pos = 0;
    minq_head_ = minq_tail_ = 0;
    t_ = 0;
    env_ = last_gain_ = 1.0;
    open_frames_ = attack_;
}

void TruePeakLimiter::set_quiet_level() noexcept {
    quiet_level_ = kRefineAbove * ceiling_ / points_bound_;
    for (Channel& c : channels_) c.quiet_frames = 0; // counted against the old level
}

void TruePeakLimiter::set_param(ParamId id, double v) noexcept {
    if (!std::isfinite(v)) return; // keep the last good value
    switch (id) {
    case kCeilingDb:
        ceiling_ = std::pow(10.0, std::clamp(v, -12.0, 0.0) / 20.0);
        set_quiet_level();
        break;
    case kReleaseMs:
        release_ms_ = std::clamp(v, 10.0, 1000.0);
        if (spec_.sample_rate > 0) release_coeff_ = std::exp(-1.0 / (spec_.sample_rate * release_ms_ / 1000.0));
        break;
    case kLookaheadMs: lookahead_ms_ = std::clamp(v, 0.5, 5.0); break; // takes effect on next prepare()
    default: break;
    }
}

// Adds the next input frames to each channel's history.
void TruePeakLimiter::append(Block& block, std::uint32_t start, std::uint32_t frames, std::uint32_t channels) noexcept {
    if (end_ + frames > capacity_) { // full: move what is still needed to the front
        for (std::uint32_t c = 0; c < spec_.channels; ++c) {
            double* h = channels_[c].history;
            std::copy(h + end_ - keep_, h + end_, h);
        }
        end_ = keep_;
    }
    for (std::uint32_t c = 0; c < channels; ++c) {
        const double* in = block.channel(c).data() + start;
        double* out = channels_[c].history + end_;
        bool loud = false;
        for (std::uint32_t i = 0; i < frames; ++i) {
            out[i] = clean_sample(in[i]);
            loud = loud || std::abs(out[i]) > quiet_level_;
        }
        // Capped at what find_peaks() asks for, so the count cannot overflow.
        channels_[c].quiet_frames = loud ? 0 : std::min(channels_[c].quiet_frames + frames, kChunk + kTaps + kExtraMids);
    }
    end_ += frames;
}

// Raises peaks[i] to the true peak around the sample kDetectDelay + 1 frames before new sample i
// (from half a sample before it to a quarter after it), if that is over the ceiling. Returns
// whether any was.
bool TruePeakLimiter::find_peaks(Channel& c, std::uint32_t frames, double* peaks) const noexcept {
    if (c.quiet_frames >= frames + kTaps + kExtraMids) { // every sample the points below depend on
        c.mids_ready = false;
        return false;
    }

    // Half-sample points: mids[kExtraMids + i] is halfway between newest[i] and newest[i + 1].
    const double* newest = c.history + end_ - frames - kHalfTaps;
    std::array<double, kExtraMids + kChunk> mids{};
    if (c.mids_ready) std::copy(c.mids.begin(), c.mids.end(), mids.begin());
    const std::uint32_t first = c.mids_ready ? kExtraMids : 0;
    const std::size_t count = kExtraMids + frames - first;
    double* out = mids.data() + first;
    // Four taps at a time over all points: compilers turn this loop into vector code.
    for (std::uint32_t k = 0; k < kHalfTaps; k += 4) {
        const double t0 = half_taps_[k], t1 = half_taps_[k + 1], t2 = half_taps_[k + 2], t3 = half_taps_[k + 3];
        const double* l = newest + first - kExtraMids - k - 3;
        const double* r = newest + first - kExtraMids + k + 1;
        for (std::size_t i = 0; i < count; ++i)
            out[i] += t0 * (l[i + 3] + r[i]) + t1 * (l[i + 2] + r[i + 1]) + t2 * (l[i + 1] + r[i + 2]) + t3 * (l[i] + r[i + 3]);
    }
    std::copy_n(mids.begin() + frames, kExtraMids, c.mids.begin());
    c.mids_ready = true;

    // Frame i is about sample x[i]; m[i] is the point half a sample after it. The points a quarter
    // before (q3) and after (q1) that follow from their neighbours at twice the rate.
    const double* x = newest - 2;
    const double* m = mids.data() + kExtraMids - 2;
    std::array<double, kChunk + 2> q1{}, q3{}; // [i] belongs to sample x[i - 2]
    const auto [g0, g1, g2, g3, g4] = kQuarterFilter;
    for (std::size_t i = 0; i < frames + std::size_t{2}; ++i) {
        const double *a = x + i - 2, *b = m + i - 2;
        q1[i] = g0 * (a[0] + b[0]) + g1 * (b[-1] + a[1]) + g2 * (a[-1] + b[1]) + g3 * (b[-2] + a[2]) + g4 * (a[-2] + b[2]);
        q3[i] = g0 * (b[0] + a[1]) + g1 * (a[0] + b[1]) + g2 * (b[-1] + a[2]) + g3 * (a[-1] + b[2]) + g4 * (b[-2] + a[3]);
    }

    bool over = false;
    const double refine = kRefineAbove * ceiling_;
    for (std::uint32_t i = 0; i < frames; ++i) {
        const double *a = x + i, *b = m + i, *p1 = q1.data() + i + 2, *p3 = q3.data() + i + 2;
        if (std::max({std::abs(b[-1]), std::abs(p3[-1]), std::abs(a[0]), std::abs(p1[0])}) <= refine) continue;
        const double pts[] = {p3[-2], a[-1], p1[-1], b[-1], p3[-1], a[0], p1[0], b[0], p3[0], a[1]};
        for (int j = 3; j <= 6; ++j) {
            const double size = std::abs(pts[j]);
            if (size <= refine || size <= kRefineAbove * peaks[i]) continue; // no crest here can matter
            const bool top = size >= std::abs(pts[j - 1]) && size >= std::abs(pts[j + 1]);
            const double peak = top ? crest(pts + j) : size;
            if (peak <= ceiling_) continue;
            peaks[i] = std::max(peaks[i], peak);
            over = true;
        }
    }
    return over;
}

// Takes the peak that leaves the delay line lookahead_ - 1 frames from now; returns the gain for
// the frame that leaves it now.
double TruePeakLimiter::next_gain(double peak) noexcept {
    const bool open = open_frames_ == attack_; // nothing left of earlier peaks
    if (open && peak <= ceiling_) return 1.0;

    // 1. Required gain, sliding minimum over the look-ahead window.
    double need = peak > ceiling_ ? aim_ * ceiling_ / peak : 1.0;
    if (need < last_gain_) need *= 1.0 - steep_margin_ * (1.0 - need / last_gain_);
    const auto after = [this](std::uint32_t at) { return at + 1 == minq_cap_ ? 0 : at + 1; }; // cheaper than %
    while (minq_head_ != minq_tail_) {
        const std::uint32_t last = (minq_tail_ == 0 ? minq_cap_ : minq_tail_) - 1;
        if (minq_val_[last] < need) break;
        minq_tail_ = last;
    }
    minq_val_[minq_tail_] = need;
    minq_idx_[minq_tail_] = t_;
    minq_tail_ = after(minq_tail_);
    while (minq_idx_[minq_head_] + attack_ + kHold <= t_) minq_head_ = after(minq_head_);
    const double held = minq_val_[minq_head_];
    ++t_;

    // 2. Instant attack, exponential release, then the two averages.
    env_ = held < env_ ? held : held + release_coeff_ * (env_ - held);
    if (env_ > 1.0 - 1e-9) env_ = 1.0; // settle exactly, so quiet audio passes unaltered
    last_gain_ = std::min(box2_.push(box1_.push(env_)), 1.0);
    open_frames_ = env_ == 1.0 ? open_frames_ + 1 : 0;
    if (open_frames_ == attack_) last_gain_ = 1.0; // the averages hold nothing but ones now
    return last_gain_;
}

void TruePeakLimiter::process(Block& block) noexcept {
    const std::uint32_t channels = std::min(block.channel_count(), spec_.channels);
    for (std::uint32_t start = 0; start < block.frames(); start += kChunk) {
        const std::uint32_t frames = std::min(kChunk, block.frames() - start);
        append(block, start, frames, channels);

        // True peak of each frame, linked across channels.
        std::array<double, kChunk> peaks{};
        bool over = false;
        for (std::uint32_t c = 0; c < channels; ++c) over = find_peaks(channels_[c], frames, peaks.data()) || over;

        std::array<double, kChunk> gain;
        gain.fill(1.0);
        if (over || open_frames_ < attack_) // else next_gain() would only return ones
            for (std::uint32_t i = 0; i < frames; ++i) gain[i] = next_gain(peaks[i]);

        for (std::uint32_t c = 0; c < channels; ++c) {
            const double* delayed = channels_[c].history + end_ - frames - latency_frames();
            double* out = block.channel(c).data() + start;
            for (std::uint32_t i = 0; i < frames; ++i) out[i] = delayed[i] * gain[i];
        }
    }
}

double TruePeakLimiter::gain_reduction_db() const noexcept { return -20.0 * std::log10(std::max(last_gain_, 1e-9)); }

EffectInfo TruePeakLimiter::info() const {
    return {"core.limiter", "Limiter", kParams, {}, kCeilingDb, latency_frames()};
}

} // namespace res::dsp
