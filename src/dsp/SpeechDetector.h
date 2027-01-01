// Whether somebody is speaking: RNNoise's voice detection by itself (its noise
// removal is dsp/effects/VoiceDenoise.cpp). It tells speech from fans, typing
// and breathing, however loud or soft.
#pragma once

#include <vector>

#include "core/Common.h"

struct DenoiseState;

namespace echo {

// Gives RNNoise Echo's FFT, several times faster than its own, with the same
// results. Call before using it.
void useFastRnnoise();

class SpeechDetector : NonCopyable {
public:
    SpeechDetector() = default;
    ~SpeechDetector();
    void prepare(double sampleRate);
    void reset();

    struct Frame {
        float voice; // how likely it is speech (0..1); 0 for the first tenth of a second, when any noise seems to start
        float power; // mean square
    };
    // Hears the next n samples and returns what the frames are that they
    // completed (each frameSeconds() long, about a hundredth).
    const std::vector<Frame>& hear(const float* x, int n);
    double frameSeconds() const { return seconds_; }

private:
    DenoiseState* state_ = nullptr;
    int step_ = 1; // samples averaged into one at 48 kHz (engine rates of 88.2 kHz and more)
    double seconds_ = 0.01;
    std::vector<float> in_, out_;
    int filled_ = 0, part_ = 0, settling_ = 0;
    float sum_ = 0.0f;
    double power_ = 0.0;
    std::vector<Frame> frames_;
};

} // namespace echo
