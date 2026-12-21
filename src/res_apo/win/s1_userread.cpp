// The user side of the shared-memory test: runs as a separate, not elevated process while the
// audio engine is playing, and prints exactly what Windows allowed it to do.

#include "apo_abi.hpp"
#include "s1_env.hpp"
#include "s1_run3.hpp"

#include <cwchar>

namespace res::s1 {
namespace {

HANDLE open_section(DWORD access, DWORD& err) {
    HANDLE h = OpenFileMappingW(access, FALSE, apo::kS1SectionGlobal);
    err = h ? ERROR_SUCCESS : GetLastError();
    return h;
}

struct Counters {
    long long calls, frames;
};
Counters read_counters(const apo::S1Shared& s, const wchar_t* label) {
    const Counters c{s.process_calls, s.frames};
    say(L"%ls: process calls %lld, frames %lld, silent %lld, last peak in %.4f out %.4f", label, c.calls, c.frames,
        static_cast<long long>(s.silent_calls), static_cast<double>(s.last_peak_in), static_cast<double>(s.last_peak_out));
    return c;
}

int try_denied() {
    DWORD err = 0;
    Handle w(open_section(FILE_MAP_WRITE, err));
    if (w) {
        say(L"open for writing: ALLOWED. The section is too open.");
        return kTooMuchAccess;
    }
    say(L"open for writing: refused, Win32 error %ls", win32_text(err).c_str());
    return err == ERROR_ACCESS_DENIED ? 0 : kUnexpectedError;
}

int try_read_write(const UserReadOptions& o) {
    int result = 0;
    DWORD err = 0;
    HANDLE raw = nullptr;
    const ULONGLONG begin = GetTickCount64();
    DWORD last_err = ERROR_SUCCESS;
    do {
        raw = open_section(FILE_MAP_READ | FILE_MAP_WRITE, err);
        if (!raw && err != last_err) say(L"open for reading and writing: Win32 error %ls", win32_text(err).c_str());
        last_err = err;
        if (raw || err != ERROR_FILE_NOT_FOUND) break;
        Sleep(50);
    } while (GetTickCount64() - begin < o.wait_seconds * 1000ull);
    if (!raw) {
        say(L"RESULT open: FAILED, Win32 error %ls", win32_text(err).c_str());
        Handle ro(open_section(FILE_MAP_READ, err));
        say(L"open for reading only: %ls", ro ? L"allowed" : (L"Win32 error " + win32_text(err)).c_str());
        return kCannotOpen;
    }
    Handle section(raw);
    auto* s = static_cast<apo::S1Shared*>(MapViewOfFile(section.h, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(apo::S1Shared)));
    if (!s) {
        say(L"RESULT open: opened, but mapping FAILED, Win32 error %ls", win32_text(GetLastError()).c_str());
        return kCannotOpen;
    }
    say(L"RESULT open: read+write OK after %llu ms", GetTickCount64() - begin);
    say(L"object: %ls", object_path(section.h).c_str());
    {
        Handle readable(open_section(READ_CONTROL, err));
        say(L"security: %ls", readable ? object_sddl(readable.h).c_str() : (L"Win32 error " + win32_text(err)).c_str());
    }
    if (s->magic != apo::S1Shared::kMagic || s->version != apo::S1Shared::kVersion) {
        say(L"RESULT layout: WRONG (magic 0x%08X, version %u): another build of the APO is loaded", s->magic, s->version);
        UnmapViewOfFile(s);
        return kUnexpectedError;
    }
    say(L"written by process %lu: %u ch, %u Hz, locks %u", s->pid, s->channels, s->sample_rate, s->lock_count);
    // Any administrator's program could make a section with this name (s1tool hostapo does).
    const std::wstring writer = process_program(s->pid);
    const bool from_engine = is_audio_engine(writer);
    say(L"RESULT writer: %ls (%ls)", from_engine ? L"the Windows audio engine" : L"NOT audiodg.exe, so this read proves nothing",
        writer.empty() ? L"no such process" : writer.c_str());
    if (!from_engine) result |= kWrongWriter;

    const Counters first = read_counters(*s, L"read 1");
    Sleep(500);
    const Counters second = read_counters(*s, L"read 2 (500 ms later)");
    const bool advanced = second.calls > first.calls && second.frames > first.frames;
    say(L"RESULT counters: %ls (+%lld calls, +%lld frames)", advanced ? L"advancing" : L"NOT ADVANCING", second.calls - first.calls,
        second.frames - first.frames);
    if (!advanced) result |= kNotAdvancing;

    apo::S1Mailbox& box = s->mail[o.mailbox < apo::S1Shared::kMailboxes ? o.mailbox : 0];
    const LONG expected = static_cast<LONG>(o.value) ^ apo::S1Shared::kEchoKey;
    say(L"writing 0x%08lX into mailbox %u at process call %lld", static_cast<unsigned long>(o.value), o.mailbox,
        static_cast<long long>(s->process_calls));
    InterlockedExchange(&box.value, static_cast<LONG>(o.value));
    bool echoed = false;
    for (int i = 0; i < 200 && !echoed; ++i) {
        echoed = box.echo == expected;
        if (!echoed) Sleep(5);
    }
    say(L"RESULT write: %ls (echo 0x%08lX, expected 0x%08lX, seen by the APO at process call %lld)",
        echoed ? L"the APO read it back" : L"NO ANSWER from the APO within 1 s", static_cast<unsigned long>(box.echo),
        static_cast<unsigned long>(expected), static_cast<long long>(box.echo_at_call));
    if (!echoed) result |= kNoEcho;
    UnmapViewOfFile(s);

    Handle too_much(open_section(WRITE_DAC, err));
    say(L"RESULT permissions: %ls", too_much ? L"this process MAY change the section's permissions (it should not)"
                                             : (L"changing them is refused, Win32 error " + win32_text(err)).c_str());
    if (too_much) result |= kTooMuchAccess;
    return result;
}

} // namespace

int user_read(const UserReadOptions& o) {
    if (!o.out_file.empty() && !log_to(o.out_file, false)) say(L"cannot write %ls: Win32 error %ls", o.out_file.c_str(), win32_text(GetLastError()).c_str());
    say(L"process %lu, %ls", GetCurrentProcessId(), o.expect_denied ? L"must NOT get write access" : L"must get read and write access");
    int result = 0;
    Handle token;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.h)) {
        for (const auto& line : describe_token(token.h, true)) say(L"%ls", line.c_str());
        const TokenFacts f = token_facts(token.h);
        const bool ordinary = !f.elevated && !f.admins_enabled && integrity_name(f.integrity_rid) == std::wstring(o.expect_denied ? L"Low" : L"Medium");
        if (!ordinary) {
            say(L"RESULT token: NOT an ordinary %ls-integrity user process, so this read proves nothing", o.expect_denied ? L"low" : L"medium");
            result |= kNotOrdinaryUser;
        }
    } else {
        say(L"RESULT token: unreadable, Win32 error %ls", win32_text(GetLastError()).c_str());
        result |= kNotOrdinaryUser;
    }
    result |= o.expect_denied ? try_denied() : try_read_write(o);
    say(L"exit code %d", result);
    return result;
}

} // namespace res::s1
