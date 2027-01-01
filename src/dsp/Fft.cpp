#include "dsp/Fft.h"

#include <smmintrin.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/Common.h"
#include "core/Simd.h"

namespace echo {

void makeHann(float* w, int n, bool periodic) {
    const double denom = periodic ? n : (n - 1);
    for (int i = 0; i < n; ++i) w[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPiD * i / denom));
}

void RealFft::prepare(int n) {
    n_ = n;
    half_ = n / 2;
    passes_.clear();
    int stride = 1;
    for (int len = half_; len > 1;) {
        Pass p;
        p.length = len;
        p.stride = stride;
        const int radix = len % 4 == 0 ? 4 : len % 2 == 0 ? 2 : len % 3 == 0 ? 3 : 5, q = len / radix;
        p.radix = radix;
        p.w.resize(static_cast<size_t>(q) * 2 * (radix - 1));
        for (int i = 0; i < q; ++i)
            for (int k = 1; k < radix; ++k) {
                const double a = -2.0 * kPiD * i * k / len;
                p.w[static_cast<size_t>(q) * (2 * k - 2) + i] = static_cast<float>(std::cos(a));
                p.w[static_cast<size_t>(q) * (2 * k - 1) + i] = static_cast<float>(std::sin(a));
            }
        passes_.push_back(std::move(p));
        len = q;
        stride *= radix;
    }
    postRe_.resize(static_cast<size_t>(half_ / 2) + 1);
    postIm_.resize(static_cast<size_t>(half_ / 2) + 1);
    for (int k = 0; k <= half_ / 2; ++k) {
        const double a = -2.0 * kPiD * k / n_;
        postRe_[k] = static_cast<float>(std::cos(a));
        postIm_[k] = static_cast<float>(std::sin(a));
    }
    work_.assign(static_cast<size_t>(half_) * 4, 0.0f);
}

namespace {

// Four values at a time. `One` handles the few that are left over with the
// same code.
struct Four {
    __m128 v;
    static constexpr int kWidth = 4;
    static Four load(const float* p) { return {_mm_loadu_ps(p)}; }
    static Four all(float x) { return {_mm_set1_ps(x)}; }
    void store(float* p) const { _mm_storeu_ps(p, v); }
    Four operator+(Four o) const { return {_mm_add_ps(v, o.v)}; }
    Four operator-(Four o) const { return {_mm_sub_ps(v, o.v)}; }
    Four operator*(Four o) const { return {_mm_mul_ps(v, o.v)}; }
};
struct One {
    float v;
    static constexpr int kWidth = 1;
    static One load(const float* p) { return {*p}; }
    static One all(float x) { return {x}; }
    void store(float* p) const { *p = v; }
    One operator+(One o) const { return {v + o.v}; }
    One operator-(One o) const { return {v - o.v}; }
    One operator*(One o) const { return {v * o.v}; }
};

// A short transform of `Radix` values taken `step` apart, then the turns.
template <typename V, int Radix>
struct Butterfly {
    V r[Radix], i[Radix];
    Butterfly(const float* re, const float* im, int step) {
        V x[Radix], y[Radix];
        for (int k = 0; k < Radix; ++k) {
            x[k] = V::load(re + k * step);
            y[k] = V::load(im + k * step);
        }
        if constexpr (Radix == 2) {
            r[0] = x[0] + x[1]; i[0] = y[0] + y[1];
            r[1] = x[0] - x[1]; i[1] = y[0] - y[1];
        } else if constexpr (Radix == 3) {
            const V half = V::all(0.5f), root = V::all(0.866025404f);
            const V sr = x[1] + x[2], si = y[1] + y[2], dr = (x[1] - x[2]) * root, di = (y[1] - y[2]) * root;
            const V mr = x[0] - sr * half, mi = y[0] - si * half;
            r[0] = x[0] + sr; i[0] = y[0] + si;
            r[1] = mr + di; i[1] = mi - dr;
            r[2] = mr - di; i[2] = mi + dr;
        } else if constexpr (Radix == 4) {
            const V sr = x[0] + x[2], si = y[0] + y[2], tr = x[0] - x[2], ti = y[0] - y[2];
            const V ur = x[1] + x[3], ui = y[1] + y[3], vr = x[1] - x[3], vi = y[1] - y[3];
            r[0] = sr + ur; i[0] = si + ui;
            r[1] = tr + vi; i[1] = ti - vr;
            r[2] = sr - ur; i[2] = si - ui;
            r[3] = tr - vi; i[3] = ti + vr;
        } else {
            const V c1 = V::all(0.309016994f), c2 = V::all(-0.809016994f), s1 = V::all(0.951056516f), s2 = V::all(0.587785252f);
            const V ar = x[1] + x[4], ai = y[1] + y[4], br = x[2] + x[3], bi = y[2] + y[3];
            const V cr = x[1] - x[4], ci = y[1] - y[4], dr = x[2] - x[3], di = y[2] - y[3];
            const V pr = x[0] + ar * c1 + br * c2, pi = y[0] + ai * c1 + bi * c2;
            const V qr = x[0] + ar * c2 + br * c1, qi = y[0] + ai * c2 + bi * c1;
            const V ur = cr * s1 + dr * s2, ui = ci * s1 + di * s2, vr = cr * s2 - dr * s1, vi = ci * s2 - di * s1;
            r[0] = x[0] + ar + br; i[0] = y[0] + ai + bi;
            r[1] = pr + ui; i[1] = pi - ur;
            r[4] = pr - ui; i[4] = pi + ur;
            r[2] = qr + vi; i[2] = qi - vr;
            r[3] = qr - vi; i[3] = qi + vr;
        }
    }
    void turn(int k, V wr, V wi) {
        const V x = r[k] * wr - i[k] * wi;
        i[k] = r[k] * wi + i[k] * wr;
        r[k] = x;
    }
};

// The same turn for a whole run of `stride` values.
template <typename V, int Radix>
int passRun(const float* re, const float* im, float* outRe, float* outIm, int step, int stride, int from, const float* w) {
    int j = from;
    for (; j + V::kWidth <= stride; j += V::kWidth) {
        Butterfly<V, Radix> b(re + j, im + j, step);
        for (int k = 1; k < Radix; ++k) b.turn(k, V::all(w[2 * k - 2]), V::all(w[2 * k - 1]));
        for (int k = 0; k < Radix; ++k) {
            b.r[k].store(outRe + j + k * stride);
            b.i[k].store(outIm + j + k * stride);
        }
    }
    return j;
}

template <int Radix>
void pass(const float* re, const float* im, float* outRe, float* outIm, int length, int stride, const float* w) {
    const int q = length / Radix;
    int p = 0;
    if constexpr (Radix == 4) {
        // The first pass: four different turns at a time, outputs side by side.
        for (; stride == 1 && p + 4 <= q; p += 4) {
            Butterfly<Four, 4> b(re + p, im + p, q);
            for (int k = 1; k < 4; ++k) b.turn(k, Four::load(w + (2 * k - 2) * q + p), Four::load(w + (2 * k - 1) * q + p));
            _MM_TRANSPOSE4_PS(b.r[0].v, b.r[1].v, b.r[2].v, b.r[3].v);
            _MM_TRANSPOSE4_PS(b.i[0].v, b.i[1].v, b.i[2].v, b.i[3].v);
            for (int k = 0; k < 4; ++k) {
                b.r[k].store(outRe + 4 * p + 4 * k);
                b.i[k].store(outIm + 4 * p + 4 * k);
            }
        }
    }
    for (; p < q; ++p) {
        float turn[2 * (Radix - 1)];
        for (int k = 0; k < 2 * (Radix - 1); ++k) turn[k] = w[k * q + p];
        const int in = p * stride, out = Radix * p * stride, step = q * stride;
        const int j = passRun<Four, Radix>(re + in, im + in, outRe + out, outIm + out, step, stride, 0, turn);
        passRun<One, Radix>(re + in, im + in, outRe + out, outIm + out, step, stride, j, turn);
    }
}

inline __m128 reversed(const float* p) {
    const __m128 v = _mm_loadu_ps(p);
    return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 1, 2, 3));
}
inline void storeReversed(float* p, __m128 v) { _mm_storeu_ps(p, _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 1, 2, 3))); }

} // namespace

// The result ends up in re/im (the two pairs of arrays swap roles per pass).
void RealFft::transform(float*& re, float*& im, float*& re2, float*& im2) const {
    for (const Pass& p : passes_) {
        switch (p.radix) {
        case 2: pass<2>(re, im, re2, im2, p.length, p.stride, p.w.data()); break;
        case 3: pass<3>(re, im, re2, im2, p.length, p.stride, p.w.data()); break;
        case 4: pass<4>(re, im, re2, im2, p.length, p.stride, p.w.data()); break;
        default: pass<5>(re, im, re2, im2, p.length, p.stride, p.w.data()); break;
        }
        std::swap(re, re2);
        std::swap(im, im2);
    }
}

void RealFft::forward(const float* in, float* out) { forward(in, out, work_.data()); }
void RealFft::inverse(const float* in, float* out) { inverse(in, out, work_.data()); }

void RealFft::forward(const float* in, float* out, float* work) const {
    const int m = half_;
    float *zr = work, *zi = zr + m, *t0 = zi + m, *t1 = t0 + m;
    simd::deinterleave2(in, zr, zi, m); // z[k] = x[2k] + i x[2k+1]
    transform(zr, zi, t0, t1);
    // Split into the spectrum of the real sequence, two mirrored bins at once.
    out[0] = zr[0] + zi[0];
    out[1] = 0.0f;
    out[2 * m] = zr[0] - zi[0];
    out[2 * m + 1] = 0.0f;
    int k = 1;
    const __m128 h = _mm_set1_ps(0.5f);
    for (; k + 4 <= m / 2; k += 4) {
        const int c = m - k - 3; // the mirrored four, in reverse
        const __m128 ar = _mm_loadu_ps(zr + k), ai = _mm_loadu_ps(zi + k), br = reversed(zr + c), bi = reversed(zi + c);
        const __m128 er = _mm_mul_ps(h, _mm_add_ps(ar, br)), ei = _mm_mul_ps(h, _mm_sub_ps(ai, bi)); // even part
        const __m128 orr = _mm_mul_ps(h, _mm_add_ps(ai, bi)), oi = _mm_mul_ps(h, _mm_sub_ps(br, ar)); // odd part
        const __m128 wr = _mm_loadu_ps(&postRe_[k]), wi = _mm_loadu_ps(&postIm_[k]);
        const __m128 tr = _mm_sub_ps(_mm_mul_ps(orr, wr), _mm_mul_ps(oi, wi));
        const __m128 ti = _mm_add_ps(_mm_mul_ps(orr, wi), _mm_mul_ps(oi, wr));
        const __m128 xr = _mm_add_ps(er, tr), xi = _mm_add_ps(ei, ti);
        _mm_storeu_ps(out + 2 * k, _mm_unpacklo_ps(xr, xi));
        _mm_storeu_ps(out + 2 * k + 4, _mm_unpackhi_ps(xr, xi));
        __m128 yr = _mm_sub_ps(er, tr), yi = _mm_sub_ps(ti, ei);
        yr = _mm_shuffle_ps(yr, yr, _MM_SHUFFLE(0, 1, 2, 3));
        yi = _mm_shuffle_ps(yi, yi, _MM_SHUFFLE(0, 1, 2, 3));
        _mm_storeu_ps(out + 2 * c, _mm_unpacklo_ps(yr, yi));
        _mm_storeu_ps(out + 2 * c + 4, _mm_unpackhi_ps(yr, yi));
    }
    for (; k <= m / 2; ++k) {
        const int c = m - k;
        const float er = 0.5f * (zr[k] + zr[c]), ei = 0.5f * (zi[k] - zi[c]);
        const float orr = 0.5f * (zi[k] + zi[c]), oi = 0.5f * (zr[c] - zr[k]);
        const float tr = orr * postRe_[k] - oi * postIm_[k], ti = orr * postIm_[k] + oi * postRe_[k];
        out[2 * k] = er + tr;
        out[2 * k + 1] = ei + ti;
        out[2 * c] = er - tr;
        out[2 * c + 1] = ti - ei;
    }
}

void RealFft::inverse(const float* in, float* out, float* work) const {
    const int m = half_;
    float *zr = work, *zi = zr + m, *t0 = zi + m, *t1 = t0 + m;
    {
        const float er = 0.5f * (in[0] + in[2 * m]), ei = 0.5f * (in[1] - in[2 * m + 1]);
        const float dr = 0.5f * (in[0] - in[2 * m]), di = 0.5f * (in[1] + in[2 * m + 1]);
        zr[0] = er - di;
        zi[0] = ei + dr;
    }
    int k = 1;
    const __m128 h = _mm_set1_ps(0.5f);
    for (; k + 4 <= m / 2; k += 4) {
        const int c = m - k - 3;
        const __m128 a0 = _mm_loadu_ps(in + 2 * k), a1 = _mm_loadu_ps(in + 2 * k + 4);
        const __m128 b0 = _mm_loadu_ps(in + 2 * c), b1 = _mm_loadu_ps(in + 2 * c + 4);
        const __m128 xr = _mm_shuffle_ps(a0, a1, _MM_SHUFFLE(2, 0, 2, 0)), xi = _mm_shuffle_ps(a0, a1, _MM_SHUFFLE(3, 1, 3, 1));
        const __m128 yr = _mm_shuffle_ps(b1, b0, _MM_SHUFFLE(0, 2, 0, 2)), yi = _mm_shuffle_ps(b1, b0, _MM_SHUFFLE(1, 3, 1, 3));
        const __m128 er = _mm_mul_ps(h, _mm_add_ps(xr, yr)), ei = _mm_mul_ps(h, _mm_sub_ps(xi, yi));
        const __m128 dr = _mm_mul_ps(h, _mm_sub_ps(xr, yr)), di = _mm_mul_ps(h, _mm_add_ps(xi, yi));
        const __m128 wr = _mm_loadu_ps(&postRe_[k]), wi = _mm_loadu_ps(&postIm_[k]);
        const __m128 orr = _mm_add_ps(_mm_mul_ps(dr, wr), _mm_mul_ps(di, wi)); // times the conjugate turn
        const __m128 oi = _mm_sub_ps(_mm_mul_ps(di, wr), _mm_mul_ps(dr, wi));
        _mm_storeu_ps(zr + k, _mm_sub_ps(er, oi));
        _mm_storeu_ps(zi + k, _mm_add_ps(ei, orr));
        storeReversed(zr + c, _mm_add_ps(er, oi));
        storeReversed(zi + c, _mm_sub_ps(orr, ei));
    }
    for (; k <= m / 2; ++k) {
        const int c = m - k;
        const float er = 0.5f * (in[2 * k] + in[2 * c]), ei = 0.5f * (in[2 * k + 1] - in[2 * c + 1]);
        const float dr = 0.5f * (in[2 * k] - in[2 * c]), di = 0.5f * (in[2 * k + 1] + in[2 * c + 1]);
        const float orr = dr * postRe_[k] + di * postIm_[k], oi = di * postRe_[k] - dr * postIm_[k];
        zr[k] = er - oi;
        zi[k] = ei + orr;
        zr[c] = er + oi;
        zi[c] = orr - ei;
    }
    // Swapping real and imaginary parts turns the transform into its inverse.
    transform(zi, zr, t0, t1);
    const float scale = 1.0f / static_cast<float>(m);
    for (int i = 0; i < m; ++i) {
        zr[i] *= scale;
        zi[i] *= scale;
    }
    simd::interleave2(zr, zi, out, m);
}

} // namespace echo
