// Every processor's process()/set_param() must not allocate or wait (architecture section 3, rule 1).
#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "res/dsp/gain.hpp"
#include "res/dsp/graph.hpp"
#include "res/dsp/graphic_eq.hpp"
#include "res/dsp/limiter.hpp"
#include "res/dsp/parametric_eq.hpp"
#include "res/dsp/resampler.hpp"
#include "res/fx/rack.hpp"
#include "rt_guard.hpp"
#include "test_effects.hpp"

using namespace res::dsp;

TEST_CASE("Detector itself catches an allocation") {
    res::test::reset_rt_allocations();
    {
        res::test::RtScope rt;
        int* volatile p = new int(3); // volatile: an optimised build may not remove the pair
        delete p;
    }
    CHECK(res::test::rt_allocations() == 1);
    CHECK(res::test::rt_frees() == 1);
}

TEST_CASE("Detector also catches the C allocator, on Linux without sanitizers") {
    if (!res::test::rt_guard_sees_malloc()) return;
    res::test::reset_rt_allocations();
    void* volatile p = nullptr; // volatile: the compiler may not remove a malloc/free pair
    {
        res::test::RtScope rt;
        p = std::malloc(100);
    }
    CHECK(res::test::rt_allocations() == 1);
    {
        res::test::RtScope rt;
        p = std::realloc(p, 200);
    }
    CHECK(res::test::rt_allocations() == 2);
    CHECK(res::test::rt_frees() == 0);
    {
        res::test::RtScope rt;
        std::free(p);
        std::free(nullptr); // does nothing, so does not count
        p = std::calloc(3, 5);
    }
    CHECK(res::test::rt_allocations() == 3);
    CHECK(res::test::rt_frees() == 1);
    std::free(p); // outside: not counted
    CHECK(res::test::rt_frees() == 1);
}

TEST_CASE("Detector also catches locks, sleeps and file writes, on Linux without sanitizers") {
    if (!res::test::rt_guard_sees_malloc()) return;
    std::mutex mutex;
    std::shared_mutex shared;
    std::ofstream file("/dev/null");
    std::FILE* c_file = std::fopen("/dev/null", "w");
    REQUIRE(c_file);
    const std::pair<std::string, std::function<void()>> calls[] = {
        {"mutex", [&] { std::scoped_lock lock(mutex); }},
        {"shared mutex, reading", [&] { std::shared_lock lock(shared); }},
        {"shared mutex, writing", [&] { std::unique_lock lock(shared); }},
        {"sleep_for", [] { std::this_thread::sleep_for(std::chrono::microseconds(1)); }},
        {"sleep_until", [] { std::this_thread::sleep_until(std::chrono::steady_clock::now() + std::chrono::microseconds(1)); }},
        {"ofstream", [&] { file << "x" << std::flush; }},
        {"cout", [] { std::cout << "  " << std::flush; }},
        {"cout, one character", [] { std::cout << ' '; }},
        {"fputc", [&] { std::fputc('x', c_file); }},
        {"fputs", [&] { std::fputs("xy", c_file); }},
        {"fwrite", [&] { std::fwrite("x", 1, 1, c_file); }},
    };
    for (const auto& [name, call] : calls) {
        CAPTURE(name);
        res::test::reset_rt_waits();
        {
            res::test::RtScope rt;
            call();
        }
        const std::size_t inside = res::test::rt_waits();
        call(); // outside: not counted
        CHECK(inside >= 1);
        CHECK(res::test::rt_waits() == inside);
    }
    std::fclose(c_file);
}

TEST_CASE("EQ, graphic EQ, limiter, graph swap and resampler run without allocating or waiting") {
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
    res::test::reset_rt_waits();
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
    CHECK(res::test::rt_frees() == 0);
    CHECK(res::test::rt_waits() == 0);
    CHECK(host.collect() == 1);
}

TEST_CASE("A swap with warm-up, parameters, replaced graphs and oversized blocks neither allocates nor waits") {
    const StreamSpec spec{48000, 2, 128};
    GraphHost host(spec);
    auto build = [&] {
        auto rack = std::make_unique<res::fx::Rack>();
        res::fx::SlotState on;
        on.bypassed = false;
        REQUIRE(rack->add(std::make_unique<res::test::Echo>(500), on));
        REQUIRE(rack->add(std::make_unique<TruePeakLimiter>(), on, true));
        auto g = std::make_unique<Graph>();
        g->add(std::make_unique<ParametricEq>());
        g->add(std::move(rack));
        REQUIRE(g->prepare(spec));
        return g;
    };
    std::vector<double> l(1000), r(1000);
    std::array<double*, 2> p{l.data(), r.data()};
    using P = ParametricEq;
    using res::fx::Rack;
    auto g = build();
    REQUIRE(host.submit(g));
    res::test::reset_rt_allocations();
    res::test::reset_rt_waits();
    for (int blk = 0; blk < 400; ++blk) {
        if (blk == 20 || blk == 30 || blk == 200) { // the second replaces the first in its warm-up
            g = build();
            REQUIRE(host.submit(g));
        }
        if (blk % 25 == 5) {
            REQUIRE(host.send_param({0, P::param(0, P::kEnabled), 1}));
            REQUIRE(host.send_param({0, P::param(0, P::kGain), blk % 7 - 3.0}));
            REQUIRE(host.send_param({1, Rack::param(0, Rack::kBypass), blk % 2 ? 1.0 : 0.0}));
            REQUIRE(host.send_param({1, Rack::param(1, TruePeakLimiter::kCeilingDb), -2}));
        }
        for (std::size_t i = 0; i < 1000; ++i) l[i] = r[i] = std::sin(0.01 * double(blk * 1000 + int(i)));
        res::test::RtScope rt;
        Block b(p.data(), 2, 1000);
        host.process(b);
    }
    CHECK(res::test::rt_allocations() == 0);
    CHECK(res::test::rt_frees() == 0);
    CHECK(res::test::rt_waits() == 0);
    CHECK_FALSE(host.crossfading());
    CHECK(host.collect() == 3);
}
