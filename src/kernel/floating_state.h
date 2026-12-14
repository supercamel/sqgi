#pragma once
#include "kernel.h"
#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace sqkernel {
// Use the same controls when evaluating constant expressions and when
// executing a kernel. Restore the caller's rounding mode and sticky flags.
struct FloatingState {
#if defined(__x86_64__) || defined(_M_X64)
    unsigned old;
    FloatingState():old(_mm_getcsr()) { _mm_setcsr((old & ~unsigned(0xe040)) | 0x1f80); }
    ~FloatingState() { _mm_setcsr(old); }
#elif defined(__aarch64__) && defined(__linux__)
    uint64_t control,status;
    FloatingState() {
        __asm__ __volatile__("mrs %0, fpcr\n\tmrs %1, fpsr"
            : "=r"(control), "=r"(status) : : "memory");
        __asm__ __volatile__("msr fpcr, xzr\n\tmsr fpsr, xzr" : : : "memory");
    }
    ~FloatingState() {
        __asm__ __volatile__("msr fpcr, %0\n\tmsr fpsr, %1"
            : : "r"(control), "r"(status) : "memory");
    }
#endif
};
inline Status runPrepared(PreparedCall prepared,Call &call) {
#if defined(__x86_64__) || defined(_M_X64) || (defined(__aarch64__) && defined(__linux__))
    if(!prepared.floating) return (Status)prepared.entry(&call);
    FloatingState state;
    return (Status)prepared.entry(&call);
#else
    (void)prepared;(void)call;
    throw std::runtime_error("kernel backend unavailable");
#endif
}
}
