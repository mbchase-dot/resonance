#include "res/dsp/graph.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

#include "res/dsp/denormals.hpp"

namespace res::dsp {

namespace {
// Warm-up measurement (see graph.hpp). The history is a sweep at +6 dBFS that ends in the bass,
// where memory is longest. The test signal is noise 20 dB below full scale: quiet enough not to
// push a limiter again, loud enough to show a gain that has not recovered. A difference of
// -110 dBFS on it is a gain error of -90 dB; the rest is margin for resonances the sweep does
// not fully excite.
constexpr double kHistorySeconds = 1.0;
constexpr double kHistoryLevel = 2.0;
constexpr double kTestLevel = 0.1;
constexpr double kSettled = 3.1622776601683795e-6; // -110 dBFS
constexpr double kFirstWindowSeconds = 1.6;
constexpr double kMinFallbackSeconds = 1.0;
constexpr std::uint32_t kMaxComparePoints = 1 << 16; // per channel

std::uint32_t to_frames(double seconds, double sample_rate) noexcept {
    const double f = seconds * sample_rate;
    if (!(f > 0.0)) return 0;
    return f < 4.0e9 ? static_cast<std::uint32_t>(std::llround(f)) : std::numeric_limits<std::uint32_t>::max();
}

class NoiseSource { // xorshift64*, the same sequence on every run
public:
    double next() noexcept { // [-1, 1)
        s_ ^= s_ >> 12;
        s_ ^= s_ << 25;
        s_ ^= s_ >> 27;
        return static_cast<double>((s_ * 0x2545F4914F6CDD1Dull) >> 11) * 0x1p-52 - 1.0;
    }

private:
    std::uint64_t s_ = 0x9E3779B97F4A7C15ull;
};

// Runs a graph offline, block by block, on generated input.
class OfflineRunner {
public:
    explicit OfflineRunner(Graph& g)
        : graph_(g), ch_(g.spec().channels), block_(std::min<std::uint32_t>(g.spec().max_block_frames, 1024)),
          data_(static_cast<std::size_t>(ch_) * block_) {
        for (std::uint32_t c = 0; c < ch_; ++c) ptrs_[c] = data_.data() + static_cast<std::size_t>(c) * block_;
    }

    void reset() noexcept {
        for (std::size_t i = 0; i < graph_.size(); ++i) graph_.at(i).reset();
    }

    // Loud sweep from the top of the band down to 10 Hz. Channels differ, so mid and side both
    // carry signal.
    void play_history() {
        const double fs = graph_.spec().sample_rate;
        const std::uint32_t frames = std::max<std::uint32_t>(1, to_frames(kHistorySeconds, fs));
        double f = std::min(20000.0, 0.45 * fs) / fs;
        const double ratio = std::pow(10.0 / fs / f, 1.0 / frames);
        double phase = 0.0;
        run(frames, [&](std::uint32_t, double* const* x, std::uint32_t i) {
            const double s = kHistoryLevel * std::sin(2.0 * std::numbers::pi * phase);
            for (std::uint32_t c = 0; c < ch_; ++c) x[c][i] = c % 2 == 0 ? s : -0.5 * s;
            phase += f;
            phase -= std::floor(phase);
            f *= ratio;
        }, [](std::uint32_t, double* const*, std::uint32_t) {});
    }

    // Quiet noise; out(frame, channels, index) sees every output frame.
    template <typename Out>
    void play_test(std::uint32_t frames, Out out) {
        NoiseSource noise;
        run(frames, [&](std::uint32_t, double* const* x, std::uint32_t i) {
            for (std::uint32_t c = 0; c < ch_; ++c) x[c][i] = kTestLevel * noise.next();
        }, out);
    }

private:
    template <typename In, typename Out>
    void run(std::uint32_t frames, In in, Out out) {
        for (std::uint32_t t = 0; t < frames;) {
            const std::uint32_t n = std::min(block_, frames - t);
            for (std::uint32_t i = 0; i < n; ++i) in(t + i, ptrs_.data(), i);
            Block b(ptrs_.data(), ch_, n);
            graph_.process(b);
            for (std::uint32_t i = 0; i < n; ++i) out(t + i, ptrs_.data(), i);
            t += n;
        }
    }

    Graph& graph_;
    std::uint32_t ch_;
    std::uint32_t block_;
    std::vector<double> data_;
    std::array<double*, kMaxChannels> ptrs_{};
};
} // namespace

void Graph::add(std::unique_ptr<Effect> e, std::uint32_t target) {
    targets_.push_back(target == kAutoTarget ? static_cast<std::uint32_t>(effects_.size()) : target);
    effects_.push_back(std::move(e));
}

bool Graph::prepare(const StreamSpec& spec, std::size_t arena_bytes) {
    prepared_ = false;
    warmup_known_ = false;
    if (!is_supported(spec)) return false;
    for (std::size_t i = 0; i < targets_.size(); ++i)
        if (std::find(targets_.begin(), targets_.begin() + static_cast<std::ptrdiff_t>(i), targets_[i]) !=
            targets_.begin() + static_cast<std::ptrdiff_t>(i))
            return false;

    spec_ = spec;
    arena_ = std::make_unique<Arena>(arena_bytes);
    latency_ = 0;
    std::uint64_t tail = 0;
    for (auto& e : effects_) {
        if (!e || !e->prepare(spec, *arena_)) return false;
        latency_ += e->info().latency_frames;
        tail += e->tail_samples();
    }
    // Used when the warm-up is not, or can't be, measured.
    const std::uint64_t reported = std::max<std::uint64_t>(tail + latency_, to_frames(kMinFallbackSeconds, spec.sample_rate));
    warmup_ = static_cast<std::uint32_t>(std::min<std::uint64_t>(reported, std::numeric_limits<std::uint32_t>::max()));
    prepared_ = true;
    return true;
}

bool Graph::set_param(std::uint32_t target, ParamId id, double value) noexcept {
    for (std::size_t i = 0; i < targets_.size(); ++i) {
        if (targets_[i] != target) continue;
        effects_[i]->set_param(id, value);
        return true;
    }
    return false;
}

void Graph::measure_warmup(std::uint32_t max_frames) {
    if (!prepared_) return;
    const std::uint32_t fallback = std::min(warmup_, max_frames);
    if (max_frames == 0) {
        set_warmup_frames(0);
        return;
    }
    const ScopedFlushDenormals flush; // the same arithmetic as on the real-time thread
    OfflineRunner runner(*this);

    // Start with a window that covers what the effects report (warmup_ holds that), and widen it
    // while the difference is still there at the end.
    std::uint32_t window = std::min(max_frames, std::max(warmup_, to_frames(kFirstWindowSeconds, spec_.sample_rate)));
    std::vector<double> hot;
    for (;;) {
        // Compare every stride-th frame, to bound the memory on long windows.
        const std::uint32_t stride = (window / kMaxComparePoints) | 1u;
        const std::uint32_t ch = spec_.channels;
        hot.assign(static_cast<std::size_t>(window / stride + 1) * ch, 0.0);
        runner.reset();
        runner.play_history();
        runner.play_test(window, [&](std::uint32_t t, double* const* y, std::uint32_t i) {
            if (t % stride != 0) return;
            for (std::uint32_t c = 0; c < ch; ++c) hot[static_cast<std::size_t>(t / stride) * ch + c] = y[c][i];
        });

        std::uint32_t settled = 0;       // first compared frame after the last difference
        double early = 0.0, late = 0.0;  // peak difference in the first half and the last tenth
        runner.reset();
        runner.play_test(window, [&](std::uint32_t t, double* const* y, std::uint32_t i) {
            if (t % stride != 0) return;
            for (std::uint32_t c = 0; c < ch; ++c) {
                const double d = std::abs(y[c][i] - hot[static_cast<std::size_t>(t / stride) * ch + c]);
                if (!(d <= kSettled)) settled = t + stride; // also when d is NaN
                if (t < window / 2) early = std::max(early, d);
                if (t >= window - window / 10) late = std::max(late, d);
            }
        });
        runner.reset();

        if (settled < window - window / 10) {
            set_warmup_frames(settled);
            return;
        }
        if (window == max_frames) {
            const bool settling = late < 0.1 * early; // long memory, as opposed to never matching
            set_warmup_frames(settling ? max_frames : fallback);
            return;
        }
        window = window < max_frames / 5 * 2 ? window / 2 * 5 : max_frames;
    }
}

GraphHost::GraphHost(const StreamSpec& spec, double crossfade_ms, double max_warmup_ms)
    : spec_(spec), valid_(is_supported(spec)) {
    if (!valid_) return;
    max_warmup_ = to_frames(max_warmup_ms / 1000.0, spec.sample_rate);
    fade_len_ = std::max<std::uint32_t>(1, to_frames(crossfade_ms / 1000.0, spec.sample_rate));
    scratch_.resize(static_cast<std::size_t>(spec.channels) * spec.max_block_frames);
    scratch_ptrs_.resize(spec.channels);
    for (std::uint32_t c = 0; c < spec.channels; ++c)
        scratch_ptrs_[c] = scratch_.data() + static_cast<std::size_t>(c) * spec.max_block_frames;
}

GraphHost::~GraphHost() {
    // Only safe once the real-time thread has stopped calling process().
    collect();
    delete pending_.exchange(nullptr);
    delete queued_;
    delete next_;
    delete current_;
}

bool GraphHost::accepts(const Graph& g) const noexcept {
    return valid_ && g.prepared() && g.spec().sample_rate == spec_.sample_rate && g.spec().channels == spec_.channels &&
           g.spec().max_block_frames >= spec_.max_block_frames;
}

bool GraphHost::submit(std::unique_ptr<Graph>& g) {
    if (!g || !accepts(*g)) return false;
    // Only this thread ever fills pending_, so once it is empty it stays empty.
    if (pending_.load(std::memory_order_acquire) || alive_ >= kMaxGraphs) return false;
    // Before the first block there is nothing to swap from, so no warm-up to measure. If audio
    // starts in this very moment, the graph falls back to what its effects report.
    if (started_.load(std::memory_order_relaxed) && !g->warmup_known()) g->measure_warmup(max_warmup_);
    ++alive_;
    pending_.store(g.release(), std::memory_order_release);
    return true;
}

int GraphHost::collect() {
    int n = 0;
    Graph* g = nullptr;
    while (retired_.pop(g)) {
        delete g;
        ++n;
    }
    alive_ -= static_cast<std::uint32_t>(n);
    return n;
}

void GraphHost::retire(Graph* g) noexcept {
    // Never full: submit() allows no more graphs than the queue can hold.
    if (g) retired_.push(g);
}

// Block start: takes parameter records and a new graph from the control thread.
void GraphHost::receive() noexcept {
    // Records first, then the graph, then apply. A record sent after a submit() is then never
    // seen without the graph, so the graph can't miss it.
    std::array<ParamChange, kMaxParamsPerBlock> changes;
    std::uint32_t count = 0;
    while (count < kMaxParamsPerBlock && params_.pop(changes[count])) ++count;

    if (Graph* g = pending_.exchange(nullptr, std::memory_order_acq_rel)) {
        retire(queued_); // never ran: the newest wins
        queued_ = g;
    }
    advance();

    for (std::uint32_t i = 0; i < count; ++i)
        for (Graph* g : {current_, next_, queued_})
            if (g) g->set_param(changes[i].target, changes[i].param, changes[i].value);
}

// Starts the queued graph's warm-up if it may start now.
void GraphHost::advance() noexcept {
    if (!queued_) return;
    if (!started_.load(std::memory_order_relaxed)) { // nothing heard yet: no swap needed
        retire(current_);
        current_ = queued_;
        queued_ = nullptr;
        return;
    }
    const Phase phase = phase_.load(std::memory_order_relaxed);
    if (phase == Phase::Fade || (phase == Phase::WarmUp && waited_ >= max_warmup_)) return;
    if (phase == Phase::Idle) waited_ = 0;
    retire(next_); // replaced during its warm-up, before any of it was heard
    next_ = queued_;
    queued_ = nullptr;
    warmup_left_ = std::min(next_->warmup_frames(), max_warmup_);
    phase_.store(Phase::WarmUp, std::memory_order_relaxed);
}

void GraphHost::process(Block& block) noexcept {
    const ScopedFlushDenormals flush;
    receive();
    if (!valid_ || block.channel_count() > spec_.channels || block.frames() == 0) return;
    for_each_chunk(block, spec_.max_block_frames, [this](Block& b) { process_chunk(b); });
    started_.store(true, std::memory_order_relaxed);
}

void GraphHost::process_chunk(Block& block) noexcept {
    Phase phase = phase_.load(std::memory_order_relaxed);
    if (phase == Phase::Idle) {
        if (current_) current_->process(block);
        return;
    }
    if (phase == Phase::WarmUp && warmup_left_ == 0) {
        phase = Phase::Fade;
        phase_.store(phase, std::memory_order_relaxed);
        fade_pos_ = 0;
    }

    // The new graph runs on a copy of the input; the old one in place, exactly as without a swap.
    const std::uint32_t frames = block.frames();
    const std::uint32_t chans = block.channel_count();
    for (std::uint32_t c = 0; c < chans; ++c) std::copy_n(block.channel(c).data(), frames, scratch_ptrs_[c]);
    Block fresh(scratch_ptrs_.data(), chans, frames);
    if (current_) current_->process(block);
    next_->process(fresh);

    if (phase == Phase::WarmUp) {
        warmup_left_ -= std::min(warmup_left_, frames);
        waited_ += std::min(frames, std::numeric_limits<std::uint32_t>::max() - waited_);
        return;
    }
    for (std::uint32_t c = 0; c < chans; ++c) {
        double* y = block.channel(c).data();
        const double* x = scratch_ptrs_[c];
        for (std::uint32_t i = 0; i < frames; ++i) {
            const std::uint32_t pos = fade_pos_ + i;
            y[i] = pos < fade_len_ ? y[i] + static_cast<double>(pos) / fade_len_ * (x[i] - y[i]) : x[i];
        }
    }
    fade_pos_ += frames;
    if (fade_pos_ >= fade_len_) {
        retire(current_);
        current_ = next_;
        next_ = nullptr;
        phase_.store(Phase::Idle, std::memory_order_relaxed);
        advance(); // a graph that arrived during the crossfade
    }
}

} // namespace res::dsp
