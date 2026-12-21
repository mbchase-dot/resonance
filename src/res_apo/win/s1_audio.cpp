#include "s1_audio.hpp"

#include "s1_env.hpp"

#include <initguid.h> // define the PKEY constants in this file
#include <mmdeviceapi.h>
#include <propkeydef.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace res::s1 {
namespace {

constexpr double kAmplitude = 0.25; // -12.04 dBFS peak
constexpr double kPi = 3.14159265358979323846;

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

std::vector<Endpoint> list_endpoints(Flow flow) {
    std::vector<Endpoint> out;
    ComScope com;
    Com<IMMDeviceEnumerator> en;
    if (!device_enumerator(en)) return out;
    const EDataFlow direction = flow == Flow::render ? eRender : eCapture;
    std::wstring default_id;
    Com<IMMDevice> def;
    if (SUCCEEDED(en->GetDefaultAudioEndpoint(direction, eConsole, def.put()))) default_id = device_id(def.p);
    Com<IMMDeviceCollection> all;
    if (FAILED(en->EnumAudioEndpoints(direction, DEVICE_STATE_ACTIVE, all.put()))) return out;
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
    return out;
}

bool find_endpoint(Flow flow, const std::wstring& selector, Endpoint& out) {
    const auto all = list_endpoints(flow);
    std::vector<Endpoint> hits;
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
    stop_ = false;
    played_ = 0;
    recorded_ = 0;
    blocks_off_ = 0;
    level_db_ = 0;
    error_.clear();
    state_ = State::starting;
    thread_ = std::thread(&Tone::run, this, render.id, capture.id, kind);
    while (state_.load() == State::starting) Sleep(5);
    if (running()) return true;
    stop();
    return false;
}

bool Tone::play_and_measure(const std::atomic<bool>* cancel) {
    // At least 3 s; longer if the recording is slow to start, at most 8 s.
    const ULONGLONG begin = GetTickCount64();
    while (running() && !(cancel && cancel->load())) {
        const ULONGLONG elapsed = GetTickCount64() - begin;
        if (elapsed > 8000 || (elapsed > 3000 && recorded_ >= 2 * second_)) break;
        Sleep(20);
    }
    stop();
    return error_.empty();
}

void Tone::stop() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void Tone::run(std::wstring render_id, std::wstring capture_id, StreamKind kind) {
    struct AtExit {
        std::atomic<State>& s;
        ~AtExit() { s = State::stopped; }
    } at_exit{state_};
    ComScope com;
    Com<IMMDeviceEnumerator> en;
    Com<IMMDevice> rdev, cdev;
    Com<IAudioClient2> out;
    Com<IAudioClient> in;
    Com<IAudioRenderClient> render;
    Com<IAudioCaptureClient> capture;
    Format rf, cf;
    HRESULT hr = S_OK;
    auto ok = [&](const wchar_t* what, HRESULT r) {
        hr = r;
        if (FAILED(r)) error_ = hresult_text(what, r);
        return SUCCEEDED(r);
    };
    constexpr REFERENCE_TIME kBuffer = 2000000; // 200 ms
    UINT32 buffer_frames = 0;
    if (!device_enumerator(en)) {
        error_ = L"no device enumerator";
        return;
    }
    if (!ok(L"GetDevice(output)", en->GetDevice(render_id.c_str(), rdev.put())) ||
        !ok(L"GetDevice(input)", en->GetDevice(capture_id.c_str(), cdev.put())) ||
        !ok(L"Activate(output)", rdev->Activate(__uuidof(IAudioClient2), CLSCTX_ALL, nullptr, out.put_void())) ||
        !ok(L"Activate(input)", cdev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, in.put_void())))
        return;
    if (kind != StreamKind::normal) {
        AudioClientProperties props{};
        props.cbSize = sizeof props;
        props.eCategory = kind == StreamKind::communications ? AudioCategory_Communications : AudioCategory_Other;
        props.Options = kind == StreamKind::raw ? AUDCLNT_STREAMOPTIONS_RAW : AUDCLNT_STREAMOPTIONS_NONE;
        if (!ok(L"SetClientProperties", out->SetClientProperties(&props))) return;
    }
    if (!ok(L"GetMixFormat(output)", out->GetMixFormat(&rf.f)) || !ok(L"GetMixFormat(input)", in->GetMixFormat(&cf.f))) return;
    if (!rf.is_float() || !cf.is_float()) {
        error_ = L"a mix format is not 32-bit float; this test does not support that";
        return;
    }
    if (!ok(L"Initialize(output)", out->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, kBuffer, 0, rf.f, nullptr)) ||
        !ok(L"Initialize(input)", in->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, kBuffer, 0, cf.f, nullptr)) ||
        !ok(L"GetService(output)", out->GetService(__uuidof(IAudioRenderClient), render.put_void())) ||
        !ok(L"GetService(input)", in->GetService(__uuidof(IAudioCaptureClient), capture.put_void())) ||
        !ok(L"GetBufferSize", out->GetBufferSize(&buffer_frames)) || !ok(L"Start(input)", in->Start()))
        return;

    const double step = 2 * kPi * 1000.0 / rf.f->nSamplesPerSec;
    const UINT32 out_ch = rf.f->nChannels, in_ch = cf.f->nChannels;
    std::vector<float> last_second(cf.f->nSamplesPerSec, 0.0f);
    second_ = cf.f->nSamplesPerSec;
    unsigned long long t = 0;
    auto fill = [&]() {
        UINT32 pad = 0;
        BYTE* p = nullptr;
        if (!ok(L"GetCurrentPadding", out->GetCurrentPadding(&pad))) return false;
        const UINT32 room = buffer_frames - pad;
        if (room == 0) return true;
        if (!ok(L"GetBuffer(output)", render->GetBuffer(room, &p))) return false;
        auto* samples = reinterpret_cast<float*>(p);
        for (UINT32 i = 0; i < room; ++i, ++t) {
            const auto s = static_cast<float>(kAmplitude * std::sin(step * static_cast<double>(t % rf.f->nSamplesPerSec)));
            for (UINT32 c = 0; c < out_ch; ++c) samples[i * out_ch + c] = s;
        }
        played_ = t;
        return ok(L"ReleaseBuffer(output)", render->ReleaseBuffer(room, 0));
    };
    if (!fill() || !ok(L"Start(output)", out->Start())) return;
    state_ = State::running;
    while (!stop_.load()) {
        if (!fill()) break;
        UINT32 packet = 0;
        while (ok(L"GetNextPacketSize", capture->GetNextPacketSize(&packet)) && packet) {
            BYTE* d = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (!ok(L"GetBuffer(input)", capture->GetBuffer(&d, &frames, &flags, nullptr, nullptr))) break;
            const auto* samples = reinterpret_cast<const float*>(d);
            for (UINT32 i = 0; i < frames; ++i)
                last_second[recorded_++ % last_second.size()] = (flags & AUDCLNT_BUFFERFLAGS_SILENT) ? 0.0f : samples[i * in_ch];
            capture->ReleaseBuffer(frames);
        }
        if (FAILED(hr)) break;
        Sleep(5);
    }
    out->Stop();
    in->Stop();
    if (recorded_ < last_second.size() || last_second.size() < 100) {
        if (error_.empty()) error_ = L"less than one second was recorded";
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
    level_db_ = sorted[sorted.size() / 2];
    for (const double l : levels)
        if (std::fabs(l - level_db_) > 1) ++blocks_off_;
}

} // namespace res::s1
