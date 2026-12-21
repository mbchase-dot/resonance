#pragma once
// Stream description and audio block types shared by every DSP module.
// Portable: no OS headers (see docs/architecture.md section 2.1).

#include <cstddef>
#include <cstdint>
#include <span>

namespace res::dsp {

// Fixed upper bound so processing code can use stack arrays of channel pointers.
inline constexpr std::size_t kMaxChannels = 16;

enum class ChannelLayout : std::uint8_t { Mono, Stereo, Quad, Surround51, Surround71, Custom };

// What the graph is prepared for. Built on the control thread; never changes
// while a graph is live (a format change builds a new graph).
struct StreamSpec {
    double sample_rate = 48000.0;
    std::uint32_t channels = 2;
    std::uint32_t max_block_frames = 4096; // largest block process() will ever be given
    ChannelLayout layout = ChannelLayout::Stereo;
};

// A block of planar 64-bit float audio, processed in place.
// Channel pointers are owned by the caller; Block itself never allocates.
class Block {
public:
    Block(double* const* channels, std::uint32_t channel_count, std::uint32_t frames) noexcept
        : channels_(channels), channel_count_(channel_count), frames_(frames) {}

    std::uint32_t channel_count() const noexcept { return channel_count_; }
    std::uint32_t frames() const noexcept { return frames_; }

    std::span<double> channel(std::uint32_t index) noexcept { return {channels_[index], frames_}; }
    std::span<const double> channel(std::uint32_t index) const noexcept { return {channels_[index], frames_}; }

private:
    double* const* channels_;
    std::uint32_t channel_count_;
    std::uint32_t frames_;
};

} // namespace res::dsp
