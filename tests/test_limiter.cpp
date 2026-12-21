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
#include <string>
#include <vector>

#include "res/dsp/limiter.hpp"

using namespace res::dsp;

namespace {
constexpr double kPi = std::numbers::pi;
constexpr double kCeilingDb = -1.0;

// Independent true-peak meter: 16x oversampling with a 128-tap Kaiser-windowed sinc per point
// (beta 9, flat to 0.47 of the sample rate). The limiter's own detector is 4x with two short
// filters in a row.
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
            const double* at = x.data() + n;
            const double near_by = std::max({std::abs(at[0]), std::abs(point(at, kOver / 2)), std::abs(at[1])});
            peak = std::max(peak, near_by);
            // Points half a sample apart miss a crest by at most 3 dB, so the other phases can
            // only matter here if one of the three is within 4 dB of the peak so far.
            if (near_by < 0.63 * peak) continue;
            for (int p = 1; p < kOver; ++p) peak = std::max(peak, std::abs(point(at, p)));
        }
        return 20 * std::log10(peak);
    }

private:
    // The signal p / kOver samples after *at.
    double point(const double* at, int p) const {
        const double* x = at - kHalf + 1;
        const double* h = taps_[idx(p)].data();
        double acc = 0;
        for (int k = 0; k < 2 * kHalf; ++k) acc += x[k] * h[k];
        return acc;
    }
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

std::size_t idx(int i) { return static_cast<std::size_t>(i); }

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

// --- Full-band material for the ceiling test -----------------------------------------------

// Own noise on top of the generator, so every compiler gets the same signals.
class Noise {
public:
    explicit Noise(unsigned seed) : rng_(seed) {}
    double uniform() { return (double(rng_()) + 0.5) / 4294967296.0; } // 0 .. 1
    double gauss() {
        const double r = std::sqrt(-2 * std::log(uniform()));
        return r * std::cos(2 * kPi * uniform());
    }

private:
    std::mt19937 rng_;
};

double db(double x) { return std::pow(10.0, x / 20); }

std::vector<double> scaled_to_peak(std::vector<double> x, double peak) {
    double top = 0;
    for (double v : x) top = std::max(top, std::abs(v));
    for (double& v : x) v *= peak / top;
    return x;
}

// Bass drum, snare, noise hi-hats up to the Nyquist frequency, bass and chords.
std::vector<double> drum_and_synth_mix(std::size_t n, double fs, Noise& noise) {
    std::vector<double> x(n);
    const auto beat = static_cast<std::size_t>(fs * 0.25);
    const auto add = [&](std::size_t at, double seconds, const std::function<double(double)>& f) {
        const std::size_t end = std::min(n, at + static_cast<std::size_t>(fs * seconds));
        for (std::size_t i = at; i < end; ++i) x[i] += f(double(i - at) / fs);
    };
    for (std::size_t at = 0; at < n; at += beat) {
        add(at, 0.2, [](double t) { return 0.9 * std::sin(2 * kPi * (50 * t + 4.8 * (1 - std::exp(-25 * t)))) * std::exp(-9 * t); });
        add(at + beat / 2, 0.12, [&](double t) { return 0.5 * std::exp(-18 * t) * (0.6 * noise.gauss() + std::sin(2 * kPi * 190 * t)); });
        for (std::size_t k = 0; k < 4; ++k) {
            double a = noise.gauss(), b = noise.gauss();
            add(at + k * beat / 4, 0.05, [&](double t) {
                const double c = noise.gauss(), bright = c - 2 * b + a; // white noise tilted up by 12 dB/oct
                a = b;
                b = c;
                return 0.32 * std::exp(-60 * t) * bright;
            });
        }
    }
    const double root = 55 * std::exp2(noise.uniform());
    for (int note : {1, 4, 5, 6}) {
        for (int h = 1; h < 16 && root * note * h < 20000; ++h) {
            const double w = 2 * kPi * root * note * h / fs, ph = 2 * kPi * noise.uniform(), a = (note == 1 ? 0.3 : 0.1) / h;
            for (std::size_t i = 0; i < n; ++i) x[i] += a * std::sin(w * double(i) + ph);
        }
    }
    return scaled_to_peak(std::move(x), 1.0);
}

struct Named {
    std::string name;
    std::vector<double> x;
};

std::vector<Named> full_band_corpus(double fs, unsigned seed) {
    const auto n = static_cast<std::size_t>(fs * 0.6);
    Noise noise(seed);
    const auto white = make(n, [&](std::size_t) { return noise.gauss(); });
    const auto clipped = [](std::vector<double> x, double gain) {
        for (double& v : x) v = std::clamp(v * gain, -1.0, 1.0);
        return x;
    };
    const auto times = [](std::vector<double> x, double gain) {
        for (double& v : x) v *= gain;
        return x;
    };
    const auto square = [=](double hz) {
        return make(n, [=](std::size_t i) { return std::sin(2 * kPi * hz * double(i) / fs + 0.1) >= 0 ? 2.0 : -2.0; });
    };

    double p[3]{}; // pink: white noise through three one-pole filters (-3 dB/oct within 0.5 dB)
    const auto pink = make(n, [&](std::size_t i) {
        p[0] = 0.99765 * p[0] + white[i] * 0.0990460;
        p[1] = 0.96300 * p[1] + white[i] * 0.2965164;
        p[2] = 0.57000 * p[2] + white[i] * 1.0526913;
        return p[0] + p[1] + p[2] + white[i] * 0.1848;
    });
    const auto mix = drum_and_synth_mix(n, fs, noise);
    // First-order high shelf, +12 dB, 1.5 kHz: x plus three times its own high-pass.
    auto bright = clipped(mix, 3.2);
    const double k = std::tan(kPi * 1500 / fs), pole = (1 - k) / (1 + k);
    double last_x = 0, high = 0;
    for (double& v : bright) {
        high = pole * high + (v - last_x) / (1 + k);
        last_x = v;
        v += (db(12) - 1) * high;
    }
    const auto step = static_cast<std::size_t>(fs * 0.05);
    return {
        {"pink noise", scaled_to_peak(pink, db(10))},
        {"white noise bursts", make(n, [&](std::size_t i) { return white[i] * ((i / step) % 2 ? 1.2 : 0.3); })},
        {"white noise 60 dB louder at once", make(n, [&](std::size_t i) { return white[i] * ((i / step) % 4 == 3 ? 10 : 0.01); })},
        {"clipped white noise", times(clipped(white, 1.5), 2)},
        {"mix with noise hi-hats, +12 dB", times(mix, db(12))},
        {"the same, hard-clipped", times(clipped(mix, db(14)), 2)},
        {"clipped mix through a +12 dB high shelf", bright},
        {"naive square wave, 7 kHz", square(7000)},
        {"naive square wave, 997 Hz", square(997)},
        {"tone, 997 Hz", sine(n, 6, 997, fs)},
        {"tone, 17 kHz", sine(n, 6, 17000, fs)},
    };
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
                // 0.6 s: a tone that starts at once has a higher peak there, and the gain takes
                // six release times to forget it.
                const auto n = static_cast<std::size_t>(fs * 0.6);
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

TEST_CASE("L1: full-band material stays at or under the ceiling in true peak, in both latency modes") {
    // Seeds 3, 52 and 55 are the hardest of 1 to 60: they go over with a plain average of the
    // gain, or without the extra margin for steep gain drops or for a short look-ahead.
    double worst[2] = {-1e9, -1e9};
    for (double lookahead : {1.5, 0.5}) {
        for (double fs : {44100.0, 48000.0}) {
            for (unsigned seed : {1u, 3u, 52u, 55u}) {
                for (const Named& signal : full_band_corpus(fs, seed)) {
                    Prepared p(fs, lookahead);
                    const auto y = run(p.lim, signal.x);
                    const double tp = meter()(y, 64, y.size() - 64) - kCeilingDb;
                    CAPTURE(signal.name);
                    CAPTURE(seed);
                    CAPTURE(fs);
                    CAPTURE(lookahead);
                    CHECK(tp <= 0.0);
                    double& w = worst[lookahead == 0.5 ? 1 : 0];
                    w = std::max(w, tp);
                }
            }
        }
    }
    MESSAGE("full-band corpus, highest true peak relative to the ceiling: " << worst[0] << " dB, low latency " << worst[1] << " dB");
}

TEST_CASE("L1: tones in low-latency mode land less than 0.3 dB under the ceiling") {
    double highest = -1e9, lowest = 1e9;
    for (double fs : {44100.0, 48000.0}) {
        for (double hz : kTones) {
            Prepared p(fs, 0.5);
            const auto n = static_cast<std::size_t>(fs * 0.6);
            const auto y = run(p.lim, sine(n, kCeilingDb + 6, hz, fs));
            const double tp = meter()(y, n - 64 - static_cast<std::size_t>(fs * 0.012), n - 64) - kCeilingDb;
            highest = std::max(highest, tp);
            lowest = std::min(lowest, tp);
        }
    }
    MESSAGE("steady tones in low-latency mode, relative to the ceiling: " << lowest << " .. " << highest << " dB");
    CHECK(highest <= 0.0);
    CHECK(lowest > -0.3);
}

TEST_CASE("L1: full-band material 0.3 dB under the ceiling passes bit-identical") {
    for (double fs : {44100.0, 48000.0}) {
        for (Named& signal : full_band_corpus(fs, 5)) {
            std::vector<double>& x = signal.x;
            x.insert(x.begin(), 128, 0.0);
            x.insert(x.end(), 256, 0.0);
            const double gain = db(kCeilingDb - 0.3 - meter()(x, 64, x.size() - 64));
            for (double& v : x) v *= gain;
            CAPTURE(signal.name);
            CAPTURE(fs);
            Prepared p(fs);
            CHECK(is_delayed_copy(run(p.lim, x), x, p.lim.latency_frames()));
            CHECK(p.lim.gain_reduction_db() == 0.0);
        }
    }
}

TEST_CASE("L1: peaks only 0.02 dB over the ceiling are not overlooked") {
    const std::size_t piece = 3000, pad = 128;
    for (double fs : {44100.0, 48000.0}) {
        for (const Named& signal : full_band_corpus(fs, 1)) {
            const std::vector<double>& x = signal.x;
            for (std::size_t at = 0; at + piece <= x.size(); at += piece) {
                std::vector<double> y(pad + piece + 512);
                std::copy_n(x.data() + at, piece, y.data() + pad);
                const double gain = db(kCeilingDb + 0.02 - meter()(y, 64, y.size() - 64));
                for (double& v : y) v *= gain;
                Prepared p(fs);
                y = run(p.lim, y);
                CAPTURE(signal.name);
                CAPTURE(fs);
                CAPTURE(at);
                CHECK(meter()(y, 64, y.size() - 64) <= kCeilingDb);
            }
        }
    }
}

TEST_CASE("L1: quiet samples that add up to a peak between them are still caught") {
    // Each sample has the sign of the sinc at its distance from the middle of the burst, which
    // is the pattern that gives the highest peak there for a given sample level: +9 dB for
    // these 64 samples. The detector must not take the low samples for quiet audio.
    for (double over : {0.5, 3.0}) {
        std::vector<double> x(4000);
        for (int k = 0; k < 32; ++k) x[idx(2000 - k)] = x[idx(2001 + k)] = k % 2 ? -1.0 : 1.0;
        const double gain = db(kCeilingDb + over - meter()(x, 100, x.size() - 100));
        for (double& v : x) v *= gain;
        CHECK(gain < db(kCeilingDb - 5.5));
        Prepared p(48000);
        const auto y = run(p.lim, x);
        CAPTURE(over);
        CHECK(meter()(y, 100, y.size() - 100) <= kCeilingDb);
        CHECK(p.lim.gain_reduction_db() > 0.0);
    }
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
        const auto n = static_cast<std::size_t>(fs * 0.6);
        const auto y = run(p.lim, make(n, [](std::size_t i) { return 2.0 * std::sin(kPi / 2 * double(i) + kPi / 4); }));
        CAPTURE(fs);
        const double tp = meter()(y, n - 2000, n - 64) - kCeilingDb;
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

TEST_CASE("Limiter: any mix of block sizes gives the same output, across quiet and loud stretches") {
    // The detector rests during quiet stretches; when it does depends on the block size, the
    // sound must not.
    for (double fs : {44100.0, 192000.0}) {
        Noise noise(3);
        const auto n = static_cast<std::size_t>(fs * 0.5);
        auto x = make(n, [&](std::size_t i) { return noise.gauss() * ((i / 700) % 3 == 0 ? 1.5 : i / 9000 % 2 ? 0.02 : 0.2); });
        for (std::size_t i = 9000; i < n; i += 1231) x[i] = 1e4; // so loud that every tap of the detector counts
        std::vector<double> want;
        for (std::size_t block : {std::size_t{1}, std::size_t{63}, std::size_t{480}, n, std::size_t{0}}) {
            Prepared p(fs);
            auto y = x, r = x;
            std::mt19937 rng(9);
            for (std::size_t at = 0; at < n;) {
                const std::size_t len = std::min(block ? block : rng() % 200, n - at); // 0: random sizes, empty ones too
                std::array<double*, 2> q{y.data() + at, r.data() + at};
                Block b(q.data(), 2, static_cast<std::uint32_t>(len));
                p.lim.process(b);
                at += len;
            }
            if (want.empty()) want = y;
            CAPTURE(block);
            CHECK(std::memcmp(y.data(), want.data(), n * sizeof(double)) == 0);
        }
    }
}

TEST_CASE("Limiter: a peak on one channel turns every channel down by the same gain") {
    for (std::size_t loud : {std::size_t{0}, std::size_t{1}}) {
        Prepared p(48000);
        std::array<std::vector<double>, 2> x{std::vector<double>(9600, 0.125), std::vector<double>(9600, 0.125)};
        for (std::size_t i = 4000; i < 4500; ++i) x[loud][i] = 4.0;
        const auto in = x;
        std::array<double*, 2> q{x[0].data(), x[1].data()};
        Block b(q.data(), 2, 9600);
        p.lim.process(b);
        const std::size_t d = p.lim.latency_frames();
        double top = 0, lowest = 1;
        bool same = true;
        for (std::size_t i = d; i < x[0].size(); ++i) {
            const double g = x[1 - loud][i] / 0.125;
            top = std::max(top, std::abs(x[loud][i]));
            lowest = std::min(lowest, g);
            same = same && x[loud][i] == in[loud][i - d] * g; // 0.125: dividing it out is exact
        }
        CAPTURE(loud);
        CHECK(same);
        CHECK(top <= db(kCeilingDb));
        CHECK(lowest < 0.23);
    }
}

TEST_CASE("Limiter: after reset() it is as new") {
    Prepared used(48000), fresh(48000);
    run(used.lim, sine(9000, 20, 997, 48000));
    CHECK(used.lim.gain_reduction_db() > 10);
    used.lim.reset();
    CHECK(used.lim.gain_reduction_db() == 0.0);
    const auto x = sine(9600, 3, 440, 48000);
    const auto want = run(fresh.lim, x), got = run(used.lim, x);
    CHECK(std::memcmp(want.data(), got.data(), want.size() * sizeof(double)) == 0);
}

TEST_CASE("Limiter: a lower ceiling also holds for audio that was quiet under the old one") {
    // Quiet samples that add up to a peak 9 dB above them, as in the L1 test, but every one of
    // them under the level where the detector rests while the ceiling is at 0 dB. The ceiling
    // drops when the whole burst (1985 to 2016) is in and none of it has been judged, as a peak is
    // known kDetectDelay + 1 = 50 frames late.
    std::vector<double> x(4000);
    for (int k = 0; k < 16; ++k) x[idx(2000 - k)] = x[idx(2001 + k)] = k % 2 ? -0.24 : 0.24;
    CHECK(meter()(x, 100, x.size() - 100) > -5);
    TruePeakLimiter lim;
    Arena arena(1 << 18);
    lim.set_param(TruePeakLimiter::kCeilingDb, 0);
    REQUIRE(lim.prepare({48000, 1, 64}, arena));
    for (std::size_t at = 0; at < x.size(); at += 16) {
        if (at == 2032) lim.set_param(TruePeakLimiter::kCeilingDb, -12);
        double* p = x.data() + at;
        Block b(&p, 1, static_cast<std::uint32_t>(std::min<std::size_t>(16, x.size() - at)));
        lim.process(b);
    }
    CHECK(meter()(x, 100, x.size() - 100) <= -12);
}

TEST_CASE("Limiter: a new release time takes effect while it recovers") {
    // A burst, then a constant quiet level: from then on output / input is the gain itself. After
    // the look-ahead it follows 1 - (1 - g) exp(-t / release), whatever the averages before did.
    const double fs = 48000, level = 0.01;
    for (double release : {25.0, 400.0}) {
        Prepared p(fs);
        std::vector<double> x(24000, level);
        for (std::size_t i = 1000; i < 1100; ++i) x[i] = 4.0;
        const std::size_t change = 2400;
        std::vector<double> r = x;
        for (std::size_t at = 0; at < x.size(); at += 48) {
            if (at == change) p.lim.set_param(TruePeakLimiter::kReleaseMs, release);
            std::array<double*, 2> q{x.data() + at, r.data() + at};
            Block b(q.data(), 2, 48);
            p.lim.process(b);
        }
        const std::size_t from = change + 480; // the change has passed through the averages
        const double start = 1 - x[from] / level;
        CAPTURE(release);
        CHECK(start > 0.2);
        for (double ms : {5.0, 20.0, 50.0}) {
            const double left = 1 - x[from + static_cast<std::size_t>(ms * 48)] / level;
            CAPTURE(ms);
            CHECK(left == doctest::Approx(start * std::exp(-ms / release)).epsilon(1e-6));
        }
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

TEST_CASE("Limiter treats NaN and infinite samples as silence and keeps limiting") {
    const double inf = std::numeric_limits<double>::infinity();
    const double bad[] = {std::numeric_limits<double>::quiet_NaN(), inf, -inf};
    auto silenced = sine(9600, 6, 1000, 48000), broken = silenced;
    for (std::size_t i = 2000; i < 2300; i += 7) {
        silenced[i] = 0;
        broken[i] = bad[i % 3];
    }
    Prepared a(48000), b(48000);
    const auto want = run(a.lim, silenced), got = run(b.lim, broken);
    CHECK(std::memcmp(want.data(), got.data(), want.size() * sizeof(double)) == 0);
}

TEST_CASE("L3: huge but finite samples are limited, not muted") {
    for (double lookahead : {0.5, 1.5}) {
        for (double level : {1e5, 9.9e5, 1.1e6, 1e7, 3.4e38, 1e300}) {
            // A tone that loud throughout: comes out at the ceiling like any other loud tone.
            Prepared p(48000, lookahead);
            const auto y = run(p.lim, make(28800, [=](std::size_t i) { return level * std::sin(2 * kPi * 997 * double(i) / 48000); }));
            const double tp = meter()(y, 64, y.size() - 64) - kCeilingDb;
            const double end = meter()(y, y.size() - 1000, y.size() - 64) - kCeilingDb;
            CAPTURE(lookahead);
            CAPTURE(level);
            CHECK(tp <= 0.0);
            CHECK(end > -0.3);
        }
        // One such sample in normal audio: a peak at the ceiling, then the audio comes back.
        for (double spike : {2e6, -1e300}) {
            Prepared p(48000, lookahead);
            auto x = sine(48000 * 5, -12, 440, 48000);
            x[4000] = spike;
            const auto y = run(p.lim, x);
            const double at = y[4000 + p.lim.latency_frames()];
            CAPTURE(spike);
            CHECK(std::abs(at) <= db(kCeilingDb));
            CHECK(std::abs(at) > db(kCeilingDb - 1.5)); // the gain falls 126 dB within the look-ahead
            CHECK(std::signbit(at) == std::signbit(spike));
            CHECK(is_delayed_copy(y, x, p.lim.latency_frames(), 48000 * 4));
        }
    }
}
