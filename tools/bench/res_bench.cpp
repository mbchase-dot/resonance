// res_bench (QA-1): CPU cost per block of each processor and of the full chain.
//
// Runs each processor on pink-ish noise at 48 kHz stereo in 10 ms blocks and reports the
// time per block and the share of one CPU core (time / block duration). Portable; build in
// Release for real numbers. `--quick` runs briefly (CI smoke test, numbers not gated).
//
// A block that takes too long is a dropout even if the median is fine, so the slowest block
// counts too:
//   median  the typical block
//   worst   the slowest block that is slow every time: the same blocks run kPasses times, each
//           block counts with its fastest pass, and the slowest of those is reported. This is the
//           processor's own worst case.
//   spike   the slowest single measurement, interruptions by the OS included
// The last lines are about the control thread: how long GraphHost::submit() takes.
//
//   res_bench [--quick] [--rate 48000] [--block 480]

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "res/dsp/denormals.hpp"
#include "res/dsp/graph.hpp"
#include "res/dsp/graphic_eq.hpp"
#include "res/dsp/limiter.hpp"
#include "res/dsp/parametric_eq.hpp"
#include "res/dsp/resampler.hpp"
#include "res/fx/rack.hpp"

using namespace res::dsp;
using res::fx::Rack;

namespace {

constexpr int kPasses = 3;

struct Result {
    double median_us;
    double worst_us;
    double spike_us;
    double block_us; // duration of the audio in one block
};

double microseconds(std::chrono::steady_clock::duration d) { return std::chrono::duration<double, std::micro>(d).count(); }

Result measure(Effect& fx, const StreamSpec& spec, int blocks, double level) {
    const ScopedFlushDenormals flush; // as on the real-time thread
    std::vector<double> l(spec.max_block_frames), r(spec.max_block_frames);
    std::array<double*, 2> p{l.data(), r.data()};
    std::vector<double> best(static_cast<std::size_t>(blocks), 1e12);
    double spike = 0;
    for (int pass = 0; pass < kPasses; ++pass) {
        std::mt19937 rng(1); // the same audio in every pass
        std::normal_distribution<double> nd(0.0, 0.1);
        double b0 = 0, b1 = 0;
        for (double& t : best) {
            for (std::uint32_t i = 0; i < spec.max_block_frames; ++i) {
                const double w = nd(rng); // cheap pink-ish: two one-pole lowpasses mixed with white
                b0 = 0.99 * b0 + 0.1 * w;
                b1 = 0.9 * b1 + 0.3 * w;
                l[i] = r[i] = level * (b0 + b1 + 0.2 * w);
            }
            Block blk(p.data(), 2, spec.max_block_frames);
            const auto t0 = std::chrono::steady_clock::now();
            fx.process(blk);
            const double us = microseconds(std::chrono::steady_clock::now() - t0);
            t = std::min(t, us);
            spike = std::max(spike, us);
        }
    }
    const double worst = *std::max_element(best.begin(), best.end());
    std::nth_element(best.begin(), best.begin() + blocks / 2, best.end());
    return {best[static_cast<std::size_t>(blocks / 2)], worst, spike, 1e6 * spec.max_block_frames / spec.sample_rate};
}

void setup_peq(ParametricEq& eq, int bands) {
    using P = ParametricEq;
    for (int b = 0; b < bands; ++b) {
        eq.set_param(P::param(b, P::kType), double(FilterType::Peak));
        eq.set_param(P::param(b, P::kFreq), 40.0 * std::pow(1.8, b));
        eq.set_param(P::param(b, P::kGain), (b % 2 ? -3.0 : 2.5));
        eq.set_param(P::param(b, P::kQ), 1.2);
        eq.set_param(P::param(b, P::kEnabled), 1);
    }
}

// An EQ that never comes to rest: every band gets new targets every block, and a ramp lasts
// 20 ms (so blocks must be no longer than that).
template <typename Eq>
class Moving final : public Effect {
public:
    using Move = void (*)(Eq&, bool up);
    Moving(std::unique_ptr<Eq> eq, Move move) : eq_(std::move(eq)), move_(move) {}
    bool prepare(const StreamSpec& spec, Arena& arena) override { return eq_->prepare(spec, arena); }
    void process(Block& b) noexcept override {
        up_ = !up_;
        move_(*eq_, up_);
        eq_->process(b);
    }
    void set_param(ParamId, double) noexcept override {}
    void reset() noexcept override { eq_->reset(); }
    std::uint32_t tail_samples() const override { return 0; }
    EffectInfo info() const override { return eq_->info(); }

private:
    std::unique_ptr<Eq> eq_;
    Move move_;
    bool up_ = false;
};

template <bool AllFields>
std::unique_ptr<Effect> make_moving_peq10() {
    using P = ParametricEq;
    auto eq = std::make_unique<P>();
    setup_peq(*eq, 10);
    return std::make_unique<Moving<P>>(std::move(eq), [](P& e, bool up) {
        for (int b = 0; b < 10; ++b) {
            e.set_param(P::param(b, P::kGain), up ? 6.0 : -6.0);
            if (!AllFields) continue;
            e.set_param(P::param(b, P::kFreq), 40.0 * std::pow(1.8, b) * (up ? 1.2 : 1.0));
            e.set_param(P::param(b, P::kQ), up ? 0.8 : 2.0);
        }
    });
}

std::unique_ptr<Effect> make_moving_geq31() {
    return std::make_unique<Moving<GraphicEq>>(std::make_unique<GraphicEq>(GraphicEq::Layout::ThirtyOneBand),
                                               [](GraphicEq& g, bool up) {
                                                   for (ParamId b = 0; b < 31; ++b) g.set_param(b, up ? 6.0 : -6.0);
                                               });
}

std::unique_ptr<GraphicEq> make_geq31() {
    auto g = std::make_unique<GraphicEq>(GraphicEq::Layout::ThirtyOneBand);
    for (ParamId b = 0; b < 31; ++b) g->set_param(b, (b % 2) ? 1.0 : -1.0); // every band active
    return g;
}

std::unique_ptr<Effect> make_full_rack() {
    auto rack = std::make_unique<Rack>();
    res::fx::SlotState on;
    on.bypassed = false;
    auto eq = std::make_unique<ParametricEq>();
    setup_peq(*eq, 10);
    rack->add(std::move(eq), on);
    rack->add(make_geq31(), on);
    rack->add(std::make_unique<TruePeakLimiter>(), on, true);
    rack->set_metering(false);
    return rack;
}

// A chain inside a GraphHost, the way the product runs it.
class Hosted final : public Effect {
public:
    enum class Mode { Steady, AfterSilence, Params, Swapping };
    using Make = std::function<std::unique_ptr<Effect>()>;
    Hosted(Make make, Mode mode) : make_(std::move(make)), mode_(mode) {}

    bool prepare(const StreamSpec& spec, Arena&) override {
        spec_ = spec;
        // Without an input history a swap warms up on live audio, so it lasts for its full 10 s.
        host_ = mode_ == Mode::Swapping ? std::make_unique<GraphHost>(spec, 20.0, 10000.0, 0) : std::make_unique<GraphHost>(spec);
        if (!submit()) return false;
        std::vector<double> l(spec.max_block_frames), r(spec.max_block_frames);
        std::array<double*, 2> p{l.data(), r.data()};
        const double seconds = mode_ == Mode::AfterSilence ? 60.0 : 0.1;
        l[0] = r[0] = 1.0;
        for (double t = 0; t < seconds; t += spec.max_block_frames / spec.sample_rate) {
            Block b(p.data(), 2, spec.max_block_frames);
            host_->process(b);
        }
        return true;
    }
    void process(Block& b) noexcept override {
        if (mode_ == Mode::Params) // a full batch every block: all bands of the EQ move
            for (std::uint32_t k = 0; k < GraphHost::kMaxParamsPerBlock; ++k)
                host_->send_param({0, Rack::param(0, ParametricEq::param(static_cast<int>(k % 10), ParametricEq::kGain)),
                                   (block_ + k) % 2 ? 3.0 : -3.0});
        ++block_;
        // Keeps a swap going for ever: old and new chain both run.
        if (mode_ == Mode::Swapping && !host_->crossfading()) {
            host_->collect();
            submit();
        }
        host_->process(b);
    }
    void set_param(ParamId, double) noexcept override {}
    void reset() noexcept override {}
    std::uint32_t tail_samples() const override { return 0; }
    EffectInfo info() const override { return {"bench.hosted", "Hosted", {}, {}, 0, 0}; }

private:
    bool submit() {
        auto g = std::make_unique<Graph>();
        g->add(make_());
        if (!g->prepare(spec_, 8 << 20)) return false;
        g->set_warmup_frames(0xFFFFFFFFu); // up to the host's cap of 10 s
        return host_->submit(g);
    }
    Make make_;
    Mode mode_;
    StreamSpec spec_{};
    std::unique_ptr<GraphHost> host_;
    std::uint32_t block_ = 0;
};

// The resampler from the stream's rate to another one.
class Converting final : public Effect {
public:
    explicit Converting(std::uint32_t to) : to_(to) {}
    bool prepare(const StreamSpec& spec, Arena&) override {
        if (!r_.prepare(static_cast<std::uint32_t>(spec.sample_rate), to_, spec.channels)) return false;
        for (std::size_t c = 0; c < 2; ++c) out_[c].resize(r_.max_output(spec.max_block_frames));
        return true;
    }
    void process(Block& b) noexcept override {
        const std::array<const double*, 2> in{b.channel(0).data(), b.channel(1).data()};
        const std::array<double*, 2> out{out_[0].data(), out_[1].data()};
        r_.process(in.data(), b.frames(), out.data());
    }
    void set_param(ParamId, double) noexcept override {}
    void reset() noexcept override { r_.reset(); }
    std::uint32_t tail_samples() const override { return 0; }
    EffectInfo info() const override { return {"bench.resampler", "Resampler", {}, {}, 0, 0}; }

private:
    std::uint32_t to_;
    Resampler r_;
    std::array<std::vector<double>, 2> out_;
};

// Median time of submit() for a full rack, after 12 s of audio, in ms.
double submit_ms(const StreamSpec& spec, bool measured_before) {
    GraphHost host(spec);
    std::vector<double> x(static_cast<std::size_t>(spec.channels) * spec.max_block_frames, 0.1);
    std::array<double*, kMaxChannels> p{};
    for (std::uint32_t c = 0; c < spec.channels; ++c) p[c] = x.data() + static_cast<std::size_t>(c) * spec.max_block_frames;
    const auto play = [&](double seconds) {
        for (double t = 0; t < seconds; t += spec.max_block_frames / spec.sample_rate) {
            Block b(p.data(), spec.channels, spec.max_block_frames);
            host.process(b);
        }
    };
    play(12.0);
    std::vector<double> ms;
    for (int k = 0; k < 5; ++k) {
        auto g = std::make_unique<Graph>();
        g->add(make_full_rack());
        if (!g->prepare(spec, 8 << 20)) return -1.0;
        if (measured_before) g->measure_warmup(static_cast<std::uint32_t>(10 * spec.sample_rate));
        const auto t0 = std::chrono::steady_clock::now();
        if (!host.submit(g)) return -1.0;
        ms.push_back(microseconds(std::chrono::steady_clock::now() - t0) / 1000.0);
        play(1.0);
        host.collect();
    }
    std::sort(ms.begin(), ms.end());
    return ms[ms.size() / 2];
}

} // namespace

int main(int argc, char** argv) {
    StreamSpec spec{48000, 2, 480};
    int blocks = 2000;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--quick")) blocks = 200;
        else if (!std::strcmp(argv[i], "--rate") && i + 1 < argc) spec.sample_rate = std::atof(argv[++i]);
        else if (!std::strcmp(argv[i], "--block") && i + 1 < argc) spec.max_block_frames = static_cast<std::uint32_t>(std::atoi(argv[++i]));
    }

    struct Case {
        std::string name;
        std::function<std::unique_ptr<Effect>()> make;
        double level = 1.0;
    };
    auto peq32 = [] {
        auto e = std::make_unique<ParametricEq>();
        setup_peq(*e, 32);
        return e;
    };
    const std::vector<Case> cases = {
        {"Parametric EQ, 10 bands", [] { auto e = std::make_unique<ParametricEq>(); setup_peq(*e, 10); return e; }},
        {"Parametric EQ, 32 bands", peq32},
        {"Graphic EQ, 31 bands (all non-flat)", [] { return make_geq31(); }},
        {"PEQ 10, all gains ramping", [] { return make_moving_peq10<false>(); }},
        {"PEQ 10, freq + gain + Q ramping", [] { return make_moving_peq10<true>(); }},
        {"GEQ 31, all sliders ramping", [] { return make_moving_geq31(); }},
        {"True-peak limiter", [] { return std::make_unique<TruePeakLimiter>(); }},
        {"Rack: PEQ 10 + GEQ 31 + limiter", [] { return make_full_rack(); }},
        {"  same, in a GraphHost", [] { return std::make_unique<Hosted>(make_full_rack, Hosted::Mode::Steady); }},
        {"  same, 64 parameters every block", [] { return std::make_unique<Hosted>(make_full_rack, Hosted::Mode::Params); }},
        {"  same, during a graph swap", [] { return std::make_unique<Hosted>(make_full_rack, Hosted::Mode::Swapping); }},
        {"PEQ 32 hosted, after 60 s silence", [peq32] { return std::make_unique<Hosted>(peq32, Hosted::Mode::AfterSilence); }, 0.0},
        {"Rack: all bypassed", [] {
             auto rack = std::make_unique<Rack>();
             rack->add(std::make_unique<ParametricEq>());
             rack->add(std::make_unique<GraphicEq>(GraphicEq::Layout::ThirtyOneBand));
             rack->set_metering(false);
             return rack;
         }},
    };

    std::printf("res_bench: %.0f Hz, stereo, %u-frame blocks (%.1f ms), %d blocks each\n", spec.sample_rate,
                spec.max_block_frames, 1000.0 * spec.max_block_frames / spec.sample_rate, blocks);
    std::printf("%-36s %10s %10s %10s %10s %10s\n", "processor", "median us", "% core", "worst us", "% core", "spike us");
    bool ok = true;
    const auto report = [&](const std::string& name, Effect& fx, const StreamSpec& s, int n, double level) {
        Arena arena(8 << 20);
        if (!fx.prepare(s, arena)) {
            std::printf("%-36s prepare failed\n", name.c_str());
            ok = false;
            return;
        }
        const auto r = measure(fx, s, n, level);
        std::printf("%-36s %10.2f %9.3f%% %10.2f %9.3f%% %10.2f\n", name.c_str(), r.median_us,
                    100.0 * r.median_us / r.block_us, r.worst_us, 100.0 * r.worst_us / r.block_us, r.spike_us);
    };
    for (const auto& c : cases) report(c.name, *c.make(), spec, blocks, c.level);
    for (const auto& [from, to] : {std::pair{44100u, 48000u}, std::pair{48000u, 44100u}, std::pair{96000u, 48000u},
                                   std::pair{192000u, 48000u}, std::pair{192000u, 44100u}, std::pair{384000u, 48000u}}) {
        Converting fx(to);
        report("Resampler " + std::to_string(from) + " -> " + std::to_string(to), fx,
               {static_cast<double>(from), 2, from / 100}, std::max(blocks / 4, 200), 1.0);
    }
    std::printf("submit() of a rack with PEQ 10 + GEQ 31 + limiter: %.1f ms, %.1f ms of it for a graph whose warm-up is known\n",
                submit_ms(spec, false), submit_ms(spec, true));
    std::printf("Budgets: core path < 2%% of one core, full rack < 5%% (brief section 4).\n");
    return ok ? 0 : 1;
}
