#include "res/fx/rack.hpp"

#include <algorithm>
#include <array>
#include <chrono>

namespace res::fx {

using dsp::Block;
using dsp::ParamId;

namespace {
// Tells threads apart that exist at the same time. No <thread> on the real-time path.
const void* this_thread() noexcept {
    static thread_local char here = 0;
    return &here;
}
} // namespace

bool Rack::add(std::unique_ptr<dsp::Effect> effect, SlotState initial, bool pinned_last, std::uint16_t slot_id) {
    if (!effect || slots_.size() >= kMaxSlots) return false;
    auto s = std::make_unique<Slot>();
    s->effect = std::move(effect);
    s->state = initial;
    s->state.wet_dry = std::clamp(initial.wet_dry, 0.0, 1.0);
    s->state.tail_remaining = 0;
    s->pinned_last = pinned_last;
    s->id = slot_id;
    slots_.push_back(std::move(s));
    return true;
}

bool Rack::prepare(const dsp::StreamSpec& spec, dsp::Arena& arena) {
    ready_ = false;
    if (!dsp::is_supported(spec)) return false;
    spec_ = spec;
    std::stable_partition(slots_.begin(), slots_.end(), [](const auto& s) { return !s->pinned_last; });
    for (std::size_t i = 0; i < slots_.size(); ++i) // every slot is found by its own id, or two share one
        if (position_of(id_of(i)) != i) return false;
    const std::size_t block = static_cast<std::size_t>(spec.channels) * spec.max_block_frames;
    dry_ = arena.allocate<double>(block);
    wet_ = arena.allocate<double>(block);
    g_ = arena.allocate<double>(spec.max_block_frames);
    w_ = arena.allocate<double>(spec.max_block_frames);
    if (!dry_ || !wet_ || !g_ || !w_) return false;

    latency_ = 0;
    for (auto& sp : slots_) {
        Slot& s = *sp;
        if (!s.effect->prepare(spec, arena)) return false;
        s.latency = s.effect->info().latency_frames;
        s.tail = s.effect->tail_samples();
        latency_ += s.latency;
        s.gain.prepare(spec.sample_rate, kRampMs);
        s.wet.prepare(spec.sample_rate, kRampMs);
        s.gain.snap(s.state.bypassed ? 0.0 : 1.0);
        s.wet.snap(s.state.wet_dry);
        s.active = !s.state.bypassed;
        s.running.store(s.active, std::memory_order_relaxed);
        s.needs_reset = false;
        s.tail_started = false;
        s.state.tail_remaining = 0;
        s.delay_len = s.latency;
        s.delay_pos = 0;
        s.delay = nullptr;
        s.gdelay = nullptr;
        if (s.delay_len > 0) {
            s.delay = arena.allocate<double>(static_cast<std::size_t>(spec.channels) * s.delay_len);
            s.gdelay = arena.allocate<double>(s.delay_len);
            if (!s.delay || !s.gdelay) return false;
            std::fill_n(s.gdelay, s.delay_len, s.gain.current());
        }
    }
    ready_ = true;
    mark_start();
    return true;
}

// Frame 0 of what unfinished_changes() counts in.
void Rack::mark_start() noexcept {
    frames_ = 0;
    for (auto& s : slots_) {
        s->on_since.store(0, std::memory_order_relaxed);
        s->off_at.store(s->state.bypassed ? 0 : dsp::PastChange::kNotYet, std::memory_order_relaxed);
    }
}

void Rack::process(Block& block) noexcept {
    if (!ready_ || block.channel_count() > spec_.channels || block.frames() == 0) return;
    if (metering_ && thread_ != this_thread()) {
        // What the control thread needed to warm the rack up says nothing about the real-time thread.
        thread_ = this_thread();
        for (auto& s : slots_) {
            s->avg_us.store(0.0, std::memory_order_relaxed);
            s->peak_us.store(0.0, std::memory_order_relaxed);
        }
    }
    for (auto& s : slots_) process_slot(*s, block);
    frames_ += block.frames();
}

bool Rack::wants_to_run(const Slot& s) noexcept {
    return s.gain.current() > 0.0 || s.gain.ramping() || s.state.tail_remaining > 0;
}

void Rack::process_slot(Slot& s, Block& block) noexcept {
    const bool measure = metering_ && wants_to_run(s);
    const auto t0 = measure ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    dsp::for_each_chunk(block, spec_.max_block_frames, [&](Block& b) { process_slot_chunk(s, b); });
    if (!measure) return;
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    const double avg = s.avg_us.load(std::memory_order_relaxed);
    s.avg_us.store(avg == 0.0 ? us : avg + 0.05 * (us - avg), std::memory_order_relaxed);
    const double peak = s.peak_us.load(std::memory_order_relaxed) * 0.999; // slow decay
    s.peak_us.store(std::max(peak, us), std::memory_order_relaxed);
}

void Rack::process_slot_chunk(Slot& s, Block& block) noexcept {
    const std::uint32_t n = block.frames();
    const std::uint32_t chs = std::min(block.channel_count(), spec_.channels);

    // Delays the dry signal in `buf` (or the block itself) by the slot's latency.
    auto delay_dry = [&](auto channel_ptr) {
        if (s.delay_len == 0) return;
        std::uint32_t pos = s.delay_pos;
        for (std::uint32_t c = 0; c < chs; ++c) {
            double* line = s.delay + static_cast<std::size_t>(c) * s.delay_len;
            double* x = channel_ptr(c);
            pos = s.delay_pos;
            for (std::uint32_t i = 0; i < n; ++i) {
                const double out = line[pos];
                line[pos] = x[i];
                x[i] = out;
                if (++pos == s.delay_len) pos = 0;
            }
        }
        s.delay_pos = pos;
    };

    if (!wants_to_run(s)) {
        // Fully bypassed and silent: skip the effect, keep latency constant.
        if (s.active) {
            s.active = false;
            s.needs_reset = true;
            s.running.store(false, std::memory_order_relaxed);
            s.avg_us.store(0.0, std::memory_order_relaxed);
            s.peak_us.store(0.0, std::memory_order_relaxed);
        }
        delay_dry([&](std::uint32_t c) { return block.channel(c).data(); });
        if (s.gdelay) std::fill_n(s.gdelay, s.delay_len, 0.0);
        return;
    }
    if (s.needs_reset) {
        s.effect->reset();
        s.needs_reset = false;
    }
    if (!s.active) {
        s.active = true;
        s.running.store(true, std::memory_order_relaxed);
    }

    const bool steady_full = !s.gain.ramping() && !s.wet.ramping() && s.gain.current() == 1.0 &&
                             s.wet.current() == 1.0;

    if (steady_full) {
        // Common case: on, 100% wet. Process in place, no copies; the dry delay line
        // still runs so it holds the right history if wet/dry or bypass changes later.
        if (s.delay_len > 0) {
            for (std::uint32_t c = 0; c < chs; ++c)
                std::copy_n(block.channel(c).data(), n, dry_ + static_cast<std::size_t>(c) * n);
            delay_dry([&](std::uint32_t c) { return dry_ + static_cast<std::size_t>(c) * n; });
            std::fill_n(s.gdelay, s.delay_len, 1.0);
        }
        s.effect->process(block);
    } else {
        for (std::uint32_t i = 0; i < n; ++i) {
            g_[i] = s.gain.next();
            w_[i] = s.wet.next();
        }
        std::array<double*, dsp::kMaxChannels> wet_ptrs{};
        for (std::uint32_t c = 0; c < chs; ++c) {
            const double* x = block.channel(c).data();
            double* d = dry_ + static_cast<std::size_t>(c) * n;
            double* w = wet_ + static_cast<std::size_t>(c) * n;
            for (std::uint32_t i = 0; i < n; ++i) {
                d[i] = x[i];
                w[i] = x[i] * g_[i];
            }
            wet_ptrs[c] = w;
        }
        Block wet_block(wet_ptrs.data(), chs, n);
        s.effect->process(wet_block);
        delay_dry([&](std::uint32_t c) { return dry_ + static_cast<std::size_t>(c) * n; });
        // The wet path heard input gain g from `latency` frames ago; use the same for dry.
        // g_ is reused for that delayed gain (w_ needs no delay: it applies at the output).
        if (s.gdelay) {
            std::uint32_t gp = s.delay_pos >= n % s.delay_len ? s.delay_pos - n % s.delay_len
                                                               : s.delay_pos + s.delay_len - n % s.delay_len;
            for (std::uint32_t i = 0; i < n; ++i) {
                const double old = s.gdelay[gp];
                s.gdelay[gp] = g_[i];
                g_[i] = old;
                if (++gp == s.delay_len) gp = 0;
            }
        }
        for (std::uint32_t c = 0; c < chs; ++c) {
            double* y = block.channel(c).data();
            const double* d = dry_ + static_cast<std::size_t>(c) * n;
            const double* w = wet_ + static_cast<std::size_t>(c) * n;
            for (std::uint32_t i = 0; i < n; ++i) y[i] = (1.0 - w_[i] * g_[i]) * d[i] + w_[i] * w[i];
        }
    }

    // Tail bookkeeping: once the input gain has reached 0, run for tail + latency more frames.
    if (s.state.bypassed && !s.gain.ramping() && s.gain.current() == 0.0) {
        if (!s.tail_started) {
            s.tail_started = true;
            s.state.tail_remaining = s.tail + s.latency;
        } else {
            s.state.tail_remaining = s.state.tail_remaining > n ? s.state.tail_remaining - n : 0;
        }
    }
}

void Rack::set_param(ParamId id, double value) noexcept {
    const std::size_t slot = position_of(id >> kSlotShift);
    const ParamId local = id & ((1u << kSlotShift) - 1);
    if (slot >= slots_.size()) return;
    Slot& s = *slots_[slot];
    if (local == kBypass) {
        const bool bypass = value >= 0.5;
        if (bypass == s.state.bypassed) return;
        s.state.bypassed = bypass;
        const bool was_ramping = s.gain.ramping();
        s.gain.set_target(bypass ? 0.0 : 1.0);
        if (bypass) {
            s.off_at.store(frames_, std::memory_order_relaxed);
        } else { // back on: the effect continues where it is (reset only if it had stopped)
            // Most of the earlier sound may still be ringing: then it counts as on all along.
            if (!was_ramping && s.state.tail_remaining <= s.tail / 2) s.on_since.store(frames_, std::memory_order_relaxed);
            s.off_at.store(dsp::PastChange::kNotYet, std::memory_order_relaxed);
            s.state.tail_remaining = 0;
            s.tail_started = false;
        }
        return;
    }
    if (local == kWetDry) {
        s.state.wet_dry = std::clamp(value, 0.0, 1.0);
        s.wet.set_target(s.state.wet_dry);
        return;
    }
    if (local < kRackFieldBase) s.effect->set_param(local, value);
}

std::size_t Rack::position_of(std::size_t slot_id) const noexcept {
    std::size_t i = 0;
    while (i < slots_.size() && id_of(i) != slot_id) ++i;
    return i;
}

void Rack::unfinished_changes(const dsp::Effect& playing, std::vector<dsp::PastChange>& out) const {
    const auto* old = dynamic_cast<const Rack*>(&playing);
    if (!old || !ready_) return;
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        const Slot& s = *slots_[i];
        const std::size_t k = old->position_of(id_of(i));
        if (!s.state.bypassed || s.tail == 0 || k == old->size()) continue;
        const Slot& o = *old->slots_[k];
        if (o.effect->info().id != s.effect->info().id || !o.running.load(std::memory_order_relaxed)) continue;
        // An effect's tail is what is left 60 dB down; half as much again takes that to 90 dB.
        const std::uint32_t lead = s.tail + s.tail / 2 + s.latency;
        out.push_back({param(id_of(i), kBypass), 0.0, 1.0, o.on_since.load(std::memory_order_relaxed),
                       o.off_at.load(std::memory_order_relaxed), lead});
    }
}

void Rack::reset() noexcept {
    if (!ready_) return;
    for (auto& sp : slots_) {
        Slot& s = *sp;
        s.effect->reset();
        s.gain.snap(s.state.bypassed ? 0.0 : 1.0);
        s.wet.snap(s.state.wet_dry);
        s.state.tail_remaining = 0;
        s.tail_started = false;
        s.active = !s.state.bypassed;
        s.needs_reset = false;
        s.running.store(s.active, std::memory_order_relaxed);
        s.avg_us.store(0.0, std::memory_order_relaxed);
        s.peak_us.store(0.0, std::memory_order_relaxed);
        if (s.delay) std::fill_n(s.delay, static_cast<std::size_t>(spec_.channels) * s.delay_len, 0.0);
        if (s.gdelay) std::fill_n(s.gdelay, s.delay_len, s.gain.current());
        s.delay_pos = 0;
    }
    mark_start();
}

std::uint32_t Rack::tail_samples() const {
    std::uint32_t t = 0;
    for (const auto& s : slots_) t = std::max(t, s->effect->tail_samples());
    return t;
}

dsp::EffectInfo Rack::info() const {
    return {"rack", "Effects rack", {}, {}, 0, latency_};
}

SlotCost Rack::cost(std::size_t slot) const noexcept {
    if (slot >= slots_.size()) return {};
    return {slots_[slot]->avg_us.load(std::memory_order_relaxed), slots_[slot]->peak_us.load(std::memory_order_relaxed)};
}

bool Rack::running(std::size_t slot) const noexcept {
    return slot < slots_.size() && slots_[slot]->running.load(std::memory_order_relaxed);
}

} // namespace res::fx
