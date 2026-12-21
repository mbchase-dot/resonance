#pragma once
// Real-time safety detector for tests: counts heap allocations and frees made while a RtScope is
// active on the current thread (architecture section 3, rule 1). rt_guard.cpp replaces operator
// new/delete for the test binary only, and on Linux with glibc also malloc, calloc, realloc,
// aligned_alloc, posix_memalign, memalign and free, so C code and library internals are seen
// too. Sanitizer builds and other platforms see operator new/delete only.
//
// Where malloc is seen, calls that may make the thread wait are counted as well: locking a mutex
// or a shared mutex, sleeping, and writing to a file or the console with std::cout, std::ofstream,
// fwrite, fputs, fputc or write. Not seen: printf, opening a file, and what libc does internally.
// A condition variable is not counted itself, only the mutex that goes with it.

#include <cstddef>

namespace res::test {

std::size_t rt_allocations() noexcept; // since the last reset
std::size_t rt_frees() noexcept;       // of non-null pointers, since the last reset
void reset_rt_allocations() noexcept;  // both counters
std::size_t rt_waits() noexcept;       // calls that may wait, since the last reset
void reset_rt_waits() noexcept;
bool rt_guard_sees_malloc() noexcept;  // and calls that may wait

class RtScope {
public:
    RtScope() noexcept;
    ~RtScope();
    RtScope(const RtScope&) = delete;
    RtScope& operator=(const RtScope&) = delete;
};

} // namespace res::test
