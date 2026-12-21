#include "res/dsp/biquad.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace res::dsp {

namespace {
constexpr double kPi = std::numbers::pi;

// All designs are the RBJ cookbook's (bilinear transform), written with s = sin(w0/2) and
// c = cos(w0/2): 1 - cos w0 = 2s^2 loses no precision at low frequencies, and tan(w0/2) = s/c.
// Numerator and denominator are multiplied through (by 2Q, or 2QA for a peak) to leave a
// single division, because parameter ramps design one filter per sample.

// First-order sections are stored as biquads with b2 = a2 = 0.
BiquadCoeffs first_order(FilterType t, double s, double c) noexcept {
    const double inv = 1.0 / (s + c);
    const double b = (t == FilterType::LowPass ? s : c) * inv;
    return {b, t == FilterType::LowPass ? b : -b, 0.0, (s - c) * inv, 0.0};
}

// Coefficients for a filter that is an exact wire at A = 1: written as the denominator plus a
// difference that is exactly zero there.
BiquadCoeffs around_unity(double b0, double b1, double b2, double a0, double a1, double a2) noexcept {
    const double inv = 1.0 / a0;
    return {1.0 + (b0 - a0) * inv, a1 * inv + (b1 - a1) * inv, a2 * inv + (b2 - a2) * inv, a1 * inv, a2 * inv};
}

// two_q is 2Q; for shelves 2S, where S is the shelf slope (1 = steepest without overshoot;
// above 1 the shelf overshoots, which imported "LSC ... Q" filters need).
BiquadCoeffs second_order(FilterType t, double s, double c, double two_q, double A) noexcept {
    const double sw = 2.0 * s * c, cw = 1.0 - 2.0 * s * s;
    switch (t) {
    case FilterType::Peak: {
        const double d = two_q * A, a1 = -2.0 * cw * d;
        return around_unity(d + sw * A * A, a1, d - sw * A * A, d + sw, a1, d - sw);
    }
    case FilterType::LowShelf:
    case FilterType::HighShelf: {
        // S is clamped to [0.05, 50]. The square root's argument is A / Q^2, where Q is the shelf's
        // resonance. A large S with a large gain makes it zero or negative: poles on the unit
        // circle, a filter that never stops ringing. Q therefore ends at kMaxShelfQ.
        // root = 2 sqrt(A) alpha.
        const double slope = std::clamp(0.5 * two_q, 0.05, 50.0);
        const double root = sw * std::sqrt(std::max(((A * A + 1.0) * (1.0 - slope) + 2.0 * A * slope) / slope,
                                                    A / (kMaxShelfQ * kMaxShelfQ)));
        const double k = t == FilterType::LowShelf ? cw : -cw;     // a high shelf mirrors a low one
        const double sign = t == FilterType::LowShelf ? 1.0 : -1.0;
        const double p = A + 1.0, m = A - 1.0;
        return around_unity(A * (p - m * k + root), sign * 2.0 * A * (m - p * k), A * (p - m * k - root),
                            p + m * k + root, sign * -2.0 * (m + p * k), p + m * k - root);
    }
    default: break;
    }
    const double inv = 1.0 / (two_q + sw);
    const double a1 = -2.0 * cw * two_q * inv, a2 = (two_q - sw) * inv, g = two_q * inv;
    switch (t) {
    case FilterType::LowPass: return {s * s * g, 2.0 * s * s * g, s * s * g, a1, a2};
    case FilterType::HighPass: return {c * c * g, -2.0 * c * c * g, c * c * g, a1, a2};
    case FilterType::Notch: return {g, a1, g, a1, a2};
    case FilterType::BandPass: return {sw * inv, 0.0, -sw * inv, a1, a2};
    case FilterType::AllPass: return {a2, a1, 1.0, a1, a2};
    default: return {};
    }
}

// Fills two_q with 2Q of each section of a pass filter (0 = first order); returns the count.
int pass_filter_sections(int slope_db, double q, std::array<double, kMaxSections>& two_q) noexcept {
    const int order = std::clamp(slope_db / 6, 1, 2 * kMaxSections);
    int count = 0;
    // Butterworth: pole pair k has Q = 1 / (2 cos(theta_k)), theta_k measured from the
    // negative real axis: (2k+1) pi / (2n) for even n, (k+1) pi / n for odd n (the odd
    // order's remaining real pole is the first-order section below).
    // At 12 dB/oct the single section uses the band's Q (0.7071 = Butterworth), so resonant
    // "LPQ/HPQ" filters from Equalizer APO files are exact. Steeper slopes are Butterworth.
    if (order == 2) {
        two_q[static_cast<std::size_t>(count++)] = 2.0 * q;
        return count;
    }
    for (int k = 0; k < order / 2; ++k) {
        const double theta = (order % 2 == 0) ? (2.0 * k + 1.0) * kPi / (2.0 * order) : (k + 1.0) * kPi / order;
        two_q[static_cast<std::size_t>(count++)] = 1.0 / std::cos(theta);
    }
    if (order % 2 == 1) two_q[static_cast<std::size_t>(count++)] = 0.0;
    return count;
}

bool is_pass(FilterType t) noexcept { return t == FilterType::LowPass || t == FilterType::HighPass; }
} // namespace

std::complex<double> BiquadCoeffs::response(double w) const noexcept {
    const std::complex<double> z1 = std::polar(1.0, -w);
    const std::complex<double> z2 = z1 * z1;
    return (b0 + b1 * z1 + b2 * z2) / (1.0 + a1 * z1 + a2 * z2);
}

std::complex<double> SectionSet::response(double w) const noexcept {
    std::complex<double> h{1.0, 0.0};
    for (int i = 0; i < count; ++i) h *= sections[static_cast<std::size_t>(i)].response(w);
    return h;
}

DesignRamp::DesignRamp(const FilterSpec& start, double freq_step_hz, double gain_step_db, double q_step,
                       double sample_rate) noexcept
    : type_(start.type), count_(1), q_(start.q), q_step_(q_step), two_q_{} {
    const double half_w = kPi * std::clamp(start.freq_hz, 1.0, kMaxDesignFreq * sample_rate) / sample_rate;
    const double half_step = kPi * freq_step_hz / sample_rate;
    sin_half_ = std::sin(half_w);
    cos_half_ = std::cos(half_w);
    sin_step_ = std::sin(half_step);
    cos_step_ = std::cos(half_step);
    amp_ = std::pow(10.0, start.gain_db / 40.0);
    amp_step_ = std::pow(10.0, gain_step_db / 40.0);
    if (is_pass(type_)) {
        count_ = pass_filter_sections(start.slope_db, std::max(start.q, kMinQ), two_q_);
    }
}

void DesignRamp::next(BiquadCoeffs* sections) noexcept {
    const double s = sin_half_ * cos_step_ + cos_half_ * sin_step_;
    cos_half_ = cos_half_ * cos_step_ - sin_half_ * sin_step_;
    sin_half_ = s;
    amp_ *= amp_step_;
    q_ += q_step_;
    const double two_q = 2.0 * std::max(q_, kMinQ);
    if (!is_pass(type_)) {
        sections[0] = second_order(type_, sin_half_, cos_half_, two_q, amp_);
        return;
    }
    if (count_ == 1 && two_q_[0] != 0.0) two_q_[0] = two_q; // 12 dB/oct: the band's own Q
    for (int i = 0; i < count_; ++i) {
        const double section_two_q = two_q_[static_cast<std::size_t>(i)];
        sections[i] = section_two_q == 0.0 ? first_order(type_, sin_half_, cos_half_)
                                           : second_order(type_, sin_half_, cos_half_, section_two_q, 1.0);
    }
}

SectionSet design(const FilterSpec& spec, double sample_rate) noexcept {
    SectionSet out;
    DesignRamp still(spec, 0.0, 0.0, 0.0, sample_rate);
    out.count = still.section_count();
    still.next(out.sections.data());
    return out;
}

double magnitude_db(const SectionSet& s, double freq_hz, double sample_rate) noexcept {
    const double w = 2.0 * kPi * freq_hz / sample_rate;
    return 20.0 * std::log10(std::max(std::abs(s.response(w)), 1e-30));
}

} // namespace res::dsp
