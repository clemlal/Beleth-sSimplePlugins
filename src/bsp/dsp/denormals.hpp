// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

#if defined(__SSE2__) || defined(_M_X64)
#include <immintrin.h>
#define BSP_HAS_MXCSR 1
#elif defined(_M_ARM64)
#include <intrin.h>
#endif

namespace bsp {

// Decaying tails end in denormal numbers, which are very slow on most CPUs. Round them to zero while processing, then
// give the host its own floating point mode back.
class ScopedFlushDenormals {
public:
#if defined(BSP_HAS_MXCSR)
    ScopedFlushDenormals() : saved_(_mm_getcsr()) { _mm_setcsr(static_cast<unsigned>(saved_) | 0x8040u); }
    ~ScopedFlushDenormals() { _mm_setcsr(static_cast<unsigned>(saved_)); }
#elif defined(__aarch64__)
    ScopedFlushDenormals() {
        asm volatile("mrs %0, fpcr" : "=r"(saved_));
        asm volatile("msr fpcr, %0" : : "r"(saved_ | (uint64_t{1} << 24)));
    }
    ~ScopedFlushDenormals() { asm volatile("msr fpcr, %0" : : "r"(saved_)); }
#elif defined(_M_ARM64)
    ScopedFlushDenormals() : saved_(static_cast<uint64_t>(_ReadStatusReg(ARM64_FPCR))) {
        _WriteStatusReg(ARM64_FPCR, static_cast<int64_t>(saved_ | (uint64_t{1} << 24)));
    }
    ~ScopedFlushDenormals() { _WriteStatusReg(ARM64_FPCR, static_cast<int64_t>(saved_)); }
#else
    ScopedFlushDenormals() = default;
    ~ScopedFlushDenormals() = default;
#endif
    ScopedFlushDenormals(const ScopedFlushDenormals&) = delete;
    ScopedFlushDenormals& operator=(const ScopedFlushDenormals&) = delete;

private:
#if defined(BSP_HAS_MXCSR) || defined(__aarch64__) || defined(_M_ARM64)
    uint64_t saved_ = 0;
#endif
};

}  // namespace bsp
