#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstring>
#include <numbers>
#include <vector>

#include "res/dsp/dither.hpp"
#include "res/dsp/graphic_eq.hpp"

using namespace res::dsp;

TEST_CASE("Graphic EQ layouts use ISO centres") {
    CHECK(GraphicEq::centres(GraphicEq::Layout::TenBand).size() == 10);
    CHECK(GraphicEq::centres(GraphicEq::Layout::ThirtyOneBand).size() == 31);
    CHECK(GraphicEq::centres(GraphicEq::Layout::ThirtyOneBand)[17] == 1000.0);
}

TEST_CASE("Graphic EQ: each band boosts its centre and a flat EQ is bit-identical") {
    for (auto layout : {GraphicEq::Layout::TenBand, GraphicEq::Layout::ThirtyOneBand}) {
        GraphicEq g(layout);
        Arena a(64);
        REQUIRE(g.prepare({48000, 2, 256}, a));
        // Flat: untouched.
        std::vector<double> l(256), r(256);
        for (std::size_t i = 0; i < 256; ++i) l[i] = r[i] = std::sin(0.1 * double(i));
        auto ref = l;
        std::array<double*, 2> p{l.data(), r.data()};
        Block b(p.data(), 2, 256);
        g.process(b);
        CHECK(std::memcmp(l.data(), ref.data(), 256 * sizeof(double)) == 0);

        const auto c = g.centres();
        g.set_param(3, 6.0);
        CHECK(g.response_db(c[3]) == doctest::Approx(6.0).epsilon(0.002));
        // Neighbouring band centres see much less of it.
        CHECK(g.response_db(c[5]) < 1.5);
    }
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
