#pragma once
// The settings window: created when the user opens it and fully destroyed (including the
// D3D11 device) when closed, so the idle tray stays small (architecture section 1, spike S5).

#include <windows.h>

#include <mutex>
#include <string>
#include <vector>

#include "res/device/device.hpp"

namespace res::tray {

struct SharedState {
    std::mutex mutex;
    std::vector<device::DeviceInfo> devices;
    std::vector<std::string> events; // newest last, capped
    bool devices_dirty = true;
};

class SettingsWindow {
public:
    explicit SettingsWindow(SharedState& state, device::IDeviceBackend& backend) : state_(state), backend_(backend) {}
    ~SettingsWindow() { close(); }

    bool is_open() const { return hwnd_ != nullptr; }
    void open(HINSTANCE inst);
    void close();
    // Renders one frame if open. Returns false once the user closed the window.
    bool frame();

private:
    static LRESULT CALLBACK wnd_proc(HWND, UINT, WPARAM, LPARAM);
    bool create_device();
    void destroy_device();
    void draw_ui();

    SharedState& state_;
    device::IDeviceBackend& backend_;
    HWND hwnd_ = nullptr;
    struct D3D;
    D3D* d3d_ = nullptr;
    bool close_requested_ = false;
    int probe_index_ = -1;
    std::vector<device::ProbeResult> probe_;
};

} // namespace res::tray
