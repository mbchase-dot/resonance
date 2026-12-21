// Spike S1: minimal system-effect APO. Applies a fixed -6 dB gain to 32-bit float audio,
// publishes counters in a Global\ shared-memory section, and logs its life cycle to
// C:\ProgramData\ResonanceS1\apo.log. Not product code: it answers "does an unsigned,
// non-WHQL sAPO registered through endpoint FX properties load, and can it share memory
// with a normal user process?" (docs/spikes/S1-apo.md).

#include "apo_abi.hpp"

#include <ks.h>
#include <ksmedia.h>
#include <sddl.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <new>

namespace res::apo {

HMODULE g_module = nullptr;
std::atomic<long> g_objects{0};
std::atomic<long> g_locks{0};

void s1_log(const wchar_t* fmt, ...) {
    wchar_t msg[768];
    va_list ap;
    va_start(ap, fmt);
    std::vswprintf(msg, 768, fmt, ap);
    va_end(ap);
    wchar_t exe[MAX_PATH] = L"?";
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t line[1200];
    std::swprintf(line, 1200, L"%02u:%02u:%02u.%03u pid %lu (%ls): %ls\r\n", st.wHour, st.wMinute, st.wSecond,
                  st.wMilliseconds, GetCurrentProcessId(), exe, msg);
    OutputDebugStringW(line);
    CreateDirectoryW(L"C:\\ProgramData\\ResonanceS1", nullptr);
    HANDLE f = CreateFileW(L"C:\\ProgramData\\ResonanceS1\\apo.log", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    char utf8[2400];
    const int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof utf8, nullptr, nullptr);
    DWORD written = 0;
    if (n > 1) WriteFile(f, utf8, static_cast<DWORD>(n - 1), &written, nullptr);
    CloseHandle(f);
}

bool is_float32(IResAudioMediaType* t) {
    if (!t) return false;
    UncompressedAudioFormat u{};
    if (FAILED(t->GetUncompressedAudioFormat(&u))) return false;
    return IsEqualGUID(u.guidFormatType, kSubtypeIeeeFloat) && u.dwBytesPerSampleContainer == 4 &&
           u.dwValidBitsPerSample == 32;
}

class S1Apo final : public IResAudioProcessingObject,
                    public IResAudioProcessingObjectRT,
                    public IResAudioProcessingObjectConfiguration,
                    public IResAudioSystemEffects2 {
public:
    // The audio engine creates APOs aggregated (it passes an outer IUnknown), so this
    // object implements COM aggregation: a non-delegating inner IUnknown, and public
    // IUnknown methods that delegate to the outer object (or to the inner one when not
    // aggregated).
    explicit S1Apo(IUnknown* outer) : inner_(this), outer_(outer ? outer : &inner_) { g_objects.fetch_add(1); }
    ~S1Apo() {
        close_section();
        g_objects.fetch_sub(1);
    }
    IUnknown* inner() noexcept { return &inner_; }

    // IUnknown (delegating)
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override { return outer_->QueryInterface(iid, out); }
    ULONG STDMETHODCALLTYPE AddRef() override { return outer_->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return outer_->Release(); }

    // IAudioProcessingObject
    HRESULT STDMETHODCALLTYPE Reset() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetLatency(HNSTIME_T* t) override {
        if (!t) return E_POINTER;
        *t = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRegistrationProperties(ApoRegProperties** props) override {
        if (!props) return E_POINTER;
        auto* p = static_cast<ApoRegProperties*>(CoTaskMemAlloc(sizeof(ApoRegProperties)));
        if (!p) return E_OUTOFMEMORY;
        fill_reg_properties(*p);
        *props = p;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Initialize(UINT32 cb, BYTE* data) override {
        s1_log(L"Initialize(cbDataSize=%u, data=%ls)", cb, data ? L"yes" : L"null");
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsInputFormatSupported(IResAudioMediaType* opposite, IResAudioMediaType* requested,
                                                     IResAudioMediaType** supported) override {
        return check_format(opposite, requested, supported, L"input");
    }
    HRESULT STDMETHODCALLTYPE IsOutputFormatSupported(IResAudioMediaType* opposite, IResAudioMediaType* requested,
                                                      IResAudioMediaType** supported) override {
        return check_format(opposite, requested, supported, L"output");
    }
    HRESULT STDMETHODCALLTYPE GetInputChannelCount(UINT32* count) override {
        if (!count) return E_POINTER;
        *count = channels_;
        return S_OK;
    }

    // IAudioProcessingObjectRT (real-time thread: no allocation, locks or I/O)
    void STDMETHODCALLTYPE APOProcess(UINT32 numIn, APO_CONNECTION_PROPERTY** in, UINT32 numOut,
                                      APO_CONNECTION_PROPERTY** out) override {
        if (numIn < 1 || numOut < 1 || !in || !out || !in[0] || !out[0]) return;
        APO_CONNECTION_PROPERTY& i = *in[0];
        APO_CONNECTION_PROPERTY& o = *out[0];
        const UINT32 frames = i.u32ValidFrameCount;
        auto* src = reinterpret_cast<float*>(i.pBuffer);
        auto* dst = reinterpret_cast<float*>(o.pBuffer);
        if (shared_) {
            InterlockedIncrement64(&shared_->process_calls);
            InterlockedAdd64(&shared_->frames, frames);
        }
        if (i.u32BufferFlags == BUFFER_SILENT) {
            if (shared_) InterlockedIncrement64(&shared_->silent_calls);
            if (dst != src && dst) std::memset(dst, 0, static_cast<size_t>(frames) * channels_ * sizeof(float));
            o.u32ValidFrameCount = frames;
            o.u32BufferFlags = BUFFER_SILENT;
            return;
        }
        const size_t n = static_cast<size_t>(frames) * channels_;
        float peak_in = 0, peak_out = 0;
        for (size_t k = 0; k < n; ++k) {
            const float x = src[k];
            const float y = x * kGain;
            dst[k] = y;
            peak_in = std::fmax(peak_in, std::fabs(x));
            peak_out = std::fmax(peak_out, std::fabs(y));
        }
        if (shared_) {
            shared_->last_peak_in = peak_in;
            shared_->last_peak_out = peak_out;
        }
        o.u32ValidFrameCount = frames;
        o.u32BufferFlags = BUFFER_VALID;
    }
    UINT32 STDMETHODCALLTYPE CalcInputFrames(UINT32 f) override { return f; }
    UINT32 STDMETHODCALLTYPE CalcOutputFrames(UINT32 f) override { return f; }

    // IAudioProcessingObjectConfiguration
    HRESULT STDMETHODCALLTYPE LockForProcess(UINT32 numIn, ApoConnectionDescriptor** in, UINT32 numOut,
                                             ApoConnectionDescriptor** out) override {
        if (locked_) return kApoErrAlreadyLocked;
        if (numIn < 1 || numOut < 1 || !in || !out || !in[0] || !out[0]) return E_INVALIDARG;
        UncompressedAudioFormat u{};
        if (!in[0]->pFormat || FAILED(in[0]->pFormat->GetUncompressedAudioFormat(&u))) return E_INVALIDARG;
        channels_ = u.dwSamplesPerFrame;
        rate_ = static_cast<UINT32>(u.fFramesPerSecond);
        locked_ = true;
        open_section();
        if (shared_) {
            shared_->channels = channels_;
            shared_->sample_rate = rate_;
            shared_->lock_count++;
        }
        s1_log(L"LockForProcess: %u ch, %u Hz, float=%d, max frames %u, shared memory %ls", channels_, rate_,
               is_float32(in[0]->pFormat) ? 1 : 0, in[0]->u32MaxFrameCount, section_status_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UnlockForProcess() override {
        if (!locked_) return kApoErrNotLocked;
        locked_ = false;
        s1_log(L"UnlockForProcess");
        return S_OK;
    }

    // IAudioSystemEffects2: no user-visible effects to report.
    HRESULT STDMETHODCALLTYPE GetEffectsList(GUID** ids, UINT* count, HANDLE) override {
        if (!ids || !count) return E_POINTER;
        *ids = nullptr;
        *count = 0;
        return S_OK;
    }

    static void fill_reg_properties(ApoRegProperties& p) {
        ZeroMemory(&p, sizeof p);
        p.clsid = kS1Clsid;
        p.Flags = kApoFlagDefault | kApoFlagInplace;
        wcscpy_s(p.szFriendlyName, L"Resonance S1 test APO (-6 dB)");
        wcscpy_s(p.szCopyrightInfo, L"Resonance project");
        p.u32MajorVersion = 1;
        p.u32MinorVersion = 0;
        p.u32MinInputConnections = 1;
        p.u32MaxInputConnections = 1;
        p.u32MinOutputConnections = 1;
        p.u32MaxOutputConnections = 1;
        p.u32MaxInstances = 0xFFFFFFFF;
        p.u32NumAPOInterfaces = 1;
        p.iidAPOInterfaceList[0] = iid_of<IResAudioProcessingObject>();
    }

private:
    struct Inner final : public IUnknown {
        explicit Inner(S1Apo* o) : self(o) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override { return self->nd_query(iid, out); }
        ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(self->refs_.fetch_add(1) + 1); }
        ULONG STDMETHODCALLTYPE Release() override {
            const long r = self->refs_.fetch_sub(1) - 1;
            if (r == 0) delete self;
            return static_cast<ULONG>(r);
        }
        S1Apo* self;
    };

    HRESULT nd_query(REFIID iid, void** out) {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (IsEqualIID(iid, IID_IUnknown)) {
            *out = &inner_;
            inner_.AddRef();
            return S_OK;
        }
        if (IsEqualIID(iid, iid_of<IResAudioProcessingObject>()))
            *out = static_cast<IResAudioProcessingObject*>(this);
        else if (IsEqualIID(iid, iid_of<IResAudioProcessingObjectRT>()))
            *out = static_cast<IResAudioProcessingObjectRT*>(this);
        else if (IsEqualIID(iid, iid_of<IResAudioProcessingObjectConfiguration>()))
            *out = static_cast<IResAudioProcessingObjectConfiguration*>(this);
        else if (IsEqualIID(iid, iid_of<IResAudioSystemEffects>()) || IsEqualIID(iid, iid_of<IResAudioSystemEffects2>()))
            *out = static_cast<IResAudioSystemEffects2*>(this);
        else
            return E_NOINTERFACE;
        AddRef(); // through the outer object, as COM aggregation requires
        return S_OK;
    }

    static constexpr float kGain = 0.50118723f; // -6 dB

    HRESULT check_format(IResAudioMediaType* opposite, IResAudioMediaType* requested, IResAudioMediaType** supported,
                         const wchar_t* which) {
        if (!requested || !supported) return E_POINTER;
        *supported = nullptr;
        UncompressedAudioFormat u{};
        requested->GetUncompressedAudioFormat(&u);
        bool ok = is_float32(requested);
        if (ok && opposite) {
            UncompressedAudioFormat v{};
            if (SUCCEEDED(opposite->GetUncompressedAudioFormat(&v)))
                ok = v.dwSamplesPerFrame == u.dwSamplesPerFrame && v.fFramesPerSecond == u.fFramesPerSecond &&
                     is_float32(opposite);
        }
        s1_log(L"Is%lsFormatSupported: %u ch, %.0f Hz, %u-bit container -> %ls", which, u.dwSamplesPerFrame,
               static_cast<double>(u.fFramesPerSecond), u.dwBytesPerSampleContainer * 8, ok ? L"yes" : L"no");
        if (!ok) return kApoErrFormatNotSupported;
        requested->AddRef();
        *supported = requested;
        return S_OK;
    }

    void open_section() {
        if (shared_) return;
        // SYSTEM, LocalService and admins: full; interactive users: read/write. Low mandatory
        // label with no-write-up, so a medium-integrity user process may write.
        PSECURITY_DESCRIPTOR sd = nullptr;
        const wchar_t* sddl = L"D:(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;BA)(A;;GRGW;;;IU)S:(ML;;NW;;;LW)";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr)) {
            std::swprintf(section_status_, 96, L"FAILED (SDDL, error %lu)", GetLastError());
            return;
        }
        SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
        section_ = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(S1Shared), kS1SectionGlobal);
        const DWORD err = GetLastError();
        LocalFree(sd);
        if (!section_) {
            std::swprintf(section_status_, 96, L"FAILED (Global\\ResonanceS1, error %lu)", err);
            return;
        }
        shared_ = static_cast<S1Shared*>(MapViewOfFile(section_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(S1Shared)));
        if (!shared_) {
            std::swprintf(section_status_, 96, L"FAILED (map, error %lu)", GetLastError());
            return;
        }
        if (err != ERROR_ALREADY_EXISTS) ZeroMemory(shared_, sizeof(S1Shared));
        shared_->magic = S1Shared::kMagic;
        shared_->version = 1;
        shared_->pid = GetCurrentProcessId();
        shared_->gain = kGain;
        std::swprintf(section_status_, 96, L"OK (Global\\ResonanceS1%ls)", err == ERROR_ALREADY_EXISTS ? L", reused" : L"");
    }
    void close_section() {
        if (shared_) UnmapViewOfFile(shared_);
        if (section_) CloseHandle(section_);
        shared_ = nullptr;
        section_ = nullptr;
    }

    std::atomic<long> refs_{1};
    Inner inner_;
    IUnknown* outer_;
    bool locked_ = false;
    UINT32 channels_ = 2;
    UINT32 rate_ = 48000;
    HANDLE section_ = nullptr;
    S1Shared* shared_ = nullptr;
    wchar_t section_status_[96] = L"not opened";
};

class Factory final : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_IClassFactory)) {
            *out = static_cast<IClassFactory*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        wchar_t iid_text[64] = L"?";
        StringFromGUID2(iid, iid_text, 64);
        if (outer && !IsEqualIID(iid, IID_IUnknown)) {
            s1_log(L"CreateInstance(aggregated, %ls) -> CLASS_E_NOAGGREGATION (COM rule)", iid_text);
            return CLASS_E_NOAGGREGATION;
        }
        auto* apo = new (std::nothrow) S1Apo(outer);
        if (!apo) return E_OUTOFMEMORY;
        HRESULT hr = S_OK;
        if (outer) {
            *out = apo->inner(); // starts with one reference, owned by the outer object
        } else {
            hr = apo->inner()->QueryInterface(iid, out);
            apo->inner()->Release();
        }
        s1_log(L"CreateInstance(%ls, %ls) -> 0x%08lX", outer ? L"aggregated" : L"plain", iid_text,
               static_cast<unsigned long>(hr));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) g_locks.fetch_add(1);
        else g_locks.fetch_sub(1);
        return S_OK;
    }
};

Factory g_factory;

LONG set_string(HKEY root, const wchar_t* path, const wchar_t* name, const wchar_t* value) {
    HKEY k;
    LONG r = RegCreateKeyExW(root, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr);
    if (r != ERROR_SUCCESS) return r;
    r = RegSetValueExW(k, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value),
                       static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    return r;
}
LONG set_dword(HKEY root, const wchar_t* path, const wchar_t* name, DWORD value) {
    HKEY k;
    LONG r = RegCreateKeyExW(root, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr);
    if (r != ERROR_SUCCESS) return r;
    r = RegSetValueExW(k, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof value);
    RegCloseKey(k);
    return r;
}

} // namespace res::apo

using namespace res::apo;

extern "C" BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = inst;
        DisableThreadLibraryCalls(inst);
        s1_log(L"DLL loaded");
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (!IsEqualCLSID(clsid, kS1Clsid)) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(iid, out);
}

STDAPI DllCanUnloadNow() {
    return (g_objects.load() == 0 && g_locks.load() == 0) ? S_OK : S_FALSE;
}

// Registers the COM class and the APO description (what RegisterAPO in the SDK library
// writes). Attaching the APO to an endpoint is a separate step (s1tool attach).
STDAPI DllRegisterServer() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_module, path, MAX_PATH);
    wchar_t key[256];
    std::swprintf(key, 256, L"SOFTWARE\\Classes\\CLSID\\%ls", kS1ClsidString);
    LONG r = set_string(HKEY_LOCAL_MACHINE, key, nullptr, L"Resonance S1 test APO");
    std::swprintf(key, 256, L"SOFTWARE\\Classes\\CLSID\\%ls\\InprocServer32", kS1ClsidString);
    if (r == ERROR_SUCCESS) r = set_string(HKEY_LOCAL_MACHINE, key, nullptr, path);
    if (r == ERROR_SUCCESS) r = set_string(HKEY_LOCAL_MACHINE, key, L"ThreadingModel", L"Both");

    ApoRegProperties p;
    S1Apo::fill_reg_properties(p);
    std::swprintf(key, 256, L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\%ls", kS1ClsidString);
    wchar_t iid[64];
    StringFromGUID2(p.iidAPOInterfaceList[0], iid, 64);
    if (r == ERROR_SUCCESS) r = set_string(HKEY_LOCAL_MACHINE, key, L"FriendlyName", p.szFriendlyName);
    if (r == ERROR_SUCCESS) r = set_string(HKEY_LOCAL_MACHINE, key, L"Copyright", p.szCopyrightInfo);
    if (r == ERROR_SUCCESS) r = set_dword(HKEY_LOCAL_MACHINE, key, L"MajorVersion", p.u32MajorVersion);
    if (r == ERROR_SUCCESS) r = set_dword(HKEY_LOCAL_MACHINE, key, L"MinorVersion", p.u32MinorVersion);
    if (r == ERROR_SUCCESS) r = set_dword(HKEY_LOCAL_MACHINE, key, L"Flags", p.Flags);
    if (r == ERROR_SUCCESS) r = set_dword(HKEY_LOCAL_MACHINE, key, L"MinInputConnections", p.u32MinInputConnections);
    if (r == ERROR_SUCCESS) r = set_dword(HKEY_LOCAL_MACHINE, key, L"MaxInputConnections", p.u32MaxInputConnections);
    if (r == ERROR_SUCCESS) r = set_dword(HKEY_LOCAL_MACHINE, key, L"MinOutputConnections", p.u32MinOutputConnections);
    if (r == ERROR_SUCCESS) r = set_dword(HKEY_LOCAL_MACHINE, key, L"MaxOutputConnections", p.u32MaxOutputConnections);
    if (r == ERROR_SUCCESS) r = set_dword(HKEY_LOCAL_MACHINE, key, L"MaxInstances", p.u32MaxInstances);
    if (r == ERROR_SUCCESS) r = set_dword(HKEY_LOCAL_MACHINE, key, L"NumAPOInterfaces", p.u32NumAPOInterfaces);
    if (r == ERROR_SUCCESS) r = set_string(HKEY_LOCAL_MACHINE, key, L"APOInterface0", iid);
    s1_log(L"DllRegisterServer -> %ld", r);
    return r == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(static_cast<DWORD>(r));
}

STDAPI DllUnregisterServer() {
    wchar_t key[256];
    std::swprintf(key, 256, L"SOFTWARE\\Classes\\CLSID\\%ls", kS1ClsidString);
    const LONG a = RegDeleteTreeW(HKEY_LOCAL_MACHINE, key);
    std::swprintf(key, 256, L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\%ls", kS1ClsidString);
    const LONG b = RegDeleteTreeW(HKEY_LOCAL_MACHINE, key);
    s1_log(L"DllUnregisterServer -> %ld, %ld", a, b);
    const bool ok = (a == ERROR_SUCCESS || a == ERROR_FILE_NOT_FOUND) && (b == ERROR_SUCCESS || b == ERROR_FILE_NOT_FOUND);
    return ok ? S_OK : E_FAIL;
}
