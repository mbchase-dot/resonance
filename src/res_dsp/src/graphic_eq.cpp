#include "res/dsp/graphic_eq.hpp"

#include <array>

namespace res::dsp {

namespace {
// ISO 266 preferred frequencies.
constexpr std::array<double, 10> kOctave{31.5, 63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};
constexpr std::array<double, 31> kThird{20,   25,   31.5, 40,   50,   63,   80,    100,   125,   160,   200,
                                        250,  315,  400,  500,  630,  800,  1000,  1250,  1600,  2000,  2500,
                                        3150, 4000, 5000, 6300, 8000, 10000, 12500, 16000, 20000};
// Constant-Q: Q = sqrt(2^N) / (2^N - 1) for an N-octave bandwidth.
constexpr double kQOctave = 1.4142135623730951;
constexpr double kQThird = 4.318473046963146;
} // namespace

GraphicEq::GraphicEq(Layout layout) : layout_(layout) {
    using P = ParametricEq;
    const auto c = centres(layout_);
    const double q = layout_ == Layout::TenBand ? kQOctave : kQThird;
    for (int i = 0; i < static_cast<int>(c.size()); ++i) {
        eq_.set_param(P::param(i, P::kType), static_cast<double>(FilterType::Peak));
        eq_.set_param(P::param(i, P::kFreq), c[static_cast<std::size_t>(i)]);
        eq_.set_param(P::param(i, P::kQ), q);
        eq_.set_param(P::param(i, P::kGain), 0.0);
    }
}

std::span<const double> GraphicEq::centres(Layout layout) noexcept {
    if (layout == Layout::TenBand) return kOctave;
    return kThird;
}

bool GraphicEq::prepare(const StreamSpec& spec, Arena& arena) { return eq_.prepare(spec, arena); }

void GraphicEq::set_param(ParamId band, double gain_db) noexcept {
    using P = ParametricEq;
    if (band >= centres().size()) return;
    const int b = static_cast<int>(band);
    eq_.set_param(P::param(b, P::kGain), gain_db);
    // A band at 0 dB is switched off so a flat graphic EQ stays bit-identical.
    eq_.set_param(P::param(b, P::kEnabled), gain_db != 0.0 ? 1.0 : 0.0);
}

EffectInfo GraphicEq::info() const {
    return {layout_ == Layout::TenBand ? "core.graphic_eq_10" : "core.graphic_eq_31", "Graphic EQ", {}, {}, 0, 0};
}

} // namespace res::dsp
