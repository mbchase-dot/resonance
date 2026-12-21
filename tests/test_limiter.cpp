#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

#include "res/dsp/limiter.hpp"

using namespace res::dsp;

namespace {
constexpr double kPi = std::numbers::pi;
constexpr double kCeilingDb = -1.0;

// Independent true-peak meter: 16x oversampling with a 128-tap Kaiser-windowed sinc per point
// (flat to 0.47 of the sample rate), against the limiter's own 4x, 32 taps.
class TruePeakMeter {
public:
    static constexpr int kOver = 16, kHalf = 64;

    TruePeakMeter() {
        for (int p = 0; p < kOver; ++p) {
            for (int k = -kHalf + 1; k <= kHalf; ++k) {
                const double t = k - double(p) / kOver, r = t / kHalf;
                const double sinc = t == 0 ? 1.0 : std::sin(kPi * t) / (kPi * t);
                taps_[idx(p)][idx(k + kHalf - 1)] = std::abs(r) < 1 ? sinc * i0(9.0 * std::sqrt(1 - r * r)) / i0(9.0) : 0.0;
            }
        }
    }

    // In dB, over x[from, to), which must be at least kHalf samples away from both ends of x.
    double operator()(const std::vector<double>& x, std::size_t from, std::size_t to) const {
        double peak = 0;
        for (std::size_t n = from; n < to; ++n) {
            for (const auto& phase : taps_) {
                double acc = 0;
                for (std::size_t k = 0; k < phase.size(); ++k) acc += x[n - kHalf + 1 + k] * phase[k];
                peak = std::max(peak, std::abs(acc));
            }
        }
        return 20 * std::log10(peak);
    }

private:
    static std::size_t idx(int i) { return static_cast<std::size_t>(i); }
    static double i0(double x) { // modified Bessel function by its integral: mean of exp(x cos t)
        double sum = 0;
        for (int i = 0; i < 256; ++i) sum += std::exp(x * std::cos(kPi * (i + 0.5) / 256));
        return sum / 256;
    }
    std::array<std::array<double, 2 * kHalf>, kOver> taps_{};
};
const TruePeakMeter& meter() {
    static const TruePeakMeter m;
    return m;
}

std::vector<double> make(std::size_t n, const std::function<double(std::size_t)>& f) {
    std::vector<double> x(n);
    for (std::size_t i = 0; i < n; ++i) x[i] = f(i);
    return x;
}

std::vector<double> sine(std::size_t n, double level_db, double hz, double fs, double phase = 0.3) {
    const double a = std::pow(10.0, level_db / 20);
    return make(n, [=](std::size_t i) { return a * std::sin(2 * kPi * hz * double(i) / fs + phase); });
}

// Noise made of 200 tones up to `top` Hz, so it holds nothing close to the Nyquist frequency.
std::vector<double> band_noise(std::size_t n, double top, double fs, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> freq(30, top), phase(0, 2 * kPi);
    std::vector<double> x(n);
    for (int k = 0; k < 200; ++k) {
        const double w = 2 * kPi * freq(rng) / fs, ph = phase(rng);
        for (std::size_t i = 0; i < n; ++i) x[i] += 0.05 * std::sin(w * double(i) + ph);
    }
    return x;
}

std::vector<double> run(TruePeakLimiter& lim, std::vector<double> x, std::size_t block = 480) {
    std::vector<double> r = x;
    for (std::size_t at = 0; at < x.size(); at += block) {
        std::array<double*, 2> q{x.data() + at, r.data() + at};
        Block b(q.data(), 2, static_cast<std::uint32_t>(std::min(block, x.size() - at)));
        lim.process(b);
    }
    CHECK(std::memcmp(x.data(), r.data(), x.size() * sizeof(double)) == 0); // linked: same on both
    return x;
}

struct Prepared {
    TruePeakLimiter lim;
    Arena arena{1 << 18};
    explicit Prepared(double fs, double lookahead_ms = 1.5) {
        lim.set_param(TruePeakLimiter::kLookaheadMs, lookahead_ms);
        lim.set_param(TruePeakLimiter::kCeilingDb, kCeilingDb);
        REQUIRE(lim.prepare({fs, 2, 480}, arena));
    }
};

bool is_delayed_copy(const std::vector<double>& y, const std::vector<double>& x, std::size_t delay, std::size_t from = 0) {
    return std::memcmp(y.data() + from + delay, x.data() + from, (x.size() - from - delay) * sizeof(double)) == 0;
}

const double kTones[] = {100, 440, 1000, 3000, 6000, 8000, 11025, 12000, 14000, 16000, 17000, 18000};
} // namespace

TEST_CASE("D2: a steady tone over the ceiling comes out just under it, from 100 Hz to 18 kHz") {
    double highest = -1e9, lowest = 1e9;
    for (double fs : {44100.0, 48000.0, 96000.0}) {
        for (double hz : kTones) {
            for (double over : {0.2, 1.0, 12.0}) {
                Prepared p(fs);
                const auto n = static_cast<std::size_t>(fs * 0.3);
                const auto y = run(p.lim, sine(n, kCeilingDb + over, hz, fs));
                // The last 12 ms: at least one full cycle of every tone.
                const double tp = meter()(y, n - 64 - static_cast<std::size_t>(fs * 0.012), n - 64) - kCeilingDb;
                CAPTURE(fs);
                CAPTURE(hz);
                CAPTURE(over);
                CHECK(tp <= 0.0);
                CHECK(tp > -0.1); // the card allows 0.3
                highest = std::max(highest, tp);
                lowest = std::min(lowest, tp);
            }
        }
    }
    MESSAGE("steady tones, true peak relative to the ceiling: " << lowest << " .. " << highest << " dB");
}

TEST_CASE("D2: quiet and just-under-the-ceiling signals pass bit-identical, only delayed") {
    for (double fs : {44100.0, 48000.0, 96000.0}) {
        for (double hz : kTones) {
            for (double under : {-0.01, -5.0, -60.0}) {
                Prepared p(fs);
                // Fade in over 10 ms: a hard start would itself overshoot.
                auto x = sine(static_cast<std::size_t>(fs * 0.1), kCeilingDb + under, hz, fs);
                const auto fade = static_cast<std::size_t>(fs * 0.01);
                for (std::size_t i = 0; i < fade; ++i) x[i] *= 0.5 - 0.5 * std::cos(kPi * double(i) / double(fade));
                CAPTURE(fs);
                CAPTURE(hz);
                CAPTURE(under);
                CHECK(is_delayed_copy(run(p.lim, x), x, p.lim.latency_frames()));
            }
        }
    }
    // Dense material whose true peak (by the independent meter) sits 0.05 dB under the ceiling.
    auto x = band_noise(9600, 18000, 48000, 1);
    std::vector<double> padded(9600 + 256);
    std::copy(x.begin(), x.end(), padded.begin() + 128);
    const double gain = std::pow(10.0, (kCeilingDb - 0.05 - meter()(padded, 64, padded.size() - 64)) / 20);
    for (double& v : padded) v *= gain;
    Prepared p(48000);
    CHECK(is_delayed_copy(run(p.lim, padded), padded, p.lim.latency_frames()));
}

TEST_CASE("Loud programme material with bursts stays under the ceiling in true peak") {
    for (double lookahead : {0.5, 1.5}) {
        for (double top : {5000.0, 20000.0}) {
            auto x = band_noise(14400, top, 48000, 7);
            for (std::size_t i = 0; i < x.size(); ++i) { // 25 ms bursts, 20 dB louder, 1 ms edges
                const double u = std::fmod(double(i) / 48.0, 50.0);
                const double on = std::clamp(std::min(u - 25.0, 50.0 - u), 0.0, 1.0);
                x[i] *= 0.4 + 3.6 * (0.5 - 0.5 * std::cos(kPi * on));
            }
            Prepared p(48000, lookahead);
            const auto y = run(p.lim, x);
            const double tp = meter()(y, 64, y.size() - 64) - kCeilingDb;
            CAPTURE(lookahead);
            CAPTURE(top);
            MESSAGE("bursts up to " << top << " Hz, look-ahead " << lookahead << " ms: " << tp << " dB relative to the ceiling");
            CHECK(tp <= 0.0);
        }
    }
}

TEST_CASE("Limiter keeps true peaks under the ceiling when samples miss them by 3 dB") {
    for (double fs : {44100.0, 48000.0, 96000.0}) {
        Prepared p(fs);
        // fs/4 with a 45 degree phase: sample peaks are 0.707 of the true peak.
        const auto y = run(p.lim, make(9600, [](std::size_t i) { return 2.0 * std::sin(kPi / 2 * double(i) + kPi / 4); }));
        CAPTURE(fs);
        const double tp = meter()(y, 7000, 9000) - kCeilingDb;
        CHECK(tp <= 0.0);
        CHECK(tp > -0.1);
    }
}

TEST_CASE("Limiter never lets a sample exceed the ceiling on loud noise with transients") {
    Prepared p(48000);
    std::mt19937 rng(42);
    std::normal_distribution<double> nd(0, 0.3);
    const auto x = make(96000, [&](std::size_t i) { return nd(rng) * ((i / 4800) % 2 ? 4.0 : 1.0); }); // bursts
    const auto y = run(p.lim, x);
    double mx = 0;
    for (double v : y) mx = std::max(mx, std::abs(v));
    CHECK(mx <= std::pow(10.0, kCeilingDb / 20.0) + 1e-12);
    CHECK(p.lim.gain_reduction_db() >= 0.0);
}

TEST_CASE("After a loud passage the limiter lets go completely") {
    Prepared p(48000);
    auto x = sine(48000 * 4, kCeilingDb - 6, 997, 48000);
    for (std::size_t i = 0; i < 24000; ++i) x[i] *= 8;
    const auto y = run(p.lim, x);
    CHECK(is_delayed_copy(y, x, p.lim.latency_frames(), 48000 * 3)); // 2.5 s later: 25 release times
    CHECK(p.lim.gain_reduction_db() == 0.0);
}

TEST_CASE("Limiter: block size 1 gives the same output as 480, and the latency is what it reports") {
    for (double lookahead : {0.5, 1.5, 5.0}) {
        const auto x = sine(9600, 6, 1234, 48000);
        Prepared a(48000, lookahead), b(48000, lookahead);
        const auto ya = run(a.lim, x, 480), yb = run(b.lim, x, 1);
        CHECK(std::memcmp(ya.data(), yb.data(), ya.size() * sizeof(double)) == 0);

        Prepared c(48000, lookahead);
        const auto y = run(c.lim, make(2000, [](std::size_t i) { return i == 100 ? 0.25 : 0.0; }));
        const auto at = static_cast<std::size_t>(std::find(y.begin(), y.end(), 0.25) - y.begin());
        CHECK(at == 100 + c.lim.latency_frames());
        CHECK(c.lim.info().latency_frames == c.lim.latency_frames());
    }
}

TEST_CASE("D5: limiter ignores NaN and infinite parameters") {
    const auto x = sine(9600, 6, 1000, 48000);
    Prepared clean(48000), poisoned(48000);
    const double inf = std::numeric_limits<double>::infinity();
    for (double bad : {std::numeric_limits<double>::quiet_NaN(), inf, -inf})
        for (ParamId id : {TruePeakLimiter::kCeilingDb, TruePeakLimiter::kReleaseMs, TruePeakLimiter::kLookaheadMs})
            poisoned.lim.set_param(id, bad);
    const auto want = run(clean.lim, x), got = run(poisoned.lim, x);
    CHECK(std::memcmp(want.data(), got.data(), want.size() * sizeof(double)) == 0);
    REQUIRE(poisoned.lim.prepare({48000, 2, 480}, poisoned.arena)); // the look-ahead applies here
    CHECK(poisoned.lim.latency_frames() == clean.lim.latency_frames());
}

TEST_CASE("Limiter treats NaN, infinite and absurd samples as silence and keeps limiting") {
    const double inf = std::numeric_limits<double>::infinity();
    const double bad[] = {std::numeric_limits<double>::quiet_NaN(), inf, -inf, 1e300, -3.4e38};
    auto silenced = sine(9600, 6, 1000, 48000), broken = silenced;
    for (std::size_t i = 2000; i < 2300; i += 7) {
        silenced[i] = 0;
        broken[i] = bad[i % 5];
    }
    Prepared a(48000), b(48000);
    const auto want = run(a.lim, silenced), got = run(b.lim, broken);
    CHECK(std::memcmp(want.data(), got.data(), want.size() * sizeof(double)) == 0);
}
