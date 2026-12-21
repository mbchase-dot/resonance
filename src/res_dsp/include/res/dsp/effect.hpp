#pragma once
// The one interface every processor in the chain implements: EQ stages, effects,
// spatializer and limiter. See docs/architecture.md section 4.1.
//
// Threading contract:
//   prepare(), info(), tail_samples()  -> control thread only (may allocate via Arena)
//   process(), set_param(), reset()    -> real-time thread only (must not allocate, lock,
//                                         log, wait, throw or do I/O)

#include <cstdint>
#include <span>
#include <string_view>

#include "res/dsp/arena.hpp"
#include "res/dsp/stream.hpp"

namespace res::dsp {

using ParamId = std::uint32_t;

struct ParamInfo {
    ParamId id;
    std::string_view name;   // e.g. "Decay time"
    std::string_view unit;   // e.g. "s", "dB", "Hz", "%"
    double min_value;
    double max_value;
    double default_value;
    double smoothing_ms;     // ramp time used by set_param (architecture section 3, rule 3)
};

struct PresetInfo {
    std::string_view name;
    std::span<const double> values; // one per ParamInfo, in order
};

struct EffectInfo {
    std::string_view id;             // stable machine id, e.g. "reverb.algorithmic"
    std::string_view display_name;   // e.g. "Reverb"
    std::span<const ParamInfo> params;
    std::span<const PresetInfo> presets;
    ParamId macro_param;             // the one slider Simple mode shows
    std::uint32_t latency_frames;    // reported to the UI and the latency budget
};

class Effect {
public:
    virtual ~Effect() = default;

    // Control thread. Returns false if the effect cannot run with this spec
    // (for example the arena was too small); the graph builder then rejects the graph.
    virtual bool prepare(const StreamSpec& spec, Arena& arena) = 0;

    // Real-time thread. In-place processing.
    virtual void process(Block& block) noexcept = 0;

    // Real-time thread. Target value; the effect ramps to it over ParamInfo::smoothing_ms.
    virtual void set_param(ParamId id, double value) noexcept = 0;

    // Real-time thread. Clears internal state (delay lines, filter memory) without allocating.
    virtual void reset() noexcept = 0;

    // Frames of output still produced after input goes silent (reverb, delay tails).
    // The rack keeps processing a bypassed effect for this long (architecture section 4.1).
    virtual std::uint32_t tail_samples() const = 0;

    virtual EffectInfo info() const = 0;
};

} // namespace res::dsp
