#include "rt_guard.hpp"

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <new>
#if defined(_WIN32)
#include <malloc.h> // _aligned_malloc: neither MSVC nor MinGW has std::aligned_alloc
#endif

// glibc lets a program define its own malloc family and keeps the real one reachable as
// __libc_*. Sanitizers bring their own malloc, so leave it alone there.
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define RES_GUARD_SANITIZER 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define RES_GUARD_SANITIZER 1
#endif
#if defined(__linux__) && defined(__GLIBC__) && !defined(RES_GUARD_SANITIZER)
#define RES_GUARD_MALLOC 1
#endif

namespace {
thread_local int g_depth = 0;
std::atomic<std::size_t> g_allocs{0};
std::atomic<std::size_t> g_frees{0};

void count_alloc() noexcept {
    if (g_depth > 0) g_allocs.fetch_add(1, std::memory_order_relaxed);
}
void count_free(const void* p) noexcept {
    if (p && g_depth > 0) g_frees.fetch_add(1, std::memory_order_relaxed);
}

// operator new/delete end in malloc/free; where those count, don't count twice.
#if defined(RES_GUARD_MALLOC)
void count_new() noexcept {}
void count_delete(const void*) noexcept {}
#else
void count_new() noexcept { count_alloc(); }
void count_delete(const void* p) noexcept { count_free(p); }
#endif

void* counted_alloc(std::size_t n) noexcept {
    count_new();
    return std::malloc(n ? n : 1);
}
void* checked_alloc(std::size_t n) {
    if (void* p = counted_alloc(n)) return p;
    throw std::bad_alloc();
}
void checked_free(void* p) noexcept {
    count_delete(p);
    std::free(p);
}
void checked_aligned_free(void* p) noexcept {
    count_delete(p);
#if defined(_WIN32)
    _aligned_free(p);
#else
    std::free(p);
#endif
}
} // namespace

#if defined(RES_GUARD_MALLOC)
extern "C" {
void* __libc_malloc(std::size_t);
void* __libc_calloc(std::size_t, std::size_t);
void* __libc_realloc(void*, std::size_t);
void* __libc_memalign(std::size_t, std::size_t);
void __libc_free(void*);

void* malloc(std::size_t n) noexcept {
    count_alloc();
    return __libc_malloc(n);
}
void* calloc(std::size_t n, std::size_t size) noexcept {
    count_alloc();
    return __libc_calloc(n, size);
}
void* realloc(void* p, std::size_t n) noexcept {
    count_alloc();
    return __libc_realloc(p, n);
}
void* aligned_alloc(std::size_t align, std::size_t n) noexcept {
    count_alloc();
    return __libc_memalign(align, n);
}
void* memalign(std::size_t align, std::size_t n) noexcept {
    count_alloc();
    return __libc_memalign(align, n);
}
int posix_memalign(void** out, std::size_t align, std::size_t n) noexcept {
    count_alloc();
    if (align % sizeof(void*) != 0 || (align & (align - 1)) != 0 || align == 0) return EINVAL;
    void* p = __libc_memalign(align, n);
    if (!p) return ENOMEM;
    *out = p;
    return 0;
}
void free(void* p) noexcept {
    count_free(p);
    __libc_free(p);
}
} // extern "C"
#endif

namespace res::test {
std::size_t rt_allocations() noexcept { return g_allocs.load(); }
std::size_t rt_frees() noexcept { return g_frees.load(); }
void reset_rt_allocations() noexcept {
    g_allocs = 0;
    g_frees = 0;
}
bool rt_guard_sees_malloc() noexcept {
#if defined(RES_GUARD_MALLOC)
    return true;
#else
    return false;
#endif
}
RtScope::RtScope() noexcept { ++g_depth; }
RtScope::~RtScope() { --g_depth; }
} // namespace res::test

void* operator new(std::size_t n) { return checked_alloc(n); }
void* operator new[](std::size_t n) { return checked_alloc(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { return counted_alloc(n); }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { return counted_alloc(n); }
void* operator new(std::size_t n, std::align_val_t a) {
    count_new();
    const std::size_t al = static_cast<std::size_t>(a);
#if defined(_WIN32)
    if (void* p = _aligned_malloc(n ? n : 1, al)) return p;
#else
    if (void* p = std::aligned_alloc(al, (n + al - 1) / al * al)) return p;
#endif
    throw std::bad_alloc();
}
void operator delete(void* p, std::align_val_t) noexcept { checked_aligned_free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { checked_aligned_free(p); }
void operator delete(void* p) noexcept { checked_free(p); }
void operator delete[](void* p) noexcept { checked_free(p); }
void operator delete(void* p, std::size_t) noexcept { checked_free(p); }
void operator delete[](void* p, std::size_t) noexcept { checked_free(p); }
