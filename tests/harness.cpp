#include "harness.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <random>

namespace res::test {

using dsp::Block;

void settle(dsp::Effect& fx, const dsp::StreamSpec& spec, double seconds) {
    std::vector<std::vector<double>> ch(spec.channels, std::vector<double>(spec.max_block_frames, 0.0));
    std::array<double*, dsp::kMaxChannels> p{};
    for (std::uint32_t c = 0; c < spec.channels; ++c) p[c] = ch[c].data();
    const auto total = static_cast<std::uint64_t>(seconds * spec.sample_rate);
    for (std::uint64_t t = 0; t < total; t += spec.max_block_frames) {
        for (auto& v : ch) std::fill(v.begin(), v.end(), 0.0);
        Block b(p.data(), spec.channels, spec.max_block_frames);
        fx.process(b);
    }
    fx.reset(); // clear filter memory; parameters stay where the ramps ended
}

std::vector<double> impulse_response(dsp::Effect& fx, const dsp::StreamSpec& spec, std::uint32_t frames) {
    std::vector<double> out;
    out.reserve(frames);
    std::vector<std::vector<double>> ch(spec.channels, std::vector<double>(spec.max_block_frames));
    std::array<double*, dsp::kMaxChannels> p{};
    for (std::uint32_t c = 0; c < spec.channels; ++c) p[c] = ch[c].data();
    std::uint32_t t = 0;
    while (t < frames) {
        const std::uint32_t n = std::min(spec.max_block_frames, frames - t);
        for (auto& v : ch) std::fill(v.begin(), v.end(), 0.0);
        if (t == 0)
            for (auto& v : ch) v[0] = 1.0;
        Block b(p.data(), spec.channels, n);
        fx.process(b);
        out.insert(out.end(), ch[0].begin(), ch[0].begin() + n);
        t += n;
    }
    return out;
}

double ir_magnitude_db(const std::vector<double>& ir, double f, double fs) {
    const double w = 2 * std::numbers::pi * f / fs;
    // Recurrence for e^{-jwn}: avoids a sin/cos per sample.
    const std::complex<double> step = std::polar(1.0, -w);
    std::complex<double> z{1.0, 0.0}, acc{0.0, 0.0};
    for (std::size_t n = 0; n < ir.size(); ++n) {
        acc += ir[n] * z;
        z *= step;
        if ((n & 1023) == 1023) z /= std::abs(z); // keep |z| = 1
    }
    return 20 * std::log10(std::max(std::abs(acc), 1e-30));
}

double sweep_max_deviation_db(dsp::Effect& fx, const dsp::StreamSpec& spec,
                              const std::function<double(double)>& expected_db, std::uint32_t ir_frames) {
    const auto ir = impulse_response(fx, spec, ir_frames);
    double worst = 0;
    const double top = std::min(20000.0, 0.45 * spec.sample_rate);
    for (double f = 20; f <= top; f *= std::pow(2.0, 1.0 / 12)) worst = std::max(worst, std::abs(ir_magnitude_db(ir, f, spec.sample_rate) - expected_db(f)));
    return worst;
}

double null_residual_dbfs(dsp::Effect& a, dsp::Effect& b, const dsp::StreamSpec& spec, int blocks) {
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> ud(-0.5, 0.5);
    const std::size_t n = spec.max_block_frames;
    std::vector<std::vector<double>> xa(spec.channels, std::vector<double>(n)), xb = xa;
    std::array<double*, dsp::kMaxChannels> pa{}, pb{};
    for (std::uint32_t c = 0; c < spec.channels; ++c) { pa[c] = xa[c].data(); pb[c] = xb[c].data(); }
    double peak = 0;
    for (int k = 0; k < blocks; ++k) {
        for (std::uint32_t c = 0; c < spec.channels; ++c)
            for (std::size_t i = 0; i < n; ++i) xa[c][i] = xb[c][i] = ud(rng);
        Block ba(pa.data(), spec.channels, spec.max_block_frames), bb(pb.data(), spec.channels, spec.max_block_frames);
        a.process(ba);
        b.process(bb);
        for (std::uint32_t c = 0; c < spec.channels; ++c)
            for (std::size_t i = 0; i < n; ++i) peak = std::max(peak, std::abs(xa[c][i] - xb[c][i]));
    }
    return peak == 0 ? -400.0 : 20 * std::log10(peak);
}

double tone_level_db(const std::vector<double>& x, double f, double fs) {
    auto i0 = [](double v) { // modified Bessel function by its power series
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 200 && term > sum * 1e-18; ++k) {
            term *= (v / (2.0 * k)) * (v / (2.0 * k));
            sum += term;
        }
        return sum;
    };
    const double n1 = static_cast<double>(x.size()) - 1.0;
    double re = 0, im = 0, norm = 0;
    for (std::size_t n = 0; n < x.size(); ++n) {
        const double r = 2.0 * static_cast<double>(n) / n1 - 1.0;
        const double w = i0(30.0 * std::sqrt(std::max(0.0, 1.0 - r * r)));
        const double turns = f * static_cast<double>(n) / fs;
        const double ph = 2 * std::numbers::pi * (turns - std::floor(turns));
        re += w * x[n] * std::cos(ph);
        im -= w * x[n] * std::sin(ph);
        norm += w;
    }
    return 20 * std::log10(std::max(2.0 * std::hypot(re, im) / norm, 1e-30));
}

} // namespace res::test
