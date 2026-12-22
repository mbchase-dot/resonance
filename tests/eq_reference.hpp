#pragma once
// EQ references that share no code with the engine.
//
// reference_response(): the exact complex response, from each filter's analogue prototype H(s)
// (Audio EQ Cookbook; Butterworth from its pole positions) under the bilinear transform:
// H(z = e^jw) = H(s = j tan(w/2) / tan(w0/2)). No digital coefficients are involved.
//
// ReferenceBand: one band run in long double, redesigned from the cookbook formulas (with sin,
// cos and pow) on every sample. This is the reference for zipper noise.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>

#include "res/dsp/biquad.hpp"

namespace res::test {

inline std::complex<double> reference_response(const dsp::FilterSpec& f, double freq_hz, double fs) {
    using C = std::complex<double>;
    using T = dsp::FilterType;
    constexpr double pi = std::numbers::pi;
    const C s(0.0, std::tan(pi * freq_hz / fs) / std::tan(pi * f.freq_hz / fs));
    const double A = std::pow(10.0, f.gain_db / 40.0), q = f.q;
    switch (f.type) {
    case T::Peak: return (s * s + s * (A / q) + 1.0) / (s * s + s / (A * q) + 1.0);
    case T::LowShelf:
    case T::HighShelf: { // q is the shelf slope S
        const double k = std::sqrt(A) * std::sqrt((A + 1 / A) * (1 / q - 1) + 2);
        const C up = s * s + k * s + A, down = A * s * s + k * s + 1.0;
        return f.type == T::LowShelf ? A * up / down : A * down / up;
    }
    case T::Notch: return (s * s + 1.0) / (s * s + s / q + 1.0);
    case T::BandPass: return (s / q) / (s * s + s / q + 1.0);
    case T::AllPass: return (s * s - s / q + 1.0) / (s * s + s / q + 1.0);
    case T::LowPass:
    case T::HighPass: {
        const C p = f.type == T::LowPass ? s : 1.0 / s;
        if (f.slope_db == 12) return 1.0 / (p * p + p / q + 1.0);
        const int n = f.slope_db / 6;
        C h(1.0, 0.0);
        for (int k = 1; k <= n; ++k) h /= p - std::polar(1.0, pi * (2 * k + n - 1) / (2 * n));
        return h;
    }
    }
    return {};
}

inline double reference_db(const dsp::FilterSpec& f, double freq_hz, double fs) {
    return 20.0 * std::log10(std::max(std::abs(reference_response(f, freq_hz, fs)), 1e-30));
}

class ReferenceBand {
public:
    // Designs for these values, then filters one sample.
    double process(double x, const dsp::FilterSpec& f, double fs) {
        using R = long double;
        using T = dsp::FilterType;
        constexpr R pi = std::numbers::pi_v<R>;
        const R w = 2 * pi * R(f.freq_hz) / R(fs), cw = std::cos(w), sw = std::sin(w);
        const R A = std::pow(R(10), R(f.gain_db) / 40);
        const bool pass = f.type == T::LowPass || f.type == T::HighPass;
        const int n = pass ? f.slope_db / 6 : 2; // order; even orders only
        R y = x;
        for (int i = 0; i < n / 2; ++i) {
            const R q = pass && n > 2 ? 1 / (2 * std::cos(pi * (2 * i + 1) / (2 * n))) : R(f.q);
            const R al = sw / (2 * q);
            R b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
            const R sh = 2 * std::sqrt(A) * (sw / 2 * std::sqrt((A + 1 / A) * (1 / R(f.q) - 1) + 2));
            switch (f.type) {
            case T::Peak:
                b0 = 1 + al * A; b1 = -2 * cw; b2 = 1 - al * A;
                a0 = 1 + al / A; a1 = -2 * cw; a2 = 1 - al / A;
                break;
            case T::LowShelf:
                b0 = A * ((A + 1) - (A - 1) * cw + sh); b1 = 2 * A * ((A - 1) - (A + 1) * cw); b2 = A * ((A + 1) - (A - 1) * cw - sh);
                a0 = (A + 1) + (A - 1) * cw + sh; a1 = -2 * ((A - 1) + (A + 1) * cw); a2 = (A + 1) + (A - 1) * cw - sh;
                break;
            case T::HighShelf:
                b0 = A * ((A + 1) + (A - 1) * cw + sh); b1 = -2 * A * ((A - 1) + (A + 1) * cw); b2 = A * ((A + 1) + (A - 1) * cw - sh);
                a0 = (A + 1) - (A - 1) * cw + sh; a1 = 2 * ((A - 1) - (A + 1) * cw); a2 = (A + 1) - (A - 1) * cw - sh;
                break;
            case T::LowPass:
                b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = (1 - cw) / 2;
                a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al;
                break;
            case T::HighPass:
                b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2;
                a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al;
                break;
            default: break; // not needed by the tests
            }
            auto& z = z_[static_cast<std::size_t>(i)];
            const R out = b0 / a0 * y + z[0];
            z[0] = b1 / a0 * y - a1 / a0 * out + z[1];
            z[1] = b2 / a0 * y - a2 / a0 * out;
            y = out;
        }
        return static_cast<double>(y);
    }

private:
    std::array<std::array<long double, 2>, 4> z_{};
};

} // namespace res::test
