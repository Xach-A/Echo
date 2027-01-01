// The hand-written loops: each must give what the plain calculation gives.
#include "doctest/doctest.h"

#include <cmath>
#include <complex>
#include <limits>
#include <random>
#include <vector>

#include "TestUtil.h"
#include "core/Resampler.h"
#include "core/Simd.h"
#include "dsp/Fft.h"
#include "dsp/Limiter.h"
#include "dsp/VecMath.h"
#include "dsp/effects/EffectUtil.h"
#include "rnnoise.h"

using namespace echo;
using namespace echo::test;

namespace {

std::vector<float> noise(size_t n, float amp = 0.5f, unsigned seed = 1) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> u(-amp, amp);
    std::vector<float> x(n);
    for (float& v : x) v = u(rng);
    return x;
}

// Error against a reference, relative to the reference's level.
double errorDb(const std::vector<float>& x, const std::vector<double>& ref) {
    double e = 0.0, s = 1e-30;
    for (size_t i = 0; i < ref.size(); ++i) {
        e += (x[i] - ref[i]) * (x[i] - ref[i]);
        s += ref[i] * ref[i];
    }
    return 10.0 * std::log10(e / s + 1e-30);
}

struct BasicCpu { // everything inside runs as on a processor without AVX2
    BasicCpu() { pretendBasicCpu(true); }
    ~BasicCpu() { pretendBasicCpu(false); }
};

} // namespace

TEST_CASE("kernels: levels, limits, interleaving and delay lines at every length and alignment") {
    const std::vector<float> src = noise(80);
    for (int from = 0; from < 4; ++from)
        for (int n = 0; n <= 37; ++n) {
            const float* x = src.data() + from;
            float peak = 0.0f, sum = 0.0f;
            uint32_t over = 0;
            for (int i = 0; i < n; ++i) {
                peak = std::max(peak, std::fabs(x[i]));
                sum += x[i] * x[i];
                over += std::fabs(x[i]) >= 0.4f;
            }
            const simd::Levels l = simd::levels(x, n, 0.4f);
            REQUIRE(l.peak == peak);
            REQUIRE(l.sumOfSquares == doctest::Approx(sum).epsilon(1e-5));
            REQUIRE(l.over == over);
            REQUIRE(simd::peak(x, n) == peak);
            REQUIRE(simd::within(x, n, 0.51f));
            REQUIRE(simd::within(x, n, 0.4f) == (over == 0));

            std::vector<float> both(static_cast<size_t>(2 * n) + 1, 9.0f), a(static_cast<size_t>(n) + 1, 9.0f), b = a;
            simd::interleave2(x, src.data() + 40, both.data(), n);
            for (int i = 0; i < n; ++i) REQUIRE((both[2 * static_cast<size_t>(i)] == x[i] && both[2 * static_cast<size_t>(i) + 1] == src[40 + static_cast<size_t>(i)]));
            simd::deinterleave2(both.data(), a.data(), b.data(), n);
            for (int i = 0; i < n; ++i) REQUIRE((a[static_cast<size_t>(i)] == x[i] && b[static_cast<size_t>(i)] == src[40 + static_cast<size_t>(i)]));
            REQUIRE((both.back() == 9.0f && a.back() == 9.0f && b.back() == 9.0f)); // nothing past the end
        }
    // A bad sample anywhere is noticed.
    for (int at = 0; at < 11; ++at)
        for (float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -8.0f}) {
            std::vector<float> x = noise(11);
            x[static_cast<size_t>(at)] = bad;
            REQUIRE_FALSE(simd::within(x.data(), 11, 4.0f));
        }
    // Fixed delays, in blocks of any size.
    for (int size : {1, 3, 7, 48, 100}) {
        const std::vector<float> in = noise(500, 0.5f, 5);
        std::vector<float> ring(static_cast<size_t>(size), 0.0f), x = in;
        int pos = 0;
        for (size_t at = 0, n = 1; at < x.size(); at += n, n = n % 61 + 7)
            simd::delay(ring.data(), size, pos, x.data() + at, static_cast<int>(std::min(n, x.size() - at)));
        for (size_t i = 0; i < x.size(); ++i) REQUIRE(x[i] == (i < static_cast<size_t>(size) ? 0.0f : in[i - static_cast<size_t>(size)]));
        AlignDelay d;
        d.prepare(size, 64);
        std::vector<float> y(in.size());
        for (size_t at = 0, n = 1; at < y.size(); at += n, n = n % 61 + 3)
            d.process(in.data() + at, y.data() + at, static_cast<int>(std::min(n, y.size() - at)));
        REQUIRE(y == x);
    }
}

TEST_CASE("kernels: logarithm, exponential, sine and angle are right to the last bits of a float") {
    auto four = [](auto f, float a, float b = 0.0f) {
        float r[4];
        _mm_storeu_ps(r, f(_mm_set1_ps(a), _mm_set1_ps(b)));
        return static_cast<double>(r[2]);
    };
    double eLog = 0.0, eExp = 0.0, eSin = 0.0, eAtan = 0.0;
    std::mt19937 rng(2);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (int i = 0; i < 40000; ++i) {
        const float x = std::ldexp(1.0f + std::fabs(u(rng)), static_cast<int>(rng() % 200) - 100), l = std::log(x);
        eLog = std::max(eLog, std::fabs(four([](__m128 v, __m128) { return vec::log(v); }, x) - std::log(static_cast<double>(x))) / std::max(1.0, std::fabs(static_cast<double>(l))));
        const float e = 80.0f * u(rng);
        eExp = std::max(eExp, std::fabs(four([](__m128 v, __m128) { return vec::exp(v); }, e) / std::exp(static_cast<double>(e)) - 1.0));
        const float a = 3000.0f * u(rng);
        const double s = four([](__m128 v, __m128) { __m128 q, c; vec::sincos(v, q, c); return q; }, a);
        const double c = four([](__m128 v, __m128) { __m128 q, k; vec::sincos(v, q, k); return k; }, a);
        eSin = std::max({eSin, std::fabs(s - std::sin(static_cast<double>(a))), std::fabs(c - std::cos(static_cast<double>(a)))});
        const float y = u(rng), z = u(rng);
        eAtan = std::max(eAtan, std::fabs(four([](__m128 p, __m128 q) { return vec::atan2(p, q); }, y, z) - std::atan2(static_cast<double>(y), static_cast<double>(z))));
    }
    MESSAGE("largest errors: log " << eLog << ", exp " << eExp << ", sin/cos " << eSin << ", atan2 " << eAtan);
    CHECK(eLog < 3e-7);
    CHECK(eExp < 3e-7);
    CHECK(eSin < 3e-7);
    CHECK(eAtan < 5e-7);
    auto angle = [&](float y, float x) { return four([](__m128 p, __m128 q) { return vec::atan2(p, q); }, y, x); };
    CHECK(angle(0.0f, 0.0f) == 0.0);
    CHECK(angle(0.0f, -1.0f) == doctest::Approx(kPiD));
    CHECK(angle(-1.0f, 0.0f) == doctest::Approx(-kPiD / 2));
}

TEST_CASE("kernels: the FFT equals the plain Fourier sum at every size it is used with") {
    for (int n : {4, 6, 8, 10, 16, 30, 32, 60, 64, 90, 128, 256, 480, 512, 960, 1024, 2048, 4096}) {
        CAPTURE(n);
        RealFft fft;
        fft.prepare(n);
        const std::vector<float> x = noise(static_cast<size_t>(n), 0.5f, static_cast<unsigned>(n));
        std::vector<float> bins(static_cast<size_t>(n) + 2), back(static_cast<size_t>(n)), work(2 * static_cast<size_t>(n)), bins2 = bins;
        fft.forward(x.data(), bins.data());
        // The sum itself, for up to 65 of the bins (all of them take minutes).
        std::vector<double> ref;
        std::vector<float> got;
        for (int k = 0; k <= n / 2; k += std::max(1, n / 128)) {
            std::complex<double> s = 0.0;
            for (int t = 0; t < n; ++t) {
                const double a = -2.0 * kPiD * static_cast<double>((static_cast<int64_t>(k) * t) % n) / n;
                s += static_cast<double>(x[static_cast<size_t>(t)]) * std::complex<double>(std::cos(a), std::sin(a));
            }
            ref.insert(ref.end(), {s.real(), s.imag()});
            got.insert(got.end(), {bins[2 * static_cast<size_t>(k)], bins[2 * static_cast<size_t>(k) + 1]});
        }
        CHECK(errorDb(got, ref) < -125.0);
        fft.inverse(bins.data(), back.data());
        CHECK(errorDb(back, std::vector<double>(x.begin(), x.end())) < -125.0);
        // With the caller's memory: the same to the bit.
        const RealFft& shared = fft;
        shared.forward(x.data(), bins2.data(), work.data());
        CHECK(bins2 == bins);
    }
}

TEST_CASE("kernels: every channel count and processor resamples the same") {
    for (const ResamplerQuality q : {ResamplerQuality::Low, ResamplerQuality::Normal, ResamplerQuality::High})
        for (const double ratio : {44100.0 / 48000.0, 1.0, 1.0003, 2.5}) {
            CAPTURE(ratio);
            constexpr int kIn = 2400, kMaxCh = 8;
            std::vector<std::vector<float>> in, mono;
            auto convert = [&](const std::vector<float>& interleaved, int ch) {
                Resampler rs;
                rs.prepare(ch, ratio, kIn, q);
                rs.push(interleaved.data(), kIn);
                std::vector<float> out(static_cast<size_t>(kIn) * 2 * ch);
                out.resize(static_cast<size_t>(rs.pull(out.data(), kIn * 2, ratio)) * ch);
                return out;
            };
            for (int c = 0; c < kMaxCh; ++c) in.push_back(noise(kIn, 0.5f, static_cast<unsigned>(c + 1)));
            {
                const BasicCpu basic;
                for (const auto& x : in) mono.push_back(convert(x, 1));
            }
            for (int ch : {1, 2, 3, 6, 8})
                for (int older = 0; older < 2; ++older) {
                    pretendBasicCpu(older != 0);
                    std::vector<float> all(static_cast<size_t>(kIn) * ch);
                    for (int i = 0; i < kIn; ++i)
                        for (int c = 0; c < ch; ++c) all[static_cast<size_t>(i * ch + c)] = in[static_cast<size_t>(c)][static_cast<size_t>(i)];
                    const std::vector<float> out = convert(all, ch);
                    pretendBasicCpu(false);
                    REQUIRE(out.size() == mono[0].size() * static_cast<size_t>(ch));
                    double worst = 0.0;
                    for (size_t i = 0; i < mono[0].size(); ++i)
                        for (int c = 0; c < ch; ++c)
                            worst = std::max(worst, static_cast<double>(std::fabs(out[i * static_cast<size_t>(ch) + static_cast<size_t>(c)] - mono[static_cast<size_t>(c)][i])));
                    CHECK(worst < 2e-6);
                }
        }
}

TEST_CASE("kernels: the limiter only delays what is under its ceiling, and catches the first loud sample") {
    LookaheadLimiter lim;
    lim.prepare(48000.0, 0.001, 2);
    lim.setCeilingDb(-1.0f);
    lim.setReleaseSeconds(0.02f);
    const size_t look = static_cast<size_t>(lim.latencySamples());
    const float ceiling = dbToGain(-1.0f);
    std::vector<float> l = noise(48000, 0.8f, 3), r = noise(48000, 0.8f, 4);
    l[20000] = 3.0f; // one loud sample in quiet sound
    const std::vector<float> inL = l, inR = r;
    for (size_t at = 0, n = 5; at < l.size(); at += n, n = n % 700 + 11) {
        float* ch[2] = {l.data() + at, r.data() + at};
        lim.process(ch, 2, static_cast<int>(std::min(n, l.size() - at)));
    }
    CHECK(peak(l) <= ceiling * 1.00001f);
    CHECK(l[20000 + look] == doctest::Approx(ceiling).epsilon(0.001));
    // Untouched before the peak comes near, and again once the gain is back.
    for (size_t i = look; i < 20000; ++i) REQUIRE((l[i] == inL[i - look] && r[i] == inR[i - look]));
    for (size_t i = 44000; i < l.size(); ++i) REQUIRE((l[i] == inL[i - look] && r[i] == inR[i - look]));
}

TEST_CASE("kernels: noise suppression sounds the same with Echo's FFT as with its own") {
    // A voice-like buzz with pauses, in noise.
    std::vector<float> x = noise(48000 * 2, 0.02f, 9);
    double ph = 0.0;
    for (size_t i = 0; i < x.size(); ++i) {
        ph += 2.0 * kPiD * (150.0 + 30.0 * std::sin(static_cast<double>(i) / 9000.0)) / 48000.0;
        if ((i / 24000) % 2 == 0)
            for (int h = 1; h <= 12; ++h) x[i] += 0.1f / static_cast<float>(h) * static_cast<float>(std::sin(h * ph));
    }
    auto run = [&] {
        DenoiseState* st = rnnoise_create(nullptr);
        std::vector<float> y(x.size() / 480 * 480), in(480);
        for (size_t f = 0; f + 480 <= x.size(); f += 480) {
            for (size_t i = 0; i < 480; ++i) in[i] = x[f + i] * 32768.0f;
            rnnoise_process_frame(st, y.data() + f, in.data());
        }
        rnnoise_destroy(st);
        return y;
    };
    static RealFft fft;
    fft.prepare(960);
    rnnoise_set_transform(nullptr, nullptr);
    const std::vector<float> own = run();
    rnnoise_set_transform(
        [](float* out, const float* in) {
            float work[1920];
            fft.forward(in, out, work);
            for (int i = 0; i < 962; ++i) out[i] *= 1.0f / 960.0f;
        },
        [](float* out, const float* in) {
            float work[1920];
            fft.inverse(in, out, work);
            for (int i = 0; i < 960; ++i) out[i] *= 960.0f;
        });
    const std::vector<float> ours = run();
    const double e = errorDb(ours, std::vector<double>(own.begin(), own.end()));
    MESSAGE("difference " << e << " dB");
    CHECK(rms(own) > 100.0f);
    CHECK(e < -60.0);
}
