#include "res/dsp/graph.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>

#include "res/dsp/denormals.hpp"

namespace res::dsp {

namespace {
// Numbers parameter records and new graphs in the order they come into being, so that a graph can
// tell which records are newer than itself. One counter for all hosts, because a graph does not
// know its host yet when it is created.
constinit std::atomic<std::uint64_t> g_stamp{0};
std::uint64_t next_stamp() noexcept { return g_stamp.fetch_add(1, std::memory_order_relaxed) + 1; }

// Warm-up measurement (see graph.hpp). The history is a chirp at +6 dBFS that passes every
// frequency f 1/f seconds before it ends, so whatever rings has just been excited, one period
// ago, when the test begins. The test signal is noise 20 dB below full scale: quiet enough not to
// push a limiter again, loud enough to show a gain that has not recovered. The threshold of -125
// dBFS leaves 45 dB below the audible limit (-80 dBFS), because a steady full-scale tone excites a
// very narrow resonance up to 30 dB more than the chirp does.
constexpr double kChirpSeconds = 0.2; // so it starts at 5 Hz
constexpr double kChirpLevel = 2.0;
constexpr double kTestLevel = 0.1;
constexpr double kTestPeriodSeconds = 0.05;
constexpr double kSettled = 5.6234132519034905e-7; // -125 dBFS
constexpr double kMinWindowSeconds = 1.6;          // finds a delay of this length that nobody reports
constexpr double kForgetsSeconds = 4.0;            // by now there must be some progress
constexpr double kMinFallbackSeconds = 1.0;
constexpr double kUnmeasuredSeconds = 2.0;
constexpr std::uint32_t kMaxComparePoints = 1 << 16; // per channel

// Warm-up on the control thread.
constexpr std::uint32_t kStep = 2048; // frames between two looks at the clock
constexpr double kPaceKnownMs = 25.0; // time after which its speed is known well enough to plan with
constexpr double kPaceReserve = 0.9;  // share of the remaining time that is planned for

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

// Channel buffers for running a graph on the control thread.
class Buffers {
public:
    Buffers(std::uint32_t channels, std::uint32_t frames)
        : frames_(frames), data_(static_cast<std::size_t>(channels) * frames) {
        for (std::uint32_t c = 0; c < channels; ++c) ptrs_[c] = data_.data() + static_cast<std::size_t>(c) * frames;
    }
    double* const* channels() const noexcept { return ptrs_.data(); }
    std::uint32_t frames() const noexcept { return frames_; }

private:
    std::uint32_t frames_;
    std::vector<double> data_;
    std::array<double*, kMaxChannels> ptrs_{};
};
} // namespace

Graph::Graph() noexcept : born_(next_stamp()) {}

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
    reported_ = static_cast<std::uint32_t>(std::min<std::uint64_t>(tail + latency_, std::numeric_limits<std::uint32_t>::max()));
    warmup_ = std::max(reported_, to_frames(kUnmeasuredSeconds, spec.sample_rate));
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

void Graph::reset() noexcept {
    for (auto& e : effects_) e->reset();
}

void Graph::measure_warmup(std::uint32_t max_frames, Clock::time_point deadline) {
    if (!prepared_) return;
    if (max_frames == 0) {
        set_warmup_frames(0);
        return;
    }
    const ScopedFlushDenormals flush; // the same arithmetic as on the real-time thread
    const double fs = spec_.sample_rate;
    const std::uint32_t ch = spec_.channels;
    const Buffers buf(ch, std::min<std::uint32_t>(spec_.max_block_frames, 1024));
    double* const* x = buf.channels();

    // Runs `frames` frames; in(i, t) writes input frame t to index i, out(i, t) reads the output.
    // False once the deadline has passed.
    const auto run = [&](std::uint32_t frames, auto in, auto out) {
        for (std::uint32_t t = 0; t < frames;) {
            const std::uint32_t n = std::min(buf.frames(), frames - t);
            for (std::uint32_t i = 0; i < n; ++i) in(i, t + i);
            Block b(x, ch, n);
            process(b);
            for (std::uint32_t i = 0; i < n; ++i) out(i, t + i);
            t += n;
            if (deadline != Clock::time_point::max() && Clock::now() >= deadline) return false;
        }
        return true;
    };

    // Channels differ, so mid and side both carry signal.
    const auto begin = Clock::now();
    const std::uint32_t chirp = std::max<std::uint32_t>(1, to_frames(kChirpSeconds, fs));
    const double top = std::min(20000.0, 0.45 * fs);
    reset();
    bool in_time = run(chirp, [&](std::uint32_t i, std::uint32_t t) {
        const double left = std::max(1.0 / top, static_cast<double>(chirp - t) / fs); // the frequency is 1 / left
        const double s = kChirpLevel * std::sin(2.0 * std::numbers::pi * std::log(kChirpSeconds / left));
        for (std::uint32_t c = 0; c < ch; ++c) x[c][i] = c % 2 == 0 ? s : -0.5 * s;
    }, [](std::uint32_t, std::uint32_t) {});

    // The rest runs one period of the noise at a time. Of each, every stride-th frame is kept, to
    // bound the memory of long measurements.
    const std::uint32_t stride = (max_frames / kMaxComparePoints) | 1u;
    const std::uint32_t points = std::max<std::uint32_t>(1, to_frames(kTestPeriodSeconds, fs) / stride);
    const std::uint32_t period = points * stride;
    const auto periods = [&](double seconds) { return std::max<std::uint32_t>(1, to_frames(seconds, fs) / period); };
    const std::uint32_t last = std::max<std::uint32_t>(2, max_frames / period);
    const std::uint32_t first = std::clamp(std::max(periods(kMinWindowSeconds), reported_ / period + 1), 2u, last);
    const std::uint32_t forgets = std::max(first, periods(kForgetsSeconds)), second = periods(1.0);
    if (in_time && deadline != Clock::time_point::max()) // is there time for the shortest measurement at all?
        in_time = begin + (Clock::now() - begin) * (1 + first * period / chirp) < deadline;

    NoiseSource noise;
    std::vector<double> test(static_cast<std::size_t>(period) * ch);
    for (double& v : test) v = kTestLevel * noise.next();
    std::vector<double> kept;   // [period][point][channel]
    std::vector<double> change; // per period: largest difference from the period before
    const std::size_t row = static_cast<std::size_t>(points) * ch;
    const auto play_period = [&] {
        kept.resize(kept.size() + row);
        double* y = kept.data() + kept.size() - row;
        const bool ok = run(period, [&](std::uint32_t i, std::uint32_t t) {
            for (std::uint32_t c = 0; c < ch; ++c) x[c][i] = test[static_cast<std::size_t>(t) * ch + c];
        }, [&](std::uint32_t i, std::uint32_t t) {
            if (t % stride == 0)
                for (std::uint32_t c = 0; c < ch; ++c) y[static_cast<std::size_t>(t / stride) * ch + c] = x[c][i];
        });
        double most = 0.0;
        if (kept.size() > row)
            for (std::size_t i = 0; i < row; ++i) most = std::max(most, std::abs(y[i] - y[static_cast<std::ptrdiff_t>(i) - static_cast<std::ptrdiff_t>(row)]));
        change.push_back(most);
        return ok;
    };
    // Frame after the last one that differs from the same place in the last period.
    const auto settled = [&] {
        const double* final_row = kept.data() + kept.size() - row;
        for (std::size_t i = kept.size() - row; i-- > 0;)
            if (!(std::abs(kept[i] - final_row[i % row]) <= kSettled)) // also when it is NaN
                return static_cast<std::uint32_t>(i / ch + 1) * stride;
        return 0u;
    };

    for (std::uint32_t k = 0; in_time;) {
        for (; k < first && in_time; ++k) in_time = play_period();
        if (!in_time) break;
        const std::uint32_t s = settled();
        if (s <= std::min(k * period - k * period / 10, (k - 2) * period)) { // the last period is the yardstick
            set_warmup_frames(std::min(s, max_frames));
            break;
        }
        if (k >= forgets || k >= last) {
            // Does it get closer to a repeating output at all, or never?
            const auto span = static_cast<std::ptrdiff_t>(std::clamp(k / 4, 1u, second));
            const double early = *std::max_element(change.begin() + 1, change.begin() + 1 + span);
            const double late = *std::max_element(change.end() - span, change.end());
            const bool never = !(late <= 0.8 * early);
            if (never) set_warmup_frames(std::min(std::max(reported_, to_frames(kMinFallbackSeconds, fs)), max_frames));
            else if (k >= last) set_warmup_frames(max_frames);
            if (never || k >= last) break;
        }
        for (std::uint32_t n = 0; n < 4 && k < last && in_time; ++n, ++k) in_time = play_period();
    }
    reset();
}

GraphHost::GraphHost(const StreamSpec& spec, double crossfade_ms, double max_warmup_ms, std::size_t max_history_bytes)
    : spec_(spec), valid_(is_supported(spec)) {
    if (!valid_) return;
    max_warmup_ = to_frames(max_warmup_ms / 1000.0, spec.sample_rate);
    fade_len_ = std::max<std::uint32_t>(1, to_frames(crossfade_ms / 1000.0, spec.sample_rate));
    scratch_.resize(static_cast<std::size_t>(spec.channels) * spec.max_block_frames);
    scratch_ptrs_.resize(spec.channels);
    for (std::uint32_t c = 0; c < spec.channels; ++c)
        scratch_ptrs_[c] = scratch_.data() + static_cast<std::size_t>(c) * spec.max_block_frames;

    // The oldest part of the history is overwritten while the control thread still reads, so it
    // stays clear of the oldest sixteenth (0.7 s of 10 s). See history_margin().
    const std::uint64_t block = spec.max_block_frames;
    const std::uint64_t wanted = max_warmup_ > 0 ? (max_warmup_ + block) * 16 / 15 + 1 : 0;
    std::uint64_t frames = std::min<std::uint64_t>(wanted, max_history_bytes / (sizeof(float) * spec.channels));
    if (frames < 4 * block || frames > std::numeric_limits<std::uint32_t>::max()) frames = 0;
    history_.allocate(spec.channels, static_cast<std::uint32_t>(frames));
    log_.allocate(4, kParamLog);
    if (frames > 0)
        max_catch_up_ = static_cast<std::uint32_t>(std::min<std::uint64_t>(
            std::max<std::uint64_t>(to_frames(kMaxCatchUpMs / 1000.0, spec.sample_rate), 4 * block), frames - block));
}

GraphHost::~GraphHost() {
    // Only safe once the real-time thread has stopped calling process().
    collect();
    delete pending_.exchange(nullptr);
    delete queued_;
    delete next_;
    delete current_.load();
}

bool GraphHost::accepts(const Graph& g) const noexcept {
    return valid_ && g.prepared() && g.spec().sample_rate == spec_.sample_rate && g.spec().channels == spec_.channels &&
           g.spec().max_block_frames >= spec_.max_block_frames;
}

bool GraphHost::submit(std::unique_ptr<Graph>& g) {
    if (!g || !accepts(*g)) return false;
    // Only this thread ever fills pending_, so once it is empty it stays empty.
    if (pending_.load(std::memory_order_acquire) || alive_ >= kMaxGraphs) return false;
    // Before the first block there is nothing to swap from. If audio starts in this very moment,
    // the warm-up is live.
    if (started_.load(std::memory_order_relaxed)) warm_up(*g);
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

bool GraphHost::send_param(const ParamChange& change) noexcept { return params_.push({change, next_stamp()}); }

std::uint32_t GraphHost::warmup_of(const Graph& g) const noexcept { return std::min(g.warmup_frames(), max_warmup_); }

// ---- Along the time line: used by the control thread before the pick-up, by the real-time thread after it ----

ParamChange GraphHost::logged_change(std::uint64_t entry, std::uint64_t& position, std::uint64_t& stamp) const noexcept {
    std::uint64_t key = 0, value = 0;
    log_.read(0, entry, 1, &position);
    log_.read(1, entry, 1, &stamp);
    log_.read(2, entry, 1, &key);
    log_.read(3, entry, 1, &value);
    return {static_cast<std::uint32_t>(key >> 32), static_cast<ParamId>(key), std::bit_cast<double>(value)};
}

// Gives g the parameter records that belong before its next frame. Returns where the next one
// after that belongs, kNever if there is none yet.
std::uint64_t GraphHost::apply_log(Graph& g) noexcept {
    const std::uint64_t end = log_.head();
    if (end - g.record_ > kParamLog) g.record_ = end - kParamLog;
    for (; g.record_ < end; ++g.record_) {
        std::uint64_t position = 0, stamp = 0;
        const ParamChange change = logged_change(g.record_, position, stamp);
        if (!log_.intact(g.record_)) continue; // overwritten just now
        if (position > g.position_) return position;
        if (stamp > g.born_) g.set_param(change.target, change.param, change.value);
    }
    return Graph::kNever;
}

// Runs g over the history up to frame `to`, which must have been written. The output is thrown
// away. False if the history has been overwritten before it could be read.
bool GraphHost::replay(Graph& g, std::uint64_t to, double* const* buffers, std::uint32_t max_frames) noexcept {
    while (g.position_ < to) {
        const std::uint64_t until = std::min(to, apply_log(g));
        const auto n = static_cast<std::uint32_t>(std::min<std::uint64_t>(until - g.position_, max_frames));
        for (std::uint32_t c = 0; c < spec_.channels; ++c) history_.read(c, g.position_, n, buffers[c]);
        if (!history_.intact(g.position_)) return false;
        Block b(buffers, spec_.channels, n);
        g.process(b);
        g.position_ += n;
    }
    return true;
}

// ---- Control thread ----

// What must be set on g while it warms up so that unfinished changes are repeated, in the order of
// the time line: each old value where it begins to matter, and the new one where it took over.
std::vector<GraphHost::Setting> GraphHost::settings_to_repeat(const Graph& g, std::uint64_t now) const {
    std::vector<Setting> out;
    const Graph* heard = current_.load(std::memory_order_acquire);
    if (!heard) return out;
    std::vector<PastChange> changes;
    for (std::size_t i = 0; i < g.size(); ++i) {
        const auto same = std::find(heard->targets_.begin(), heard->targets_.end(), g.targets_[i]);
        if (same == heard->targets_.end()) continue;
        changes.clear();
        g.effects_[i]->unfinished_changes(*heard->effects_[static_cast<std::size_t>(same - heard->targets_.begin())], changes);
        for (const PastChange& c : changes) {
            std::uint64_t at = now;
            if (c.at != PastChange::kNotYet) {
                at = std::min(now, heard->origin_ + c.at);
            } else { // it comes with this swap, but before any record that is newer than the graph
                const std::uint64_t end = log_.head();
                for (std::uint64_t e = end > kParamLog ? end - kParamLog : 0; e < end; ++e) {
                    std::uint64_t position = 0, stamp = 0;
                    const ParamChange r = logged_change(e, position, stamp);
                    if (!log_.intact(e) || stamp <= g.born_ || r.target != g.targets_[i] || r.param != c.param) continue;
                    at = std::min(at, position);
                    break;
                }
            }
            const std::uint64_t since = std::max(heard->origin_ + c.since, at > c.lead_frames ? at - c.lead_frames : 0);
            if (since >= at) continue;
            out.push_back({since, g.targets_[i], c.param, c.before});
            out.push_back({at, g.targets_[i], c.param, c.after});
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const Setting& a, const Setting& b) { return a.position < b.position; });
    return out;
}

// Runs g over the recent input, as much of it as g needs and as there is time for. What is
// missing is left to the real-time thread: see "What delays a change" in graph.hpp.
void GraphHost::warm_up(Graph& g) {
    using Clock = Graph::Clock;
    using Ms = std::chrono::duration<double, std::milli>;
    const auto begin = Clock::now();
    const auto ms_since = [](Clock::time_point t) { return Ms(Clock::now() - t).count(); };
    if (!g.warmup_known())
        g.measure_warmup(max_warmup_, begin + std::chrono::duration_cast<Clock::duration>(Ms(budget_ms_ / 2)));
    g.reset();
    if (history_.capacity() == 0) return;

    const std::uint64_t now = history_.head();
    const std::uint32_t warmup = warmup_of(g);
    const std::vector<Setting> settings = settings_to_repeat(g, now);
    const std::uint64_t reach = std::max<std::uint64_t>(warmup, settings.empty() ? 0 : now - settings.front().position);
    const std::uint64_t usable = history_.capacity() - history_.capacity() / 16 - spec_.max_block_frames;
    const std::uint64_t start = std::max(now > reach ? now - reach : 0, now > usable ? now - usable : 0);
    g.position_ = g.origin_ = start;
    g.ready_at_ = start == 0 ? 0 : start + warmup; // from frame 0 on, it has all there ever was

    auto setting = settings.cbegin();
    const auto set_up_to = [&](std::uint64_t position) {
        for (; setting != settings.cend() && setting->position <= position; ++setting)
            g.set_param(setting->target, setting->param, setting->value);
    };

    const ScopedFlushDenormals flush;
    const Buffers buf(spec_.channels, std::min<std::uint32_t>(spec_.max_block_frames, kStep));
    const std::uint32_t step = kStep / buf.frames() * buf.frames(); // whole blocks
    const auto replay_begin = Clock::now();
    std::uint64_t done = 0;
    bool more = true;
    for (std::uint64_t behind = Graph::kNever; more;) {
        const std::uint64_t head = history_.head(), left = head - g.position_;
        if (left == 0 || left > behind / 2) break; // there, or not getting closer
        behind = left;
        while (more && g.position_ < head) {
            set_up_to(g.position_);
            std::uint64_t to = std::min(head, g.position_ + step);
            if (setting != settings.cend()) to = std::min(to, setting->position);
            done += to - g.position_;
            more = replay(g, to, buf.channels(), buf.frames());

            // On schedule?
            const double spent = ms_since(replay_begin), time_left = std::max(0.0, budget_ms_ - ms_since(begin));
            if (time_left > 0.0 && spent < kPaceKnownMs) continue;
            const std::uint64_t rest = history_.head() - g.position_;
            const double possible = time_left * kPaceReserve * static_cast<double>(done) / spent;
            if (static_cast<double>(rest) <= possible) continue;
            if (rest <= max_catch_up_) { // the real-time thread can do that
                more = time_left > 0.0;
                continue;
            }
            // No: leave a gap, and count the warm-up from its end.
            const std::uint64_t gap = rest - static_cast<std::uint64_t>(possible);
            g.position_ += gap;
            g.origin_ += gap;
            g.ready_at_ = g.position_ + warmup;
        }
    }
    set_up_to(Graph::kNever);
}

// ---- Real-time thread ----

// Block start: takes parameter records and a new graph from the control thread.
void GraphHost::receive() noexcept {
    // Records first, then the graph: a record sent after a submit() is never seen without the graph.
    Graph* heard = current_.load(std::memory_order_relaxed);
    StampedChange r;
    for (std::uint32_t n = 0; n < kMaxParamsPerBlock && params_.pop(r); ++n) {
        const std::array<std::uint64_t, 4> entry{position_, r.stamp,
                                                 (std::uint64_t{r.change.target} << 32) | r.change.param,
                                                 std::bit_cast<std::uint64_t>(r.change.value)};
        log_.write(1, [&](std::uint32_t lane, std::uint32_t) { return entry[lane]; });
        if (heard && r.stamp > heard->born_) heard->set_param(r.change.target, r.change.param, r.change.value);
    }
    if (Graph* g = pending_.exchange(nullptr, std::memory_order_acq_rel)) {
        retire(queued_); // never ran here: the newest wins
        queued_ = g;
    }
    advance();
    if (queued_ && too_far_behind(*queued_)) start_live(*queued_);
}

// Starts the queued graph's warm-up if it may start now.
void GraphHost::advance() noexcept {
    if (!queued_) return;
    if (!started_.load(std::memory_order_relaxed)) { // nothing heard yet: no swap needed
        retire(current_.load(std::memory_order_relaxed));
        start_live(*queued_);
        current_.store(queued_, std::memory_order_release);
        queued_ = nullptr;
        return;
    }
    const Phase phase = phase_.load(std::memory_order_relaxed);
    if (phase == Phase::Fade || (phase == Phase::WarmUp && position_ >= replace_until_)) return;
    if (too_far_behind(*queued_)) start_live(*queued_);
    if (phase == Phase::Idle) replace_until_ = std::max(position_, queued_->ready_at_);
    retire(next_); // replaced during its warm-up, before any of it was heard
    next_ = queued_;
    queued_ = nullptr;
    phase_.store(Phase::WarmUp, std::memory_order_relaxed);
}

// True if g can't work off what it has missed.
bool GraphHost::too_far_behind(const Graph& g) const noexcept {
    return g.position_ == Graph::kNever || position_ - g.position_ > max_catch_up_ || log_.head() - g.record_ > kParamLog / 2;
}

// Starts g's warm-up afresh at the present, on live audio.
void GraphHost::start_live(Graph& g) noexcept {
    g.origin_ = g.position_ == Graph::kNever ? position_ : g.origin_ + (position_ - g.position_);
    g.position_ = position_;
    g.ready_at_ = position_ + warmup_of(g);
    apply_log(g);
}

void GraphHost::remember(const Block& block) noexcept {
    std::array<const double*, kMaxChannels> x{};
    for (std::uint32_t c = 0; c < block.channel_count(); ++c) x[c] = block.channel(c).data();
    constexpr double kMax = std::numeric_limits<float>::max(); // more would not fit; NaN stays NaN
    history_.write(block.frames(), [&](std::uint32_t c, std::uint32_t i) {
        return x[c] ? static_cast<float>(std::clamp(x[c][i], -kMax, kMax)) : 0.0f;
    });
    position_ += block.frames();
}

void GraphHost::process(Block& block) noexcept {
    const ScopedFlushDenormals flush;
    receive();
    if (!valid_ || block.channel_count() > spec_.channels || block.frames() == 0) return;
    for_each_chunk(block, spec_.max_block_frames, [this](Block& b) { process_chunk(b); });
    started_.store(true, std::memory_order_relaxed);
}

void GraphHost::process_chunk(Block& block) noexcept {
    const std::uint32_t frames = block.frames();
    const std::uint32_t chans = block.channel_count();
    const std::uint64_t start = position_;
    Graph* heard = current_.load(std::memory_order_relaxed);
    bool along = next_ != nullptr; // the new graph processes this chunk too
    if (along && phase_.load(std::memory_order_relaxed) == Phase::WarmUp) {
        if (too_far_behind(*next_)) start_live(*next_);
        // First what it has missed; this chunk as well if that makes no more than two in all.
        const std::uint64_t behind = start - next_->position_;
        replay(*next_, next_->position_ + std::min<std::uint64_t>(behind, 2 * std::uint64_t{frames}), scratch_ptrs_.data(),
               spec_.max_block_frames);
        along = behind <= frames;
        if (along && start >= next_->ready_at_) {
            phase_.store(Phase::Fade, std::memory_order_relaxed);
            fade_pos_ = 0;
        }
    }
    remember(block);

    // The new graph runs on a copy of the input; the old one in place, exactly as without a swap.
    if (along)
        for (std::uint32_t c = 0; c < chans; ++c) std::copy_n(block.channel(c).data(), frames, scratch_ptrs_[c]);
    if (heard) heard->process(block);
    if (!along) return;
    apply_log(*next_);
    Block fresh(scratch_ptrs_.data(), chans, frames);
    next_->process(fresh);
    next_->position_ += frames;
    if (phase_.load(std::memory_order_relaxed) == Phase::WarmUp) return;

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
        retire(heard);
        current_.store(next_, std::memory_order_release);
        next_ = nullptr;
        phase_.store(Phase::Idle, std::memory_order_relaxed);
        advance(); // a graph that arrived during the crossfade
    }
}

} // namespace res::dsp
