#include "dsp/SpeechDetector.h"

#include <algorithm>
#include <cmath>

#include "dsp/Fft.h"

extern "C" {
#include "rnnoise.h"
}

namespace echo {

namespace {
constexpr int kFrame = 480;  // RNNoise's, at 48 kHz
constexpr int kSettling = 10; // frames until it knows the noise

// (Never taken down: a voice's thread may still be listening while Echo closes.)
const RealFft& windowFft() {
    static const RealFft& fft = *[] {
        auto* f = new RealFft;
        f->prepare(2 * kFrame);
        return f;
    }();
    return fft;
}
extern "C" void echoRnnForward(float* out, const float* in) {
    float work[4 * kFrame];
    windowFft().forward(in, out, work);
    for (int i = 0; i < 2 * kFrame + 2; ++i) out[i] *= 1.0f / (2 * kFrame);
}
extern "C" void echoRnnInverse(float* out, const float* in) {
    float work[4 * kFrame];
    windowFft().inverse(in, out, work);
    for (int i = 0; i < 2 * kFrame; ++i) out[i] *= 2 * kFrame;
}
} // namespace

void useFastRnnoise() {
    static const bool done = [] {
        windowFft();
        rnnoise_set_transform(echoRnnForward, echoRnnInverse);
        return true;
    }();
    (void)done;
}

SpeechDetector::~SpeechDetector() {
    if (state_) rnnoise_destroy(state_);
}

void SpeechDetector::prepare(double sampleRate) {
    useFastRnnoise();
    if (!state_) state_ = rnnoise_create(nullptr);
    step_ = std::max(1, static_cast<int>(std::lround(sampleRate / 48000.0)));
    seconds_ = kFrame * step_ / sampleRate;
    in_.assign(kFrame, 0.0f);
    out_.assign(kFrame, 0.0f);
    reset();
}

void SpeechDetector::reset() {
    if (state_) rnnoise_init(state_, nullptr);
    filled_ = part_ = 0;
    settling_ = kSettling;
    sum_ = 0.0f;
    power_ = 0.0;
}

const std::vector<SpeechDetector::Frame>& SpeechDetector::hear(const float* x, int n) {
    frames_.clear();
    for (int i = 0; i < n; ++i) {
        sum_ += x[i];
        if (++part_ < step_) continue;
        const float v = sum_ / static_cast<float>(step_);
        sum_ = 0.0f;
        part_ = 0;
        in_[static_cast<size_t>(filled_++)] = v * 32768.0f; // (it expects 16-bit samples)
        power_ += v * v;
        if (filled_ < kFrame) continue;
        const float voice = rnnoise_process_frame(state_, out_.data(), in_.data());
        frames_.push_back({settling_ > 0 ? 0.0f : voice, static_cast<float>(power_ / kFrame)});
        settling_ = std::max(0, settling_ - 1);
        filled_ = 0;
        power_ = 0.0;
    }
    return frames_;
}

} // namespace echo
