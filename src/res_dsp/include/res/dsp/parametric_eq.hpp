#pragma once
// Parametric EQ effect (DSP-1): up to 32 bands, linked / per-channel (L/R) / mid-side.
//
// Parameter ids: band * kBandStride + field. Continuous fields (frequency, gain, Q) ramp
// over 20 ms; coefficients are recomputed every kCoeffInterval frames while ramping.
// Discrete fields (type, slope, enabled, target) fade the band out over 10 ms, switch,
// and fade it back in, so no change ever clicks.

#include <array>
#include <cstdint>

#include "res/dsp/biquad.hpp"
#include "res/dsp/effect.hpp"
#include "res/dsp/smoother.hpp"

namespace res::dsp {

class ParametricEq final : public Effect {
public:
    static constexpr int kMaxBands = 32;
    static constexpr ParamId kBandStride = 16;
    static constexpr std::uint32_t kCoeffInterval = 32;

    enum Field : ParamId {
        kType = 0,     // FilterType as a number
        kFreq = 1,     // Hz
        kGain = 2,     // dB
        kQ = 3,
        kSlope = 4,    // dB/oct for pass filters
        kEnabled = 5,  // 0 / 1
        kTarget = 6,   // BandTarget as a number
    };
    static constexpr ParamId kChannelMode = kMaxBands * kBandStride; // ChannelMode as a number

    enum class ChannelMode : std::uint8_t { Linked, PerChannel, MidSide };
    // Linked: ignored. PerChannel: Both/First(L)/Second(R). MidSide: Both/First(M)/Second(S).
    enum class BandTarget : std::uint8_t { Both, First, Second };

    static constexpr ParamId param(int band, Field f) { return static_cast<ParamId>(band) * kBandStride + f; }

    bool prepare(const StreamSpec& spec, Arena& arena) override;
    void process(Block& block) noexcept override;
    void set_param(ParamId id, double value) noexcept override;
    void reset() noexcept override;
    std::uint32_t tail_samples() const override { return 0; }
    EffectInfo info() const override;

    // Combined magnitude response in dB at f for channel (0/1; for MidSide 0 = mid, 1 = side),
    // using the target values. Control thread only (UI graph, tests).
    double response_db(double freq_hz, int channel = 0) const noexcept;

private:
    struct Band {
        FilterSpec target{};          // what the user asked for
        FilterSpec live{};            // what is currently designed (discrete fields)
        bool enabled_target = false;
        bool enabled_live = false;
        BandTarget where_target = BandTarget::Both;
        BandTarget where_live = BandTarget::Both;
        LinearSmoother freq, gain, q; // continuous fields
        LinearSmoother mix;           // 0 = band bypassed, 1 = band fully in
        SectionSet coeffs;
        std::array<std::array<Biquad, kMaxSections>, kMaxChannels> state{};
        bool pending_switch = false;  // fading out to apply discrete changes
    };

    void redesign(Band& b) noexcept;
    bool band_applies(const Band& b, std::uint32_t ch) const noexcept;
    static void apply_discrete(Band& b) noexcept;

    StreamSpec spec_{};
    ChannelMode mode_ = ChannelMode::Linked;
    std::array<Band, kMaxBands> bands_{};
};

} // namespace res::dsp
