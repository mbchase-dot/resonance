// resdev: console tool for the M1 device layer.
//   resdev list              all endpoints, their state and formats
//   resdev formats <n|id>    which sample rates / bit depths the hardware accepts (exclusive probe)
//   resdev watch             print hot-plug and default-device events until Ctrl+C
// Read-only: it never changes a device setting.

#include <windows.h>
#include <objbase.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "res/device/device.hpp"

using namespace res::device;

namespace {

std::atomic<bool> g_stop{false};
std::mutex g_print;

BOOL WINAPI on_ctrl(DWORD) {
    g_stop = true;
    return TRUE;
}

void print_device(std::size_t index, const DeviceInfo& d) {
    std::printf("[%zu] %s%s%s\n", index, d.name.empty() ? "(unnamed)" : d.name.c_str(),
                d.is_default ? "  [default]" : "", d.is_default_communications ? "  [default comms]" : "");
    std::printf("     %s, %s, %s\n", to_string(d.flow), to_string(d.state),
                d.form_factor.empty() ? "unknown type" : d.form_factor.c_str());
    if (!d.adapter.empty()) std::printf("     adapter: %s\n", d.adapter.c_str());
    if (d.device_format) std::printf("     device format: %s\n", describe(*d.device_format).c_str());
    if (d.mix_format) std::printf("     engine mix format: %s\n", describe(*d.mix_format).c_str());
    std::printf("     id: %s\n", d.id.c_str());
}

int cmd_list(IDeviceBackend& b) {
    const auto devices = b.enumerate();
    std::printf("%zu endpoint(s)\n\n", devices.size());
    for (std::size_t i = 0; i < devices.size(); ++i) {
        print_device(i, devices[i]);
        std::printf("\n");
    }
    return 0;
}

int cmd_formats(IDeviceBackend& b, const char* which) {
    const auto devices = b.enumerate();
    const DeviceInfo* dev = nullptr;
    char* end = nullptr;
    const unsigned long idx = std::strtoul(which, &end, 10);
    if (end && *end == '\0' && idx < devices.size()) {
        dev = &devices[idx];
    } else {
        for (const auto& d : devices)
            if (d.id == which) dev = &d;
    }
    if (!dev) {
        std::fprintf(stderr, "No device '%s'. Run 'resdev list' for numbers.\n", which);
        return 2;
    }
    if (dev->state != State::Active) {
        std::fprintf(stderr, "'%s' is %s; formats can only be probed on active devices.\n", dev->name.c_str(),
                     to_string(dev->state));
        return 3;
    }
    const std::uint16_t ch = dev->mix_format ? dev->mix_format->channels : std::uint16_t{2};
    std::printf("%s\nExclusive-mode formats the hardware accepts (%u channels):\n\n", dev->name.c_str(), ch);
    int supported = 0;
    for (const auto& r : b.probe(dev->id, standard_candidates(ch))) {
        if (!r.supported) continue;
        ++supported;
        std::printf("  %s\n", describe(r.format).c_str());
    }
    if (supported == 0)
        std::printf("  none reported (the device may block exclusive mode, or another app holds it)\n");
    return 0;
}

int cmd_watch(IDeviceBackend& b) {
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    const bool ok = b.start_watch([](const DeviceEvent& e) {
        std::lock_guard lock(g_print);
        SYSTEMTIME t;
        GetLocalTime(&t);
        std::printf("%02u:%02u:%02u.%03u  %-16s %s", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
                    to_string(e.kind), e.device_id.empty() ? "(none)" : e.device_id.c_str());
        if (e.kind == EventKind::StateChanged) std::printf("  -> %s", to_string(e.new_state));
        if (e.kind == EventKind::DefaultChanged) std::printf("  (%s)", to_string(e.flow));
        std::printf("\n");
        std::fflush(stdout);
    });
    if (!ok) {
        std::fprintf(stderr, "Could not register for device notifications.\n");
        return 4;
    }
    std::printf("Watching for device changes. Press Ctrl+C to stop.\n");
    while (!g_stop) Sleep(100);
    b.stop_watch();
    return 0;
}

int usage() {
    std::printf("usage: resdev list | formats <number|id> | watch\n");
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    // Unbuffered stdout so output reaches a file or pipe even if the process is killed.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2) return usage();
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        std::fprintf(stderr, "COM initialization failed.\n");
        return 5;
    }
    int rc = 1;
    {
        auto backend = make_platform_backend();
        if (!backend) {
            std::fprintf(stderr, "Could not create the Windows device enumerator.\n");
            rc = 5;
        } else if (!std::strcmp(argv[1], "list")) {
            rc = cmd_list(*backend);
        } else if (!std::strcmp(argv[1], "formats") && argc >= 3) {
            rc = cmd_formats(*backend, argv[2]);
        } else if (!std::strcmp(argv[1], "watch")) {
            rc = cmd_watch(*backend);
        } else {
            rc = usage();
        }
    }
    CoUninitialize();
    return rc;
}
