// The quick girl voice (dsp/effects/GirlVoice.cpp) and what it learns about a
// speaker (dsp/VoiceTraits.h), on made-up speakers whose pitch, size and breath
// are known exactly. (The realistic one: test_girlvoice_live.cpp.)
#include "doctest/doctest.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "MadeUpVoice.h"
#include "TestUtil.h"
#include "dsp/Biquad.h"
#include "dsp/EffectRegistry.h"
#include "dsp/PitchDetector.h"
#include "dsp/VoiceTraits.h"
#include "session/Presets.h"
#include "session/Serialization.h"
#include "session/Voices.h"

using namespace echo;
using namespace echo::test;

namespace {

// Someone who speaks around `hz`, up to `lively` semitones up and down, with a
// vocal tract `tract` cm long, in phrases with short pauses; at about -23 dBFS.
struct Speaker {
    double hz, lively, tract;
    std::string who;
};
const Speaker kDeepMan = {92.0, 4.0, 17.8, "a deep man"}, kMan = {138.0, 5.5, 16.6, "a man"}, kWoman = {192.0, 4.5, 14.7, "a woman"},
              kHighWoman = {235.0, 4.2, 13.9, "a woman with a high voice"};

std::vector<float> speech(const Speaker& s, double seconds, double sr = kSr) {
    std::vector<float> x = vowel(
        seconds,
        [&](double t) { return s.hz * std::exp2(s.lively / 12.0 * (0.75 * std::sin(2.0 * kPiD * 1.71 * t) + 0.25 * std::sin(2.0 * kPiD * 4.3 * t))); }, -14.0,
        1.0, sr, 1, tube(s.tract, sr));
    // Voices have less at the top than clean pulses do.
    float low = 0.0f;
    const float a = static_cast<float>(std::exp(-2.0 * kPiD * 250.0 / sr));
    for (float& v : x) v = low = v + a * (low - v);
    const float level = 0.07f / rms(x);
    for (size_t i = 0; i < x.size(); ++i) {
        const double t = std::fmod(static_cast<double>(i) / sr, 0.8); // 0.65 s said, 0.15 s not
        const double on = std::clamp(std::min(t, 0.65 - t) / 0.02, 0.0, 1.0);
        x[i] *= level * static_cast<float>(on);
    }
    return x;
}

std::shared_ptr<Effect> girl(double sr = kSr, int block = 480) {
    std::shared_ptr<Effect> e(EffectRegistry::instance().create("girl_voice").release());
    REQUIRE(e);
    e->setParam("style", 1.0f); // quick
    e->prepare(sr, block);
    return e;
}

std::vector<float> through(Effect& e, std::vector<float> x, int block = 480) {
    for (size_t i = 0; i < x.size(); i += static_cast<size_t>(block)) {
        float* ch[1] = {x.data() + i};
        e.process(ch, 1, static_cast<int>(std::min<size_t>(static_cast<size_t>(block), x.size() - i)));
    }
    return x;
}

struct Heard {
    double hz = 0.0, spread = 0.0, tract = 0.0, first = 0.0; // Hz, st, cm, dB (first over second harmonic)
};
// How a voice sounds between two moments (seconds).
Heard measure(const std::vector<float>& x, double from, double to, double sr = kSr) {
    VoiceTraits traits;
    traits.prepare(sr);
    traits.forget();
    std::vector<double> hz;
    double first = 0.0;
    int n = 0;
    const size_t hop = static_cast<size_t>(sr / 200.0), len = static_cast<size_t>(sr * 0.03);
    const size_t begin = static_cast<size_t>(from * sr) / hop * hop, end = std::min(x.size(), static_cast<size_t>(to * sr));
    for (int again = 0; again < 4; ++again) { // (over and over, so a typical speaker, where it starts, hardly counts)
        PitchDetector d;
        d.prepare(sr, 60.0, 900.0);
        for (size_t i = begin; i + hop <= end; i += hop) {
            for (size_t k = 0; k < hop; ++k) d.push(x[i + k]);
            traits.push(&x[i], static_cast<int>(hop));
            const auto r = d.analyze();
            traits.hear(r.voiced ? r.hz : 0.0f, static_cast<float>(static_cast<double>(hop) / sr));
            if (!r.voiced || again > 0) continue;
            hz.push_back(r.hz);
            if (hz.size() % 7 == 0 && i + hop >= len) {
                const size_t at = i + hop - len;
                first += 20.0 * std::log10(toneAmplitude(x, at, len, r.hz, sr) / toneAmplitude(x, at, len, 2.0 * r.hz, sr));
                ++n;
            }
        }
    }
    REQUIRE(hz.size() > 20);
    std::sort(hz.begin(), hz.end());
    const auto at = [&](double part) { return hz[static_cast<size_t>(part * static_cast<double>(hz.size() - 1))]; };
    Heard h;
    h.hz = at(0.5);
    h.spread = 6.0 * std::log2(at(0.84) / at(0.16));
    h.tract = traits.known().tract;
    h.first = first / std::max(n, 1);
    return h;
}

} // namespace

TEST_CASE("voice traits: learn how high, lively and big a speaker is, within seconds") {
    for (const double sr : {48000.0, 44100.0, 96000.0})
        for (const Speaker& s : {kDeepMan, kMan, kWoman, kHighWoman}) {
            CAPTURE(s.who);
            CAPTURE(sr);
            const std::vector<float> x = speech(s, 5.0, sr);
            const Heard early = measure(x, 0.0, 1.2, sr), h = measure(x, 0.0, 5.0, sr);
            CHECK(early.tract == doctest::Approx(s.tract).epsilon(0.08));
            CHECK(h.tract == doctest::Approx(s.tract).epsilon(0.05));
            PitchDetector d;
            VoiceTraits t;
            d.prepare(sr, 60.0, 900.0);
            t.prepare(sr);
            t.forget();
            for (size_t i = 0; i + 64 <= x.size(); i += 64) {
                for (size_t k = 0; k < 64; ++k) d.push(x[i + k]);
                t.push(&x[i], 64);
                const auto r = d.analyze();
                t.hear(r.voiced ? r.hz : 0.0f, static_cast<float>(64.0 / sr));
            }
            CHECK(t.known().hz == doctest::Approx(s.hz).epsilon(0.03));
            CHECK(t.known().spread == doctest::Approx(0.7 * s.lively).epsilon(0.2)); // (what two thirds of its two swings cover)
            CHECK(t.known().seconds > 2.5f);
        }
}

TEST_CASE("voice traits: what is known outweighs a few words of someone else, not a longer talk") {
    const std::vector<float> x = speech(kWoman, 25.0);
    VoiceTraits t;
    PitchDetector d;
    t.prepare(kSr);
    d.prepare(kSr, 60.0, 900.0);
    t.know({95.0f, 2.5f, 17.5f, 60.0f});
    CHECK(t.known().hz == doctest::Approx(95.0f));
    CHECK(t.known().tract == doctest::Approx(17.5f));
    const auto listen = [&](size_t from, size_t to) {
        for (size_t i = from; i + 240 <= to; i += 240) {
            for (size_t k = 0; k < 240; ++k) d.push(x[i + k]);
            t.push(&x[i], 240);
            const auto r = d.analyze();
            t.hear(r.voiced ? r.hz : 0.0f, 0.005f);
        }
    };
    listen(0, 48000);
    CHECK(t.known().hz < 103.0f);
    CHECK(t.known().tract > 17.0f);
    listen(48000, x.size());
    CHECK(t.known().hz > 130.0f);
    CHECK(t.known().tract < 16.4f);
    t.forget();
    CHECK(t.known().seconds == 0.0f);
    listen(0, 48000 * 3);
    CHECK(t.known().hz == doctest::Approx(kWoman.hz).epsilon(0.04));
}

TEST_CASE("voice traits: silence, noise and nonsense teach nothing and break nothing") {
    VoiceTraits t;
    t.prepare(kSr);
    t.know({110.0f, 2.5f, 17.0f, 30.0f});
    std::vector<float> none(4800, 0.0f), bad(4800, std::numeric_limits<float>::quiet_NaN());
    for (int i = 0; i < 20; ++i) {
        t.push(none.data(), 240);
        t.hear(110.0f, 0.005f); // (a detector gone wrong)
        t.push(bad.data(), 240);
        t.hear(110.0f, 0.005f);
        t.hear(std::numeric_limits<float>::quiet_NaN(), 0.005f);
    }
    CHECK(std::isfinite(t.known().hz));
    CHECK(std::isfinite(t.known().tract));
    CHECK(t.known().hz == doctest::Approx(110.0f).epsilon(0.02));
    CHECK(t.known().tract == doctest::Approx(17.0f).epsilon(0.02));
    t.reset(); // the sound goes, what is known stays
    CHECK(t.known().tract == doctest::Approx(17.0f).epsilon(0.02));
    const std::vector<float> x = speech(kMan, 3.0);
    PitchDetector d;
    d.prepare(kSr, 60.0, 900.0);
    t.forget();
    for (size_t i = 0; i + 240 <= x.size(); i += 240) {
        for (size_t k = 0; k < 240; ++k) d.push(x[i + k]);
        t.push(&x[i], 240);
        const auto r = d.analyze();
        t.hear(r.voiced ? r.hz : 0.0f, 0.005f);
    }
    CHECK(t.known().tract == doctest::Approx(kMan.tract).epsilon(0.06));
}

TEST_CASE("girl voice: men and women come out as the same young woman, as loud as they spoke") {
    for (const Speaker& s : {kDeepMan, kMan, kWoman, kHighWoman}) {
        CAPTURE(s.who);
        const std::vector<float> x = speech(s, 8.0);
        auto fx = girl();
        CHECK(fx->latencySamples() == 1008); // 21 ms
        const std::vector<float> y = through(*fx, x);
        REQUIRE(allFinite(y));
        const Heard h = measure(y, 4.0, 8.0), was = measure(x, 4.0, 8.0);
        MESSAGE(s.who, ": pitch ", was.hz, " -> ", h.hz, " Hz, up and down ", was.spread, " -> ", h.spread, " st, vocal tract ", was.tract, " -> ", h.tract,
                " cm, first harmonic ", was.first, " -> ", h.first, " dB, level ", gainToDb(rms(y, 192000) / rms(x, 192000)), " dB");
        CHECK(h.hz == doctest::Approx(212.0).epsilon(0.04));
        CHECK(h.spread > 2.2);
        CHECK(h.spread < 4.2);
        CHECK(h.tract == doctest::Approx(14.4).epsilon(0.05));
        CHECK(h.first > 1.5);
        CHECK(h.first < 9.0);
        CHECK(std::fabs(gainToDb(rms(y, 192000) / rms(x, 192000))) < 1.5f);
        CHECK(peak(y) < 1.6f * peak(x));
    }
}

TEST_CASE("girl voice: a headset that rings or a dull, thin or boomy microphone brings out nearly the same voice") {
    struct Microphone {
        std::string what;
        FilterType type;
        double hz, q, dB;
    };
    // How loud 2.6 to 4 kHz is against 0.5 to 1.5, where such headsets ring.
    const auto ring = [](const std::vector<float>& x) {
        double power[2] = {};
        for (const int part : {0, 1}) {
            Biquad up[2], down[2];
            for (int k = 0; k < 2; ++k) {
                up[k].set(designBiquad(FilterType::HighPass, kSr, part ? 2600.0 : 500.0, butterworthQ(4, k)));
                down[k].set(designBiquad(FilterType::LowPass, kSr, part ? 4000.0 : 1500.0, butterworthQ(4, k)));
            }
            for (size_t i = 0; i < x.size(); ++i) {
                const float y = down[1].process(down[0].process(up[1].process(up[0].process(x[i]))));
                if (i > x.size() / 2) power[part] += static_cast<double>(y) * y;
            }
        }
        return 10.0 * std::log10(power[1] / power[0]);
    };
    for (const Speaker& s : {kMan, kWoman}) {
        const std::vector<float> x = speech(s, 14.0), made = through(*girl(), x);
        const Heard clean = measure(made, 9.0, 14.0);
        for (const Microphone& m : {Microphone{"ringing", FilterType::Peak, 3300.0, 1.0, 15.0}, Microphone{"dull", FilterType::HighShelf, 2800.0, 0.7, -11.0},
                                    Microphone{"thin", FilterType::LowShelf, 420.0, 0.7, -13.0}, Microphone{"boomy", FilterType::LowShelf, 260.0, 0.7, 12.0}}) {
            CAPTURE(s.who);
            CAPTURE(m.what);
            std::vector<float> odd = x;
            Biquad f;
            f.set(designBiquad(m.type, kSr, m.hz, m.q, m.dB));
            for (float& v : odd) v = f.process(v);
            const std::vector<float> y = through(*girl(), odd);
            const Heard h = measure(y, 9.0, 14.0);
            const double was = ring(odd) - ring(x), is = ring(y) - ring(made);
            MESSAGE(s.who, ", ", m.what, ": pitch ", h.hz, " Hz, vocal tract ", h.tract, " cm (without it ", clean.tract, "), first harmonic ", h.first, " dB (",
                    clean.first, "), 2.6 to 4 kHz ", was, " -> ", is, " dB");
            CHECK(h.hz == doctest::Approx(212.0).epsilon(0.04));
            CHECK(h.tract == doctest::Approx(clean.tract).epsilon(0.05));
            CHECK(std::fabs(h.first - clean.first) < 2.0);
            CHECK(std::fabs(is) < std::max(4.0, 0.6 * std::fabs(was)));
        }
    }
}

TEST_CASE("girl voice: the deep voice under the hiss of a \"z\" is raised with the rest") {
    // Vowels at 110 Hz, and in between only the bottom of the same voice under
    // a hiss twenty times as strong.
    std::vector<float> x = steadyVowel(8.0, 110.0, -20.0);
    std::mt19937 rng(11);
    std::normal_distribution<float> nd(0.0f, 1.0f);
    Biquad low[2], high[2];
    for (int k = 0; k < 2; ++k) {
        low[k].set(designBiquad(FilterType::LowPass, kSr, 350.0, butterworthQ(4, k)));
        high[k].set(designBiquad(FilterType::HighPass, kSr, 4500.0, butterworthQ(4, k)));
    }
    std::vector<float> under(x.size()), hiss(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        under[i] = low[1].process(low[0].process(x[i]));
        hiss[i] = high[1].process(high[0].process(nd(rng)));
    }
    const float loud = 20.0f * rms(under) / rms(hiss);
    const auto isZ = [](double t) { return std::fmod(t, 0.8) >= 0.5; }; // 0.5 s of vowel, 0.3 s of "z"
    for (size_t i = 0; i < x.size(); ++i)
        if (isZ(static_cast<double>(i) / kSr)) x[i] = under[i] + loud * hiss[i];
    const std::vector<float> y = through(*girl(), x);
    double old = 0.0, made = 0.0;
    for (int k = 5; k < 9; ++k) {
        const size_t at = static_cast<size_t>((0.8 * k + 0.58) * kSr), len = static_cast<size_t>(0.2 * kSr);
        const double a = toneAmplitude(y, at, len, 110.0, kSr);
        double b = 0.0; // (its periods are a little uneven: the strongest near 212 Hz)
        for (double hz = 204.0; hz <= 220.0; hz += 2.0) b = std::max(b, toneAmplitude(y, at, len, hz, kSr));
        old += a * a;
        made += b * b;
    }
    MESSAGE("in a z: 110 Hz ", 10.0 * std::log10(old / made), " dB against 212 Hz");
    CHECK(10.0 * std::log10(old / made) < -25.0);
}

TEST_CASE("girl voice: the speaker is remembered, so the first word is right already") {
    auto first = girl();
    CHECK(first->saveState().empty()); // nobody has spoken yet
    through(*first, speech(kHighWoman, 6.0));
    const std::string known = first->saveState();
    INFO(known);
    REQUIRE_FALSE(known.empty());
    // Saved with the settings, back after a restart.
    const json saved = effectToJson(*first);
    std::shared_ptr<Effect> again = effectFromJson(saved, nullptr);
    REQUIRE(again);
    CHECK(again->saveState() == known);
    again->prepare(kSr, 480);
    CHECK(again->saveState() == known);
    const std::vector<float> x = speech(kHighWoman, 1.0);
    const Heard h = measure(through(*again, x), 0.02, 0.5), unknown = measure(through(*girl(), x), 0.02, 0.5);
    const double right = measure(x, 0.0, 0.48).hz / kHighWoman.hz * 212.0; // (these words lie higher than her middle)
    INFO("first words at ", h.hz, " Hz, without knowing her ", unknown.hz, ", right ", right);
    CHECK(h.hz == doctest::Approx(right).epsilon(0.05));
    CHECK(h.tract == doctest::Approx(14.4).epsilon(0.1));
    // "Learn my voice again", also while it runs.
    again->loadState("");
    CHECK(again->saveState().empty());
    through(*again, std::vector<float>(480, 0.0f));
    CHECK(again->saveState().empty());
    through(*again, speech(kDeepMan, 5.0));
    float hz = 0.0f;
    REQUIRE(std::sscanf(again->saveState().c_str(), "%f", &hz) == 1);
    CHECK(hz == doctest::Approx(kDeepMan.hz).epsilon(0.05));
    // Nonsense from a file is the same as nothing.
    for (const char* text : {"nan|1|2|3|4|5|6", "1|2", "1|2|3|4|5|6", "hello", "||||||", "1e30|-1e30|inf|3|4|5|6", "1e30|-1e30|1e30|1e30|1e30|1e30|1e30"}) {
        auto e = girl();
        e->loadState(text);
        CHECK(allFinite(through(*e, speech(kMan, 0.5))));
    }
}

TEST_CASE("girl voice: the sliders do what they say") {
    const std::vector<float> x = speech(kMan, 6.0);
    const auto with = [&](const char* id, float v) {
        auto fx = girl();
        fx->setParam(id, v);
        return through(*fx, x);
    };
    const Heard plain = measure(with("pitch", 0.0f), 3.0, 6.0);
    CHECK(measure(with("pitch", 3.0f), 3.0, 6.0).hz == doctest::Approx(plain.hz * std::exp2(3.0 / 12.0)).epsilon(0.03));
    CHECK(measure(with("pitch", -4.0f), 3.0, 6.0).hz == doctest::Approx(plain.hz * std::exp2(-4.0 / 12.0)).epsilon(0.03));
    CHECK(measure(with("lively", 0.0f), 3.0, 6.0).spread < 0.3);
    CHECK(measure(with("lively", 180.0f), 3.0, 6.0).spread > 1.4 * plain.spread);
    CHECK(measure(with("size", 2.0f), 3.0, 6.0).tract < 0.93 * plain.tract); // (12 % either way)
    CHECK(measure(with("size", -2.0f), 3.0, 6.0).tract > 1.07 * plain.tract);
    // Breath: with a steady pitch, what lies between the harmonics. It is a
    // matter of the top; further down, where the words are, the voice stays clear.
    const std::vector<float> steady = steadyVowel(4.0, 110.0, -12.0);
    const auto clear = [&](float breath) {
        auto fx = girl();
        fx->setParam("breath", breath);
        const std::vector<float> y = through(*fx, steady);
        const double hz = measure(y, 3.0, 3.6).hz;
        return std::pair{periodsAlikeDb(y, hz, 3000.0, 144000, 192000), harmonicsToNoiseDb(y, hz, 144000, 24000, 300.0, 1600.0)};
    };
    const auto none = clear(0.0f), some = clear(100.0f), much = clear(200.0f);
    MESSAGE("breath 0, 100, 200 %: harmonics to noise at the top ", none.first, ", ", some.first, ", ", much.first, " dB, further down ", none.second, ", ",
            some.second, ", ", much.second, " dB");
    CHECK(none.first > some.first + 1.0);
    CHECK(some.first > much.first + 3.0);
    CHECK(much.second > none.second - 1.0);
}

TEST_CASE("girl voice: its periods are a little uneven, as people's are, even when it is monotone") {
    auto fx = girl();
    fx->setParam("lively", 0.0f);
    std::vector<float> y = through(*fx, steadyVowel(4.0, 110.0, -20.0));
    Biquad low;
    low.set(designBiquad(FilterType::LowPass, kSr, 2000.0, 0.7071));
    for (float& v : y) v = low.process(v);
    // From each period to the next: where the waveform comes again, to a
    // fraction of a sample.
    std::vector<double> lengths;
    const int period = static_cast<int>(kSr / 212.0), reach = 12;
    for (double at = 144000.0; at < 180000.0; at += lengths.back()) {
        const float* a = y.data() + static_cast<size_t>(at);
        double like[2 * reach + 1];
        int best = 0;
        for (int i = 0; i <= 2 * reach; ++i) {
            double ab = 0.0, bb = 1e-30;
            const float* b = a + period - reach + i;
            for (int k = 0; k < period; ++k) {
                ab += static_cast<double>(a[k]) * b[k];
                bb += static_cast<double>(b[k]) * b[k];
            }
            like[i] = ab / std::sqrt(bb);
            if (like[i] > like[best]) best = i;
        }
        REQUIRE(best > 0);
        REQUIRE(best < 2 * reach);
        const double l = like[best - 1], m = like[best], r = like[best + 1];
        lengths.push_back(period - reach + best + 0.5 * (l - r) / (l - 2.0 * m + r));
    }
    double mean = 0.0, uneven = 0.0;
    for (const double v : lengths) mean += v / static_cast<double>(lengths.size());
    for (size_t i = 1; i < lengths.size(); ++i) uneven += std::fabs(lengths[i] - lengths[i - 1]) / static_cast<double>(lengths.size() - 1);
    const double jitter = 100.0 * uneven / mean; // %, as voice clinics give it: 0.26 to 0.31 for healthy students
    MESSAGE("periods of ", mean, " samples, jitter ", jitter, " %");
    CHECK(mean == doctest::Approx(kSr / 212.0).epsilon(0.01));
    CHECK(jitter > 0.15);
    CHECK(jitter < 0.5);
}

TEST_CASE("girl voice: a voice with a loud top gets a softer one, and only then") {
    const auto top = [](double shelfDb) { // what the effect settles at, dB
        std::vector<float> x = speech(kMan, 8.0);
        Biquad shelf;
        shelf.set(designBiquad(FilterType::HighShelf, kSr, 3500.0, 0.7071, shelfDb));
        for (float& v : x) v = shelf.process(v);
        auto fx = girl();
        through(*fx, x);
        float v[7] = {};
        REQUIRE(std::sscanf(fx->saveState().c_str(), "%f|%f|%f|%f|%f|%f|%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) == 7);
        return v[6];
    };
    const float loud = top(20.0), soft = top(-20.0);
    INFO("loud top ", loud, " dB, soft top ", soft, " dB");
    CHECK(loud == doctest::Approx(-6.0));
    CHECK(soft == doctest::Approx(0.0));
}

TEST_CASE("girl voice: any block size gives the same sound, at any sample rate, in both ears") {
    const std::vector<float> x = speech(kMan, 1.5);
    const std::vector<float> whole = through(*girl(), x, 480);
    for (const int block : {64, 100, 333, 1024}) {
        const std::vector<float> y = through(*girl(kSr, block), x, block);
        double worst = 0.0;
        for (size_t i = 0; i < y.size(); ++i) worst = std::max(worst, std::fabs(static_cast<double>(y[i]) - whole[i]));
        CAPTURE(block);
        CHECK(worst < 1e-4);
    }
    for (const double sr : {44100.0, 96000.0, 192000.0}) {
        CAPTURE(sr);
        auto fx = girl(sr);
        const std::vector<float> y = through(*fx, speech(kMan, 4.0, sr));
        REQUIRE(allFinite(y));
        CHECK(measure(y, 2.0, 4.0, sr).hz == doctest::Approx(212.0).epsilon(0.05));
        CHECK(static_cast<double>(fx->latencySamples()) / sr == doctest::Approx(0.021).epsilon(0.01));
    }
    // Stereo: the same voice, each side at its own level.
    auto one = girl();
    std::vector<float> l = x, r = x;
    for (float& v : r) v *= 0.5f;
    for (size_t i = 0; i + 480 <= x.size(); i += 480) {
        float* ch[2] = {&l[i], &r[i]};
        one->process(ch, 2, 480);
    }
    double worst = 0.0;
    for (size_t i = 0; i < l.size(); ++i) worst = std::max(worst, std::fabs(0.5 * l[i] - r[i]));
    CHECK(worst < 1e-4);
    CHECK(rms(l, 24000) > 0.02f);
}

TEST_CASE("girl voice: silence stays silent, and nothing upsets it") {
    auto fx = girl();
    CHECK(peak(through(*fx, std::vector<float>(48000, 0.0f))) == 0.0f);
    std::mt19937 rng(3);
    std::normal_distribution<float> nd(0.0f, 0.2f);
    std::vector<float> noise(48000), loud = speech(kMan, 1.0), bad = loud;
    for (float& v : noise) v = nd(rng);
    for (float& v : loud) v *= 40.0f;
    for (size_t i = 5000; i < bad.size(); i += 7001) bad[i] = i % 2 ? std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
    const std::vector<float> hiss = through(*fx, noise);
    CHECK(allFinite(hiss));
    CHECK(std::fabs(gainToDb(rms(hiss, 9600) / rms(noise, 9600))) < 2.5f);
    CHECK(allFinite(through(*fx, loud)));
    for (size_t i = 0; i + 480 <= bad.size(); i += 480) {
        float* ch[1] = {&bad[i]};
        fx->process(ch, 1, 480);
    }
    fx->requestReset();
    const std::vector<float> y = through(*fx, speech(kMan, 4.0));
    CHECK(allFinite(y));
    CHECK(measure(y, 2.0, 4.0).hz == doctest::Approx(212.0).epsilon(0.08));
}

TEST_CASE("girl voice: ready to pick, first in the chain with other voices") {
    const auto presets = factoryChainPresets();
    const auto it = std::find_if(presets.begin(), presets.end(), [](const ChainPreset& p) { return p.name == "Girl Voice"; });
    REQUIRE(it != presets.end());
    CHECK(it->category == "Voice changer");
    CHECK(voiceStage(it->chain) == 0); // before voices that change the sound or add space
    std::vector<std::shared_ptr<Effect>> chain;
    int late = 0;
    std::vector<float> x = speech(kDeepMan, 5.0);
    for (const auto& fx : it->chain) {
        auto e = effectFromJson(fx, nullptr);
        REQUIRE(e);
        e->prepare(kSr, 480);
        x = through(*e, x);
        late += e->latencySamples();
    }
    CHECK(late < 1300); // under 28 ms, its limiter included
    CHECK(measure(x, 3.0, 5.0).hz == doctest::Approx(212.0).epsilon(0.05));
    CHECK(peak(x) <= 1.0f);
}
