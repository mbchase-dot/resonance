#include "res/dsp/dither.hpp"

#include <algorithm>
#include <cmath>

namespace res::dsp {

double TpdfDither::uniform() noexcept {
    // xorshift64*: fast, allocation-free, good enough for dither.
    state_ ^= state_ >> 12;
    state_ ^= state_ << 25;
    state_ ^= state_ >> 27;
    const std::uint64_t r = state_ * 0x2545F4914F6CDD1Dull;
    return static_cast<double>(r >> 11) * (1.0 / 9007199254740992.0) - 0.5;
}

void TpdfDither::process(Block& block, int bits) noexcept {
    const double scale = std::ldexp(1.0, std::clamp(bits, 2, 31) - 1); // LSB = 1/scale
    const double lo = -scale, hi = scale - 1.0;
    for (std::uint32_t c = 0; c < block.channel_count(); ++c) {
        for (double& s : block.channel(c)) {
            const double tpdf = uniform() + uniform(); // triangular, +-1 LSB
            const double q = std::floor(s * scale + tpdf + 0.5);
            s = std::clamp(q, lo, hi) / scale;
        }
    }
}

} // namespace res::dsp
