#include "res/dsp/parametric_eq.hpp"

#include <algorithm>
#include <cmath>

namespace res::dsp {

namespace {
constexpr double kRampMs = 20.0;
constexpr double kFadeMs = 10.0;
constexpr std::array<ParamInfo, 1> kGlobalParams{{
    {ParametricEq::kChannelMode, "Channel mode", "", 0, 2, 0, 0},
}};
} // namespace

bool ParametricEq::prepare(const StreamSpec& spec, Arena&) {
    if (spec.channels > kMaxChannels) return false;
    spec_ = spec;
    for (auto& b : bands_) {
        b.freq.prepare(spec.sample_rate, kRampMs);
        b.gain.prepare(spec.sample_rate, kRampMs);
        b.q.prepare(spec.sample_rate, kRampMs);
        b.mix.prepare(spec.sample_rate, kFadeMs);
        apply_discrete(b);
        b.freq.snap(b.target.freq_hz);
        b.gain.snap(b.target.gain_db);
        b.q.snap(b.target.q);
        b.mix.snap(b.enabled_live ? 1.0 : 0.0);
        b.pending_switch = false;
        redesign(b);
        for (auto& ch : b.state)
            for (auto& s : ch) s.reset();
    }
    return true;
}

void ParametricEq::apply_discrete(Band& b) noexcept {
    b.live.type = b.target.type;
    b.live.slope_db = b.target.slope_db;
    b.enabled_live = b.enabled_target;
    b.where_live = b.where_target;
}

void ParametricEq::redesign(Band& b) noexcept {
    FilterSpec s = b.live;
    s.freq_hz = b.freq.current();
    s.gain_db = b.gain.current();
    s.q = b.q.current();
    b.coeffs = design(s, spec_.sample_rate);
    for (int i = 0; i < b.coeffs.count; ++i)
        for (std::uint32_t c = 0; c < kMaxChannels; ++c)
            b.state[c][static_cast<std::size_t>(i)].set(b.coeffs.sections[static_cast<std::size_t>(i)]);
}

bool ParametricEq::band_applies(const Band& b, std::uint32_t ch) const noexcept {
    if (mode_ == ChannelMode::Linked || b.where_live == BandTarget::Both) return true;
    if (spec_.channels < 2) return true;
    return (b.where_live == BandTarget::First && ch == 0) || (b.where_live == BandTarget::Second && ch == 1);
}

void ParametricEq::set_param(ParamId id, double v) noexcept {
    if (id == kChannelMode) {
        mode_ = static_cast<ChannelMode>(std::clamp(static_cast<int>(std::lround(v)), 0, 2));
        return;
    }
    const auto band = id / kBandStride;
    if (band >= kMaxBands) return;
    Band& b = bands_[band];
    bool discrete = false;
    switch (id % kBandStride) {
    case kFreq: b.target.freq_hz = std::clamp(v, 10.0, 24000.0); b.freq.set_target(b.target.freq_hz); break;
    case kGain: b.target.gain_db = std::clamp(v, -30.0, 30.0); b.gain.set_target(b.target.gain_db); break;
    case kQ: b.target.q = std::clamp(v, 0.025, 40.0); b.q.set_target(b.target.q); break;
    case kType:
        b.target.type = static_cast<FilterType>(std::clamp(static_cast<int>(std::lround(v)), 0, 7));
        discrete = true;
        break;
    case kSlope: {
        const int s = static_cast<int>(std::lround(v / 6.0)) * 6;
        b.target.slope_db = std::clamp(s, 6, 48);
        discrete = true;
        break;
    }
    case kEnabled: b.enabled_target = v >= 0.5; discrete = true; break;
    case kTarget:
        b.where_target = static_cast<BandTarget>(std::clamp(static_cast<int>(std::lround(v)), 0, 2));
        discrete = true;
        break;
    default: return;
    }
    if (discrete) {
        if (b.mix.current() <= 0.0 && !b.enabled_live) {
            // Band is silent: switch immediately, then fade in if newly enabled.
            apply_discrete(b);
            redesign(b);
            for (auto& ch : b.state)
                for (auto& s : ch) s.reset();
            if (b.enabled_live) b.mix.set_target(1.0);
        } else {
            b.pending_switch = true;
            b.mix.set_target(0.0);
        }
    }
}

void ParametricEq::process(Block& block) noexcept {
    const std::uint32_t frames = block.frames();
    const std::uint32_t chans = std::min(block.channel_count(), spec_.channels);

    bool any_active = false;
    for (const auto& b : bands_)
        if (b.enabled_live || b.mix.current() > 0.0 || b.mix.ramping()) any_active = true;
    if (!any_active) return; // bit-identical when the EQ has nothing to do

    const bool ms = mode_ == ChannelMode::MidSide && chans >= 2;
    if (ms) {
        auto l = block.channel(0), r = block.channel(1);
        for (std::uint32_t i = 0; i < frames; ++i) {
            const double m = 0.5 * (l[i] + r[i]), s = 0.5 * (l[i] - r[i]);
            l[i] = m;
            r[i] = s;
        }
    }

    for (auto& b : bands_) {
        if (!b.enabled_live && b.mix.current() <= 0.0 && !b.mix.ramping()) continue;
        for (std::uint32_t start = 0; start < frames; start += kCoeffInterval) {
            const std::uint32_t n = std::min(kCoeffInterval, frames - start);
            // Advance the continuous smoothers by one chunk and redesign if they moved.
            if (b.freq.ramping() || b.gain.ramping() || b.q.ramping()) {
                for (std::uint32_t k = 0; k < n; ++k) {
                    b.freq.next();
                    b.gain.next();
                    b.q.next();
                }
                redesign(b);
            }
            for (std::uint32_t i = start; i < start + n; ++i) {
                const double mix = b.mix.next();
                for (std::uint32_t c = 0; c < chans; ++c) {
                    if (!band_applies(b, c)) continue;
                    double& x = block.channel(c)[i];
                    double y = x;
                    for (int s = 0; s < b.coeffs.count; ++s) y = b.state[c][static_cast<std::size_t>(s)].process(y);
                    x = mix >= 1.0 ? y : x + mix * (y - x);
                }
            }
            if (b.pending_switch && !b.mix.ramping() && b.mix.current() <= 0.0) {
                apply_discrete(b);
                redesign(b);
                for (auto& ch : b.state)
                    for (auto& s : ch) s.reset();
                b.pending_switch = false;
                if (b.enabled_live) b.mix.set_target(1.0);
            }
        }
    }

    if (ms) {
        auto m = block.channel(0), s = block.channel(1);
        for (std::uint32_t i = 0; i < frames; ++i) {
            const double l = m[i] + s[i], r = m[i] - s[i];
            m[i] = l;
            s[i] = r;
        }
    }
}

void ParametricEq::reset() noexcept {
    for (auto& b : bands_)
        for (auto& ch : b.state)
            for (auto& s : ch) s.reset();
}

double ParametricEq::response_db(double freq_hz, int channel) const noexcept {
    double total = 0.0;
    for (const auto& b : bands_) {
        if (!b.enabled_target) continue;
        if (mode_ != ChannelMode::Linked && b.where_target != BandTarget::Both &&
            static_cast<int>(b.where_target) - 1 != channel)
            continue;
        total += magnitude_db(design(b.target, spec_.sample_rate), freq_hz, spec_.sample_rate);
    }
    return total;
}

EffectInfo ParametricEq::info() const {
    return {"core.parametric_eq", "Parametric EQ", kGlobalParams, {}, kChannelMode, 0};
}

} // namespace res::dsp
