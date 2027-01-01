#include "ai/SpeechMel.h"

#include <algorithm>
#include <cmath>

namespace echo::ai {

namespace {
// Slaney's mel scale: even up to 1 kHz, logarithmic above.
constexpr double kKnee = 1000.0, kStep = 200.0 / 3.0;
const double kGrowth = std::log(6.4) / 27.0;
double toMel(double hz) { return hz < kKnee ? hz / kStep : kKnee / kStep + std::log(hz / kKnee) / kGrowth; }
double toHz(double mel) { return mel < kKnee / kStep ? mel * kStep : kKnee * std::exp(kGrowth * (mel - kKnee / kStep)); }
} // namespace

void SpeechMel::prepare(int frames) {
    constexpr int kBins = kWindow / 2 + 1;
    constexpr double kRate = 16000.0;
    frames_ = frames;
    fft_.prepare(kWindow);
    window_.resize(kWindow);
    makeHann(window_.data(), kWindow);
    // Triangles of equal area, evenly spaced in mel.
    bands_.assign(kBands, {});
    const double top = toMel(kRate / 2.0);
    for (int b = 0; b < kBands; ++b) {
        const double low = toHz(top * b / (kBands + 1)), mid = toHz(top * (b + 1) / (kBands + 1)), high = toHz(top * (b + 2) / (kBands + 1));
        Band& band = bands_[static_cast<size_t>(b)];
        for (int k = 0; k < kBins; ++k) {
            const double hz = kRate * k / kWindow, w = std::min((hz - low) / (mid - low), (high - hz) / (high - mid));
            if (w <= 0.0) continue;
            if (band.weight.empty()) band.first = k;
            band.weight.resize(static_cast<size_t>(k - band.first) + 1, 0.0f);
            band.weight.back() = static_cast<float>(w * 2.0 / (high - low));
        }
    }
    x_.assign(static_cast<size_t>(frames) * kHop, 0.0f);
    log_.assign(static_cast<size_t>(frames) * kBands, -10.0f);
    in_.resize(kWindow);
    spectrum_.resize(static_cast<size_t>(kWindow) + 2);
    power_.resize(kBins);
}

void SpeechMel::frame(int k) {
    // Centred on sample k * kHop; what lies beyond either end is mirrored.
    const int n = static_cast<int>(x_.size()), from = k * kHop - kWindow / 2;
    for (int i = 0; i < kWindow; ++i) {
        int at = from + i;
        if (at < 0) at = -at;
        if (at >= n) at = 2 * (n - 1) - at;
        in_[static_cast<size_t>(i)] = x_[static_cast<size_t>(std::clamp(at, 0, n - 1))] * window_[static_cast<size_t>(i)];
    }
    fft_.forward(in_.data(), spectrum_.data());
    for (size_t b = 0; b < power_.size(); ++b) power_[b] = spectrum_[2 * b] * spectrum_[2 * b] + spectrum_[2 * b + 1] * spectrum_[2 * b + 1];
    float* out = &log_[static_cast<size_t>(k) * kBands];
    for (const Band& band : bands_) {
        float sum = 0.0f;
        for (size_t w = 0; w < band.weight.size(); ++w) sum += band.weight[w] * power_[static_cast<size_t>(band.first) + w];
        *out++ = std::log10(std::max(sum, 1e-10f));
    }
}

void SpeechMel::set(const float* x) {
    std::copy_n(x, x_.size(), x_.begin());
    for (int k = 0; k < frames_; ++k) frame(k);
}

void SpeechMel::push(const float* x, int n) {
    const int moved = std::min(n / kHop, frames_);
    std::copy(x_.begin() + moved * kHop, x_.end(), x_.begin());
    std::copy_n(x + n - moved * kHop, moved * kHop, x_.end() - moved * kHop);
    std::copy(log_.begin() + static_cast<long>(moved) * kBands, log_.end(), log_.begin());
    renew(moved * kHop);
}

void SpeechMel::replaceEnd(const float* x, int n) {
    const int last = std::min(n, static_cast<int>(x_.size()));
    std::copy_n(x + n - last, last, x_.end() - last);
    renew(last);
}

void SpeechMel::renew(int samples) {
    // (The last frame before them reaches beyond their start.)
    for (int k = std::max(0, frames_ - (samples + kWindow / 2 + kHop - 1) / kHop); k < frames_; ++k) frame(k);
}

void SpeechMel::get(std::vector<float>& out) const {
    out.resize(log_.size());
    float top = -10.0f;
    for (float v : log_) top = std::max(top, v);
    const float least = top - 8.0f;
    for (int k = 0; k < frames_; ++k)
        for (int b = 0; b < kBands; ++b)
            out[static_cast<size_t>(b) * static_cast<size_t>(frames_) + static_cast<size_t>(k)] =
                (std::max(log_[static_cast<size_t>(k) * kBands + static_cast<size_t>(b)], least) + 4.0f) * 0.25f;
}

} // namespace echo::ai
