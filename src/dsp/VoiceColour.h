// Takes out what a microphone does to a voice. Some are dull, some thin, many
// headsets ring at 3 to 4 kHz, which passes for a small, sharp voice. Averaged
// over a few seconds, all voices, men's and women's, sound alike within a few
// dB; what this one has more or less of in eight bands is evened out by gentle
// filters. For voices that adapt to whoever is speaking (GirlVoice.cpp).
//
// push(), learn() and process() are real-time safe.
#pragma once

#include <array>
#include <vector>

#include "dsp/Biquad.h"
#include "dsp/Fft.h"

namespace echo {

class VoiceColour {
public:
    static constexpr int kBands = 8;
    using Bands = std::array<float, kBands>; // dB, from 220 Hz to 7 kHz

    void prepare(double sampleRate);
    void reset();                                // the sound so far; what was learned stays
    void forget();                               // back to a microphone that changes nothing
    void know(const Bands& more, float seconds); // starts from what was learned before
    // What there is more of than in voices in general.
    const Bands& known() const { return known_; }

    void push(const float* x, int n);                 // the voice as it comes in
    void learn(float seconds);                        // what was pushed last is loud and has a pitch; for how long
    void glide(float share);                          // moves the filters this much closer to where they should be
    void process(float* const* ch, int numCh, int n); // evens it out

private:
    void aim();
    void set();

    double sr_ = 48000.0;
    int size_ = 1024, at_ = 0, from_[kBands + 1] = {}, used_ = kBands;
    RealFft fft_;
    std::vector<float> ring_, window_, frame_, bins_;
    std::array<double, kBands> mean_{};
    float heard_ = 0.0f, priorSeconds_ = 0.0f; // s of voice
    Bands prior_{}, known_{}, goal_{}, now_{}, made_{};  // the last three: gains of the filters
    double undo_[kBands][kBands] = {}; // from what the bands should get to the filters' gains
    Biquad filter_[2][kBands];
};

} // namespace echo
