#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <numbers>
#include <vector>

#include "eq_reference.hpp"
#include "harness.hpp"
#include "res/dsp/dither.hpp"
#include "res/dsp/graphic_eq.hpp"

using namespace res::dsp;

TEST_CASE("Graphic EQ layouts use ISO centres") {
    CHECK(GraphicEq::centres(GraphicEq::Layout::TenBand).size() == 10);
    CHECK(GraphicEq::centres(GraphicEq::Layout::ThirtyOneBand).size() == 31);
    CHECK(GraphicEq::centres(GraphicEq::Layout::ThirtyOneBand)[17] == 1000.0);
}

namespace {
using Layout = GraphicEq::Layout;

// Runs a tone through the EQ in 10 ms blocks; before(i) is called ahead of the block at frame i.
std::vector<double> play(GraphicEq& g, std::size_t frames, double amp, double hz, const std::function<void(std::size_t)>& before = {}) {
    std::vector<double> x(frames);
    for (std::size_t i = 0; i < frames; ++i) x[i] = amp * std::sin(2 * std::numbers::pi * hz * double(i) / 48000);
    for (std::size_t at = 0; at < frames; at += 480) {
        if (before) before(at);
        double* p = x.data() + at;
        Block b(&p, 1, static_cast<std::uint32_t>(std::min<std::size_t>(480, frames - at)));
        g.process(b);
    }
    return x;
}

double peak_dbfs(const std::vector<double>& x, std::size_t from, std::size_t to) {
    double peak = 0;
    for (std::size_t i = from; i < to; ++i) peak = std::max(peak, std::abs(x[i]));
    return 20 * std::log10(std::max(peak, 1e-30));
}

// A graphic EQ band as the layout defines it: constant Q for an octave or third-octave bandwidth.
FilterSpec band_spec(Layout layout, std::size_t band, double gain_db) {
    const double octaves = layout == Layout::TenBand ? 1.0 : 1.0 / 3.0;
    const double r = std::exp2(octaves);
    return {FilterType::Peak, GraphicEq::centres(layout)[band], gain_db, std::sqrt(r) / (r - 1), 12};
}
} // namespace

TEST_CASE("Graphic EQ: processed audio matches the exact response of its bands") {
    for (auto layout : {Layout::TenBand, Layout::ThirtyOneBand}) {
        const StreamSpec spec{48000, 2, 512};
        GraphicEq g(layout);
        Arena a(64);
        REQUIRE(g.prepare(spec, a));
        const std::size_t n = g.centres().size();
        std::vector<FilterSpec> bands;
        for (std::size_t i = 0; i < n; ++i) {
            const double gain = 6.0 * std::sin(1.7 * double(i) + 0.5); // a different setting for each
            bands.push_back(band_spec(layout, i, gain));
            g.set_param(static_cast<ParamId>(i), gain);
        }
        const auto expected = [&](double hz) {
            double db = 0;
            for (const auto& f : bands) db += res::test::reference_db(f, hz, 48000);
            return db;
        };
        res::test::settle(g, spec, 0.1);
        CAPTURE(n);
        CHECK(res::test::sweep_max_deviation_db(g, spec, expected) < 0.001);
        for (double hz = 20; hz < 20000; hz *= 1.3) CHECK(std::abs(g.response_db(hz) - expected(hz)) < 1e-6);
    }
}

TEST_CASE("Graphic EQ: a flat EQ is bit-identical, also after a slider has been moved and put back") {
    for (auto layout : {Layout::TenBand, Layout::ThirtyOneBand}) {
        GraphicEq g(layout);
        Arena a(64);
        REQUIRE(g.prepare({48000, 1, 480}, a));
        std::vector<double> dry(4800);
        for (std::size_t i = 0; i < dry.size(); ++i) dry[i] = 0.5 * std::sin(2 * std::numbers::pi * 440 * double(i) / 48000);
        CHECK(std::memcmp(play(g, 4800, 0.5, 440).data(), dry.data(), 4800 * sizeof(double)) == 0);
        g.set_param(5, 9.0);
        play(g, 9600, 0.5, 440);
        g.set_param(5, 0.0);
        play(g, 48000, 0.5, 440);
        CHECK(std::memcmp(play(g, 4800, 0.5, 440).data(), dry.data(), 4800 * sizeof(double)) == 0);
    }
}

TEST_CASE("D1: the band stays put while its slider is dragged") {
    GraphicEq g(Layout::TenBand);
    Arena a(64);
    REQUIRE(g.prepare({48000, 1, 480}, a));
    g.set_param(5, 6.0);
    // 1 kHz on the 1 kHz slider: settle, then an update every 10 ms from +6.0 to +6.5 dB.
    const auto y = play(g, 48000, 0.1, 1000, [&](std::size_t at) {
        if (at >= 24000) g.set_param(5, 6.0 + 0.5 * double(at - 24000) / 24000);
    });
    double lowest = 1e9, highest = -1e9;
    for (std::size_t at = 24000; at < 48000; at += 480) {
        const double gain = peak_dbfs(y, at, at + 480) + 20.0;
        lowest = std::min(lowest, gain);
        highest = std::max(highest, gain);
    }
    MESSAGE("gain at the slider's band during the drag: " << lowest << " .. " << highest << " dB");
    CHECK(lowest > 5.99);
    CHECK(highest < 6.51);
}

TEST_CASE("Graphic EQ: moving a slider from 0 dB is as smooth as a per-sample redesign") {
    for (double to : {12.0, -12.0}) {
        GraphicEq g(Layout::TenBand);
        Arena a(64);
        REQUIRE(g.prepare({48000, 1, 480}, a));
        const auto y = play(g, 9600, 0.25, 1000, [&](std::size_t at) {
            if (at == 4800) g.set_param(5, to);
        });
        res::test::ReferenceBand ref;
        double worst = 0;
        for (std::size_t i = 0; i < y.size(); ++i) {
            const double t = i < 4800 ? 0.0 : std::min(double(i - 4799) / 960, 1.0);
            const double x = 0.25 * std::sin(2 * std::numbers::pi * 1000 * double(i) / 48000);
            worst = std::max(worst, std::abs(ref.process(x, band_spec(Layout::TenBand, 5, to * t), 48000) - y[i]));
        }
        CHECK(20 * std::log10(std::max(worst, 1e-30)) < -90);
    }
}

TEST_CASE("Graphic EQ ignores NaN and infinite gains") {
    GraphicEq g(Layout::TenBand);
    Arena a(64);
    REQUIRE(g.prepare({48000, 1, 480}, a));
    g.set_param(5, 6.0);
    const auto y = play(g, 9600, 0.1, 1000, [&](std::size_t) {
        g.set_param(5, std::numeric_limits<double>::quiet_NaN());
        g.set_param(5, std::numeric_limits<double>::infinity());
        g.set_param(5, -std::numeric_limits<double>::infinity());
    });
    CHECK(peak_dbfs(y, 4800, 9600) == doctest::Approx(-14.0).epsilon(1e-3));
    CHECK(g.response_db(1000) == doctest::Approx(6.0).epsilon(1e-9));
}

TEST_CASE("TPDF dither: output is on the 16-bit grid, unbiased, with the expected noise power") {
    TpdfDither d;
    const int n = 200000;
    std::vector<double> x(n), y(n);
    for (int i = 0; i < n; ++i) x[static_cast<std::size_t>(i)] = y[static_cast<std::size_t>(i)] = 0.25 * std::sin(0.001 * i) + 1e-6;
    double* p = y.data();
    Block b(&p, 1, static_cast<std::uint32_t>(n));
    d.process(b, 16);
    const double lsb = 1.0 / 32768.0;
    double mean = 0, power = 0;
    bool on_grid = true;
    for (std::size_t i = 0; i < y.size(); ++i) {
        const double q = y[i] / lsb;
        on_grid = on_grid && q == std::round(q);
        const double e = (y[i] - x[i]) / lsb;
        mean += e;
        power += e * e;
    }
    mean /= n;
    power /= n;
    CHECK(on_grid);
    CHECK(std::abs(mean) < 0.01);
    // Rounding (1/12) + TPDF (1/6) = 1/4 LSB^2.
    CHECK(power == doctest::Approx(0.25).epsilon(0.03));
}
