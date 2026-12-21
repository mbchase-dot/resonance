// DSP-4 / FIX-FX: graph host (swap, warm-up, parameter queue, guards, denormals).
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <thread>
#include <vector>

#include "res/dsp/denormals.hpp"
#include "res/dsp/gain.hpp"
#include "res/dsp/graph.hpp"
#include "res/dsp/graphic_eq.hpp"
#include "res/dsp/limiter.hpp"
#include "res/dsp/parametric_eq.hpp"
#include "res/fx/rack.hpp"
#include "test_effects.hpp"

using namespace res::dsp;
using namespace res::test;
using res::fx::Rack;
using res::fx::SlotState;

namespace {
constexpr double kPi = std::numbers::pi;

double to_db(double x) { return 20 * std::log10(std::max(x, 1e-20)); }

std::unique_ptr<Graph> gain_graph(const StreamSpec& spec, double db) {
    auto g = std::make_unique<Graph>();
    auto gain = std::make_unique<GainEffect>();
    gain->set_param(GainEffect::kGainDb, db);
    g->add(std::move(gain));
    REQUIRE(g->prepare(spec, 4096));
    return g;
}

// A graph of one Probe (ramp-free gain) with a chosen warm-up; `probe` keeps pointing at it.
std::unique_ptr<Graph> probe_graph(const StreamSpec& spec, double gain, std::uint32_t warmup, Probe** probe = nullptr) {
    auto g = std::make_unique<Graph>();
    auto p = std::make_unique<Probe>(gain);
    if (probe) *probe = p.get();
    g->add(std::move(p));
    REQUIRE(g->prepare(spec, 4096));
    g->set_warmup_frames(warmup);
    return g;
}

std::unique_ptr<ParametricEq> bass_eq() {
    using P = ParametricEq;
    auto eq = std::make_unique<P>();
    const double f[] = {30, 80, 400, 3000, 9000}, g[] = {9, -6, 4, -5, 6}, q[] = {4, 2, 1, 3, 0.7};
    for (int b = 0; b < 5; ++b) {
        eq->set_param(P::param(b, P::kFreq), f[b]);
        eq->set_param(P::param(b, P::kGain), g[b]);
        eq->set_param(P::param(b, P::kQ), q[b]);
        eq->set_param(P::param(b, P::kEnabled), 1);
    }
    return eq;
}

std::unique_ptr<Rack> echo_rack() {
    auto rack = std::make_unique<Rack>();
    SlotState on;
    on.bypassed = false;
    REQUIRE(rack->add(std::make_unique<Echo>(4800, 0.5), on)); // 100 ms, 6 dB per repeat
    REQUIRE(rack->add(std::make_unique<TruePeakLimiter>(), on, true));
    return rack;
}

using MakeGraph = std::function<std::unique_ptr<Graph>(const StreamSpec&)>;

template <typename... Fx>
std::unique_ptr<Graph> chain(const StreamSpec& spec, Fx... fx) {
    auto g = std::make_unique<Graph>();
    (g->add(std::move(fx)), ...);
    REQUIRE(g->prepare(spec, 1 << 22));
    return g;
}

// Plays in(t) through a host: left as is, right different from left so that mid and side both
// carry signal. Collects both outputs.
struct Player {
    explicit Player(GraphHost& h) : host(h) {}
    template <typename In>
    void play(std::uint32_t frames, std::uint32_t block, In in) {
        std::vector<double> l(block), r(block);
        for (std::uint32_t done = 0; done < frames;) {
            const std::uint32_t n = std::min(block, frames - done);
            for (std::uint32_t i = 0; i < n; ++i, ++t) {
                l[i] = in(t);
                r[i] = -0.6 * in(t + 11);
            }
            std::array<double*, 2> p{l.data(), r.data()};
            Block b(p.data(), 2, n);
            host.process(b);
            out[0].insert(out[0].end(), l.begin(), l.begin() + n);
            out[1].insert(out[1].end(), r.begin(), r.begin() + n);
            done += n;
        }
    }
    GraphHost& host;
    std::uint64_t t = 0;
    std::array<std::vector<double>, 2> out;
};

double peak_difference(const Player& a, const Player& b, std::size_t from = 0) {
    REQUIRE(a.out[0].size() == b.out[0].size());
    double worst = 0;
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t i = from; i < a.out[c].size(); ++i) worst = std::max(worst, std::abs(a.out[c][i] - b.out[c][i]));
    return worst;
}

auto tone(double f, double amp, double fs = 48000) {
    return [=](std::uint64_t t) { return amp * std::sin(2 * kPi * std::fmod(f * static_cast<double>(t) / fs, 1.0)); };
}

constexpr std::uint32_t kSwapAt = 2 * 48000;

// Peak difference in dBFS between a host that swaps to an identical graph at kSwapAt and one that
// never swaps.
template <typename In>
double swap_residual_db(const MakeGraph& make, In in, std::uint32_t block = 480, bool skip_warmup = false) {
    const StreamSpec spec{48000, 2, block};
    GraphHost swapped(spec), steady(spec);
    auto g = make(spec);
    REQUIRE(swapped.submit(g));
    g = make(spec);
    REQUIRE(steady.submit(g));
    Player a(swapped), b(steady);
    a.play(kSwapAt, block, in);
    b.play(kSwapAt, block, in);
    g = make(spec);
    if (skip_warmup) g->set_warmup_frames(0);
    REQUIRE(swapped.submit(g));
    a.play(3 * 48000, block, in);
    b.play(3 * 48000, block, in);
    CHECK_FALSE(swapped.crossfading()); // the swap has happened ...
    CHECK(swapped.collect() == 1);      // ... and the old graph is back
    return to_db(peak_difference(a, b));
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

// ---- D4: swapping stateful graphs ----

TEST_CASE("Swapping between identical stateful graphs under a full-level tone is inaudible (D4)") {
    const MakeGraph eq = [](const StreamSpec& s) { return chain(s, bass_eq()); };
    const MakeGraph geq = [](const StreamSpec& s) {
        auto g = std::make_unique<GraphicEq>(GraphicEq::Layout::ThirtyOneBand);
        for (ParamId b = 0; b < 31; ++b) g->set_param(b, b % 2 ? -6.0 : 6.0);
        return chain(s, std::move(g));
    };
    const MakeGraph limiter = [](const StreamSpec& s) {
        auto l = std::make_unique<TruePeakLimiter>();
        l->set_param(TruePeakLimiter::kCeilingDb, -6);
        return chain(s, std::move(l));
    };
    const MakeGraph rack = [](const StreamSpec& s) { return chain(s, echo_rack()); };
    const MakeGraph all = [](const StreamSpec& s) { return chain(s, bass_eq(), echo_rack()); };
    for (double f : {60.0, 997.0}) {
        CAPTURE(f);
        CHECK(swap_residual_db(eq, tone(f, 0.999)) < -80);
        CHECK(swap_residual_db(geq, tone(f, 0.999)) < -80);
        CHECK(swap_residual_db(limiter, tone(f, 0.999)) < -80);
        CHECK(swap_residual_db(rack, tone(f, 0.999)) < -80);
        CHECK(swap_residual_db(all, tone(f, 0.999)) < -80);
    }
    // Without the warm-up the same measurement shows the start-up transient.
    CHECK(swap_residual_db(eq, tone(60, 0.999), 480, true) > -40);
    CHECK(swap_residual_db(rack, tone(997, 0.999), 480, true) > -40);
}

TEST_CASE("Swapping while a limiter still recovers from a loud passage is inaudible") {
    const MakeGraph limiter = [](const StreamSpec& s) { return chain(s, std::make_unique<TruePeakLimiter>()); };
    // 12 dB over full scale until the swap, then quiet: only the old limiter remembers.
    auto in = [](std::uint64_t t) { return (t < kSwapAt ? 4.0 : 0.5) * std::sin(2 * kPi * 440.0 * static_cast<double>(t) / 48000.0); };
    CHECK(swap_residual_db(limiter, in) < -80);
}

TEST_CASE("Warm-up length follows from what the graph remembers") {
    const StreamSpec spec{48000, 2, 480};
    constexpr std::uint32_t kCap = 480000;
    auto warmup = [&](std::unique_ptr<Graph> g) {
        g->measure_warmup(kCap);
        return static_cast<double>(g->warmup_frames());
    };
    // Frames per dB of decay in closed form; the measured length must be the time for a decay of
    // 80 dB (the acceptance limit) to 140 dB.
    auto check = [](double frames, double db_per_frame) {
        CAPTURE(frames);
        CAPTURE(db_per_frame);
        CHECK(frames * db_per_frame > 80);
        CHECK(frames * db_per_frame < 140);
    };
    CHECK(warmup(gain_graph(spec, -6)) == 0);

    // One peak band: the RBJ cookbook poles have radius^2 = (1 - a/A) / (1 + a/A).
    using P = ParametricEq;
    for (double q : {1.0, 5.0}) {
        auto eq = std::make_unique<P>();
        eq->set_param(P::param(0, P::kFreq), 40);
        eq->set_param(P::param(0, P::kGain), 6);
        eq->set_param(P::param(0, P::kQ), q);
        eq->set_param(P::param(0, P::kEnabled), 1);
        const double a_over_A = std::sin(2 * kPi * 40 / 48000) / (2 * q) / std::pow(10.0, 6.0 / 40);
        check(warmup(chain(spec, std::move(eq))), -10 * std::log10((1 - a_over_A) / (1 + a_over_A)));
    }
    check(warmup(chain(spec, std::make_unique<Echo>(4800, 0.5))), 6.0206 / 4800);
    check(warmup(chain(spec, std::make_unique<Echo>(9600, 0.25))), 12.0412 / 9600);
    // Limiter: exponential release, 100 ms by default, 8.686 dB per time constant.
    check(warmup(chain(spec, std::make_unique<TruePeakLimiter>())), 8.686 / 4800);

    // Longer than the cap: the cap. 0.97 per 100 ms has only lost 26 dB after 10 s.
    CHECK(warmup(chain(spec, std::make_unique<Echo>(4800, 0.97))) == kCap);
    // Never forgets (LFO phase, endless feedback): waiting is pointless, so 1 s or the tail.
    CHECK(warmup(chain(spec, std::make_unique<Tremolo>())) == 48000);
    CHECK(warmup(chain(spec, std::make_unique<Echo>(2400, 1.0))) == 2400 * 40);
}

TEST_CASE("The warm-up cap bounds how long any swap takes") {
    const StreamSpec spec{48000, 2, 480};
    GraphHost host(spec, 20.0, 200.0); // at most 200 ms
    auto g = chain(spec, std::make_unique<Echo>(4800, 0.99));
    REQUIRE(host.submit(g));
    Player p(host);
    p.play(4800, 480, tone(300, 0.1));
    g = chain(spec, std::make_unique<Echo>(4800, 0.99));
    REQUIRE(host.submit(g));
    p.play(9600, 480, tone(300, 0.1));
    CHECK(host.crossfading());
    p.play(960, 480, tone(300, 0.1));
    CHECK_FALSE(host.crossfading());
}

TEST_CASE("A swap to a different graph is a clean crossfade between the two steady outputs") {
    const StreamSpec spec{48000, 2, 480};
    const MakeGraph before = [](const StreamSpec& s) { return chain(s, bass_eq(), std::make_unique<Drive>()); };
    const MakeGraph after = [](const StreamSpec& s) { return chain(s, std::make_unique<Drive>(), bass_eq(), echo_rack()); };
    GraphHost host(spec), only_a(spec), only_b(spec);
    auto g = before(spec);
    REQUIRE(host.submit(g));
    g = before(spec);
    REQUIRE(only_a.submit(g));
    g = after(spec);
    REQUIRE(only_b.submit(g));
    Player y(host), a(only_a), b(only_b);
    const auto in = tone(110, 0.7);
    y.play(48000, 480, in);
    g = after(spec);
    REQUIRE(host.submit(g));
    y.play(5 * 48000, 480, in);
    a.play(6 * 48000, 480, in);
    b.play(6 * 48000, 480, in);
    CHECK_FALSE(host.crossfading());

    // Bit-identical to the old graph until the crossfade starts, at a block boundary.
    std::size_t start = 0;
    while (start < y.out[0].size() && y.out[0][start] == a.out[0][start]) ++start;
    REQUIRE(start < y.out[0].size());
    start = start / 480 * 480;
    CHECK(start >= 48000 + 9 * 4800); // the echo in the new graph was given time to fill
    double worst = 0;
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t i = start; i < y.out[c].size(); ++i) {
            const double t = std::min(1.0, static_cast<double>(i - start) / 960.0); // 20 ms, linear
            const double ideal = (1 - t) * a.out[c][i] + t * b.out[c][i];
            worst = std::max(worst, std::abs(y.out[c][i] - ideal));
        }
    CHECK(to_db(worst) < -80);
}

TEST_CASE("A swap between graphs of different latency stays continuous") {
    const StreamSpec spec{48000, 2, 480};
    for (const bool longer : {true, false}) {
        CAPTURE(longer);
        const std::uint32_t from = longer ? 10 : 300, to = longer ? 300 : 10;
        GraphHost host(spec);
        auto g = chain(spec, std::make_unique<LatencyEffect>(from));
        REQUIRE(host.submit(g));
        Player p(host);
        const auto in = tone(200, 0.5);
        p.play(4800, 480, in);
        g = chain(spec, std::make_unique<LatencyEffect>(to));
        REQUIRE(host.submit(g));
        p.play(9600, 480, in);
        CHECK_FALSE(host.crossfading());
        // Largest step of the tone itself, plus the crossfade moving 1/960 of at most full swing.
        const double limit = 0.5 * 2 * kPi * 200 / 48000 + 1.0 / 960;
        double step = 0;
        for (std::size_t i = 400; i < p.out[0].size(); ++i) step = std::max(step, std::abs(p.out[0][i] - p.out[0][i - 1]));
        CHECK(step <= limit);
        for (std::size_t i = 9600; i < p.out[0].size(); ++i) REQUIRE(p.out[0][i] == in(i - to));
    }
}

TEST_CASE("The first graph starts at once before audio, and fades in once audio plays") {
    const StreamSpec spec{48000, 2, 480};
    GraphHost early(spec), late(spec);
    auto g = probe_graph(spec, 0.5, 4800);
    REQUIRE(early.submit(g));
    Player a(early), b(late);
    a.play(480, 480, tone(100, 1.0));
    for (std::size_t i = 0; i < 480; ++i) REQUIRE(a.out[0][i] == 0.5 * tone(100, 1.0)(i));

    auto dc = [](std::uint64_t) { return 1.0; };
    b.play(480, 480, dc); // no graph yet: a wire
    CHECK(b.out[0] == std::vector<double>(480, 1.0));
    g = probe_graph(spec, 0.5, 0);
    REQUIRE(late.submit(g));
    b.play(1920, 480, dc);
    double step = 0;
    for (std::size_t i = 1; i < b.out[0].size(); ++i) step = std::max(step, std::abs(b.out[0][i] - b.out[0][i - 1]));
    CHECK(step <= 0.5 / 960 + 1e-12);
    CHECK(b.out[0].back() == 0.5);
    CHECK(late.collect() == 0); // there was no old graph
}

TEST_CASE("A further swap during the warm-up replaces the graph nobody has heard") {
    const StreamSpec spec{48000, 2, 480};
    GraphHost host(spec);
    auto dc = [](std::uint64_t) { return 1.0; };
    auto g = probe_graph(spec, 1.0, 0);
    REQUIRE(host.submit(g));
    Player p(host);
    p.play(480, 480, dc);
    g = probe_graph(spec, 0.5, 4800);
    REQUIRE(host.submit(g));
    p.play(2400, 480, dc);
    CHECK(host.warming_up());
    g = probe_graph(spec, 3.0, 4800);
    REQUIRE(host.submit(g));
    p.play(4800, 480, dc);
    CHECK(host.warming_up()); // a full warm-up of its own
    p.play(1440, 480, dc);
    CHECK_FALSE(host.crossfading());
    CHECK(host.collect() == 2);
    const auto& y = p.out[0];
    CHECK(y.back() == 3.0);
    for (std::size_t i = 1; i < y.size(); ++i) REQUIRE(y[i] >= y[i - 1]); // straight from 1 to 3, never towards 0.5
}

TEST_CASE("A further swap during the crossfade waits for its end") {
    const StreamSpec spec{48000, 2, 480};
    GraphHost host(spec);
    auto dc = [](std::uint64_t) { return 1.0; };
    auto g = probe_graph(spec, 1.0, 0);
    REQUIRE(host.submit(g));
    Player p(host);
    p.play(480, 480, dc);
    g = probe_graph(spec, 0.5, 0);
    REQUIRE(host.submit(g));
    p.play(480, 480, dc);
    CHECK(host.crossfading());
    CHECK_FALSE(host.warming_up());
    g = probe_graph(spec, 7.0, 480); // two more arrive: only the newest is played
    REQUIRE(host.submit(g));
    p.play(240, 480, dc);
    g = probe_graph(spec, 0.25, 480);
    REQUIRE(host.submit(g));
    p.play(4800, 480, dc);
    CHECK_FALSE(host.crossfading());
    CHECK(host.collect() == 3);
    const auto& y = p.out[0];
    CHECK(y.back() == 0.25);
    CHECK(std::count(y.begin(), y.end(), 0.5) >= 480); // the second graph finished its fade first
    double step = 0;
    for (std::size_t i = 1; i < y.size(); ++i) {
        REQUIRE(y[i] <= y[i - 1]);
        step = std::max(step, y[i - 1] - y[i]);
    }
    CHECK(step <= 0.5 / 960 + 1e-12);
}

TEST_CASE("A stream of swaps can't keep the first change from being heard") {
    const StreamSpec spec{48000, 2, 480};
    GraphHost host(spec, 20.0, 100.0); // cap: 4800 frames
    auto dc = [](std::uint64_t) { return 1.0; };
    auto g = probe_graph(spec, 1.0, 0);
    REQUIRE(host.submit(g));
    Player p(host);
    p.play(480, 480, dc);
    std::uint32_t heard_after = 0;
    for (std::uint32_t t = 0; t < 48000 && heard_after == 0; t += 480) {
        g = probe_graph(spec, 0.5, 4800);
        host.submit(g);
        p.play(480, 480, dc);
        host.collect();
        if (p.out[0].back() != 1.0) heard_after = t + 480;
    }
    CHECK(heard_after > 4800);
    CHECK(heard_after <= 2 * 4800 + 960);
}

TEST_CASE("Uncollected graphs hold submit() back instead of filling the return queue") {
    const StreamSpec spec{48000, 2, 480};
    GraphHost host(spec, 1.0);
    Player p(host);
    auto dc = [](std::uint64_t) { return 1.0; };
    std::size_t accepted = 0;
    for (int k = 0; k < 40; ++k) {
        auto g = probe_graph(spec, 1.0, 0);
        if (host.submit(g)) ++accepted;
        p.play(960, 480, dc);
    }
    CHECK(accepted == GraphHost::kMaxGraphs);
    CHECK(host.collect() == static_cast<int>(GraphHost::kMaxGraphs) - 1);
    auto g = probe_graph(spec, 0.5, 0);
    CHECK(host.submit(g));
    p.play(960, 480, dc);
    CHECK(p.out[0].back() == 0.5);
}

// ---- Parameter queue ----

TEST_CASE("GraphHost drains the parameter queue in order, a bounded number per block") {
    const StreamSpec spec{48000, 2, 480};
    GraphHost host(spec);
    Probe* probe = nullptr;
    auto g = probe_graph(spec, 1.0, 0, &probe);
    REQUIRE(host.submit(g));
    Player p(host);
    auto dc = [](std::uint64_t) { return 1.0; };
    for (int k = 1; k <= 200; ++k) REQUIRE(host.send_param({0, 0, static_cast<double>(k)}));
    const int bound = static_cast<int>(GraphHost::kMaxParamsPerBlock);
    for (int block = 1; block <= 5; ++block) {
        p.play(480, 480, dc);
        CHECK(probe->params_ == std::min(200, block * bound));
        CHECK(probe->gain_ == std::min(200, block * bound));
    }
    CHECK(p.out[0].front() == bound); // applied at block start, not a block later

    std::size_t sent = 0;
    while (host.send_param({0, 0, 2.0})) ++sent;
    CHECK(sent == GraphHost::kParamQueue); // full: refused, not blocked
    p.play(480, 480, dc);
    CHECK(host.send_param({0, 0, 2.0}));
}

TEST_CASE("Parameters reach the right effect in every graph of a swap, also when it reorders") {
    const StreamSpec spec{48000, 2, 480};
    GraphHost host(spec);
    constexpr std::uint32_t kA = 7, kB = 9;
    struct Pair {
        Probe *a, *b;
    };
    auto build = [&](bool reversed, std::uint32_t warmup, Pair& out) {
        auto a = std::make_unique<Probe>(), b = std::make_unique<Probe>();
        out = {a.get(), b.get()};
        auto g = std::make_unique<Graph>();
        if (reversed) {
            g->add(std::move(b), kB);
            g->add(std::move(a), kA);
        } else {
            g->add(std::move(a), kA);
            g->add(std::move(b), kB);
        }
        REQUIRE(g->prepare(spec));
        g->set_warmup_frames(warmup);
        return g;
    };
    auto has = [](const Pair& p, double a, double b) { return p.a->gain_ == a && p.b->gain_ == b; };
    Pair g1{}, g2{}, g3{};
    Player p(host);
    auto dc = [](std::uint64_t) { return 1.0; };
    auto g = build(false, 0, g1);
    REQUIRE(host.submit(g));
    p.play(480, 480, dc);

    // Sent right after submit(), before the real-time thread has seen the new graph.
    g = build(true, 960, g2);
    REQUIRE(host.submit(g));
    REQUIRE(host.send_param({kA, 0, 2.0}));
    p.play(480, 480, dc);
    CHECK(has(g1, 2, 1));
    CHECK(has(g2, 2, 1));

    // During the warm-up.
    REQUIRE(host.warming_up());
    REQUIRE(host.send_param({kB, 0, 3.0}));
    p.play(480, 480, dc);
    CHECK(has(g1, 2, 3));
    CHECK(has(g2, 2, 3));

    // During the crossfade, with a third graph waiting for it to end.
    p.play(480, 480, dc);
    REQUIRE(host.crossfading());
    REQUIRE_FALSE(host.warming_up());
    g = build(false, 0, g3);
    REQUIRE(host.submit(g));
    REQUIRE(host.send_param({kA, 0, 5.0}));
    REQUIRE(host.send_param({kB, 0, 0.5}));
    REQUIRE(host.send_param({1234, 0, 99.0})); // no such effect: ignored
    p.play(480, 480, dc);
    CHECK(has(g1, 5, 0.5));
    CHECK(has(g2, 5, 0.5));
    CHECK(has(g3, 5, 0.5));
    p.play(4800, 480, dc);
    CHECK(p.out[0].back() == 2.5);
}

TEST_CASE("A parameter changed during the warm-up leaves no trace of the swap") {
    using P = ParametricEq;
    const StreamSpec spec{48000, 2, 480};
    GraphHost swapped(spec), steady(spec);
    Player a(swapped), b(steady);
    for (GraphHost* h : {&swapped, &steady}) {
        auto g = chain(spec, bass_eq());
        REQUIRE(h->submit(g));
    }
    const auto in = tone(75, 0.9);
    a.play(48000, 480, in);
    b.play(48000, 480, in);
    auto g = chain(spec, bass_eq());
    REQUIRE(swapped.submit(g));
    a.play(4800, 480, in);
    b.play(4800, 480, in);
    REQUIRE(swapped.warming_up());
    for (GraphHost* h : {&swapped, &steady}) REQUIRE(h->send_param({0, P::param(1, P::kGain), 5.0}));
    a.play(3 * 48000, 480, in);
    b.play(3 * 48000, 480, in);
    CHECK_FALSE(swapped.crossfading());
    CHECK(to_db(peak_difference(a, b)) < -80);
}

TEST_CASE("Graph refuses two effects with the same target key") {
    const StreamSpec spec{48000, 2, 480};
    Graph g;
    g.add(std::make_unique<Probe>(), 1);
    g.add(std::make_unique<Probe>()); // takes its position, 1
    CHECK_FALSE(g.prepare(spec));
    CHECK_FALSE(g.prepared());
}

// ---- Guards ----

TEST_CASE("Unsupported streams are refused and pass through untouched") {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const StreamSpec& bad : {StreamSpec{48000, 17, 256}, StreamSpec{48000, 0, 256}, StreamSpec{48000, 2, 0},
                                  StreamSpec{0, 2, 256}, StreamSpec{-48000, 2, 256}, StreamSpec{nan, 2, 256}}) {
        CAPTURE(bad.channels);
        Graph g;
        g.add(std::make_unique<Probe>(0.5));
        CHECK_FALSE(g.prepare(bad));
        GraphHost host(bad);
        CHECK_FALSE(host.valid());
        auto fine = probe_graph({48000, 2, 256}, 0.5, 0);
        CHECK_FALSE(host.submit(fine));
        CHECK(fine != nullptr);

        std::vector<std::vector<double>> x(17, std::vector<double>(1000, 0.25));
        std::vector<double*> p;
        for (auto& ch : x) p.push_back(ch.data());
        Block b(p.data(), 17, 1000);
        host.process(b);
        g.process(b);
        for (const auto& ch : x) REQUIRE(ch == std::vector<double>(1000, 0.25));
    }
}

TEST_CASE("GraphHost refuses graphs that were not prepared for its stream") {
    const StreamSpec spec{48000, 2, 256};
    GraphHost host(spec);
    std::unique_ptr<Graph> none;
    CHECK_FALSE(host.submit(none));
    auto raw = std::make_unique<Graph>();
    CHECK_FALSE(host.submit(raw)); // never prepared
    for (const StreamSpec& other : {StreamSpec{44100, 2, 256}, StreamSpec{48000, 1, 256}, StreamSpec{48000, 2, 128}}) {
        auto g = probe_graph(other, 0.5, 0);
        CHECK_FALSE(host.accepts(*g));
        CHECK_FALSE(host.submit(g));
    }
    auto larger = probe_graph({48000, 2, 512}, 0.5, 0);
    CHECK(host.submit(larger));
}

TEST_CASE("A block with more channels than prepared passes through untouched, fewer are processed") {
    const StreamSpec spec{48000, 2, 64};
    GraphHost host(spec);
    auto g = probe_graph(spec, 0.5, 0);
    REQUIRE(host.submit(g));
    for (std::uint32_t channels : {1u, 2u, 3u, 20u}) {
        std::vector<std::vector<double>> x(channels, std::vector<double>(200, 1.0));
        std::vector<double*> p;
        for (auto& ch : x) p.push_back(ch.data());
        Block b(p.data(), channels, 200);
        host.process(b);
        for (const auto& ch : x) REQUIRE(ch == std::vector<double>(200, channels <= 2 ? 0.5 : 1.0));
    }
}

TEST_CASE("Blocks longer than max_block_frames give the same audio as short ones, also in a swap") {
    const StreamSpec spec{48000, 2, 64};
    const auto in = tone(311, 0.9);
    auto render = [&](std::uint32_t block, Probe** probe) {
        GraphHost host(spec);
        auto build = [&](double gain) {
            auto g = std::make_unique<Graph>();
            g->add(bass_eq());
            g->add(echo_rack());
            auto pr = std::make_unique<Probe>(gain);
            *probe = pr.get();
            g->add(std::move(pr));
            REQUIRE(g->prepare(spec, 1 << 22));
            g->set_warmup_frames(1280);
            return g;
        };
        auto g = build(1.0);
        REQUIRE(host.submit(g));
        Player p(host);
        p.play(6400, block, in);
        g = build(0.5);
        REQUIRE(host.submit(g));
        p.play(12800, block, in);
        CHECK_FALSE(host.crossfading());
        CHECK((*probe)->within_spec_);
        CHECK((*probe)->largest_ <= 64);
        return p.out;
    };
    Probe* probe = nullptr;
    const auto small = render(64, &probe);
    CHECK(render(6400, &probe) == small);
    CHECK(render(1600, &probe) == small);
}

TEST_CASE("Block size 1 gives the same audio as 480") {
    const auto in = tone(311, 0.99);
    std::array<std::array<std::vector<double>, 2>, 2> out;
    for (std::size_t k = 0; k < 2; ++k) {
        const std::uint32_t block = k == 0 ? 1 : 480;
        const StreamSpec spec{48000, 2, block};
        GraphHost host(spec);
        auto g = chain(spec, bass_eq(), echo_rack());
        REQUIRE(host.submit(g));
        Player p(host);
        p.play(48000, block, in);
        out[k] = p.out;
    }
    CHECK(out[0] == out[1]);
    // And a swap is as clean as with normal blocks.
    CHECK(swap_residual_db([](const StreamSpec& s) { return chain(s, echo_rack()); }, in, 1) < -80);
}

// ---- D3: denormals ----

namespace {
// Records whether denormals are flushed inside process().
class DenormalProbe final : public Effect {
public:
    explicit DenormalProbe(bool& flushed) : flushed_(flushed) {}
    bool prepare(const StreamSpec&, Arena&) override { return true; }
    void process(Block&) noexcept override {
        volatile double tiny = 1e-300, factor = 1e-10, one = 1.0, denormal = std::numeric_limits<double>::denorm_min();
        volatile double result = tiny * factor;  // 1e-310: a denormal result
        volatile double input = denormal * one;  // a denormal input
        flushed_ = result == 0.0 && input == 0.0;
    }
    void set_param(ParamId, double) noexcept override {}
    void reset() noexcept override {}
    std::uint32_t tail_samples() const override { return 0; }
    EffectInfo info() const override { return {"test.denormal", "Denormal", {}, {}, 0, 0}; }

private:
    bool& flushed_;
};
} // namespace

TEST_CASE("process() flushes denormals and restores the caller's floating-point state (D3)") {
    using Fp = ScopedFlushDenormals;
    const StreamSpec spec{48000, 2, 64};
    GraphHost host(spec);
    bool flushed = false;
    auto g = std::make_unique<Graph>();
    g->add(std::make_unique<DenormalProbe>(flushed));
    REQUIRE(g->prepare(spec));
    REQUIRE(host.submit(g));
    std::vector<double> l(64, 0.1), r(64, 0.1);
    std::array<double*, 2> p{l.data(), r.data()};
    Block b(p.data(), 2, 64);

    // An unusual host state: rounding towards zero and, on x86, a sticky "underflow" flag.
    const auto original = Fp::read();
#if defined(RES_DENORMALS_SSE)
    const Fp::Register odd = original | 0x6000u | 0x0010u;
#elif defined(RES_DENORMALS_ARM64_MSVC) || defined(RES_DENORMALS_ARM64_GNU)
    const Fp::Register odd = original | (Fp::Register{3} << 22);
#else
    const Fp::Register odd = original;
#endif
    Fp::write(odd);
    host.process(b);
    const auto after = Fp::read();
    Fp::write(original);
    CHECK(after == odd);
    CHECK(flushed == (Fp::kFlushBits != 0));
}

TEST_CASE("A 32-band EQ costs the same after 60 s of silence as at the start (D3)") {
    using P = ParametricEq;
    const StreamSpec spec{48000, 2, 480};
    GraphHost host(spec);
    auto eq = std::make_unique<P>();
    for (int b = 0; b < 32; ++b) {
        eq->set_param(P::param(b, P::kFreq), 30 + b * 20);
        eq->set_param(P::param(b, P::kGain), 6);
        eq->set_param(P::param(b, P::kQ), 4);
        eq->set_param(P::param(b, P::kEnabled), 1);
    }
    auto g = chain(spec, std::move(eq));
    REQUIRE(host.submit(g));
    std::vector<double> l(480), r(480);
    std::array<double*, 2> p{l.data(), r.data()};
    // Fastest of `blocks` blocks, which leaves out interruptions by other processes.
    auto run = [&](int blocks, double first_sample) {
        double best = 1e9;
        for (int k = 0; k < blocks; ++k) {
            std::fill(l.begin(), l.end(), 0.0);
            std::fill(r.begin(), r.end(), 0.0);
            if (k == 0) l[0] = r[0] = first_sample;
            Block b(p.data(), 2, 480);
            const auto t0 = std::chrono::steady_clock::now();
            host.process(b);
            best = std::min(best, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
        }
        return best;
    };
    const double start_us = run(100, 1.0);
    run(5900, 0.0);
    const double end_us = run(100, 0.0);
    CAPTURE(start_us);
    CAPTURE(end_us);
    CHECK(end_us < 1.5 * start_us);
    CHECK(std::all_of(l.begin(), l.end(), [](double x) { return std::fpclassify(x) != FP_SUBNORMAL; }));
}

// ---- Threads (run under ThreadSanitizer) ----

TEST_CASE("Swaps, parameters and collection from a control thread while audio plays") {
    const StreamSpec spec{48000, 2, 64};
    GraphHost host(spec, 1.0, 5.0);
    std::atomic<bool> stop{false};
    std::atomic<double> heard{0.0};
    std::thread rt([&] {
        std::vector<double> l(64), r(64);
        std::array<double*, 2> p{l.data(), r.data()};
        while (!stop.load(std::memory_order_relaxed)) {
            std::fill(l.begin(), l.end(), 1.0);
            std::fill(r.begin(), r.end(), 1.0);
            Block b(p.data(), 2, 64);
            host.process(b);
            heard.store(l[63], std::memory_order_relaxed);
        }
    });
    int submitted = 0, collected = 0, lost = 0;
    double sent = 1;
    auto submit = [&](std::unique_ptr<Graph> g) {
        while (!host.submit(g)) {
            collected += host.collect();
            std::this_thread::yield();
        }
        ++submitted;
    };
    for (int k = 0; k < 3000; ++k) {
        // The graph holds the value of this moment; what is sent after submit() must still reach it.
        // Other records around submit() keep the real-time thread inside its queue loop, where a
        // graph could slip in between.
        for (int n = 0; n < 40; ++n) host.send_param({99, 0, 0.0});
        if (k % 500 == 499) submit(chain(spec, std::make_unique<Probe>(sent), std::make_unique<Echo>(100, 0.0))); // measured
        else submit(probe_graph(spec, sent, static_cast<std::uint32_t>(k % 5) * 100));
        for (int n = 0; n < 3; ++n) {
            sent += 1;
            while (!host.send_param({0, 0, sent})) std::this_thread::yield();
        }
        collected += host.collect();
        if (k % 4 == 3) continue; // let some swaps overlap
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (heard.load(std::memory_order_relaxed) != sent || host.crossfading()) {
            if (std::chrono::steady_clock::now() > deadline) {
                ++lost;
                break;
            }
        }
        if (lost > 3) break;
    }
    stop = true;
    rt.join();
    CHECK(lost == 0);
    Player p(host); // let the last swap finish
    p.play(4800, 64, [](std::uint64_t) { return 1.0; });
    collected += host.collect();
    CHECK_FALSE(host.crossfading());
    CHECK(p.out[0].back() == sent);
    CHECK(collected == submitted - 1);
}
