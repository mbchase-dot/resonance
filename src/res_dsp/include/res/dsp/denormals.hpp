#pragma once
// Denormal handling for the real-time thread (architecture section 3, rule 5).
//
// A filter or feedback loop fed with silence decays into denormal numbers, which the CPU
// computes 10 to 100 times slower. ScopedFlushDenormals switches the current thread to
// flush-to-zero / denormals-are-zero and puts the caller's floating-point control register back
// exactly as it was (rounding mode, exception masks and sticky flags included) when it goes out
// of scope. The thread belongs to the host (audiodg.exe), so its state must not leak.
//
// Placed where the real-time thread enters our code: GraphHost::process and
// Resampler::process. Effects do not need their own.

#include <cstdint>

#if defined(_M_X64) || defined(__x86_64__) || defined(__SSE2__) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define RES_DENORMALS_SSE 1
#include <xmmintrin.h>
#elif defined(_M_ARM64)
#define RES_DENORMALS_ARM64_MSVC 1
#include <intrin.h>
#elif defined(__aarch64__)
#define RES_DENORMALS_ARM64_GNU 1
#endif

namespace res::dsp {

class ScopedFlushDenormals {
public:
    ScopedFlushDenormals() noexcept : saved_(read()) { write(saved_ | kFlushBits); }
    ~ScopedFlushDenormals() { write(saved_); }
    ScopedFlushDenormals(const ScopedFlushDenormals&) = delete;
    ScopedFlushDenormals& operator=(const ScopedFlushDenormals&) = delete;

#if defined(RES_DENORMALS_SSE)
    using Register = std::uint32_t;                  // MXCSR
    static constexpr Register kFlushBits = 0x8040;   // FTZ (bit 15) | DAZ (bit 6)
    static Register read() noexcept { return _mm_getcsr(); }
    static void write(Register r) noexcept { _mm_setcsr(r); }
#elif defined(RES_DENORMALS_ARM64_MSVC)
    using Register = std::uint64_t;                  // FPCR
    static constexpr Register kFlushBits = 1u << 24; // FZ: inputs and results
    static constexpr int kFpcr = 0x5A20;             // system register op0=3 op1=3 CRn=4 CRm=4 op2=0
    static Register read() noexcept { return static_cast<Register>(_ReadStatusReg(kFpcr)); }
    static void write(Register r) noexcept { _WriteStatusReg(kFpcr, static_cast<__int64>(r)); }
#elif defined(RES_DENORMALS_ARM64_GNU)
    using Register = std::uint64_t;                  // FPCR
    static constexpr Register kFlushBits = 1u << 24; // FZ: inputs and results
    static Register read() noexcept {
        Register r = 0;
        __asm__ __volatile__("mrs %0, fpcr" : "=r"(r));
        return r;
    }
    static void write(Register r) noexcept { __asm__ __volatile__("msr fpcr, %0" : : "r"(r)); }
#else // unknown CPU: no control register to set, so audio is right but silence may cost more
    using Register = std::uint32_t;
    static constexpr Register kFlushBits = 0;
    static Register read() noexcept { return 0; }
    static void write(Register) noexcept {}
#endif

private:
    Register saved_;
};

} // namespace res::dsp
