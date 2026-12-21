#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>
#include <vector>

#include "res/dsp/biquad.hpp"
#include "res/dsp/parametric_eq.hpp"

using namespace res::dsp;

namespace {
constexpr double kPi = std::numbers::pi;

// Steady-state gain of a SectionSet measured by filtering a sine (vs the analytic response).
double measured_db(const SectionSet& s, double f, double fs) {
    std::array<Biquad, kMaxSections> st{};
    for (int i = 0; i < s.count; ++i) st[static_cast<std::size_t>(i)].set(s.sections[static_cast<std::size_t>(i)]);
    const int settle = static_cast<int>(fs); // 1 s
    const int n = static_cast<int>(fs / 2);
    double in_sq = 0, out_sq = 0;
    for (int i = 0; i < settle + n; ++i) {
        const double x = std::sin(2 * kPi * f * i / fs);
        double y = x;
        for (int k = 0; k < s.count; ++k) y = st[static_cast<std::size_t>(k)].process(y);
        if (i >= settle) {
            in_sq += x * x;
            out_sq += y * y;
        }
    }
    return 10 * std::log10(out_sq / in_sq);
}

struct Stereo {
    std::vector<double> l, r;
    std::array<double*, 2> p{};
    explicit Stereo(std::size_t n) : l(n), r(n) { p = {l.data(), r.data()}; }
    Block block() { return Block(p.data(), 2, static_cast<std::uint32_t>(l.size())); }
};
} // namespace

TEST_CASE("Every filter type: processing matches the analytic response within 0.05 dB") {
    const FilterType types[] = {FilterType::Peak,     FilterType::LowShelf, FilterType::HighShelf, FilterType::LowPass,
                                FilterType::HighPass, FilterType::Notch,    FilterType::BandPass,  FilterType::AllPass};
    for (double fs : {44100.0, 48000.0, 96000.0, 192000.0}) {
        for (auto t : types) {
            FilterSpec spec{t, 1000.0, 6.0, 1.0, 24};
            const auto s = design(spec, fs);
            for (double f : {100.0, 700.0, 1000.0, 3000.0, 12000.0}) {
                const double analytic = magnitude_db(s, f, fs);
                if (analytic < -60.0) continue; // deep stopband: measurement is noise-limited
                CAPTURE(fs);
                CAPTURE(static_cast<int>(t));
                CAPTURE(f);
                CHECK(std::abs(measured_db(s, f, fs) - analytic) < 0.05);
            }
        }
    }
}

TEST_CASE("Peak and shelves hit their gain") {
    const double fs = 48000;
    CHECK(magnitude_db(design({FilterType::Peak, 1000, 6, 1.0, 12}, fs), 1000, fs) == doctest::Approx(6.0).epsilon(1e-9));
    CHECK(magnitude_db(design({FilterType::LowShelf, 200, -4, 0.7, 12}, fs), 20, fs) == doctest::Approx(-4.0).epsilon(0.01));
    CHECK(magnitude_db(design({FilterType::HighShelf, 5000, 3, 0.7, 12}, fs), 20000, fs) ==
          doctest::Approx(3.0).epsilon(0.02));
}

TEST_CASE("Butterworth pass filters: -3 dB at the corner and the right slope for 6..48 dB/oct") {
    const double fs = 96000;
    for (int slope = 6; slope <= 48; slope += 6) {
        CAPTURE(slope);
        const auto lp = design({FilterType::LowPass, 1000, 0, 0.707, slope}, fs);
        const auto hp = design({FilterType::HighPass, 1000, 0, 0.707, slope}, fs);
        CHECK(magnitude_db(lp, 1000, fs) == doctest::Approx(-3.0103).epsilon(0.002));
        CHECK(magnitude_db(hp, 1000, fs) == doctest::Approx(-3.0103).epsilon(0.002));
        // One octave further into the stopband (8 kHz -> 16 kHz below Nyquist warping effects).
        const double drop = magnitude_db(hp, 125, fs) - magnitude_db(hp, 250, fs);
        CHECK(drop == doctest::Approx(-slope).epsilon(0.03));
        CHECK(magnitude_db(lp, 10, fs) == doctest::Approx(0.0).epsilon(1e-3));
    }
}

TEST_CASE("EQ with no enabled bands is bit-identical (null test)") {
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare({48000, 2, 1024}, a));
    eq.set_param(ParametricEq::param(0, ParametricEq::kGain), 6.0); // changed but not enabled
    Stereo s(1024), ref(1024);
    for (std::size_t i = 0; i < 1024; ++i) s.l[i] = ref.l[i] = std::sin(0.05 * double(i)), s.r[i] = ref.r[i] = std::cos(0.03 * double(i));
    auto b = s.block();
    eq.process(b);
    CHECK(std::memcmp(s.l.data(), ref.l.data(), 1024 * sizeof(double)) == 0);
    CHECK(std::memcmp(s.r.data(), ref.r.data(), 1024 * sizeof(double)) == 0);
}

TEST_CASE("Enabling a band and moving it does not click") {
    ParametricEq eq;
    Arena a(64);
    const double fs = 48000;
    REQUIRE(eq.prepare({fs, 2, 512}, a));
    using P = ParametricEq;
    eq.set_param(P::param(0, P::kType), static_cast<double>(FilterType::Peak));
    eq.set_param(P::param(0, P::kFreq), 200);
    eq.set_param(P::param(0, P::kQ), 1.0);
    eq.set_param(P::param(0, P::kGain), 12);

    // 100 Hz sine: worst-case sample step of the clean signal.
    const double amp = 0.5, f = 100;
    const double clean_step = amp * 2 * kPi * f / fs;
    double max_step = 0, prev = 0;
    std::size_t n = 0;
    auto run = [&](int blocks) {
        for (int k = 0; k < blocks; ++k) {
            Stereo s(512);
            for (std::size_t i = 0; i < 512; ++i) s.l[i] = s.r[i] = amp * std::sin(2 * kPi * f * double(n + i) / fs);
            auto b = s.block();
            eq.process(b);
            for (std::size_t i = 0; i < 512; ++i) {
                if (n + i > 0) max_step = std::max(max_step, std::abs(s.l[i] - prev));
                prev = s.l[i];
            }
            n += 512;
        }
    };
    run(4);
    eq.set_param(P::param(0, P::kEnabled), 1);
    run(20);
    eq.set_param(P::param(0, P::kFreq), 2000); // sweep away
    eq.set_param(P::param(0, P::kType), static_cast<double>(FilterType::LowShelf)); // discrete change
    run(20);
    // A click would be a jump far larger than the signal's own slope (12 dB boost = 4x).
    CHECK(max_step < clean_step * 4.5);
}

TEST_CASE("Mid-side: a side-only cut leaves a mono signal untouched") {
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare({48000, 2, 4096}, a));
    using P = ParametricEq;
    eq.set_param(P::kChannelMode, static_cast<double>(P::ChannelMode::MidSide));
    eq.set_param(P::param(0, P::kTarget), static_cast<double>(P::BandTarget::Second));
    eq.set_param(P::param(0, P::kGain), -12);
    eq.set_param(P::param(0, P::kEnabled), 1);
    Stereo s(4096);
    for (std::size_t i = 0; i < 4096; ++i) s.l[i] = s.r[i] = 0.3 * std::sin(0.13 * double(i)); // mono: side = 0
    std::vector<double> ref = s.l;
    auto b = s.block();
    eq.process(b);
    double err = 0;
    for (std::size_t i = 0; i < 4096; ++i) err = std::max({err, std::abs(s.l[i] - ref[i]), std::abs(s.r[i] - ref[i])});
    CHECK(err < 1e-12);
}

TEST_CASE("response_db sums the enabled bands") {
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare({48000, 2, 64}, a));
    using P = ParametricEq;
    for (int i = 0; i < 2; ++i) {
        eq.set_param(P::param(i, P::kFreq), 1000);
        eq.set_param(P::param(i, P::kGain), 3);
        eq.set_param(P::param(i, P::kEnabled), 1);
    }
    CHECK(eq.response_db(1000) == doctest::Approx(6.0).epsilon(1e-9));
}
