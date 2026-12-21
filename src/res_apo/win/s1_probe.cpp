// probe_driver: read-only questions to the endpoint's kernel-streaming filters.
//
// Microsoft's documentation says a software endpoint effect cannot be inserted when the mix of
// the processing modes happens below the audio engine, in the driver or hardware
// (docs/spikes/S1-apo.md, "Why EFX does not load"). What the driver's pins report shows whether
// that is the case here.

#include "s1_audio.hpp"
#include "s1_env.hpp"

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <devicetopology.h>
#include <winioctl.h>
#include <ks.h>

#include <algorithm>
#include <cwchar>

namespace res::s1 {
namespace {

// Defined here so the file does not depend on how each SDK declares the KS GUIDs.
constexpr GUID kPinSet = {0x8C134960, 0x51AD, 0x11CF, {0x87, 0x8A, 0x94, 0xF8, 0x01, 0xC1, 0x00, 0x00}};
constexpr GUID kModeSet = {0x4f67b528, 0x30c9, 0x40de, {0xb2, 0xfb, 0x85, 0x9d, 0xdd, 0x1f, 0x34, 0x70}};
constexpr ULONG kModeList = 0; // KSPROPERTY_AUDIOSIGNALPROCESSING_MODES

const struct {
    GUID id;
    const wchar_t* name;
} kModes[] = {
    {{0xc18e2f7e, 0x933d, 0x4965, {0xb7, 0xd1, 0x1e, 0xef, 0x22, 0x8d, 0x2a, 0xf3}}, L"DEFAULT"},
    {{0x9e90ea20, 0xb493, 0x4fd1, {0xa1, 0xa8, 0x7e, 0x13, 0x61, 0xa9, 0x56, 0xcf}}, L"RAW"},
    {{0x98951333, 0xb9cd, 0x48b1, {0xa0, 0xa3, 0xff, 0x40, 0x68, 0x2d, 0x73, 0xf7}}, L"COMMUNICATIONS"},
    {{0x4780004e, 0x7133, 0x41d8, {0x8c, 0x74, 0x66, 0x0d, 0xad, 0xd2, 0xc0, 0xee}}, L"MEDIA"},
    {{0xb26feb0d, 0xec94, 0x477c, {0x94, 0x94, 0xd1, 0xab, 0x8e, 0x75, 0x3f, 0x6e}}, L"MOVIE"},
    {{0x9cf2a70b, 0xf377, 0x403b, {0xbd, 0x6b, 0x36, 0x08, 0x63, 0xe0, 0x35, 0x5c}}, L"NOTIFICATION"},
    {{0xfc1cfc9b, 0xb9d6, 0x4cfa, {0xb5, 0xe0, 0x4b, 0xb2, 0x16, 0x68, 0x78, 0xb2}}, L"SPEECH"},
};

// Reads a pin property. Returns the Win32 error, ERROR_SUCCESS on success.
DWORD pin_property(HANDLE filter, const GUID& set, ULONG id, ULONG pin, void* out, DWORD size, DWORD& got) {
    KSP_PIN q{};
    q.Property.Set = set;
    q.Property.Id = id;
    q.Property.Flags = KSPROPERTY_TYPE_GET;
    q.PinId = pin;
    got = 0;
    return DeviceIoControl(filter, IOCTL_KS_PROPERTY, &q, sizeof q, out, size, &got, nullptr) ? ERROR_SUCCESS : GetLastError();
}

std::wstring mode_list(HANDLE filter, ULONG pin) {
    alignas(8) BYTE buf[sizeof(KSMULTIPLE_ITEM) + 32 * sizeof(GUID)] = {};
    DWORD got = 0;
    const DWORD err = pin_property(filter, kModeSet, kModeList, pin, buf, sizeof buf, got);
    if (err != ERROR_SUCCESS) return L"not reported, Win32 error " + win32_text(err);
    const auto* item = reinterpret_cast<const KSMULTIPLE_ITEM*>(buf);
    const auto* ids = reinterpret_cast<const GUID*>(item + 1);
    const ULONG count = std::min<ULONG>(item->Count, 32);
    std::wstring s;
    for (ULONG i = 0; i < count; ++i) {
        const wchar_t* name = L"other";
        for (const auto& m : kModes)
            if (IsEqualGUID(ids[i], m.id)) name = m.name;
        s += (s.empty() ? L"" : L", ") + std::wstring(name);
    }
    return s.empty() ? L"none" : s;
}

void describe_filter(const std::wstring& id) {
    const auto start = id.find(L"\\\\?\\");
    const std::wstring path = start == std::wstring::npos ? id : id.substr(start);
    say(L"  driver filter %ls", path.c_str());
    Handle filter(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!filter) {
        say(L"    cannot open it: Win32 error %ls", win32_text(GetLastError()).c_str());
        return;
    }
    DWORD got = 0;
    ULONG pins = 0;
    if (const DWORD err = pin_property(filter.h, kPinSet, KSPROPERTY_PIN_CTYPES, 0, &pins, sizeof pins, got); err != ERROR_SUCCESS) {
        say(L"    no pin count: Win32 error %ls", win32_text(err).c_str());
        return;
    }
    for (ULONG pin = 0; pin < pins; ++pin) {
        ULONG flow = 0, communication = 0;
        KSPIN_CINSTANCES here{}, global{};
        pin_property(filter.h, kPinSet, KSPROPERTY_PIN_DATAFLOW, pin, &flow, sizeof flow, got);
        pin_property(filter.h, kPinSet, KSPROPERTY_PIN_COMMUNICATION, pin, &communication, sizeof communication, got);
        pin_property(filter.h, kPinSet, KSPROPERTY_PIN_CINSTANCES, pin, &here, sizeof here, got);
        pin_property(filter.h, kPinSet, KSPROPERTY_PIN_GLOBALCINSTANCES, pin, &global, sizeof global, got);
        const bool streams = communication == KSPIN_COMMUNICATION_SINK || communication == KSPIN_COMMUNICATION_BOTH;
        // -1 (0xFFFFFFFF) is KSINSTANCE_INDETERMINATE: no fixed limit.
        say(L"    pin %lu: %ls, %ls, max streams %ld (whole device %ld), modes: %ls", pin, flow == KSPIN_DATAFLOW_IN ? L"into the driver" : L"out of the driver",
            streams ? L"streaming" : L"internal", static_cast<long>(here.PossibleCount), static_cast<long>(global.PossibleCount),
            mode_list(filter.h, pin).c_str());
    }
}

// The filters a topology object is connected to, by device ID.
void add_neighbours(IDeviceTopology* topology, std::vector<std::wstring>& ids) {
    UINT n = 0;
    topology->GetConnectorCount(&n);
    for (UINT i = 0; i < n; ++i) {
        Com<IConnector> c;
        LPWSTR id = nullptr;
        if (FAILED(topology->GetConnector(i, c.put())) || FAILED(c->GetDeviceIdConnectedTo(&id)) || !id) continue;
        const std::wstring s = id;
        CoTaskMemFree(id);
        if (s.find(L"\\\\?\\") != std::wstring::npos && std::find(ids.begin(), ids.end(), s) == ids.end()) ids.push_back(s);
    }
}

void probe(const Endpoint& render) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        Com<IMMDeviceEnumerator> en;
        Com<IMMDevice> dev;
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), en.put_void());
        if (en) en->GetDevice(render.id.c_str(), dev.put());
        if (!dev) {
            say(L"  cannot open the endpoint");
        } else {
            Com<IAudioClient2> client;
            BOOL offload = FALSE;
            HRESULT hr = dev->Activate(__uuidof(IAudioClient2), CLSCTX_ALL, nullptr, client.put_void());
            if (SUCCEEDED(hr)) hr = client->IsOffloadCapable(AudioCategory_Media, &offload);
            if (SUCCEEDED(hr)) say(L"  hardware offload for media streams: %ls", offload ? L"yes" : L"no");
            else say(L"  hardware offload: unknown, HRESULT 0x%08lX", static_cast<unsigned long>(hr));

            Com<IDeviceTopology> topology;
            std::vector<std::wstring> filters;
            if (SUCCEEDED(dev->Activate(__uuidof(IDeviceTopology), CLSCTX_ALL, nullptr, topology.put_void()))) add_neighbours(topology.p, filters);
            // The endpoint is wired to the topology filter, which is wired to the wave filter.
            for (size_t i = 0; i < filters.size() && filters.size() < 8; ++i) {
                Com<IMMDevice> f;
                Com<IDeviceTopology> t;
                if (SUCCEEDED(en->GetDevice(filters[i].c_str(), f.put())) &&
                    SUCCEEDED(f->Activate(__uuidof(IDeviceTopology), CLSCTX_ALL, nullptr, t.put_void())))
                    add_neighbours(t.p, filters);
            }
            if (filters.empty()) say(L"  no driver filters found behind this endpoint");
            for (const auto& f : filters) describe_filter(f);
        }
    }
    if (SUCCEEDED(com)) CoUninitialize();
}

} // namespace

void probe_driver(const Endpoint& render) {
    if (!run_limited(20000, [render] { probe(render); })) say(L"  the driver did not answer within 20 s; the rest of this section is missing");
}

} // namespace res::s1
