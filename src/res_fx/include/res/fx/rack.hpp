#pragma once
// Effects rack contract (architecture section 4.1). Implemented in FX-1 (M2).

#include <cstdint>

#include "res/dsp/effect.hpp"

namespace res::fx {

struct SlotState {
    bool bypassed = true;          // every effect is off by default (brief section 2.5)
    double wet_dry = 1.0;          // 0 = dry, 1 = wet
    std::uint32_t tail_remaining = 0;
};

// Per-effect CPU cost, published to shared memory for the UI.
struct SlotCost {
    double avg_us_per_block = 0.0;
    double peak_us_per_block = 0.0;
};

} // namespace res::fx
