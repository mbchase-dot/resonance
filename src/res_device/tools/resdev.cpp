// resdev: console tool for the M1 device layer.
//   resdev list              all endpoints, their state and formats
//   resdev formats <n|id>    which sample rates / bit depths the hardware accepts (exclusive probe)
//   resdev watch             print hot-plug and default-device events until Ctrl+C
// Those three are read-only. Spike S2 adds two commands that CHANGE SYSTEM AUDIO and refuse
// to run without --yes (use them in the Resonance-Test VM first):
//   resdev setformat <n|id> <rate> <16|24|24in32|32|f32> --method policy|property --yes
//   resdev restore   <n|id> --method policy|property --yes   (writes back the saved backup)

#include <windows.h>
#include <objbase.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>
#include <optional>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "res/device/device.hpp"
#include "res/device/format_writer.hpp"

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

const DeviceInfo* find_device(const std::vector<DeviceInfo>& devices, const char* which) {
    if (!std::strcmp(which, "default")) { // default output device
        for (const auto& d : devices)
            if (d.flow == Flow::Render && d.is_default) return &d;
        std::fprintf(stderr, "No default output device.\n");
        return nullptr;
    }
    char* end = nullptr;
    const unsigned long idx = std::strtoul(which, &end, 10);
    if (end && *end == '\0' && idx < devices.size()) return &devices[idx];
    for (const auto& d : devices)
        if (d.id == which) return &d;
    std::fprintf(stderr, "No device '%s'. Run 'resdev list' for numbers.\n", which);
    return nullptr;
}

int cmd_formats(IDeviceBackend& b, const char* which) {
    const auto devices = b.enumerate();
    const DeviceInfo* dev = find_device(devices, which);
    if (!dev) return 2;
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

bool has_flag(int argc, char** argv, const char* flag) {
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], flag)) return true;
    return false;
}

const char* flag_value(int argc, char** argv, const char* flag) {
    for (int i = 1; i + 1 < argc; ++i)
        if (!std::strcmp(argv[i], flag)) return argv[i + 1];
    return nullptr;
}

std::optional<WriteMethod> parse_method(const char* m) {
    if (m && !std::strcmp(m, "policy")) return WriteMethod::PolicyConfig;
    if (m && !std::strcmp(m, "property")) return WriteMethod::PropertyStore;
    return std::nullopt;
}

std::string backup_path(const std::string& id) {
    std::uint32_t h = 2166136261u; // FNV-1a of the endpoint id
    for (unsigned char c : id) h = (h ^ c) * 16777619u;
    char buf[64];
    std::snprintf(buf, sizeof buf, "resdev-backup-%08x.bin", h);
    return buf;
}

void print_write(const WriteResult& r) {
    std::printf("%s\n", r.message.c_str());
    std::printf("  before: %s\n", r.before ? describe(*r.before).c_str() : "(unreadable)");
    std::printf("  after:  %s\n", r.after ? describe(*r.after).c_str() : "(unreadable)");
    if (r.ok)
        std::printf("  engine: %s (%s)\n", r.engine_after ? describe(*r.engine_after).c_str() : "(unreadable)",
                    r.engine_followed ? "FOLLOWED the change" : "did NOT follow within 2 s");
}

int cmd_setformat(IDeviceBackend& b, int argc, char** argv) {
    if (argc < 5) return 1;
    const auto devices = b.enumerate();
    const DeviceInfo* dev = find_device(devices, argv[2]);
    if (!dev) return 2;
    const auto method = parse_method(flag_value(argc, argv, "--method"));
    if (!method) {
        std::fprintf(stderr, "--method policy|property is required.\n");
        return 1;
    }
    PcmFormat f;
    f.sample_rate = static_cast<std::uint32_t>(std::strtoul(argv[3], nullptr, 10));
    f.channels = dev->mix_format ? dev->mix_format->channels : std::uint16_t{2};
    const std::string depth = argv[4];
    if (depth == "16") f = {f.sample_rate, 16, 16, f.channels, SampleType::Int};
    else if (depth == "24") f = {f.sample_rate, 24, 24, f.channels, SampleType::Int};
    else if (depth == "24in32") f = {f.sample_rate, 32, 24, f.channels, SampleType::Int};
    else if (depth == "32") f = {f.sample_rate, 32, 32, f.channels, SampleType::Int};
    else if (depth == "f32") f = {f.sample_rate, 32, 32, f.channels, SampleType::Float};
    else {
        std::fprintf(stderr, "Bit depth must be 16, 24, 24in32, 32 or f32.\n");
        return 1;
    }
    std::printf("Device: %s\nTarget: %s via %s\n", dev->name.c_str(), describe(f).c_str(), to_string(*method));
    if (!has_flag(argc, argv, "--yes")) {
        std::printf("Not changed. This alters system audio settings; add --yes to do it.\n");
        return 6;
    }
    auto w = make_platform_format_writer();
    if (!w) return 5;
    const auto r = w->set_format(dev->id, f, *method);
    print_write(r);
    if (!r.backup.empty()) {
        const std::string path = backup_path(dev->id);
        std::ifstream exists(path, std::ios::binary);
        if (!exists) { // keep the very first backup: it is the true original
            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char*>(r.backup.data()), static_cast<std::streamsize>(r.backup.size()));
            std::printf("Original format saved to %s (use 'resdev restore').\n", path.c_str());
        }
    }
    return r.ok ? 0 : 7;
}

int cmd_restore(IDeviceBackend& b, int argc, char** argv) {
    if (argc < 3) return 1;
    const auto devices = b.enumerate();
    const DeviceInfo* dev = find_device(devices, argv[2]);
    if (!dev) return 2;
    const auto method = parse_method(flag_value(argc, argv, "--method"));
    if (!method) {
        std::fprintf(stderr, "--method policy|property is required.\n");
        return 1;
    }
    const std::string path = backup_path(dev->id);
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "No backup %s for this device.\n", path.c_str());
        return 2;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!has_flag(argc, argv, "--yes")) {
        std::printf("Would restore %s from %s. Add --yes to do it.\n", dev->name.c_str(), path.c_str());
        return 6;
    }
    auto w = make_platform_format_writer();
    if (!w) return 5;
    const auto r = w->restore(dev->id, bytes, *method);
    print_write(r);
    return r.ok ? 0 : 7;
}

int usage() {
    std::printf("usage: resdev list | formats <n|id|default> | watch\n"
                "       resdev setformat <n|id> <rate> <16|24|24in32|32|f32> --method policy|property --yes\n"
                "       resdev restore <n|id> --method policy|property --yes\n");
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    // Unbuffered stdout so output reaches a file or pipe even if the process is killed.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2) return usage();
    // The Sound control panel's policy interface lives in a single-threaded apartment; use one
    // for the commands that write, multithreaded otherwise.
    const bool writes = !std::strcmp(argv[1], "setformat") || !std::strcmp(argv[1], "restore") ||
                        !std::strcmp(argv[1], "policy-probe");
    if (FAILED(CoInitializeEx(nullptr, writes ? COINIT_APARTMENTTHREADED : COINIT_MULTITHREADED))) {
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
        } else if (!std::strcmp(argv[1], "setformat")) {
            rc = cmd_setformat(*backend, argc, argv);
            if (rc == 1) usage();
        } else if (!std::strcmp(argv[1], "policy-probe")) {
            std::printf("%s", describe_policy_config().c_str());
            rc = 0;
        } else if (!std::strcmp(argv[1], "restore")) {
            rc = cmd_restore(*backend, argc, argv);
            if (rc == 1) usage();
        } else {
            rc = usage();
        }
    }
    CoUninitialize();
    return rc;
}
