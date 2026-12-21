#pragma once
// Small effects with known behaviour, shared by the graph, rack and rt-safety tests.

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "res/dsp/effect.hpp"

namespace res::test {

// Feedback echo: y = x + fb * y[n - D]. Tail: long enough for the echo to die away.
class Echo final : public dsp::Effect {
public:
    explicit Echo(std::uint32_t delay, double fb = 0.5) : d_(delay), fb_(fb) {}
    bool prepare(const dsp::StreamSpec& spec, dsp::Arena& arena) override {
        ch_ = spec.channels;
        buf_ = arena.allocate<double>(static_cast<std::size_t>(ch_) * d_);
        return buf_ != nullptr;
    }
    void process(dsp::Block& b) noexcept override {
        frames_ += b.frames();
        std::uint32_t pos = pos_;
        for (std::uint32_t c = 0; c < b.channel_count(); ++c) {
            double* line = buf_ + static_cast<std::size_t>(c) * d_;
            pos = pos_;
            for (double& x : b.channel(c)) {
                const double y = x + fb_ * line[pos];
                line[pos] = y;
                x = y;
                if (++pos == d_) pos = 0;
            }
        }
        pos_ = pos;
    }
    void set_param(dsp::ParamId, double) noexcept override {}
    void reset() noexcept override {
        std::fill_n(buf_, static_cast<std::size_t>(ch_) * d_, 0.0);
        pos_ = 0;
    }
    std::uint32_t tail_samples() const override { return d_ * 40; } // 0.5^40: inaudible
    dsp::EffectInfo info() const override { return {"test.echo", "Echo", {}, {}, 0, 0}; }

    std::uint64_t frames_ = 0; // processed since it was made

private:
    std::uint32_t d_;
    double fb_;
    std::uint32_t ch_ = 0;
    double* buf_ = nullptr;
    std::uint32_t pos_ = 0;
};

// Pure delay that reports its latency (stands in for a look-ahead effect).
class LatencyEffect final : public dsp::Effect {
public:
    explicit LatencyEffect(std::uint32_t l) : l_(l) {}
    bool prepare(const dsp::StreamSpec& spec, dsp::Arena& arena) override {
        ch_ = spec.channels;
        buf_ = arena.allocate<double>(static_cast<std::size_t>(ch_) * l_);
        return buf_ != nullptr;
    }
    void process(dsp::Block& b) noexcept override {
        std::uint32_t pos = pos_;
        for (std::uint32_t c = 0; c < b.channel_count(); ++c) {
            double* line = buf_ + static_cast<std::size_t>(c) * l_;
            pos = pos_;
            for (double& x : b.channel(c)) {
                const double y = line[pos];
                line[pos] = x;
                x = y;
                if (++pos == l_) pos = 0;
            }
        }
        pos_ = pos;
    }
    void set_param(dsp::ParamId, double) noexcept override {}
    void reset() noexcept override {
        std::fill_n(buf_, static_cast<std::size_t>(ch_) * l_, 0.0);
        pos_ = 0;
    }
    std::uint32_t tail_samples() const override { return 0; }
    dsp::EffectInfo info() const override { return {"test.latency", "Latency", {}, {}, 0, l_}; }

private:
    std::uint32_t l_, ch_ = 0;
    double* buf_ = nullptr;
    std::uint32_t pos_ = 0;
};

// Gain without a ramp; counts what it is given. Parameter 0 is the linear gain.
class Probe final : public dsp::Effect {
public:
    explicit Probe(double gain = 1.0) : gain_(gain) {}
    bool prepare(const dsp::StreamSpec& spec, dsp::Arena&) override {
        max_block_ = spec.max_block_frames;
        channels_ = spec.channels;
        return true;
    }
    void process(dsp::Block& b) noexcept override {
        ++blocks_;
        frames_ += b.frames();
        largest_ = std::max(largest_, b.frames());
        within_spec_ = within_spec_ && b.frames() <= max_block_ && b.channel_count() <= channels_;
        for (std::uint32_t c = 0; c < b.channel_count(); ++c)
            for (double& x : b.channel(c)) x *= gain_;
    }
    void set_param(dsp::ParamId id, double v) noexcept override {
        ++params_;
        last_id_ = id;
        if (id == 0) gain_ = v;
    }
    void reset() noexcept override {}
    std::uint32_t tail_samples() const override { return 0; }
    dsp::EffectInfo info() const override { return {"test.probe", "Probe", {}, {}, 0, 0}; }

    double gain_;
    std::uint32_t max_block_ = 0, channels_ = 0, largest_ = 0;
    int blocks_ = 0, params_ = 0;
    std::uint64_t frames_ = 0;
    dsp::ParamId last_id_ = 0;
    bool within_spec_ = true;
};

// Soft clipper: does not commute with a filter, so a reorder really changes the sound.
class Drive final : public dsp::Effect {
public:
    bool prepare(const dsp::StreamSpec&, dsp::Arena&) override { return true; }
    void process(dsp::Block& b) noexcept override {
        for (std::uint32_t c = 0; c < b.channel_count(); ++c)
            for (double& x : b.channel(c)) x = std::tanh(2.0 * x);
    }
    void set_param(dsp::ParamId, double) noexcept override {}
    void reset() noexcept override {}
    std::uint32_t tail_samples() const override { return 0; }
    dsp::EffectInfo info() const override { return {"test.drive", "Drive", {}, {}, 0, 0}; }
};

// Tremolo whose phase counts from when it was reset: two copies never agree unless they started
// together.
class Tremolo final : public dsp::Effect {
public:
    bool prepare(const dsp::StreamSpec&, dsp::Arena&) override { return true; }
    void process(dsp::Block& b) noexcept override {
        for (std::uint32_t i = 0; i < b.frames(); ++i, ++t_)
            for (std::uint32_t c = 0; c < b.channel_count(); ++c)
                b.channel(c)[i] *= 0.75 + 0.25 * std::sin(1e-4 * static_cast<double>(t_));
    }
    void set_param(dsp::ParamId, double) noexcept override {}
    void reset() noexcept override { t_ = 0; }
    std::uint32_t tail_samples() const override { return 0; }
    dsp::EffectInfo info() const override { return {"test.tremolo", "Tremolo", {}, {}, 0, 0}; }

private:
    std::uint64_t t_ = 0;
};

} // namespace res::test
