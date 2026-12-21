// Spike S4: resampler shootout. Linux-only bench (not part of the product build).
// Build: see tools/bench/README.md. Compares Resonance's polyphase resampler with
// libsamplerate (SRC_SINC_*) and speexdsp at several quality settings.
//
// Metrics (44.1 -> 48 kHz unless noted):
//   THD+N   1 kHz at -1 dBFS: residual after removing the fitted sine, dB relative to the sine
//   ripple  max deviation of 20 Hz..19 kHz tones from 0 dB, dB
//   alias   48 -> 44.1 kHz, 23 kHz tone at -1 dBFS: level of its alias at 21.1 kHz, dB
//           (this used to look for it below 20 kHz, where it can't be)
//   CPU     ns per output sample per channel (single thread)

#include <samplerate.h>
#include <speex/speex_resampler.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <numbers>
#include <string>
#include <vector>

#include "res/dsp/resampler.hpp"

using Fn = std::function<std::vector<double>(const std::vector<double>&, int, int)>;
constexpr double kPi = std::numbers::pi;

std::vector<double> tone(double f, int fs, double seconds, double amp) {
    std::vector<double> x(static_cast<std::size_t>(fs * seconds));
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = amp * std::sin(2 * kPi * f * double(i) / fs);
    return x;
}

// Least-squares fit of a sine at f (known), on a Blackman-Harris-free middle segment.
void fit(const std::vector<double>& y, double f, int fs, std::size_t a, std::size_t b, double& amp, double& resid_db) {
    double ss = 0, sc = 0, cc = 0, ys = 0, yc = 0;
    for (std::size_t i = a; i < b; ++i) {
        const double s = std::sin(2 * kPi * f * double(i) / fs), c = std::cos(2 * kPi * f * double(i) / fs);
        ss += s * s; cc += c * c; sc += s * c; ys += y[i] * s; yc += y[i] * c;
    }
    const double det = ss * cc - sc * sc;
    const double A = (ys * cc - yc * sc) / det, B = (yc * ss - ys * sc) / det;
    amp = std::hypot(A, B);
    double r = 0, p = 0;
    for (std::size_t i = a; i < b; ++i) {
        const double m = A * std::sin(2 * kPi * f * double(i) / fs) + B * std::cos(2 * kPi * f * double(i) / fs);
        r += (y[i] - m) * (y[i] - m);
        p += m * m;
    }
    resid_db = 10 * std::log10(std::max(r, 1e-300) / p);
}

// Level of the component at f under a Blackman-Harris window squared (sidelobes below -180 dB).
double level_db(const std::vector<double>& y, double f, int fs, double ref_amp) {
    const std::size_t a = 4000, n = y.size() - 8000;
    double re = 0, im = 0, norm = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const double t = 2 * kPi * double(i) / double(n - 1);
        const double bh = 0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2 * t) - 0.01168 * std::cos(3 * t);
        const double ph = 2 * kPi * std::fmod(f * double(i) / fs, 1.0);
        re += bh * bh * y[a + i] * std::cos(ph);
        im -= bh * bh * y[a + i] * std::sin(ph);
        norm += bh * bh;
    }
    return 20 * std::log10(std::max(2 * std::hypot(re, im) / norm, 1e-300) / ref_amp);
}

Fn res_fn(int taps, double beta, double pass) {
    return [=](const std::vector<double>& x, int in, int out) {
        res::dsp::Resampler r;
        r.prepare(static_cast<std::uint32_t>(in), static_cast<std::uint32_t>(out), 1, {taps, beta, pass});
        std::vector<double> y(r.max_output(x.size()));
        const double* ip = x.data();
        double* op = y.data();
        y.resize(r.process(&ip, x.size(), &op));
        const auto d = static_cast<std::size_t>(std::lround(r.latency_input_frames() * out / in));
        y.erase(y.begin(), y.begin() + static_cast<long>(std::min(d, y.size())));
        return y;
    };
}

Fn src_fn(int type) {
    return [=](const std::vector<double>& x, int in, int out) {
        std::vector<float> xf(x.begin(), x.end()), yf(x.size() * static_cast<std::size_t>(out) / static_cast<std::size_t>(in) + 64);
        SRC_DATA d{};
        d.data_in = xf.data();
        d.input_frames = static_cast<long>(xf.size());
        d.data_out = yf.data();
        d.output_frames = static_cast<long>(yf.size());
        d.src_ratio = double(out) / in;
        src_simple(&d, type, 1);
        return std::vector<double>(yf.begin(), yf.begin() + d.output_frames_gen);
    };
}

Fn speex_fn(int q) {
    return [=](const std::vector<double>& x, int in, int out) {
        int err = 0;
        auto* st = speex_resampler_init(1, static_cast<spx_uint32_t>(in), static_cast<spx_uint32_t>(out), q, &err);
        speex_resampler_skip_zeros(st);
        std::vector<float> xf(x.begin(), x.end()), yf(x.size() * static_cast<std::size_t>(out) / static_cast<std::size_t>(in) + 64);
        spx_uint32_t il = static_cast<spx_uint32_t>(xf.size()), ol = static_cast<spx_uint32_t>(yf.size());
        speex_resampler_process_float(st, 0, xf.data(), &il, yf.data(), &ol);
        speex_resampler_destroy(st);
        return std::vector<double>(yf.begin(), yf.begin() + ol);
    };
}

int main() {
    struct C { std::string name; Fn fn; };
    std::vector<C> cands = {
        {"res q32 (32 taps)", res_fn(32, 9.0, 0.88)},
        {"res q64 (64 taps)", res_fn(64, 12.0, 0.91)},
        {"res 128 taps, beta 14 (S4)", res_fn(128, 14.0, 0.95)},
        {"res 128 taps, beta 15.5 (default)", res_fn(128, 15.5, 0.95)},
        {"res 192 taps, beta 15.5", res_fn(192, 15.5, 0.95)},
        {"libsamplerate SINC_FASTEST", src_fn(SRC_SINC_FASTEST)},
        {"libsamplerate SINC_MEDIUM", src_fn(SRC_SINC_MEDIUM_QUALITY)},
        {"libsamplerate SINC_BEST", src_fn(SRC_SINC_BEST_QUALITY)},
        {"speexdsp q5", speex_fn(5)},
        {"speexdsp q10", speex_fn(10)},
    };
    const double amp = std::pow(10.0, -1.0 / 20.0);
    std::printf("| Candidate | THD+N 1 kHz (dB) | Ripple 20 Hz-19 kHz (dB) | Alias 23 kHz 48->44.1 (dB) | CPU (ns/sample) |\n");
    std::printf("|---|---|---|---|---|\n");
    for (auto& c : cands) {
        // THD+N
        auto y = c.fn(tone(1000, 44100, 2.0, amp), 44100, 48000);
        double a = 0, thdn = 0;
        fit(y, 1000, 48000, 10000, y.size() - 10000, a, thdn);
        // Ripple
        double ripple = 0;
        for (double f : {20.0, 100.0, 1000.0, 5000.0, 10000.0, 15000.0, 18000.0, 19000.0}) {
            auto yr = c.fn(tone(f, 44100, 1.0, amp), 44100, 48000);
            double ar = 0, dummy = 0;
            fit(yr, f, 48000, 8000, yr.size() - 8000, ar, dummy);
            ripple = std::max(ripple, std::abs(20 * std::log10(ar / amp)));
        }
        // Alias
        auto ya = c.fn(tone(23000, 48000, 1.0, amp), 48000, 44100);
        const double alias = level_db(ya, 21100, 44100, amp);
        // CPU: 10 s of audio, 44.1 -> 48
        auto big = tone(997, 44100, 10.0, amp);
        const auto t0 = std::chrono::steady_clock::now();
        auto yb = c.fn(big, 44100, 48000);
        const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / double(yb.size());
        std::printf("| %s | %.1f | %.4f | %.1f | %.1f |\n", c.name.c_str(), thdn, ripple, alias, ns);
        std::fflush(stdout);
    }
}
