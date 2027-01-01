// Real FFT for even sizes whose half has no prime factors above 5 (powers of
// two are fastest), built on a complex FFT of half the size: Stockham passes,
// four butterflies at a time. prepare() allocates; forward()/inverse() are
// real-time safe.
#pragma once

#include <vector>

namespace echo {

class RealFft {
public:
    void prepare(int n);
    int size() const { return n_; }

    // in: n real samples. out: n/2+1 complex bins, interleaved (re, im).
    void forward(const float* in, float* out);
    // in: n/2+1 complex bins (interleaved). out: n real samples, scaled by 1/n
    // so that inverse(forward(x)) == x.
    void inverse(const float* in, float* out);

    // The same with the caller's work memory (2 * size() floats), so several
    // threads can share one plan.
    void forward(const float* in, float* out, float* work) const;
    void inverse(const float* in, float* out, float* work) const;

private:
    // One pass over all data: splits transforms of `length` into `radix`
    // shorter ones.
    struct Pass {
        int radix = 4, length = 0, stride = 0;
        std::vector<float> w; // turns: for k = 1 .. radix-1, all p: re, then im
    };
    void transform(float*& re, float*& im, float*& re2, float*& im2) const;

    int n_ = 0;
    int half_ = 0;
    std::vector<Pass> passes_;
    std::vector<float> postRe_, postIm_; // exp(-2 pi i k / n), k <= n/4
    std::vector<float> work_;
};

// Hann window of length n (periodic if `periodic`).
void makeHann(float* w, int n, bool periodic = true);

} // namespace echo
