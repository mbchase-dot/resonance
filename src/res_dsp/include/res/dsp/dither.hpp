#pragma once
// TPDF dither + quantisation for integer outputs (DSP-5). Float outputs skip this entirely.
// Output samples are exact multiples of one LSB, ready for conversion to 16/24-bit integers.

#include <cstdint>

#include "res/dsp/stream.hpp"

namespace res::dsp {

class TpdfDither {
public:
    explicit TpdfDither(std::uint64_t seed = 0x9E3779B97F4A7C15ull) : state_(seed | 1) {}

    // bits: 16 or 24 (any 2..31). Clips to [-1, 1 - 1 LSB].
    void process(Block& block, int bits) noexcept;

private:
    double uniform() noexcept; // [-0.5, 0.5)
    std::uint64_t state_;
};

} // namespace res::dsp
