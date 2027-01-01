// Made-up voices whose pitch, formants and breath are known exactly, for tests.
#pragma once

#include <cmath>
#include <functional>
#include <random>
#include <vector>

#include "TestUtil.h"
#include "dsp/Biquad.h"

namespace echo::test {

constexpr double kSr = 48000.0;

struct Formant {
    double hz, wide;
};
// Those of someone with a vocal tract `cm` long who says "uh": an even tube,
// closed at one end.
inline std::vector<Formant> tube(double cm, double sr = kSr) {
    std::vector<Formant> f;
    for (int i = 0; i < 12; ++i) {
        const double hz = (2 * i + 1) * 35300.0 / (4.0 * cm);
        if (hz < std::min(0.45 * sr, 12000.0)) f.push_back({hz, 60.0 + 0.045 * hz});
    }
    return f;
}

// A vowel: pulses through formants (times `size`), as a voice makes it.
// `hz` is the pitch at a time; breath is noise as loud as breathDb says
// against the voice, stronger just after each pulse.
inline std::vector<float> vowel(double seconds, const std::function<double(double)>& hz, double breathDb = -200.0, double size = 1.0,
                                double sr = kSr, unsigned seed = 1,
                                const std::vector<Formant>& formants = {{560, 70}, {1480, 90}, {2520, 130}, {3500, 180}}) {
    const size_t n = static_cast<size_t>(seconds * sr);
    std::vector<double> x(n), y(n);
    std::mt19937 rng(seed);
    std::normal_distribution<double> nd;
    double ph = 0.3;
    for (size_t i = 0; i < n; ++i) {
        const double step = hz(static_cast<double>(i) / sr) / sr;
        ph += step;
        if (ph >= 1.0) ph -= 1.0;
        // A pulse spread over the two samples around it, so a pitch between
        // whole samples stays a clean pitch.
        x[i] = ph < step ? 1.0 - ph / step : ph > 1.0 - step ? 1.0 - (1.0 - ph) / step : 0.0;
        y[i] = nd(rng) * (0.3 + 0.7 * std::exp(-3.0 * ph));
    }
    auto throat = [&](std::vector<double>& v) {
        for (const auto& f : formants) {
            const double r = std::exp(-kPiD * f.wide / sr), c = 2.0 * r * std::cos(2.0 * kPiD * f.hz * size / sr);
            double a = 0.0, b = 0.0;
            for (double& s : v) {
                const double o = s * (1.0 - c + r * r) + c * a - r * r * b;
                b = a;
                a = o;
                s = o;
            }
        }
    };
    throat(x);
    throat(y);
    double ex = 1e-30, ey = 1e-30;
    for (size_t i = 0; i < n; ++i) {
        ex += x[i] * x[i];
        ey += y[i] * y[i];
    }
    const double gx = 0.1 / std::sqrt(ex / static_cast<double>(n)), gy = 0.1 / std::sqrt(ey / static_cast<double>(n)) * std::pow(10.0, breathDb / 20.0);
    std::vector<float> out(n);
    for (size_t i = 0; i < n; ++i) out[i] = static_cast<float>(gx * x[i] + gy * y[i]);
    return out;
}
inline std::vector<float> steadyVowel(double seconds, double hz, double breathDb = -200.0, double size = 1.0) {
    return vowel(seconds, [hz](double) { return hz; }, breathDb, size);
}

// Power at the harmonics of `hz` against everything between them (300-5000 Hz).
inline double harmonicsToNoiseDb(const std::vector<float>& x, double hz, size_t from, size_t len, double above = 300.0, double below = 5000.0) {
    double tones = 0.0, total = 0.0;
    for (int h = static_cast<int>(above / hz) + 1; h * hz < below; ++h) {
        const double a = toneAmplitude(x, from, len, h * hz, kSr);
        tones += 0.5 * a * a;
    }
    // The band's whole power, from half-way between harmonics to half-way.
    const double lo = (static_cast<int>(above / hz) + 0.5) * hz, hi = (std::ceil(below / hz) - 0.5) * hz;
    const double bin = kSr / static_cast<double>(len);
    for (double f = lo; f < hi; f += bin) {
        const double a = toneAmplitude(x, from, len, f, kSr);
        total += 0.5 * a * a / 1.5; // Hann: 1.5 bins wide
    }
    return 10.0 * std::log10(tones / std::max(total - tones, 1e-12));
}

// How much each period of a voice around `hz` is like the next, above a
// frequency, as harmonics-to-noise in dB. (Periods needn't be equally long: a
// measure by harmonics would take that for noise.)
inline double periodsAlikeDb(std::vector<float> x, double hz, double above, size_t from, size_t to) {
    for (int stage = 0; stage < 2; ++stage) {
        Biquad f;
        f.set(designBiquad(FilterType::HighPass, kSr, above, butterworthQ(4, stage)));
        for (float& v : x) v = f.process(v);
    }
    const int period = static_cast<int>(kSr / hz), reach = period / 12;
    double sum = 0.0;
    int n = 0;
    for (size_t at = from; at + static_cast<size_t>(2 * period + reach) < to; at += static_cast<size_t>(period), ++n) {
        double best = 0.0;
        for (int lag = period - reach; lag <= period + reach; ++lag) {
            double ab = 0.0, aa = 1e-30, bb = 1e-30;
            for (int k = 0; k < period; ++k) {
                const double a = x[at + static_cast<size_t>(k)], b = x[at + static_cast<size_t>(k + lag)];
                ab += a * b;
                aa += a * a;
                bb += b * b;
            }
            best = std::max(best, ab / std::sqrt(aa * bb));
        }
        sum += best;
    }
    const double alike = sum / std::max(n, 1);
    return 10.0 * std::log10(alike / std::max(1.0 - alike, 1e-9));
}

} // namespace echo::test
