#include "res/dsp/auto_preamp.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <vector>

namespace res::dsp {

namespace {
constexpr double kPi = std::numbers::pi;

bool finite(const FilterSpec& f) noexcept {
    return std::isfinite(f.freq_hz) && std::isfinite(f.gain_db) && std::isfinite(f.q);
}

// The EQ holds values outside its range at the limits, and design() may not be stable beyond them.
FilterSpec as_the_eq_runs_it(FilterSpec f) noexcept {
    f.freq_hz = std::clamp(f.freq_hz, kMinFreqHz, kMaxFreqHz);
    f.gain_db = std::clamp(f.gain_db, -kMaxGainDb, kMaxGainDb);
    f.q = std::clamp(f.q, kMinQ, kMaxQ);
    return f;
}

// |c0 + c1 z^-1 + c2 z^-2|^2 on the unit circle.
double power(double c0, double c1, double c2, std::complex<double> z1) noexcept {
    return std::norm(c0 + z1 * (c1 + z1 * c2));
}

double curve_db(const std::vector<BiquadCoeffs>& sections, double w) noexcept {
    const std::complex<double> z1 = std::polar(1.0, -w);
    double db = 0.0;
    for (const auto& s : sections)
        db += 10.0 * std::log10(std::max(power(s.b0, s.b1, s.b2, z1), 1e-300) / power(1.0, s.a1, s.a2, z1));
    return db;
}

// Adds search points around the roots of c0 z^2 + c1 z + c2. A root at radius r and angle t
// makes a peak (pole) or dip (zero) at t that is about |1 - r| wide, so points spaced in
// proportion to that width resolve the feature however narrow it is.
void add_points_near_roots(double c0, double c1, double c2, std::vector<double>& points) {
    if (c0 == 0.0) return; // at most a very wide feature: the base grid covers it
    const std::complex<double> d = std::sqrt(std::complex<double>(c1 * c1 - 4.0 * c0 * c2, 0.0));
    for (const auto root : {(-c1 + d) / (2.0 * c0), (-c1 - d) / (2.0 * c0)}) {
        if (root.imag() < 0.0) continue; // the mirror image of one already done
        const double angle = std::arg(root), width = std::abs(1.0 - std::abs(root));
        points.push_back(angle);
        for (double step = width / 8.0; step < kPi && step > 0.0 && step < 100.0 * width; step *= std::numbers::sqrt2) {
            points.push_back(angle - step);
            points.push_back(angle + step);
        }
    }
}

// Highest value of the curve between lo and hi, which bracket one maximum (golden section).
double refine(const std::vector<BiquadCoeffs>& sections, double lo, double hi) noexcept {
    constexpr double g = 0.6180339887498949;
    double a = hi - g * (hi - lo), b = lo + g * (hi - lo);
    double fa = curve_db(sections, a), fb = curve_db(sections, b);
    for (int i = 0; i < 30; ++i) { // narrows the bracket about 2,000,000 times
        if (fa < fb) {
            lo = a;
            a = b;
            fa = fb;
            b = lo + g * (hi - lo);
            fb = curve_db(sections, b);
        } else {
            hi = b;
            b = a;
            fb = fa;
            a = hi - g * (hi - lo);
            fa = curve_db(sections, a);
        }
    }
    return std::max(fa, fb);
}
} // namespace

double max_boost_db(std::span<const FilterSpec> filters, double sample_rate) {
    if (!std::isfinite(sample_rate) || sample_rate <= 0.0) return 0.0;
    std::vector<BiquadCoeffs> sections;
    for (const auto& f : filters) {
        if (!finite(f)) continue;
        const SectionSet s = design(as_the_eq_runs_it(f), sample_rate);
        sections.insert(sections.end(), s.sections.begin(), s.sections.begin() + s.count);
    }
    if (sections.empty()) return 0.0;

    // Angular frequencies to look at: a twelfth-octave grid from 1 Hz for the broad shapes, plus
    // clusters around every pole and zero for the narrow ones.
    std::vector<double> points{0.0, kPi};
    for (double w = 2.0 * kPi / sample_rate; w < kPi; w *= std::exp2(1.0 / 12.0)) points.push_back(w);
    for (const auto& s : sections) {
        add_points_near_roots(1.0, s.a1, s.a2, points);
        add_points_near_roots(s.b0, s.b1, s.b2, points);
    }
    for (double& w : points) w = std::clamp(w, 0.0, kPi);
    std::sort(points.begin(), points.end());
    points.erase(std::unique(points.begin(), points.end()), points.end());

    std::vector<double> db(points.size());
    std::transform(points.begin(), points.end(), db.begin(), [&](double w) { return curve_db(sections, w); });
    const double highest = *std::max_element(db.begin(), db.end());

    // The points are dense enough that the true maximum sits next to one within 3 dB of the top.
    double best = std::max(highest, 0.0);
    for (std::size_t i = 0; i < db.size(); ++i) {
        const double left = i > 0 ? db[i - 1] : db[i], right = i + 1 < db.size() ? db[i + 1] : db[i];
        if (db[i] < highest - 3.0 || db[i] < left || db[i] < right) continue;
        if (db[i] - left < 1e-6 && db[i] - right < 1e-6) continue; // a plateau: nothing to gain
        best = std::max(best, refine(sections, points[i > 0 ? i - 1 : i], points[i + 1 < db.size() ? i + 1 : i]));
    }
    return best;
}

double auto_preamp_db(std::span<const FilterSpec> filters, double sample_rate, std::optional<double> override_db) {
    if (override_db && std::isfinite(*override_db)) return *override_db;
    return 0.0 - max_boost_db(filters, sample_rate); // not -x: that would give -0.0 for a flat curve
}

} // namespace res::dsp
