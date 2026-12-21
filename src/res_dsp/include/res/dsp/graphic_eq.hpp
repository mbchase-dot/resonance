#pragma once
// Graphic EQ (DSP-2): fixed 10-band (octave) or 31-band (third-octave) layouts on ISO
// centre frequencies, built on ParametricEq peak bands. Param id = band index (gain in dB).

#include <array>
#include <span>
#include <vector>

#include "res/dsp/parametric_eq.hpp"

namespace res::dsp {

class GraphicEq final : public Effect {
public:
    enum class Layout { TenBand, ThirtyOneBand };

    explicit GraphicEq(Layout layout = Layout::TenBand);

    static std::span<const double> centres(Layout layout) noexcept;
    std::span<const double> centres() const noexcept { return centres(layout_); }

    bool prepare(const StreamSpec& spec, Arena& arena) override;
    void process(Block& block) noexcept override { eq_.process(block); }
    void set_param(ParamId band, double gain_db) noexcept override;
    void reset() noexcept override { eq_.reset(); }
    std::uint32_t tail_samples() const override { return 0; }
    EffectInfo info() const override;

    double response_db(double freq_hz) const noexcept { return eq_.response_db(freq_hz); }
    std::vector<FilterSpec> filters() const { return eq_.filters(); } // see ParametricEq::filters

private:
    Layout layout_;
    ParametricEq eq_;
};

} // namespace res::dsp
