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
//      transient would be heard through the crossfade. It must first run on the audio that came
//      before, with its output thrown away. The host keeps the recent input, so nobody has to
//      wait for that: submit() runs the new graph over it on the control thread, many times
//      faster than real time, while the old graph plays on, bit-identical to no swap.
//   2. Catch-up. The few blocks that arrive between the end of submit() and the pick-up are run
//      by the real-time thread, at most one extra block per block.
//   3. Crossfade, linear, crossfade_ms (default 20). Linear and not equal-power, because old and
//      new are usually the same music: two identical outputs then sum to exactly that output.
//   4. The old graph is returned for deletion.
//   If no graph is loaded, "old" is the untouched input. The first graph starts at once, with no
//   swap, if it is submitted before the first process().
//
// How long the warm-up is. Long enough that a cold copy and one that has been running for ever
// give the same output. Effects do not report that (an EQ rings for seconds at high Q and says
// tail_samples() = 0; a limiter remembers a peak for its whole release), so submit() measures it:
// a loud chirp, then noise that repeats every 50 ms, until the output repeats too, to within
// -125 dBFS. This covers linear and level-dependent effects alike. Typical: 0 for a gain, 0.1 to
// 0.3 s for a few EQ bands, 1.2 s for a limiter or a 31-band EQ, twice the RT60 for a reverb.
// set_warmup_frames() skips the measurement.
//   - Cap: max_warmup_ms, default 10 s (the longest impulse response the rack accepts). Of a
//     longer memory, the part older than 10 s is missing after the swap. For a peak band with Q
//     and gain g dB (0 or more) this matters below Q * 10^(g / 40) * (80 + g) / 273 Hz: a steady
//     full-scale tone on the resonance then leaves up to g - 273 * freq / (Q * 10^(g / 40)) dBFS,
//     which is above -80. So Q 10 is clean from 23 Hz up at any gain; Q 40 from 27 Hz up at
//     +12 dB and from 91 Hz up at +30 dB; 20 Hz, Q 40, +30 dB is not (+6 dBFS without a limiter).
//     A larger max_warmup_ms moves the limit in proportion.
//   - A graph that never forgets its past (an LFO whose phase depends on when it started) can't
//     match and gains nothing from waiting: it gets its latency + tail, at least 1 s.
//
// What delays a change. In the normal case it is heard one block after submit() returns. From the
// start of building the graph that is 15 to 40 ms for an EQ, a limiter and short effects in 48 kHz
// stereo, 70 ms with a 2 s reverb, 0.2 s with a 5 s reverb, and 0.1 to 0.2 s for the EQ and
// limiter in 7.1 or at 192 kHz (measured on a shared x86-64 virtual machine). Otherwise:
//   - The stream is younger than the warm-up: no delay. The new graph gets all the input there
//     ever was, which is what the old one got.
//   - The history is shorter than the warm-up (memory is capped, see kMaxHistoryBytes, so this
//     takes a long memory together with many channels and a high rate): the new graph runs over
//     what there is, and the rest of the warm-up is live: it runs next to the old graph, in real
//     time, until it has seen enough audio.
//   - The control thread is too slow for the whole warm-up within kSubmitBudgetMs: the same. It
//     runs over the most recent part it has time for, and the rest is live. If even the
//     measurement does not fit, the warm-up is latency + tail, at least 2 s.
//   - The control thread is held up so long that the graph arrives more than kMaxCatchUpMs
//     behind, or the input it was reading was overwritten: the whole warm-up is live.
//   In all these cases the swap is as clean, only later. Live warm-up is also all there is if the
//   host was made with max_history_bytes = 0.
//
// A further swap. A graph still in its warm-up has not been heard, so the newest one replaces it,
// until the first change has waited as long as its own warm-up needed: a stream of swaps can't
// keep it from being heard. During the crossfade the newest graph waits for the end of it.
//
// CPU. Old and new graph both run during warm-up and crossfade, and during catch-up the new one
// runs at up to twice real time: three times the normal cost at most, normally for one or two
// blocks. submit() works for at most about kSubmitBudgetMs on the control thread, so it can be
// called from the thread that keeps a heartbeat.
//
// Parameters (rule 3). send_param() writes to a wait-free ring; process() takes at most
// kMaxParamsPerBlock records from it at block start, in order, for the graph that is heard. The
// host also logs each record with its place in the audio, and every other graph gets it from
// there, at the same frame, however far behind it is. Two rules follow:
//   - A graph gets every record sent after the Graph object was created, whether it was being
//     built, measured or warmed up at the time, and none sent before. So create the Graph first,
//     then read the settings it is built from: nothing that changes later is lost, and an old
//     record can't undo a setting the graph was built with. This holds for up to kParamLog
//     records between creation and submit(); of more, the oldest are missing.
//   - Records find an effect by its target key, not its position: give an effect the same key in
//     the old and the new graph and a reorder can't misroute a record. A graph that has no such
//     effect ignores the record.
// A swap sounds as if the new graph's settings had always applied, with one exception: an effect
// that was bypassed and is still ringing out goes on ringing (Effect::unfinished_changes()), as far
// back as the history goes and if the warm-up is not live.
//
// Different latency. The outputs are then the same audio shifted in time. The jump can't be
// avoided (padding the shorter one would only move it to later), only hidden: the crossfade keeps
// the output continuous, but a tone can dip while both are mixed.
//
// Threads: one control thread (submit, collect), one real-time thread (process), and one thread
// that calls send_param (normally the control thread; it may be the real-time thread).

#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <type_traits>
#include <vector>

#include "res/dsp/arena.hpp"
#include "res/dsp/effect.hpp"
#include "res/dsp/history_ring.hpp"
#include "res/dsp/spsc_ring.hpp"
#include "res/dsp/stream.hpp"

namespace res::dsp {

class Graph {
public:
    static constexpr std::uint32_t kAutoTarget = 0xFFFFFFFFu;
    using Clock = std::chrono::steady_clock;

    // Parameter records sent from now on reach this graph (see the top of this file).
    Graph() noexcept;

    // Control thread. Takes ownership; call prepare() once all effects are added. `target` is
    // the key parameter records use to find this effect; by default its position (0, 1, 2...).
    void add(std::unique_ptr<Effect> e, std::uint32_t target = kAutoTarget);

    // Control thread. False if the stream is unsupported, two effects share a target key, or an
    // effect refuses. A graph that is not prepared passes audio through untouched.
    bool prepare(const StreamSpec& spec, std::size_t arena_bytes = 1 << 20);
    bool prepared() const noexcept { return prepared_; }

    // Whoever owns the graph: the control thread before submit(), then the real-time thread.
    // set_param() is false if there is no effect with this target key.
    bool set_param(std::uint32_t target, ParamId id, double value) noexcept;
    void reset() noexcept;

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
    // the top of this file. submit() measures it unless it was measured or set before. Processes
    // about 2 s of audio, or a little more than the warm-up if that is longer, then resets the
    // graph; parameter ramps still running from before finish during this. Gives up at the
    // deadline: warmup_known() then stays false.
    void measure_warmup(std::uint32_t max_frames, Clock::time_point deadline = Clock::time_point::max());
    void set_warmup_frames(std::uint32_t frames) noexcept { warmup_ = frames; warmup_known_ = true; }
    std::uint32_t warmup_frames() const noexcept { return warmup_; }
    bool warmup_known() const noexcept { return warmup_known_; }

private:
    friend class GraphHost;
    static constexpr std::uint64_t kNever = std::numeric_limits<std::uint64_t>::max();

    std::vector<std::unique_ptr<Effect>> effects_;
    std::vector<std::uint32_t> targets_; // one per effect
    std::unique_ptr<Arena> arena_;
    StreamSpec spec_{};
    std::uint32_t latency_ = 0;
    std::uint32_t reported_ = 0; // latency + tail
    std::uint32_t warmup_ = 0;
    bool warmup_known_ = false;
    bool prepared_ = false;

    // Where the graph is on its host's time line (frames since audio started). Belongs to the
    // thread that owns the graph.
    std::uint64_t born_;              // stamp: the graph gets the parameter records after it
    std::uint64_t position_ = kNever; // next frame it will process; kNever = has not begun
    std::uint64_t origin_ = 0;        // the frame its effects count from
    std::uint64_t ready_at_ = 0;      // may be heard from this frame on
    std::uint64_t record_ = 0;        // next entry of the parameter log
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
    static constexpr std::uint32_t kParamLog = 4096;
    static constexpr std::size_t kMaxGraphs = 16; // alive at once, uncollected ones included
    static constexpr double kSubmitBudgetMs = 400.0;
    static constexpr double kMaxCatchUpMs = 100.0;
    // The input history holds max_warmup_ms and a little more, as 32-bit floats, up to this size.
    // At the default 10 s that is 4 MB for 48 kHz stereo; the cap leaves 8.2 s for 7.1 at 48 kHz
    // and 2 s at 192 kHz.
    static constexpr std::size_t kMaxHistoryBytes = 12u << 20;

    // Control thread. Buffers for swaps are sized for spec.max_block_frames.
    explicit GraphHost(const StreamSpec& spec, double crossfade_ms = 20.0, double max_warmup_ms = 10000.0,
                       std::size_t max_history_bytes = kMaxHistoryBytes);
    ~GraphHost();
    GraphHost(const GraphHost&) = delete;
    GraphHost& operator=(const GraphHost&) = delete;

    // False if the stream is unsupported (0 or more than kMaxChannels channels, for example).
    // Such a host accepts no graph and passes audio through untouched.
    bool valid() const noexcept { return valid_; }

    // Whether this host can ever run g: prepared, same rate and channels, large enough blocks.
    bool accepts(const Graph& g) const noexcept;

    // Control thread. Measures g and warms it up (see the top of this file), then hands it to the
    // real-time thread. Takes up to about kSubmitBudgetMs. Returns false at once (and keeps
    // ownership with the caller) if a previous graph has not been picked up yet, or kMaxGraphs
    // are waiting for collect(): try again on the next control tick. Also false if !accepts(*g),
    // which trying again won't change.
    bool submit(std::unique_ptr<Graph>& g);

    // Control thread. Another limit on how long submit() works.
    void set_submit_budget_ms(double ms) noexcept { budget_ms_ = ms; }

    // Control thread. Deletes graphs the real-time thread has finished with. Returns how many.
    int collect();

    // One producer thread. Never blocks; returns false if the queue is full (try again later).
    bool send_param(const ParamChange& change) noexcept;

    // Real-time thread. Blocks longer than max_block_frames are processed in pieces. A block with
    // more channels than the host was built for passes through untouched.
    void process(Block& block) noexcept;

    // Any thread. True from the block that picks up a new graph until it plays alone;
    // warming_up() only while nothing of it is heard yet (never, if it arrives ready).
    bool crossfading() const noexcept { return phase_.load(std::memory_order_relaxed) != Phase::Idle; }
    bool warming_up() const noexcept { return phase_.load(std::memory_order_relaxed) == Phase::WarmUp; }

    // Size of the input history. 0 = none, every warm-up is live.
    std::uint32_t history_frames() const noexcept { return history_.capacity(); }
    std::size_t history_bytes() const noexcept { return history_.bytes(); }

private:
    enum class Phase : std::uint8_t { Idle, WarmUp, Fade };
    struct StampedChange {
        ParamChange change;
        std::uint64_t stamp;
    };
    struct Setting { // of an effect parameter, from a frame of the time line on
        std::uint64_t position;
        std::uint32_t target;
        ParamId param;
        double value;
    };

    // Control thread.
    void warm_up(Graph& g);
    std::vector<Setting> settings_to_repeat(const Graph& g, std::uint64_t now) const;

    // Either thread, on a graph it owns.
    ParamChange logged_change(std::uint64_t entry, std::uint64_t& position, std::uint64_t& stamp) const noexcept;
    std::uint64_t apply_log(Graph& g) noexcept;
    bool replay(Graph& g, std::uint64_t to, double* const* buffers, std::uint32_t max_frames) noexcept;
    std::uint32_t warmup_of(const Graph& g) const noexcept;

    // Real-time thread.
    void receive() noexcept;
    void advance() noexcept;
    void process_chunk(Block& block) noexcept;
    void remember(const Block& block) noexcept;
    bool too_far_behind(const Graph& g) const noexcept;
    void start_live(Graph& g) noexcept;
    void retire(Graph* g) noexcept;

    StreamSpec spec_;
    bool valid_;
    std::uint32_t max_warmup_ = 0;
    std::uint32_t max_catch_up_ = 0;
    double budget_ms_ = kSubmitBudgetMs; // control thread
    std::uint32_t alive_ = 0;            // control thread: submitted and not yet collected
    std::atomic<Graph*> pending_{nullptr};
    std::atomic<bool> started_{false}; // audio has been played

    // Written by the real-time thread, read by both.
    HistoryRing<float> history_;           // one lane per channel
    HistoryRing<std::uint64_t> log_;       // parameter records with their place in the audio
    std::atomic<Graph*> current_{nullptr}; // heard. Safe to look at: only the control thread deletes

    // Owned by the real-time thread.
    Graph* next_ = nullptr;   // warming up or fading in
    Graph* queued_ = nullptr; // waits for its turn
    std::atomic<Phase> phase_{Phase::Idle};
    std::uint64_t position_ = 0;      // frames remembered so far
    std::uint64_t replace_until_ = 0; // from this frame on, next_ is not replaced any more
    std::uint32_t fade_len_ = 0;
    std::uint32_t fade_pos_ = 0;
    std::vector<double> scratch_; // channels x max_block_frames
    std::vector<double*> scratch_ptrs_;

    SpscRing<StampedChange, kParamQueue> params_;
    SpscRing<Graph*, kMaxGraphs> retired_;
};

} // namespace res::dsp
