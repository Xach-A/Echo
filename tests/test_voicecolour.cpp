// Evening out what a microphone does to a voice (dsp/VoiceColour.h), on a
// made-up voice that has exactly what voices have on average in every band.
#include "doctest/doctest.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include "MadeUpVoice.h"
#include "TestUtil.h"
#include "dsp/Biquad.h"
#include "dsp/Fft.h"
#include "dsp/VoiceColour.h"

using namespace echo;
using namespace echo::test;

namespace {

constexpr int kBands = VoiceColour::kBands;
constexpr double kEdge[kBands + 1] = {150.0, 300.0, 529.0, 917.0, 1549.0, 2530.0, 3919.0, 5797.0, 8000.0};
constexpr double kTypical[kBands] = {12.0, 9.4, -0.3, -9.1, -12.6, -18.9, -26.3, -36.6}; // dB per Hz

// Harmonics around 120 Hz, going up and down a little so that they cover
// everything in between; `more` dB more than usual in each band.
std::vector<float> voice(double seconds, double sr, const std::array<double, kBands>& more = {}) {
    std::vector<float> x(static_cast<size_t>(seconds * sr));
    double turn = 0.0, size[kBands], begins[2][96];
    for (int b = 0; b < kBands; ++b) size[b] = 0.008 * std::pow(10.0, (kTypical[b] + more[static_cast<size_t>(b)]) / 20.0);
    for (int h = 0; h < 96; ++h) {
        begins[0][h] = std::cos(2.0 * kPiD * 0.31 * h * h);
        begins[1][h] = std::sin(2.0 * kPiD * 0.31 * h * h);
    }
    for (size_t i = 0; i < x.size(); ++i) {
        const double hz = 120.0 * std::exp2(0.2 * std::sin(2.0 * kPiD * 1.3 * static_cast<double>(i) / sr)), below = std::min(8000.0, 0.48 * sr);
        turn += hz / sr;
        const double c = std::cos(2.0 * kPiD * turn), s = std::sin(2.0 * kPiD * turn);
        double y = 0.0, re = c, im = s;
        for (int h = 1, b = 0; h * hz < below; ++h) {
            while (h * hz >= kEdge[b + 1]) ++b;
            y += size[b] * (re * begins[0][h] - im * begins[1][h]);
            const double next = re * c - im * s;
            im = re * s + im * c;
            re = next;
        }
        x[i] = static_cast<float>(y);
    }
    return x;
}

// Power in each band, dB, between two moments (seconds).
std::array<double, kBands> bands(const std::vector<float>& x, double sr, double from, double to) {
    int size = 256;
    while (size < 0.0205 * sr) size *= 2;
    RealFft fft;
    fft.prepare(size);
    std::vector<float> w(static_cast<size_t>(size)), f(static_cast<size_t>(size)), s(static_cast<size_t>(size) + 2);
    makeHann(w.data(), size);
    std::array<double, kBands> p{};
    for (size_t at = static_cast<size_t>(from * sr); at + static_cast<size_t>(size) <= static_cast<size_t>(to * sr); at += static_cast<size_t>(size / 2)) {
        for (size_t i = 0; i < f.size(); ++i) f[i] = x[at + i] * w[i];
        fft.forward(f.data(), s.data());
        for (int b = 0; b < kBands; ++b)
            for (int i = static_cast<int>(std::ceil(kEdge[b] * size / sr)); i < std::min(size / 2, static_cast<int>(std::ceil(kEdge[b + 1] * size / sr))); ++i)
                p[static_cast<size_t>(b)] += static_cast<double>(s[2 * static_cast<size_t>(i)]) * s[2 * static_cast<size_t>(i)] +
                                             static_cast<double>(s[2 * static_cast<size_t>(i) + 1]) * s[2 * static_cast<size_t>(i) + 1];
    }
    for (double& v : p) v = 10.0 * std::log10(v + 1e-30);
    return p;
}

// How far each band is from where it was in the voice itself, leaving out how
// loud it is altogether.
std::array<double, kBands> off(const std::vector<float>& x, const std::vector<float>& itself, double sr, double from, double to) {
    std::array<double, kBands> a = bands(x, sr, from, to);
    const std::array<double, kBands> b = bands(itself, sr, from, to);
    double middle = 0.0;
    for (int i = 1; i < 4; ++i) middle += (a[static_cast<size_t>(i)] - b[static_cast<size_t>(i)]) / 3.0;
    for (size_t i = 0; i < a.size(); ++i) a[i] -= b[i] + middle;
    return a;
}

// As the girl voice uses it: listens all the time, learns every 5 ms.
std::vector<float> evenedOut(VoiceColour& c, std::vector<float> x, double sr, bool learns = true) {
    const int step = static_cast<int>(sr / 200.0);
    for (size_t i = 0; i + static_cast<size_t>(step) <= x.size(); i += static_cast<size_t>(step)) {
        float* ch[1] = {x.data() + i};
        c.push(ch[0], step);
        c.process(ch, 1, step);
        if (learns && static_cast<double>(i) > 0.03 * sr) c.learn(0.005f);
        c.glide(0.02f);
    }
    return x;
}

struct Microphone {
    std::string what;
    FilterType type;
    double hz, q, dB;
};
const Microphone kRinging = {"a headset that rings", FilterType::Peak, 3300.0, 1.0, 15.0}, kDull = {"a dull one", FilterType::HighShelf, 2800.0, 0.7, -11.0},
                 kThin = {"a thin one", FilterType::LowShelf, 420.0, 0.7, -13.0}, kBoomy = {"a boomy one", FilterType::LowShelf, 260.0, 0.7, 12.0};
std::vector<float> through(const Microphone& m, std::vector<float> x, double sr) {
    Biquad f;
    f.set(designBiquad(m.type, sr, m.hz, m.q, m.dB));
    for (float& v : x) v = f.process(v);
    return x;
}

} // namespace

TEST_CASE("voice colour: what a microphone adds or lacks is evened out, at any sample rate") {
    for (const double sr : {48000.0, 44100.0, 96000.0}) {
        const std::vector<float> itself = voice(20.0, sr);
        for (const Microphone& m : {kRinging, kDull, kThin, kBoomy}) {
            CAPTURE(m.what);
            CAPTURE(sr);
            const std::vector<float> x = through(m, itself, sr);
            VoiceColour c;
            c.prepare(sr);
            c.forget();
            const std::vector<float> y = evenedOut(c, x, sr);
            REQUIRE(allFinite(y));
            const auto was = off(x, itself, sr, 17.0, 20.0), is = off(y, itself, sr, 17.0, 20.0);
            double before = 0.0, after = 0.0;
            for (size_t b = 0; b < was.size(); ++b) {
                CAPTURE(b);
                before = std::max(before, std::fabs(was[b]));
                after = std::max(after, std::fabs(is[b]));
                // Up to 3 dB may be the person's own; and it raises a band by
                // no more than 6 dB, the lowest by 10.
                CHECK(std::fabs(is[b]) < std::max(5.3, -was[b] - (b == 0 ? 10.0 : 6.0) + 1.5));
            }
            if (sr == 48000.0) MESSAGE(m.what, ": furthest off ", before, " dB, evened out ", after, " dB");
            CHECK(before > 6.0);
            CHECK(after < before - (before > 9.0 ? 4.0 : 1.5));
        }
    }
}

TEST_CASE("voice colour: what is only a person's own is left alone") {
    const std::vector<float> usual = voice(6.0, kSr), own = voice(6.0, kSr, {2.0, -1.0, 1.5, 0.0, -2.0, 2.0, 1.0, -2.0});
    for (const auto& x : {usual, own}) {
        VoiceColour c;
        c.prepare(kSr);
        c.forget();
        const std::vector<float> y = evenedOut(c, x, kSr);
        float most = 0.0f;
        for (size_t i = 0; i < x.size(); ++i) most = std::max(most, std::fabs(y[i] - x[i]));
        CHECK(gainToDb(most / peak(x)) < -30.0f);
    }
}

TEST_CASE("voice colour: where a microphone hears nothing at all, noise is not raised") {
    // A phone: nothing above 3.6 kHz but noise at -95 dBFS.
    std::vector<float> x = voice(8.0, kSr);
    Biquad cut[4];
    for (int s = 0; s < 4; ++s) cut[s].set(designBiquad(FilterType::LowPass, kSr, 3600.0, butterworthQ(8, s)));
    unsigned r = 1;
    for (float& v : x) {
        for (Biquad& f : cut) v = f.process(v);
        r = r * 1664525u + 1013904223u;
        v += 1.8e-5f * (static_cast<float>(r >> 8) / 8388608.0f - 1.0f) * 1.732f;
    }
    VoiceColour c;
    c.prepare(kSr);
    c.forget();
    const std::vector<float> y = evenedOut(c, x, kSr);
    const auto was = bands(x, kSr, 5.0, 8.0), is = bands(y, kSr, 5.0, 8.0);
    CHECK(is[7] - was[7] < 3.0); // (a dull microphone with something there would get 6 dB)
    CHECK(is[2] - was[2] < 1.5);
}

TEST_CASE("voice colour: what was learned is there from the first word on") {
    const std::vector<float> itself = voice(20.0, kSr), x = through(kRinging, itself, kSr);
    VoiceColour first;
    first.prepare(kSr);
    first.forget();
    evenedOut(first, x, kSr);
    CHECK(first.known()[5] > 9.0f);
    const auto learned = first.known();
    first.reset(); // the sound goes, what is known stays
    CHECK(first.known() == learned);
    VoiceColour again;
    again.prepare(kSr);
    again.know(learned, 20.0f);
    CHECK(again.known() == learned);
    const auto was = off(x, itself, kSr, 0.05, 0.6), is = off(evenedOut(again, x, kSr), itself, kSr, 0.05, 0.6);
    CHECK(was[5] > 9.0);
    CHECK(is[5] < 5.3);
    // Another microphone: soon learned again.
    again.know(learned, 20.0f);
    evenedOut(again, voice(40.0, kSr), kSr);
    CHECK(std::fabs(again.known()[5]) < 4.5f);
}

TEST_CASE("voice colour: nonsense teaches nothing, and both ears get the same") {
    VoiceColour c;
    c.prepare(kSr);
    c.know({0.0f, 1.0f, -1.0f, 0.0f, 3.0f, 12.0f, 2.0f, 0.0f}, 10.0f);
    const auto known = c.known();
    for (const float v : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        const std::vector<float> bad(4800, v);
        c.push(bad.data(), 4800);
        c.learn(0.005f);
        CHECK(c.known() == known);
    }
    c.reset();
    std::vector<float> left = voice(1.0, kSr), right = left, one = left;
    for (size_t i = 0; i < left.size(); i += 480) {
        float* ch[2] = {left.data() + i, right.data() + i};
        c.push(ch[0], 480);
        c.process(ch, 2, 480);
        c.learn(0.01f);
        c.glide(0.02f);
    }
    CHECK(allFinite(left));
    CHECK(left == right);
    CHECK_FALSE(left == one);
    // A voice through a telephone line, 16 kHz: the bands there are.
    VoiceColour narrow;
    narrow.prepare(16000.0);
    narrow.forget();
    CHECK(allFinite(evenedOut(narrow, voice(2.0, 16000.0), 16000.0)));
}
