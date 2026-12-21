#pragma once
// Real-time safety detector for tests: counts heap allocations made while a RtScope is active
// on the current thread (architecture section 3, rule 1). operator new/delete are replaced in
// rt_guard.cpp for the test binary only.

#include <cstddef>

namespace res::test {

std::size_t rt_allocations() noexcept; // since the last reset
void reset_rt_allocations() noexcept;

class RtScope {
public:
    RtScope() noexcept;
    ~RtScope();
    RtScope(const RtScope&) = delete;
    RtScope& operator=(const RtScope&) = delete;
};

} // namespace res::test
