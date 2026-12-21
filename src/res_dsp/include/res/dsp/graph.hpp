#pragma once
// Processing graph and its real-time host (DSP-4, architecture section 3 rules 2-5).
//
// A Graph is an ordered chain of effects, built and prepared on the control thread. To change
// the structure (add/remove/reorder effects, new HRTF, new IR), the control thread builds a
// whole new Graph and hands it to the GraphHost, which swaps it in without a click. The old
// graph comes back through a wait-free queue and is deleted on the control thread: the
// real-time thread never allocates or frees.
//
// How a swap works
//   1. Warm-up. A new graph starts with empty filters and delay lines, and its start-up
//      transient would be heard through the crossfade. So it first runs on a copy of the live
//      input with its output thrown away, while the old graph plays on, bit-identical to no swap.
//   2. Crossfade, linear, crossfade_ms (default 20). Linear and not equal-power, because old and
//      new are usually the same music: two identical outputs then sum to exactly that output.
//   3. The old graph is returned for deletion.
//   If no graph is loaded, "old" is the untouched input. The first graph starts at once, with no
//   swap, if it is submitted before the first process().
//
// How long the warm-up is. Long enough that a cold copy and one that has been running for ever
// give the same output. Effects do not report that (an EQ rings for seconds at high Q and says
// tail_samples() = 0; a limiter remembers a peak for its whole release), so it is measured:
// submit() runs the graph on the control thread (no other thread can see it yet), once after a
// loud sweep and once cold, on the same quiet noise, and takes the last frame where the two
// differ by more than -110 dBFS. This covers linear and level-dependent effects alike. Typical:
// 0 for a gain, about 1 s for a limiter or an EQ with bass bands, the length of the tail for a
// reverb.
//   - Cap: max_warmup_ms, default 10 s (the longest impulse response the rack accepts). With a
//     longer memory than that, the part of the tail older than 10 s is missing after the swap.
//   - A graph that never forgets its past (an LFO whose phase depends on when it started) can't
//     match and gains nothing from waiting: it gets its latency + tail, at least 1 s.
//   - Cost: submit() processes about 4 s of audio, up to about 35 s for a tail near the cap, then
//     resets the graph. Measured in a Release build at 48 kHz stereo: 2 ms for a gain, 50 ms for
//     a 31-band EQ and limiter; in proportion to channels and rate, so 1 s for 7.1 at 192 kHz.
//     Parameter ramps still running from set_param() calls after prepare() finish during this.
//     set_warmup_frames() skips it.
//   - The structural change is heard only after the warm-up. Parameter changes don't wait.
//
// CPU. Old and new graph both run during warm-up and crossfade: up to twice the normal cost.
//
// Different latency. The outputs are then the same audio shifted in time. The jump can't be
// avoided (padding the shorter one would only move it to later), only hidden: the crossfade keeps
// the output continuous, but a tone can dip while both are mixed.
//
// A further swap. During warm-up nothing of the new graph has been heard, so the newest graph
// replaces it and starts its own warm-up. Once a change has waited max_warmup_ms this stops, so
// a stream of swaps can't keep the first from ever being heard. During the crossfade the newest
// graph waits for the end of it.
//
// Parameters (rule 3). send_param() writes to a wait-free ring; process() takes at most
// kMaxParamsPerBlock records from it at block start, in order. Each record goes to the effect
// with that target key in EVERY graph the host holds (playing, warming up, waiting), so all end
// up with the value whatever the swap does. Keys, not positions: give an effect the same key in
// the old and the new graph and a reorder can't misroute a record. A graph that has no such
// effect ignores the record. The caller's part: a graph must hold the current values when it is
// submitted; a change made while the caller still owns it goes to Graph::set_param() as well.
//
// Threads: one control thread (submit, collect), one real-time thread (process), and one thread
// that calls send_param (normally the control thread; it may be the real-time thread).

#include <atomic>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <vector>

#include "res/dsp/arena.hpp"
#include "res/dsp/effect.hpp"
#include "res/dsp/spsc_ring.hpp"
#include "res/dsp/stream.hpp"

namespace res::dsp {

class Graph {
public:
    static constexpr std::uint32_t kAutoTarget = 0xFFFFFFFFu;

    // Control thread. Takes ownership; call prepare() once all effects are added. `target` is
    // the key parameter records use to find this effect; by default its position (0, 1, 2...).
    void add(std::unique_ptr<Effect> e, std::uint32_t target = kAutoTarget);

    // Control thread. False if the stream is unsupported, two effects share a target key, or an
    // effect refuses. A graph that is not prepared passes audio through untouched.
    bool prepare(const StreamSpec& spec, std::size_t arena_bytes = 1 << 20);
    bool prepared() const noexcept { return prepared_; }

    // Whoever owns the graph: the control thread before submit(), then the real-time thread.
    // False if there is no effect with this target key.
    bool set_param(std::uint32_t target, ParamId id, double value) noexcept;

    // Real-time thread.
    void process(Block& block) noexcept {
        if (!prepared_) return;
        for (auto& e : effects_) e->process(block);
    }

    std::size_t size() const noexcept { return effects_.size(); }
    Effect& at(std::size_t i) noexcept { return *effects_[i]; }
    std::uint32_t latency_frames() const noexcept { return latency_; }
    const StreamSpec& spec() const noexcept { return spec_; }

    // Control thread, after prepare(). Frames the graph must run before it may be heard; see
    // the top of this file. submit() measures it unless it was measured or set before.
    void measure_warmup(std::uint32_t max_frames);
    void set_warmup_frames(std::uint32_t frames) noexcept { warmup_ = frames; warmup_known_ = true; }
    std::uint32_t warmup_frames() const noexcept { return warmup_; }
    bool warmup_known() const noexcept { return warmup_known_; }

private:
    std::vector<std::unique_ptr<Effect>> effects_;
    std::vector<std::uint32_t> targets_; // one per effect
    std::unique_ptr<Arena> arena_;
    StreamSpec spec_{};
    std::uint32_t latency_ = 0;
    std::uint32_t warmup_ = 0;
    bool warmup_known_ = false;
    bool prepared_ = false;
};

// One parameter change: `target` is the key given to Graph::add().
struct ParamChange {
    std::uint32_t target;
    ParamId param;
    double value;
};
static_assert(std::is_trivially_copyable_v<ParamChange>);

class GraphHost {
public:
    static constexpr std::uint32_t kMaxParamsPerBlock = 64;
    static constexpr std::size_t kParamQueue = 1024;
    static constexpr std::size_t kMaxGraphs = 16; // alive at once, uncollected ones included

    // Control thread. Scratch for swaps is sized for spec.max_block_frames.
    explicit GraphHost(const StreamSpec& spec, double crossfade_ms = 20.0, double max_warmup_ms = 10000.0);
    ~GraphHost();
    GraphHost(const GraphHost&) = delete;
    GraphHost& operator=(const GraphHost&) = delete;

    // False if the stream is unsupported (0 or more than kMaxChannels channels, for example).
    // Such a host accepts no graph and passes audio through untouched.
    bool valid() const noexcept { return valid_; }

    // Whether this host can ever run g: prepared, same rate and channels, large enough blocks.
    bool accepts(const Graph& g) const noexcept;

    // Control thread. Returns false (and keeps ownership with the caller) if a previous graph
    // has not been picked up yet, or kMaxGraphs are waiting for collect(): try again on the next
    // control tick. Also false if !accepts(*g), which trying again won't change.
    bool submit(std::unique_ptr<Graph>& g);

    // Control thread. Deletes graphs the real-time thread has finished with. Returns how many.
    int collect();

    // One producer thread. Never blocks; returns false if the queue is full (try again later).
    bool send_param(const ParamChange& change) noexcept { return params_.push(change); }

    // Real-time thread. Blocks longer than max_block_frames are processed in pieces. A block with
    // more channels than the host was built for passes through untouched.
    void process(Block& block) noexcept;

    // Any thread. True from the block that picks up a new graph until it plays alone (warm-up
    // included); warming_up() only while nothing of it is heard yet.
    bool crossfading() const noexcept { return phase_.load(std::memory_order_relaxed) != Phase::Idle; }
    bool warming_up() const noexcept { return phase_.load(std::memory_order_relaxed) == Phase::WarmUp; }

private:
    enum class Phase : std::uint8_t { Idle, WarmUp, Fade };

    void receive() noexcept;
    void advance() noexcept;
    void process_chunk(Block& block) noexcept;
    void retire(Graph* g) noexcept;

    StreamSpec spec_;
    bool valid_;
    std::uint32_t max_warmup_ = 0;
    std::uint32_t alive_ = 0; // control thread: submitted and not yet collected
    std::atomic<Graph*> pending_{nullptr};
    std::atomic<bool> started_{false}; // audio has been played

    // Owned by the real-time thread.
    Graph* current_ = nullptr; // heard
    Graph* next_ = nullptr;    // warming up or fading in
    Graph* queued_ = nullptr;  // waits for its turn
    std::atomic<Phase> phase_{Phase::Idle};
    std::uint32_t warmup_left_ = 0;
    std::uint32_t waited_ = 0; // frames since the first swap that has not been heard yet
    std::uint32_t fade_len_ = 0;
    std::uint32_t fade_pos_ = 0;
    std::vector<double> scratch_; // channels x max_block_frames
    std::vector<double*> scratch_ptrs_;

    SpscRing<ParamChange, kParamQueue> params_;
    SpscRing<Graph*, kMaxGraphs> retired_;
};

} // namespace res::dsp
