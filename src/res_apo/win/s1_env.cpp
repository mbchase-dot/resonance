#include "s1_env.hpp"

#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace res::s1 {
namespace {

HANDLE g_log = INVALID_HANDLE_VALUE;

void cpuid(unsigned leaf, unsigned (&r)[4]) {
#if defined(_MSC_VER)
    int v[4];
    __cpuid(v, static_cast<int>(leaf));
    for (int i = 0; i < 4; ++i) r[i] = static_cast<unsigned>(v[i]);
#else
    __cpuid(leaf, r[0], r[1], r[2], r[3]);
#endif
}

std::wstring bios_string(const wchar_t* name) {
    wchar_t text[256] = L"";
    DWORD size = sizeof text;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", name, RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS)
        return {};
    return text;
}

bool set_integrity(HANDLE token, const wchar_t* sid_string) {
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(sid_string, &sid)) return false;
    TOKEN_MANDATORY_LABEL label{};
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    label.Label.Sid = sid;
    const bool ok = SetTokenInformation(token, TokenIntegrityLevel, &label, static_cast<DWORD>(sizeof label + GetLengthSid(sid))) != 0;
    const DWORD err = GetLastError();
    LocalFree(sid);
    SetLastError(err);
    return ok;
}

// The desktop shell runs as the ordinary user even when this tool is elevated.
bool shell_token(HANDLE& out) {
    HWND shell = GetShellWindow();
    DWORD pid = 0;
    if (!shell || !GetWindowThreadProcessId(shell, &pid)) return false;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    Handle token;
    if (!process || !OpenProcessToken(process.h, TOKEN_DUPLICATE | TOKEN_QUERY, &token.h)) return false;
    const TokenFacts f = token_facts(token.h);
    if (f.elevated || f.integrity_rid >= 0x3000) return false; // UAC off: the shell is an administrator too
    return DuplicateTokenEx(token.h, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, &out) != 0;
}

// Fallback: this process's own token without administrator rights, at medium integrity.
bool stripped_token(HANDLE& out) {
    Handle self;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &self.h)) return false;
    return CreateRestrictedToken(self.h, LUA_TOKEN, 0, nullptr, 0, nullptr, 0, nullptr, &out) && set_integrity(out, L"S-1-16-8192");
}

} // namespace

void say(const wchar_t* fmt, ...) {
    wchar_t line[2048];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vswprintf(line, 2046, fmt, ap);
    va_end(ap);
    if (n < 0) line[2046] = L'\0'; // cut, not lost
    char utf8[6200];
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof utf8 - 2, nullptr, nullptr);
    if (bytes < 1) return;
    std::memcpy(utf8 + bytes - 1, "\r\n", 2);
    DWORD done = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), utf8, static_cast<DWORD>(bytes + 1), &done, nullptr);
    if (g_log != INVALID_HANDLE_VALUE) WriteFile(g_log, utf8, static_cast<DWORD>(bytes + 1), &done, nullptr);
}

bool say_also_to(const std::wstring& file) {
    g_log = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    return g_log != INVALID_HANDLE_VALUE;
}

std::wstring win32_text(DWORD error) {
    wchar_t text[256] = L"";
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error,
                                   MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), text, 256, nullptr);
    std::wstring s = std::to_wstring(error);
    if (n) {
        std::wstring t(text, n);
        while (!t.empty() && (t.back() == L'\r' || t.back() == L'\n' || t.back() == L' ')) t.pop_back();
        s += L" (" + t + L")";
    }
    return s;
}

MachineFacts machine_facts() {
    MachineFacts m;
    unsigned r[4] = {};
    cpuid(1, r);
    m.hypervisor_present = (r[2] >> 31) != 0;
    if (m.hypervisor_present) {
        cpuid(0x40000000u, r);
        char vendor[13] = {};
        std::memcpy(vendor, &r[1], 4);
        std::memcpy(vendor + 4, &r[2], 4);
        std::memcpy(vendor + 8, &r[3], 4);
        m.hypervisor_vendor = vendor;
        if (m.hypervisor_vendor == "Microsoft Hv" && r[0] >= 0x40000003u) {
            cpuid(0x40000003u, r);
            m.hyperv_root = (r[1] & 1u) != 0; // CreatePartitions: only the host has it
        }
    }
    m.manufacturer = bios_string(L"SystemManufacturer");
    m.product = bios_string(L"SystemProductName");
    return m;
}

bool is_test_vm(const MachineFacts& m, std::wstring& why) {
    if (!m.hypervisor_present) {
        why = L"the CPU reports no hypervisor, so this is a real PC";
        return false;
    }
    if (m.hyperv_root) {
        why = L"this is a Hyper-V host (a real PC), not a guest";
        return false;
    }
    static const struct {
        const wchar_t* manufacturer; // nullptr: any
        const wchar_t* product;      // prefix
    } known[] = {
        {nullptr, L"VirtualBox"},
        {L"Microsoft Corporation", L"Virtual Machine"},
        {nullptr, L"VMware"},
        {L"QEMU", L""},
        {nullptr, L"Parallels Virtual Platform"},
    };
    for (const auto& k : known)
        if (m.product.rfind(k.product, 0) == 0 && (!k.manufacturer || m.manufacturer == k.manufacturer)) {
            why = L"virtual machine: " + m.manufacturer + L" / " + m.product;
            return true;
        }
    why = L"the BIOS name '" + m.manufacturer + L"' / '" + m.product + L"' is not a known virtual machine";
    return false;
}

bool is_elevated() {
    Handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.h)) return false;
    return token_facts(token.h).admins_enabled;
}

std::wstring system_program(const wchar_t* name) {
    wchar_t dir[MAX_PATH] = L"";
    GetSystemDirectoryW(dir, MAX_PATH);
    return std::wstring(L"\"") + dir + L"\\" + name + L"\"";
}

DWORD run_and_wait(const std::wstring& command_line, DWORD timeout_ms) {
    std::vector<wchar_t> cmd(command_line.begin(), command_line.end());
    cmd.push_back(0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return 0xFFFFFFFFu;
    CloseHandle(pi.hThread);
    Handle process(pi.hProcess);
    DWORD code = 0xFFFFFFFFu;
    if (WaitForSingleObject(process.h, timeout_ms) == WAIT_OBJECT_0) GetExitCodeProcess(process.h, &code);
    else TerminateProcess(process.h, code);
    return code;
}

bool restart_audio(bool with_endpoint_builder) {
    const std::wstring net = system_program(L"net.exe");
    run_and_wait(net + L" stop audiosrv /y", 30000);
    if (with_endpoint_builder) {
        run_and_wait(net + L" stop AudioEndpointBuilder /y", 30000);
        run_and_wait(net + L" start AudioEndpointBuilder", 30000);
    }
    run_and_wait(net + L" start audiosrv", 30000);
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE service = OpenServiceW(scm, L"audiosrv", SERVICE_QUERY_STATUS);
    SERVICE_STATUS st{};
    bool running = false;
    for (int i = 0; service && !running && i < 40; ++i) {
        running = QueryServiceStatus(service, &st) && st.dwCurrentState == SERVICE_RUNNING;
        if (!running) Sleep(250);
    }
    if (service) CloseServiceHandle(service);
    CloseServiceHandle(scm);
    return running;
}

bool start_as_user(const std::wstring& command_line, UserKind kind, UserProcess& out) {
    Handle token;
    const bool from_shell = shell_token(token.h);
    if (from_shell) {
        out.how = L"the desktop shell's token (the signed-in user)";
    } else if (stripped_token(token.h)) {
        out.how = L"this tool's own token with administrator rights removed (no ordinary desktop shell found)";
    } else {
        out.error = L"no user token: Win32 error " + win32_text(GetLastError());
        return false;
    }
    if (kind == UserKind::low_integrity && !set_integrity(token.h, L"S-1-16-4096")) {
        out.error = L"cannot lower the token: Win32 error " + win32_text(GetLastError());
        return false;
    }
    std::vector<wchar_t> cmd(command_line.begin(), command_line.end());
    cmd.push_back(0);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    // A shell token needs the secondary logon service; a stripped copy of our own token may be
    // used directly. Suspended, so its token can be read before it does anything.
    constexpr DWORD kFlags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
    const BOOL ok = from_shell ? CreateProcessWithTokenW(token.h, 0, nullptr, cmd.data(), kFlags, nullptr, nullptr, &si, &pi)
                               : CreateProcessAsUserW(token.h, nullptr, cmd.data(), nullptr, nullptr, FALSE, kFlags, nullptr,
                                                      nullptr, &si, &pi);
    if (!ok) {
        out.error = L"cannot start the user process: Win32 error " + win32_text(GetLastError());
        return false;
    }
    Handle child_token;
    if (OpenProcessToken(pi.hProcess, TOKEN_QUERY, &child_token.h)) {
        out.facts = token_facts(child_token.h);
        out.token = describe_token(child_token.h, true);
    } else {
        out.token.push_back(L"cannot read the child's token: Win32 error " + win32_text(GetLastError()));
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    out.process.h = pi.hProcess;
    out.pid = pi.dwProcessId;
    return true;
}

} // namespace res::s1
