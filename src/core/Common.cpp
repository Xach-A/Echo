#include "core/Common.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <intrin.h>
#include <xmmintrin.h>
#endif

namespace echo {

void enableFlushDenormals() {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
    _mm_setcsr(_mm_getcsr() | 0x8040u); // FTZ (bit 15) | DAZ (bit 6)
#endif
}

namespace {
std::atomic<bool> basicCpu{false};
}
void pretendBasicCpu(bool on) { basicCpu = on; }

bool cpuHasAvx2() {
#if defined(__x86_64__) || defined(_M_X64)
    static const bool has = [] {
        constexpr DWORD kAvx2 = 40; // PF_AVX2_INSTRUCTIONS_AVAILABLE
        int info[4] = {};
        __cpuid(info, 1);
        return IsProcessorFeaturePresent(kAvx2) && (info[2] & (1 << 12)) != 0; // FMA
    }();
    return has && !basicCpu.load(std::memory_order_relaxed);
#else
    return false;
#endif
}

double monotonicSeconds() {
    static const double inv = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return 1.0 / static_cast<double>(f.QuadPart);
    }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) * inv;
}

} // namespace echo
