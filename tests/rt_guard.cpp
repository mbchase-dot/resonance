#include "rt_guard.hpp"

#include <atomic>
#include <cstdlib>
#include <new>
#if defined(_MSC_VER)
#include <malloc.h>
#endif

namespace {
thread_local int g_depth = 0;
std::atomic<std::size_t> g_count{0};

void* checked_alloc(std::size_t n) {
    if (g_depth > 0) g_count.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
} // namespace

namespace res::test {
std::size_t rt_allocations() noexcept { return g_count.load(); }
void reset_rt_allocations() noexcept { g_count = 0; }
RtScope::RtScope() noexcept { ++g_depth; }
RtScope::~RtScope() { --g_depth; }
} // namespace res::test

void* operator new(std::size_t n) { return checked_alloc(n); }
void* operator new[](std::size_t n) { return checked_alloc(n); }
void* operator new(std::size_t n, std::align_val_t a) {
    if (g_depth > 0) g_count.fetch_add(1, std::memory_order_relaxed);
    const std::size_t al = static_cast<std::size_t>(a);
#if defined(_MSC_VER)
    if (void* p = _aligned_malloc(n ? n : 1, al)) return p;
#else
    if (void* p = std::aligned_alloc(al, (n + al - 1) / al * al)) return p;
#endif
    throw std::bad_alloc();
}
#if defined(_MSC_VER)
void operator delete(void* p, std::align_val_t) noexcept { _aligned_free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { _aligned_free(p); }
#else
#endif
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { std::free(p); }
