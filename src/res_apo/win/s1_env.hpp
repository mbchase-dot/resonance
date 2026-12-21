#pragma once
// Guards and helpers for s1tool: is this a test VM, run programs, restart the audio services,
// start a program as the ordinary (not elevated) user.

#include "s1_security.hpp"

#include <windows.h>

#include <string>
#include <vector>

namespace res::s1 {

template <typename T>
struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() {
        if (p) p->Release();
    }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
    T** put() {
        if (p) p->Release();
        p = nullptr;
        return &p;
    }
    void** put_void() { return reinterpret_cast<void**>(put()); }
};

struct Handle {
    HANDLE h = nullptr;
    Handle() = default;
    explicit Handle(HANDLE x) : h(x) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { close(); }
    void close() {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = nullptr;
    }
    explicit operator bool() const { return h && h != INVALID_HANDLE_VALUE; }
};

// Prints one line (UTF-16 in, UTF-8 out) to stdout and, if set, to the extra log file.
void say(const wchar_t* fmt, ...);
bool say_also_to(const std::wstring& file); // appends; one per process

std::wstring win32_text(DWORD error); // "5 (Access is denied.)"

// The facts the VM decision is based on.
struct MachineFacts {
    bool hypervisor_present = false;    // CPUID leaf 1, ECX bit 31
    std::string hypervisor_vendor;      // CPUID leaf 0x40000000
    bool hyperv_root = false;           // Hyper-V host ("root partition"), i.e. a real PC with Hyper-V or VBS on
    std::wstring manufacturer, product; // SMBIOS, from HKLM\HARDWARE\DESCRIPTION\System\BIOS
};
MachineFacts machine_facts();
// True only for a guest of a known virtual machine program. A real PC with Hyper-V, WSL2 or
// Memory Integrity also reports a hypervisor, so that bit alone is not enough.
bool is_test_vm(const MachineFacts& m, std::wstring& why);

bool is_elevated();

// Quoted full path of a program in System32, so that nothing else with its name can run.
std::wstring system_program(const wchar_t* name);

// Runs a program hidden and waits. Returns its exit code, or 0xFFFFFFFF if it could not start
// or did not finish in time (it is then stopped).
DWORD run_and_wait(const std::wstring& command_line, DWORD timeout_ms);

// Stops and starts the audio service (and AudioEndpointBuilder if asked). False if Audiosrv is
// not running afterwards.
bool restart_audio(bool with_endpoint_builder);

enum class UserKind { normal, low_integrity };
struct UserProcess {
    Handle process;
    DWORD pid = 0;
    std::wstring how;                 // where the token came from
    TokenFacts facts;                 // read by this process from the child, before it runs
    std::vector<std::wstring> token;  // the same as text
    std::wstring error;
};
// Starts a program as the signed-in user without administrator rights: with the desktop
// shell's token, or if there is no ordinary shell, with this process's token stripped to
// medium integrity. low_integrity lowers the same token to low.
bool start_as_user(const std::wstring& command_line, UserKind kind, UserProcess& out);

} // namespace res::s1
