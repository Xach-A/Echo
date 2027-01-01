// Loops the audio thread runs on every sample of every channel, four samples
// at a time (SSE, which every 64-bit PC has; Echo is built for SSE4.1).
#pragma once

#include <smmintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace echo::simd {

inline float sum(__m128 v) {
    v = _mm_add_ps(v, _mm_movehl_ps(v, v));
    return _mm_cvtss_f32(_mm_add_ss(v, _mm_shuffle_ps(v, v, 1)));
}

inline float maximum(__m128 v) {
    v = _mm_max_ps(v, _mm_movehl_ps(v, v));
    return _mm_cvtss_f32(_mm_max_ss(v, _mm_shuffle_ps(v, v, 1)));
}

inline __m128 abs(__m128 v) { return _mm_andnot_ps(_mm_set1_ps(-0.0f), v); }

inline void interleave2(const float* l, const float* r, float* out, int n) {
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128 a = _mm_loadu_ps(l + i), b = _mm_loadu_ps(r + i);
        _mm_storeu_ps(out + 2 * i, _mm_unpacklo_ps(a, b));
        _mm_storeu_ps(out + 2 * i + 4, _mm_unpackhi_ps(a, b));
    }
    for (; i < n; ++i) {
        out[2 * i] = l[i];
        out[2 * i + 1] = r[i];
    }
}

inline void deinterleave2(const float* in, float* l, float* r, int n) {
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128 a = _mm_loadu_ps(in + 2 * i), b = _mm_loadu_ps(in + 2 * i + 4);
        _mm_storeu_ps(l + i, _mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0)));
        _mm_storeu_ps(r + i, _mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1)));
    }
    for (; i < n; ++i) {
        l[i] = in[2 * i];
        r[i] = in[2 * i + 1];
    }
}

// Largest magnitude. NaN samples are passed over.
inline float peak(const float* x, int n) {
    __m128 p = _mm_setzero_ps();
    int i = 0;
    for (; i + 4 <= n; i += 4) p = _mm_max_ps(abs(_mm_loadu_ps(x + i)), p); // NaN: keeps p
    float m = maximum(p);
    for (; i < n; ++i) {
        const float a = std::fabs(x[i]);
        m = a > m ? a : m;
    }
    return m;
}

struct Levels {
    float peak = 0.0f, sumOfSquares = 0.0f;
    uint32_t over = 0; // samples at or above the limit
};

inline Levels levels(const float* x, int n, float limit) {
    __m128 p = _mm_setzero_ps(), s = _mm_setzero_ps();
    __m128i over = _mm_setzero_si128();
    const __m128 lim = _mm_set1_ps(limit);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128 v = _mm_loadu_ps(x + i), a = abs(v);
        p = _mm_max_ps(a, p);
        s = _mm_add_ps(s, _mm_mul_ps(v, v));
        over = _mm_sub_epi32(over, _mm_castps_si128(_mm_cmpge_ps(a, lim)));
    }
    over = _mm_add_epi32(over, _mm_shuffle_epi32(over, _MM_SHUFFLE(1, 0, 3, 2)));
    over = _mm_add_epi32(over, _mm_shuffle_epi32(over, _MM_SHUFFLE(2, 3, 0, 1)));
    Levels r{maximum(p), sum(s), static_cast<uint32_t>(_mm_cvtsi128_si32(over))};
    for (; i < n; ++i) {
        const float a = std::fabs(x[i]);
        r.peak = a > r.peak ? a : r.peak;
        r.sumOfSquares += x[i] * x[i];
        r.over += a >= limit;
    }
    return r;
}

// True when every sample is a number between -limit and limit.
inline bool within(const float* x, int n, float limit) {
    const __m128 lim = _mm_set1_ps(limit);
    __m128 ok = _mm_castsi128_ps(_mm_set1_epi32(-1));
    int i = 0;
    for (; i + 4 <= n; i += 4) ok = _mm_and_ps(ok, _mm_cmplt_ps(abs(_mm_loadu_ps(x + i)), lim)); // false for NaN
    bool all = _mm_movemask_ps(ok) == 15;
    for (; i < n; ++i) all = all && std::fabs(x[i]) < limit;
    return all;
}

// Fixed delay: x goes into the ring, what was there `size` samples ago comes out.
inline void delay(float* ring, int size, int& pos, float* x, int n) {
    while (n > 0) {
        const int part = std::min(n, size - pos);
        float* d = ring + pos;
        int i = 0;
        for (; i + 4 <= part; i += 4) {
            const __m128 a = _mm_loadu_ps(d + i), b = _mm_loadu_ps(x + i);
            _mm_storeu_ps(d + i, b);
            _mm_storeu_ps(x + i, a);
        }
        for (; i < part; ++i) std::swap(d[i], x[i]);
        pos = pos + part == size ? 0 : pos + part;
        x += part;
        n -= part;
    }
}

} // namespace echo::simd
