// FX-1: effects rack (bypass, wet/dry, tails, latency compensation, pinned limiter, rt safety).
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

#include <doctest/doctest.h>

#include "res/dsp/gain.hpp"
#include "res/dsp/limiter.hpp"
#include "res/fx/rack.hpp"
#include "rt_guard.hpp"

using namespace res::dsp;
using res::fx::Rack;
using res::fx::SlotState;

namespace {

// Feedback echo: y = x + fb * y[n - D]. Tail: long enough for the echo to die away.
class Echo final : public Effect {
public:
    explicit Echo(std::uint32_t delay, double fb = 0.5) : d_(delay), fb_(fb) {}
    bool prepare(const StreamSpec& spec, Arena& arena) override {
        ch_ = spec.channels;
        buf_ = arena.allocate<double>(static_cast<std::size_t>(ch_) * d_);
        return buf_ != nullptr;
    }
    void process(Block& b) noexcept override {
        std::uint32_t pos = pos_;
        for (std::uint32_t c = 0; c < b.channel_count(); ++c) {
            double* line = buf_ + static_cast<std::size_t>(c) * d_;
            pos = pos_;
            for (double& x : b.channel(c)) {
                const double y = x + fb_ * line[pos];
                line[pos] = y;
                x = y;
                if (++pos == d_) pos = 0;
            }
        }
        pos_ = pos;
    }
    void set_param(ParamId, double) noexcept override {}
    void reset() noexcept override { std::fill_n(buf_, static_cast<std::size_t>(ch_) * d_, 0.0); pos_ = 0; }
    std::uint32_t tail_samples() const override { return d_ * 40; } // 0.5^40: inaudible
    EffectInfo info() const override { return {"test.echo", "Echo", {}, {}, 0, 0}; }

private:
    std::uint32_t d_;
    double fb_;
    std::uint32_t ch_ = 0;
    double* buf_ = nullptr;
    std::uint32_t pos_ = 0;
};

// Pure delay that reports its latency (stands in for a look-ahead effect).
class LatencyEffect final : public Effect {
public:
    explicit LatencyEffect(std::uint32_t l) : l_(l) {}
    bool prepare(const StreamSpec& spec, Arena& arena) override {
        ch_ = spec.channels;
        buf_ = arena.allocate<double>(static_cast<std::size_t>(ch_) * l_);
        return buf_ != nullptr;
    }
    void process(Block& b) noexcept override {
        std::uint32_t pos = pos_;
        for (std::uint32_t c = 0; c < b.channel_count(); ++c) {
            double* line = buf_ + static_cast<std::size_t>(c) * l_;
            pos = pos_;
            for (double& x : b.channel(c)) {
                const double y = line[pos];
                line[pos] = x;
                x = y;
                if (++pos == l_) pos = 0;
            }
        }
        pos_ = pos;
    }
    void set_param(ParamId, double) noexcept override {}
    void reset() noexcept override { std::fill_n(buf_, static_cast<std::size_t>(ch_) * l_, 0.0); pos_ = 0; }
    std::uint32_t tail_samples() const override { return 0; }
    EffectInfo info() const override { return {"test.latency", "Latency", {}, {}, 0, l_}; }

private:
    std::uint32_t l_, ch_ = 0;
    double* buf_ = nullptr;
    std::uint32_t pos_ = 0;
};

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
    CHECK(g.rack.effect(2).info().id == g.rack.effect(2).info().id); // limiter
    CHECK(dynamic_cast<TruePeakLimiter*>(&g.rack.effect(2)) != nullptr);
}

TEST_CASE("rack process and set_param do not allocate; CPU meter reports") {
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
    CHECK(g.rack.cost(2).avg_us_per_block > 0.0);
    CHECK(g.rack.cost(2).peak_us_per_block >= g.rack.cost(2).avg_us_per_block);
}
