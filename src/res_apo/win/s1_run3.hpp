#pragma once
// Spike S1, run 3: one run that answers both open questions and always puts the system back.
// See docs/spikes/S1-apo.md, "Run 3 plan".

#include <string>

namespace res::s1 {

// Exit codes of run3, cleanup and workdir. They say what happened to the machine, not what the
// answers are: with kDone a check can still have failed. The result box lists those.
enum : int {
    kDone = 0,          // every step ran, everything was put back and checked
    kRefused = 1,       // nothing was changed
    kIncomplete = 2,    // a step could not run; everything was put back and checked
    kCleanupFailed = 3, // something was not put back, or that could not be proven
};

int run3(const std::wstring& device, const std::wstring& capture);
int cleanup(const std::wstring& device);

// The folder the test runs from: administrators may write, users may read and run, because
// run-s1-user.cmd is started from there without administrator rights. create puts the tool, the
// DLL and that script in it, all from this program's own folder; remove deletes them again.
int create_work_folder(const std::wstring& folder);
int remove_work_folder(const std::wstring& folder);
inline constexpr wchar_t kWorkFolderAccess[] = L"O:BAD:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)";
// The one file in it that an ordinary user may write: the output of run-s1-user.cmd. Plain text.
inline constexpr wchar_t kUserLogAccess[] = L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FRFW;;;IU)";

// The user side of the shared-memory test. Exit code: a sum of these, 0 = everything passed.
enum : int {
    kNotOrdinaryUser = 1, // the process has administrator rights or is not at medium integrity
    kCannotOpen = 2,
    kNotAdvancing = 4,
    kNoEcho = 8,
    kTooMuchAccess = 16, // the process may change the section's permissions, or (with
                         // expect_denied) could open it for writing
    kUnexpectedError = 32,
    kWrongWriter = 64, // the section was not made by audiodg.exe
};
inline constexpr int kUserReadCodes = 128; // anything from here on is not a sum of the above
struct UserReadOptions {
    std::wstring out_file; // besides stdout; may be empty
    long value = 0;
    unsigned mailbox = 0;
    unsigned wait_seconds = 3; // how long to wait for the section to appear
    bool expect_denied = false;
};
int user_read(const UserReadOptions& options);

} // namespace res::s1
