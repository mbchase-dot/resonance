#include "res/dsp/gain.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace res::dsp {

namespace {
constexpr std::array<ParamInfo, 1> kParams{{
    // Down to -60 dB: as the pre-amp it must be able to cancel any realistic EQ boost.
    {GainEffect::kGainDb, "Gain", "dB", -60.0, 24.0, 0.0, 20.0},
}};
} // namespace

double db_to_linear(double db) noexcept { return std::pow(10.0, db / 20.0); }

bool GainEffect::prepare(const StreamSpec& spec, Arena&) {
    gain_.prepare(spec.sample_rate, kParams[0].smoothing_ms);
    gain_.snap(db_to_linear(target_db_));
    return true;
}

void GainEffect::process(Block& block) noexcept {
    const auto frames = block.frames();
    const auto channels = block.channel_count();
    if (!gain_.ramping()) {
        const double g = gain_.current();
        if (g == 1.0) return; // exact unity: leave samples bit-identical
        for (std::uint32_t c = 0; c < channels; ++c)
            for (double& s : block.channel(c)) s *= g;
        return;
    }
    for (std::uint32_t i = 0; i < frames; ++i) {
        const double g = gain_.next();
        for (std::uint32_t c = 0; c < channels; ++c) block.channel(c)[i] *= g;
    }
}

void GainEffect::set_param(ParamId id, double value) noexcept {
    if (id != kGainDb || !std::isfinite(value)) return; // NaN or infinite: keep the last good value
    const double db = std::clamp(value, kParams[0].min_value, kParams[0].max_value);
    if (db == target_db_) return; // don't restart a ramp that is already on its way there
    target_db_ = db;
    gain_.set_target(target_db_ == 0.0 ? 1.0 : db_to_linear(target_db_));
}

void GainEffect::reset() noexcept { gain_.snap(gain_.target()); }

EffectInfo GainEffect::info() const {
    return {"core.gain", "Gain", kParams, {}, kGainDb, 0};
}

} // namespace res::dsp
