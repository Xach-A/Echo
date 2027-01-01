// How much memory the tests have in use, to see whether something that is done
// again and again leaves more and more of it behind.
#pragma once

#include <windows.h>

#include <algorithm>
#include <cstddef>

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ECHO_TESTS_HAVE_ASAN
#include <sanitizer/allocator_interface.h>
#endif
#endif

namespace echo::test {

// Bytes asked for and not given back yet. What Windows shows for a program
// can't tell: it keeps returned memory at hand for a while, hundreds of MB
// after a large network was loaded.
inline double memoryInUse() {
#ifdef ECHO_TESTS_HAVE_ASAN
    return static_cast<double>(__sanitizer_get_current_allocated_bytes());
#else
    HANDLE heaps[256];
    const DWORD n = std::min<DWORD>(GetProcessHeaps(256, heaps), 256);
    double sum = 0.0;
    for (DWORD i = 0; i < n; ++i) {
        HEAP_SUMMARY s{};
        s.cb = sizeof(s);
        if (HeapSummary(heaps[i], 0, &s)) sum += static_cast<double>(s.cbAllocated);
    }
    return sum;
#endif
}

} // namespace echo::test
