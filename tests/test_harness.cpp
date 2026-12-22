// QA-1 acceptance: the harness catches a deliberately broken filter and confirms nulls.
#include <cmath>
#include <memory>

#include <doctest/doctest.h>

#include "eq_reference.hpp"
#include "harness.hpp"
#include "res/dsp/gain.hpp"
#include "res/dsp/parametric_eq.hpp"
#include "res/fx/rack.hpp"

using namespace res::dsp;
using res::test::null_residual_dbfs;
using res::test::sweep_max_deviation_db;

namespace {
void three_bands(ParametricEq& eq, double freq_scale) {
    using P = ParametricEq;
    const double f[] = {80, 1000, 6000}, g[] = {6, -4, 3}, q[] = {0.8, 2.0, 1.0};
    for (int b = 0; b < 3; ++b) {
        eq.set_param(P::param(b, P::kFreq), f[b] * freq_scale);
        eq.set_param(P::param(b, P::kGain), g[b]);
        eq.set_param(P::param(b, P::kQ), q[b]);
        eq.set_param(P::param(b, P::kEnabled), 1);
    }
}

struct Prepared {
    Arena arena{1 << 22};
};
} // namespace

TEST_CASE("sweep harness: correct EQ passes, a 3% frequency error is caught") {
    const StreamSpec spec{48000, 2, 512};
    Prepared pa, pb;
    ParametricEq good, broken;
    REQUIRE(good.prepare(spec, pa.arena));
    REQUIRE(broken.prepare(spec, pb.arena));
    three_bands(good, 1.0);
    three_bands(broken, 1.03); // deliberate bug: wrong centre frequencies
    res::test::settle(good, spec); // let ramps finish so the impulse response is of the final filter
    res::test::settle(broken, spec);
    const FilterSpec bands[] = {{FilterType::Peak, 80, 6, 0.8, 12}, {FilterType::Peak, 1000, -4, 2.0, 12}, {FilterType::Peak, 6000, 3, 1.0, 12}};
    auto expected = [&](double f) { // independent of the engine's own design code
        double db = 0;
        for (const auto& b : bands) db += res::test::reference_db(b, f, spec.sample_rate);
        return db;
    };
    CHECK(sweep_max_deviation_db(good, spec, expected) < 0.01);
    CHECK(sweep_max_deviation_db(broken, spec, expected) > 0.2);
}

TEST_CASE("null harness: rack around an effect nulls against the effect alone") {
    const StreamSpec spec{48000, 2, 512};
    Prepared pa, pb;
    ParametricEq alone;
    REQUIRE(alone.prepare(spec, pa.arena));
    three_bands(alone, 1.0);
    res::test::settle(alone, spec);

    res::fx::Rack rack;
    res::fx::SlotState on;
    on.bypassed = false;
    REQUIRE(rack.add(std::make_unique<ParametricEq>(), on));
    REQUIRE(rack.prepare(spec, pb.arena));
    three_bands(static_cast<ParametricEq&>(rack.effect(0)), 1.0);
    res::test::settle(rack, spec);
    CHECK(null_residual_dbfs(alone, rack, spec) < -300);

    // And a deliberate 0.01 dB gain error does not null.
    GainEffect g;
    Prepared pc;
    REQUIRE(g.prepare(spec, pc.arena));
    g.set_param(GainEffect::kGainDb, 0.01);
    res::test::settle(g, spec);
    Prepared pd;
    GainEffect unity;
    REQUIRE(unity.prepare(spec, pd.arena));
    CHECK(null_residual_dbfs(g, unity, spec) > -80);
}
