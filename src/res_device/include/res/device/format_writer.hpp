#pragma once
// Spike S2 (docs/spikes/S2-format-set.md): changing a device's shared-mode format.
// THIS CHANGES SYSTEM AUDIO SETTINGS. Only call it after the owner has approved, and
// test in the Resonance-Test VM first. Kept apart from IDeviceBackend, which is read-only.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "res/device/device.hpp"

namespace res::device {

enum class WriteMethod : std::uint8_t {
    PolicyConfig, // undocumented IPolicyConfig::SetDeviceFormat (what the Sound control panel uses)
    PropertyStore // write PKEY_AudioEngine_DeviceFormat through the endpoint property store
};

struct WriteResult {
    bool ok = false;
    std::int32_t hresult = 0;          // raw HRESULT for the spike report
    std::string message;               // human-readable outcome
    std::optional<PcmFormat> before;   // device format read back before the write
    std::optional<PcmFormat> after;    // device format read back after the write
    std::optional<PcmFormat> engine_after; // engine mix format after the write (polled up to 2 s)
    bool engine_followed = false;      // engine mix sample rate matches the new device format
    std::vector<std::uint8_t> backup;  // raw WAVEFORMATEX(TENSIBLE) bytes of the original format
};

class IFormatWriter {
public:
    virtual ~IFormatWriter() = default;
    virtual WriteResult set_format(const std::string& device_id, const PcmFormat& format, WriteMethod method) = 0;
    // Writes back exactly the bytes captured in WriteResult::backup.
    virtual WriteResult restore(const std::string& device_id, const std::vector<std::uint8_t>& backup,
                                WriteMethod method) = 0;
};

std::unique_ptr<IFormatWriter> make_platform_format_writer();

// Diagnostics for the undocumented IPolicyConfig (spike S2): which interface ids the object
// answers to and where its vtable slots point, without calling any of them. Windows only.
std::string describe_policy_config();
const char* to_string(WriteMethod m) noexcept;

} // namespace res::device
