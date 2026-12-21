// s1tool: spike S1 helper, for the test VM only (docs/spikes/S1-apo.md).
//
//   s1tool list                                      output and input devices
//   s1tool vmcheck                                   would run3 agree to run on this machine?
//   s1tool probe    <output>                         what the driver's pins support (read-only)
//   s1tool tone     <output> <input>                 plays 1 kHz for 3 s, prints the level
//   s1tool run3     <output> <input> --yes           the whole test; always puts everything back
//   s1tool cleanup  <output> --yes                   finishes the cleanup of an interrupted run3
//   s1tool userread [--wait s] [--mailbox n] [--value v] [--out file] [--expect-denied]
//                                                    the user side of the shared-memory test
//   s1tool workdir  create|remove <folder>           the folder run-s1.cmd runs the test from
//   s1tool selftest                                  checks the tool's own logic
//   s1tool hostapo  <dll> [seconds]                  runs the APO in this process, without audio
//
// Every command also takes
//   --log <file>      adds its output to this file instead of stdout; the result box goes to both
//   --result <file>   puts the result box in this file as well
//
// <output> and <input> are the full name, the description or the endpoint ID of exactly one
// device. run3 and cleanup are the only commands that change audio settings, and only for
// <output>. Only one of run3, cleanup and workdir runs at a time.

#include "s1_audio.hpp"
#include "s1_env.hpp"
#include "s1_run3.hpp"
#include "s1_selftest.hpp"

#include <algorithm>
#include <cwchar>
#include <string>
#include <vector>

using namespace res::s1;

namespace {

int usage() {
    say(L"usage: s1tool list | vmcheck | probe <output> | tone <output> <input> | run3 <output> <input> --yes | cleanup <output> --yes |");
    say(L"       userread [--wait seconds] [--mailbox 0-2] [--value 0x...] [--out file] [--expect-denied] | workdir create|remove <folder> | selftest | hostapo <dll> [seconds]");
    say(L"       and for each of them: [--log file] [--result file]");
    return kRefused;
}

int list() {
    for (const Flow flow : {Flow::render, Flow::capture}) {
        say(flow == Flow::render ? L"outputs:" : L"inputs:");
        std::vector<Endpoint> all;
        if (!list_endpoints(flow, all)) return kIncomplete;
        for (const auto& e : all)
            say(L"  %ls%ls\r\n      description '%ls', id %ls", e.name.c_str(), e.is_default ? L" (default)" : L"", e.description.c_str(), e.id.c_str());
    }
    return 0;
}

int vmcheck() {
    const MachineFacts m = machine_facts();
    std::wstring why;
    const bool ok = is_test_vm(m, why);
    say(L"hypervisor %ls ('%hs'%ls), BIOS '%ls' / '%ls'", m.hypervisor_present ? L"present" : L"absent", m.hypervisor_vendor.c_str(),
        m.hyperv_root ? L", host" : L"", m.manufacturer.c_str(), m.product.c_str());
    say(L"%ls: %ls", ok ? L"OK" : L"REFUSED", why.c_str());
    return ok ? 0 : kRefused;
}

int tone(const std::wstring& output, const std::wstring& input) {
    Endpoint out, in;
    if (!find_endpoint(Flow::render, output, out) || !find_endpoint(Flow::capture, input, in)) return kRefused;
    Tone t;
    if (!t.start(out, in, StreamKind::normal) || !t.play_and_measure()) {
        say(L"tone: %ls", t.error().c_str());
        return kIncomplete;
    }
    say(L"tone: %+.2f dB (%zu frames recorded, %d of 100 blocks off)", t.level_db(), t.frames_recorded(), t.dropouts());
    return 0;
}

bool parse_user_read(const std::vector<std::wstring>& args, UserReadOptions& o) {
    o.mailbox = 2; // started by hand unless run3 says otherwise
    o.value = static_cast<long>(0x4D000000ul | (GetTickCount() & 0xFFFFFFul));
    for (size_t i = 1; i < args.size(); ++i) {
        const bool more = i + 1 < args.size();
        if (args[i] == L"--expect-denied") o.expect_denied = true;
        else if (args[i] == L"--wait" && more) o.wait_seconds = static_cast<unsigned>(std::wcstoul(args[++i].c_str(), nullptr, 0));
        else if (args[i] == L"--mailbox" && more) o.mailbox = static_cast<unsigned>(std::wcstoul(args[++i].c_str(), nullptr, 0));
        else if (args[i] == L"--value" && more) o.value = static_cast<long>(std::wcstoul(args[++i].c_str(), nullptr, 0));
        else if (args[i] == L"--out" && more) o.out_file = args[++i];
        else return false;
    }
    return o.mailbox <= 2;
}

// Takes "name <file>" out of the arguments.
std::wstring file_option(std::vector<std::wstring>& args, const wchar_t* name) {
    const auto at = std::find(args.begin(), args.end(), name);
    if (at == args.end() || at + 1 == args.end()) return {};
    const std::wstring file = at[1];
    args.erase(at, at + 2);
    return file;
}

int run(std::vector<std::wstring> args) {
    const std::wstring log = file_option(args, L"--log"), result = file_option(args, L"--result");
    if (!result.empty()) result_to(result);
    const bool logging = log.empty() || log_to(log, true);
    if (!logging) say(L"cannot write %ls: Win32 error %ls. The output follows here.", log.c_str(), win32_text(GetLastError()).c_str());
    const auto yes = std::find(args.begin(), args.end(), L"--yes");
    const bool confirmed = yes != args.end();
    if (confirmed) args.erase(yes);
    if (args.empty()) return usage();
    const std::wstring& cmd = args[0];
    const size_t n = args.size();

    if (cmd == L"list" && n == 1) return list();
    if (cmd == L"vmcheck" && n == 1) return vmcheck();
    if (cmd == L"selftest" && n == 1) return selftest() == 0 ? 0 : 1;
    if (cmd == L"tone" && n == 3) return tone(args[1], args[2]);
    if (cmd == L"hostapo" && (n == 2 || n == 3)) return host_apo(args[1], n == 3 ? static_cast<unsigned>(std::wcstoul(args[2].c_str(), nullptr, 10)) : 3);
    if (cmd == L"probe" && n == 2) {
        Endpoint e;
        if (!find_endpoint(Flow::render, args[1], e)) return kRefused;
        probe_driver(e);
        return 0;
    }
    if (cmd == L"userread") {
        UserReadOptions o;
        return parse_user_read(args, o) ? user_read(o) : usage();
    }
    if ((cmd == L"run3" && n == 3) || (cmd == L"cleanup" && n == 2)) {
        if (!confirmed) {
            say(L"%ls changes this machine's audio settings. Add --yes to run it (test VM only).", cmd.c_str());
            return kRefused;
        }
        return cmd == L"run3" ? run3(args[1], args[2]) : cleanup(args[1]);
    }
    if (cmd == L"workdir" && n == 3 && (args[1] == L"create" || args[1] == L"remove")) {
        // The first step of the whole test: without a log it is not worth starting. Other
        // commands go on, because a missing log is no reason to skip a cleanup.
        if (args[1] == L"create" && !logging) finding(Finding::refused, L"cannot write the log " + log + L" (is it open in another program?)");
        const int code = args[1] == L"remove" ? remove_work_folder(args[2]) : logging ? create_work_folder(args[2]) : static_cast<int>(kRefused);
        if (code == kRefused) print_result(L"workdir", L"Exit code 1: refused. No audio setting was changed.", L"");
        return code;
    }
    return usage();
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    const int code = run(std::vector<std::wstring>(argv + 1, argv + argc));
    // A thread that still hangs in an audio call may hold a lock that a normal exit waits for.
    if (abandoned_calls() > 0) TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
    return code;
}
