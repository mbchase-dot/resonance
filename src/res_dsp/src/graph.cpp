#include "res/dsp/graph.hpp"

#include <algorithm>
#include <cmath>

namespace res::dsp {

bool Graph::prepare(const StreamSpec& spec, std::size_t arena_bytes) {
    spec_ = spec;
    arena_ = std::make_unique<Arena>(arena_bytes);
    latency_ = 0;
    for (auto& e : effects_) {
        if (!e->prepare(spec, *arena_)) return false;
        latency_ += e->info().latency_frames;
    }
    return true;
}

GraphHost::GraphHost(const StreamSpec& spec, double crossfade_ms)
    : spec_(spec),
      fade_len_(std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(spec.sample_rate * crossfade_ms / 1000.0)))),
      scratch_(static_cast<std::size_t>(spec.channels) * spec.max_block_frames),
      scratch_ptrs_(spec.channels) {
    fade_pos_ = fade_len_; // not fading
    for (std::uint32_t c = 0; c < spec.channels; ++c)
        scratch_ptrs_[c] = scratch_.data() + static_cast<std::size_t>(c) * spec.max_block_frames;
}

GraphHost::~GraphHost() {
    // Only safe once the real-time thread has stopped calling process().
    collect();
    delete pending_.exchange(nullptr);
    delete fading_out_;
    delete current_;
}

bool GraphHost::submit(std::unique_ptr<Graph>& g) {
    Graph* expected = nullptr;
    if (!pending_.compare_exchange_strong(expected, g.get(), std::memory_order_acq_rel)) return false;
    g.release();
    return true;
}

int GraphHost::collect() {
    int n = 0;
    Graph* g = nullptr;
    while (retired_.pop(g)) {
        delete g;
        ++n;
    }
    return n;
}

void GraphHost::process(Block& block) noexcept {
    // Pick up a new graph only between crossfades.
    if (!crossfading()) {
        if (Graph* next = pending_.exchange(nullptr, std::memory_order_acq_rel)) {
            if (current_) {
                fading_out_ = current_;
                fade_pos_ = 0;
            }
            current_ = next;
        }
    }

    const std::uint32_t frames = std::min(block.frames(), spec_.max_block_frames);
    const std::uint32_t chans = std::min(block.channel_count(), spec_.channels);

    if (fading_out_) {
        // Old graph runs on a copy of the input; new graph runs in place; then mix.
        for (std::uint32_t c = 0; c < chans; ++c)
            std::copy(block.channel(c).begin(), block.channel(c).begin() + frames, scratch_ptrs_[c]);
        Block old_block(scratch_ptrs_.data(), chans, frames);
        fading_out_->process(old_block);
        if (current_) current_->process(block);
        for (std::uint32_t i = 0; i < frames; ++i) {
            const double t = fade_pos_ < fade_len_ ? static_cast<double>(fade_pos_) / fade_len_ : 1.0;
            for (std::uint32_t c = 0; c < chans; ++c) {
                double& y = block.channel(c)[i];
                y = scratch_ptrs_[c][i] + t * (y - scratch_ptrs_[c][i]);
            }
            if (fade_pos_ < fade_len_) ++fade_pos_;
        }
        if (!crossfading()) {
            if (!retired_.push(fading_out_)) {
                // Queue full (control thread not collecting): keep it and retry next block.
                fade_pos_ = fade_len_ - 1;
                return;
            }
            fading_out_ = nullptr;
        }
        return;
    }
    if (current_) current_->process(block);
}

} // namespace res::dsp
