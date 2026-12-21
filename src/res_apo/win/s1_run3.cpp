#include "s1_run3.hpp"

#include "apo_abi.hpp"
#include "s1_audio.hpp"
#include "s1_env.hpp"
#include "s1_regfx.hpp"

#include <sddl.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <exception>
#include <map>

namespace res::s1 {
namespace {

const wchar_t kMmDevices[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\";
const wchar_t kInstallDir[] = L"C:\\Program Files\\ResonanceS1"; // administrators only, so the backup is safe there
const wchar_t kInstalledDll[] = L"C:\\Program Files\\ResonanceS1\\ResonanceS1Apo.dll";
const wchar_t kBackupFile[] = L"C:\\Program Files\\ResonanceS1\\fx-backup.txt";
const wchar_t kDataDir[] = L"C:\\ProgramData\\ResonanceS1";
const wchar_t kApoLog[] = L"C:\\ProgramData\\ResonanceS1\\apo.log";
const wchar_t kUserLog[] = L"C:\\ProgramData\\ResonanceS1\\user-read.txt";
const wchar_t kLowLog[] = L"C:\\ProgramData\\ResonanceS1\\low-read.txt";

const wchar_t kModeDefault[] = L"{C18E2F7E-933D-4965-B7D1-1EEF228D2AF3}";
const wchar_t kModeRaw[] = L"{9E90EA20-B493-4FD1-A1A8-7E1361A956CF}";
const wchar_t kModeCommunications[] = L"{98951333-B9CD-48B1-A0A3-FF40682D73F7}";
const wchar_t kModeMedia[] = L"{4780004E-7133-41D8-8C74-660DADD2C0EE}";
const wchar_t kNodeTypeAny[] = L"{00000000-0000-0000-0000-000000000000}";

constexpr double kGainDb = -6.0;     // what one instance of the test APO does
constexpr double kToleranceDb = 0.5; // around 0, -6 and -12 dB

std::wstring fx(int pid) { return L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d}," + std::to_wstring(pid); }
std::wstring modes(int pid) { return L"{d3993a3f-99c2-4402-b5ec-a92a0367664b}," + std::to_wstring(pid); }
const wchar_t kDisableEffects[] = L"{1da5d803-d492-4edd-8c23-e0c0ffee7f0e},5";

std::wstring fx_path(const std::wstring& endpoint_guid) { return std::wstring(kMmDevices) + L"Render\\" + endpoint_guid + L"\\FxProperties"; }
std::wstring class_path() { return std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + apo::kS1ClsidString; }
std::wstring apo_path() { return std::wstring(L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\") + apo::kS1ClsidString; }

bool file_exists(const wchar_t* path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }
bool key_exists(const std::wstring& path) {
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, KEY_READ, &k) == ERROR_FILE_NOT_FOUND) return false;
    if (k) RegCloseKey(k);
    return true;
}

std::wstring own_directory(std::wstring* exe = nullptr) {
    wchar_t path[MAX_PATH] = L"";
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (exe) *exe = path;
    const std::wstring p = path;
    return p.substr(0, p.rfind(L'\\'));
}

// Reads a UTF-8 text file from `offset` and prints it line by line behind `prefix`.
// Returns the new end of the file.
size_t print_file(const wchar_t* path, size_t offset, const wchar_t* prefix, std::wstring* all = nullptr) {
    Handle f(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f) {
        say(L"%ls(no %ls)", prefix, path);
        return offset;
    }
    std::string text;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(f.h, buf, sizeof buf, &got, nullptr) && got) text.append(buf, got);
    const size_t end = text.size();
    std::string line;
    for (size_t i = offset; i < end; ++i) {
        if (text[i] != '\n') {
            if (text[i] != '\r') line += text[i];
            continue;
        }
        wchar_t wide[1600] = L"";
        MultiByteToWideChar(CP_UTF8, 0, line.c_str(), -1, wide, 1599);
        say(L"%ls%ls", prefix, wide);
        if (all) *all += std::wstring(wide) + L"\n";
        line.clear();
    }
    if (offset >= end) say(L"%ls(nothing)", prefix);
    return end;
}

size_t count_of(const std::wstring& text, const wchar_t* what) {
    size_t n = 0;
    for (auto at = text.find(what); at != std::wstring::npos; at = text.find(what, at + 1)) ++n;
    return n;
}

void print_tree(const RegTree& t) {
    if (!t.exists) {
        say(L"  (no FxProperties key)");
        return;
    }
    for (const auto& [path, data] : t.keys) {
        if (!path.empty()) say(L"  [%ls]", path.c_str());
        if (path.empty()) say(L"  permissions: %ls", data.sddl.c_str());
        for (const auto& v : data.values) {
            std::wstring text;
            if (v.type == REG_SZ || v.type == REG_EXPAND_SZ || v.type == REG_MULTI_SZ) {
                const auto* p = reinterpret_cast<const wchar_t*>(v.data.data());
                for (size_t i = 0; i < v.data.size() / sizeof(wchar_t); ++i) text += p[i] ? std::wstring(1, p[i]) : L" ";
            } else {
                text = std::to_wstring(v.data.size()) + L" bytes";
            }
            say(L"  %ls type %lu = %ls", v.name.c_str(), v.type, text.c_str());
        }
    }
}

// FxProperties of every endpoint except the one under test, to prove they were left alone.
std::map<std::wstring, RegTree> other_endpoints(const std::wstring& except_guid) {
    std::map<std::wstring, RegTree> out;
    for (const wchar_t* side : {L"Render", L"Capture"}) {
        const std::wstring base = std::wstring(kMmDevices) + side;
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, base.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        wchar_t name[256];
        DWORD len = 256;
        for (DWORD i = 0; RegEnumKeyExW(k, i, name, &len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; ++i, len = 256) {
            if (_wcsicmp(name, except_guid.c_str()) == 0) continue;
            const std::wstring path = base + L"\\" + name + L"\\FxProperties";
            LONG error = ERROR_SUCCESS;
            out[path] = read_tree(HKEY_LOCAL_MACHINE, path, error);
        }
        RegCloseKey(k);
    }
    return out;
}

// Ctrl+C, closing the window, logging off: stop after the current step and clean up.
std::atomic<bool> g_cancel{false};
HANDLE g_finished = nullptr;
BOOL WINAPI on_console_event(DWORD event) {
    g_cancel = true;
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT && g_finished) WaitForSingleObject(g_finished, 20000);
    return TRUE;
}

bool guards(const wchar_t* what) {
    const MachineFacts m = machine_facts();
    std::wstring why;
    const bool vm = is_test_vm(m, why);
    say(L"machine: %ls", why.c_str());
    if (!vm) {
        say(L"REFUSED: %ls only runs inside a test virtual machine. Nothing was changed.", what);
        return false;
    }
    if (!is_elevated()) {
        say(L"REFUSED: %ls needs administrator rights. Nothing was changed.", what);
        return false;
    }
    return true;
}

// Puts everything back, whatever state an earlier step left. Safe to call twice.
bool put_back(const std::wstring& device) {
    say(L"===== cleanup =====");
    bool good = true;
    auto check = [&](bool ok, const std::wstring& what) {
        say(L"  %ls: %ls", ok ? L"PASS" : L"FAIL", what.c_str());
        good = good && ok;
    };

    Backup b;
    std::wstring path;
    bool have_backup = false;
    if (file_exists(kBackupFile)) {
        have_backup = load_backup(kBackupFile, b);
        if (!have_backup) check(false, std::wstring(L"the backup file is damaged, FxProperties was NOT restored: ") + kBackupFile);
        if (have_backup) {
            const auto dot = b.endpoint_id.rfind(L'.');
            path = fx_path(b.endpoint_id.substr(dot + 1));
            if (_wcsicmp(b.selector.c_str(), device.c_str()) != 0 || b.key_path != path) {
                check(false, L"the backup belongs to '" + b.selector + L"', not '" + device + L"': FxProperties was NOT restored");
                have_backup = false;
            }
        }
    }
    if (have_backup) {
        const LONG r = restore_tree(HKEY_LOCAL_MACHINE, path, b.tree);
        if (r != ERROR_SUCCESS) say(L"  restoring FxProperties: Win32 error %ls", win32_text(static_cast<DWORD>(r)).c_str());
    }
    if (file_exists(kInstalledDll)) run_and_wait(system_program(L"regsvr32.exe") + L" /s /u \"" + kInstalledDll + L"\"", 30000);
    for (const auto& key : {class_path(), apo_path()})
        if (key_exists(key)) RegDeleteTreeW(HKEY_LOCAL_MACHINE, key.c_str());
    const bool running = restart_audio(true);
    check(running, L"the Windows audio service is running");

    if (have_backup) {
        // Compared after the restart, in case Windows wrote to the key while starting.
        LONG error = ERROR_SUCCESS;
        auto differences = diff_trees(b.tree, read_tree(HKEY_LOCAL_MACHINE, path, error));
        if (error == ERROR_SUCCESS && !differences.empty()) {
            for (const auto& d : differences) say(L"  after the restart: %ls", d.c_str());
            restore_tree(HKEY_LOCAL_MACHINE, path, b.tree);
            differences = diff_trees(b.tree, read_tree(HKEY_LOCAL_MACHINE, path, error));
        }
        check(error == ERROR_SUCCESS && differences.empty(),
              L"FxProperties is identical to the backup (every value, type, byte, subkey and permission)");
        for (const auto& d : differences) say(L"        %ls", d.c_str());
    } else if (!file_exists(kBackupFile)) {
        say(L"  no backup file: FxProperties was not changed by this tool, or is already restored");
    }
    check(!key_exists(class_path()), L"the COM class is unregistered");
    check(!key_exists(apo_path()), L"the APO entry is unregistered");

    for (int i = 0; i < 20 && file_exists(kInstalledDll) && !DeleteFileW(kInstalledDll); ++i) Sleep(500); // audiodg.exe may still hold it
    check(!file_exists(kInstalledDll), L"the DLL is deleted");
    for (const wchar_t* f : {kApoLog, kUserLog, kLowLog}) DeleteFileW(f);
    RemoveDirectoryW(kDataDir);
    check(!file_exists(kDataDir), L"the log folder is deleted");
    if (good && have_backup) DeleteFileW(kBackupFile); // kept if anything went wrong, so cleanup can be repeated
    if (!file_exists(kBackupFile)) {
        RemoveDirectoryW(kInstallDir);
        check(!file_exists(kInstallDir), L"the program folder is deleted");
    }
    return good;
}

struct Step {
    const wchar_t* id;
    const wchar_t* title;
    std::vector<RegChange> values;
    std::vector<StreamKind> streams;
    bool shared_memory = false;
    bool restart_builder = false;
    bool expects_two = false; // an SFX is attached too, so an EFX shows as a second -6 dB
};

RegChange text_value(const std::wstring& name, const wchar_t* s) { return {name, REG_SZ, sz_data(s)}; }
RegChange list_value(const std::wstring& name, const std::vector<std::wstring>& l) { return {name, REG_MULTI_SZ, multi_sz_data(l)}; }

std::vector<Step> all_steps() {
    const wchar_t* us = apo::kS1ClsidString;
    const auto sfx = text_value(fx(5), us), mfx = text_value(fx(6), us), efx = text_value(fx(7), us);
    const auto sfx_modes = list_value(modes(5), {kModeDefault}), efx_modes = list_value(modes(7), {kModeDefault});
    const auto association = text_value(fx(0), kNodeTypeAny);
    using S = StreamKind;
    std::vector<Step> s;
    s.push_back({L"M1", L"MFX for DEFAULT mode; shared memory test", {mfx, list_value(modes(6), {kModeDefault})},
                 {S::normal, S::communications, S::raw}, true, false, false});
    s.push_back({L"M2", L"MFX for DEFAULT, COMMUNICATIONS, MEDIA and RAW modes",
                 {mfx, list_value(modes(6), {kModeDefault, kModeCommunications, kModeMedia, kModeRaw})},
                 {S::normal, S::communications, S::raw}, false, false, false});
    s.push_back({L"E1", L"EFX alone, as in runs 1 and 2 (,7 plus its mode list)", {efx, efx_modes}, {S::normal}, false, false, false});
    s.push_back({L"E2", L"E1 plus PKEY_FX_Association = any", {efx, efx_modes, association}, {S::normal}, false, false, false});
    s.push_back({L"E3", L"SFX and EFX together", {sfx, sfx_modes, efx, efx_modes}, {S::normal}, false, false, true});
    s.push_back({L"E4", L"SFX and EFX together plus PKEY_FX_Association", {sfx, sfx_modes, efx, efx_modes, association}, {S::normal, S::raw}, false, false, true});
    s.push_back({L"E5", L"the newer composite values (,13 and ,15, REG_MULTI_SZ) plus PKEY_FX_Association",
                 {list_value(fx(13), {us}), sfx_modes, list_value(fx(15), {us}), efx_modes, association}, {S::normal}, false, false, true});
    s.push_back({L"E6", L"E4 with AudioEndpointBuilder restarted too", {sfx, sfx_modes, efx, efx_modes, association}, {S::normal}, false, true, true});
    return s;
}

const wchar_t* verdict(double effect_db) {
    if (std::fabs(effect_db) < kToleranceDb) return L"not processed";
    if (std::fabs(effect_db - kGainDb) < kToleranceDb) return L"processed once";
    if (std::fabs(effect_db - 2 * kGainDb) < kToleranceDb) return L"processed twice";
    return L"some other level";
}

struct Measured {
    bool ok = false;
    double effect_db = 0;
    std::wstring text; // for the summary
};

class Run {
public:
    Run(const std::wstring& device_arg, const std::wstring& capture_arg) : device_(device_arg), capture_name_(capture_arg) {}

    int go() {
        say(L"Resonance spike S1, run 3. Device '%ls', recorded from '%ls'.", device_.c_str(), capture_name_.c_str());
        say(L"===== this process =====");
        Handle token;
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.h))
            for (const auto& line : describe_token(token.h, true)) say(L"  %ls", line.c_str());
        if (!guards(L"run3")) return kRefused;
        if (!find_endpoint(Flow::render, device_, render_) || !find_endpoint(Flow::capture, capture_name_, capture_)) {
            say(L"REFUSED: the device is not clear. Nothing was changed.");
            return kRefused;
        }
        if (file_exists(kBackupFile) || file_exists(kInstalledDll) || key_exists(class_path())) {
            say(L"REFUSED: an earlier run was not cleaned up. Run: s1tool cleanup \"%ls\" --yes", device_.c_str());
            return kRefused;
        }
        path_ = fx_path(render_.guid());
        say(L"output %ls %ls", render_.name.c_str(), render_.id.c_str());
        say(L"input  %ls %ls", capture_.name.c_str(), capture_.id.c_str());

        LONG error = ERROR_SUCCESS;
        Backup b{device_, render_.id, path_, read_tree(HKEY_LOCAL_MACHINE, path_, error)};
        if (error != ERROR_SUCCESS) {
            say(L"REFUSED: cannot read FxProperties completely: Win32 error %ls", win32_text(static_cast<DWORD>(error)).c_str());
            return kRefused;
        }
        say(L"===== FxProperties before =====");
        print_tree(b.tree);
        const auto others = other_endpoints(render_.guid());

        g_finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        SetConsoleCtrlHandler(on_console_event, TRUE);
        bool steps_ok = false;
        bool changed = false;
        try {
            if (prepare(b)) {
                changed = true;
                steps_ok = run_steps();
            }
        } catch (const std::exception& e) {
            say(L"STOPPED by an internal error: %hs", e.what());
        }
        // From here on nothing may be skipped, whatever happened above.
        bool clean = put_back(device_);
        g_cancel = false; // the last measurement belongs to the cleanup
        const auto now = other_endpoints(render_.guid());
        const bool others_same = now == others;
        say(L"  %ls: FxProperties of the %zu other endpoints is unchanged", others_same ? L"PASS" : L"FAIL", others.size());
        for (const auto& [path, tree] : others) {
            const auto it = now.find(path);
            const auto differences = diff_trees(tree, it == now.end() ? RegTree{} : it->second);
            for (const auto& d : differences) say(L"        %ls: %ls", path.c_str(), d.c_str());
        }
        clean = clean && others_same;
        if (clean && changed) {
            const Measured m = measure(L"after cleanup", StreamKind::normal);
            const bool silent_effect = m.ok && std::fabs(m.effect_db) < kToleranceDb;
            say(L"  %ls: the tone passes unchanged after cleanup", silent_effect ? L"PASS" : L"FAIL");
            clean = silent_effect;
        }
        say(L"===== SUMMARY =====");
        for (const auto& line : summary_) say(L"%ls", line.c_str());
        say(L"cleanup : %ls", clean ? L"PASS, everything is back" : L"FAIL, see above; run: s1tool cleanup");
        const int code = !clean ? kCleanupFailed : steps_ok ? kDone : kIncomplete;
        say(L"exit code %d", code);
        SetEvent(g_finished);
        return code;
    }

private:
    bool prepare(const Backup& b) {
        const std::wstring source = own_directory(&exe_) + L"\\ResonanceS1Apo.dll";
        if (!file_exists(source.c_str())) {
            say(L"STOPPED: %ls is missing", source.c_str());
            return false;
        }
        CreateDirectoryW(kInstallDir, nullptr);
        Backup check;
        if (!save_backup(kBackupFile, b) || !load_backup(kBackupFile, check) || !(check.tree == b.tree) || check.endpoint_id != b.endpoint_id) {
            say(L"STOPPED: the backup could not be written and read back. Nothing was attached.");
            return false;
        }
        say(L"===== driver =====");
        probe_driver(render_);
        say(L"===== install =====");
        if (!CopyFileW(source.c_str(), kInstalledDll, TRUE)) {
            say(L"STOPPED: cannot copy the DLL: Win32 error %ls", win32_text(GetLastError()).c_str());
            return false;
        }
        CreateDirectoryW(kDataDir, nullptr);
        DeleteFileW(kApoLog);
        // audiodg.exe (LocalService) writes its log here.
        run_and_wait(system_program(L"icacls.exe") + L" \"" + kDataDir + L"\" /grant *S-1-5-19:(OI)(CI)M", 15000);
        const DWORD r = run_and_wait(system_program(L"regsvr32.exe") + L" /s \"" + kInstalledDll + L"\"", 30000);
        say(L"  regsvr32 exit code %lu", r);
        log_offset_ = print_file(kApoLog, 0, L"  apo.log| ");
        return r == 0;
    }

    bool wait_for_endpoint() const {
        for (int i = 0; i < 60; ++i) {
            for (const auto& e : list_endpoints(Flow::render))
                if (e.id == render_.id) {
                    Sleep(2000); // the device is listed before the service accepts streams
                    return true;
                }
            Sleep(250);
        }
        return false;
    }

    // Tries twice: the first stream after a service restart can fail for unrelated reasons.
    bool start_tone(Tone& tone, StreamKind kind) const {
        if (tone.start(render_, capture_, kind)) return true;
        say(L"  first try, %ls stream: %ls", stream_name(kind), tone.error().c_str());
        Sleep(1500);
        return tone.start(render_, capture_, kind);
    }

    Measured measure(const wchar_t* label, StreamKind kind) {
        Measured m;
        Tone tone;
        wchar_t s[256];
        if (!start_tone(tone, kind) || !tone.play_and_measure(&g_cancel)) {
            std::swprintf(s, 256, L"%ls stream: %ls", stream_name(kind), tone.error().c_str());
        } else {
            m.ok = true;
            m.effect_db = tone.level_db() - baseline_db_;
            std::swprintf(s, 256, L"%ls stream: %+.2f dB, %ls", stream_name(kind), m.effect_db, verdict(m.effect_db));
        }
        m.text = s;
        say(L"  %ls: %ls (recorded %zu frames, %d of 100 blocks off)", label, s, tone.frames_recorded(), tone.dropouts());
        return m;
    }

    bool run_steps() {
        say(L"===== baseline (nothing attached) =====");
        const Measured base = measure(L"baseline", StreamKind::normal);
        if (!base.ok) return false;
        if (base.effect_db < -40) {
            // Without the tone in the recording every step would read "0 dB, not processed".
            say(L"STOPPED: the recording does not contain the tone. Is '%ls' the other end of '%ls', and is neither muted?",
                capture_.name.c_str(), render_.name.c_str());
            return false;
        }
        baseline_db_ = base.effect_db; // measured against 0 so far
        if (std::fabs(baseline_db_) > kToleranceDb) say(L"  note: the path itself changes the level by %.2f dB; steps are measured against this", baseline_db_);
        bool all = true;
        for (const Step& step : all_steps()) {
            if (g_cancel) {
                say(L"STOPPED by the user before step %ls", step.id);
                return false;
            }
            all = run_step(step) && all;
        }
        return all;
    }

    // Removes every effect slot first, so a step never sees what an earlier one (or the
    // driver) left there. Everything else in FxProperties stays; cleanup restores the rest.
    LONG attach(const Step& step) const {
        std::vector<RegChange> changes;
        for (int pid : {0, 1, 2, 5, 6, 7, 13, 14, 15}) changes.push_back({fx(pid), REG_NONE, {}});
        for (int pid : {5, 6, 7}) changes.push_back({modes(pid), REG_NONE, {}});
        changes.push_back({kDisableEffects, REG_NONE, {}}); // effects on
        changes.insert(changes.end(), step.values.begin(), step.values.end());
        return apply_changes(HKEY_LOCAL_MACHINE, path_, changes);
    }

    bool run_step(const Step& step) {
        say(L"===== step %ls: %ls =====", step.id, step.title);
        if (const LONG r = attach(step); r != ERROR_SUCCESS) {
            say(L"  FxProperties: Win32 error %ls", win32_text(static_cast<DWORD>(r)).c_str());
            summary_.push_back(std::wstring(step.id) + L" : could not attach");
            return false;
        }
        if (!restart_audio(step.restart_builder) || !wait_for_endpoint()) {
            say(L"  the audio service or the device did not come back");
            summary_.push_back(std::wstring(step.id) + L" : the audio service or the device did not come back");
            return false;
        }
        bool ok = true;
        if (step.shared_memory) ok = shared_memory_test();
        std::wstring line = std::wstring(step.id) + L" (" + step.title + L")";
        summary_.push_back(line);
        for (const StreamKind kind : step.streams) {
            const Measured m = measure(step.id, kind);
            // A refused raw stream is an answer (the driver does not support it), not a failure.
            ok = ok && (m.ok || kind == StreamKind::raw);
            summary_.push_back(L"     " + m.text);
        }
        Sleep(700); // let audiodg.exe release its APOs and write their last log lines
        std::wstring log;
        log_offset_ = print_file(kApoLog, log_offset_, L"  apo.log| ", &log);
        wchar_t counts[160];
        std::swprintf(counts, 160, L"     instances created %zu, started for audio %zu%ls", count_of(log, L") -> 0x00000000"),
                      count_of(log, L"LockForProcess: "), step.expects_two ? L" (SFX is one of them; -12 dB means EFX ran too)" : L"");
        summary_.push_back(counts);
        return ok;
    }

    // Keeps the tone running while a separate, not elevated process reads and writes the section.
    bool shared_memory_test() {
        say(L"--- shared memory while the tone plays ---");
        Tone tone;
        if (!start_tone(tone, StreamKind::normal)) {
            say(L"  the tone did not start: %ls", tone.error().c_str());
            summary_.push_back(L"shared memory : NOT TESTED, the tone did not start");
            return false;
        }
        // Control: this elevated process. "Not found" here means the APO made no section at all.
        DWORD control = ERROR_FILE_NOT_FOUND;
        for (int i = 0; i < 60 && control == ERROR_FILE_NOT_FOUND; ++i) {
            Handle h(OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, apo::kS1SectionGlobal));
            control = h ? ERROR_SUCCESS : GetLastError();
            if (!h) Sleep(50);
        }
        say(L"  control, this elevated process %lu opens the section: %ls", GetCurrentProcessId(),
            control == ERROR_SUCCESS ? L"OK" : (L"Win32 error " + win32_text(control)).c_str());

        const int normal = user_check(tone, UserKind::normal, kUserLog);
        const int low = user_check(tone, UserKind::low_integrity, kLowLog);
        // Leaves time for a copy of run-s1-user.cmd that was started by hand.
        for (int i = 0; i < 60 && tone.running() && !g_cancel; ++i) Sleep(50);
        tone.stop();

        auto line = [&](const wchar_t* what, bool ran, bool pass, const wchar_t* yes, const wchar_t* no) {
            summary_.push_back(std::wstring(L"shared memory, ") + what + L" : " + (!ran ? L"NOT TESTED" : pass ? yes : no));
        };
        const bool ran = normal >= 0 && !(normal & kNotOrdinaryUser);
        const bool opened = ran && !(normal & kCannotOpen);
        line(L"normal user opens it read+write", ran, opened, L"PASS", L"FAIL, see the Win32 error above");
        const bool readable = opened && !(normal & kUnexpectedError);
        line(L"counters advance between two reads", readable, !(normal & kNotAdvancing), L"PASS", L"FAIL");
        line(L"the APO reads back what the user wrote", readable, !(normal & kNoEcho), L"PASS", L"FAIL");
        line(L"the user cannot change its permissions", readable, !(normal & kTooMuchAccess), L"PASS", L"FAIL");
        line(L"low-integrity process may not write", low >= 0 && !(low & kNotOrdinaryUser), low == 0, L"PASS", L"FAIL");
        return ran && low >= 0;
    }

    // Returns the child's exit code, or -1 if the check could not be made.
    int user_check(const Tone& tone, UserKind kind, const wchar_t* out_file) {
        const bool low = kind == UserKind::low_integrity;
        // The child may be allowed to write nowhere else: give it one file, writable at low integrity.
        PSECURITY_DESCRIPTOR sd = nullptr;
        ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FRFW;;;IU)S:(ML;;NW;;;LW)", SDDL_REVISION_1, &sd, nullptr);
        SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
        Handle(CreateFileW(out_file, GENERIC_WRITE, 0, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)).close();
        if (sd) LocalFree(sd);

        wchar_t args[256];
        const unsigned long value = 0x52530000ul | (GetTickCount() & 0xFFFFul) | (low ? 0x80000000ul : 0ul);
        std::swprintf(args, 256, L" userread --value 0x%08lX --mailbox %d%ls --out ", value, low ? 1 : 0, low ? L" --expect-denied" : L"");
        const unsigned long long before = tone.frames_played();
        const bool running_before = tone.running();
        UserProcess child;
        if (!start_as_user(L"\"" + exe_ + L"\"" + args + L"\"" + out_file + L"\"", kind, child)) {
            say(L"  %ls: %ls", low ? L"low-integrity process" : L"normal user process", child.error.c_str());
            return -1;
        }
        say(L"  %ls %lu started with %ls", low ? L"low-integrity process" : L"normal user process", child.pid, child.how.c_str());
        for (const auto& line : child.token) say(L"    seen from here: %ls", line.c_str());
        DWORD code = 0;
        const bool finished = WaitForSingleObject(child.process.h, 15000) == WAIT_OBJECT_0 && GetExitCodeProcess(child.process.h, &code);
        if (!finished) TerminateProcess(child.process.h, 99);
        const bool running_after = tone.running();
        print_file(out_file, 0, low ? L"    low | " : L"    user| ");
        say(L"  the tone was playing before: %ls, after: %ls (%llu -> %llu frames played)", running_before ? L"yes" : L"NO",
            running_after ? L"yes" : L"NO", before, tone.frames_played());
        if (!finished || code >= 64 || !running_before || !running_after) {
            say(L"  this check is not valid (exit code 0x%08lX)", code);
            return -1;
        }
        return static_cast<int>(code);
    }

    std::wstring device_, capture_name_, path_, exe_;
    Endpoint render_, capture_;
    double baseline_db_ = 0;
    size_t log_offset_ = 0;
    std::vector<std::wstring> summary_;
};

} // namespace

int run3(const std::wstring& device, const std::wstring& capture) {
    Run run(device, capture);
    return run.go();
}

int cleanup(const std::wstring& device) {
    if (!guards(L"cleanup")) return kRefused;
    if (!file_exists(kBackupFile) && !file_exists(kInstalledDll) && !key_exists(class_path()) && !key_exists(apo_path()) &&
        !file_exists(kDataDir) && !file_exists(kInstallDir)) {
        say(L"nothing to clean up");
        return kDone;
    }
    if (Backup b; load_backup(kBackupFile, b) && _wcsicmp(b.selector.c_str(), device.c_str()) != 0) {
        say(L"REFUSED: the unfinished run was for '%ls', not '%ls'. Nothing was changed.", b.selector.c_str(), device.c_str());
        return kRefused;
    }
    return put_back(device) ? kDone : kCleanupFailed;
}

} // namespace res::s1
