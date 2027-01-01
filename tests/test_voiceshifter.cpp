// The voice shifter (dsp/VoiceShifter.h): what it does to made-up voices whose
// pitch, formants and breath are known exactly, and the pitch effect's Voice
// setting built on it.
#include "doctest/doctest.h"

#include <cmath>
#include <functional>
#include <memory>
#include <random>
#include <vector>

#include "MadeUpVoice.h"
#include "TestUtil.h"
#include "dsp/EffectRegistry.h"
#include "dsp/PitchShifter.h"
#include "dsp/VoiceShifter.h"

using namespace echo;
using namespace echo::test;

namespace {

double ratio(double semitones) { return std::pow(2.0, semitones / 12.0); }

// Through the shifter, lined up with the input again.
std::vector<float> shift(std::vector<float> x, double pitch, double formant, int block = 256, double sr = kSr) {
    VoiceShifter v;
    v.prepare(sr);
    // (Worked out as the pitch effect does it. Not every Windows rounds pow()
    // of a float and of a double to the same last digit, and with another last
    // digit the pieces lie elsewhere by up to 0.005 samples after a second.)
    v.setPitchRatio(std::pow(2.0f, static_cast<float>(pitch) / 12.0f));
    v.setFormantRatio(std::pow(2.0f, static_cast<float>(formant) / 12.0f));
    const size_t n = x.size();
    x.resize(n + static_cast<size_t>(v.latency()));
    for (size_t i = 0; i < x.size(); i += static_cast<size_t>(block)) {
        float* p = x.data() + i;
        v.process(&p, 1, static_cast<int>(std::min<size_t>(static_cast<size_t>(block), x.size() - i)));
    }
    x.erase(x.begin(), x.begin() + v.latency());
    return x;
}

double errorDb(const std::vector<float>& y, const std::vector<float>& x, size_t from, size_t to) {
    double e = 1e-30, s = 1e-30;
    for (size_t i = from; i < to; ++i) {
        e += (static_cast<double>(y[i]) - x[i]) * (static_cast<double>(y[i]) - x[i]);
        s += static_cast<double>(x[i]) * x[i];
    }
    return 10.0 * std::log10(e / s);
}

} // namespace

TEST_CASE("voice shifter: a voice nobody shifts comes out as it went in, 21 ms later") {
    for (const double hz : {66.0, 90.0, 140.0, 215.0, 400.0}) {
        CAPTURE(hz);
        const auto x = steadyVowel(1.0, hz, -20.0);
        CHECK(errorDb(shift(x, 0.0, 0.0), x, 9600, 43200) < -100.0);
    }
    // Speech-like: the pitch glides and shakes, with pauses and noise between.
    auto x = vowel(3.0, [](double t) { return 130.0 * std::pow(2.0, 0.4 * std::sin(2.0 * kPiD * 0.8 * t) + 0.03 * std::sin(2.0 * kPiD * 5.5 * t)); }, -18.0);
    std::mt19937 rng(3);
    std::normal_distribution<float> nd(0.0f, 0.03f);
    for (size_t i = 0; i < x.size(); ++i) {
        const double part = std::fmod(static_cast<double>(i) / kSr, 0.5);
        const float g = static_cast<float>(std::clamp(std::min(part, 0.35 - part) / 0.02, 0.0, 1.0));
        x[i] = g * x[i] + (part > 0.38 && part < 0.45 ? nd(rng) : 0.0f);
    }
    const double left = errorDb(shift(x, 0.0, 0.0), x, 9600, x.size() - 4800);
    MESSAGE("speech-like: what is left after taking the input away " << left << " dB");
    CHECK(left < -30.0);
    VoiceShifter v;
    v.prepare(kSr);
    CHECK(v.latency() == 1008);
}

TEST_CASE("voice shifter: the new pitch is right to a few cents, for deep and high voices") {
    double worst = 0.0;
    for (const double hz : {75.0, 110.0, 165.0, 230.0, 330.0})
        for (const double st : {-7.0, -4.0, 3.0, 5.5, 12.0}) {
            CAPTURE(hz);
            CAPTURE(st);
            const auto y = shift(steadyVowel(1.0, hz, -25.0), st, 0.0);
            const double want = hz * ratio(st);
            const double off = cents(dominantFrequency(y.data() + 19200, 24000, kSr, want * 0.9, want * 1.1), want);
            CHECK(std::fabs(off) < 5.0);
            worst = std::max(worst, std::fabs(off));
            CHECK(allFinite(y));
        }
    MESSAGE("largest error " << worst << " cents");
}

TEST_CASE("voice shifter: formants move as asked, whatever the pitch does") {
    // The second formant (1480 Hz) stands clear of the others: where the
    // harmonics around it are strongest, weighted.
    auto peakNear = [](const std::vector<float>& y, double hz, double around) {
        double sum = 0.0, at = 0.0;
        for (int h = 1; h * hz < 6000.0; ++h) {
            const double f = h * hz;
            if (std::fabs(f / around - 1.0) > 0.2) continue;
            const double a = std::pow(toneAmplitude(y, 19200, 24000, f, kSr), 2.0);
            sum += a;
            at += a * f;
        }
        return at / sum;
    };
    for (const double st : {-5.0, 0.0, 4.0, 9.0})
        for (const double formant : {-4.0, 0.0, 3.0, 6.0}) {
            CAPTURE(st);
            CAPTURE(formant);
            const double hz = 90.0 * ratio(st), want = 1480.0 * ratio(formant);
            const auto y = shift(steadyVowel(1.0, 90.0), st, formant);
            // The same vowel spoken at that pitch by a throat of that size.
            const auto real = steadyVowel(1.0, hz, -200.0, ratio(formant));
            const double got = peakNear(y, hz, want), ideal = peakNear(real, hz, want);
            CHECK(std::fabs(12.0 * std::log2(got / ideal)) < 0.8); // semitones
        }
}

TEST_CASE("voice shifter: a shifted voice stays as clear as it was, clearer than the phase vocoder leaves it") {
    for (const double hz : {95.0, 180.0}) {
        CAPTURE(hz);
        const auto x = vowel(1.5, [hz](double t) { return hz * std::pow(2.0, 0.02 * std::sin(2.0 * kPiD * 1.0 * t)); }, -14.0);
        // The pitch wavers, so it is measured in short parts at its own place.
        const auto clear = [&](const std::vector<float>& y, double st) {
            double sum = 0.0;
            int parts = 0;
            for (size_t at = 14400; at + 4800 < y.size() - 4800; at += 4800, ++parts) {
                const double t = static_cast<double>(at + 2400) / kSr, f = hz * ratio(st) * std::pow(2.0, 0.02 * std::sin(2.0 * kPiD * t));
                const double own = dominantFrequency(y.data() + at, 4800, kSr, f * 0.96, f * 1.04);
                sum += harmonicsToNoiseDb(y, own, at, 4800);
            }
            return sum / parts;
        };
        PvPitchShifter pv;
        pv.prepare(2048, kSr);
        pv.setPitchRatio(static_cast<float>(ratio(4.0)));
        pv.setFormantRatio(static_cast<float>(ratio(2.5)));
        pv.setEnvelopeProcessing(true);
        auto old = x;
        for (size_t i = 0; i + 256 <= old.size(); i += 256) pv.process(old.data() + i, 256);
        old.erase(old.begin(), old.begin() + pv.latency());
        const double before = clear(x, 0.0), after = clear(shift(x, 4.0, 2.5), 4.0), vocoder = clear(old, 4.0);
        MESSAGE(hz << " Hz, harmonics to noise: as spoken " << before << " dB, shifted " << after << " dB, phase vocoder " << vocoder << " dB");
        CHECK(after > before - 2.0);
        CHECK(after > vocoder + 1.0);
    }
}

TEST_CASE("voice shifter: breath stays breath when the pitch goes up") {
    // Repeating each period's breath would give the breath the voice's pitch:
    // a buzz. A voice with nothing but breath above 6 kHz, heard only there.
    auto above = [](std::vector<float> v) {
        for (int pass = 0; pass < 3; ++pass) {
            const double w = 2.0 * kPiD * 6000.0 / kSr, c = std::cos(w), al = std::sin(w) / (2.0 * 0.9);
            const double b0 = 0.5 * (1.0 + c) / (1.0 + al), a1 = -2.0 * c / (1.0 + al), a2 = (1.0 - al) / (1.0 + al);
            double s1 = 0.0, s2 = 0.0;
            for (float& s : v) {
                const double o = b0 * s + s1;
                s1 = -2.0 * b0 * s - a1 * o + s2;
                s2 = b0 * s - a2 * o;
                s = static_cast<float>(o);
            }
        }
        return v;
    };
    auto likeness = [](const std::vector<float>& v, int lag) {
        double ab = 0.0, aa = 1e-30, bb = 1e-30;
        for (size_t i = 24000; i + 24000 < v.size(); ++i) {
            const double a = v[i], b = v[i + static_cast<size_t>(lag)];
            ab += a * b;
            aa += a * a;
            bb += b * b;
        }
        return ab / std::sqrt(aa * bb);
    };
    std::mt19937 rng(7);
    std::normal_distribution<float> nd(0.0f, 0.03f);
    std::vector<float> breath(static_cast<size_t>(kSr * 3));
    for (float& v : breath) v = nd(rng);
    breath = above(breath);
    auto x = steadyVowel(3.0, 100.0);
    const auto tone = above(x);
    for (size_t i = 0; i < x.size(); ++i) x[i] += breath[i] - tone[i]; // (the vowel's own highs taken out)
    const auto y = above(shift(x, 12.0, 0.0));
    const double after = likeness(y, 240), old = likeness(y, 480);
    const double level = gainToDb(rms(y, 24000, 96000)) - gainToDb(rms(above(x), 24000, 96000));
    MESSAGE("breath an octave up: likeness from one new period to the next " << after << ", at the old period " << old << ", level " << level << " dB");
    CHECK(after < 0.4); // each period simply used twice: 0.5
    CHECK(std::fabs(old) < 0.4);
    CHECK(std::fabs(level) < 3.0);
}

TEST_CASE("voice shifter: sounds without a pitch keep their level, evenly, and the voice its own") {
    std::mt19937 rng(5);
    std::normal_distribution<float> nd(0.0f, 0.1f);
    std::vector<float> noise(static_cast<size_t>(kSr * 2)); // a hiss, up to 10 kHz like an s
    Biquad low[2];
    for (int s = 0; s < 2; ++s) low[s].set(designBiquad(FilterType::LowPass, kSr, 10000.0, butterworthQ(4, s)));
    for (float& v : noise) v = low[1].process(low[0].process(nd(rng)));
    const auto voice = steadyVowel(1.0, 120.0, -20.0);
    for (const double formant : {-8.0, -4.0, 0.0, 2.5, 4.0, 8.0}) {
        CAPTURE(formant);
        const auto y = shift(noise, 4.0, formant);
        const double level = gainToDb(rms(y, 9600, 76800)) - gainToDb(rms(noise, 9600, 76800));
        INFO("level ", level, " dB");
        CHECK(std::fabs(level) < 0.7);
        double low = 1e9, high = -1e9;
        for (size_t i = 9600; i + 960 < 86400; i += 960) { // 20 ms parts
            const double l = gainToDb(rms(y, i, 960));
            low = std::min(low, l);
            high = std::max(high, l);
        }
        CHECK(high - low < 3.5);
        CHECK(std::fabs(gainToDb(rms(shift(voice, 4.0, formant), 9600, 33600)) - gainToDb(rms(voice, 9600, 33600))) < 3.0);
    }
}

TEST_CASE("voice shifter: the burst of a p or t stays one burst when the formants move") {
    // A click through two resonances in a quiet room. Cut up and played faster
    // or slower, it would come out two or three times, some of them early.
    std::mt19937 rng(11);
    std::normal_distribution<float> nd(0.0f, 1e-4f);
    std::vector<float> x(static_cast<size_t>(kSr * 0.6));
    for (float& v : x) v = nd(rng);
    for (const size_t at : {size_t(9600), size_t(14511), size_t(19333), size_t(24247)}) // (anywhere in a piece)
        for (int i = 0; i < 480; ++i) {
            const double t = i / kSr;
            x[at + static_cast<size_t>(i)] += static_cast<float>(std::exp(-t * 1500.0) * (0.5 * std::cos(2.0 * kPiD * 1300.0 * t) + 0.4 * std::cos(2.0 * kPiD * 3400.0 * t)));
        }
    double early = -1e9, late = -1e9;
    for (const double formant : {-4.0, 2.5, 4.0}) {
        const auto y = shift(x, 3.0, formant);
        for (const size_t at : {size_t(9600), size_t(14511), size_t(19333), size_t(24247)}) {
            const double all = rms(y, at - 480, 960), before = rms(y, at - 480, 475), after = rms(y, at + 144, 336); // (from 3 ms on)
            early = std::max<double>(early, gainToDb(before * std::sqrt(475.0) / (all * std::sqrt(960.0))));
            late = std::max<double>(late, gainToDb(after * std::sqrt(336.0) / (all * std::sqrt(960.0))));
        }
    }
    MESSAGE("a burst: ", early, " dB of it early, ", late, " dB after 3 ms");
    CHECK(early < -25.0);
    CHECK(late < -20.0);
    // Its formants, like those of a hiss, land where the voice's do: as if the
    // same noise had gone through a mouth of the new size.
    const auto hiss = [](double hz) {
        std::mt19937 r(5);
        std::normal_distribution<float> loud(0.0f, 0.2f);
        Biquad mouth;
        mouth.set(designBiquad(FilterType::BandPass, kSr, hz, 4.0));
        std::vector<float> v(static_cast<size_t>(kSr * 2));
        for (float& s : v) s = mouth.process(loud(r));
        return v;
    };
    const auto middle = [](const std::vector<float>& v) { // of its energy, in semitones
        double sum = 0.0, moment = 0.0;
        for (double f = 1500.0; f < 6000.0; f *= 1.01) {
            for (size_t i = 9600; i + 2400 < 86400; i += 4800) {
                const double a = toneAmplitude(v, i, 2400, f, kSr);
                sum += a * a;
                moment += a * a * 12.0 * std::log2(f);
            }
        }
        return moment / sum;
    };
    const auto x3 = hiss(3000.0);
    for (const double formant : {-4.0, 2.5, 4.0}) {
        const double off = middle(shift(x3, 3.0, formant)) - middle(hiss(3000.0 * ratio(formant)));
        INFO("formants ", formant, " st: off by ", off);
        CHECK(std::fabs(off) < 0.3);
    }
}

TEST_CASE("voice shifter: a clear voice's top can be softer, while an s keeps its own") {
    const auto made = [](std::vector<float> x, float topDb) {
        VoiceShifter v;
        v.setTop(topDb); // (kept when prepared, like everything else that is set)
        v.prepare(kSr, true);
        v.setPitchRatio(1.5f);
        v.setFormantRatio(1.2f);
        v.setTop(topDb);
        for (size_t i = 0; i + 256 <= x.size(); i += 256) {
            float* p = x.data() + i;
            v.process(&p, 1, 256);
        }
        return x;
    };
    const auto level = [](const std::vector<float>& x, double from, double to) { // dB, between two frequencies
        double e = 1e-30;
        for (double f = from; f < to; f += 20.0) {
            const double a = toneAmplitude(x, 24000, 24000, f, kSr);
            e += a * a;
        }
        return 10.0 * std::log10(e);
    };
    const auto voice = vowel(1.2, [](double) { return 110.0; }, -14.0, 1.0, kSr, 1, tube(17.0));
    std::mt19937 rng(3);
    std::normal_distribution<float> nd(0.0f, 0.05f);
    std::vector<float> hiss(static_cast<size_t>(1.2 * kSr));
    for (float& v : hiss) v = nd(rng);
    const auto plain = made(voice, 0.0f), softer = made(voice, -6.0f), s = made(hiss, 0.0f), s2 = made(hiss, -6.0f);
    const double top = level(softer, 7500, 11000) - level(plain, 7500, 11000), rest = level(softer, 200, 2500) - level(plain, 200, 2500);
    INFO("top ", top, " dB, further down ", rest, " dB, hiss ", level(s2, 7500, 11000) - level(s, 7500, 11000), " dB");
    CHECK(top == doctest::Approx(-6.0).epsilon(0.15));
    CHECK(std::fabs(rest) < 0.3);
    CHECK(std::fabs(level(s2, 7500, 11000) - level(s, 7500, 11000)) < 0.01);
}

TEST_CASE("voice shifter: any block size gives the same sound, and both ears keep the same voice") {
    const auto x = vowel(1.0, [](double t) { return 120.0 + 60.0 * t; }, -15.0);
    const auto y = shift(x, 5.0, 2.0, 256);
    for (const int block : {1, 37, 480, 2048}) {
        CAPTURE(block);
        CHECK(shift(x, 5.0, 2.0, block) == y);
    }
    VoiceShifter v;
    v.prepare(kSr);
    v.setPitchRatio(static_cast<float>(ratio(5.0)));
    std::vector<float> l = x, r = x;
    for (float& s : r) s *= 0.25f;
    for (size_t i = 0; i + 256 <= l.size(); i += 256) {
        float* ch[2] = {l.data() + i, r.data() + i};
        v.process(ch, 2, 256);
    }
    double worst = 0.0;
    for (size_t i = 0; i < l.size(); ++i) worst = std::max(worst, std::fabs(static_cast<double>(r[i]) - 0.25 * l[i]));
    CHECK(worst < 1e-6);
}

TEST_CASE("voice shifter: works at every sample rate, with the same delay in time") {
    for (const double sr : {16000.0, 44100.0, 96000.0, 192000.0}) {
        CAPTURE(sr);
        const auto x = vowel(1.0, [](double) { return 140.0; }, -25.0, 1.0, sr);
        VoiceShifter v;
        v.prepare(sr);
        CHECK(std::fabs(v.latency() / sr - 0.021) < 1e-4);
        const auto y = shift(x, 4.0, 2.5, 256, sr);
        const double want = 140.0 * ratio(4.0);
        CHECK(std::fabs(cents(dominantFrequency(y.data() + static_cast<size_t>(0.4 * sr), static_cast<size_t>(0.4 * sr), sr, want * 0.9, want * 1.1), want)) < 5.0);
        const auto same = shift(x, 0.0, 0.0, 256, sr);
        CHECK(errorDb(same, x, static_cast<size_t>(0.2 * sr), static_cast<size_t>(0.9 * sr)) < -100.0);
    }
}

TEST_CASE("voice shifter: turning the pitch while someone speaks doesn't click, and nothing upsets it") {
    const auto x = steadyVowel(2.0, 130.0, -25.0);
    float step = 0.0f;
    for (size_t i = 1; i < x.size(); ++i) step = std::max(step, std::fabs(x[i] - x[i - 1]));
    VoiceShifter v;
    v.prepare(kSr);
    auto y = x;
    int k = 0;
    for (size_t i = 0; i + 128 <= y.size(); i += 128, ++k) {
        v.setPitchRatio(static_cast<float>(ratio(12.0 * std::sin(0.05 * k))));
        v.setFormantRatio(static_cast<float>(ratio(6.0 * std::sin(0.031 * k))));
        float* p = y.data() + i;
        v.process(&p, 1, 128);
    }
    float most = 0.0f;
    for (size_t i = 9600; i < y.size() - 128; ++i) most = std::max(most, std::fabs(y[i] - y[i - 1]));
    MESSAGE("largest step from sample to sample: voice " << step << ", turned " << most);
    CHECK(most < 3.0f * step);

    // Silence, clicks, full-scale noise and squares, a hum at every pitch.
    std::mt19937 rng(9);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    std::vector<float> z(static_cast<size_t>(kSr * 6), 0.0f);
    for (size_t i = 0; i < z.size(); ++i) {
        const double t = static_cast<double>(i) / kSr;
        if (t < 0.5) z[i] = 0.0f;
        else if (t < 1.0) z[i] = i % 7000 == 0 ? 1.0f : 0.0f;
        else if (t < 2.0) z[i] = u(rng);
        else if (t < 3.0) z[i] = std::fmod(t * 97.0, 1.0) < 0.5 ? 1.0f : -1.0f;
        else if (t < 4.0) z[i] = 1.0f;
        else z[i] = 0.5f * static_cast<float>(std::sin(2.0 * kPiD * (40.0 * (t - 4.0) + 500.0 * (t - 4.0) * (t - 4.0))));
    }
    for (const double st : {-24.0, -12.0, 0.0, 12.0, 24.0})
        for (const double formant : {-12.0, 0.0, 12.0}) {
            CAPTURE(st);
            CAPTURE(formant);
            const auto w = shift(z, st, formant);
            CHECK(allFinite(w));
            CHECK(peak(w) < 4.5f);
            CHECK(peak(w, 0, 19200) == 0.0f); // silence stays silent
        }
}

TEST_CASE("voice shifter: a word begins without a click, whenever it does") {
    // Words that start and end softly, high and low ones, at all sorts of
    // moments, with nothing above 6 kHz in them: what is there afterwards, the
    // shifter made. (A piece that comes too late to fade in, that reads on
    // where nothing has come in yet, or whose filter breaks off would click.)
    const auto above6k = [](std::vector<float> x) {
        for (int s = 0; s < 4; ++s) {
            Biquad f;
            f.set(designBiquad(FilterType::HighPass, kSr, 6000.0, butterworthQ(8, s)));
            for (float& v : x) v = f.process(v);
        }
        return x;
    };
    std::vector<float> x;
    for (int w = 0; w < 40; ++w) {
        const double hz = 62.0 * std::pow(2.0, 2.2 * ((w * 7) % 40) / 40.0); // to 285 Hz
        auto word = vowel(0.18, [hz](double t) { return hz * (1.0 + 0.5 * t); });
        for (int s = 0; s < 4; ++s) {
            Biquad f;
            f.set(designBiquad(FilterType::LowPass, kSr, 2000.0, butterworthQ(8, s)));
            for (float& v : word) v = f.process(v);
        }
        const size_t in = 480, out = 1440;
        for (size_t i = 0; i < in; ++i) word[i] *= static_cast<float>(0.5 - 0.5 * std::cos(kPiD * static_cast<double>(i) / in));
        for (size_t i = 0; i < out; ++i) word[word.size() - 1 - i] *= static_cast<float>(0.5 - 0.5 * std::cos(kPiD * static_cast<double>(i) / out));
        x.resize(x.size() + 2400 + static_cast<size_t>(w * 37 % 64), 0.0f);
        x.insert(x.end(), word.begin(), word.end());
    }
    x.resize(x.size() + 4800, 0.0f);
    REQUIRE(peak(above6k(x)) < 1e-5f);
    struct Case {
        double pitch, formant;
        bool clear;
    };
    for (const Case c : {Case{12, 3, false}, Case{7, 3, false}, Case{9, 9, false}, Case{-5, -3, false}, Case{-12, -6, false}, Case{0, 4, false}, Case{8, 4, true}}) {
        CAPTURE(c.pitch);
        CAPTURE(c.formant);
        CAPTURE(c.clear);
        VoiceShifter v;
        v.prepare(kSr, c.clear);
        v.setPitchRatio(static_cast<float>(ratio(c.pitch)));
        v.setFormantRatio(static_cast<float>(ratio(c.formant)));
        if (c.clear) v.setPitchMap(212.0f, 130.0f, 1.0f);
        auto y = x;
        float* p = y.data();
        v.process(&p, 1, static_cast<int>(y.size()));
        const auto high = above6k(y);
        const size_t at = static_cast<size_t>(std::max_element(high.begin(), high.end(), [](float a, float b) { return std::fabs(a) < std::fabs(b); }) - high.begin());
        CAPTURE(static_cast<double>(at) / kSr);
        CHECK(peak(high) < 0.0025f * peak(y));
    }
}

TEST_CASE("voice shifter: adds no grit of its own above the voice") {
    // A voice with nothing above 4 kHz: whatever comes out above 8 kHz was
    // made by the shifter (reading between samples, the pieces' edges).
    std::vector<float> x(static_cast<size_t>(3.0 * kSr));
    double phase = 0.0;
    for (size_t i = 0; i < x.size(); ++i) {
        const double hz = 100.0 * std::exp2(0.12 * std::sin(2.0 * kPiD * 0.7 * static_cast<double>(i) / kSr));
        phase += hz / kSr;
        double v = 0.0;
        for (int k = 1; k * hz < 4000.0; ++k) {
            const auto near = [&](double at, double wide) { return 1.0 / (1.0 + (k * hz - at) * (k * hz - at) / (wide * wide)); };
            v += (near(700, 300) + 0.4 * near(1400, 300) + 0.2 * near(2600, 400)) * std::cos(2.0 * kPiD * k * phase + 0.0075 * k * k);
        }
        x[i] = static_cast<float>(0.02 * v);
    }
    const auto aboveDb = [](const std::vector<float>& y) {
        Biquad high[4];
        for (int s = 0; s < 4; ++s) high[s].set(designBiquad(FilterType::HighPass, kSr, 8000.0, butterworthQ(8, s)));
        double all = 1e-30, above = 1e-30;
        for (size_t i = 0; i < y.size(); ++i) {
            float h = y[i];
            for (auto& f : high) h = f.process(h);
            if (i < y.size() / 4 || i > y.size() * 3 / 4) continue; // (the first and last pieces begin and end)
            all += static_cast<double>(y[i]) * y[i];
            above += static_cast<double>(h) * h;
        }
        return 10.0 * std::log10(above / all);
    };
    for (const auto& [pitch, size] : {std::pair{4.0, 2.5}, {-5.0, -2.5}, {13.0, 4.5}, {-9.0, -5.0}, {0.5, 0.0}}) {
        const double grit = aboveDb(shift(x, pitch, size));
        INFO("pitch ", pitch, ", formants ", size, ": ", grit, " dB");
        CHECK(grit < -62.0);
    }
}

TEST_CASE("voice shifter: an s from a microphone that ends at 8 kHz gets no spikes above, and moves all the way down") {
    // Hisses that start at once, cut off steeply at 8 kHz as a Bluetooth
    // headset does it. Moved up, the filter would have to lift what isn't there.
    std::mt19937 rng(21);
    std::normal_distribution<float> nd(0.0f, 0.2f);
    constexpr int kTaps = 401;
    std::vector<double> cut(kTaps);
    for (int i = 0; i < kTaps; ++i) {
        const double t = i - (kTaps - 1) / 2, w = 0.42 - 0.5 * std::cos(2.0 * kPiD * i / (kTaps - 1)) + 0.08 * std::cos(4.0 * kPiD * i / (kTaps - 1));
        cut[static_cast<size_t>(i)] = w * (t == 0.0 ? 2.0 * 7800.0 / kSr : std::sin(2.0 * kPiD * 7800.0 / kSr * t) / (kPiD * t));
    }
    std::vector<float> raw(static_cast<size_t>(kSr * 3)), x(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) raw[i] = (std::fmod(static_cast<double>(i) / kSr, 0.2) < 0.1 ? 1.0f : 0.003f) * nd(rng);
    for (size_t i = kTaps; i < raw.size(); ++i) {
        double sum = 0.0;
        for (int k = 0; k < kTaps; ++k) sum += cut[static_cast<size_t>(k)] * raw[i - static_cast<size_t>(k)];
        x[i] = static_cast<float>(sum);
    }
    const auto y = shift(x, 10.0, 2.7);
    std::vector<float> top = y;
    Biquad high[8]; // (steep: the hiss itself now ends at 9.4 kHz)
    for (int s = 0; s < 8; ++s) high[s].set(designBiquad(FilterType::HighPass, kSr, 13000.0, butterworthQ(8, s % 4)));
    for (float& v : top)
        for (auto& f : high) v = f.process(v);
    double most = 0.0;
    for (size_t i = 9600; i + 9600 < top.size(); ++i) most = std::max(most, static_cast<double>(std::fabs(top[i])));
    const double spikes = gainToDb(static_cast<float>(most)) - gainToDb(rms(x, 9600, 124800));
    MESSAGE("the highest peak above 13 kHz: ", spikes, " dB of the hiss");
    CHECK(spikes < -52.0); // (-46 dB with no limit to what is lifted)
    // Down: what was at 5 kHz lies at 3 kHz, where there was next to nothing.
    Biquad mouth[3];
    for (int s = 0; s < 3; ++s) mouth[s].set(designBiquad(FilterType::HighPass, kSr, 5000.0, butterworthQ(6, s)));
    std::vector<float> high5(static_cast<size_t>(kSr * 2));
    for (float& v : high5) v = mouth[2].process(mouth[1].process(mouth[0].process(nd(rng))));
    const auto z = shift(high5, -7.0, -8.0); // to 0.63 of it
    const auto at = [&](const std::vector<float>& v, double from, double to) {
        double sum = 0.0;
        for (double f = from; f < to; f += 25.0)
            for (size_t i = 9600; i + 2400 < 86400; i += 2400) {
                const double a = toneAmplitude(v, i, 2400, f, kSr);
                sum += a * a;
            }
        return 10.0 * std::log10(sum + 1e-30);
    };
    const double is = at(z, 3150.0, 3780.0), was = at(high5, 5000.0, 6000.0);
    MESSAGE("3.2 to 3.8 kHz after, against 5 to 6 before: ", is - was, " dB");
    CHECK(std::fabs(is - was) < 2.0);
}

TEST_CASE("voice shifter: puts out nothing but numbers, whatever the length of its pieces") {
    // Now and then a window used to end at -1e-14 instead of 0, and its square
    // root was no number: one piece in 20,000 of a man's voice at 48 kHz, far
    // more of the long ones at 192 kHz. So: thousands of those, each of a
    // length of its own.
    constexpr double kHigh = 192000.0;
    const auto x = vowel(10.0, [](double t) { return 120.0 * std::exp2(0.45 * std::sin(2.0 * kPiD * 0.37 * t)); }, -20.0, 1.0, kHigh);
    int wrong = 0;
    for (const auto& [pitch, size] : {std::pair{14.0, 5.0}, {18.0, 0.0}, {21.0, 2.5}, {24.0, -3.0}})
        for (const float v : shift(x, pitch, size, 1024, kHigh)) wrong += !std::isfinite(v);
    CHECK(wrong == 0);
}

TEST_CASE("pitch effect: Voice is its default, half as late as Balanced, and mixes and switches cleanly") {
    auto make = [](float quality) {
        std::unique_ptr<Effect> e = EffectRegistry::instance().create("pitch");
        REQUIRE(e);
        if (quality >= 0.0f) e->setParam("quality", quality);
        e->prepare(kSr, 256);
        return e;
    };
    auto run = [](Effect& e, const std::vector<float>& x) {
        auto y = x;
        for (size_t i = 0; i + 256 <= y.size(); i += 256) {
            float* p = y.data() + i;
            e.process(&p, 1, 256);
        }
        return y;
    };
    auto voice = make(-1.0f), balanced = make(1.0f);
    CHECK(voice->param(voice->paramIndex("quality")) == doctest::Approx(3.0f));
    CHECK(voice->latencySamples() == 1008);
    CHECK(balanced->latencySamples() == 2048);

    // The same as the shifter on its own, with formants kept or following.
    const auto x = steadyVowel(1.0, 120.0, -25.0);
    for (const float keep : {1.0f, 0.0f}) {
        CAPTURE(keep);
        voice->setParam("semitones", 5.0f);
        voice->setParam("formant", 2.0f);
        voice->setParam("preserve", keep);
        voice->resetState();
        const auto y = run(*voice, x);
        const auto direct = shift(x, 5.0, keep > 0.5f ? 2.0 : 7.0);
        double worst = 0.0;
        for (size_t i = 1008; i < 256 * (x.size() / 256); ++i) worst = std::max(worst, std::fabs(static_cast<double>(y[i]) - direct[i - 1008]));
        CHECK(worst < 1e-5);
    }
    // Half dry: the plain voice comes at the same time as the shifted one.
    voice->setParam("semitones", 0.0f);
    voice->setParam("formant", 0.0f);
    voice->setParam("mix", 50.0f);
    voice->resetState();
    const auto half = run(*voice, x);
    CHECK(errorDb(std::vector<float>(half.begin() + 1008, half.end()), x, 9600, 43200) < -80.0);

    // Changing the setting while running: no garbage, and it goes on.
    auto e = make(1.0f);
    e->setParam("semitones", 4.0f);
    auto y = x;
    int k = 0;
    for (size_t i = 0; i + 256 <= y.size(); i += 256, ++k) {
        if (k % 40 == 20) e->setParam("quality", static_cast<float>((k / 40) % 4));
        float* p = y.data() + i;
        e->process(&p, 1, 256);
    }
    CHECK(allFinite(y));
    CHECK(peak(y) < 2.0f * peak(x));
}
