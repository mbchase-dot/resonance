// WASAPI / MMDevice backend for the device layer (PLT-1..3).
// Read-only: this file never writes device properties or opens audio streams.
// The caller must have initialized COM on the calling thread (MTA recommended).

#include <initguid.h>
#include <windows.h>

#include <mmdeviceapi.h> // brings in propsys.h; must precede the PKEY headers below
#include <propkeydef.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <mmreg.h>

#include <atomic>
#include <mutex>
#include <utility>

#include "res/device/device.hpp"

namespace res::device {
namespace {

// Minimal COM smart pointer, so the backend builds with MSVC and MinGW alike without WRL/ATL.
template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
    ComPtr& operator=(ComPtr&& o) noexcept {
        if (this != &o) {
            reset();
            p_ = std::exchange(o.p_, nullptr);
        }
        return *this;
    }
    T* operator->() const { return p_; }
    T* get() const { return p_; }
    T** put() {
        reset();
        return &p_;
    }
    explicit operator bool() const { return p_ != nullptr; }
    void reset() {
        if (p_) {
            p_->Release();
            p_ = nullptr;
        }
    }

private:
    T* p_ = nullptr;
};

struct CoTaskString {
    LPWSTR p = nullptr;
    ~CoTaskString() { CoTaskMemFree(p); }
};

struct PropVariant {
    PROPVARIANT v;
    PropVariant() { PropVariantInit(&v); }
    ~PropVariant() { PropVariantClear(&v); }
};

std::string to_utf8(const wchar_t* w) {
    if (!w || !*w) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w(static_cast<std::size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

State to_state(DWORD s) {
    switch (s) {
    case DEVICE_STATE_ACTIVE: return State::Active;
    case DEVICE_STATE_DISABLED: return State::Disabled;
    case DEVICE_STATE_UNPLUGGED: return State::Unplugged;
    default: return State::NotPresent;
    }
}

const char* form_factor_name(UINT v) {
    switch (v) {
    case RemoteNetworkDevice: return "Remote network device";
    case Speakers: return "Speakers";
    case LineLevel: return "Line level";
    case Headphones: return "Headphones";
    case Microphone: return "Microphone";
    case Headset: return "Headset";
    case Handset: return "Handset";
    case UnknownDigitalPassthrough: return "Digital passthrough";
    case SPDIF: return "S/PDIF";
    case DigitalAudioDisplayDevice: return "Digital display (HDMI/DisplayPort)";
    default: return "Unknown";
    }
}

std::optional<PcmFormat> from_waveformat(const WAVEFORMATEX* wf) {
    if (!wf) return std::nullopt;
    PcmFormat f;
    f.sample_rate = wf->nSamplesPerSec;
    f.channels = wf->nChannels;
    f.container_bits = wf->wBitsPerSample;
    f.valid_bits = wf->wBitsPerSample;
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        f.type = SampleType::Float;
    } else if (wf->wFormatTag == WAVE_FORMAT_PCM) {
        f.type = SampleType::Int;
    } else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        if (ext->Samples.wValidBitsPerSample) f.valid_bits = ext->Samples.wValidBitsPerSample;
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT))
            f.type = SampleType::Float;
        else if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_PCM))
            f.type = SampleType::Int;
        else
            return std::nullopt; // compressed / passthrough formats are not PCM
    } else {
        return std::nullopt;
    }
    return f;
}

DWORD default_channel_mask(WORD channels) {
    switch (channels) {
    case 1: return KSAUDIO_SPEAKER_MONO;
    case 2: return KSAUDIO_SPEAKER_STEREO;
    case 4: return KSAUDIO_SPEAKER_QUAD;
    case 6: return KSAUDIO_SPEAKER_5POINT1;
    case 8: return KSAUDIO_SPEAKER_7POINT1_SURROUND;
    default: return 0;
    }
}

WAVEFORMATEXTENSIBLE to_waveformat(const PcmFormat& f) {
    WAVEFORMATEXTENSIBLE w{};
    w.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    w.Format.nChannels = f.channels;
    w.Format.nSamplesPerSec = f.sample_rate;
    w.Format.wBitsPerSample = f.container_bits;
    w.Format.nBlockAlign = static_cast<WORD>(f.channels * f.container_bits / 8);
    w.Format.nAvgBytesPerSec = f.sample_rate * w.Format.nBlockAlign;
    w.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    w.Samples.wValidBitsPerSample = f.valid_bits;
    w.dwChannelMask = default_channel_mask(f.channels);
    w.SubFormat = f.type == SampleType::Float ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
    return w;
}

std::string read_string(IPropertyStore* props, const PROPERTYKEY& key) {
    PropVariant pv;
    if (FAILED(props->GetValue(key, &pv.v)) || pv.v.vt != VT_LPWSTR) return {};
    return to_utf8(pv.v.pwszVal);
}

std::string default_id(IMMDeviceEnumerator* e, EDataFlow flow, ERole role) {
    ComPtr<IMMDevice> dev;
    if (FAILED(e->GetDefaultAudioEndpoint(flow, role, dev.put()))) return {};
    CoTaskString id;
    if (FAILED(dev->GetId(&id.p))) return {};
    return to_utf8(id.p);
}

// IMMNotificationClient that forwards events to a std::function.
class NotificationClient final : public IMMNotificationClient {
public:
    explicit NotificationClient(std::function<void(const DeviceEvent&)> cb) : cb_(std::move(cb)) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, __uuidof(IMMNotificationClient))) {
            *out = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR id, DWORD state) override {
        emit({EventKind::StateChanged, to_utf8(id), Flow::Render, to_state(state)});
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR id) override {
        emit({EventKind::Added, to_utf8(id)});
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR id) override {
        emit({EventKind::Removed, to_utf8(id)});
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR id) override {
        if (role != eConsole) return S_OK; // one event per flow is enough for the UI
        emit({EventKind::DefaultChanged, to_utf8(id), flow == eCapture ? Flow::Capture : Flow::Render});
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR id, const PROPERTYKEY key) override {
        // Only report format changes; other property churn (e.g. volume UI state) is noise.
        if (IsEqualPropertyKey(key, PKEY_AudioEngine_DeviceFormat))
            emit({EventKind::PropertyChanged, to_utf8(id)});
        return S_OK;
    }

    void disable() {
        std::lock_guard lock(mutex_);
        cb_ = nullptr;
    }

private:
    void emit(const DeviceEvent& e) {
        std::lock_guard lock(mutex_);
        if (cb_) cb_(e);
    }

    std::atomic<ULONG> refs_{1};
    std::mutex mutex_;
    std::function<void(const DeviceEvent&)> cb_;
};

class WasapiBackend final : public IDeviceBackend {
public:
    WasapiBackend() {
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                         reinterpret_cast<void**>(enumerator_.put()));
    }
    ~WasapiBackend() override { stop_watch(); }

    bool ok() const { return static_cast<bool>(enumerator_); }

    std::vector<DeviceInfo> enumerate() override {
        std::vector<DeviceInfo> out;
        ComPtr<IMMDeviceCollection> coll;
        if (FAILED(enumerator_->EnumAudioEndpoints(eAll, DEVICE_STATEMASK_ALL, coll.put()))) return out;
        UINT count = 0;
        coll->GetCount(&count);

        const std::string def_render = default_id(enumerator_.get(), eRender, eConsole);
        const std::string def_capture = default_id(enumerator_.get(), eCapture, eConsole);
        const std::string comm_render = default_id(enumerator_.get(), eRender, eCommunications);
        const std::string comm_capture = default_id(enumerator_.get(), eCapture, eCommunications);

        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> dev;
            if (FAILED(coll->Item(i, dev.put()))) continue;
            DeviceInfo info;
            {
                CoTaskString id;
                if (FAILED(dev->GetId(&id.p))) continue;
                info.id = to_utf8(id.p);
            }
            DWORD state = 0;
            dev->GetState(&state);
            info.state = to_state(state);

            ComPtr<IMMEndpoint> ep;
            if (SUCCEEDED(dev->QueryInterface(__uuidof(IMMEndpoint), reinterpret_cast<void**>(ep.put())))) {
                EDataFlow flow = eRender;
                ep->GetDataFlow(&flow);
                info.flow = flow == eCapture ? Flow::Capture : Flow::Render;
            }

            ComPtr<IPropertyStore> props;
            if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, props.put()))) {
                info.name = read_string(props.get(), PKEY_Device_FriendlyName);
                info.adapter = read_string(props.get(), PKEY_DeviceInterface_FriendlyName);
                PropVariant ff;
                if (SUCCEEDED(props->GetValue(PKEY_AudioEndpoint_FormFactor, &ff.v)) && ff.v.vt == VT_UI4)
                    info.form_factor = form_factor_name(ff.v.ulVal);
                PropVariant df;
                if (SUCCEEDED(props->GetValue(PKEY_AudioEngine_DeviceFormat, &df.v)) && df.v.vt == VT_BLOB &&
                    df.v.blob.cbSize >= sizeof(WAVEFORMATEX))
                    info.device_format = from_waveformat(reinterpret_cast<const WAVEFORMATEX*>(df.v.blob.pBlobData));
            }

            if (info.state == State::Active) {
                ComPtr<IAudioClient> client;
                if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                            reinterpret_cast<void**>(client.put())))) {
                    WAVEFORMATEX* mix = nullptr;
                    if (SUCCEEDED(client->GetMixFormat(&mix))) {
                        info.mix_format = from_waveformat(mix);
                        CoTaskMemFree(mix);
                    }
                }
            }

            const auto& def = info.flow == Flow::Render ? def_render : def_capture;
            const auto& comm = info.flow == Flow::Render ? comm_render : comm_capture;
            info.is_default = !def.empty() && info.id == def;
            info.is_default_communications = !comm.empty() && info.id == comm;
            out.push_back(std::move(info));
        }
        return out;
    }

    std::vector<ProbeResult> probe(const std::string& device_id, const std::vector<PcmFormat>& candidates) override {
        std::vector<ProbeResult> out;
        ComPtr<IMMDevice> dev;
        const std::wstring wid = to_wide(device_id);
        if (FAILED(enumerator_->GetDevice(wid.c_str(), dev.put()))) return out;
        ComPtr<IAudioClient> client;
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                 reinterpret_cast<void**>(client.put()))))
            return out;
        out.reserve(candidates.size());
        for (const auto& c : candidates) {
            WAVEFORMATEXTENSIBLE wf = to_waveformat(c);
            // Exclusive mode: no closest-match pointer; S_OK means the hardware accepts it as is.
            const HRESULT hr = client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE,
                                                         reinterpret_cast<WAVEFORMATEX*>(&wf), nullptr);
            out.push_back({c, hr == S_OK});
        }
        return out;
    }

    bool start_watch(std::function<void(const DeviceEvent&)> callback) override {
        stop_watch();
        client_ = new NotificationClient(std::move(callback));
        if (FAILED(enumerator_->RegisterEndpointNotificationCallback(client_))) {
            client_->Release();
            client_ = nullptr;
            return false;
        }
        return true;
    }

    void stop_watch() override {
        if (!client_) return;
        enumerator_->UnregisterEndpointNotificationCallback(client_);
        client_->disable();
        client_->Release();
        client_ = nullptr;
    }

private:
    ComPtr<IMMDeviceEnumerator> enumerator_;
    NotificationClient* client_ = nullptr;
};

} // namespace

std::unique_ptr<IDeviceBackend> make_platform_backend() {
    auto b = std::make_unique<WasapiBackend>();
    if (!b->ok()) return nullptr;
    return b;
}

} // namespace res::device
