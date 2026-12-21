#pragma once
// Processing graph and its real-time host (DSP-4, architecture section 3 rules 3-4).
//
// A Graph is an ordered chain of effects, built and prepared on the control thread and never
// modified afterwards. To change the structure (add/remove/reorder effects, new HRTF, new IR),
// the control thread builds a whole new Graph and hands it to the GraphHost. The host swaps it
// in at the start of a block and crossfades old -> new, so structural changes never click.
// The old graph comes back through a wait-free queue and is deleted on the control thread:
// the real-time thread never allocates or frees.

#include <atomic>
#include <memory>
#include <vector>

#include "res/dsp/arena.hpp"
#include "res/dsp/effect.hpp"
#include "res/dsp/spsc_ring.hpp"
#include "res/dsp/stream.hpp"

namespace res::dsp {

class Graph {
public:
    // Control thread. Takes ownership; call prepare() once all effects are added.
    void add(std::unique_ptr<Effect> e) { effects_.push_back(std::move(e)); }
    bool prepare(const StreamSpec& spec, std::size_t arena_bytes = 1 << 20);

    // Real-time thread.
    void process(Block& block) noexcept {
        for (auto& e : effects_) e->process(block);
    }

    std::size_t size() const noexcept { return effects_.size(); }
    Effect& at(std::size_t i) noexcept { return *effects_[i]; }
    std::uint32_t latency_frames() const noexcept { return latency_; }
    const StreamSpec& spec() const noexcept { return spec_; }

private:
    std::vector<std::unique_ptr<Effect>> effects_;
    std::unique_ptr<Arena> arena_;
    StreamSpec spec_{};
    std::uint32_t latency_ = 0;
};

class GraphHost {
public:
    // Control thread. Scratch for crossfades is sized for spec.max_block_frames.
    explicit GraphHost(const StreamSpec& spec, double crossfade_ms = 20.0);
    ~GraphHost();
    GraphHost(const GraphHost&) = delete;
    GraphHost& operator=(const GraphHost&) = delete;

    // Control thread. Returns false (and keeps ownership with the caller) if a previous graph
    // has not been picked up yet; try again on the next control tick.
    bool submit(std::unique_ptr<Graph>& g);

    // Control thread. Deletes graphs the real-time thread has finished with. Returns how many.
    int collect();

    // Real-time thread.
    void process(Block& block) noexcept;

    bool crossfading() const noexcept { return fade_pos_ < fade_len_; }

private:
    StreamSpec spec_;
    std::atomic<Graph*> pending_{nullptr};
    Graph* current_ = nullptr; // rt-owned
    Graph* fading_out_ = nullptr;
    std::uint32_t fade_len_ = 0;
    std::uint32_t fade_pos_ = 0;
    std::vector<double> scratch_;           // channels x max_block_frames
    std::vector<double*> scratch_ptrs_;
    SpscRing<Graph*, 16> retired_;
};

} // namespace res::dsp
