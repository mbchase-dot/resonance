#pragma once
// How a per-device profile is matched to a device (architecture section 6.3):
// by endpoint id first, then by friendly name because USB DAC ids change between ports.

#include <string>

namespace res::config {

struct DeviceKey {
    std::string endpoint_id;    // UTF-8 endpoint id string
    std::string friendly_name;  // UTF-8, fallback match
};

} // namespace res::config
