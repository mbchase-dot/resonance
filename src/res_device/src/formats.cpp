#include <array>
#include <cstdio>

#include "res/device/device.hpp"
#include "res/device/format_writer.hpp"

namespace res::device {

std::vector<PcmFormat> standard_candidates(std::uint16_t channels) {
    static constexpr std::array<std::uint32_t, 8> kRates{44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000};
    struct Depth {
        std::uint16_t container, valid;
        SampleType type;
    };
    static constexpr std::array<Depth, 5> kDepths{{
        {16, 16, SampleType::Int},
        {24, 24, SampleType::Int},   // packed 24-bit
        {32, 24, SampleType::Int},   // 24-bit in a 32-bit container (common for USB DACs)
        {32, 32, SampleType::Int},
        {32, 32, SampleType::Float},
    }};
    std::vector<PcmFormat> out;
    out.reserve(kRates.size() * kDepths.size());
    for (auto rate : kRates)
        for (const auto& d : kDepths) out.push_back({rate, d.container, d.valid, channels, d.type});
    return out;
}

std::string format_bitrate(std::uint64_t bps) {
    char buf[32];
    if (bps >= 1'000'000)
        std::snprintf(buf, sizeof buf, "%.3f Mbps", static_cast<double>(bps) / 1e6);
    else
        std::snprintf(buf, sizeof buf, "%.1f kbps", static_cast<double>(bps) / 1e3);
    return buf;
}

std::string describe(const PcmFormat& f) {
    char rate[16];
    if (f.sample_rate % 1000 == 0)
        std::snprintf(rate, sizeof rate, "%u kHz", f.sample_rate / 1000);
    else
        std::snprintf(rate, sizeof rate, "%.1f kHz", f.sample_rate / 1000.0);

    char depth[32];
    if (f.type == SampleType::Float)
        std::snprintf(depth, sizeof depth, "%u-bit float", f.container_bits);
    else if (f.valid_bits != f.container_bits)
        std::snprintf(depth, sizeof depth, "%u-bit int (in %u)", f.valid_bits, f.container_bits);
    else
        std::snprintf(depth, sizeof depth, "%u-bit int", f.container_bits);

    char buf[96];
    std::snprintf(buf, sizeof buf, "%s / %s / %u ch / %s", rate, depth, f.channels,
                  format_bitrate(f.bitrate_bps()).c_str());
    return buf;
}

const char* to_string(State s) noexcept {
    switch (s) {
    case State::Active: return "active";
    case State::Disabled: return "disabled";
    case State::NotPresent: return "not present";
    case State::Unplugged: return "unplugged";
    }
    return "?";
}

const char* to_string(Flow f) noexcept { return f == Flow::Render ? "output" : "input"; }

const char* to_string(EventKind k) noexcept {
    switch (k) {
    case EventKind::Added: return "added";
    case EventKind::Removed: return "removed";
    case EventKind::StateChanged: return "state changed";
    case EventKind::DefaultChanged: return "default changed";
    case EventKind::PropertyChanged: return "property changed";
    }
    return "?";
}

const char* to_string(WriteMethod m) noexcept {
    return m == WriteMethod::PolicyConfig ? "policy-config" : "property-store";
}

} // namespace res::device
