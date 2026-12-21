#include "s1_selftest.hpp"

#include "apo_abi.hpp"
#include "s1_env.hpp"
#include "s1_regfx.hpp"
#include "s1_run3.hpp"
#include "s1_security.hpp"

#include <atomic>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace res::s1 {

// Outer object for the aggregation test, at namespace scope like every COM class here.
struct SelftestOuter final : public IUnknown {
    IUnknown* inner = nullptr;
    LONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (IsEqualIID(iid, IID_IUnknown)) {
            *out = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        return inner ? inner->QueryInterface(iid, out) : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
    ULONG STDMETHODCALLTYPE Release() override { return static_cast<ULONG>(InterlockedDecrement(&refs)); }
};

// A fixed stereo 48 kHz float format.
struct SelftestFormat final : public apo::IResAudioMediaType {
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        *out = this;
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE IsCompressedFormat(BOOL* c) override {
        *c = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE IsEqual(apo::IResAudioMediaType*, DWORD* flags) override {
        *flags = 0;
        return S_OK;
    }
    const WAVEFORMATEX* STDMETHODCALLTYPE GetAudioFormat() override { return nullptr; }
    HRESULT STDMETHODCALLTYPE GetUncompressedAudioFormat(apo::UncompressedAudioFormat* f) override {
        *f = {apo::kSubtypeIeeeFloat, 2, 4, 32, 48000.0f, 3};
        return S_OK;
    }
};

namespace {

int g_failed = 0;
void check(bool ok, const wchar_t* what) {
    say(L"%ls  %ls", ok ? L"ok    " : L"FAILED", what);
    if (!ok) ++g_failed;
}

MachineFacts machine(bool hypervisor, const char* vendor, bool root, const wchar_t* maker, const wchar_t* product) {
    MachineFacts m;
    m.hypervisor_present = hypervisor;
    m.hypervisor_vendor = vendor;
    m.hyperv_root = root;
    m.manufacturer = maker;
    m.product = product;
    return m;
}

void test_vm_rule() {
    std::wstring why;
    auto vm = [&](const MachineFacts& m) { return is_test_vm(m, why); };
    check(vm(machine(true, "VBoxVBoxVBox", false, L"innotek GmbH", L"VirtualBox")), L"VirtualBox guest is accepted");
    check(vm(machine(true, "Microsoft Hv", false, L"Microsoft Corporation", L"Virtual Machine")), L"Hyper-V guest is accepted");
    check(!vm(machine(false, "", false, L"ASUS", L"ROG STRIX X870E")), L"plain PC is refused");
    check(!vm(machine(true, "Microsoft Hv", true, L"ASUS", L"ROG STRIX X870E")), L"PC with Hyper-V or Memory Integrity on is refused");
    check(!vm(machine(true, "Microsoft Hv", false, L"ASUS", L"ROG STRIX X870E")), L"PC whose hypervisor hides the host flag is refused");
    check(!vm(machine(true, "Microsoft Hv", false, L"Microsoft Corporation", L"Surface Laptop 5")), L"Surface is refused");
    check(!vm(machine(false, "", false, L"innotek GmbH", L"VirtualBox")), L"VirtualBox name without a hypervisor is refused");
    check(!vm(machine(true, "KVMKVMKVM", false, L"", L"")), L"unnamed machine is refused");
}

void test_registry_round_trip() {
    const std::wstring path = L"Software\\ResonanceS1Selftest";
    RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
    LONG e = 0;
    const RegTree nothing = read_tree(HKEY_CURRENT_USER, path, e);
    check(e == ERROR_SUCCESS && !nothing.exists, L"a missing key reads as missing");

    // Every value type FxProperties uses, an empty value, an unnamed value and nested subkeys.
    apply_changes(HKEY_CURRENT_USER, path, {{L"{a},1", REG_SZ, sz_data(L"{11111111-0000-0000-0000-000000000000}")},
                                            {L"{a},5", REG_MULTI_SZ, multi_sz_data({L"one", L"two"})},
                                            {L"{b},3", REG_DWORD, {1, 0, 0, 0}},
                                            {L"{c},9", REG_BINARY, {0x41, 0x00, 0x00, 0x00, 0xff}},
                                            {L"empty", REG_BINARY, {}},
                                            {L"", REG_SZ, sz_data(L"unnamed")}});
    apply_changes(HKEY_CURRENT_USER, path + L"\\{ctx}\\User", {{L"x", REG_SZ, sz_data(L"nested")}});
    const RegTree before = read_tree(HKEY_CURRENT_USER, path, e);
    check(e == ERROR_SUCCESS && before.keys.size() == 3 && before.keys.at(L"").values.size() == 6, L"the whole tree is read");
    check(diff_trees(before, read_tree(HKEY_CURRENT_USER, path, e)).empty(), L"reading twice gives no differences");

    wchar_t dir[MAX_PATH] = L"";
    GetTempPathW(MAX_PATH, dir);
    const std::wstring file = std::wstring(dir) + L"resonance-s1-selftest.txt";
    DeleteFileW(file.c_str());
    const Backup b{L"CABLE Input", L"{0.0.0.00000000}.{guid}", path, before};
    Backup loaded;
    check(save_backup(file, b) && load_backup(file, loaded) && loaded.tree == before && loaded.endpoint_id == b.endpoint_id &&
              loaded.key_path == path && loaded.selector == b.selector, L"the backup file reads back identical");
    check(!save_backup(file, b), L"an existing backup is never overwritten");
    check(GetFileAttributesW(backup_part(file).c_str()) == INVALID_FILE_ATTRIBUTES, L"no half-written backup is left behind");
    HANDLE f = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    SetFilePointer(f, -6, nullptr, FILE_END);
    SetEndOfFile(f);
    CloseHandle(f);
    check(!load_backup(file, loaded), L"a truncated backup is refused");
    DeleteFileW(file.c_str());

    // What the steps, a crash half way, or Windows itself might do to the key.
    apply_changes(HKEY_CURRENT_USER, path, {{L"{a},1", REG_SZ, sz_data(apo::kS1ClsidString)},
                                            {L"{a},5", REG_SZ, sz_data(L"one")},
                                            {L"{b},3", REG_NONE, {}},
                                            {L"{new},7", REG_SZ, sz_data(L"new")}});
    apply_changes(HKEY_CURRENT_USER, path + L"\\added\\deep", {{L"y", REG_SZ, sz_data(L"z")}});
    RegDeleteTreeW(HKEY_CURRENT_USER, (path + L"\\{ctx}").c_str());
    const auto damage = diff_trees(before, read_tree(HKEY_CURRENT_USER, path, e));
    check(damage.size() >= 7, L"every change is reported");
    check(restore_tree(HKEY_CURRENT_USER, path, before) == ERROR_SUCCESS && diff_trees(before, read_tree(HKEY_CURRENT_USER, path, e)).empty(),
          L"restore puts back every value, type, byte and subkey");
    check(restore_tree(HKEY_CURRENT_USER, path, nothing) == ERROR_SUCCESS && !read_tree(HKEY_CURRENT_USER, path, e).exists,
          L"a key that did not exist before is deleted again");
    check(restore_tree(HKEY_CURRENT_USER, path, nothing) == ERROR_SUCCESS, L"restoring twice is harmless");
}

// Do the permissions let anyone but SYSTEM and administrators change something?
bool others_may_write(const wchar_t* sddl) {
    constexpr DWORD kWrite = FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES | FILE_DELETE_CHILD | DELETE |
                             WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;
    PSECURITY_DESCRIPTOR sd = nullptr;
    PACL dacl = nullptr;
    BOOL present = FALSE, defaulted = FALSE;
    bool found = true; // unreadable or no DACL: everyone may
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr) &&
        GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) && present && dacl) {
        found = false;
        for (DWORD i = 0; i < dacl->AceCount; ++i) {
            void* p = nullptr;
            if (!GetAce(dacl, i, &p)) return true;
            auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(p);
            const std::wstring who = sid_text(&ace->SidStart);
            if (who != L"S-1-5-18" && who != L"S-1-5-32-544" && (ace->Mask & kWrite)) found = true;
        }
    }
    if (sd) LocalFree(sd);
    return found;
}

void test_work_folder_rights() {
    check(!others_may_write(kWorkFolderAccess), L"only administrators may write in the work folder");
    check(others_may_write(kUserLogAccess), L"users may write the one log file in it");
}

void test_time_limit() {
    const int before = abandoned_calls();
    const auto late = std::make_shared<std::atomic<bool>>(false);
    const bool returned = run_limited(100, [late] {
        Sleep(2000);
        say(L"FAILED  this line must not appear");
        *late = true;
    });
    check(!returned && !late->load() && abandoned_calls() == before + 1, L"a call that does not return in time is given up on");
    for (int i = 0; i < 200 && !late->load(); ++i) Sleep(50);
    check(late->load(), L"it goes on by itself and what it says is dropped");
    check(run_limited(5000, [] {}), L"a call that returns in time is not");
}

} // namespace

int selftest() {
    g_failed = 0;
    test_vm_rule();
    test_work_folder_rights();
    test_time_limit();
    test_registry_round_trip();
    say(L"%d failed", g_failed);
    return g_failed;
}

int host_apo(const std::wstring& dll, unsigned seconds) {
    HMODULE module = LoadLibraryW(dll.c_str());
    if (!module) {
        say(L"cannot load %ls: Win32 error %ls", dll.c_str(), win32_text(GetLastError()).c_str());
        return 1;
    }
    using GetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
    const auto get = reinterpret_cast<GetClassObject>(reinterpret_cast<void*>(GetProcAddress(module, "DllGetClassObject")));
    Com<IClassFactory> factory;
    SelftestOuter outer;
    if (!get || FAILED(get(apo::kS1Clsid, IID_IClassFactory, factory.put_void())) ||
        FAILED(factory->CreateInstance(&outer, IID_IUnknown, reinterpret_cast<void**>(&outer.inner)))) {
        say(L"the DLL did not create an aggregated object");
        return 1;
    }
    apo::IResAudioProcessingObjectConfiguration* config = nullptr;
    apo::IResAudioProcessingObjectRT* rt = nullptr;
    outer.QueryInterface(apo::iid_of<apo::IResAudioProcessingObjectConfiguration>(), reinterpret_cast<void**>(&config));
    outer.QueryInterface(apo::iid_of<apo::IResAudioProcessingObjectRT>(), reinterpret_cast<void**>(&rt));
    if (!config || !rt) {
        say(L"interfaces missing");
        return 1;
    }
    constexpr UINT32 kFrames = 480;
    std::vector<float> block(kFrames * 2);
    SelftestFormat format;
    apo::ApoConnectionDescriptor d{0, reinterpret_cast<UINT_PTR>(block.data()), kFrames, &format, 0};
    apo::ApoConnectionDescriptor* pd = &d;
    const HRESULT locked = config->LockForProcess(1, &pd, 1, &pd);
    const HRESULT locked_again = config->LockForProcess(1, &pd, 1, &pd);
    APO_CONNECTION_PROPERTY c{};
    c.pBuffer = reinterpret_cast<UINT_PTR>(block.data());
    c.u32ValidFrameCount = kFrames;
    APO_CONNECTION_PROPERTY* pc = &c;
    float worst = 0;
    for (const ULONGLONG end = GetTickCount64() + seconds * 1000ull; GetTickCount64() < end; Sleep(10)) {
        block.assign(block.size(), 0.25f);
        c.u32BufferFlags = BUFFER_VALID;
        rt->APOProcess(1, &pc, 1, &pc);
        for (const float s : block) worst = std::fmax(worst, std::fabs(s - 0.25f * 0.50118723f));
    }
    config->UnlockForProcess();
    const HRESULT unlocked_again = config->UnlockForProcess();
    config->Release();
    rt->Release();
    const LONG outer_refs = outer.refs;
    const ULONG left = outer.inner->Release();
    say(L"LockForProcess 0x%08lX, largest gain error %g, references left: outer %ld (1 expected), inner %lu (0 expected)",
        static_cast<unsigned long>(locked), static_cast<double>(worst), outer_refs, left);
    // The numbers are written out here, not taken from apo_abi.hpp: this checks them too.
    const bool codes = locked_again == static_cast<HRESULT>(0x887D000AL) && unlocked_again == static_cast<HRESULT>(0x887D0006L);
    say(L"second lock 0x%08lX (APOERR_APO_LOCKED 0x887D000A), second unlock 0x%08lX (APOERR_ALREADY_UNLOCKED 0x887D0006)",
        static_cast<unsigned long>(locked_again), static_cast<unsigned long>(unlocked_again));
    return codes && locked == S_OK && worst < 1e-6f && outer_refs == 1 && left == 0 ? 0 : 1;
}

} // namespace res::s1
