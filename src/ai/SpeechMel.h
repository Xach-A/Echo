// The log-mel spectrogram speech recognizers listen to (Whisper's, 128 bands
// at 16 kHz, 100 frames a second), kept for the newest stretch of a stream:
// each new piece only costs its own frames.
#pragma once

#include <vector>

#include "dsp/Fft.h"

namespace echo::ai {

class SpeechMel {
public:
    static constexpr int kBands = 128, kHop = 160, kWindow = 400;

    // `frames`: length of the stretch (kHop samples each).
    void prepare(int frames);
    int frames() const { return frames_; }
    // The whole stretch at once: frames * kHop samples.
    void set(const float* x);
    // It moves on by n samples (whole frames, n <= the stretch).
    void push(const float* x, int n);
    // Its last n samples were something else.
    void replaceEnd(const float* x, int n);
    // Band by band [kBands * frames()], scaled as the recognizers take it: the
    // loudest place in the stretch decides, quieter than 80 dB below counts as
    // silence.
    void get(std::vector<float>& out) const;

private:
    void frame(int k); // works frame k out
    void renew(int samples); // the frames that cover the last ones

    RealFft fft_;
    int frames_ = 0;
    std::vector<float> window_, x_, log_; // log_: frame by frame
    std::vector<float> in_, spectrum_, power_;
    struct Band {
        int first = 0;
        std::vector<float> weight;
    };
    std::vector<Band> bands_;
};

} // namespace echo::ai
