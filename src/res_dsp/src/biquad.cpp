#include "res/dsp/biquad.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace res::dsp {

namespace {
constexpr double kPi = std::numbers::pi;

BiquadCoeffs normalise(double b0, double b1, double b2, double a0, double a1, double a2) noexcept {
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

// First-order sections are stored as biquads with b2 = a2 = 0 (bilinear transform).
BiquadCoeffs first_order_lp(double w0) noexcept {
    const double k = std::tan(w0 / 2.0);
    return normalise(k, k, 0.0, k + 1.0, k - 1.0, 0.0);
}
BiquadCoeffs first_order_hp(double w0) noexcept {
    const double k = std::tan(w0 / 2.0);
    return normalise(1.0, -1.0, 0.0, k + 1.0, k - 1.0, 0.0);
}

// RBJ shelf alpha from slope S. S is clamped to [0.05, 50] and the square root's
// argument to >= 0 (large S with large gain has no real solution).
double shelf_alpha(double sw, double A, double s) noexcept {
    s = std::clamp(s, 0.05, 50.0);
    return sw / 2.0 * std::sqrt(std::max((A + 1 / A) * (1 / s - 1) + 2, 0.0));
}

BiquadCoeffs rbj(FilterType t, double w0, double q, double gain_db) noexcept {
    const double cw = std::cos(w0), sw = std::sin(w0);
    const double alpha = sw / (2.0 * q);
    const double A = std::pow(10.0, gain_db / 40.0);
    switch (t) {
    case FilterType::Peak:
        return normalise(1 + alpha * A, -2 * cw, 1 - alpha * A, 1 + alpha / A, -2 * cw, 1 - alpha / A);
    case FilterType::LowShelf: {
        // q is the shelf slope S (1 = steepest without overshoot; above 1 the shelf
        // overshoots, which imported "LSC ... Q" filters need).
        const double al = shelf_alpha(sw, A, q);
        const double t2 = 2 * std::sqrt(A) * al;
        return normalise(A * ((A + 1) - (A - 1) * cw + t2), 2 * A * ((A - 1) - (A + 1) * cw),
                         A * ((A + 1) - (A - 1) * cw - t2), (A + 1) + (A - 1) * cw + t2,
                         -2 * ((A - 1) + (A + 1) * cw), (A + 1) + (A - 1) * cw - t2);
    }
    case FilterType::HighShelf: {
        const double al = shelf_alpha(sw, A, q);
        const double t2 = 2 * std::sqrt(A) * al;
        return normalise(A * ((A + 1) + (A - 1) * cw + t2), -2 * A * ((A - 1) + (A + 1) * cw),
                         A * ((A + 1) + (A - 1) * cw - t2), (A + 1) - (A - 1) * cw + t2,
                         2 * ((A - 1) - (A + 1) * cw), (A + 1) - (A - 1) * cw - t2);
    }
    case FilterType::LowPass:
        return normalise((1 - cw) / 2, 1 - cw, (1 - cw) / 2, 1 + alpha, -2 * cw, 1 - alpha);
    case FilterType::HighPass:
        return normalise((1 + cw) / 2, -(1 + cw), (1 + cw) / 2, 1 + alpha, -2 * cw, 1 - alpha);
    case FilterType::Notch:
        return normalise(1, -2 * cw, 1, 1 + alpha, -2 * cw, 1 - alpha);
    case FilterType::BandPass:
        return normalise(alpha, 0, -alpha, 1 + alpha, -2 * cw, 1 - alpha);
    case FilterType::AllPass:
        return normalise(1 - alpha, -2 * cw, 1 + alpha, 1 + alpha, -2 * cw, 1 - alpha);
    }
    return {};
}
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

SectionSet design(const FilterSpec& spec, double sample_rate) noexcept {
    SectionSet out;
    const double f = std::clamp(spec.freq_hz, 1.0, 0.49 * sample_rate);
    const double w0 = 2.0 * kPi * f / sample_rate;
    const double q = std::max(spec.q, 0.025);

    if (spec.type == FilterType::LowPass || spec.type == FilterType::HighPass) {
        const int order = std::clamp(spec.slope_db / 6, 1, 2 * kMaxSections);
        const bool lp = spec.type == FilterType::LowPass;
        // Butterworth: pole pair k has Q = 1 / (2 cos(theta_k)), theta_k measured from the
        // negative real axis: (2k+1) pi / (2n) for even n, (k+1) pi / n for odd n (the odd
        // order's remaining real pole is the first-order section below).
        // At 12 dB/oct the single section uses spec.q (0.7071 = Butterworth), so resonant
        // "LPQ/HPQ" filters from Equalizer APO files are exact. Steeper slopes are Butterworth.
        if (order == 2) {
            out.sections[static_cast<std::size_t>(out.count++)] = rbj(spec.type, w0, q, 0.0);
            return out;
        }
        for (int k = 0; k < order / 2; ++k) {
            const double theta = (order % 2 == 0) ? (2.0 * k + 1.0) * kPi / (2.0 * order) : (k + 1.0) * kPi / order;
            out.sections[static_cast<std::size_t>(out.count++)] = rbj(spec.type, w0, 1.0 / (2.0 * std::cos(theta)), 0.0);
        }
        if (order % 2 == 1)
            out.sections[static_cast<std::size_t>(out.count++)] = lp ? first_order_lp(w0) : first_order_hp(w0);
        return out;
    }
    out.sections[0] = rbj(spec.type, w0, q, spec.gain_db);
    out.count = 1;
    return out;
}

double magnitude_db(const SectionSet& s, double freq_hz, double sample_rate) noexcept {
    const double w = 2.0 * kPi * freq_hz / sample_rate;
    return 20.0 * std::log10(std::max(std::abs(s.response(w)), 1e-30));
}

} // namespace res::dsp
