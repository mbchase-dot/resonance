// Every processor's process()/set_param() must not allocate (architecture section 3, rule 1).
#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <vector>

#include "res/dsp/gain.hpp"
#include "res/dsp/graph.hpp"
#include "res/dsp/graphic_eq.hpp"
#include "res/dsp/limiter.hpp"
#include "res/dsp/parametric_eq.hpp"
#include "res/dsp/resampler.hpp"
#include "rt_guard.hpp"

using namespace res::dsp;

TEST_CASE("Detector itself catches an allocation") {
    res::test::reset_rt_allocations();
    {
        res::test::RtScope rt;
        auto* p = new int(3);
        delete p;
    }
    CHECK(res::test::rt_allocations() == 1);
}

TEST_CASE("EQ, graphic EQ, limiter, graph swap and resampler run allocation-free") {
    const StreamSpec spec{48000, 2, 512};
    GraphHost host(spec);
    auto g1 = std::make_unique<Graph>();
    g1->add(std::make_unique<ParametricEq>());
    g1->add(std::make_unique<GraphicEq>(GraphicEq::Layout::ThirtyOneBand));
    g1->add(std::make_unique<TruePeakLimiter>());
    REQUIRE(g1->prepare(spec));
    auto* eq = static_cast<ParametricEq*>(&g1->at(0));
    REQUIRE(host.submit(g1));
    auto g2 = std::make_unique<Graph>();
    g2->add(std::make_unique<GainEffect>());
    REQUIRE(g2->prepare(spec, 4096));

    Resampler rs;
    REQUIRE(rs.prepare(44100, 48000, 2));
    std::vector<double> rout_l(rs.max_output(512)), rout_r(rs.max_output(512));

    std::vector<double> l(512), r(512);
    std::array<double*, 2> p{l.data(), r.data()};
    using P = ParametricEq;
    res::test::reset_rt_allocations();
    for (int blk = 0; blk < 200; ++blk) {
        for (std::size_t i = 0; i < 512; ++i) l[i] = r[i] = std::sin(0.01 * double(blk * 512 + int(i)));
        if (blk == 50) REQUIRE(host.submit(g2)); // control thread work, outside the rt scope
        res::test::RtScope rt;
        if (blk == 10) { // parameter changes arrive on the rt thread
            eq->set_param(P::param(0, P::kEnabled), 1);
            eq->set_param(P::param(0, P::kGain), 9);
            eq->set_param(P::param(1, P::kType), double(FilterType::HighPass));
            eq->set_param(P::param(1, P::kSlope), 48);
            eq->set_param(P::param(1, P::kEnabled), 1);
        }
        Block b(p.data(), 2, 512);
        host.process(b);
        const double* ip[2] = {l.data(), r.data()};
        double* op[2] = {rout_l.data(), rout_r.data()};
        rs.process(ip, 512, op);
    }
    CHECK(res::test::rt_allocations() == 0);
    CHECK(host.collect() == 1);
}
