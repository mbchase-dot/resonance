#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <numeric>
#include <vector>

#include "harness.hpp"
#include "res/dsp/denormals.hpp"
#include "res/dsp/resampler.hpp"

using res::dsp::Resampler;
using res::test::tone_level_db;

namespace {
// Resamples `seconds` of a full-scale sine and returns the settled middle of the output.
std::vector<double> resampled_tone(Resampler& r, std::uint32_t in_rate, double f, double seconds = 1.0) {
    std::vector<double> x(static_cast<std::size_t>(in_rate * seconds));
    for (std::size_t i = 0; i < x.size(); ++i)
        x[i] = std::sin(2 * std::numbers::pi * std::fmod(f * static_cast<double>(i) / in_rate, 1.0));
    std::vector<double> y(r.max_output(x.size()));
    const double* ip = x.data();
    double* op = y.data();
    y.resize(r.process(&ip, x.size(), &op));
    REQUIRE(y.size() > 4000);
    return {y.begin() + 2000, y.end() - 2000};
}
} // namespace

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

TEST_CASE("Resampler: default is 128 taps at the lower rate") {
    Resampler r;
    REQUIRE(r.prepare(44100, 48000, 2));
    CHECK(r.latency_input_frames() == 64);
    REQUIRE(r.prepare(192000, 48000, 2));
    CHECK(r.latency_input_frames() == 4 * 64);
    REQUIRE(r.prepare(384000, 48000, 2));
    CHECK(r.latency_input_frames() == 8 * 64);
}

TEST_CASE("Resampler: large down-ratios reject everything that would alias below 20 kHz (F6)") {
    const std::uint32_t pairs[][2] = {{96000, 48000}, {192000, 48000}, {192000, 44100}, {384000, 48000}, {96000, 44100}};
    for (const auto& pair : pairs) {
        const std::uint32_t in = pair[0], out = pair[1];
        CAPTURE(in);
        CAPTURE(out);
        Resampler r;
        REQUIRE(r.prepare(in, out, 1));
        // None of the tones may come out at all, so the power of the whole output is the measure.
        // out - 20 kHz is the lowest that lands below 20 kHz, and where the filter has fallen least.
        double worst = -400;
        const double low = out - 20000.0, high = in / 2.0;
        for (int k = 0; k < 16; ++k) {
            r.reset();
            const auto y = resampled_tone(r, in, low * std::pow(high / low, k / 16.0), 0.15);
            double power = 0;
            for (double v : y) power += v * v;
            worst = std::max(worst, 10 * std::log10(2 * power / static_cast<double>(y.size()) + 1e-40));
        }
        CAPTURE(worst);
        CHECK(worst < -120.0);
        CHECK(worst < -155.0); // measured: -156.4 to -158.7 dB
        r.reset();
        CHECK(std::abs(tone_level_db(resampled_tone(r, in, 19000, 0.4), 19000, out)) < 0.001);
    }
}

TEST_CASE("Resampler: process() flushes denormals and restores the caller's floating-point state") {
    using Fp = res::dsp::ScopedFlushDenormals;
    if (Fp::kFlushBits == 0) return; // unknown CPU
    Resampler r;
    REQUIRE(r.prepare(44100, 48000, 1));
    // What a decaying filter leaves behind: without flushing the sums come out as denormals too.
    std::vector<double> x(2000, 1e-310), y(r.max_output(x.size()), 1.0);
    const double* ip = x.data();
    double* op = y.data();
    const auto before = Fp::read();
    const std::size_t n = r.process(&ip, x.size(), &op);
    CHECK((Fp::read() & Fp::kFlushBits) == (before & Fp::kFlushBits));
    REQUIRE(n > 2000);
    CHECK(std::count(y.begin(), y.begin() + static_cast<std::ptrdiff_t>(n), 0.0) == static_cast<std::ptrdiff_t>(n));
}

TEST_CASE("Resampler: 48 -> 44.1 kHz alias rejection at default quality") {
    // A tone at f above 22.05 kHz must vanish; what is left appears at 44100 - f. Measured there
    // by windowed correlation (harness.hpp), which knows nothing of the filter design. The limits
    // are the measured values rounded up.
    Resampler r;
    REQUIRE(r.prepare(48000, 44100, 1));
    auto alias = [&](double f) { return tone_level_db(resampled_tone(r, 48000, f), 44100 - f, 44100); };
    CHECK(tone_level_db(resampled_tone(r, 48000, 21100), 21100, 44100) > -20); // the bin does see a real 21.1 kHz tone
    const double at_23k = alias(23000);
    CAPTURE(at_23k);
    CHECK(at_23k < -156.0); // measured -156.8 dB
    double worst = -400;
    for (double f = 22750; f < 24000; f += 50) worst = std::max(worst, alias(f));
    CAPTURE(worst);
    CHECK(worst < -150.0); // measured -150.8 dB
    // Still falling just above the new Nyquist frequency; these aliases land above 21.5 kHz.
    CHECK(alias(22500) < -109.0); // measured -109.8 dB
    CHECK(alias(22100) < -56.0); // measured -56.1 dB

    // All of the residual, not only the expected alias.
    const auto y = resampled_tone(r, 48000, 23000);
    double sum = 0;
    for (double v : y) sum += v * v;
    CHECK(10 * std::log10(2 * sum / static_cast<double>(y.size())) < -150);

    // The passband pays nothing for it.
    for (double f : {20.0, 1000.0, 15000.0, 19000.0}) {
        CAPTURE(f);
        CHECK(std::abs(tone_level_db(resampled_tone(r, 48000, f, 2.0), f, 44100)) < 0.001);
    }
}

TEST_CASE("Resampler: 44.1 -> 48 kHz images at default quality") {
    // A tone at f also appears at 44100 - f, folded at 24 kHz.
    Resampler r;
    REQUIRE(r.prepare(44100, 48000, 1));
    CHECK(tone_level_db(resampled_tone(r, 44100, 19000), 48000 - 25100, 48000) < -144);
    CHECK(tone_level_db(resampled_tone(r, 44100, 1000), 48000 - 43100, 48000) < -144);
}

TEST_CASE("Resampler: bad settings are refused, and process() then does nothing") {
    std::vector<double> x(1000, 0.5), y(5000, 7.0);
    const double* ip[2] = {x.data(), x.data()};
    double* op[2] = {y.data(), y.data()};
    auto inert = [&](Resampler& r) {
        CHECK(r.max_output(1000) == 0);
        CHECK(r.process(ip, 1000, op) == 0);
        CHECK(y == std::vector<double>(5000, 7.0));
        r.reset();
    };
    Resampler never;
    inert(never);

    constexpr auto kMax = std::numeric_limits<std::uint32_t>::max();
    const std::uint32_t negative = static_cast<std::uint32_t>(-44100);
    const std::uint32_t bad[][3] = {{0, 48000, 2},        {48000, 0, 2},     {0, 0, 2},          {negative, 48000, 2},
                                    {48000, negative, 2}, {1, 48000, 2},     {48000, 1, 2},      {1, 1, 2},
                                    {kMax, kMax, 2},      {48000, kMax, 2},  {44100, 48001, 2},  {44100, 48000, 0},
                                    {44100, 48000, 17},   {44100, 48000, kMax}};
    for (const auto& b : bad) {
        CAPTURE(b[0]);
        CAPTURE(b[1]);
        CAPTURE(b[2]);
        Resampler fresh;
        CHECK_FALSE(fresh.prepare(b[0], b[1], b[2]));
        inert(fresh);
        Resampler used; // a failed prepare() must not leave the old state half replaced
        REQUIRE(used.prepare(44100, 48000, 2));
        CHECK_FALSE(used.prepare(b[0], b[1], b[2]));
        inert(used);
        CHECK(used.prepare(44100, 48000, 2));
    }
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const Resampler::Quality& q : {Resampler::Quality{1 << 30, 15.0, 0.95}, Resampler::Quality{128, nan, 0.95},
                                        Resampler::Quality{128, -1.0, 0.95}, Resampler::Quality{128, 15.0, nan},
                                        Resampler::Quality{128, 15.0, 0.0}, Resampler::Quality{128, 15.0, 2.0}}) {
        Resampler r;
        CHECK_FALSE(r.prepare(44100, 48000, 2, q));
        inert(r);
    }
}

TEST_CASE("Resampler: every pair of standard rates produces the right amount of audio") {
    const std::uint32_t rates[] = {8000, 16000, 22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000, 384000};
    for (std::uint32_t in : rates)
        for (std::uint32_t out : rates) {
            CAPTURE(in);
            CAPTURE(out);
            Resampler r;
            const bool ok = r.prepare(in, out, 1, {8, 5.0, 0.9}); // short filter: this is about counting
            if (std::max(in, out) / std::gcd(in, out) > 2048) { // documented limit: 22.05 <-> 384 kHz
                CHECK_FALSE(ok);
                continue;
            }
            REQUIRE(ok);
            std::vector<double> x(in / 10), y(r.max_output(x.size()));
            const double* ip = x.data();
            double* op = y.data();
            CHECK(r.process(&ip, x.size(), &op) == out / 10);
        }
}
