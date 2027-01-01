#include "core/Resampler.h"
#include "core/Common.h"
#include "core/Simd.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(__clang__) || defined(__GNUC__)
#define ECHO_AVX2 __attribute__((target("avx2,fma")))
#else
#define ECHO_AVX2
#endif

namespace echo {

namespace {

double besselI0(double x) {
    // Power series; converges quickly for the beta range used here.
    double sum = 1.0, term = 1.0;
    const double q = x * x * 0.25;
    for (int k = 1; k < 64; ++k) {
        term *= q / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < sum * 1e-12) break;
    }
    return sum;
}

} // namespace

void Resampler::prepare(int channels, double nominalRatio, int maxInputChunk,
                        ResamplerQuality quality) {
    channels_ = std::max(1, channels);
    nominalRatio_ = nominalRatio > 0.0 ? nominalRatio : 1.0;

    double factor = 0.90, beta = 8.0;
    switch (quality) {
    case ResamplerQuality::Low:    taps_ = 16; phases_ = 256; factor = 0.80; beta = 6.0; break;
    case ResamplerQuality::Normal: taps_ = 32; phases_ = 512; factor = 0.90; beta = 8.0; break;
    case ResamplerQuality::High:   taps_ = 64; phases_ = 512; factor = 0.94; beta = 9.5; break;
    }
    const double base = std::min(1.0, 1.0 / nominalRatio_);
    buildKernel(base * factor, beta);

    capacity_ = std::max(8192, 4 * maxInputChunk + 4 * taps_);
    buffer_.assign(static_cast<size_t>(capacity_) * channels_, 0.0f);
    reset();
}

void Resampler::buildKernel(double cutoff, double beta) {
    table_.assign(static_cast<size_t>(phases_ + 1) * taps_, 0.0f);
    const double half = taps_ * 0.5;
    const double i0b = besselI0(beta);
    for (int ph = 0; ph <= phases_; ++ph) {
        const double frac = static_cast<double>(ph) / phases_;
        double sum = 0.0;
        float* row = &table_[static_cast<size_t>(ph) * taps_];
        for (int k = 0; k < taps_; ++k) {
            const double x = frac + half - 1.0 - k; // distance from output time
            double w = 0.0;
            if (std::abs(x) < half) {
                const double r = x / half;
                w = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b;
            }
            const double y = cutoff * x;
            const double s = std::abs(y) < 1e-12 ? 1.0 : std::sin(kPiD * y) / (kPiD * y);
            const double h = cutoff * s * w;
            row[k] = static_cast<float>(h);
            sum += h;
        }
        // Normalise each phase to unity DC gain so the ripple across phases
        // does not appear as modulation noise.
        if (std::abs(sum) > 1e-9)
            for (int k = 0; k < taps_; ++k) row[k] = static_cast<float>(row[k] / sum);
    }
}

void Resampler::reset() {
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
    // Prefill half a kernel of silence so the first real sample can be
    // reached by the filter window; this is the resampler's fixed latency.
    writePos_ = taps_ / 2;
    readPos_ = taps_ / 2 - 1;
    frac_ = 0.0;
}

int Resampler::compactableFrames() const {
    return std::max(0, readPos_ - taps_ / 2 + 1);
}

void Resampler::compact() {
    const int start = compactableFrames();
    if (start <= 0) return;
    const int remain = writePos_ - start;
    if (remain > 0)
        std::memmove(buffer_.data(), buffer_.data() + static_cast<size_t>(start) * channels_,
                     static_cast<size_t>(remain) * channels_ * sizeof(float));
    writePos_ -= start;
    readPos_ -= start;
}

int Resampler::push(const float* in, int frames) {
    if (frames <= 0) return 0;
    if (writePos_ + frames > capacity_) compact();
    const int n = std::min(frames, capacity_ - writePos_);
    if (n > 0) {
        std::memcpy(buffer_.data() + static_cast<size_t>(writePos_) * channels_, in,
                    static_cast<size_t>(n) * channels_ * sizeof(float));
        writePos_ += n;
    }
    return n;
}

int Resampler::pushSilence(int frames) {
    if (frames <= 0) return 0;
    if (writePos_ + frames > capacity_) compact();
    const int n = std::min(frames, capacity_ - writePos_);
    if (n > 0) {
        std::memset(buffer_.data() + static_cast<size_t>(writePos_) * channels_, 0,
                    static_cast<size_t>(n) * channels_ * sizeof(float));
        writePos_ += n;
    }
    return n;
}

int Resampler::outputAvailable(double ratio) const {
    const int maxOffset = writePos_ - 1 - taps_ / 2 - readPos_;
    if (maxOffset < 0) return 0;
    // Largest n with floor(frac + (n-1)*ratio) <= maxOffset.
    const double v = (maxOffset + 1 - frac_) / ratio;
    int n = static_cast<int>(std::ceil(v - 1e-9));
    return std::max(0, n);
}

int Resampler::inputNeeded(int outFrames, double ratio) const {
    if (outFrames <= 0) return 0;
    const double last = frac_ + (outFrames - 1) * ratio;
    const int needWrite = readPos_ + static_cast<int>(std::floor(last + 1e-9)) + taps_ / 2 + 1;
    return std::max(0, needWrite - writePos_);
}

namespace {

// Where the filter reads for the next output frame.
struct Position {
    const float* a = nullptr;  // the kernel at the phase just before,
    const float* b = nullptr;  // the one just after,
    float between = 0.0f;      // and how far along between the two
    const float* src = nullptr;
};

// 16-tap steps for processors with AVX2 (and FMA), twice as wide.
ECHO_AVX2 inline __m256 kernelAvx2(const Position& p, int k, __m256 between) {
    const __m256 c = _mm256_loadu_ps(p.a + k);
    return _mm256_fmadd_ps(_mm256_sub_ps(_mm256_loadu_ps(p.b + k), c), between, c);
}

ECHO_AVX2 void monoAvx2(const Position& p, int taps, float* dst) {
    const __m256 f = _mm256_set1_ps(p.between);
    __m256 s0 = _mm256_setzero_ps(), s1 = _mm256_setzero_ps();
    for (int k = 0; k < taps; k += 16) {
        s0 = _mm256_fmadd_ps(_mm256_loadu_ps(p.src + k), kernelAvx2(p, k, f), s0);
        s1 = _mm256_fmadd_ps(_mm256_loadu_ps(p.src + k + 8), kernelAvx2(p, k + 8, f), s1);
    }
    s0 = _mm256_add_ps(s0, s1);
    __m128 v = _mm_add_ps(_mm256_castps256_ps128(s0), _mm256_extractf128_ps(s0, 1));
    v = _mm_add_ps(v, _mm_movehl_ps(v, v));
    _mm_store_ss(dst, _mm_add_ss(v, _mm_shuffle_ps(v, v, 1)));
}

ECHO_AVX2 void stereoAvx2(const Position& p, int taps, float* dst) {
    const __m256 f = _mm256_set1_ps(p.between);
    const __m256i lo = _mm256_setr_epi32(0, 0, 1, 1, 2, 2, 3, 3), hi = _mm256_setr_epi32(4, 4, 5, 5, 6, 6, 7, 7);
    __m256 s0 = _mm256_setzero_ps(), s1 = _mm256_setzero_ps();
    for (int k = 0; k < taps; k += 8) {
        const __m256 c = kernelAvx2(p, k, f);
        s0 = _mm256_fmadd_ps(_mm256_loadu_ps(p.src + 2 * k), _mm256_permutevar8x32_ps(c, lo), s0);
        s1 = _mm256_fmadd_ps(_mm256_loadu_ps(p.src + 2 * k + 8), _mm256_permutevar8x32_ps(c, hi), s1);
    }
    s0 = _mm256_add_ps(s0, s1); // left, right, left, right, ...
    __m128 v = _mm_add_ps(_mm256_castps256_ps128(s0), _mm256_extractf128_ps(s0, 1));
    _mm_storel_pi(reinterpret_cast<__m64*>(dst), _mm_add_ps(v, _mm_movehl_ps(v, v)));
}

inline __m128 kernelSse(const Position& p, int k, __m128 between) {
    const __m128 c = _mm_loadu_ps(p.a + k);
    return _mm_add_ps(c, _mm_mul_ps(_mm_sub_ps(_mm_loadu_ps(p.b + k), c), between));
}

void monoSse(const Position& p, int taps, float* dst) {
    const __m128 f = _mm_set1_ps(p.between);
    __m128 s0 = _mm_setzero_ps(), s1 = _mm_setzero_ps();
    for (int k = 0; k < taps; k += 8) {
        s0 = _mm_add_ps(s0, _mm_mul_ps(_mm_loadu_ps(p.src + k), kernelSse(p, k, f)));
        s1 = _mm_add_ps(s1, _mm_mul_ps(_mm_loadu_ps(p.src + k + 4), kernelSse(p, k + 4, f)));
    }
    *dst = simd::sum(_mm_add_ps(s0, s1));
}

void stereoSse(const Position& p, int taps, float* dst) {
    const __m128 f = _mm_set1_ps(p.between);
    __m128 s0 = _mm_setzero_ps(), s1 = _mm_setzero_ps();
    for (int k = 0; k < taps; k += 4) {
        const __m128 c = kernelSse(p, k, f);
        s0 = _mm_add_ps(s0, _mm_mul_ps(_mm_loadu_ps(p.src + 2 * k), _mm_unpacklo_ps(c, c)));
        s1 = _mm_add_ps(s1, _mm_mul_ps(_mm_loadu_ps(p.src + 2 * k + 4), _mm_unpackhi_ps(c, c)));
    }
    s0 = _mm_add_ps(s0, s1); // left, right, left, right
    _mm_storel_pi(reinterpret_cast<__m64*>(dst), _mm_add_ps(s0, _mm_movehl_ps(s0, s0)));
}

void surround(const Position& p, int taps, int ch, float* dst) {
    alignas(16) float coeff[64];
    const __m128 f = _mm_set1_ps(p.between);
    for (int k = 0; k < taps; k += 4) _mm_store_ps(coeff + k, kernelSse(p, k, f));
    int c = 0;
    for (; c + 4 <= ch; c += 4) {
        __m128 acc = _mm_setzero_ps();
        for (int k = 0; k < taps; ++k)
            acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(p.src + static_cast<size_t>(k) * ch + c), _mm_set1_ps(coeff[k])));
        _mm_storeu_ps(dst + c, acc);
    }
    for (; c < ch; ++c) {
        float acc = 0.0f;
        for (int k = 0; k < taps; ++k) acc += p.src[static_cast<size_t>(k) * ch + c] * coeff[k];
        dst[c] = acc;
    }
}

} // namespace

int Resampler::pull(float* out, int frames, double ratio) {
    const int avail = std::min(frames, outputAvailable(ratio));
    const int ch = channels_, taps = taps_; // taps: a multiple of 16
    const bool wide = cpuHasAvx2();
    const auto filter = ch == 1 ? (wide ? monoAvx2 : monoSse) : (wide ? stereoAvx2 : stereoSse);
    for (int n = 0; n < avail; ++n) {
        const double phasePos = frac_ * phases_;
        int ip = static_cast<int>(phasePos);
        if (ip >= phases_) ip = phases_ - 1;
        Position p;
        p.between = static_cast<float>(phasePos - ip);
        p.a = &table_[static_cast<size_t>(ip) * taps];
        p.b = p.a + taps;
        p.src = buffer_.data() + static_cast<size_t>(readPos_ - taps / 2 + 1) * ch;
        if (ch <= 2) filter(p, taps, out + static_cast<size_t>(n) * ch);
        else surround(p, taps, ch, out + static_cast<size_t>(n) * ch);
        frac_ += ratio;
        const int adv = static_cast<int>(frac_);
        readPos_ += adv;
        frac_ -= adv;
    }
    return avail;
}

namespace {
constexpr int kOfflineChunk = 4096;
}

void OfflineResampler::prepare(int channels, double inRate, double outRate) {
    channels_ = std::max(1, channels);
    same_ = inRate <= 0.0 || outRate <= 0.0 || std::abs(inRate - outRate) < 1e-6;
    if (same_) return;
    ratio_ = inRate / outRate;
    rs_.prepare(channels_, ratio_, kOfflineChunk, ResamplerQuality::High);
    tmp_.resize(static_cast<size_t>(kOfflineChunk) * 4 * channels_);
}

std::vector<float> OfflineResampler::run(const float* in, size_t samples) {
    if (same_) return {in, in + samples};
    rs_.reset();
    const int inFrames = static_cast<int>(samples / static_cast<size_t>(channels_));
    const int outFrames = static_cast<int>(std::floor(inFrames / ratio_));
    std::vector<float> out;
    out.reserve(static_cast<size_t>(outFrames + 16) * channels_);
    auto drain = [&]() {
        for (;;) {
            const int n = rs_.pull(tmp_.data(), kOfflineChunk * 4, ratio_);
            if (n <= 0) break;
            out.insert(out.end(), tmp_.begin(), tmp_.begin() + static_cast<long>(n) * channels_);
        }
    };
    for (int pos = 0; pos < inFrames;) {
        pos += rs_.push(in + static_cast<size_t>(pos) * channels_, std::min(kOfflineChunk, inFrames - pos));
        drain();
    }
    // Flush the filter's tail.
    rs_.pushSilence(rs_.taps());
    drain();
    out.resize(static_cast<size_t>(outFrames) * channels_, 0.0f);
    return out;
}

std::vector<float> resampleOffline(const std::vector<float>& in, int channels, double inRate, double outRate) {
    OfflineResampler r;
    r.prepare(channels, inRate, outRate);
    return r.run(in.data(), in.size());
}

// --------------------------------------------------------------------------

void AdaptiveMargin::prepare(double reserveFrames, double maxFrames, double blockSeconds) {
    reserve_ = std::max(1.0, reserveFrames);
    max_ = maxFrames;
    dt_ = blockSeconds > 0 ? blockSeconds : 0.01;
    extra_ = event_ = calm_ = 0.0;
}

bool AdaptiveMargin::observe(double spare) {
    constexpr double kCalmSeconds = 600.0, kStepSeconds = 20.0;
    double want = 0.0;
    if (spare < 0.0) want = std::min(-spare, reserve_) + 0.25 * reserve_;
    else if (spare < 0.25 * reserve_) want = 0.5 * reserve_;
    if (want > 0.0) {
        calm_ = 0.0;
        // One hiccup can show up in several blocks: grow by its worst.
        if (want <= event_) return false;
        const double before = extra_;
        extra_ = std::min(max_, extra_ + want - event_);
        event_ = want;
        return extra_ != before;
    }
    calm_ += dt_;
    if (calm_ > 1.0) event_ = 0.0;
    if (extra_ <= 0.0 || calm_ < kCalmSeconds) return false;
    calm_ -= kStepSeconds;
    extra_ = std::max(0.0, extra_ - 0.1 * reserve_);
    return true;
}

void DriftController::prepare(double nominalRatio, double targetFillFrames, double deviceRate,
                              double blockSeconds) {
    nominalRatio_ = nominalRatio;
    target_ = targetFillFrames;
    deviceRate_ = deviceRate > 0 ? deviceRate : 48000.0;
    blockSeconds_ = blockSeconds > 0 ? blockSeconds : 0.01;
    reset();
}

void DriftController::reset() {
    ratio_ = nominalRatio_;
    integ_ = 0.0;
    fill_ = target_;
    primed_ = false;
}

double DriftController::update(double fillFrames) {
    if (!primed_) {
        fill_ = fillFrames;
        primed_ = true;
    }
    // ~0.5 s moving average hides device packetisation sawtooth.
    const double alpha = 1.0 - std::exp(-blockSeconds_ / 0.5);
    fill_ += alpha * (fillFrames - fill_);

    const double err = (fill_ - target_) / deviceRate_; // seconds
    // Critically damped PI for an integrating plant: Kp^2 = 4 Ki.
    constexpr double kp = 0.2, ki = 0.01;
    integ_ = std::clamp(integ_ + err * ki * blockSeconds_, -0.003, 0.003);
    const double corr = std::clamp(kp * err + integ_, -0.005, 0.005);
    ratio_ = nominalRatio_ * (1.0 + corr);
    return ratio_;
}

} // namespace echo
