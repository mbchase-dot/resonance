// res_bench (QA-1): CPU cost per block of each processor and of the full chain.
//
// Runs each processor on pink-ish noise at 48 kHz stereo in 10 ms blocks and reports the
// time per block and the share of one CPU core (time / block duration). Portable; build in
// Release for real numbers. `--quick` runs briefly (CI smoke test, numbers not gated).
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
#include <vector>

#include "res/dsp/graphic_eq.hpp"
#include "res/dsp/limiter.hpp"
#include "res/dsp/parametric_eq.hpp"
#include "res/fx/rack.hpp"

using namespace res::dsp;
using res::fx::Rack;

namespace {

struct Result {
    double us_per_block;
    double core_percent;
};

Result measure(Effect& fx, const StreamSpec& spec, int blocks) {
    std::vector<double> l(spec.max_block_frames), r(spec.max_block_frames);
    std::array<double*, 2> p{l.data(), r.data()};
    std::mt19937 rng(1);
    std::normal_distribution<double> nd(0.0, 0.1);
    double b0 = 0, b1 = 0;
    auto fill = [&] {
        for (std::uint32_t i = 0; i < spec.max_block_frames; ++i) {
            const double w = nd(rng); // cheap pink-ish: two one-pole lowpasses mixed with white
            b0 = 0.99 * b0 + 0.1 * w;
            b1 = 0.9 * b1 + 0.3 * w;
            l[i] = r[i] = b0 + b1 + 0.2 * w;
        }
    };
    std::vector<double> times;
    times.reserve(static_cast<std::size_t>(blocks));
    for (int b = 0; b < blocks; ++b) {
        fill();
        Block blk(p.data(), 2, spec.max_block_frames);
        const auto t0 = std::chrono::steady_clock::now();
        fx.process(blk);
        const auto t1 = std::chrono::steady_clock::now();
        times.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
    }
    // Median of the second half (skip warm-up), robust to scheduler noise.
    std::vector<double> tail(times.begin() + blocks / 2, times.end());
    std::nth_element(tail.begin(), tail.begin() + static_cast<long>(tail.size() / 2), tail.end());
    const double us = tail[tail.size() / 2];
    const double block_us = 1e6 * spec.max_block_frames / spec.sample_rate;
    return {us, 100.0 * us / block_us};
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

} // namespace

int main(int argc, char** argv) {
    StreamSpec spec{48000, 2, 480};
    int blocks = 4000;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--quick")) blocks = 200;
        else if (!std::strcmp(argv[i], "--rate") && i + 1 < argc) spec.sample_rate = std::atof(argv[++i]);
        else if (!std::strcmp(argv[i], "--block") && i + 1 < argc) spec.max_block_frames = static_cast<std::uint32_t>(std::atoi(argv[++i]));
    }

    struct Case {
        std::string name;
        std::function<std::unique_ptr<Effect>()> make;
    };
    const std::vector<Case> cases = {
        {"Parametric EQ, 10 bands", [] { auto e = std::make_unique<ParametricEq>(); setup_peq(*e, 10); return e; }},
        {"Parametric EQ, 32 bands", [] { auto e = std::make_unique<ParametricEq>(); setup_peq(*e, 32); return e; }},
        {"Graphic EQ, 31 bands (all non-flat)", [] { return make_geq31(); }},
        {"PEQ 10, all gains ramping", [] { return make_moving_peq10<false>(); }},
        {"PEQ 10, freq + gain + Q ramping", [] { return make_moving_peq10<true>(); }},
        {"GEQ 31, all sliders ramping", [] { return make_moving_geq31(); }},
        {"True-peak limiter", [] { return std::make_unique<TruePeakLimiter>(); }},
        {"Rack: PEQ 10 + GEQ 31 + limiter", [] {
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
         }},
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
    std::printf("%-36s %12s %14s\n", "processor", "us/block", "% of 1 core");
    bool ok = true;
    for (const auto& c : cases) {
        auto fx = c.make();
        Arena arena(8 << 20);
        if (!fx->prepare(spec, arena)) {
            std::printf("%-36s prepare failed\n", c.name.c_str());
            ok = false;
            continue;
        }
        const auto r = measure(*fx, spec, blocks);
        std::printf("%-36s %12.2f %13.3f%%\n", c.name.c_str(), r.us_per_block, r.core_percent);
    }
    std::printf("Budgets: core path < 2%% of one core, full rack < 5%% (brief section 4).\n");
    return ok ? 0 : 1;
}
