// Pre-amp auto-protection (architecture section 4).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <random>
#include <vector>

#include "eq_reference.hpp"
#include "res/dsp/auto_preamp.hpp"
#include "res/dsp/gain.hpp"
#include "res/dsp/graphic_eq.hpp"
#include "res/dsp/parametric_eq.hpp"

using namespace res::dsp;
using res::test::reference_db;
using P = ParametricEq;

namespace {
FilterSpec peak(double f, double gain, double q) { return {FilterType::Peak, f, gain, q, 12}; }

double curve(const std::vector<FilterSpec>& filters, double hz, double fs) {
    double db = 0;
    for (const auto& f : filters) db += reference_db(f, hz, fs);
    return db;
}

// Highest point of the exact curve by brute force: 60,000 points, then a finer pass around the best.
double brute_force_db(const std::vector<FilterSpec>& filters, double fs) {
    const double ratio = std::pow(0.4999 * fs, 1.0 / 60000);
    double best = 0, at = 1;
    for (double hz = 1; hz < 0.4999 * fs; hz *= ratio) {
        const double db = curve(filters, hz, fs);
        if (db > best) best = db, at = hz;
    }
    for (int i = -1000; i <= 1000; ++i) best = std::max(best, curve(filters, at * std::pow(ratio, i / 1000.0), fs));
    return best;
}
} // namespace

TEST_CASE("Auto pre-amp: flat and cut-only curves need no protection") {
    CHECK(max_boost_db({}, 48000) == 0.0);
    CHECK(auto_preamp_db({}, 48000) == 0.0);
    CHECK_FALSE(std::signbit(auto_preamp_db({}, 48000))); // the UI would print "-0.0"
    const std::vector<FilterSpec> cuts{peak(100, -6, 1), {FilterType::HighShelf, 8000, -3, 0.7, 12}, {FilterType::Notch, 50, 0, 30, 12}};
    CHECK(max_boost_db(cuts, 48000) == doctest::Approx(0.0).epsilon(1e-6));
}

TEST_CASE("Auto pre-amp: finds the exact top of narrow peaks that a coarse grid steps over") {
    for (double fs : {44100.0, 48000.0, 192000.0}) {
        for (double f0 : {17.3, 1234.5, 9876.5, 0.489 * 44100}) {
            for (double q : {0.5, 5.0, 40.0}) {
                CAPTURE(fs);
                CAPTURE(f0);
                CAPTURE(q);
                CHECK(std::abs(max_boost_db(std::vector{peak(f0, 12, q)}, fs) - 12.0) < 0.001);
            }
        }
    }
    // What a 1/12-octave grid would have reported for the last kind of peak: a couple of dB short.
    double grid = 0;
    for (double hz = 20; hz < 20000; hz *= std::exp2(1.0 / 12)) grid = std::max(grid, curve({peak(1234.5, 12, 40)}, hz, 48000));
    CHECK(grid < 11.0);
}

TEST_CASE("Auto pre-amp: combined curves match a brute-force search of the exact response") {
    const std::vector<std::vector<FilterSpec>> curves{
        {peak(1000, 9, 30), peak(1010, 9, 30)},                                       // two needles merging into one
        {peak(1000, 12, 1), peak(1000, -12, 40)},                                     // a narrow cut on top of a wide boost
        {peak(1000, 12, 40), {FilterType::Notch, 1003, 0, 40, 12}},                   // a notch on a needle's shoulder
        {{FilterType::LowShelf, 100, 6, 3, 12}, peak(60, 4, 2)},                      // steep shelf overshoots its gain
        {{FilterType::LowPass, 5000, 0, 8, 12}, {FilterType::HighPass, 4000, 0, 8, 12}}, // resonant corners
        {{FilterType::LowShelf, 100, 8, 0.7, 12}, {FilterType::HighShelf, 100, 8, 0.7, 12}, peak(100, -8, 0.7)},
        // Two humps of nearly the same height: the highest point first looked at is on the lower one.
        {peak(741, 6, 3), peak(1023, 6, 3), peak(4470, 5.476, 3), peak(5632, 5.476, 3)},
    };
    for (std::size_t i = 0; i < curves.size(); ++i) {
        CAPTURE(i);
        CHECK(std::abs(max_boost_db(curves[i], 48000) - brute_force_db(curves[i], 48000)) < 0.001);
    }

    std::mt19937 rng(11);
    std::uniform_real_distribution<double> unit(0, 1);
    for (int k = 0; k < 6; ++k) {
        std::vector<FilterSpec> filters;
        for (int b = 0; b < 10; ++b) filters.push_back(peak(20 * std::pow(1000.0, unit(rng)), 24 * unit(rng) - 12, 0.3 * std::pow(130.0, unit(rng))));
        CAPTURE(k);
        CHECK(std::abs(max_boost_db(filters, 48000) - brute_force_db(filters, 48000)) < 0.001);
    }
}

TEST_CASE("Auto pre-amp: an override wins, and bad values never get through") {
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    const std::vector<FilterSpec> f{peak(1000, 6, 1)};
    CHECK(auto_preamp_db(f, 48000) == doctest::Approx(-6.0).epsilon(1e-6));
    CHECK(auto_preamp_db(f, 48000, -2.5) == -2.5);
    CHECK(auto_preamp_db(f, 48000, 0.0) == 0.0);
    CHECK(auto_preamp_db(f, 48000, nan) == doctest::Approx(-6.0).epsilon(1e-6));
    const std::vector<FilterSpec> bad{peak(1000, 6, 1), peak(nan, 12, 1), peak(500, inf, 1), peak(500, 3, nan)};
    CHECK(auto_preamp_db(bad, 48000) == doctest::Approx(-6.0).epsilon(1e-6));
    CHECK(max_boost_db(f, nan) == 0.0);
    CHECK(max_boost_db(f, 0.0) == 0.0);
}

TEST_CASE("L2: auto pre-amp is finite and covers the curve for every shelf the EQ accepts") {
    const double fs = 48000;
    for (const auto type : {FilterType::LowShelf, FilterType::HighShelf}) {
        for (double hz : {10.0, 1000.0, 24000.0}) {
            for (double gain : {-30.0, -12.0, -3.0, 0.5, 6.0, 12.0, 18.0, 30.0}) {
                for (double q : {0.025, 1.0, 2.8, 5.1, 10.0, 40.0}) {
                    const std::vector<FilterSpec> f{{type, hz, gain, q, 12}};
                    const double db = auto_preamp_db(f, fs);
                    CAPTURE(static_cast<int>(type));
                    CAPTURE(hz);
                    CAPTURE(gain);
                    CAPTURE(q);
                    REQUIRE(std::isfinite(db));
                    CHECK(db <= 0.0);
                    // Nothing on a dense grid around the corner sticks out over it.
                    const SectionSet s = design(f[0], fs);
                    double over = -1e9;
                    for (int i = -3000; i <= 3000; ++i) over = std::max(over, magnitude_db(s, std::min(hz * std::exp2(i / 1000.0), 0.5 * fs), fs) + db);
                    CHECK(over < 0.001);
                }
            }
        }
    }
    // Far outside the range: the same as at the EQ's limits.
    for (const auto type : {FilterType::Peak, FilterType::LowShelf, FilterType::HighShelf, FilterType::LowPass}) {
        for (double big : {1e6, 1e300}) {
            const double got = max_boost_db(std::vector<FilterSpec>{{type, 1000, big, big, 12}, {type, big, big, -big, 12}, {type, -big, -big, big, 12}}, fs);
            const double want = max_boost_db(std::vector<FilterSpec>{{type, 1000, 30, 40, 12}, {type, 24000, 30, 0.025, 12}, {type, 10, -30, 40, 12}}, fs);
            CAPTURE(static_cast<int>(type));
            CHECK(std::isfinite(got));
            CHECK(got == want);
        }
    }
}

TEST_CASE("Auto pre-amp: a full-scale tone at the loudest frequency comes out at full scale, not over") {
    const double fs = 48000;
    ParametricEq eq;
    GraphicEq geq(GraphicEq::Layout::TenBand);
    GainEffect preamp;
    Arena a(64);
    const StreamSpec spec{fs, 1, 480};
    for (Effect* e : {static_cast<Effect*>(&preamp), static_cast<Effect*>(&eq), static_cast<Effect*>(&geq)}) REQUIRE(e->prepare(spec, a));
    eq.set_param(P::param(0, P::kFreq), 1050);
    eq.set_param(P::param(0, P::kGain), 9);
    eq.set_param(P::param(0, P::kQ), 25);
    eq.set_param(P::param(0, P::kEnabled), 1);
    eq.set_param(P::param(1, P::kGain), 20); // not enabled: must not count
    geq.set_param(5, 4);
    geq.set_param(6, -3);

    auto filters = eq.filters();
    CHECK(filters.size() == 1);
    for (const auto& f : geq.filters()) filters.push_back(f);
    const double db = auto_preamp_db(filters, fs);
    preamp.set_param(GainEffect::kGainDb, db);

    double loudest = 0;
    for (double hz = 1040; hz <= 1060; hz += 0.5) {
        for (Effect* e : {static_cast<Effect*>(&eq), static_cast<Effect*>(&geq)}) e->reset();
        std::vector<double> x(14400);
        for (std::size_t i = 0; i < x.size(); ++i) x[i] = std::sin(2 * std::numbers::pi * hz * double(i) / fs);
        for (std::size_t at = 0; at < x.size(); at += 480) {
            double* p = x.data() + at;
            Block b(&p, 1, 480);
            preamp.process(b);
            eq.process(b);
            geq.process(b);
        }
        for (std::size_t i = 9600; i < x.size(); ++i) loudest = std::max(loudest, std::abs(x[i]));
    }
    MESSAGE("pre-amp " << db << " dB, loudest tone comes out at " << 20 * std::log10(loudest) << " dBFS");
    CHECK(20 * std::log10(loudest) < 0.0005);
    CHECK(20 * std::log10(loudest) > -0.01);
}

TEST_CASE("Auto pre-amp: filters() lists what each channel goes through, and the pre-amp can follow large boosts") {
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare({48000, 2, 64}, a));
    for (int b = 0; b < 3; ++b) {
        eq.set_param(P::param(b, P::kFreq), 1000);
        eq.set_param(P::param(b, P::kGain), 10 * (b + 1));
        eq.set_param(P::param(b, P::kTarget), b);
        eq.set_param(P::param(b, P::kEnabled), 1);
    }
    CHECK(max_boost_db(eq.filters(0), 48000) == doctest::Approx(60.0).epsilon(1e-6)); // linked: all three
    eq.set_param(P::kChannelMode, 1);
    CHECK(max_boost_db(eq.filters(0), 48000) == doctest::Approx(30.0).epsilon(1e-6)); // both + left
    CHECK(max_boost_db(eq.filters(1), 48000) == doctest::Approx(40.0).epsilon(1e-6)); // both + right

    GainEffect preamp;
    REQUIRE(preamp.prepare({48000, 1, 64}, a));
    preamp.set_param(GainEffect::kGainDb, auto_preamp_db(eq.filters(1), 48000));
    preamp.reset(); // jump to the target
    double x = 1.0;
    double* p = &x;
    Block b(&p, 1, 1);
    preamp.process(b);
    CHECK(x == doctest::Approx(0.01).epsilon(1e-6));
}
