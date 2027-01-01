// The quick "Girl Voice": whoever speaks comes out as one and the same young
// woman, live, on the processor alone. (ai/GirlVoiceEffect.cpp has it and the
// realistic one.)
//
// A plain pitch shifter moves a voice by a fixed step: a deep voice stays deep
// and a high one goes too high. This effect learns the speaker first
// (VoiceTraits, a few seconds, then remembered) and moves each of the things
// that tell women's voices from men's to where a young woman has them:
//   the pitch            its middle, and how far it goes up and down
//   the formants         from the speaker's vocal tract to one of her size
//   the first harmonic   clearly louder than the second
//   the top              softer: a man's voice falls off more slowly upwards
//   roughness and breath an even voice with her share of breath (VoiceShifter)
// The words, their timing and melody stay the speaker's. What the microphone
// adds or lacks is evened out first (VoiceColour). 21 ms late.
//
// Where the values come from: docs/ARCHITECTURE.md, section 14.
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "dsp/Biquad.h"
#include "dsp/VoiceColour.h"
#include "dsp/VoiceShifter.h"
#include "dsp/VoiceTraits.h"
#include "dsp/effects/EffectUtil.h"
#include "dsp/effects/GirlVoice.h"

namespace echo {

namespace {

const ParamInfo kGirlParams[] = {
    {"pitch", "Pitch", -8.0f, 8.0f, 0.0f, "st", ParamScale::Linear, nullptr,
     "Higher or lower. At 0 the middle of your voice becomes that of a young woman's, however high or low you speak."},
    {"lively", "Expression", 0.0f, 200.0f, 100.0f, "%", ParamScale::Linear, nullptr,
     "How far the pitch goes up and down as you speak. 0% = monotone, 100% = as lively as women usually speak."},
    {"size", "Tone", -2.0f, 2.0f, 0.0f, "", ParamScale::Linear, nullptr,
     "A darker, larger-sounding voice or a brighter, smaller-sounding one."},
    {"breath", "Breath", 0.0f, 200.0f, 100.0f, "%", ParamScale::Linear, nullptr, "How breathy the voice is."},
};
ECHO_EFFECT_INFO(kGirlInfo, "girl_voice_quick", "Quick Girl Voice", "Voice",
                 "Turns any voice into a young woman's: learns how you speak in a few seconds and adapts to it.", kGirlParams, false);

constexpr float kPitchHz = 212.0f; // women speak at 199 Hz on average, girls of 15 to 18 at 219 to 235
constexpr float kSpread = 3.0f;    // semitones, half of what two thirds of the speech covers
constexpr float kTract = 14.4f;    // cm, women's average
constexpr float kFirst = 3.5f;     // dB, how much louder the first harmonic is than the second
constexpr float kFirstQ = 1.2f, kFirstLeft = 0.75f; // the filter that raises it, and how much of that the second doesn't get
constexpr float kTop = -32.5f;     // dB, 5 to 7.5 kHz against 0.3 to 1.5 in sounds with a pitch
constexpr float kFor = 4.0f;       // s of voice that averages cover

class QuickGirlVoice final : public Effect {
public:
    QuickGirlVoice() : Effect(kGirlInfo) { keep(Learned{}); }

    int latencySamples() const override { return voice_.latency(); }
    const char* visLabel(int s) const override {
        static const char* const names[kVisSlots] = {"Your pitch (Hz)", "New pitch (Hz)", "Your middle pitch (Hz)", "Your voice heard (s)"};
        return s >= 0 && s < kVisSlots ? names[s] : nullptr;
    }

    // What was learned about the speaker, so the next start needs no learning.
    std::string saveState() const override {
        Learned l;
        for (size_t i = 0; i < l.size(); ++i) l[i] = kept_[i].load(std::memory_order_relaxed);
        if (!(l[Seconds] > 0.0f)) return {};
        char text[224];
        int n = std::snprintf(text, sizeof(text), "%.1f|%.2f|%.2f|%.0f|%.1f|%.3f|%.1f", l[Hz], l[Spread], l[Tract], l[Seconds], l[Tilt], l[Level], l[Top]);
        for (int b = 0; b < VoiceColour::kBands; ++b) n += std::snprintf(text + n, sizeof(text) - static_cast<size_t>(n), "|%.1f", l[static_cast<size_t>(Colour + b)]);
        return text;
    }
    void loadState(const std::string& state) override {
        Learned l = {}, unknown = {};
        const char* at = state.c_str();
        bool good = true;
        for (float& v : l) {
            char* end = nullptr;
            v = std::strtof(at, &end);
            good = good && end != at && std::isfinite(v);
            at = *end == '|' ? end + 1 : end;
        }
        if (!good) l = unknown; // starts learning afresh
        for (size_t i = 0; i < l.size(); ++i) given_[i].store(l[i], std::memory_order_relaxed);
        keep(l);
        isGiven_.store(true, std::memory_order_release);
    }

protected:
    void onPrepare() override {
        voice_.prepare(sr_, true);
        traits_.prepare(sr_);
        colour_.prepare(sr_);
        step_ = std::max(16, static_cast<int>(std::lround(sr_ / 750.0)));
        pole_ = static_cast<float>(1.0 - std::exp(-1.0 / (0.006 * sr_)));
        // (The top is far softer than the rest: it needs a steep filter.)
        middle_[0].set(designBiquad(FilterType::HighPass, sr_, 300.0, 0.7071));
        middle_[1].set(designBiquad(FilterType::LowPass, sr_, 1500.0, 0.7071));
        for (int s = 0; s < 2; ++s) high_[s].set(designBiquad(FilterType::HighPass, sr_, 5000.0, butterworthQ(4, s)));
        high_[2].set(designBiquad(FilterType::LowPass, sr_, 7500.0, 0.7071));
        take();
        onReset();
    }
    void onReset() override {
        voice_.reset();
        traits_.reset();
        colour_.reset();
        for (auto& f : first_) f.reset();
        for (auto& c : low_)
            for (auto& f : c) f.reset();
        for (auto& f : middle_) f.reset();
        for (auto& f : high_) f.reset();
        middlePower_ = highPower_ = 0.0f;
        for (auto& h : harmonic_) h = {};
        turnRe_ = 1.0f;
        turnIm_ = 0.0f;
        madeHz_ = target();
        filled_ = 0;
        in_ = out_ = 0.0;
        set();
    }

    void processImpl(float* const* ch, int numCh, int n) override {
        if (isGiven_.exchange(false, std::memory_order_acquire)) take();
        float mono[256];
        const auto middle = [&](float* const* x, int part) -> const float* {
            if (numCh < 2) return x[0];
            for (int i = 0; i < part; ++i) mono[i] = 0.5f * (x[0][i] + x[1][i]);
            return mono;
        };
        for (int done = 0; done < n;) {
            const int part = std::min({n - done, step_ - filled_, 256});
            float* x[2] = {ch[0] + done, numCh > 1 ? ch[1] + done : nullptr};
            for (int c = 0; c < numCh; ++c) // (one bad sample would spoil what is learned)
                for (int i = 0; i < part; ++i) x[c][i] = std::fabs(x[c][i]) < 100.0f ? x[c][i] : 0.0f;
            const float* one = middle(x, part);
            float power = 0.0f;
            for (int i = 0; i < part; ++i) power += one[i] * one[i];
            in_ += power;
            colour_.push(one, part);
            colour_.process(x, numCh, part);
            traits_.push(middle(x, part), part);
            voice_.process(x, numCh, part);
            listenToHarmonics(x[0], part);
            for (int i = 0; i < part; ++i) {
                const float m = middle_[1].process(middle_[0].process(x[0][i])), h = high_[2].process(high_[1].process(high_[0].process(x[0][i])));
                middlePower_ += pole_ * (m * m - middlePower_);
                highPower_ += pole_ * (h * h - highPower_);
            }
            const float from = gain_ + (nextGain_ - gain_) * static_cast<float>(filled_) / static_cast<float>(step_);
            const float by = (nextGain_ - gain_) / static_cast<float>(step_);
            for (int c = 0; c < numCh; ++c)
                for (int i = 0; i < part; ++i) {
                    const float y = low_[c][1].process(low_[c][0].process(first_[c].process(x[c][i])));
                    if (c == 0) out_ += static_cast<double>(y) * y;
                    x[c][i] = y * (from + by * static_cast<float>(i));
                }
            filled_ += part;
            done += part;
            if (filled_ == step_) {
                filled_ = 0;
                gain_ = nextGain_;
                adapt();
            }
        }
    }

private:
    enum { Hz, Spread, Tract, Seconds, Tilt, Level, Top, Colour, kLearned = Colour + VoiceColour::kBands };
    using Learned = std::array<float, kLearned>;
    struct Harmonic {
        float re[2] = {}, im[2] = {}; // two one-pole stages
        float power() const { return re[1] * re[1] + im[1] * im[1]; }
    };

    float target() const { return kPitchHz * std::exp2(p(0) / 12.0f); }

    void keep(const Learned& l) {
        for (size_t i = 0; i < l.size(); ++i) kept_[i].store(l[i], std::memory_order_relaxed);
    }
    // Starts from what was learned before, if anything.
    void take() {
        const auto given = [&](int i) { return given_[static_cast<size_t>(i)].load(std::memory_order_relaxed); };
        const bool any = given(Seconds) > 0.0f;
        VoiceColour::Bands more;
        for (int b = 0; b < VoiceColour::kBands; ++b) more[static_cast<size_t>(b)] = given(Colour + b);
        if (any) {
            traits_.know({given(Hz), given(Spread), given(Tract), given(Seconds)});
            colour_.know(more, given(Seconds));
        } else {
            traits_.forget();
            colour_.forget();
        }
        tilt_ = any ? std::clamp(given(Tilt), -20.0f, 20.0f) : 0.0f;
        level_ = any ? std::clamp(given(Level), 0.4f, 2.5f) : 0.0f;
        top_ = any ? std::clamp(given(Top), kSoftest, 0.0f) : 0.0f;
        gain_ = nextGain_ = any ? level_ : 1.0f;
        tiltFor_ = any ? kFor : 0.0f;
        inFor_ = outFor_ = 0.0f;
        inPower_ = outPower_ = 0.0;
        const VoiceTraits::Known& k = traits_.known();
        own_ = k.hz;
        spread_ = k.spread;
        tract_ = k.tract;
        set();
    }

    // How loud the new voice's first and second harmonic are.
    void listenToHarmonics(const float* x, int n) {
        const float angle = static_cast<float>(-2.0 * kPiD * madeHz_ / sr_), c = std::cos(angle), s = std::sin(angle);
        float re = turnRe_, im = turnIm_;
        for (int i = 0; i < n; ++i) {
            const float next = re * c - im * s;
            im = re * s + im * c;
            re = next;
            const float atRe[2] = {re, re * re - im * im}, atIm[2] = {im, 2.0f * re * im};
            for (int h = 0; h < 2; ++h) {
                Harmonic& z = harmonic_[h];
                z.re[0] += pole_ * (x[i] * atRe[h] - z.re[0]);
                z.im[0] += pole_ * (x[i] * atIm[h] - z.im[0]);
                z.re[1] += pole_ * (z.re[0] - z.re[1]);
                z.im[1] += pole_ * (z.im[0] - z.im[1]);
            }
        }
        const float size = std::sqrt(re * re + im * im);
        turnRe_ = re / size;
        turnIm_ = im / size;
    }

    // Every 1.3 ms: what this bit of speech says about the speaker.
    void adapt() {
        const float dt = static_cast<float>(step_ / sr_), heard = voice_.heardHz(), made = voice_.madeHz();
        colourDue_ += traits_.hear(heard, dt);
        const VoiceTraits::Known& k = traits_.known();
        if (colourDue_ > (k.seconds < 10.0f ? 0.0f : 0.04f)) { // (less often once it is known)
            colour_.learn(colourDue_);
            colourDue_ = 0.0f;
        }
        // Quickly while the voice is new, later too slowly to be noticed.
        const float glide = 1.0f - std::exp(-dt / (k.seconds < 1.0f ? 0.1f : k.seconds < 5.0f ? 0.5f : 3.0f));
        own_ = glideLog(own_, k.hz, glide);
        spread_ = glideLinear(spread_, k.spread, glide);
        tract_ = glideLinear(tract_, k.tract, glide);
        colour_.glide(glide);

        const auto average = [&](double& mean, float& seconds, double now) {
            seconds = std::min(seconds + dt, kFor);
            mean += dt / std::min(seconds + 0.3f, kFor) * (now - mean);
        };
        if (heard > 0.0f) average(inPower_, inFor_, in_);
        if (made > 0.0f) {
            average(outPower_, outFor_, out_);
            madeHz_ += 0.085f * (made - madeHz_);
            const float one = harmonic_[0].power(), two = harmonic_[1].power();
            if (one + two > 1e-8f) {
                double tilt = tilt_;
                average(tilt, tiltFor_, 10.0f * std::log10((one + 1e-12f) / (two + 1e-12f)));
                tilt_ = static_cast<float>(tilt);
            }
            if (middlePower_ > 1e-8f) {
                // A little further down as long as the top is too loud, and back
                // (up to 6 dB count: a "z" says little about a voice).
                const float off = kTop - 10.0f * std::log10((highPower_ + 1e-12f) / middlePower_);
                top_ = std::clamp(top_ + dt / (k.seconds < 5.0f ? 1.0f : kFor) * std::clamp(off, -6.0f, 6.0f), kSoftest, 0.0f);
            }
        }
        in_ = out_ = 0.0;
        // As loud as the speaker (what was learned before counts until as much
        // was heard again).
        if (outFor_ > 0.5f && outPower_ > 0.0) {
            const float now = std::clamp(static_cast<float>(std::sqrt(inPower_ / outPower_)), 0.4f, 2.5f);
            nextGain_ = level_ > 0.0f ? level_ + (now - level_) * outFor_ / kFor : now;
        }
        set();

        vis[0].store(heard, std::memory_order_relaxed);
        vis[1].store(made, std::memory_order_relaxed);
        vis[2].store(k.hz, std::memory_order_relaxed);
        vis[3].store(k.seconds, std::memory_order_relaxed);
        // Kept for the next start; only when there is news, as every change is
        // saved to disk.
        const auto kept = [&](int i) { return kept_[static_cast<size_t>(i)].load(std::memory_order_relaxed); };
        const float seconds = std::min(k.seconds, 20.0f);
        if (seconds < 2.0f) return;
        const VoiceColour::Bands& more = colour_.known();
        bool news = seconds > 1.5f * kept(Seconds) || std::fabs(std::log2(k.hz / kept(Hz))) > 0.02f || std::fabs(k.spread - kept(Spread)) > 0.2f ||
                    std::fabs(k.tract - kept(Tract)) > 0.15f || std::fabs(tilt_ - kept(Tilt)) > 0.6f || std::fabs(nextGain_ - kept(Level)) > 0.06f ||
                    std::fabs(top_ - kept(Top)) > 1.5f;
        for (int b = 0; b < VoiceColour::kBands; ++b) news = news || std::fabs(more[static_cast<size_t>(b)] - kept(Colour + b)) > 1.5f;
        if (!news) return;
        Learned l = {k.hz, k.spread, k.tract, seconds, tilt_, nextGain_, top_};
        std::copy(more.begin(), more.end(), l.begin() + Colour);
        keep(l);
    }

    // The new voice, from what is known of the speaker and the sliders.
    void set() {
        const float hz = target();
        voice_.setPitchMap(hz, own_, std::clamp(kSpread / spread_, 0.8f, 1.5f) * p(1) * 0.01f);
        voice_.setFormantRatio(std::clamp(tract_ / kTract, 0.85f, 1.4f) * std::exp2(p(2) / 12.0f));
        voice_.setBreath(p(3) * 0.01f);
        voice_.setTop(top_);
        const float boost = std::clamp((kFirst - tilt_) / kFirstLeft, -3.0f, 9.0f);
        first_[0].set(designBiquad(FilterType::Peak, sr_, madeHz_, kFirstQ, boost));
        first_[1].set(first_[0].c);
        if (hz != lowFor_) { // nothing of a deep voice is left below the new one
            lowFor_ = hz;
            for (int s = 0; s < 2; ++s)
                for (auto& c : low_) c[s].set(designBiquad(FilterType::HighPass, sr_, 0.6 * hz, butterworthQ(4, s)));
        }
    }

    VoiceShifter voice_;
    VoiceTraits traits_;
    VoiceColour colour_;
    float colourDue_ = 0.0f; // s of speech it has not looked at yet
    int step_ = 64, filled_ = 0;
    float own_ = 120.0f, spread_ = 3.0f, tract_ = 17.0f; // the speaker's, as used now

    Biquad first_[2], low_[2][2];
    float lowFor_ = 0.0f;
    float pole_ = 0.0f, madeHz_ = kPitchHz;
    float turnRe_ = 1.0f, turnIm_ = 0.0f;
    Harmonic harmonic_[2];
    float tilt_ = 0.0f, tiltFor_ = 0.0f;      // dB, first over second harmonic before the filter
    Biquad middle_[2], high_[3];              // 0.3 to 1.5 and 5 to 7.5 kHz,
    float middlePower_ = 0.0f, highPower_ = 0.0f;
    float top_ = 0.0f;                        // and what the top gets for it, dB
    static constexpr float kSoftest = -6.0f; // (women's tops are softer still, but then a "d" after a vowel is taken for a "t")

    double in_ = 0.0, out_ = 0.0, inPower_ = 0.0, outPower_ = 0.0;
    float inFor_ = 0.0f, outFor_ = 0.0f, gain_ = 1.0f, nextGain_ = 1.0f;
    float level_ = 0.0f; // the gain learned before, 0 = none

    std::array<std::atomic<float>, kLearned> kept_, given_ = {}; // for saveState(); from loadState()
    std::atomic<bool> isGiven_{false};
};

} // namespace

std::unique_ptr<Effect> makeQuickGirlVoice() { return std::make_unique<QuickGirlVoice>(); }

} // namespace echo
