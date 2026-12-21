// Spike S2: two ways to change a render endpoint's shared-mode ("default") format.
// THIS CHANGES SYSTEM AUDIO SETTINGS. See docs/spikes/S2-format-set.md before using it.

#include "win_util.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

#include "res/device/format_writer.hpp"

// Declared at namespace scope with external linkage ON PURPOSE. Inside an anonymous namespace,
// GCC sees an abstract class that nothing in this translation unit derives from and concludes
// every virtual call on it is a pure-virtual call: at -O2/-O3 it replaced the calls with
// __cxa_pure_virtual and fell through into garbage, which is what crashed in the VM (DEP fault
// at the exe's own base address). The object really comes from AudioSes.dll via COM.
struct ResIPolicyConfig : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, BOOL, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX* endpoint, WAVEFORMATEX* mix) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, BOOL, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, BOOL, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, BOOL, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, BOOL) = 0;
};

namespace res::device {
namespace {

using namespace win;

// Undocumented interface used by the Windows Sound control panel. No contract from Microsoft:
// the vtable below matches what open-source projects (e.g. the com-policy-config crate,
// EarTrumpet, SoundSwitch) use on Windows 7 through 11. Method order matters; do not reorder.
// clang-format off
// {f8679f50-850a-41cf-9c72-430f290290c8}
const IID kIID_IPolicyConfig = {0xf8679f50, 0x850a, 0x41cf, {0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8}};
// {870af99c-171d-4f9e-af0d-e63df40c2bc9}
const CLSID kCLSID_PolicyConfigClient = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};
// clang-format on



std::string hr_text(HRESULT hr) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "HRESULT 0x%08lX", static_cast<unsigned long>(hr));
    std::string s = buf;
    if (hr == E_ACCESSDENIED) s += " (access denied: needs admin?)";
    if (hr == E_INVALIDARG) s += " (invalid argument / format rejected)";
    if (hr == E_NOINTERFACE) s += " (interface not available on this Windows build)";
    return s;
}

// Reads the endpoint's stored device format. Returns raw bytes for an exact restore.
std::vector<std::uint8_t> read_format_bytes(IMMDevice* dev) {
    ComPtr<IPropertyStore> props;
    if (FAILED(dev->OpenPropertyStore(STGM_READ, props.put()))) return {};
    PropVariant pv;
    if (FAILED(props->GetValue(PKEY_AudioEngine_DeviceFormat, &pv.v)) || pv.v.vt != VT_BLOB) return {};
    const auto* p = pv.v.blob.pBlobData;
    return {p, p + pv.v.blob.cbSize};
}

std::optional<PcmFormat> parse(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < sizeof(WAVEFORMATEX)) return std::nullopt;
    return from_waveformat(reinterpret_cast<const WAVEFORMATEX*>(bytes.data()));
}

class WinFormatWriter final : public IFormatWriter {
public:
    WinFormatWriter() {
        CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                         reinterpret_cast<void**>(enumerator_.put()));
    }
    bool ok() const { return static_cast<bool>(enumerator_); }

    WriteResult set_format(const std::string& device_id, const PcmFormat& format, WriteMethod method) override {
        WAVEFORMATEXTENSIBLE wf = to_waveformat(format);
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&wf);
        return write(device_id, std::vector<std::uint8_t>(bytes, bytes + sizeof wf), method);
    }

    WriteResult restore(const std::string& device_id, const std::vector<std::uint8_t>& backup,
                        WriteMethod method) override {
        if (backup.size() < sizeof(WAVEFORMATEX)) {
            WriteResult r;
            r.message = "backup is empty or too short";
            return r;
        }
        return write(device_id, backup, method);
    }

private:
    WriteResult write(const std::string& device_id, std::vector<std::uint8_t> fmt_bytes, WriteMethod method) {
        WriteResult r;
        const std::wstring wid = to_wide(device_id);
        ComPtr<IMMDevice> dev;
        HRESULT hr = enumerator_->GetDevice(wid.c_str(), dev.put());
        if (FAILED(hr)) {
            r.hresult = hr;
            r.message = "device not found: " + hr_text(hr);
            return r;
        }
        r.backup = read_format_bytes(dev.get());
        r.before = parse(r.backup);
        auto* target = reinterpret_cast<WAVEFORMATEX*>(fmt_bytes.data());

        if (method == WriteMethod::PolicyConfig) {
            ComPtr<ResIPolicyConfig> policy;
            hr = CoCreateInstance(kCLSID_PolicyConfigClient, nullptr, CLSCTX_ALL, kIID_IPolicyConfig,
                                  reinterpret_cast<void**>(policy.put()));
            if (FAILED(hr)) {
                r.hresult = hr;
                r.message = "IPolicyConfig unavailable: " + hr_text(hr);
                return r;
            }
            // Safety check before calling the setter: the interface is undocumented, and a wrong
            // vtable layout crashes (seen on Win11 build 26300 in the VM). Read the mix format
            // through IPolicyConfig and compare it with the documented IAudioClient value. If they
            // disagree, the layout is not what we think: stop without writing anything.
            WAVEFORMATEX* policy_mix = nullptr;
            hr = policy->GetMixFormat(wid.c_str(), &policy_mix);
            std::optional<PcmFormat> documented_mix;
            {
                ComPtr<IAudioClient> client;
                if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                            reinterpret_cast<void**>(client.put())))) {
                    WAVEFORMATEX* m = nullptr;
                    if (SUCCEEDED(client->GetMixFormat(&m))) {
                        documented_mix = from_waveformat(m);
                        CoTaskMemFree(m);
                    }
                }
            }
            const auto policy_mix_fmt = SUCCEEDED(hr) && policy_mix ? from_waveformat(policy_mix) : std::nullopt;
            if (policy_mix) CoTaskMemFree(policy_mix);
            if (!policy_mix_fmt || !documented_mix || !(*policy_mix_fmt == *documented_mix)) {
                r.hresult = FAILED(hr) ? hr : E_UNEXPECTED;
                r.message = "IPolicyConfig layout check failed (its GetMixFormat disagrees with IAudioClient); "
                            "not writing. " + hr_text(r.hresult);
                return r;
            }
            // Mix format: the engine's 32-bit float at the same rate and channel count.
            PcmFormat mix_fmt = parse(fmt_bytes).value_or(PcmFormat{});
            mix_fmt.container_bits = mix_fmt.valid_bits = 32;
            mix_fmt.type = SampleType::Float;
            WAVEFORMATEXTENSIBLE mix = to_waveformat(mix_fmt);
            hr = policy->SetDeviceFormat(wid.c_str(), target, reinterpret_cast<WAVEFORMATEX*>(&mix));
        } else {
            ComPtr<IPropertyStore> props;
            hr = dev->OpenPropertyStore(STGM_READWRITE, props.put());
            if (SUCCEEDED(hr)) {
                PROPVARIANT pv;
                PropVariantInit(&pv);
                pv.vt = VT_BLOB;
                pv.blob.cbSize = static_cast<ULONG>(fmt_bytes.size());
                pv.blob.pBlobData = fmt_bytes.data(); // not owned: do not PropVariantClear
                hr = props->SetValue(PKEY_AudioEngine_DeviceFormat, pv);
                if (SUCCEEDED(hr)) hr = props->Commit();
            }
        }

        r.hresult = hr;
        r.after = parse(read_format_bytes(dev.get()));
        r.ok = SUCCEEDED(hr);
        // The stored value changing is not enough: check that the running audio engine follows.
        if (r.ok && r.after) {
            for (int i = 0; i < 20; ++i) {
                ComPtr<IMMDevice> fresh;
                ComPtr<IAudioClient> client;
                WAVEFORMATEX* m = nullptr;
                if (SUCCEEDED(enumerator_->GetDevice(wid.c_str(), fresh.put())) &&
                    SUCCEEDED(fresh->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                              reinterpret_cast<void**>(client.put()))) &&
                    SUCCEEDED(client->GetMixFormat(&m))) {
                    r.engine_after = from_waveformat(m);
                    CoTaskMemFree(m);
                }
                if (r.engine_after && r.engine_after->sample_rate == r.after->sample_rate) {
                    r.engine_followed = true;
                    break;
                }
                Sleep(100);
            }
        }
        r.message = std::string(to_string(method)) + (r.ok ? ": write succeeded" : ": write failed: ") +
                    (r.ok ? "" : hr_text(hr));
        return r;
    }

    ComPtr<IMMDeviceEnumerator> enumerator_;
};

} // namespace

std::string describe_policy_config() {
    std::string out;
    char line[256];
    ComPtr<IUnknown> unk;
    HRESULT hr = CoCreateInstance(kCLSID_PolicyConfigClient, nullptr, CLSCTX_ALL, IID_IUnknown,
                                  reinterpret_cast<void**>(unk.put()));
    std::snprintf(line, sizeof line, "CoCreateInstance(PolicyConfigClient, IUnknown): %s\n", hr_text(hr).c_str());
    out += line;
    if (FAILED(hr)) return out;
    struct Known {
        const char* name;
        IID iid;
    };
    // clang-format off
    const Known known[] = {
        {"IPolicyConfig (Win7+)    {f8679f50-850a-41cf-9c72-430f290290c8}", kIID_IPolicyConfig},
        {"IPolicyConfigVista       {568b9108-44bf-40b4-9006-86afe5b5a620}", {0x568b9108, 0x44bf, 0x40b4, {0x90, 0x06, 0x86, 0xaf, 0xe5, 0xb5, 0xa6, 0x20}}},
        {"IPolicyConfig10_1        {ca286fc3-91fd-42c3-8e9b-caafa66242e3}", {0xca286fc3, 0x91fd, 0x42c3, {0x8e, 0x9b, 0xca, 0xaf, 0xa6, 0x62, 0x42, 0xe3}}},
        {"IPolicyConfig10          {00000000-0000-0000-c000-000000000046}?", {0x00000000, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}},
    };
    // clang-format on
    for (const auto& k : known) {
        void* p = nullptr;
        hr = unk->QueryInterface(k.iid, &p);
        std::snprintf(line, sizeof line, "QI %s: %s\n", k.name, hr_text(hr).c_str());
        out += line;
        if (SUCCEEDED(hr) && p) {
            // Print where each vtable slot points (module + offset) without calling it.
            void** vtbl = *reinterpret_cast<void***>(p);
            for (int i = 0; i < 16; ++i) {
                HMODULE mod = nullptr;
                char name[MAX_PATH] = "?";
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       static_cast<LPCSTR>(vtbl[i]), &mod) && mod) {
                    GetModuleFileNameA(mod, name, MAX_PATH);
                }
                const char* base = std::strrchr(name, '\\');
                std::snprintf(line, sizeof line, "    slot %2d: %p  %s+0x%llx\n", i, vtbl[i], base ? base + 1 : name,
                              mod ? static_cast<unsigned long long>(static_cast<const char*>(vtbl[i]) -
                                                                    reinterpret_cast<const char*>(mod))
                                  : 0ull);
                out += line;
            }
            static_cast<IUnknown*>(p)->Release();
        }
    }
    return out;
}

std::unique_ptr<IFormatWriter> make_platform_format_writer() {
    auto w = std::make_unique<WinFormatWriter>();
    if (!w->ok()) return nullptr;
    return w;
}

} // namespace res::device
