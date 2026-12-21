#pragma once
// Guards and helpers for s1tool: is this a test VM, output, time limits, run programs, restart
// the audio services, start a program as the ordinary (not elevated) user.

#include "s1_security.hpp"

#include <windows.h>

#include <atomic>
#include <functional>
#include <future>
#include <memory>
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

// Prints one line (UTF-16 in, UTF-8 out) to stdout or the log file, or to both.
void say(const wchar_t* fmt, ...);
// Opens the log file; it is only ever added to. With `only` say() leaves stdout alone from
// then on. False if the file cannot be written; everything then goes to stdout.
bool log_to(const std::wstring& file, bool only);

// What the box at the end repeats, so that it cannot be missed in a long log.
enum class Finding { failed, untested, stopped, refused };
void finding(Finding kind, const std::wstring& what); // also says it at once
// Prints that box to the log, to stdout and, if set, to the result file (replaced each time).
void result_to(const std::wstring& file);
void print_result(const wchar_t* command, const std::wstring& code_text, const std::wstring& next_step);

// Work on its own thread that can be given up on. A call into Windows that hangs cannot be
// cancelled, so the thread is left behind: the work must own everything it touches (no
// references to the caller's objects), and what it says after that is dropped.
class Worker {
public:
    Worker() = default;
    Worker(const Worker&) = delete;
    Worker& operator=(const Worker&) = delete;
    ~Worker();
    void start(std::function<void()> work);
    bool active() const { return finished_.valid(); }
    bool wait(DWORD limit_ms); // true once the work is done (rethrows what it threw)
    void give_up();

private:
    std::future<void> finished_;
    std::shared_ptr<std::atomic<bool>> dropped_;
};
bool run_limited(DWORD limit_ms, std::function<void()> work); // false: given up on
int abandoned_calls();                                        // how often that happened in this process

// Held by every command that changes the machine, so that two of them never overlap. Released
// by Windows if the process dies.
class ToolLock {
public:
    ToolLock() = default;
    ToolLock(const ToolLock&) = delete;
    ToolLock& operator=(const ToolLock&) = delete;
    ~ToolLock();
    bool take(); // false: another s1tool holds it (or it cannot be created); says why

private:
    HANDLE mutex_ = nullptr;
};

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
// True in a test VM with administrator rights; otherwise says why `what` refuses to run.
bool guards(const wchar_t* what);

// Folder of this program, without the last backslash. `exe` gets the program's full path.
std::wstring own_directory(std::wstring* exe = nullptr);

// Quoted full path of a program in System32, so that nothing else with its name can run.
std::wstring system_program(const wchar_t* name);

// The program a process runs: its full path, only the file name if this user may not open the
// process, or empty if there is no such process.
std::wstring process_program(DWORD pid);
bool is_audio_engine(const std::wstring& program); // audiodg.exe in System32 (or only by name)

// SDDL of a file or folder (owner and DACL), and creating them with one.
std::wstring file_sddl(const std::wstring& path);
bool create_folder(const std::wstring& path, const wchar_t* sddl);
bool create_file(const std::wstring& path, const wchar_t* sddl); // empty; replaces an existing one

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
