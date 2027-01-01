// Learns how someone speaks from their speech: how high (the middle of their
// pitch), how lively (how far it goes up and down) and how big they sound (the
// length of their vocal tract, from where the formants lie). For voices that
// adapt to whoever is speaking (GirlVoice.cpp).
//
// push() and hear() are real-time safe.
#pragma once

#include <complex>
#include <vector>

#include "dsp/Biquad.h"

namespace echo {

class VoiceTraits {
public:
    struct Known {
        float hz = 120.0f;    // the middle of the pitch
        float spread = 3.0f;  // half of what two thirds of the speech covers, semitones
        float tract = 17.0f;  // cm
        float seconds = 0.0f; // of voiced speech heard
    };

    void prepare(double sampleRate);
    void reset();             // the sound so far; what was learned stays
    void forget();            // starts from a typical speaker again
    void know(const Known& k); // starts from what was learned before
    const Known& known() const { return known_; }

    void push(const float* x, int n);
    // The pitch at the end of what was pushed (0 = none), and for how long.
    // Returns how many seconds of speech were taken in: none in pauses, or
    // when it is someone further away.
    float hear(float hz, float seconds);

    // How long the vocal tract of someone who speaks this high usually is, cm.
    static float usualTract(float hz);

private:
    static constexpr int kMostPoles = 20;
    // How often values occurred, the older the less; in steps of equal ratio.
    struct Tally {
        static constexpr int kSize = 400;
        float share[kSize] = {}, lowest = 50.0f, weight = 1.0f, total = 0.0f, seconds = 0.0f;
        void clear();
        void add(float v, float time, float halfLife);
        float at(float part) const; // the value that this part of all lies below
    };
    void findFormants(float time);

    double sr_ = 48000.0, rate_ = 12000.0;
    int every_ = 4, phase_ = 0, at_ = 0, size_ = 600, order_ = 12;
    Biquad lowpass_[4];
    float tilt_ = 0.97f;
    std::vector<float> ring_, window_, f_, b_;
    double loud_ = 0.0, due_ = 0.0, formantsDue_ = 0.0;
    float voiced_ = 0.0f; // s since the voice began
    Tally pitch_, formant_[3];
    std::complex<double> root_[kMostPoles];
    bool solved_ = false;
    Known known_, prior_;
    float priorSeconds_ = 0.0f;
};

} // namespace echo
