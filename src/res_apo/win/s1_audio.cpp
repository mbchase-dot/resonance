#include "s1_audio.hpp"

#include <initguid.h> // define the PKEY constants in this file
#include <mmdeviceapi.h>
#include <propkeydef.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <utility>

namespace res::s1 {
namespace {

constexpr double kAmplitude = 0.25; // -12.04 dBFS peak
constexpr double kPi = 3.14159265358979323846;

// Normally these take milliseconds; the first stream after a service restart can take seconds.
constexpr DWORD kListLimitMs = 15000;
constexpr DWORD kStartLimitMs = 30000;
constexpr DWORD kStopLimitMs = 10000;

struct ComScope {
    HRESULT hr;
    ComScope() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComScope() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

bool device_enumerator(Com<IMMDeviceEnumerator>& en) {
    return SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), en.put_void()));
}

std::wstring device_id(IMMDevice* d) {
    LPWSTR id = nullptr;
    if (FAILED(d->GetId(&id)) || !id) return {};
    std::wstring s = id;
    CoTaskMemFree(id);
    return s;
}

std::wstring string_property(IPropertyStore* ps, const PROPERTYKEY& key) {
    PROPVARIANT v;
    PropVariantInit(&v);
    std::wstring s;
    if (SUCCEEDED(ps->GetValue(key, &v)) && v.vt == VT_LPWSTR && v.pwszVal) s = v.pwszVal;
    PropVariantClear(&v);
    return s;
}

std::wstring hresult_text(const wchar_t* what, HRESULT hr) {
    wchar_t s[160];
    std::swprintf(s, 160, L"%ls failed: HRESULT 0x%08lX", what, static_cast<unsigned long>(hr));
    return s;
}

struct Format {
    WAVEFORMATEX* f = nullptr;
    Format() = default;
    Format(const Format&) = delete;
    Format& operator=(const Format&) = delete;
    ~Format() { CoTaskMemFree(f); }
    bool is_float() const {
        // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
        static const GUID kFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
        if (!f || f->wBitsPerSample != 32) return false;
        if (f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
        return f->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
               IsEqualGUID(reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f)->SubFormat, kFloat);
    }
};

void read_endpoints(Flow flow, std::vector<Endpoint>& out) {
    ComScope com;
    Com<IMMDeviceEnumerator> en;
    if (!device_enumerator(en)) return;
    const EDataFlow direction = flow == Flow::render ? eRender : eCapture;
    std::wstring default_id;
    Com<IMMDevice> def;
    if (SUCCEEDED(en->GetDefaultAudioEndpoint(direction, eConsole, def.put()))) default_id = device_id(def.p);
    Com<IMMDeviceCollection> all;
    if (FAILED(en->EnumAudioEndpoints(direction, DEVICE_STATE_ACTIVE, all.put()))) return;
    UINT n = 0;
    all->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        Com<IMMDevice> d;
        if (FAILED(all->Item(i, d.put()))) continue;
        Endpoint e;
        e.id = device_id(d.p);
        e.is_default = e.id == default_id;
        Com<IPropertyStore> ps;
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, ps.put()))) {
            e.name = string_property(ps.p, PKEY_Device_FriendlyName);
            e.description = string_property(ps.p, PKEY_Device_DeviceDesc);
        }
        out.push_back(e);
    }
}

} // namespace

std::wstring Endpoint::guid() const {
    const auto dot = id.rfind(L'.');
    return dot == std::wstring::npos ? std::wstring() : id.substr(dot + 1);
}

const wchar_t* stream_name(StreamKind k) {
    switch (k) {
    case StreamKind::communications: return L"communications";
    case StreamKind::raw: return L"raw";
    case StreamKind::normal: break;
    }
    return L"normal";
}

bool list_endpoints(Flow flow, std::vector<Endpoint>& out) {
    const auto found = std::make_shared<std::vector<Endpoint>>();
    out.clear();
    if (!run_limited(kListLimitMs, [flow, found] { read_endpoints(flow, *found); })) {
        say(L"  Windows did not list the audio devices within %lu s", kListLimitMs / 1000);
        return false;
    }
    out = std::move(*found);
    return true;
}

bool find_endpoint(Flow flow, const std::wstring& selector, Endpoint& out) {
    std::vector<Endpoint> all, hits;
    if (!list_endpoints(flow, all)) return false;
    for (const auto& e : all)
        if (_wcsicmp(e.id.c_str(), selector.c_str()) == 0 || _wcsicmp(e.name.c_str(), selector.c_str()) == 0 ||
            _wcsicmp(e.description.c_str(), selector.c_str()) == 0)
            hits.push_back(e);
    if (hits.size() == 1 && !hits[0].guid().empty()) {
        out = hits[0];
        return true;
    }
    say(L"%zu active %ls devices are called '%ls'; exactly one is needed (full name, description or endpoint ID). Active devices:",
        hits.size(), flow == Flow::render ? L"output" : L"input", selector.c_str());
    for (const auto& e : all) say(L"  %ls\r\n      %ls", e.name.c_str(), e.id.c_str());
    return false;
}

Tone::~Tone() { stop(); }

bool Tone::start(const Endpoint& render, const Endpoint& capture, StreamKind kind) {
    stop();
    s_ = std::make_shared<Stream>();
    s_->state = State::starting;
    error_.clear();
    hung_ = false;
    worker_.start([s = s_, r = render.id, c = capture.id, kind] {
        run(*s, r, c, kind);
        s->state = State::stopped;
    });
    const ULONGLONG begin = GetTickCount64();
    while (s_->state.load() == State::starting) {
        if (GetTickCount64() - begin > kStartLimitMs) {
            give_up(kStartLimitMs);
            return false;
        }
        Sleep(5);
    }
    if (running()) return true;
    stop();
    return false;
}

bool Tone::play_and_measure(const std::atomic<bool>* cancel) {
    // At least 3 s; longer if the recording is slow to start, at most 8 s.
    const ULONGLONG begin = GetTickCount64();
    while (running() && !(cancel && cancel->load())) {
        const ULONGLONG elapsed = GetTickCount64() - begin;
        if (elapsed > 8000 || (elapsed > 3000 && s_->recorded >= 2 * s_->second)) break;
        Sleep(20);
    }
    stop();
    return error_.empty();
}

void Tone::stop() {
    if (!worker_.active()) return;
    s_->stop = true;
    if (worker_.wait(kStopLimitMs)) error_ = s_->error;
    else give_up(kStopLimitMs);
}

void Tone::give_up(DWORD limit_ms) {
    s_->stop = true; // in case the call does return later
    error_ = std::wstring(s_->doing.load()) + L" did not return within " + std::to_wstring(limit_ms / 1000) + L" s: the audio service or the driver hangs";
    hung_ = true;
    worker_.give_up();
    s_ = std::make_shared<Stream>();
}

void Tone::run(Stream& s, const std::wstring& render_id, const std::wstring& capture_id, StreamKind kind) {
    ComScope com;
    Com<IMMDeviceEnumerator> en;
    Com<IMMDevice> rdev, cdev;
    Com<IAudioClient2> out;
    Com<IAudioClient> in;
    Com<IAudioRenderClient> render;
    Com<IAudioCaptureClient> capture;
    Format rf, cf;
    HRESULT hr = S_OK;
    // Runs one call, under a name that stop() can report if it never returns.
    auto ok = [&](const wchar_t* what, auto&& call) {
        s.doing = what;
        hr = call();
        if (FAILED(hr)) s.error = hresult_text(what, hr);
        return SUCCEEDED(hr);
    };
    constexpr REFERENCE_TIME kBuffer = 2000000; // 200 ms
    UINT32 buffer_frames = 0;
    s.doing = L"CoCreateInstance(MMDeviceEnumerator)";
    if (!device_enumerator(en)) {
        s.error = L"no device enumerator";
        return;
    }
    if (!ok(L"GetDevice(output)", [&] { return en->GetDevice(render_id.c_str(), rdev.put()); }) ||
        !ok(L"GetDevice(input)", [&] { return en->GetDevice(capture_id.c_str(), cdev.put()); }) ||
        !ok(L"Activate(output)", [&] { return rdev->Activate(__uuidof(IAudioClient2), CLSCTX_ALL, nullptr, out.put_void()); }) ||
        !ok(L"Activate(input)", [&] { return cdev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, in.put_void()); }))
        return;
    if (kind != StreamKind::normal) {
        AudioClientProperties props{};
        props.cbSize = sizeof props;
        props.eCategory = kind == StreamKind::communications ? AudioCategory_Communications : AudioCategory_Other;
        props.Options = kind == StreamKind::raw ? AUDCLNT_STREAMOPTIONS_RAW : AUDCLNT_STREAMOPTIONS_NONE;
        if (!ok(L"SetClientProperties", [&] { return out->SetClientProperties(&props); })) return;
    }
    if (!ok(L"GetMixFormat(output)", [&] { return out->GetMixFormat(&rf.f); }) || !ok(L"GetMixFormat(input)", [&] { return in->GetMixFormat(&cf.f); })) return;
    if (!rf.is_float() || !cf.is_float()) {
        s.error = L"a mix format is not 32-bit float; this test does not support that";
        return;
    }
    if (!ok(L"Initialize(output)", [&] { return out->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, kBuffer, 0, rf.f, nullptr); }) ||
        !ok(L"Initialize(input)", [&] { return in->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, kBuffer, 0, cf.f, nullptr); }) ||
        !ok(L"GetService(output)", [&] { return out->GetService(__uuidof(IAudioRenderClient), render.put_void()); }) ||
        !ok(L"GetService(input)", [&] { return in->GetService(__uuidof(IAudioCaptureClient), capture.put_void()); }) ||
        !ok(L"GetBufferSize", [&] { return out->GetBufferSize(&buffer_frames); }) || !ok(L"Start(input)", [&] { return in->Start(); }))
        return;

    const double step = 2 * kPi * 1000.0 / rf.f->nSamplesPerSec;
    const UINT32 out_ch = rf.f->nChannels, in_ch = cf.f->nChannels;
    std::vector<float> last_second(cf.f->nSamplesPerSec, 0.0f);
    s.second = cf.f->nSamplesPerSec;
    unsigned long long t = 0;
    auto fill = [&]() {
        UINT32 pad = 0;
        BYTE* p = nullptr;
        if (!ok(L"GetCurrentPadding", [&] { return out->GetCurrentPadding(&pad); })) return false;
        const UINT32 room = buffer_frames - pad;
        if (room == 0) return true;
        if (!ok(L"GetBuffer(output)", [&] { return render->GetBuffer(room, &p); })) return false;
        auto* samples = reinterpret_cast<float*>(p);
        for (UINT32 i = 0; i < room; ++i, ++t) {
            const auto value = static_cast<float>(kAmplitude * std::sin(step * static_cast<double>(t % rf.f->nSamplesPerSec)));
            for (UINT32 c = 0; c < out_ch; ++c) samples[i * out_ch + c] = value;
        }
        s.played = t;
        return ok(L"ReleaseBuffer(output)", [&] { return render->ReleaseBuffer(room, 0); });
    };
    if (!fill() || !ok(L"Start(output)", [&] { return out->Start(); })) return;
    s.state = State::running;
    while (!s.stop.load()) {
        if (!fill()) break;
        UINT32 packet = 0;
        while (ok(L"GetNextPacketSize", [&] { return capture->GetNextPacketSize(&packet); }) && packet) {
            BYTE* d = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (!ok(L"GetBuffer(input)", [&] { return capture->GetBuffer(&d, &frames, &flags, nullptr, nullptr); })) break;
            const auto* samples = reinterpret_cast<const float*>(d);
            for (UINT32 i = 0; i < frames; ++i)
                last_second[s.recorded++ % last_second.size()] = (flags & AUDCLNT_BUFFERFLAGS_SILENT) ? 0.0f : samples[i * in_ch];
            if (!ok(L"ReleaseBuffer(input)", [&] { return capture->ReleaseBuffer(frames); })) break;
        }
        if (FAILED(hr)) break;
        Sleep(5);
    }
    s.doing = L"Stop(output)";
    out->Stop();
    s.doing = L"Stop(input)";
    in->Stop();
    if (s.recorded < last_second.size() || last_second.size() < 100) {
        if (s.error.empty()) s.error = L"less than one second was recorded";
        return;
    }
    // Median level of 10 ms blocks (10 periods each), so a few dropouts in a busy VM do not
    // look like a gain change. The ring is cut at an arbitrary phase; that costs one block.
    const size_t block = last_second.size() / 100;
    std::vector<double> levels;
    for (size_t at = 0; at + block <= last_second.size(); at += block) {
        double sum = 0;
        for (size_t i = at; i < at + block; ++i) sum += double(last_second[i]) * double(last_second[i]);
        levels.push_back(10 * std::log10(std::max(sum / static_cast<double>(block), 1e-20) / (kAmplitude * kAmplitude / 2)));
    }
    std::vector<double> sorted = levels;
    std::sort(sorted.begin(), sorted.end());
    s.level_db = sorted[sorted.size() / 2];
    for (const double l : levels)
        if (std::fabs(l - s.level_db) > 1) ++s.blocks_off;
}

} // namespace res::s1
