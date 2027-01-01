// Four logarithms, exponentials, sines or angles at a time (SSE4.1). Accurate
// to about 1e-7 (the last bit or two of a float): polynomial fits on a reduced
// range. For the spectral effects, which need thousands of these per frame.
#pragma once

#include <smmintrin.h>

namespace echo::vec {

inline __m128 madd(__m128 a, __m128 b, __m128 c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
inline __m128 set(float v) { return _mm_set1_ps(v); }

// The range reductions subtract a constant in two or three parts to keep the
// low bits. This keeps the compiler from joining those parts again.
inline __m128 inOrder(__m128 v) {
#if defined(__clang__)
    return __arithmetic_fence(v);
#else
    return v;
#endif
}

// Natural logarithm; x must be a positive, normal number.
inline __m128 log(__m128 x) {
    // x = m * 2^e with m in [sqrt(1/2), sqrt(2)); log(m) = 2 atanh((m - 1) / (m + 1)).
    const __m128i i = _mm_castps_si128(x);
    const __m128i off = _mm_sub_epi32(i, _mm_set1_epi32(0x3f3504f3));
    const __m128 e = _mm_cvtepi32_ps(_mm_srai_epi32(off, 23));
    const __m128i mant = _mm_add_epi32(_mm_and_si128(off, _mm_set1_epi32(0x007fffff)), _mm_set1_epi32(0x3f3504f3));
    const __m128 f = _mm_sub_ps(_mm_castsi128_ps(mant), set(1.0f));
    const __m128 s = _mm_div_ps(f, _mm_add_ps(f, set(2.0f)));
    const __m128 z = _mm_mul_ps(s, s);
    __m128 p = madd(set(0.2332198142f), z, set(0.2855127025f));
    p = madd(p, z, set(0.4000011496f));
    p = madd(p, z, set(0.6666666658f));
    const __m128 lo = madd(_mm_mul_ps(p, z), s, _mm_mul_ps(e, set(-2.12194440e-4f)));
    return _mm_add_ps(inOrder(madd(e, set(0.693359375f), _mm_add_ps(s, s))), inOrder(lo));
}

// e^x for x in about [-87, 88] (clamped).
inline __m128 exp(__m128 x) {
    x = _mm_min_ps(_mm_max_ps(x, set(-87.0f)), set(88.0f));
    const __m128 k = _mm_round_ps(_mm_mul_ps(x, set(1.44269504f)), _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    __m128 r = inOrder(madd(k, set(-0.693359375f), x));
    r = madd(k, set(2.12194440e-4f), r);
    __m128 p = madd(set(0.0013941111f), r, set(0.0083631753f));
    p = madd(p, r, set(0.0416663753f));
    p = madd(p, r, set(0.1666657701f));
    p = madd(p, r, set(0.5000000027f));
    const __m128 y = _mm_add_ps(madd(_mm_mul_ps(p, r), r, r), set(1.0f));
    return _mm_castsi128_ps(_mm_add_epi32(_mm_castps_si128(y), _mm_slli_epi32(_mm_cvtps_epi32(k), 23)));
}

// Sine and cosine; for angles up to a few thousand.
inline void sincos(__m128 x, __m128& s, __m128& c) {
    const __m128 q = _mm_round_ps(_mm_mul_ps(x, set(0.636619772f)), _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    __m128 r = inOrder(madd(q, set(-1.5703125f), x));
    r = inOrder(madd(q, set(-4.837512969970703e-4f), r));
    r = madd(q, set(-7.549789948768648e-8f), r);
    const __m128 z = _mm_mul_ps(r, r);
    __m128 ps = madd(set(-1.9588008e-4f), z, set(8.3327490e-3f));
    ps = madd(ps, z, set(-0.1666666466f));
    ps = madd(_mm_mul_ps(ps, z), r, r);
    __m128 pc = madd(set(2.4547775e-5f), z, set(-1.3888302e-3f));
    pc = madd(pc, z, set(0.0416666646f));
    pc = madd(_mm_mul_ps(pc, z), z, madd(z, set(-0.5f), set(1.0f)));
    const __m128i n = _mm_cvtps_epi32(q);
    // Odd quarter turns swap the two; the signs follow the quarter.
    const __m128 swap = _mm_castsi128_ps(_mm_slli_epi32(n, 31));
    const __m128 signS = _mm_castsi128_ps(_mm_slli_epi32(_mm_and_si128(n, _mm_set1_epi32(2)), 30));
    const __m128 signC = _mm_castsi128_ps(_mm_slli_epi32(_mm_and_si128(_mm_add_epi32(n, _mm_set1_epi32(1)), _mm_set1_epi32(2)), 30));
    s = _mm_xor_ps(_mm_blendv_ps(ps, pc, swap), signS);
    c = _mm_xor_ps(_mm_blendv_ps(pc, ps, swap), signC);
}

// Angle of (x, y) in [-pi, pi]; 0 for (0, 0).
inline __m128 atan2(__m128 y, __m128 x) {
    const __m128 signBit = set(-0.0f);
    const __m128 ax = _mm_andnot_ps(signBit, x), ay = _mm_andnot_ps(signBit, y);
    const __m128 hi = _mm_max_ps(ax, ay), lo = _mm_min_ps(ax, ay);
    // Two steps bring the ratio to [-tan(pi/8), tan(pi/8)]: the smaller over
    // the larger, then a turn by pi/4.
    const __m128 turn = _mm_cmpgt_ps(lo, _mm_mul_ps(hi, set(0.414213562f)));
    const __m128 num = _mm_blendv_ps(lo, _mm_sub_ps(lo, hi), turn);
    const __m128 den = _mm_max_ps(_mm_blendv_ps(hi, _mm_add_ps(lo, hi), turn), set(1.17549435e-38f));
    const __m128 a = _mm_div_ps(num, den);
    const __m128 z = _mm_mul_ps(a, a);
    __m128 p = madd(set(-0.0646684461f), z, set(0.1074886195f));
    p = madd(p, z, set(-0.1426450759f));
    p = madd(p, z, set(0.1999955952f));
    p = madd(p, z, set(-0.3333333186f));
    __m128 r = madd(_mm_mul_ps(p, z), a, a);
    r = _mm_add_ps(r, _mm_and_ps(turn, set(0.785398163f)));
    const __m128 steep = _mm_cmpgt_ps(ay, ax);
    r = _mm_blendv_ps(r, _mm_sub_ps(set(1.57079633f), r), steep);
    r = _mm_blendv_ps(r, _mm_sub_ps(set(3.14159265f), r), x); // x negative (its sign bit)
    return _mm_or_ps(r, _mm_and_ps(signBit, y));
}

} // namespace echo::vec
