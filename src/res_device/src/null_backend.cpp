// Non-Windows builds: no device backend yet (macOS/Linux ports are later work).
#include "res/device/device.hpp"

namespace res::device {
std::unique_ptr<IDeviceBackend> make_platform_backend() { return nullptr; }
} // namespace res::device
