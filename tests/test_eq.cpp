#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "eq_reference.hpp"
#include "harness.hpp"
#include "res/dsp/biquad.hpp"
#include "res/dsp/parametric_eq.hpp"
#include "rt_guard.hpp"

using namespace res::dsp;
using res::test::reference_db;
using res::test::reference_response;
using P = ParametricEq;

namespace {
constexpr double kPi = std::numbers::pi;
constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

struct Stereo {
    std::vector<double> l, r;
    std::array<double*, 2> p{};
    explicit Stereo(std::size_t n) : l(n), r(n) { p = {l.data(), r.data()}; }
};

using Signal = std::function<double(std::size_t)>;
Signal tone(double amp, double f, double fs) {
    return [=](std::size_t i) { return amp * std::sin(2 * kPi * f * double(i) / fs); };
}

// Runs `frames` of (left, right) through the EQ. before(i) is called ahead of every block that
// starts at frame i, to send parameters.
Stereo run(ParametricEq& eq, std::size_t frames, std::uint32_t block, const Signal& left, const Signal& right,
           const std::function<void(std::size_t)>& before = {}) {
    Stereo s(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s.l[i] = left(i);
        s.r[i] = right(i);
    }
    for (std::size_t at = 0; at < frames; at += block) {
        if (before) before(at);
        std::array<double*, 2> q{s.p[0] + at, s.p[1] + at};
        Block b(q.data(), 2, static_cast<std::uint32_t>(std::min<std::size_t>(block, frames - at)));
        eq.process(b);
    }
    return s;
}

void set_band(ParametricEq& eq, int band, const FilterSpec& f) {
    eq.set_param(P::param(band, P::kType), static_cast<double>(f.type));
    eq.set_param(P::param(band, P::kFreq), f.freq_hz);
    eq.set_param(P::param(band, P::kGain), f.gain_db);
    eq.set_param(P::param(band, P::kQ), f.q);
    eq.set_param(P::param(band, P::kSlope), f.slope_db);
    eq.set_param(P::param(band, P::kEnabled), 1);
}

bool same_bits(const std::vector<double>& a, const std::vector<double>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(double)) == 0;
}

double dbfs(double x) { return 20 * std::log10(std::max(x, 1e-30)); }

double peak_difference(const std::vector<double>& a, const std::vector<double>& b) {
    double d = 0;
    for (std::size_t i = 0; i < a.size(); ++i) d = std::max(d, std::abs(a[i] - b[i]));
    return d;
}

// Largest second difference: for a smooth low tone A sin(wt) this is A w^2; a click of height h
// shows up as h or more.
double roughness(const std::vector<double>& x, std::size_t from, std::size_t to) {
    double worst = 0;
    for (std::size_t i = std::max<std::size_t>(from, 2); i < to; ++i)
        worst = std::max(worst, std::abs(x[i] - 2 * x[i - 1] + x[i - 2]));
    return worst;
}

std::complex<double> dft(const std::vector<double>& ir, double f, double fs) {
    const std::complex<double> step = std::polar(1.0, -2 * kPi * f / fs);
    std::complex<double> z{1.0, 0.0}, acc{0.0, 0.0};
    for (const double v : ir) {
        acc += v * z;
        z *= step;
    }
    return acc;
}

// Worst error of processed audio (the impulse response of the running effect) against the exact
// response of the band, relative to the larger of 1 and the band's gain. Covers phase as well.
double response_error(const FilterSpec& f, double fs, const std::vector<double>& freqs, std::uint32_t ir_frames) {
    const StreamSpec spec{fs, 2, 512};
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare(spec, a));
    set_band(eq, 0, f);
    res::test::settle(eq, spec, 0.05);
    const auto ir = res::test::impulse_response(eq, spec, ir_frames);
    double worst = 0;
    for (const double hz : freqs) {
        const auto want = reference_response(f, hz, fs);
        worst = std::max(worst, std::abs(dft(ir, hz, fs) - want) / std::max(1.0, std::abs(want)));
    }
    return worst;
}
} // namespace

TEST_CASE("Every filter type: processed audio matches the exact analogue-derived response") {
    // 1e-4 is 0.001 dB (limit: 0.05 dB), and the comparison is complex, so phase counts too.
    const FilterSpec specs[] = {
        {FilterType::Peak, 1000, 6, 1.0, 12},       {FilterType::Peak, 90, -12, 4.0, 12},
        {FilterType::LowShelf, 200, 6, 1.0, 12},    {FilterType::LowShelf, 120, -9, 0.5, 12},
        {FilterType::HighShelf, 5000, 6, 1.0, 12},  {FilterType::HighShelf, 3000, -9, 0.5, 12},
        {FilterType::Notch, 1000, 0, 2.0, 12},      {FilterType::BandPass, 1000, 0, 1.0, 12},
        {FilterType::AllPass, 1000, 0, 0.7071, 12}, {FilterType::LowPass, 2000, 0, 3.0, 12},
        {FilterType::HighPass, 150, 0, 3.0, 12},
    };
    std::vector<double> freqs;
    for (double f = 20; f <= 20000; f *= std::exp2(1.0 / 3)) freqs.push_back(f);
    for (double fs : {44100.0, 48000.0, 96000.0, 192000.0}) {
        for (const auto& f : specs) {
            CAPTURE(fs);
            CAPTURE(static_cast<int>(f.type));
            CAPTURE(f.freq_hz);
            CHECK(response_error(f, fs, freqs, 1 << 14) < 1e-4);
        }
    }
}

TEST_CASE("Pass filters: processed audio matches Butterworth pole positions for 6..48 dB/oct") {
    std::vector<double> freqs;
    for (double f = 20; f <= 20000; f *= std::exp2(1.0 / 3)) freqs.push_back(f);
    for (double fs : {44100.0, 96000.0}) {
        for (int slope = 6; slope <= 48; slope += 6) {
            CAPTURE(fs);
            CAPTURE(slope);
            const double q = std::numbers::sqrt2 / 2; // only used at 12 dB/oct
            CHECK(response_error({FilterType::LowPass, 1000, 0, q, slope}, fs, freqs, 1 << 13) < 1e-4);
            CHECK(response_error({FilterType::HighPass, 1000, 0, q, slope}, fs, freqs, 1 << 13) < 1e-4);
            CHECK(response_error({FilterType::LowPass, 18000, 0, q, slope}, fs, freqs, 1 << 13) < 1e-4);
        }
    }
}

TEST_CASE("Very high Q right up to the design limit near Nyquist matches the exact response") {
    for (double fs : {44100.0, 48000.0}) {
        for (double f0 : {20000.0, 0.489 * fs}) {
            for (const FilterSpec& f : {FilterSpec{FilterType::Peak, f0, 18, 40, 12}, FilterSpec{FilterType::Peak, f0, -18, 40, 12},
                                        FilterSpec{FilterType::Notch, f0, 0, 40, 12}, FilterSpec{FilterType::BandPass, f0, 0, 40, 12},
                                        FilterSpec{FilterType::LowPass, f0, 0, 40, 12}}) {
                std::vector<double> freqs{1000, 0.499 * fs};
                for (double d = -200; d <= 200; d += 12.5) freqs.push_back(f0 + d);
                CAPTURE(fs);
                CAPTURE(f0);
                CAPTURE(static_cast<int>(f.type));
                CAPTURE(f.gain_db);
                CHECK(response_error(f, fs, freqs, 1 << 15) < 1e-4);
            }
        }
    }
}

TEST_CASE("Frequencies above the design limit are held at 0.49 of the sample rate") {
    const StreamSpec spec{44100, 2, 512};
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare(spec, a));
    set_band(eq, 0, {FilterType::Peak, 24000, 12, 2, 12});
    res::test::settle(eq, spec, 0.05);
    const auto ir = res::test::impulse_response(eq, spec, 1 << 13);
    const FilterSpec held{FilterType::Peak, 0.49 * 44100, 12, 2, 12};
    for (double f : {1000.0, 15000.0, 20000.0, 21600.0})
        CHECK(res::test::ir_magnitude_db(ir, f, 44100) == doctest::Approx(reference_db(held, f, 44100)).epsilon(1e-4));
}

TEST_CASE("Several bands: processed audio and response_db both match the sum of the exact responses") {
    const FilterSpec f[] = {{FilterType::LowShelf, 100, 5, 0.7, 12}, {FilterType::Peak, 900, -7, 2, 12},
                            {FilterType::Peak, 1100, 9, 5, 12},      {FilterType::HighShelf, 6000, -3, 0.8, 12},
                            {FilterType::HighPass, 30, 0, 0.7, 24}};
    const StreamSpec spec{48000, 2, 512};
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare(spec, a));
    for (int b = 0; b < 5; ++b) set_band(eq, b, f[b]);
    res::test::settle(eq, spec, 0.1);
    const auto expected = [&](double hz) {
        double db = 0;
        for (const auto& band : f) db += reference_db(band, hz, 48000);
        return db;
    };
    CHECK(res::test::sweep_max_deviation_db(eq, spec, expected) < 0.001);
    for (double hz = 20; hz < 20000; hz *= 1.3) CHECK(std::abs(eq.response_db(hz) - expected(hz)) < 1e-6);
}

TEST_CASE("Per-channel and mid-side bands: each signal gets exactly its own curve") {
    const StreamSpec spec{48000, 2, 512};
    const FilterSpec first{FilterType::Peak, 1000, 9, 1, 12}, second{FilterType::HighShelf, 4000, -6, 0.8, 12},
        both{FilterType::LowShelf, 200, 3, 1, 12};
    for (const auto mode : {P::ChannelMode::PerChannel, P::ChannelMode::MidSide}) {
        const bool ms = mode == P::ChannelMode::MidSide;
        ParametricEq eq;
        Arena a(64);
        REQUIRE(eq.prepare(spec, a));
        eq.set_param(P::kChannelMode, static_cast<double>(mode));
        set_band(eq, 0, first);
        set_band(eq, 1, second);
        set_band(eq, 2, both);
        eq.set_param(P::param(0, P::kTarget), static_cast<double>(P::BandTarget::First));
        eq.set_param(P::param(1, P::kTarget), static_cast<double>(P::BandTarget::Second));
        res::test::settle(eq, spec, 0.1);
        // An impulse on the left only: half mid, half side.
        const auto out = run(eq, 1 << 14, 512, [](std::size_t i) { return i == 0 ? 1.0 : 0.0; }, [](std::size_t) { return 0.0; });
        for (double f : {60.0, 500.0, 1000.0, 5000.0, 15000.0}) {
            const auto h0 = reference_response(first, f, 48000) * reference_response(both, f, 48000);
            const auto h1 = reference_response(second, f, 48000) * reference_response(both, f, 48000);
            const auto want_l = ms ? 0.5 * (h0 + h1) : h0, want_r = ms ? 0.5 * (h0 - h1) : std::complex<double>{};
            CAPTURE(ms);
            CAPTURE(f);
            CHECK(std::abs(dft(out.l, f, 48000) - want_l) < 1e-4);
            CHECK(std::abs(dft(out.r, f, 48000) - want_r) < 1e-4);
            CHECK(eq.response_db(f, 0) == doctest::Approx(dbfs(std::abs(h0))).epsilon(1e-6));
            CHECK(eq.response_db(f, 1) == doctest::Approx(dbfs(std::abs(h1))).epsilon(1e-6));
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

TEST_CASE("EQ with nothing to do is bit-identical (null test)") {
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare({48000, 2, 1024}, a));
    eq.set_param(P::param(0, P::kGain), 6.0);    // changed but not enabled
    eq.set_param(P::param(1, P::kEnabled), 1.0); // enabled at 0 dB
    const auto l = tone(0.7, 500, 48000), r = tone(0.4, 1700, 48000);
    Stereo ref(4096);
    for (std::size_t i = 0; i < 4096; ++i) ref.l[i] = l(i), ref.r[i] = r(i);
    auto s = run(eq, 4096, 1024, l, r);
    CHECK(same_bits(s.l, ref.l));
    CHECK(same_bits(s.r, ref.r));

    // After a boost has come back to 0 dB and rung out, the band is a wire again.
    eq.set_param(P::param(1, P::kGain), 9.0);
    run(eq, 9600, 1024, l, r);
    eq.set_param(P::param(1, P::kGain), 0.0);
    run(eq, 9600, 1024, l, r);
    s = run(eq, 4096, 1024, l, r);
    CHECK(same_bits(s.l, ref.l));
    CHECK(same_bits(s.r, ref.r));
}

TEST_CASE("L2: every shelf the EQ accepts is stable, and one that can't get steeper still rings out") {
    // Stable: the roots of z^2 + a1 z + a2 are inside the unit circle. The slowest decay allowed
    // is that of the sharpest peak band the EQ accepts, a pole Q of 40 * 10^(30/40) = 225.
    for (double fs : {44100.0, 192000.0}) {
        for (const auto type : {FilterType::LowShelf, FilterType::HighShelf}) {
            for (double hz : {10.0, 1000.0, 20000.0}) {
                for (double gain = -30; gain <= 30; gain += 1.5) {
                    for (double q = 0.025; q < 41; q *= 1.1) {
                        const FilterSpec f{type, hz, gain, std::min(q, 40.0), 12};
                        const BiquadCoeffs c = design(f, fs).sections[0];
                        const double A = std::pow(10.0, gain / 40);
                        // The poles sit a factor sqrt(A) from the corner frequency. a2 is their
                        // radius squared: the decay per sample is exp(-sin(w) / 2Q).
                        const double w = 2 * std::atan(std::tan(kPi * hz / fs) * (type == FilterType::LowShelf ? 1 / std::sqrt(A) : std::sqrt(A)));
                        const double slowest = std::exp(-std::sin(w) / 226);
                        const bool stable = std::abs(c.a2) < 1 && std::abs(c.a1) < 1 + c.a2;
                        if (stable && c.a2 <= slowest) continue;
                        CAPTURE(fs);
                        CAPTURE(static_cast<int>(type));
                        CAPTURE(hz);
                        CAPTURE(gain);
                        CAPTURE(f.q);
                        CAPTURE(c.a2);
                        CHECK(stable);
                        CHECK(c.a2 <= slowest);
                    }
                }
            }
        }
    }
    // The running effect: a tone burst, then silence.
    for (const auto type : {FilterType::LowShelf, FilterType::HighShelf}) {
        for (double gain : {-30.0, -12.0, 12.0, 30.0}) {
            for (double q : {5.1, 10.0, 40.0}) {
                ParametricEq eq;
                Arena a(64);
                REQUIRE(eq.prepare({48000, 2, 480}, a));
                set_band(eq, 0, {type, 1000, gain, q, 12});
                const auto burst = [](std::size_t i) { return i < 4800 ? 0.2 * std::sin(2 * kPi * 1000 * double(i) / 48000) : 0.0; };
                const auto out = run(eq, 48000 * 3, 480, burst, burst);
                const auto level = [&](double at) {
                    double top = 0;
                    for (std::size_t i = 0; i < 2400; ++i) top = std::max(top, std::abs(out.l[static_cast<std::size_t>(at * 48000) + i]));
                    return dbfs(top);
                };
                CAPTURE(static_cast<int>(type));
                CAPTURE(gain);
                CAPTURE(q);
                // 60 dB per 495 cycles (Q 225) of the lowest pole here, 1000 / 10^(30/80) = 422 Hz.
                CHECK(level(2.5) < std::max(level(1.0) - 76, -300.0));
                CHECK(level(2.5) < -100);
            }
        }
    }
}

TEST_CASE("L2: shelves up to the steepest slope for their gain keep their exact response") {
    for (double gain : {-30.0, -12.0, 3.0, 6.0, 12.0, 24.0}) {
        for (double resonance : {0.3, 0.7, 5.0, 40.0, 200.0}) { // Q; the slope that gives it follows
            const double A = std::pow(10.0, gain / 40);
            const double slope = 1 / (1 + (1 / (resonance * resonance) - 2) / (A + 1 / A));
            if (slope > 40) continue; // out of the EQ's range
            for (const auto type : {FilterType::LowShelf, FilterType::HighShelf}) {
                const FilterSpec f{type, 1000, gain, slope, 12};
                const SectionSet s = design(f, 48000);
                CAPTURE(static_cast<int>(type));
                CAPTURE(gain);
                CAPTURE(resonance);
                for (double hz = 100; hz < 10000; hz *= 1.02) {
                    const auto want = reference_response(f, hz, 48000);
                    CHECK(std::abs(s.response(2 * kPi * hz / 48000) - want) < 1e-6 * std::max(1.0, std::abs(want)));
                }
            }
        }
    }
}

// --- Zipper noise -------------------------------------------------------------------------

namespace {
// Peak difference in dBFS between the EQ and a filter redesigned every sample along the same
// 20 ms straight-line ramp of one parameter.
double zipper_residual_dbfs(FilterSpec f, P::Field field, double to, double tone_hz, std::uint32_t block,
                            double amp = 0.25, double fs = 48000) {
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare({fs, 2, block}, a));
    set_band(eq, 0, f);
    double FilterSpec::*const value = field == P::kFreq ? &FilterSpec::freq_hz : field == P::kGain ? &FilterSpec::gain_db : &FilterSpec::q;

    const std::size_t warm = 24000 / block * block, ramp = static_cast<std::size_t>(std::lround(0.02 * fs));
    const auto x = tone(amp, tone_hz, fs);
    const auto out = run(eq, warm + 4 * ramp, block, x, x, [&](std::size_t at) {
        if (at == warm) eq.set_param(P::param(0, field), to);
    });

    res::test::ReferenceBand ref;
    const double from = f.*value;
    double worst = 0;
    for (std::size_t i = 0; i < out.l.size(); ++i) {
        if (i >= warm) f.*value = i - warm + 1 >= ramp ? to : from + (to - from) * double(i - warm + 1) / double(ramp);
        const double y = ref.process(x(i), f, fs);
        if (i >= warm) worst = std::max(worst, std::abs(out.l[i] - y));
    }
    return dbfs(worst);
}
} // namespace

TEST_CASE("Zipper noise: gain sweep 0 to 12 dB stays within -90 dBFS of a per-sample redesign") {
    for (std::uint32_t block : {1u, 64u, 480u}) {
        for (double f0 : {100.0, 1000.0, 10000.0}) {
            const double r = zipper_residual_dbfs({FilterType::Peak, f0, 0, 1, 12}, P::kGain, 12, f0, block);
            MESSAGE("gain 0 -> 12 dB, peak at " << f0 << " Hz, block " << block << ": " << r << " dBFS");
            CHECK(r < -90);
        }
    }
    CHECK(zipper_residual_dbfs({FilterType::LowShelf, 200, 0, 0.7, 12}, P::kGain, 12, 100, 480) < -90);
    CHECK(zipper_residual_dbfs({FilterType::HighShelf, 4000, 0, 0.7, 12}, P::kGain, 12, 8000, 480) < -90);
    CHECK(zipper_residual_dbfs({FilterType::Peak, 1000, 12, 1, 12}, P::kGain, 0, 1000, 480) < -90);
}

TEST_CASE("Zipper noise: frequency and Q sweeps stay within -90 dBFS of a per-sample redesign") {
    struct Case {
        std::string name;
        FilterSpec from;
        P::Field field;
        double to, tone_hz;
    };
    const Case cases[] = {
        {"frequency 200 -> 2000 Hz, +12 dB peak", {FilterType::Peak, 200, 12, 1, 12}, P::kFreq, 2000, 500},
        {"frequency 8000 -> 500 Hz, +12 dB peak", {FilterType::Peak, 8000, 12, 4, 12}, P::kFreq, 500, 1000},
        {"frequency 100 -> 5000 Hz, 48 dB/oct low-pass", {FilterType::LowPass, 100, 0, 0.7, 48}, P::kFreq, 5000, 400},
        {"frequency 40 -> 800 Hz, 24 dB/oct high-pass", {FilterType::HighPass, 40, 0, 0.7, 24}, P::kFreq, 800, 200},
        {"Q 0.5 -> 10, +12 dB peak", {FilterType::Peak, 1000, 12, 0.5, 12}, P::kQ, 10, 900},
        {"Q 10 -> 0.5, +12 dB peak", {FilterType::Peak, 100, 12, 10, 12}, P::kQ, 0.5, 100},
        {"slope S 0.3 -> 1, +12 dB low shelf", {FilterType::LowShelf, 200, 12, 0.3, 12}, P::kQ, 1, 150},
    };
    for (const auto& c : cases) {
        const double r = zipper_residual_dbfs(c.from, c.field, c.to, c.tone_hz, 480);
        MESSAGE(c.name << ": " << r << " dBFS");
        CHECK(r < -90);
    }
}

TEST_CASE("A band going back to 0 dB rings out undisturbed on every channel, with or without sound on the others") {
    // One channel plays, the other is silent. The reference never stops filtering.
    const FilterSpec from{FilterType::Peak, 100, 12, 10, 12};
    const double fs = 48000;
    const Signal x = tone(0.25, 100, fs), silence = [](std::size_t) { return 0.0; };
    for (bool left : {true, false}) {
        ParametricEq eq;
        Arena a(64);
        REQUIRE(eq.prepare({fs, 2, 480}, a));
        set_band(eq, 0, from);
        const std::size_t warm = 24000, ramp = 960;
        const auto out = run(eq, 48000, 480, left ? x : silence, left ? silence : x, [&](std::size_t at) {
            if (at == warm) eq.set_param(P::param(0, P::kGain), 0);
        });
        res::test::ReferenceBand ref;
        FilterSpec f = from;
        double worst = 0;
        for (std::size_t i = 0; i < out.l.size(); ++i) {
            if (i >= warm) f.gain_db = 12 * std::max(0.0, 1 - double(i - warm + 1) / double(ramp));
            const double y = ref.process(x(i), f, fs);
            if (i >= warm) worst = std::max(worst, std::abs((left ? out.l[i] : out.r[i]) - y));
        }
        CAPTURE(left);
        CHECK(dbfs(worst) < -90);
        CHECK(*std::max_element(left ? out.r.begin() : out.l.begin(), left ? out.r.end() : out.l.end()) == 0.0);
    }
}

TEST_CASE("Block size does not change the sound, down to one frame") {
    // Parameters change at frames that are block boundaries in both runs.
    const auto script = [](ParametricEq& eq) {
        return [&eq](std::size_t at) {
            if (at == 480) eq.set_param(P::param(0, P::kGain), -9);
            if (at == 960) eq.set_param(P::param(1, P::kType), static_cast<double>(FilterType::HighPass));
            if (at == 1440) eq.set_param(P::kChannelMode, 2);
            if (at == 1920) eq.set_param(P::param(0, P::kFreq), 3000);
            if (at == 2880) eq.set_param(P::param(0, P::kEnabled), 0);
        };
    };
    Stereo out[2] = {Stereo(0), Stereo(0)};
    const std::uint32_t blocks[2] = {1, 480};
    for (int k = 0; k < 2; ++k) {
        ParametricEq eq;
        Arena a(64);
        REQUIRE(eq.prepare({48000, 2, 480}, a));
        set_band(eq, 0, {FilterType::Peak, 800, 6, 2, 12});
        set_band(eq, 1, {FilterType::LowShelf, 200, 4, 1, 12});
        eq.set_param(P::param(0, P::kTarget), 1);
        out[k] = run(eq, 4800, blocks[k], tone(0.3, 300, 48000), tone(0.2, 1100, 48000), script(eq));
    }
    CHECK(peak_difference(out[0].l, out[1].l) < 1e-9);
    CHECK(peak_difference(out[0].r, out[1].r) < 1e-9);
}

// --- Discrete changes and channel modes ---------------------------------------------------

TEST_CASE("D1: re-sending a parameter's current value changes nothing at all") {
    const auto l = tone(0.2, 1000, 48000), r = tone(0.2, 700, 48000);
    std::vector<double> clean;
    // -1 = the untouched reference run.
    for (int field = -1; field <= static_cast<int>(P::kTarget) + 1; ++field) {
        ParametricEq eq;
        Arena a(64);
        REQUIRE(eq.prepare({48000, 2, 480}, a));
        eq.set_param(P::kChannelMode, 1);
        const double values[] = {static_cast<double>(FilterType::HighShelf), 1000, 12, 1, 24, 1, 1, 1};
        for (int k = 0; k <= static_cast<int>(P::kTarget); ++k) eq.set_param(P::param(0, static_cast<P::Field>(k)), values[k]);
        const auto out = run(eq, 19200, 480, l, r, [&](std::size_t at) {
            if (field < 0 || at < 4800) return;
            const auto k = static_cast<std::size_t>(field);
            const ParamId id = field > static_cast<int>(P::kTarget) ? P::kChannelMode : P::param(0, static_cast<P::Field>(field));
            eq.set_param(id, values[k]);
        });
        if (field < 0) clean = out.l;
        CAPTURE(field);
        CHECK(same_bits(out.l, clean));
    }
}

TEST_CASE("D1: re-sending a target during its ramp does not restart the ramp") {
    std::vector<double> clean;
    for (bool resend : {false, true}) {
        ParametricEq eq;
        Arena a(64);
        REQUIRE(eq.prepare({48000, 2, 96}, a));
        set_band(eq, 0, {FilterType::Peak, 1000, 0, 1, 12});
        const auto x = tone(0.2, 1000, 48000);
        const auto out = run(eq, 9600, 96, x, x, [&](std::size_t at) {
            if (at == 4800 || (resend && at > 4800)) eq.set_param(P::param(0, P::kGain), 12);
        });
        if (!resend) clean = out.l;
        else CHECK(same_bits(out.l, clean));
    }
}

TEST_CASE("D5: switching channel mode is click-free, and bands on both channels don't notice") {
    const double fs = 48000;
    const auto l = tone(0.25, 150, fs), r = tone(0.25, 170, fs);
    for (int from = 0; from < 3; ++from) {
        for (int to = 0; to < 3; ++to) {
            if (from == to) continue;
            CAPTURE(from);
            CAPTURE(to);
            // Bands aimed at one signal: fades, no clicks. Worst case is every tone at +12 dB.
            ParametricEq eq;
            Arena a(64);
            REQUIRE(eq.prepare({fs, 2, 256}, a));
            set_band(eq, 0, {FilterType::Peak, 200, 12, 1, 12});
            set_band(eq, 1, {FilterType::LowShelf, 300, -12, 1, 12});
            eq.set_param(P::param(0, P::kTarget), 1);
            eq.set_param(P::param(1, P::kTarget), 2);
            eq.set_param(P::kChannelMode, from);
            const auto out = run(eq, 25600, 256, l, r, [&](std::size_t at) {
                if (at == 12800) eq.set_param(P::kChannelMode, to);
            });
            const double w = 2 * kPi * 170 / fs, limit = 0.25 * std::pow(10.0, 12.0 / 20) * w * w * 1.5;
            CHECK(roughness(out.l, 4800, out.l.size()) < limit);
            CHECK(roughness(out.r, 4800, out.r.size()) < limit);

            // Bands on both: the same filtering in every mode, so the switch changes nothing.
            Stereo both[2] = {Stereo(0), Stereo(0)};
            for (int k = 0; k < 2; ++k) {
                ParametricEq e;
                Arena b(64);
                REQUIRE(e.prepare({fs, 2, 256}, b));
                set_band(e, 0, {FilterType::Peak, 200, 12, 1, 12});
                e.set_param(P::kChannelMode, from);
                both[k] = run(e, 12800, 256, l, r, [&](std::size_t at) {
                    if (k == 1 && at == 6400) e.set_param(P::kChannelMode, to);
                });
            }
            CHECK(same_bits(both[0].l, both[1].l));
            CHECK(same_bits(both[0].r, both[1].r));
        }
    }
}

TEST_CASE("No change clicks: random parameter changes on a low tone, without allocating") {
    std::mt19937 rng(3);
    std::uniform_int_distribution<int> pick(0, 7), band(0, 3), type(0, 7), target(0, 2), slope(1, 8);
    std::uniform_real_distribution<double> unit(0, 1);
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare({48000, 2, 128}, a));
    res::test::reset_rt_allocations();
    const auto out = run(eq, 48000 * 6, 128, tone(0.1, 60, 48000), tone(0.1, 85, 48000), [&](std::size_t at) {
        if (at % 640 != 0) return; // faster than the fades, so changes land in the middle of them
        const int b = band(rng);
        res::test::RtScope rt;
        switch (pick(rng)) {
        case 0: eq.set_param(P::param(b, P::kType), type(rng)); break;
        case 1: eq.set_param(P::param(b, P::kFreq), 30 * std::pow(300.0, unit(rng))); break;
        case 2: eq.set_param(P::param(b, P::kGain), 12 * unit(rng) - 6); break;
        case 3: eq.set_param(P::param(b, P::kGain), 0); break;
        case 4: eq.set_param(P::param(b, P::kQ), 0.3 + 2 * unit(rng)); break;
        case 5: eq.set_param(P::param(b, P::kSlope), 6 * slope(rng)); break;
        case 6: eq.set_param(P::param(b, P::kEnabled), unit(rng) < 0.7 ? 1 : 0); break;
        default:
            eq.set_param(P::param(b, P::kTarget), target(rng));
            eq.set_param(P::kChannelMode, target(rng));
        }
    });
    CHECK(res::test::rt_allocations() == 0);
    // Measured: 0.0004, from 20 ms ramps that start on a crest. A step of 0.001 (-60 dBFS) fails.
    CHECK(roughness(out.l, 0, out.l.size()) < 0.001);
    CHECK(roughness(out.r, 0, out.r.size()) < 0.001);
}

TEST_CASE("A discrete change taken back before the fade-out ends turns the fade around") {
    // 3 ms out of a 10 ms fade-out, then 10 ms back in, with the filter running on all the while.
    const double fs = 48000;
    const FilterSpec f{FilterType::Peak, 300, 12, 2, 12};
    const auto x = tone(0.2, 300, fs);
    struct Change {
        P::Field field;
        double value, original;
    };
    for (const Change& c : {Change{P::kType, 2, 0}, Change{P::kEnabled, 0, 1}, Change{P::kTarget, 1, 0}}) {
        ParametricEq eq;
        Arena a(64);
        REQUIRE(eq.prepare({fs, 2, 48}, a));
        eq.set_param(P::kChannelMode, 1);
        set_band(eq, 0, f);
        const std::size_t out_at = 24000, back_at = out_at + 144, in_at = back_at + 480;
        const auto y = run(eq, 28800, 48, x, x, [&](std::size_t at) {
            if (at == out_at) eq.set_param(P::param(0, c.field), c.value);
            if (at == back_at) eq.set_param(P::param(0, c.field), c.original);
        });
        res::test::ReferenceBand ref;
        double worst = 0;
        for (std::size_t i = 0; i < y.l.size(); ++i) {
            const double wet = ref.process(x(i), f, fs);
            double mix = 1;
            if (i >= out_at && i < back_at) mix = 1 - double(i - out_at + 1) / 480;
            if (i >= back_at && i < in_at) mix = 0.7 + 0.3 * double(i - back_at + 1) / 480;
            const double want = x(i) + mix * mix * (3 - 2 * mix) * (wet - x(i));
            if (i >= out_at) worst = std::max(worst, std::abs(y.l[i] - want));
        }
        CAPTURE(static_cast<int>(c.field));
        CHECK(dbfs(worst) < -120);
    }
}

TEST_CASE("Mid-side: a side-only cut leaves a mono signal untouched") {
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare({48000, 2, 4096}, a));
    eq.set_param(P::kChannelMode, static_cast<double>(P::ChannelMode::MidSide));
    eq.set_param(P::param(0, P::kTarget), static_cast<double>(P::BandTarget::Second));
    eq.set_param(P::param(0, P::kGain), -12);
    eq.set_param(P::param(0, P::kEnabled), 1);
    const auto x = tone(0.3, 1000, 48000); // mono: side = 0
    const auto out = run(eq, 4096, 4096, x, x);
    std::vector<double> ref(4096);
    for (std::size_t i = 0; i < ref.size(); ++i) ref[i] = x(i);
    CHECK(same_bits(out.l, ref));
    CHECK(same_bits(out.r, ref));
}

// --- Bad input ----------------------------------------------------------------------------

TEST_CASE("D5: NaN and infinite parameters are ignored") {
    const auto x = tone(0.2, 1000, 48000);
    std::vector<double> clean;
    for (bool poison : {false, true}) {
        ParametricEq eq;
        Arena a(64);
        REQUIRE(eq.prepare({48000, 2, 480}, a));
        set_band(eq, 0, {FilterType::Peak, 1000, 6, 1, 12});
        const auto out = run(eq, 19200, 480, x, x, [&](std::size_t at) {
            if (!poison || at < 4800) return;
            for (double bad : {kNan, kInf, -kInf}) {
                for (int k = 0; k <= static_cast<int>(P::kTarget); ++k) eq.set_param(P::param(0, static_cast<P::Field>(k)), bad);
                eq.set_param(P::kChannelMode, bad);
            }
        });
        if (!poison) clean = out.l;
        else CHECK(same_bits(out.l, clean));
        CHECK(eq.response_db(1000) == doctest::Approx(6.0).epsilon(1e-9));
    }
}

TEST_CASE("Huge finite parameters are clamped to the nearest valid value") {
    ParametricEq eq;
    Arena a(64);
    REQUIRE(eq.prepare({48000, 2, 480}, a));
    set_band(eq, 0, {FilterType::HighPass, 1000, 0, 0.7071, 24});
    eq.set_param(P::param(0, P::kSlope), 1e300); // 48 dB/oct
    CHECK(eq.response_db(500) == doctest::Approx(reference_db({FilterType::HighPass, 1000, 0, 0.7071, 48}, 500, 48000)).epsilon(1e-6));
    eq.set_param(P::param(0, P::kType), -1e300); // Peak
    eq.set_param(P::param(0, P::kGain), 1e300);  // +30 dB
    CHECK(eq.response_db(1000) == doctest::Approx(30.0).epsilon(1e-9));
}

TEST_CASE("NaN and infinite input samples count as silence, huge finite ones as +120 dBFS") {
    const auto clean = tone(0.2, 440, 48000);
    const auto is_bad = [](std::size_t i) { return i >= 1000 && i < 1300 && i % 7 == 0; };
    const double bad[2][3] = {{kNan, kInf, -kInf}, {1e300, -3.4e38, 1.0001e6}};
    const double same_as[2][3] = {{0, 0, 0}, {1e6, -1e6, 1e6}};
    for (int kind = 0; kind < 2; ++kind) {
        Stereo out[2] = {Stereo(0), Stereo(0)};
        for (int k = 0; k < 2; ++k) {
            const auto x = [&](std::size_t i) { return is_bad(i) ? (k == 0 ? same_as : bad)[kind][i % 3] : clean(i); };
            ParametricEq eq;
            Arena a(64);
            REQUIRE(eq.prepare({48000, 2, 64}, a));
            set_band(eq, 0, {FilterType::Peak, 100, 12, 10, 12});
            set_band(eq, 1, {FilterType::LowPass, 8000, 0, 0.7, 48});
            out[k] = run(eq, 4800, 64, x, x);
        }
        CAPTURE(kind);
        CHECK(same_bits(out[0].l, out[1].l));
        CHECK(same_bits(out[0].r, out[1].r));
        CHECK(std::isfinite(out[1].l.back()));
    }
}

TEST_CASE("Long silence decays to exact zero without denormals, and the next sound is unaffected") {
    ParametricEq eq, fresh;
    Arena a(64);
    REQUIRE(eq.prepare({48000, 2, 480}, a));
    REQUIRE(fresh.prepare({48000, 2, 480}, a));
    for (auto* e : {&eq, &fresh}) {
        set_band(*e, 0, {FilterType::Peak, 60, 12, 2, 12});
        set_band(*e, 1, {FilterType::HighPass, 25, 0, 0.7, 48});
        set_band(*e, 2, {FilterType::HighShelf, 5000, 6, 0.7, 12});
    }
    const auto silence = [](std::size_t) { return 0.0; };
    const auto x = tone(0.5, 60, 48000);
    run(fresh, 48000, 480, silence, silence); // same ramps and fades, no sound
    run(eq, 48000, 480, x, x);
    const auto quiet = run(eq, 48000 * 40, 480, silence, silence); // 40 s
    std::size_t subnormal = 0;
    for (double v : quiet.l) subnormal += std::fpclassify(v) == FP_SUBNORMAL ? 1u : 0u;
    CHECK(subnormal == 0);
    CHECK(quiet.l.back() == 0.0);
    CHECK(same_bits(run(eq, 4800, 480, x, x).l, run(fresh, 4800, 480, x, x).l));
}
