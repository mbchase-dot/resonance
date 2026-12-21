#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <random>
#include <vector>

#include "res/dsp/limiter.hpp"

using namespace res::dsp;

namespace {
constexpr double kPi = std::numbers::pi;

// Independent true-peak meter: 8x oversampling with a long windowed sinc (not the limiter's filter).
double true_peak(const std::vector<double>& x) {
    const int os = 8, half = 64;
    double peak = 0;
    for (std::size_t n = static_cast<std::size_t>(half); n + static_cast<std::size_t>(half) < x.size(); ++n) {
        for (int p = 0; p < os; ++p) {
            const double frac = double(p) / os;
            double acc = 0;
            for (int k = -half + 1; k <= half; ++k) {
                const double t = double(k) - frac;
                const double sinc = t == 0 ? 1.0 : std::sin(kPi * t) / (kPi * t);
                const double w = 0.5 + 0.5 * std::cos(kPi * t / half);
                acc += x[n + static_cast<std::size_t>(k)] * sinc * w;
            }
            peak = std::max(peak, std::abs(acc));
        }
    }
    return peak;
}

std::vector<double> run(TruePeakLimiter& lim, const std::vector<double>& in) {
    std::vector<double> l = in, r = in;
    std::array<double*, 2> p{l.data(), r.data()};
    for (std::size_t off = 0; off < l.size(); off += 480) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(480, l.size() - off));
        std::array<double*, 2> q{p[0] + off, p[1] + off};
        Block b(q.data(), 2, n);
        lim.process(b);
    }
    return l;
}
} // namespace

TEST_CASE("Limiter passes quiet audio unchanged apart from its latency") {
    TruePeakLimiter lim;
    Arena a(1 << 16);
    REQUIRE(lim.prepare({48000, 2, 480}, a));
    std::vector<double> x(48000);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = 0.5 * std::sin(2 * kPi * 440 * double(i) / 48000);
    const auto y = run(lim, x);
    const auto d = lim.latency_frames();
    double err = 0;
    for (std::size_t i = d; i < x.size(); ++i) err = std::max(err, std::abs(y[i] - x[i - d]));
    CHECK(err == 0.0);
}

TEST_CASE("Limiter keeps true peaks under the ceiling for loud tones near Nyquist") {
    for (double fs : {44100.0, 48000.0, 96000.0}) {
        TruePeakLimiter lim;
        Arena a(1 << 18);
        REQUIRE(lim.prepare({fs, 2, 480}, a));
        lim.set_param(TruePeakLimiter::kCeilingDb, -1.0);
        std::vector<double> x(static_cast<std::size_t>(fs));
        // fs/4 with a 45 degree phase: sample peaks are 0.707 of the true peak.
        for (std::size_t i = 0; i < x.size(); ++i) x[i] = 2.0 * std::sin(kPi / 2 * double(i) + kPi / 4);
        const auto y = run(lim, x);
        std::vector<double> tail(y.begin() + static_cast<long>(fs / 10), y.end());
        CAPTURE(fs);
        CHECK(20 * std::log10(true_peak(tail)) <= -1.0 + 0.1);
    }
}

TEST_CASE("Limiter never lets a sample exceed the ceiling on loud noise with transients") {
    TruePeakLimiter lim;
    Arena a(1 << 16);
    REQUIRE(lim.prepare({48000, 2, 480}, a));
    lim.set_param(TruePeakLimiter::kCeilingDb, -1.0);
    std::mt19937 rng(42);
    std::normal_distribution<double> nd(0, 0.3);
    std::vector<double> x(96000);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = nd(rng) * ((i / 4800) % 2 ? 4.0 : 1.0); // bursts
    const auto y = run(lim, x);
    double mx = 0;
    for (double v : y) mx = std::max(mx, std::abs(v));
    CHECK(mx <= std::pow(10.0, -1.0 / 20.0) + 1e-12);
    CHECK(lim.gain_reduction_db() >= 0.0);
}
