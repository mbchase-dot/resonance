#pragma once
// Spike S1, run 3: one run that answers both open questions and always puts the system back.
// See docs/spikes/S1-apo.md, "Run 3 plan".

#include <string>

namespace res::s1 {

// Exit codes of run3 and cleanup.
enum : int {
    kDone = 0,          // every step ran, everything was put back and checked
    kRefused = 1,       // nothing was changed
    kIncomplete = 2,    // a step could not run; everything was put back and checked
    kCleanupFailed = 3, // something was not put back: read the log, then run cleanup again
};

int run3(const std::wstring& device, const std::wstring& capture);
int cleanup(const std::wstring& device);

// The user side of the shared-memory test. Exit code: a sum of these, 0 = everything passed.
enum : int {
    kNotOrdinaryUser = 1, // the process has administrator rights or is not at medium integrity
    kCannotOpen = 2,
    kNotAdvancing = 4,
    kNoEcho = 8,
    kTooMuchAccess = 16, // the process may change the section's permissions, or (with
                         // expect_denied) could open it for writing
    kUnexpectedError = 32,
};
struct UserReadOptions {
    std::wstring out_file; // besides stdout; may be empty
    long value = 0;
    unsigned mailbox = 0;
    unsigned wait_seconds = 3; // how long to wait for the section to appear
    bool expect_denied = false;
};
int user_read(const UserReadOptions& options);

} // namespace res::s1
