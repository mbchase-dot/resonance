#pragma once
// Reference Effect: a smoothed gain stage. Also used as the pre-amp.
// Kept deliberately small so new effects can copy its shape.

#include "res/dsp/effect.hpp"
#include "res/dsp/smoother.hpp"

namespace res::dsp {

class GainEffect final : public Effect {
public:
    static constexpr ParamId kGainDb = 0;

    bool prepare(const StreamSpec& spec, Arena& arena) override;
    void process(Block& block) noexcept override;
    void set_param(ParamId id, double value) noexcept override;
    void reset() noexcept override;
    std::uint32_t tail_samples() const override { return 0; }
    EffectInfo info() const override;

private:
    LinearSmoother gain_;
    double target_db_ = 0.0;
};

double db_to_linear(double db) noexcept;

} // namespace res::dsp
