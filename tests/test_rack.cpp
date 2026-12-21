// FX-1: effects rack (bypass, wet/dry, tails, latency compensation, pinned limiter, rt safety).
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numeric>
#include <thread>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include "res/dsp/gain.hpp"
#include "res/dsp/graph.hpp"
#include "res/dsp/limiter.hpp"
#include "res/dsp/parametric_eq.hpp"
#include "res/fx/rack.hpp"
#include "rt_guard.hpp"
#include "test_effects.hpp"

using namespace res::dsp;
using res::test::Drive;
using res::test::Echo;
using res::test::LatencyEffect;
using res::test::Probe;
using res::fx::Rack;
using res::fx::SlotState;

namespace {

class Tagged final : public Effect { // identifies slot order
public:
    explicit Tagged(int tag) : tag_(tag) {}
    bool prepare(const StreamSpec&, Arena&) override { return true; }
    void process(Block&) noexcept override {}
    void set_param(ParamId, double) noexcept override {}
    void reset() noexcept override {}
    std::uint32_t tail_samples() const override { return 0; }
    EffectInfo info() const override { return {"test.tag", "Tag", {}, {}, 0, 0}; }
    int tag_;
};

struct Rig {
    StreamSpec spec{48000, 2, 256};
    Arena arena{1 << 22};
    Rack rack;
    std::vector<double> l = std::vector<double>(256), r = std::vector<double>(256);
    std::array<double*, 2> p{l.data(), r.data()};

    bool prepare() { rack.set_metering(false); return rack.prepare(spec, arena); }
    // Runs one block of `in(frame)` and appends the left output to `out`.
    template <typename F>
    void run(std::uint32_t frames, F in, std::vector<double>& out, std::uint32_t& t) {
        for (std::uint32_t i = 0; i < frames; ++i) l[i] = r[i] = in(t + i);
        Block b(p.data(), 2, frames);
        rack.process(b);
        out.insert(out.end(), l.begin(), l.begin() + frames);
        t += frames;
    }
};

double sine(std::uint32_t t) { return 0.5 * std::sin(2 * 3.141592653589793 * 440.0 * t / 48000.0); }

} // namespace

TEST_CASE("everything bypassed by default: output is bit-identical to input") {
    Rig g;
    REQUIRE(g.rack.add(std::make_unique<GainEffect>()));
    REQUIRE(g.rack.add(std::make_unique<Echo>(100)));
    REQUIRE(g.prepare());
    std::vector<double> out;
    std::uint32_t t = 0;
    for (int b = 0; b < 20; ++b) g.run(256, sine, out, t);
    for (std::uint32_t i = 0; i < out.size(); ++i) REQUIRE(out[i] == sine(i));
    CHECK_FALSE(g.rack.running(0));
    CHECK_FALSE(g.rack.running(1));
}

TEST_CASE("an active slot at 100% wet equals the effect alone; 50% mixes linearly") {
    Rig g;
    SlotState on;
    on.bypassed = false;
    REQUIRE(g.rack.add(std::make_unique<GainEffect>(), on));
    REQUIRE(g.prepare());
    g.rack.set_param(Rack::param(0, GainEffect::kGainDb), 20 * std::log10(2.0));
    std::vector<double> out;
    std::uint32_t t = 0;
    for (int b = 0; b < 20; ++b) g.run(256, sine, out, t); // let the gain ramp finish
    for (std::uint32_t i = 256 * 10; i < out.size(); ++i) REQUIRE(out[i] == doctest::Approx(2 * sine(i)).epsilon(1e-12));

    g.rack.set_param(Rack::param(0, Rack::kWetDry), 0.5);
    out.clear();
    for (int b = 0; b < 10; ++b) g.run(256, sine, out, t);
    const std::uint32_t start = t - 10 * 256;
    for (std::uint32_t i = 256 * 2; i < out.size(); ++i)
        REQUIRE(out[i] == doctest::Approx(1.5 * sine(start + i)).epsilon(1e-12));
}

TEST_CASE("a bypassed echo finishes its tail, then stops using CPU") {
    Rig g;
    SlotState on;
    on.bypassed = false;
    REQUIRE(g.rack.add(std::make_unique<Echo>(4800, 0.5), on)); // 100 ms echo
    REQUIRE(g.prepare());
    std::vector<double> out;
    std::uint32_t t = 0;
    auto impulse = [](std::uint32_t n) { return n == 0 ? 1.0 : 0.0; };
    g.run(256, impulse, out, t);
    g.rack.set_param(Rack::param(0, Rack::kBypass), 1); // bypass long before the first echo
    while (t < 4800 * 3 + 256) g.run(256, impulse, out, t);
    CHECK(out[4800] == doctest::Approx(0.5));   // echoes continue after bypass
    CHECK(out[9600] == doctest::Approx(0.25));
    CHECK(g.rack.running(0));
    while (t < 4800 * 45) g.run(256, impulse, out, t);
    CHECK_FALSE(g.rack.running(0));             // tail over: effect skipped

    // Switching back on resets the stale state: silence in, silence out.
    g.rack.set_param(Rack::param(0, Rack::kBypass), 0);
    out.clear();
    for (int b = 0; b < 40; ++b) g.run(256, [](std::uint32_t) { return 0.0; }, out, t);
    CHECK(*std::max_element(out.begin(), out.end()) == 0.0);
}

TEST_CASE("toggling bypass on a running effect does not click") {
    Rig g;
    SlotState on;
    on.bypassed = false;
    REQUIRE(g.rack.add(std::make_unique<GainEffect>(), on));
    REQUIRE(g.prepare());
    g.rack.set_param(Rack::param(0, GainEffect::kGainDb), -12);
    std::vector<double> out;
    std::uint32_t t = 0;
    for (int b = 0; b < 200; ++b) {
        if (b % 20 == 10) g.rack.set_param(Rack::param(0, Rack::kBypass), (b / 20) % 2 == 0 ? 1 : 0);
        g.run(256, sine, out, t);
    }
    // Largest step between samples stays within a sine's own largest step (+ ramp slack).
    const double sine_step = 0.5 * 2 * 3.141592653589793 * 440.0 / 48000.0;
    double worst = 0;
    for (std::size_t i = 1; i < out.size(); ++i) worst = std::max(worst, std::abs(out[i] - out[i - 1]));
    CHECK(worst < sine_step * 1.1);
}

TEST_CASE("latency is compensated: constant whether the slot is on, mixed or bypassed") {
    Rig g;
    SlotState on;
    on.bypassed = false;
    on.wet_dry = 0.5;
    REQUIRE(g.rack.add(std::make_unique<LatencyEffect>(100), on));
    REQUIRE(g.prepare());
    CHECK(g.rack.info().latency_frames == 100);
    std::vector<double> out;
    std::uint32_t t = 0;
    for (int b = 0; b < 10; ++b) g.run(256, sine, out, t);
    for (std::uint32_t i = 100; i < out.size(); ++i) REQUIRE(out[i] == doctest::Approx(sine(i - 100)).epsilon(1e-12));
    g.rack.set_param(Rack::param(0, Rack::kBypass), 1);
    for (int b = 0; b < 10; ++b) g.run(256, sine, out, t);
    for (std::uint32_t i = 100; i < out.size(); ++i) REQUIRE(out[i] == doctest::Approx(sine(i - 100)).epsilon(1e-9));
}

TEST_CASE("a pinned limiter always runs last") {
    Rig g;
    REQUIRE(g.rack.add(std::make_unique<Tagged>(1)));
    REQUIRE(g.rack.add(std::make_unique<TruePeakLimiter>(), {}, /*pinned_last=*/true));
    REQUIRE(g.rack.add(std::make_unique<Tagged>(2)));
    REQUIRE(g.prepare());
    REQUIRE(g.rack.size() == 3);
    CHECK(static_cast<Tagged&>(g.rack.effect(0)).tag_ == 1);
    CHECK(static_cast<Tagged&>(g.rack.effect(1)).tag_ == 2);
    CHECK(dynamic_cast<TruePeakLimiter*>(&g.rack.effect(2)) != nullptr);
}

TEST_CASE("rack process and set_param neither allocate nor wait; CPU meter reports") {
    Rig g;
    SlotState on;
    on.bypassed = false;
    REQUIRE(g.rack.add(std::make_unique<Echo>(1000), on));
    REQUIRE(g.rack.add(std::make_unique<GainEffect>(), on));
    REQUIRE(g.rack.add(std::make_unique<TruePeakLimiter>(), on, true));
    REQUIRE(g.rack.prepare(g.spec, g.arena)); // metering on
    std::vector<double> out;
    std::uint32_t t = 0;
    res::test::reset_rt_allocations();
    res::test::reset_rt_waits();
    for (int b = 0; b < 100; ++b) {
        res::test::RtScope rt;
        if (b == 10) g.rack.set_param(Rack::param(0, Rack::kBypass), 1);
        if (b == 20) g.rack.set_param(Rack::param(1, Rack::kWetDry), 0.3);
        if (b == 30) g.rack.set_param(Rack::param(1, GainEffect::kGainDb), -6);
        if (b == 40) g.rack.set_param(Rack::param(0, Rack::kBypass), 0);
        for (std::uint32_t i = 0; i < 256; ++i) g.l[i] = g.r[i] = sine(t + i);
        Block blk(g.p.data(), 2, 256);
        g.rack.process(blk);
        t += 256;
    }
    CHECK(res::test::rt_allocations() == 0);
    CHECK(res::test::rt_frees() == 0);
    CHECK(res::test::rt_waits() == 0);
    CHECK(g.rack.cost(2).avg_us_per_block > 0.0);
    CHECK(g.rack.cost(2).peak_us_per_block >= g.rack.cost(2).avg_us_per_block);
}

// ---- Guards ----

namespace {
SlotState slot_on(double wet = 1.0) {
    SlotState s;
    s.bypassed = false;
    s.wet_dry = wet;
    return s;
}

// Renders `frames` of a sine through a rack that uses every path (mix, latency, tail), in blocks
// of `block`, with bypass and wet/dry changes at fixed times.
std::array<std::vector<double>, 2> render(std::uint32_t max_block, std::uint32_t block) {
    const StreamSpec spec{48000, 2, max_block};
    Arena arena(1 << 22);
    Rack rack;
    auto probe = std::make_unique<Probe>(0.8);
    Probe* seen = probe.get();
    REQUIRE(rack.add(std::make_unique<Echo>(700, 0.5), slot_on(0.6)));
    REQUIRE(rack.add(std::make_unique<LatencyEffect>(100), slot_on(0.5)));
    REQUIRE(rack.add(std::move(probe), slot_on()));
    REQUIRE(rack.add(std::make_unique<TruePeakLimiter>(), slot_on(), true));
    REQUIRE(rack.prepare(spec, arena));
    std::array<std::vector<double>, 2> out;
    std::vector<double> l(block), r(block);
    for (std::uint32_t t = 0; t < 32000; t += block) {
        if (t == 3200) rack.set_param(Rack::param(0, Rack::kBypass), 1);
        if (t == 6400) rack.set_param(Rack::param(1, Rack::kWetDry), 1.0);
        if (t == 9600) rack.set_param(Rack::param(1, Rack::kBypass), 1);
        if (t == 12800) rack.set_param(Rack::param(0, Rack::kBypass), 0);
        for (std::uint32_t i = 0; i < block; ++i) {
            l[i] = 1.9 * sine(t + i);
            r[i] = -0.7 * sine(t + i + 5);
        }
        std::array<double*, 2> p{l.data(), r.data()};
        Block b(p.data(), 2, block);
        rack.process(b);
        out[0].insert(out[0].end(), l.begin(), l.end());
        out[1].insert(out[1].end(), r.begin(), r.end());
    }
    CHECK(seen->within_spec_);
    return out;
}
} // namespace

TEST_CASE("rack: blocks longer than max_block_frames are split; block size 1 works") {
    const auto normal = render(64, 64);
    CHECK(render(64, 3200) == normal);  // 50 times the announced maximum
    CHECK(render(3200, 3200) == normal);
    CHECK(render(1, 1) == normal);
    CHECK(render(64, 1) == normal);
}

TEST_CASE("rack: unsupported streams are refused and pass through untouched") {
    for (std::uint32_t channels : {0u, 17u, 64u}) {
        Rack rack;
        Arena arena(1 << 22);
        REQUIRE(rack.add(std::make_unique<GainEffect>(), slot_on(0.5)));
        CHECK_FALSE(rack.prepare({48000, channels, 256}, arena));
        std::vector<std::vector<double>> x(64, std::vector<double>(300, 0.5));
        std::vector<double*> p;
        for (auto& ch : x) p.push_back(ch.data());
        Block b(p.data(), 64, 300);
        rack.set_param(Rack::param(0, GainEffect::kGainDb), -20);
        rack.process(b);
        rack.reset();
        rack.process(b);
        for (const auto& ch : x) REQUIRE(ch == std::vector<double>(300, 0.5));
    }
}

TEST_CASE("rack: a block with more channels than prepared passes through untouched") {
    Rig g;
    REQUIRE(g.rack.add(std::make_unique<Echo>(10), slot_on(0.5)));
    REQUIRE(g.rack.add(std::make_unique<Echo>(10), slot_on()));
    REQUIRE(g.prepare());
    for (std::uint32_t channels : {3u, 16u, 17u}) {
        std::vector<std::vector<double>> x(channels, std::vector<double>(256, 0.5));
        std::vector<double*> p;
        for (auto& ch : x) p.push_back(ch.data());
        Block b(p.data(), channels, 256);
        g.rack.process(b);
        for (const auto& ch : x) REQUIRE(ch == std::vector<double>(256, 0.5));
    }
}

TEST_CASE("rack: a failed prepare() after a good one leaves a wire, and a new prepare() recovers") {
    Rig g;
    REQUIRE(g.rack.add(std::make_unique<Echo>(100), slot_on()));
    REQUIRE(g.prepare());
    Arena tiny(64);
    CHECK_FALSE(g.rack.prepare(g.spec, tiny));
    std::vector<double> out;
    std::uint32_t t = 0;
    g.run(256, sine, out, t);
    for (std::uint32_t i = 0; i < 256; ++i) REQUIRE(out[i] == sine(i));
    REQUIRE(g.prepare());
    g.run(256, sine, out, t);
    CHECK(out[256 + 200] != sine(256 + 200));
}

// ---- Reorder under playback ----

namespace {
std::unique_ptr<ParametricEq> slot_eq() {
    using P = ParametricEq;
    auto eq = std::make_unique<P>();
    const double f[] = {60, 900, 7000}, g[] = {7, -5, 4};
    for (int b = 0; b < 3; ++b) {
        eq->set_param(P::param(b, P::kFreq), f[b]);
        eq->set_param(P::param(b, P::kGain), g[b]);
        eq->set_param(P::param(b, P::kQ), 2);
        eq->set_param(P::param(b, P::kEnabled), 1);
    }
    return eq;
}

std::unique_ptr<Graph> as_graph(std::unique_ptr<Rack> rack, const StreamSpec& spec) {
    auto g = std::make_unique<Graph>();
    g->add(std::move(rack));
    REQUIRE(g->prepare(spec, 1 << 22));
    return g;
}

std::vector<double> play(GraphHost& host, std::uint32_t from, std::uint32_t frames) {
    std::vector<double> out, l(480), r(480);
    for (std::uint32_t t = from; t < from + frames; t += 480) {
        for (std::uint32_t i = 0; i < 480; ++i) {
            l[i] = 1.8 * sine(t + i); // 0.9 peak
            r[i] = -l[i];
        }
        std::array<double*, 2> p{l.data(), r.data()};
        Block b(p.data(), 2, 480);
        host.process(b);
        out.insert(out.end(), l.begin(), l.end());
    }
    return out;
}

double worst_db(const std::vector<double>& a, const std::vector<double>& b) {
    double worst = 1e-20;
    for (std::size_t i = 0; i < a.size(); ++i) worst = std::max(worst, std::abs(a[i] - b[i]));
    return 20 * std::log10(worst);
}
} // namespace

TEST_CASE("reordering linear effects under playback leaves no residual") {
    // EQ and echo are linear, so their order makes no difference to the sound: whatever is left
    // between "reordered" and "never reordered" is the click.
    const StreamSpec spec{48000, 2, 480};
    auto build = [&](bool eq_first) {
        auto rack = std::make_unique<Rack>();
        if (eq_first) REQUIRE(rack->add(slot_eq(), slot_on()));
        REQUIRE(rack->add(std::make_unique<Echo>(3000, 0.5), slot_on(0.4)));
        if (!eq_first) REQUIRE(rack->add(slot_eq(), slot_on()));
        return as_graph(std::move(rack), spec);
    };
    GraphHost reordered(spec), steady(spec);
    auto g = build(true);
    REQUIRE(reordered.submit(g));
    g = build(true);
    REQUIRE(steady.submit(g));
    auto a = play(reordered, 0, 96000), b = play(steady, 0, 96000);
    CHECK(a == b);
    g = build(false);
    REQUIRE(reordered.submit(g));
    a = play(reordered, 96000, 144000);
    b = play(steady, 96000, 144000);
    CHECK_FALSE(reordered.crossfading());
    CHECK(reordered.collect() == 1);
    CHECK(worst_db(a, b) < -80);
}

TEST_CASE("reordering effects that do not commute is a clean crossfade, with the limiter still last") {
    const StreamSpec spec{48000, 2, 480};
    auto build = [&](bool drive_first) {
        auto rack = std::make_unique<Rack>();
        REQUIRE(rack->add(std::make_unique<TruePeakLimiter>(), slot_on(), true));
        if (drive_first) REQUIRE(rack->add(std::make_unique<Drive>(), slot_on()));
        REQUIRE(rack->add(slot_eq(), slot_on()));
        if (!drive_first) REQUIRE(rack->add(std::make_unique<Drive>(), slot_on()));
        return as_graph(std::move(rack), spec);
    };
    GraphHost host(spec), only_old(spec), only_new(spec);
    auto g = build(true);
    REQUIRE(host.submit(g));
    g = build(true);
    REQUIRE(only_old.submit(g));
    g = build(false);
    REQUIRE(only_new.submit(g));
    play(host, 0, 48000);
    play(only_old, 0, 48000);
    play(only_new, 0, 48000);
    g = build(false);
    REQUIRE(host.submit(g));
    const auto y = play(host, 48000, 144000), a = play(only_old, 48000, 144000), b = play(only_new, 48000, 144000);
    CHECK_FALSE(host.crossfading());
    CHECK(worst_db(a, b) > -20); // the order does matter here
    std::size_t start = 0;
    while (start < y.size() && y[start] == a[start]) ++start;
    start = start / 480 * 480;
    std::vector<double> ideal(y.size());
    for (std::size_t i = 0; i < y.size(); ++i) {
        const double t = i < start ? 0.0 : std::min(1.0, static_cast<double>(i - start) / 960.0);
        ideal[i] = (1 - t) * a[i] + t * b[i];
    }
    CHECK(worst_db(y, ideal) < -80);
}

TEST_CASE("fixed slot ids: parameters follow the effect through a reorder") {
    const StreamSpec spec{48000, 2, 480};
    constexpr std::uint16_t kA = 40, kB = 41;
    Probe *a1 = nullptr, *b1 = nullptr, *a2 = nullptr, *b2 = nullptr;
    auto build = [&](bool a_first, Probe*& a, Probe*& b) {
        auto rack = std::make_unique<Rack>();
        auto pa = std::make_unique<Probe>(), pb = std::make_unique<Probe>();
        a = pa.get();
        b = pb.get();
        if (a_first) REQUIRE(rack->add(std::move(pa), slot_on(), false, kA));
        REQUIRE(rack->add(std::move(pb), slot_on(), false, kB));
        if (!a_first) REQUIRE(rack->add(std::move(pa), slot_on(), false, kA));
        auto g = as_graph(std::move(rack), spec);
        g->set_warmup_frames(4800);
        return g;
    };
    GraphHost host(spec, 20.0, 10000.0, 0); // a live warm-up, to have the time
    auto g = build(true, a1, b1);
    REQUIRE(host.submit(g));
    play(host, 0, 480);
    g = build(false, a2, b2);
    REQUIRE(host.submit(g));
    play(host, 480, 480);
    REQUIRE(host.warming_up());
    REQUIRE(host.send_param({0, Rack::param(kA, 0), 0.25}));
    REQUIRE(host.send_param({0, Rack::param(kB, 0), 0.5}));
    play(host, 960, 480);
    CHECK(a1->gain_ == 0.25);
    CHECK(b1->gain_ == 0.5);
    CHECK(a2->gain_ == 0.25);
    CHECK(b2->gain_ == 0.5);
}

TEST_CASE("slot ids: position by default, found after pinning, never shared") {
    Rig g;
    REQUIRE(g.rack.add(std::make_unique<TruePeakLimiter>(), {}, true, 7));
    REQUIRE(g.rack.add(std::make_unique<Tagged>(1)));
    REQUIRE(g.rack.add(std::make_unique<Tagged>(2), {}, false, 9));
    REQUIRE(g.prepare());
    CHECK(g.rack.position_of(0) == 0);
    CHECK(g.rack.position_of(9) == 1);
    CHECK(g.rack.position_of(7) == 2);
    CHECK(g.rack.position_of(1) == g.rack.size()); // that position has id 9

    Rig twice;
    REQUIRE(twice.rack.add(std::make_unique<Tagged>(1)));               // id 0, its position
    REQUIRE(twice.rack.add(std::make_unique<Tagged>(2), {}, false, 0)); // also 0
    CHECK_FALSE(twice.prepare());
}

// ---- F4: a swap and the tail of a bypassed effect ----

namespace {
// White noise that depends only on the frame, so nothing repeats and an echo of the wrong moment shows.
double noise(std::uint64_t t) {
    std::uint64_t z = (t + 1) * 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return 0.5 * (static_cast<double>((z ^ (z >> 31)) >> 11) * 0x1p-52 - 1.0);
}

// Two hosts on the same audio and parameters; only one of them swaps.
struct TailRig {
    static constexpr std::uint16_t kEcho = 5;
    const StreamSpec spec{48000, 2, 480};
    GraphHost swapping{spec}, steady{spec};
    std::vector<double> y, ref; // left channels
    std::uint64_t t = 0;
    const Echo* echo = nullptr; // of the graph built last

    TailRig(bool on) {
        swapping.set_submit_budget_ms(1e6); // whatever the speed of this machine
        for (GraphHost* h : {&swapping, &steady}) {
            auto g = build(on, false);
            REQUIRE(h->submit(g));
        }
    }
    std::unique_ptr<Graph> build(bool echo_on, bool reordered) {
        auto rack = std::make_unique<Rack>();
        if (reordered) REQUIRE(rack->add(slot_eq(), slot_on()));
        SlotState state = slot_on(0.6);
        state.bypassed = !echo_on;
        auto e = std::make_unique<Echo>(4800, 0.5); // half as loud every 100 ms
        echo = e.get();
        REQUIRE(rack->add(std::move(e), state, false, kEcho));
        if (!reordered) REQUIRE(rack->add(slot_eq(), slot_on()));
        return as_graph(std::move(rack), spec);
    }
    void send(bool bypass) {
        for (GraphHost* h : {&swapping, &steady}) REQUIRE(h->send_param({0, Rack::param(kEcho, Rack::kBypass), bypass ? 1.0 : 0.0}));
    }
    void swap(bool echo_on, bool reordered = false) {
        swapping.collect();
        auto g = build(echo_on, reordered);
        REQUIRE(swapping.submit(g));
    }
    void play_ms(int ms) {
        for (int b = 0; b < ms / 10; ++b, t += 480) {
            for (auto [h, out] : {std::pair{&swapping, &y}, std::pair{&steady, &ref}}) {
                std::vector<double> l(480), r(480);
                for (std::uint32_t i = 0; i < 480; ++i) {
                    l[i] = noise(t + i);
                    r[i] = -l[i];
                }
                std::array<double*, 2> p{l.data(), r.data()};
                Block block(p.data(), 2, 480);
                h->process(block);
                out->insert(out->end(), l.begin(), l.end());
            }
        }
    }
    double residual_db(std::size_t from = 0) const {
        return worst_db({y.begin() + static_cast<std::ptrdiff_t>(from), y.end()}, {ref.begin() + static_cast<std::ptrdiff_t>(from), ref.end()});
    }
};
} // namespace

TEST_CASE("F4: the tail of a bypassed effect outlives a swap") {
    SUBCASE("bypassed 0.1 s before the swap") {
        TailRig rig(true);
        rig.play_ms(3000);
        rig.send(true);
        rig.play_ms(100);
        rig.swap(false);
        rig.play_ms(3000);
        CHECK_FALSE(rig.swapping.crossfading());
        CHECK(rig.residual_db() < -80);
    }
    SUBCASE("moved in the chain by the swap") {
        TailRig rig(true);
        rig.play_ms(3000);
        rig.send(true);
        rig.play_ms(100);
        rig.swap(false, true);
        rig.play_ms(3000);
        // Not exact: the 10 ms bypass ramp sounds a little different before the EQ than after it.
        CHECK(rig.residual_db() < -45);
        CHECK(rig.residual_db(3500 * 48) < -60); // the tail itself is still at -40 dBFS there
    }
    SUBCASE("bypassed in the same moment, before or after the graph was built") {
        for (const bool built_first : {false, true}) {
            CAPTURE(built_first);
            TailRig rig(true);
            rig.play_ms(3000);
            std::unique_ptr<Graph> g;
            if (built_first) g = rig.build(true, false);
            rig.send(true);
            if (!built_first) g = rig.build(false, false);
            REQUIRE(rig.swapping.submit(g));
            rig.play_ms(3000);
            CHECK_FALSE(rig.swapping.crossfading());
            CHECK(rig.residual_db() < -80);
        }
    }
    SUBCASE("bypassed by the swap itself: as if by parameter in the block of the swap") {
        TailRig rig(true);
        rig.play_ms(3000);
        rig.swap(false);
        REQUIRE(rig.steady.send_param({0, Rack::param(TailRig::kEcho, Rack::kBypass), 1.0}));
        rig.play_ms(3000);
        CHECK(rig.residual_db(3000 * 48 + 960) < -80); // the same once the crossfade is over
    }
    SUBCASE("two swaps during one tail") {
        TailRig rig(true);
        rig.play_ms(3000);
        rig.send(true);
        rig.play_ms(100);
        rig.swap(false);
        rig.play_ms(100);
        rig.swap(false);
        rig.play_ms(3000);
        CHECK(rig.residual_db() < -80);
    }
    SUBCASE("nothing is heard from before the effect was switched on") {
        TailRig rig(false);
        rig.play_ms(2000);
        rig.send(false);
        rig.play_ms(200);
        rig.send(true);
        rig.play_ms(50);
        rig.swap(false);
        rig.play_ms(3000);
        CHECK(rig.residual_db() < -80);
    }
    SUBCASE("switched back on in time") {
        TailRig rig(true);
        rig.play_ms(3000);
        rig.send(true);
        rig.play_ms(100);
        auto g = rig.build(false, false);
        rig.send(false); // newer than the graph
        rig.play_ms(100);
        REQUIRE(rig.swapping.submit(g));
        rig.play_ms(3000);
        // The new echo has heard the 100 ms the old one was bypassed for, or the other way round;
        // but it is on.
        CHECK(rig.residual_db(rig.y.size() - 48000) < -80);
    }
}

TEST_CASE("F4: a swap does not wake an effect whose tail is over") {
    TailRig rig(true);
    rig.play_ms(500);
    rig.send(true);
    rig.play_ms(5000); // the echo reports a tail of 4 s
    auto g = rig.build(false, false);
    const auto& rack = static_cast<const Rack&>(g->at(0));
    REQUIRE(rig.swapping.submit(g));
    rig.play_ms(100);
    CHECK_FALSE(rack.running(rack.position_of(TailRig::kEcho)));
    CHECK(rig.echo->frames_ == 0); // nor was it run in vain during the warm-up
    CHECK(rig.residual_db() < -80);
}

// ---- reset() ----

TEST_CASE("reset() makes a rack as good as new") {
    const StreamSpec spec{48000, 2, 256};
    auto build = [&](Rack& rack, Arena& arena) {
        rack.set_metering(false);
        REQUIRE(rack.add(std::make_unique<Echo>(700, 0.9), slot_on()));             // a long memory
        REQUIRE(rack.add(std::make_unique<LatencyEffect>(300), slot_on(0.5)));      // uses the dry delay line
        REQUIRE(rack.add(std::make_unique<LatencyEffect>(100)));                    // bypassed: only the delay line
        REQUIRE(rack.add(slot_eq(), slot_on(0.7)));
        REQUIRE(rack.prepare(spec, arena));
    };
    Arena used_arena(1 << 22), new_arena(1 << 22);
    Rack used, fresh;
    build(used, used_arena);
    build(fresh, new_arena);
    auto run = [&](Rack& rack, std::uint64_t from) {
        std::vector<double> l(256), r(256);
        for (std::uint32_t i = 0; i < 256; ++i) {
            l[i] = noise(from + i);
            r[i] = noise(from + i + 1000);
        }
        std::array<double*, 2> p{l.data(), r.data()};
        Block b(p.data(), 2, 256);
        rack.process(b);
        l.insert(l.end(), r.begin(), r.end());
        return l;
    };
    for (std::uint64_t k = 0; k < 50; ++k) run(used, 5000 + k * 256);
    used.reset();
    for (std::uint64_t k = 0; k < 20; ++k) REQUIRE(run(used, k * 256) == run(fresh, k * 256));
}

// ---- CPU meter ----

namespace {
// Takes a set time per block and records how long it really took, with its own clock.
class Busy final : public Effect {
public:
    Busy(double us, std::vector<double>& log) : us_(us), log_(log) {}
    bool prepare(const StreamSpec&, Arena&) override { return true; }
    void process(Block& b) noexcept override {
        const auto t0 = std::chrono::steady_clock::now();
        double us = 0;
        while (us < us_) {
            for (double& x : b.channel(0)) x = 0.999 * x + 1e-9;
            us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        }
        if (log_.size() < log_.capacity()) log_.push_back(us);
    }
    void set_param(ParamId, double) noexcept override {}
    void reset() noexcept override {}
    std::uint32_t tail_samples() const override { return 0; }
    EffectInfo info() const override { return {"test.busy", "Busy", {}, {}, 0, 0}; }

private:
    double us_;
    std::vector<double>& log_;
};

// The same rolling window as the meter: each block moves the average by 5 %.
double rolling(const std::vector<double>& us) {
    return std::accumulate(us.begin() + 1, us.end(), us.front(), [](double avg, double x) { return avg + 0.05 * (x - avg); });
}
} // namespace

TEST_CASE("CPU meter agrees with an independent timer within 10%, per slot and in total") {
    // An interruption by another process between two clock reads can spoil a run on a busy machine.
    // A right meter agrees in an undisturbed run; a wrong one never does.
    bool agrees = false;
    for (int attempt = 0; attempt < 10 && !agrees; ++attempt) {
        Rig g;
        std::vector<double> slow, fast, whole;
        slow.reserve(100);
        fast.reserve(100);
        REQUIRE(g.rack.add(std::make_unique<Busy>(500.0, slow), slot_on()));
        REQUIRE(g.rack.add(std::make_unique<Busy>(150.0, fast), slot_on(0.5))); // through the mixing path
        REQUIRE(g.rack.prepare(g.spec, g.arena));
        for (int k = 0; k < 100; ++k) {
            Block b(g.p.data(), 2, 256);
            const auto t0 = std::chrono::steady_clock::now();
            g.rack.process(b);
            whole.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
        }
        const double a = g.rack.cost(0).avg_us_per_block, b = g.rack.cost(1).avg_us_per_block;
        auto within = [](double x, double y) { return std::abs(x - y) <= 0.1 * y; };
        agrees = within(a, rolling(slow)) && within(b, rolling(fast)) && within(a + b, rolling(whole));
        MESSAGE("meter " << a << " / " << b << " us, effects' own clocks " << rolling(slow) << " / " << rolling(fast)
                         << " us, whole rack " << rolling(whole) << " us");
        CHECK(g.rack.cost(0).peak_us_per_block >= 0.85 * *std::max_element(slow.begin(), slow.end()));
    }
    CHECK(agrees);
}

TEST_CASE("CPU meter counts a block that is processed in pieces as one block") {
    Rig g;
    std::vector<double> log;
    REQUIRE(g.rack.add(std::make_unique<Busy>(100.0, log), slot_on()));
    REQUIRE(g.rack.prepare(g.spec, g.arena));
    std::vector<double> l(256 * 4), r(256 * 4);
    std::array<double*, 2> p{l.data(), r.data()};
    for (int k = 0; k < 10; ++k) {
        Block b(p.data(), 2, 256 * 4);
        g.rack.process(b);
    }
    CHECK(g.rack.cost(0).avg_us_per_block >= 4 * 100);
}

TEST_CASE("CPU meter shows 0 for a slot that has stopped") {
    Rig g;
    REQUIRE(g.rack.add(std::make_unique<Echo>(100), slot_on()));
    REQUIRE(g.rack.prepare(g.spec, g.arena));
    std::vector<double> out;
    std::uint32_t t = 0;
    for (int b = 0; b < 10; ++b) g.run(256, sine, out, t);
    CHECK(g.rack.cost(0).avg_us_per_block > 0.0);
    g.rack.set_param(Rack::param(0, Rack::kBypass), 1);
    for (int b = 0; b < 40; ++b) g.run(256, sine, out, t);
    CHECK_FALSE(g.rack.running(0));
    CHECK(g.rack.cost(0).avg_us_per_block == 0.0);
    CHECK(g.rack.cost(0).peak_us_per_block == 0.0);
}

TEST_CASE("CPU meter starts afresh when another thread takes over") {
    // GraphHost warms a rack up on the control thread, in other block sizes and at its own pace.
    Rig g;
    std::vector<double> log;
    REQUIRE(g.rack.add(std::make_unique<Busy>(500.0, log), slot_on()));
    REQUIRE(g.rack.prepare(g.spec, g.arena));
    std::thread([&] {
        std::vector<double> l(256 * 100), r(256 * 100);
        std::array<double*, 2> p{l.data(), r.data()};
        Block b(p.data(), 2, 256 * 100); // 100 pieces: 50 ms
        g.rack.process(b);
    }).join();
    CHECK(g.rack.cost(0).avg_us_per_block >= 100 * 500);
    CHECK(g.rack.cost(0).peak_us_per_block >= 100 * 500);
    std::vector<double> out;
    std::uint32_t t = 0;
    g.run(256, sine, out, t); // 0.5 ms, and as much as 25 if this thread is interrupted
    CHECK(g.rack.cost(0).avg_us_per_block >= 500);
    CHECK(g.rack.cost(0).avg_us_per_block < 50 * 500);
    CHECK(g.rack.cost(0).peak_us_per_block < 50 * 500);
}
