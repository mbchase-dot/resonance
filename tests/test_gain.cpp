#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

#include "res/dsp/gain.hpp"

using namespace res::dsp;

namespace {
struct Buffers {
    std::vector<double> l, r;
    std::array<double*, 2> ptrs{};
    explicit Buffers(std::uint32_t n) : l(n), r(n) {
        for (std::uint32_t i = 0; i < n; ++i) {
            l[i] = std::sin(0.01 * i) * 0.5;
            r[i] = std::cos(0.013 * i) * 0.25;
        }
        ptrs = {l.data(), r.data()};
    }
    Block block() { return Block(ptrs.data(), 2, static_cast<std::uint32_t>(l.size())); }
};
} // namespace

TEST_CASE("Gain at 0 dB is bit-identical (bypass null test)") {
    GainEffect g;
    Arena arena(1024);
    REQUIRE(g.prepare({48000.0, 2, 512}, arena));
    Buffers a(512), ref(512);
    auto b = a.block();
    g.process(b);
    CHECK(std::memcmp(a.l.data(), ref.l.data(), a.l.size() * sizeof(double)) == 0);
    CHECK(std::memcmp(a.r.data(), ref.r.data(), a.r.size() * sizeof(double)) == 0);
}

TEST_CASE("Gain ramps smoothly to -6 dB with no step larger than the ramp increment") {
    GainEffect g;
    Arena arena(1024);
    REQUIRE(g.prepare({48000.0, 2, 4096}, arena));
    g.set_param(GainEffect::kGainDb, -6.0);

    std::vector<double> ones(4096, 1.0), ones_r(4096, 1.0);
    std::array<double*, 2> p{ones.data(), ones_r.data()};
    Block b(p.data(), 2, 4096);
    g.process(b);

    const double target = db_to_linear(-6.0);
    CHECK(ones.back() == doctest::Approx(target).epsilon(1e-12));
    // 20 ms at 48 kHz = 960 frames; each step is (1 - target) / 960.
    const double max_step = (1.0 - target) / 960.0 + 1e-12;
    for (std::size_t i = 1; i < ones.size(); ++i) CHECK(std::abs(ones[i] - ones[i - 1]) <= max_step);
}

TEST_CASE("Gain moves in a straight line over 20 ms, starting from the old value") {
    GainEffect g;
    Arena arena(1024);
    REQUIRE(g.prepare({48000.0, 1, 4096}, arena));
    double from = 1.0;
    for (double db : {-6.0, 12.0, -60.0, 0.0}) {
        g.set_param(GainEffect::kGainDb, db);
        const double to = std::pow(10.0, db / 20);
        std::vector<double> x(1920, 1.0);
        double* p = x.data();
        Block b(&p, 1, 1920);
        g.process(b);
        double worst = 0;
        for (std::size_t i = 0; i < x.size(); ++i) // 20 ms at 48 kHz = 960 frames
            worst = std::max(worst, std::abs(x[i] - (from + (to - from) * std::min(1.0, double(i + 1) / 960))));
        CAPTURE(db);
        CHECK(worst < 1e-12);
        from = to;
    }
}

TEST_CASE("Gain clamps out-of-range values") {
    GainEffect g;
    Arena arena(1024);
    REQUIRE(g.prepare({48000.0, 1, 64}, arena));
    g.set_param(GainEffect::kGainDb, 100.0);
    g.reset();
    std::vector<double> x(64, 1.0);
    double* p = x.data();
    Block b(&p, 1, 64);
    g.process(b);
    CHECK(x[0] == doctest::Approx(db_to_linear(24.0)));
}

TEST_CASE("Gain ignores NaN and infinite values, and re-sending the target does not restart the ramp") {
    std::vector<double> out[2];
    for (int k = 0; k < 2; ++k) {
        GainEffect g;
        Arena arena(64);
        REQUIRE(g.prepare({48000.0, 1, 96}, arena));
        g.set_param(GainEffect::kGainDb, -6.0);
        out[k].assign(1920, 1.0); // twice the ramp
        for (std::size_t at = 0; at < out[k].size(); at += 96) {
            if (k == 1) {
                g.set_param(GainEffect::kGainDb, std::numeric_limits<double>::quiet_NaN());
                g.set_param(GainEffect::kGainDb, std::numeric_limits<double>::infinity());
                g.set_param(GainEffect::kGainDb, -std::numeric_limits<double>::infinity());
                g.set_param(GainEffect::kGainDb, -6.0);
            }
            double* p = out[k].data() + at;
            Block b(&p, 1, 96);
            g.process(b);
        }
    }
    CHECK(std::memcmp(out[0].data(), out[1].data(), out[0].size() * sizeof(double)) == 0);
    CHECK(out[1].back() == doctest::Approx(std::pow(10.0, -0.3)).epsilon(1e-12));
}

TEST_CASE("Arena aligns and refuses overflow") {
    Arena arena(256);
    auto* d = arena.allocate<double>(8);
    REQUIRE(d != nullptr);
    CHECK(reinterpret_cast<std::uintptr_t>(d) % alignof(double) == 0);
    CHECK(arena.allocate<double>(1000) == nullptr);
}
