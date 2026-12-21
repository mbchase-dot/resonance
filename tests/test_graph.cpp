#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

#include "res/dsp/gain.hpp"
#include "res/dsp/graph.hpp"
#include "res/dsp/limiter.hpp"
#include "res/dsp/parametric_eq.hpp"

using namespace res::dsp;

namespace {
std::unique_ptr<Graph> gain_graph(const StreamSpec& spec, double db) {
    auto g = std::make_unique<Graph>();
    auto gain = std::make_unique<GainEffect>();
    gain->set_param(GainEffect::kGainDb, db);
    g->add(std::move(gain));
    REQUIRE(g->prepare(spec, 4096));
    return g;
}
} // namespace

TEST_CASE("GraphHost swaps graphs with a crossfade and returns the old one for deletion") {
    const StreamSpec spec{48000, 2, 256};
    GraphHost host(spec, 20.0);
    auto g1 = gain_graph(spec, 0.0);
    REQUIRE(host.submit(g1));
    auto busy = gain_graph(spec, 0.0);

    std::vector<double> out;
    double phase = 0;
    auto run = [&](int blocks) {
        for (int k = 0; k < blocks; ++k) {
            std::array<std::vector<double>, 2> buf{std::vector<double>(256), std::vector<double>(256)};
            for (std::size_t i = 0; i < 256; ++i) {
                buf[0][i] = buf[1][i] = 0.5 * std::sin(phase);
                phase += 2 * std::numbers::pi * 200 / 48000;
            }
            std::array<double*, 2> p{buf[0].data(), buf[1].data()};
            Block b(p.data(), 2, 256);
            host.process(b);
            out.insert(out.end(), buf[0].begin(), buf[0].end());
        }
    };
    run(4);
    auto g2 = gain_graph(spec, -12.0);
    REQUIRE(host.submit(g2));
    CHECK_FALSE(host.submit(busy)); // one pending at a time
    run(1);
    CHECK(host.crossfading());
    run(10);
    CHECK_FALSE(host.crossfading());
    CHECK(host.collect() == 1);

    // Continuity: no step larger than the clean signal's slope.
    const double clean_step = 0.5 * 2 * std::numbers::pi * 200 / 48000;
    double max_step = 0;
    for (std::size_t i = 1; i < out.size(); ++i) max_step = std::max(max_step, std::abs(out[i] - out[i - 1]));
    CHECK(max_step <= clean_step * 1.05);
    // Ends at -12 dB.
    double peak = 0;
    for (std::size_t i = out.size() - 480; i < out.size(); ++i) peak = std::max(peak, std::abs(out[i]));
    CHECK(peak == doctest::Approx(0.5 * db_to_linear(-12.0)).epsilon(0.01));
}

TEST_CASE("A full EQ -> limiter chain reports its latency") {
    const StreamSpec spec{48000, 2, 512};
    Graph g;
    g.add(std::make_unique<ParametricEq>());
    g.add(std::make_unique<TruePeakLimiter>());
    REQUIRE(g.prepare(spec));
    CHECK(g.latency_frames() == 72 + TruePeakLimiter::kDetectDelay); // 1.5 ms at 48 kHz + detector delay
}
