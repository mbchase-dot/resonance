#pragma once
// Shared Win32/COM helpers for the device layer's Windows code. Include only from win/*.cpp.

#include <windows.h>

#include <mmdeviceapi.h> // brings in propsys.h; must precede the PKEY headers below
#include <propkeydef.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <mmreg.h>

#include <optional>
#include <string>
#include <utility>

#include "res/device/device.hpp"

namespace res::device::win {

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

inline std::string to_utf8(const wchar_t* w) {
    if (!w || !*w) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

inline std::wstring to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring w(static_cast<std::size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

inline State to_state(DWORD s) {
    switch (s) {
    case DEVICE_STATE_ACTIVE: return State::Active;
    case DEVICE_STATE_DISABLED: return State::Disabled;
    case DEVICE_STATE_UNPLUGGED: return State::Unplugged;
    default: return State::NotPresent;
    }
}

inline const char* form_factor_name(UINT v) {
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

inline std::optional<PcmFormat> from_waveformat(const WAVEFORMATEX* wf) {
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

inline DWORD default_channel_mask(WORD channels) {
    switch (channels) {
    case 1: return KSAUDIO_SPEAKER_MONO;
    case 2: return KSAUDIO_SPEAKER_STEREO;
    case 4: return KSAUDIO_SPEAKER_QUAD;
    case 6: return KSAUDIO_SPEAKER_5POINT1;
    case 8: return KSAUDIO_SPEAKER_7POINT1_SURROUND;
    default: return 0;
    }
}

inline WAVEFORMATEXTENSIBLE to_waveformat(const PcmFormat& f) {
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

} // namespace res::device::win
