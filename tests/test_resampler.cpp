#include <doctest/doctest.h>

#include <cmath>
#include <numbers>
#include <vector>

#include "res/dsp/resampler.hpp"

using res::dsp::Resampler;

TEST_CASE("Resampler: ratios reduce and output length matches the rate change") {
    Resampler r;
    REQUIRE(r.prepare(44100, 48000, 2));
    CHECK(r.up() == 160);
    CHECK(r.down() == 147);
    std::vector<double> a(44100, 0.0), b(44100, 0.0), oa(r.max_output(44100)), ob(r.max_output(44100));
    const double* in[2] = {a.data(), b.data()};
    double* out[2] = {oa.data(), ob.data()};
    // Feed in uneven blocks to exercise the streaming state.
    std::size_t total = 0, pos = 0;
    for (std::size_t blk : {1u, 7u, 480u, 1000u, 42612u}) {
        const double* ip[2] = {in[0] + pos, in[1] + pos};
        double* op[2] = {out[0] + total, out[1] + total};
        total += r.process(ip, blk, op);
        pos += blk;
    }
    REQUIRE(pos == 44100);
    CHECK(total == 48000);
}

TEST_CASE("Resampler: a 1 kHz tone keeps its level and frequency (44.1 -> 48 kHz)") {
    Resampler r;
    REQUIRE(r.prepare(44100, 48000, 1, {128, 14.0, 0.95}));
    std::vector<double> x(44100);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = 0.5 * std::sin(2 * std::numbers::pi * 1000 * double(i) / 44100);
    std::vector<double> y(r.max_output(x.size()));
    const double* ip = x.data();
    double* op = y.data();
    y.resize(r.process(&ip, x.size(), &op));
    // RMS of the settled middle should be 0.5 / sqrt(2).
    double s = 0;
    for (std::size_t i = 10000; i < 38000; ++i) s += y[i] * y[i];
    CHECK(std::sqrt(s / 28000) == doctest::Approx(0.5 / std::sqrt(2.0)).epsilon(1e-4));
    // Zero crossings: 1000 Hz over 28000 samples at 48 kHz = ~1166.7 crossings.
    int zc = 0;
    for (std::size_t i = 10001; i < 38000; ++i) zc += (y[i - 1] < 0) != (y[i] < 0);
    CHECK(std::abs(zc - 1167) <= 2);
}
