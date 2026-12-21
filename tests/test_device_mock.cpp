// Shows the device API can be driven by a mock, so UI and profile logic are testable off Windows.
#include <doctest/doctest.h>

#include "res/device/device.hpp"

using namespace res::device;

namespace {
class MockBackend final : public IDeviceBackend {
public:
    std::vector<DeviceInfo> devices;
    std::function<void(const DeviceEvent&)> cb;

    std::vector<DeviceInfo> enumerate() override { return devices; }
    std::vector<ProbeResult> probe(const std::string&, const std::vector<PcmFormat>& c) override {
        std::vector<ProbeResult> out;
        for (const auto& f : c) out.push_back({f, f.sample_rate <= 96000 && f.type == SampleType::Int});
        return out;
    }
    bool start_watch(std::function<void(const DeviceEvent&)> callback) override {
        cb = std::move(callback);
        return true;
    }
    void stop_watch() override { cb = nullptr; }
};
} // namespace

TEST_CASE("Mock backend: enumerate, probe and hot-plug events") {
    MockBackend m;
    DeviceInfo dac;
    dac.id = "{usb-dac}";
    dac.name = "Speakers (USB DAC)";
    dac.mix_format = PcmFormat{48000, 32, 32, 2, SampleType::Float};
    m.devices.push_back(dac);

    IDeviceBackend& b = m;
    REQUIRE(b.enumerate().size() == 1);

    int supported = 0;
    for (const auto& r : b.probe(dac.id, standard_candidates(2))) supported += r.supported ? 1 : 0;
    CHECK(supported == 4 * 4); // 4 rates <= 96k x 4 int depths

    std::vector<DeviceEvent> seen;
    REQUIRE(b.start_watch([&](const DeviceEvent& e) { seen.push_back(e); }));
    m.cb({EventKind::Added, "{bt}"});
    m.cb({EventKind::Removed, "{usb-dac}"});
    b.stop_watch();
    REQUIRE(seen.size() == 2);
    CHECK(seen[1].kind == EventKind::Removed);
}
