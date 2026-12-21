#pragma once
// Device layer API (architecture section 6). Portable: the platform backend
// lives behind IDeviceBackend so the logic can be tested with a mock.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace res::device {

enum class Flow : std::uint8_t { Render, Capture };
enum class State : std::uint8_t { Active, Disabled, NotPresent, Unplugged };
enum class SampleType : std::uint8_t { Int, Float };

struct PcmFormat {
    std::uint32_t sample_rate = 0;
    std::uint16_t container_bits = 0; // bits per sample slot (16, 24, 32)
    std::uint16_t valid_bits = 0;     // meaningful bits (e.g. 24 in a 32-bit container)
    std::uint16_t channels = 0;
    SampleType type = SampleType::Int;

    // Uncompressed PCM bitrate in bits per second: rate x container bits x channels.
    std::uint64_t bitrate_bps() const noexcept {
        return std::uint64_t{sample_rate} * container_bits * channels;
    }
    bool operator==(const PcmFormat&) const = default;
};

struct DeviceInfo {
    std::string id;              // UTF-8 endpoint id
    std::string name;            // e.g. "Speakers (Realtek(R) Audio)"
    std::string adapter;         // e.g. "Realtek(R) Audio"
    Flow flow = Flow::Render;
    State state = State::Active;
    std::string form_factor;     // e.g. "Headphones", "Speakers", "Digital (HDMI/SPDIF)"
    std::optional<PcmFormat> mix_format;    // shared-mode engine format (active devices only)
    std::optional<PcmFormat> device_format; // the format set in Sound settings, if readable
    bool is_default = false;               // default console/multimedia device for its flow
    bool is_default_communications = false;
};

struct ProbeResult {
    PcmFormat format;
    bool supported = false;
};

enum class EventKind : std::uint8_t { Added, Removed, StateChanged, DefaultChanged, PropertyChanged };

struct DeviceEvent {
    EventKind kind;
    std::string device_id;   // empty for "no default device" events
    Flow flow = Flow::Render;
    State new_state = State::Active; // StateChanged only
};

class IDeviceBackend {
public:
    virtual ~IDeviceBackend() = default;

    // Every endpoint in every state, render and capture.
    virtual std::vector<DeviceInfo> enumerate() = 0;

    // Exclusive-mode format check. Read-only: never opens a stream or changes device state.
    virtual std::vector<ProbeResult> probe(const std::string& device_id,
                                           const std::vector<PcmFormat>& candidates) = 0;

    // Hot-plug. The callback runs on a system thread; it must be quick and thread-safe.
    virtual bool start_watch(std::function<void(const DeviceEvent&)> callback) = 0;
    virtual void stop_watch() = 0;
};

// The platform's backend (WASAPI on Windows). Returns nullptr where there is none yet.
std::unique_ptr<IDeviceBackend> make_platform_backend();

// Candidate formats to probe, per brief section 2.1 plus 352.8 kHz (DXD): 44.1-384 kHz x 16/24/32 int and 32 float.
std::vector<PcmFormat> standard_candidates(std::uint16_t channels);

// Human-readable helpers shared by the console tool and the test UI.
std::string describe(const PcmFormat& f);  // "48 kHz / 24-bit int (in 32) / 2 ch / 2.304 Mbps"
std::string format_bitrate(std::uint64_t bps);
const char* to_string(State s) noexcept;
const char* to_string(Flow f) noexcept;
const char* to_string(EventKind k) noexcept;

} // namespace res::device
