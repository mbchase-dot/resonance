// s1tool: spike S1 helper (test VM only). Attaches/detaches the S1 test APO to an output
// endpoint with an exact backup, reads the APO's shared-memory counters, and measures
// the level of a test tone through the device.
//
//   s1tool list
//   s1tool attach  <n|default> [efx|mfx|sfx|gfx|lfx] --yes   (admin)
//   s1tool detach  <n|default> --yes                         (admin; restores the backup)
//   s1tool status                                            (reads Global\ResonanceS1)
//   s1tool tone    <n|default> [capture-name-part] [seconds]  (plays 1 kHz at -12 dBFS)
//
// attach backs up every FX value it may touch, plus the key's owner/permissions if it had
// to take ownership, into s1-backup-<endpoint guid>.txt. detach puts all of it back.

#include <windows.h>

#include <initguid.h> // define the PKEY/KSDATAFORMAT constants in this file
#include <mmdeviceapi.h>
#include <propkeydef.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <aclapi.h>
#include <ksmedia.h>
#include <sddl.h>

#include <cmath>
#include <cstdio>
#include <cwchar>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "apo_abi.hpp"

namespace res::s1tool {

template <typename T>
struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
    T** put() { if (p) { p->Release(); p = nullptr; } return &p; }
};

struct Endpoint {
    std::wstring id, name;
};

const wchar_t* kFxTitle = L"{b725f130-47ef-101a-a5f1-02608c9eebac},10";
const wchar_t* kDisableSysFx = L"{1da5d803-d492-4edd-8c23-e0c0ffee7f0e},5";
const wchar_t* kDefaultMode = L"{C18E2F7E-933D-4965-B7D1-1EEF228D2AF3}";
const wchar_t* kRenderRoot = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render\\";

std::wstring fx_value(int pid) { return L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d}," + std::to_wstring(pid); }
std::wstring mode_value(int pid) { return L"{d3993a3f-99c2-4402-b5ec-a92a0367664b}," + std::to_wstring(pid); }

// Every value attach may change: all FX slots, their processing modes, title, sysfx switch.
std::vector<std::wstring> touched_values() {
    std::vector<std::wstring> v;
    for (int pid : {1, 2, 3, 5, 6, 7, 13, 14, 15}) v.push_back(fx_value(pid));
    for (int pid : {5, 6, 7}) v.push_back(mode_value(pid));
    v.push_back(kFxTitle);
    v.push_back(kDisableSysFx);
    return v;
}

std::vector<Endpoint> render_endpoints(IMMDeviceEnumerator* en, int& default_index) {
    std::vector<Endpoint> out;
    default_index = -1;
    Com<IMMDeviceCollection> col;
    if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, col.put()))) return out;
    std::wstring def;
    Com<IMMDevice> d;
    if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, d.put()))) {
        LPWSTR id = nullptr;
        d->GetId(&id);
        if (id) { def = id; CoTaskMemFree(id); }
    }
    UINT n = 0;
    col->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        Com<IMMDevice> dev;
        if (FAILED(col->Item(i, dev.put()))) continue;
        Endpoint e;
        LPWSTR id = nullptr;
        dev->GetId(&id);
        if (id) { e.id = id; CoTaskMemFree(id); }
        Com<IPropertyStore> ps;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, ps.put()))) {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) e.name = v.pwszVal;
            PropVariantClear(&v);
        }
        if (e.id == def) default_index = static_cast<int>(out.size());
        out.push_back(e);
    }
    return out;
}

bool pick(IMMDeviceEnumerator* en, const wchar_t* sel, Endpoint& out) {
    int def = -1;
    const auto eps = render_endpoints(en, def);
    int idx = -1;
    if (_wcsicmp(sel, L"default") == 0) idx = def;
    else idx = _wtoi(sel);
    if (idx < 0 || idx >= static_cast<int>(eps.size())) {
        std::wprintf(L"No such output device '%ls'. Run: s1tool list\n", sel);
        return false;
    }
    out = eps[static_cast<size_t>(idx)];
    return true;
}

std::wstring endpoint_guid(const std::wstring& id) {
    const auto dot = id.rfind(L'.');
    return dot == std::wstring::npos ? id : id.substr(dot + 1);
}

bool enable_privilege(const wchar_t* name) {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return false;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    bool ok = LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid) &&
              AdjustTokenPrivileges(tok, FALSE, &tp, sizeof tp, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
    CloseHandle(tok);
    return ok;
}

std::wstring key_sddl(const std::wstring& object) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(object.c_str(), SE_REGISTRY_KEY, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, nullptr, nullptr, &sd) != ERROR_SUCCESS)
        return {};
    LPWSTR s = nullptr;
    std::wstring out;
    if (ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, SDDL_REVISION_1,
                                                             OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &s, nullptr)) {
        out = s;
        LocalFree(s);
    }
    LocalFree(sd);
    return out;
}

// Takes ownership of a registry key for Administrators and grants them full control.
bool make_writable(const std::wstring& object) {
    enable_privilege(SE_TAKE_OWNERSHIP_NAME);
    enable_privilege(SE_RESTORE_NAME);
    PSID admins = nullptr;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    if (!AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admins))
        return false;
    std::vector<wchar_t> name(object.begin(), object.end());
    name.push_back(0);
    DWORD r = SetNamedSecurityInfoW(name.data(), SE_REGISTRY_KEY, OWNER_SECURITY_INFORMATION, admins, nullptr, nullptr, nullptr);
    if (r == ERROR_SUCCESS) {
        PACL old_dacl = nullptr, new_dacl = nullptr;
        PSECURITY_DESCRIPTOR sd = nullptr;
        r = GetNamedSecurityInfoW(name.data(), SE_REGISTRY_KEY, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old_dacl,
                                  nullptr, &sd);
        if (r == ERROR_SUCCESS) {
            EXPLICIT_ACCESSW ea{};
            ea.grfAccessPermissions = KEY_ALL_ACCESS;
            ea.grfAccessMode = GRANT_ACCESS;
            ea.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
            ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
            ea.Trustee.TrusteeType = TRUSTEE_IS_GROUP;
            ea.Trustee.ptstrName = static_cast<LPWSTR>(admins);
            r = SetEntriesInAclW(1, &ea, old_dacl, &new_dacl);
            if (r == ERROR_SUCCESS)
                r = SetNamedSecurityInfoW(name.data(), SE_REGISTRY_KEY, DACL_SECURITY_INFORMATION, nullptr, nullptr, new_dacl, nullptr);
            if (new_dacl) LocalFree(new_dacl);
            LocalFree(sd);
        }
    }
    FreeSid(admins);
    return r == ERROR_SUCCESS;
}

bool restore_sddl(const std::wstring& object, const std::wstring& sddl) {
    enable_privilege(SE_TAKE_OWNERSHIP_NAME);
    enable_privilege(SE_RESTORE_NAME);
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) return false;
    PSID owner = nullptr;
    PACL dacl = nullptr;
    BOOL d1 = FALSE, present = FALSE, d2 = FALSE;
    GetSecurityDescriptorOwner(sd, &owner, &d1);
    GetSecurityDescriptorDacl(sd, &present, &dacl, &d2);
    std::vector<wchar_t> name(object.begin(), object.end());
    name.push_back(0);
    // DACL first (while we still own the key), then the original owner.
    DWORD r = SetNamedSecurityInfoW(name.data(), SE_REGISTRY_KEY, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                    nullptr, nullptr, dacl, nullptr);
    if (r == ERROR_SUCCESS)
        r = SetNamedSecurityInfoW(name.data(), SE_REGISTRY_KEY, OWNER_SECURITY_INFORMATION, owner, nullptr, nullptr, nullptr);
    LocalFree(sd);
    return r == ERROR_SUCCESS;
}

std::string hex(const BYTE* p, DWORD n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (DWORD i = 0; i < n; ++i) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
    return s;
}
std::vector<BYTE> unhex(const std::string& s) {
    std::vector<BYTE> v;
    for (size_t i = 0; i + 1 < s.size(); i += 2) v.push_back(static_cast<BYTE>(std::stoi(s.substr(i, 2), nullptr, 16)));
    return v;
}
std::string narrow(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) s += static_cast<char>(c < 128 ? c : '?');
    return s;
}
std::wstring widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

int attach(const Endpoint& ep, const std::wstring& mode) {
    const std::wstring guid = endpoint_guid(ep.id);
    const std::wstring dev_key = kRenderRoot + guid;
    const std::wstring fx_key = dev_key + L"\\FxProperties";
    const std::wstring backup = L"s1-backup-" + guid + L".txt";
    if (GetFileAttributesW(backup.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::wprintf(L"A backup for this device already exists (%ls). Run detach first.\n", backup.c_str());
        return 2;
    }
    std::wstring dev_sddl_before, fx_sddl_before;
    bool took_dev = false, took_fx = false;

    HKEY fx = nullptr;
    bool existed = RegOpenKeyExW(HKEY_LOCAL_MACHINE, fx_key.c_str(), 0, KEY_QUERY_VALUE, &fx) == ERROR_SUCCESS;
    if (fx) RegCloseKey(fx);
    fx = nullptr;

    // Back up values first (read access is enough).
    std::ostringstream bk;
    bk << "device " << narrow(ep.name) << "\n";
    bk << "fx_key_existed " << (existed ? 1 : 0) << "\n";
    if (existed && RegOpenKeyExW(HKEY_LOCAL_MACHINE, fx_key.c_str(), 0, KEY_QUERY_VALUE, &fx) == ERROR_SUCCESS) {
        for (const auto& name : touched_values()) {
            DWORD type = 0, size = 0;
            if (RegQueryValueExW(fx, name.c_str(), nullptr, &type, nullptr, &size) != ERROR_SUCCESS) continue;
            std::vector<BYTE> data(size);
            RegQueryValueExW(fx, name.c_str(), nullptr, &type, data.data(), &size);
            bk << "value " << narrow(name) << " " << type << " " << hex(data.data(), size) << "\n";
        }
        RegCloseKey(fx);
        fx = nullptr;
    }

    const std::wstring dev_obj = L"MACHINE\\" + dev_key, fx_obj = L"MACHINE\\" + fx_key;
    auto open_fx = [&]() {
        DWORD disp = 0;
        return RegCreateKeyExW(HKEY_LOCAL_MACHINE, fx_key.c_str(), 0, nullptr, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &fx, &disp);
    };
    LONG r = open_fx();
    if (r == ERROR_ACCESS_DENIED) {
        std::wprintf(L"Access denied on the endpoint key: taking ownership for Administrators (restored on detach).\n");
        if (!existed) {
            dev_sddl_before = key_sddl(dev_obj);
            took_dev = make_writable(dev_obj);
        } else {
            fx_sddl_before = key_sddl(fx_obj);
            took_fx = make_writable(fx_obj);
        }
        r = open_fx();
    }
    if (took_dev) bk << "dev_sddl " << narrow(dev_sddl_before) << "\n";
    if (took_fx) bk << "fx_sddl " << narrow(fx_sddl_before) << "\n";
    {
        std::ofstream f(narrow(backup), std::ios::binary);
        f << bk.str();
    }
    if (r != ERROR_SUCCESS) {
        std::wprintf(L"Cannot open %ls for writing (error %ld). Nothing written; backup kept for detach.\n", fx_key.c_str(), r);
        return 3;
    }

    int slot = 7;
    if (mode == L"lfx") slot = 1;
    else if (mode == L"gfx") slot = 2;
    else if (mode == L"sfx") slot = 5;
    else if (mode == L"mfx") slot = 6;
    auto set_sz = [&](const std::wstring& name, const std::wstring& v, DWORD type) {
        std::vector<wchar_t> buf(v.begin(), v.end());
        buf.push_back(0);
        if (type == REG_MULTI_SZ) buf.push_back(0);
        return RegSetValueExW(fx, name.c_str(), 0, type, reinterpret_cast<const BYTE*>(buf.data()),
                              static_cast<DWORD>(buf.size() * sizeof(wchar_t)));
    };
    r = set_sz(fx_value(slot), apo::kS1ClsidString, REG_SZ);
    if (r == ERROR_SUCCESS && slot >= 5) r = set_sz(mode_value(slot), kDefaultMode, REG_MULTI_SZ);
    if (r == ERROR_SUCCESS) r = set_sz(kFxTitle, L"Resonance S1 test", REG_SZ);
    RegDeleteValueW(fx, kDisableSysFx); // make sure enhancements are on
    RegCloseKey(fx);
    std::wprintf(L"attach %ls (%ls slot) on '%ls': %ls\n", apo::kS1ClsidString, mode.c_str(), ep.name.c_str(),
                 r == ERROR_SUCCESS ? L"written" : L"FAILED");
    std::wprintf(L"Backup: %ls. Restart the audio service for Windows to load it.\n", backup.c_str());
    return r == ERROR_SUCCESS ? 0 : 4;
}

int detach(const Endpoint& ep) {
    const std::wstring guid = endpoint_guid(ep.id);
    const std::wstring dev_key = kRenderRoot + guid;
    const std::wstring fx_key = dev_key + L"\\FxProperties";
    const std::wstring backup = L"s1-backup-" + guid + L".txt";
    std::ifstream f(narrow(backup), std::ios::binary);
    if (!f) {
        std::wprintf(L"No backup %ls: nothing to restore.\n", backup.c_str());
        return 2;
    }
    bool existed = true;
    std::string dev_sddl, fx_sddl;
    struct Val { std::wstring name; DWORD type; std::vector<BYTE> data; };
    std::vector<Val> vals;
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream is(line);
        std::string tag;
        is >> tag;
        if (tag == "fx_key_existed") { int e; is >> e; existed = e != 0; }
        else if (tag == "dev_sddl") is >> dev_sddl;
        else if (tag == "fx_sddl") is >> fx_sddl;
        else if (tag == "value") {
            std::string name, data;
            DWORD type;
            is >> name >> type >> data;
            vals.push_back({widen(name), type, unhex(data)});
        }
    }
    f.close();
    LONG r = ERROR_SUCCESS;
    if (!existed) {
        r = RegDeleteTreeW(HKEY_LOCAL_MACHINE, fx_key.c_str());
        if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
    } else {
        HKEY fx;
        r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, fx_key.c_str(), 0, KEY_SET_VALUE, &fx);
        if (r == ERROR_SUCCESS) {
            for (const auto& name : touched_values()) RegDeleteValueW(fx, name.c_str());
            for (const auto& v : vals)
                RegSetValueExW(fx, v.name.c_str(), 0, v.type, v.data.data(), static_cast<DWORD>(v.data.size()));
            RegCloseKey(fx);
        }
    }
    bool acl_ok = true;
    if (!fx_sddl.empty()) acl_ok = restore_sddl(L"MACHINE\\" + fx_key, widen(fx_sddl)) && acl_ok;
    if (!dev_sddl.empty()) acl_ok = restore_sddl(L"MACHINE\\" + dev_key, widen(dev_sddl)) && acl_ok;
    std::wprintf(L"detach on '%ls': values %ls, permissions %ls\n", ep.name.c_str(), r == ERROR_SUCCESS ? L"restored" : L"FAILED",
                 acl_ok ? (dev_sddl.empty() && fx_sddl.empty() ? L"untouched" : L"restored") : L"FAILED");
    if (r == ERROR_SUCCESS && acl_ok) DeleteFileW(backup.c_str());
    return r == ERROR_SUCCESS && acl_ok ? 0 : 3;
}

int status() {
    HANDLE h = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, apo::kS1SectionGlobal);
    const wchar_t* access = L"read/write";
    if (!h) {
        h = OpenFileMappingW(FILE_MAP_READ, FALSE, apo::kS1SectionGlobal);
        access = L"read only";
    }
    if (!h) {
        std::wprintf(L"shared memory: not found (error %lu). The APO is not loaded, or could not create it.\n", GetLastError());
        return 1;
    }
    auto* s = static_cast<const apo::S1Shared*>(MapViewOfFile(h, FILE_MAP_READ, 0, 0, sizeof(apo::S1Shared)));
    if (!s) { std::wprintf(L"shared memory: map failed (%lu)\n", GetLastError()); CloseHandle(h); return 1; }
    std::wprintf(L"shared memory: opened %ls from this user process\n", access);
    std::wprintf(L"  magic ok: %ls, APO pid %lu, %u ch, %u Hz, locks %u\n", s->magic == apo::S1Shared::kMagic ? L"yes" : L"no",
                 s->pid, s->channels, s->sample_rate, s->lock_count);
    std::wprintf(L"  process calls %lld (silent %lld), frames %lld\n", s->process_calls, s->silent_calls, s->frames);
    std::wprintf(L"  last block peak in %.4f, out %.4f (ratio %.2f dB)\n", s->last_peak_in, s->last_peak_out,
                 s->last_peak_in > 0 ? 20.0 * std::log10(s->last_peak_out / s->last_peak_in) : 0.0);
    UnmapViewOfFile(s);
    CloseHandle(h);
    return 0;
}

// Plays a 1 kHz tone at -12 dBFS peak to the render device and records it from a capture
// device whose name contains `cap_part` (e.g. "CABLE Output"), or by loopback if empty.
int tone(IMMDeviceEnumerator* en, const Endpoint& ep, const std::wstring& cap_part, double seconds) {
    Com<IMMDevice> rdev, cdev;
    if (FAILED(en->GetDevice(ep.id.c_str(), rdev.put()))) return 2;
    bool loopback = cap_part.empty();
    std::wstring cap_name = L"loopback of " + ep.name;
    if (!loopback) {
        Com<IMMDeviceCollection> col;
        en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, col.put());
        UINT n = 0;
        if (col.p) col->GetCount(&n);
        for (UINT i = 0; i < n && !cdev.p; ++i) {
            Com<IMMDevice> d;
            col->Item(i, d.put());
            Com<IPropertyStore> ps;
            d->OpenPropertyStore(STGM_READ, ps.put());
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR && wcsstr(v.pwszVal, cap_part.c_str())) {
                cap_name = v.pwszVal;
                cdev.p = d.p;
                d.p = nullptr;
            }
            PropVariantClear(&v);
        }
        if (!cdev.p) { std::wprintf(L"No capture device containing '%ls'\n", cap_part.c_str()); return 2; }
    }
    Com<IAudioClient> rc, cc;
    rdev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(rc.put()));
    (loopback ? rdev : cdev)->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(cc.put()));
    WAVEFORMATEX *rf = nullptr, *cf = nullptr;
    rc->GetMixFormat(&rf);
    cc->GetMixFormat(&cf);
    auto is_float = [](const WAVEFORMATEX* w) {
        if (w->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
        if (w->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
            return IsEqualGUID(reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(w)->SubFormat, res::apo::kSubtypeIeeeFloat) != 0;
        return false;
    };
    if (!is_float(rf) || !is_float(cf)) { std::wprintf(L"Mix formats are not float; unsupported by this test.\n"); return 2; }
    const REFERENCE_TIME buf = 2000000; // 200 ms
    HRESULT hr = rc->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, buf, 0, rf, nullptr);
    if (SUCCEEDED(hr)) hr = cc->Initialize(AUDCLNT_SHAREMODE_SHARED, loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0, buf, 0, cf, nullptr);
    if (FAILED(hr)) { std::wprintf(L"Initialize failed 0x%08lX\n", static_cast<unsigned long>(hr)); return 2; }
    Com<IAudioRenderClient> render;
    Com<IAudioCaptureClient> capture;
    rc->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(render.put()));
    cc->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(capture.put()));
    UINT32 rbuf = 0;
    rc->GetBufferSize(&rbuf);
    const double fs = rf->nSamplesPerSec, amp = 0.25; // -12 dBFS peak
    const UINT32 rch = rf->nChannels, cch = cf->nChannels;
    std::vector<float> got;
    unsigned long long t = 0;
    cc->Start();
    rc->Start();
    const ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(seconds * 1000);
    while (GetTickCount64() < end) {
        UINT32 pad = 0;
        rc->GetCurrentPadding(&pad);
        const UINT32 room = rbuf - pad;
        BYTE* p = nullptr;
        if (room && SUCCEEDED(render->GetBuffer(room, &p))) {
            auto* fp = reinterpret_cast<float*>(p);
            for (UINT32 i = 0; i < room; ++i, ++t) {
                const float s = static_cast<float>(amp * std::sin(2 * 3.14159265358979 * 1000.0 * static_cast<double>(t) / fs));
                for (UINT32 c = 0; c < rch; ++c) fp[i * rch + c] = s;
            }
            render->ReleaseBuffer(room, 0);
        }
        UINT32 pkt = 0;
        while (SUCCEEDED(capture->GetNextPacketSize(&pkt)) && pkt) {
            BYTE* d = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(capture->GetBuffer(&d, &frames, &flags, nullptr, nullptr))) break;
            const auto* fp = reinterpret_cast<const float*>(d);
            for (UINT32 i = 0; i < frames; ++i) got.push_back((flags & AUDCLNT_BUFFERFLAGS_SILENT) ? 0.0f : fp[i * cch]);
            capture->ReleaseBuffer(frames);
        }
        Sleep(5);
    }
    rc->Stop();
    cc->Stop();
    CoTaskMemFree(rf);
    CoTaskMemFree(cf);
    // RMS of the second half (skip start-up), in dBFS; a -12 dBFS peak sine is -15.05 dBFS RMS.
    double sum = 0;
    size_t n = 0;
    for (size_t i = got.size() / 2; i < got.size(); ++i) { sum += double(got[i]) * got[i]; ++n; }
    const double rms_db = n ? 10 * std::log10(std::max(sum / double(n), 1e-20)) : -400;
    std::wprintf(L"tone: played 1 kHz at -12 dBFS peak (-15.05 dBFS RMS) to '%ls'\n", ep.name.c_str());
    std::wprintf(L"      recorded from '%ls': %zu frames, RMS %.2f dBFS (difference %.2f dB)\n", cap_name.c_str(), got.size(),
                 rms_db, rms_db + 15.05);
    return 0;
}

} // namespace res::s1tool

using namespace res::s1tool;

int wmain(int argc, wchar_t** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2) {
        std::wprintf(L"usage: s1tool list | attach <n|default> [efx|mfx|sfx|gfx|lfx] --yes | detach <n|default> --yes | status | "
                     L"tone <n|default> [capture-name-part] [seconds]\n");
        return 1;
    }
    const std::wstring cmd = argv[1];
    if (cmd == L"status") return status();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Com<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(en.put())))) {
        std::wprintf(L"Cannot create the device enumerator\n");
        return 1;
    }
    bool yes = false;
    for (int i = 2; i < argc; ++i) if (std::wstring(argv[i]) == L"--yes") yes = true;
    if (cmd == L"list") {
        int def = -1;
        const auto eps = render_endpoints(en.p, def);
        for (size_t i = 0; i < eps.size(); ++i)
            std::wprintf(L"%zu%ls %ls\n    %ls\n", i, static_cast<int>(i) == def ? L" (default)" : L"", eps[i].name.c_str(), eps[i].id.c_str());
        return 0;
    }
    if (argc < 3) { std::wprintf(L"missing device\n"); return 1; }
    Endpoint ep;
    if (!pick(en.p, argv[2], ep)) return 1;
    if ((cmd == L"attach" || cmd == L"detach") && !yes) {
        std::wprintf(L"%ls changes system audio settings. Add --yes to run it (test VM only).\n", cmd.c_str());
        return 1;
    }
    if (cmd == L"attach") return attach(ep, (argc > 3 && std::wstring(argv[3]) != L"--yes") ? argv[3] : L"efx");
    if (cmd == L"detach") return detach(ep);
    if (cmd == L"tone") return tone(en.p, ep, argc > 3 ? argv[3] : L"", argc > 4 ? _wtof(argv[4]) : 3.0);
    std::wprintf(L"unknown command\n");
    return 1;
}
