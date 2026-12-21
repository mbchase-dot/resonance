// Non-Windows builds: no device backend yet (macOS/Linux ports are later work).
#include "res/device/device.hpp"
#include "res/device/format_writer.hpp"

namespace res::device {
std::unique_ptr<IDeviceBackend> make_platform_backend() { return nullptr; }
std::unique_ptr<IFormatWriter> make_platform_format_writer() { return nullptr; }
} // namespace res::device
