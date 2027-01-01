// Gives a voice made by a network the loudness of what the microphone heard.
//
// Such a voice speaks at one loudness whatever is said to it: a sigh, a
// whisper or somebody in the next room comes out as loud as speech, and a
// shout no louder. Here the voice's usual loudness becomes the speaker's, and
// what was softer or louder than they usually speak comes out that way. And
// where it says something much too softly (it does so with the very soft: the
// last syllable of a sentence, the "d" of "good"), that is lifted, moment by
// moment, unless the room is noisy. Where nobody speaks, its hiss is turned
// down.
#pragma once

#include <vector>

#include "dsp/Biquad.h"

namespace echo::ai {

class LoudnessMatch {
public:
    // `voice`: about how loud the voice speaks by itself (activeLevel() of an
    // example); what it says shows it better.
    void prepare(double heardRate, double voiceRate, float voice);
    // Forgets the last second, not how loud the speaker usually is.
    void reset();

    // What the microphone heard: whole hundredths of a second. `speech`:
    // someone speaks in it (only that is learned from).
    void hear(const float* x, int n, bool speech);
    // The voice of what was heard, up to `ago` hundredths before the newest.
    // `next`: what follows it, as far as that is known.
    void apply(float* y, int n, int ago, const float* next = nullptr, int more = 0);
    // Power of the speaker's voice as usual.
    double usual() const { return heardUsual_; }
    // What brings that to the loudness the networks know speech at. (There is a
    // faint noise under all they hear, as they don't know total silence: beside
    // a soft microphone it wasn't faint, so the voice hissed and left out more
    // word endings.)
    float toKnown() const;

    // How loud a recording is where somebody speaks (about its RMS there,
    // weighted like everything here by how loud it is to the ear).
    static float activeLevel(const float* x, int n, double rate);

private:
    // Hears as the ear does: less of the lowest, more of the high tones.
    struct Ear {
        Biquad low, high;
        int frame = 160; // samples in a hundredth
        void prepare(double rate);
        double power(const float* x); // of the next hundredth
    };
    // How loud somebody usually speaks, over the last while.
    class Usual {
    public:
        void clear();
        void add(double power);
        double power(double guess) const; // `guess`: while little was added

    private:
        static constexpr int kSteps = 96; // of 1 dB
        double weight_[kSteps] = {}, sum_[kSteps] = {};
        double now_ = 1.0; // weight of the newest: older ones count less and less
    };
    static constexpr int kKept = 400; // hundredths of a second
    struct Heard {
        float power = 0.0f;
        bool speech = false;
    };
    Heard at(long frame) const;

    Ear ear_, voiceEar_;
    Usual heardLevels_, voiceLevels_;
    double heardUsual_ = 0.0, voiceUsual_ = 0.0, voiceGuess_ = 0.0; // power
    std::vector<Heard> kept_;
    std::vector<float> made_, turned_; // each hundredth of the voice: its power, and by how much it was turned up (dB)
    std::vector<float> said_, gains_, changes_;
    long heard_ = 0; // hundredths so far
    float gain_ = 0.0f, lift_ = 1.0f;
};

} // namespace echo::ai
