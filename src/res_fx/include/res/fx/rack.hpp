#pragma once
// Effects rack (FX-1, architecture section 4.1).
//
// A Rack is one Effect that runs an ordered chain of slots. Order is fixed once prepared:
// reordering builds a new Rack in a new Graph, and GraphHost crossfades the swap, so a
// reorder never clicks. A slot marked pinned_last (the limiter) always runs last.
//
// Per slot, with input gain g (1 = on, 0 = bypassed) and wet amount w, both ramped:
//     out = (1 - w*g) * dry + w * effect(g * dry)
// On: (1-w)*dry + w*effect(dry). Bypassed: dry + w*effect(silence), so a reverb or delay
// keeps ringing out after bypass until tail_samples() have passed; then the effect is
// skipped entirely (zero CPU) and reset() before it is switched back on.
// The dry path is delayed by the slot's latency so dry and wet stay aligned, and the
// rack's latency is constant whatever is bypassed.
//
// Parameter ids: slot id << kSlotShift | id. id < kRackFieldBase goes to the slot's effect;
// kBypass and kWetDry are the rack's own fields for that slot. A slot's id is its final position
// unless add() is given one. Give each effect a fixed id if the rack can be reordered while it
// plays: old and new rack then agree on what a parameter record means during the swap.
//
// prepare() refuses streams with no or more than dsp::kMaxChannels channels. Blocks longer than
// max_block_frames are processed in pieces. If prepare() failed, or a block has more channels
// than prepared for, process() leaves the audio untouched.

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "res/dsp/effect.hpp"
#include "res/dsp/smoother.hpp"

namespace res::fx {

struct SlotState {
    bool bypassed = true;          // every effect is off by default (brief section 2.5)
    double wet_dry = 1.0;          // 0 = dry, 1 = wet
    std::uint32_t tail_remaining = 0;
};

// Per-effect CPU cost, published for the UI.
struct SlotCost {
    double avg_us_per_block = 0.0;
    double peak_us_per_block = 0.0;
};

class Rack final : public dsp::Effect {
public:
    static constexpr unsigned kSlotShift = 16;
    static constexpr dsp::ParamId kRackFieldBase = 0xFF00;
    static constexpr dsp::ParamId kBypass = 0xFF00;  // 0 / 1
    static constexpr dsp::ParamId kWetDry = 0xFF01;  // 0..1
    static constexpr double kRampMs = 10.0;
    static constexpr std::size_t kMaxSlots = 32;
    static constexpr std::uint16_t kAutoId = 0xFFFF;

    static constexpr dsp::ParamId param(std::size_t slot_id, dsp::ParamId id) {
        return static_cast<dsp::ParamId>(slot_id << kSlotShift) | id;
    }

    // Control thread, before prepare(). Slots keep the order they were added in, except
    // pinned_last slots, which move to the end. Returns false if the rack is full. Two slots with
    // the same id make prepare() fail.
    bool add(std::unique_ptr<dsp::Effect> effect, SlotState initial = {}, bool pinned_last = false,
             std::uint16_t slot_id = kAutoId);

    bool prepare(const dsp::StreamSpec& spec, dsp::Arena& arena) override;
    void process(dsp::Block& block) noexcept override;
    void set_param(dsp::ParamId id, double value) noexcept override;
    void reset() noexcept override;
    std::uint32_t tail_samples() const override;
    dsp::EffectInfo info() const override;
    // For every slot that is bypassed here while the slot with the same id and effect is still
    // sounding in the playing rack: its bypass, so that the tail outlives the swap.
    void unfinished_changes(const dsp::Effect& playing, std::vector<dsp::PastChange>& out) const override;

    // Control thread. Valid after prepare(). `slot` is the position in the chain.
    std::size_t size() const noexcept { return slots_.size(); }
    std::size_t position_of(std::size_t slot_id) const noexcept; // size() if there is none
    dsp::Effect& effect(std::size_t slot) noexcept { return *slots_[slot]->effect; }
    SlotCost cost(std::size_t slot) const noexcept;
    bool running(std::size_t slot) const noexcept; // effect still being processed (on, or tail)

    // Measures CPU per slot with a steady clock (on by default). Tests turn it off. A slot that
    // has stopped costs 0.
    void set_metering(bool on) noexcept { metering_ = on; }

private:
    struct Slot {
        std::unique_ptr<dsp::Effect> effect;
        SlotState state;
        bool pinned_last = false;
        std::uint16_t id = kAutoId;
        std::uint32_t latency = 0;
        std::uint32_t tail = 0;    // effect's tail_samples(), cached in prepare()
        dsp::LinearSmoother gain;  // input gain g
        dsp::LinearSmoother wet;   // wet amount w
        bool active = false;       // effect processed this block
        bool needs_reset = false;
        bool tail_started = false; // bypassed, input faded out, tail counting down
        double* delay = nullptr;   // dry delay lines, channels x latency
        double* gdelay = nullptr;  // input-gain history (latency), so the dry gain matches the wet path
        std::uint32_t delay_len = 0;
        std::uint32_t delay_pos = 0;
        std::atomic<double> avg_us{0.0};
        std::atomic<double> peak_us{0.0};
        std::atomic<bool> running{false};
        // When it was switched on and then bypassed, in frames_. off_at = kNotYet while it is on.
        std::atomic<std::uint64_t> on_since{0};
        std::atomic<std::uint64_t> off_at{0};
    };

    std::size_t id_of(std::size_t slot) const noexcept { return slots_[slot]->id == kAutoId ? slot : slots_[slot]->id; }
    void mark_start() noexcept;
    static bool wants_to_run(const Slot& s) noexcept;
    void process_slot(Slot& s, dsp::Block& block) noexcept;
    void process_slot_chunk(Slot& s, dsp::Block& block) noexcept;

    std::vector<std::unique_ptr<Slot>> slots_;
    dsp::StreamSpec spec_{};
    double* dry_ = nullptr;    // channels x max_block_frames
    double* wet_ = nullptr;    // channels x max_block_frames (effect input/output)
    double* g_ = nullptr;      // per-frame input gain for the current block
    double* w_ = nullptr;      // per-frame wet amount for the current block
    std::uint32_t latency_ = 0;
    std::uint64_t frames_ = 0; // processed since the last reset()
    const void* thread_ = nullptr; // that called process() last, see this_thread()
    bool metering_ = true;
    bool ready_ = false; // prepare() succeeded
};

} // namespace res::fx
