#include "dsp/VoiceTraits.h"

#include <algorithm>
#include <cmath>

namespace echo {

namespace {

constexpr double kFrame = 0.05, kEvery = 0.0105; // s
constexpr float kPerOctave = 96.0f;
constexpr float kSound = 35300.0f; // cm/s, in warm moist air
constexpr float kPitchHalfLife = 45.0f, kFormantHalfLife = 90.0f; // s of voiced speech

} // namespace

void VoiceTraits::Tally::clear() {
    std::fill(std::begin(share), std::end(share), 0.0f);
    weight = 1.0f;
    total = seconds = 0.0f;
}

void VoiceTraits::Tally::add(float v, float time, float halfLife) {
    // The newest counts more, which is the same as the old counting less.
    const int i = std::clamp(static_cast<int>(std::lround(kPerOctave * std::log2(v / lowest))), 0, kSize - 1);
    weight *= std::exp2(time / halfLife);
    share[i] += weight * time;
    total += weight * time;
    seconds += time;
    if (weight > 1e6f) {
        for (float& s : share) s /= weight;
        total /= weight;
        weight = 1.0f;
    }
}

float VoiceTraits::Tally::at(float part) const {
    float left = part * total;
    for (int i = 0; i < kSize; ++i) {
        if (left < share[i]) return lowest * std::exp2((static_cast<float>(i) - 0.5f + left / share[i]) / kPerOctave);
        left -= share[i];
    }
    return lowest;
}

float VoiceTraits::usualTract(float hz) { return std::clamp(18.0f - 3.1f * std::log2(hz / 90.0f), 13.5f, 18.5f); }

void VoiceTraits::prepare(double sampleRate) {
    sr_ = sampleRate;
    every_ = std::max(1, static_cast<int>(std::lround(sampleRate / 11500.0)));
    rate_ = sampleRate / every_;
    size_ = static_cast<int>(kFrame * rate_);
    order_ = std::clamp(static_cast<int>(std::lround(rate_ / 1000.0)), 8, kMostPoles);
    for (int s = 0; s < 4; ++s) lowpass_[s].set(designBiquad(FilterType::LowPass, sampleRate, 0.45 * rate_, butterworthQ(8, s)));
    tilt_ = static_cast<float>(std::exp(-2.0 * kPiD * 50.0 / rate_));
    for (auto* v : {&ring_, &window_, &f_, &b_}) v->assign(static_cast<size_t>(size_), 0.0f);
    for (int i = 0; i < size_; ++i) window_[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPiD * (i + 0.5) / size_));
    for (auto& f : formant_) f.lowest = 500.0f;
    reset();
}

void VoiceTraits::reset() {
    for (auto& f : lowpass_) f.reset();
    std::fill(ring_.begin(), ring_.end(), 0.0f);
    phase_ = at_ = 0;
    loud_ = due_ = formantsDue_ = 0.0;
    voiced_ = 0.0f;
    solved_ = false;
}

void VoiceTraits::forget() {
    pitch_.clear();
    for (auto& f : formant_) f.clear();
    prior_ = known_ = Known{};
    priorSeconds_ = 0.0f;
}

void VoiceTraits::know(const Known& k) {
    forget();
    prior_.hz = std::clamp(k.hz, 60.0f, 500.0f);
    prior_.spread = std::clamp(k.spread, 0.5f, 8.0f);
    prior_.tract = std::clamp(k.tract, 12.0f, 20.5f);
    prior_.seconds = std::max(k.seconds, 0.0f);
    priorSeconds_ = std::min(prior_.seconds, 20.0f);
    known_ = prior_;
}

void VoiceTraits::push(const float* x, int n) {
    for (int i = 0; i < n; ++i) {
        float v = x[i];
        if (every_ > 1)
            for (auto& f : lowpass_) v = f.process(v);
        if (++phase_ < every_) continue;
        phase_ = 0;
        ring_[at_] = v;
        if (++at_ == size_) at_ = 0;
    }
}

float VoiceTraits::hear(float hz, float seconds) {
    if (!(hz > 0.0f)) {
        voiced_ = 0.0f;
        return 0.0f;
    }
    voiced_ += seconds;
    due_ += seconds;
    if (due_ < kEvery) return 0.0f;
    const float passed = static_cast<float>(due_);
    due_ = 0.0;
    // Only the louder part of speech, not what is left of someone further away.
    double e = 0.0;
    for (float v : ring_) e += static_cast<double>(v) * v;
    if (!(e < 1e6)) return 0.0f;
    loud_ = std::max(e, loud_ * std::exp(-passed / 8.0));
    if (e < 0.03 * loud_ || e < 1e-7 * size_ || voiced_ < 0.03f) return 0.0f;
    pitch_.add(hz, passed, kPitchHalfLife);
    known_.seconds += passed;
    // (The formants less often once they are known.)
    const double often = known_.seconds < 10.0f ? kEvery : 4.0 * kEvery;
    formantsDue_ += passed;
    if (e > 0.1 * loud_ && voiced_ > 0.045f && formantsDue_ >= often) {
        findFormants(static_cast<float>(often));
        formantsDue_ = 0.0;
    }

    // What was known before counts as so many seconds of speech, a typical
    // speaker as very little.
    const auto blend = [](float was, float now, float seconds, float seen) { return was + (now - was) * seen / (seconds + seen); };
    const float middle = pitch_.at(0.5f), spread = 6.0f * std::log2(pitch_.at(0.84f) / pitch_.at(0.16f));
    known_.hz = prior_.hz * std::exp2(blend(0.0f, std::log2(middle / prior_.hz), std::max(priorSeconds_, 0.05f), pitch_.seconds));
    known_.spread = std::max(0.5f, blend(prior_.spread, spread, std::max(priorSeconds_, 6.0f), pitch_.seconds));
    known_.tract = priorSeconds_ > 0.0f ? prior_.tract : usualTract(known_.hz);
    if (formant_[2].seconds > 0.08f) {
        // A tube closed at one end sounds at odd multiples of c / 4 L.
        float cm = 0.0f;
        for (int i = 0; i < 3; ++i) cm += static_cast<float>(2 * i + 3) * kSound / (12.0f * formant_[i].at(0.5f));
        known_.tract = blend(known_.tract, std::clamp(cm, 12.0f, 20.5f), std::max(priorSeconds_, 2.5f), formant_[0].seconds);
    }
    return passed;
}

void VoiceTraits::findFormants(float time) {
    // Linear prediction (Burg) of the last 50 ms, then the poles that are
    // resonances.
    float before = ring_[at_];
    for (int i = 0; i < size_; ++i) {
        const float v = ring_[at_ + i < size_ ? at_ + i : at_ + i - size_];
        f_[i] = b_[i] = (v - tilt_ * before) * window_[i];
        before = v;
    }
    double a[kMostPoles + 1] = {1.0};
    for (int m = 0; m < order_; ++m) {
        float fb = 0.0f, ee = 1e-12f;
        const int n = size_ - m - 1;
        float *f = f_.data() + m + 1, *b = b_.data();
        for (int i = 0; i < n; ++i) fb += f[i] * b[i];
        for (int i = 0; i < n; ++i) ee += f[i] * f[i] + b[i] * b[i];
        const float k = -2.0f * fb / ee;
        double next[kMostPoles + 1];
        for (int i = 0; i <= m + 1; ++i) next[i] = (i <= m ? a[i] : 0.0) + (i > 0 ? k * a[m + 1 - i] : 0.0);
        std::copy(next, next + m + 2, a);
        for (int i = 0; i < n; ++i) {
            const float x = f[i], y = b[i];
            f[i] = x + k * y;
            b[i] = y + k * x;
        }
    }
    // All roots at once (Durand-Kerner), from where they were last time.
    if (!solved_)
        for (int i = 0; i < order_; ++i) root_[i] = std::polar(0.9, 2.0 * kPiD * (i + 0.25) / order_);
    solved_ = false;
    for (int turn = 0; turn < 60 && !solved_; ++turn) {
        double most = 0.0;
        for (int i = 0; i < order_; ++i) {
            std::complex<double> p = a[0], q = 1.0;
            for (int k = 1; k <= order_; ++k) p = p * root_[i] + a[k];
            for (int k = 0; k < order_; ++k)
                if (k != i) q *= root_[i] - root_[k];
            if (std::norm(q) < 1e-40) q = 1e-20;
            const std::complex<double> step = p / q;
            if (!(std::norm(step) < 1e8)) return; // lost: from the start next time
            root_[i] -= step;
            most = std::max(most, std::norm(step));
        }
        solved_ = most < 1e-12;
    }
    if (!solved_) return;
    float found[kMostPoles];
    int n = 0;
    for (int i = 0; i < order_; ++i) {
        if (root_[i].imag() <= 0.0) continue;
        const double hz = std::arg(root_[i]) * rate_ / (2.0 * kPiD), wide = -std::log(std::abs(root_[i])) * rate_ / kPiD;
        if (hz > 90.0 && hz < std::min(5450.0, 0.5 * rate_ - 50.0) && wide < 700.0) found[n++] = static_cast<float>(hz);
    }
    std::sort(found, found + n);
    for (int i = 1; i < std::min(n, 4); ++i) formant_[i - 1].add(found[i], time, kFormantHalfLife); // the 2nd to the 4th
}

} // namespace echo
