#pragma once
// Parametric EQ effect (DSP-1): up to 32 bands, linked / per-channel (L/R) / mid-side.
//
// Parameter ids: band * kBandStride + field. Continuous fields (frequency, gain, Q) ramp in a
// straight line over 20 ms, and the filter is redesigned every sample of the ramp, so there is
// no zipper noise. Discrete fields (type, slope, enabled, target) and the channel mode fade the
// bands they affect out over 10 ms, switch, and fade them back in, so no change ever clicks.
// Sending the value a parameter already has does nothing. NaN and infinite values are ignored.
//
// A peak or shelf band at 0 dB is an exact wire. It costs nothing, and moving its gain away
// from 0 dB and back needs no fade.

#include <array>
#include <cstdint>
#include <vector>

#include "res/dsp/biquad.hpp"
#include "res/dsp/effect.hpp"
#include "res/dsp/smoother.hpp"

namespace res::dsp {

class ParametricEq final : public Effect {
public:
    static constexpr int kMaxBands = 32;
    static constexpr ParamId kBandStride = 16;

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

    // The enabled filters that shape `channel` (as for response_db), at their target values, for
    // auto_preamp_db(). Control thread only (allocates).
    std::vector<FilterSpec> filters(int channel = 0) const;

private:
    static constexpr std::uint32_t kChunk = 64; // frames processed per band at a time

    // The signal a band filters. Follows from the channel mode and the band's target.
    // Filtering both channels the same way is also filtering mid and side the same way, so a
    // band on Both is All in every mode and a mode switch leaves it alone.
    enum class Route : std::uint8_t { All, Left, Right, Mid, Side };

    struct Discrete {
        FilterType type = FilterType::Peak;
        int slope_db = 12;
        bool enabled = false;
        Route route = Route::All;
    };

    struct Band {
        FilterSpec target{};          // what the user asked for
        bool enabled_target = false;
        BandTarget where_target = BandTarget::Both;

        Discrete live{};              // what is running now
        LinearSmoother freq, gain, q; // continuous fields
        LinearSmoother mix;           // 0 = band bypassed, 1 = band fully in
        SectionSet coeffs;            // for the smoothers' current values
        std::array<std::array<BiquadState, kMaxSections>, kMaxChannels> state{};
        bool running = false;         // false = the band is a wire and is skipped
        bool pending_switch = false;  // fading out to apply discrete changes
    };

    Route route(const Band& b) const noexcept;
    bool applies_to(const Band& b, int channel) const noexcept;
    void update_discrete(Band& b) noexcept;
    void switch_over(Band& b) noexcept;
    void settle(Band& b) noexcept;
    void design_ramp(Band& b, std::uint32_t frames) noexcept;
    void process_chunk(Band& b, double* const* channels, std::uint32_t chans, std::uint32_t frames) noexcept;
    double design_freq(double freq_hz) const noexcept;

    StreamSpec spec_{};
    ChannelMode mode_ = ChannelMode::Linked;
    std::array<Band, kMaxBands> bands_{};
    // Scratch for design_ramp(): the sections for each frame of the current chunk.
    std::array<std::array<BiquadCoeffs, kMaxSections>, kChunk> ramp_{};
};

} // namespace res::dsp
