#include "dsp/VoiceColour.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace echo {

namespace {

constexpr int kBands = VoiceColour::kBands;
constexpr double kMiddle[kBands] = {220.0, 400.0, 700.0, 1200.0, 2000.0, 3200.0, 4800.0, 7000.0};
constexpr double kEdge[kBands + 1] = {150.0, 300.0, 529.0, 917.0, 1549.0, 2530.0, 3919.0, 5797.0, 8000.0};
// What voices have on average in sounds with a pitch, dB per Hz against the
// 2nd to the 4th band: 40 people reading, 200 trained voices, Windows' voices.
constexpr float kTypical[kBands] = {12.0f, 9.4f, -0.3f, -9.1f, -12.6f, -18.9f, -26.3f, -36.6f};
constexpr float kFine = 3.0f;                         // dB: people differ this much, and it is theirs to keep
constexpr float kMostLess = -15.0f;                   // dB, what the filters may do
constexpr float kMostMore[kBands] = {10.0f, 6.0f, 6.0f, 6.0f, 6.0f, 6.0f, 6.0f, 6.0f};
constexpr float kPrior = 2.0f, kLong = 90.0f;         // s of voice

BiquadCoeffs design(int b, double sr, double dB) {
    return b == 0 ? designBiquad(FilterType::LowShelf, sr, 290.0, 0.8, dB)
         : b == kBands - 1 ? designBiquad(FilterType::HighShelf, sr, 5900.0, 0.8, dB)
                           : designBiquad(FilterType::Peak, sr, kMiddle[b], 1.5, dB);
}

} // namespace

void VoiceColour::prepare(double sampleRate) {
    sr_ = sampleRate;
    for (size_ = 256; size_ < 0.0205 * sampleRate; size_ *= 2) {}
    fft_.prepare(size_);
    ring_.assign(static_cast<size_t>(size_), 0.0f);
    window_.assign(static_cast<size_t>(size_), 0.0f);
    frame_.assign(static_cast<size_t>(size_), 0.0f);
    bins_.assign(static_cast<size_t>(size_) + 2, 0.0f);
    makeHann(window_.data(), size_);
    for (int b = 0; b <= kBands; ++b) {
        from_[b] = std::min(size_ / 2, static_cast<int>(std::ceil(kEdge[b] * size_ / sampleRate)));
    }
    used_ = kBands;
    while (used_ > 4 && kMiddle[used_ - 1] > 0.45 * sampleRate) --used_;
    // Each filter reaches into its neighbours: how much, and the way back
    // (Gauss-Jordan; the largest are on the diagonal).
    double reach[kBands][kBands];
    for (int i = 0; i < kBands; ++i)
        for (int j = 0; j < kBands; ++j) {
            reach[i][j] = i < used_ && j < used_ ? biquadMagnitudeDb(design(j, sampleRate, 6.0), kMiddle[i], sampleRate) / 6.0 : i == j ? 1.0 : 0.0;
            undo_[i][j] = i == j ? 1.0 : 0.0;
        }
    for (int k = 0; k < kBands; ++k) {
        const double by = 1.0 / reach[k][k];
        for (int j = 0; j < kBands; ++j) {
            reach[k][j] *= by;
            undo_[k][j] *= by;
        }
        for (int i = 0; i < kBands; ++i) {
            if (i == k) continue;
            const double times = reach[i][k];
            for (int j = 0; j < kBands; ++j) {
                reach[i][j] -= times * reach[k][j];
                undo_[i][j] -= times * undo_[k][j];
            }
        }
    }
    reset();
}

void VoiceColour::reset() {
    std::fill(ring_.begin(), ring_.end(), 0.0f);
    at_ = 0;
    for (auto& c : filter_)
        for (auto& f : c) f.reset();
    aim();
    now_ = goal_;
    set();
}

void VoiceColour::forget() { know(Bands{}, 0.0f); }

void VoiceColour::know(const Bands& more, float seconds) {
    for (int b = 0; b < kBands; ++b) prior_[b] = std::clamp(more[b], -60.0f, 40.0f);
    priorSeconds_ = std::clamp(seconds, kPrior, 20.0f);
    mean_ = {};
    heard_ = 0.0f;
    known_ = prior_;
    aim();
    now_ = goal_;
    set();
}

void VoiceColour::push(const float* x, int n) {
    for (int done = 0; done < n;) {
        const int part = std::min(n - done, size_ - at_);
        std::copy(x + done, x + done + part, ring_.begin() + at_);
        done += part;
        at_ = (at_ + part) % size_;
    }
}

void VoiceColour::learn(float seconds) {
    const int older = size_ - at_;
    for (int i = 0; i < older; ++i) frame_[i] = ring_[at_ + i] * window_[i];
    for (int i = older; i < size_; ++i) frame_[i] = ring_[i - older] * window_[i];
    fft_.forward(frame_.data(), bins_.data());
    double dB[kBands] = {}, low = 0.0;
    for (int b = 0; b < used_; ++b) {
        double power = 0.0;
        for (int i = from_[b]; i < from_[b + 1]; ++i) power += static_cast<double>(bins_[2 * i]) * bins_[2 * i] + static_cast<double>(bins_[2 * i + 1]) * bins_[2 * i + 1];
        dB[b] = 10.0 * std::log10(power / std::max(1, from_[b + 1] - from_[b]) + 1e-12);
        if (b > 0 && b < 4) low += dB[b] / 3.0;
    }
    if (!(std::fabs(low) < 200.0)) return; // (not a number)
    heard_ = std::min(heard_ + seconds, kLong);
    for (int b = 0; b < used_; ++b) {
        mean_[b] += seconds / heard_ * (std::max(dB[b] - low - kTypical[b], -60.0) - mean_[b]);
        known_[b] = prior_[b] + (static_cast<float>(mean_[b]) - prior_[b]) * heard_ / (priorSeconds_ + heard_);
    }
    aim();
}

// What the filters should do about it.
void VoiceColour::aim() {
    double want[kBands] = {};
    for (int b = 0; b < used_; ++b) {
        // (Where a microphone hears nothing at all there is only noise to raise.)
        const float less = -known_[b], beyond = std::copysign(std::max(std::fabs(less) - kFine, 0.0f), less);
        want[b] = less > 0.0f ? std::min(beyond, kMostMore[b]) * std::clamp((30.0f - less) / 15.0f, 0.0f, 1.0f) : std::max(beyond, kMostLess);
    }
    for (int b = 0; b < kBands; ++b) {
        double g = 0.0;
        for (int k = 0; k < used_; ++k) g += undo_[b][k] * want[k];
        goal_[b] = static_cast<float>(std::clamp(g, -20.0, 12.0));
    }
}

void VoiceColour::glide(float share) {
    float off = 0.0f;
    for (int b = 0; b < used_; ++b) {
        now_[b] += share * (goal_[b] - now_[b]);
        off = std::max(off, std::fabs(now_[b] - made_[b]));
    }
    if (off > 0.02f) set();
}

void VoiceColour::set() {
    made_ = now_;
    for (int b = 0; b < used_; ++b) filter_[0][b].c = filter_[1][b].c = design(b, sr_, made_[b]);
}

void VoiceColour::process(float* const* ch, int numCh, int n) {
    for (int c = 0; c < std::min(numCh, 2); ++c)
        for (int b = 0; b < used_; ++b) filter_[c][b].process(ch[c], n);
}

} // namespace echo
