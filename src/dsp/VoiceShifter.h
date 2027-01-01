// Changes the pitch and the size of one person's voice, period by period.
//
// The voice is followed from one pulse of the vocal folds to the next (marks,
// to a fraction of a sample). The new voice is put together from pieces two
// periods long around these marks, set down at the new pitch's distance;
// reading a piece faster or slower moves its formants. What repeats from one
// period to the next is told apart from what doesn't (breath): the breath of a
// piece comes from a random one of the last few periods, so a raised pitch,
// which uses periods more than once, doesn't turn breath into a buzz. Sounds
// without a pitch stay as they are, to the sample; a filter moves their
// formants, so the burst of a "p" or a "t" stays the one sharp burst it was.
//
// For a voice that is to sound like someone else's (GirlVoice.cpp), the pitch
// can follow a map instead of a fixed step, and the voice be made clearer than
// it is: see prepare() and setPitchMap().
//
// Clearer than the phase vocoder (PvPitchShifter) for speech and singing, and
// half as late, but made for one voice: music and several voices at once have
// no single period to follow. process() is real-time safe.
#pragma once

#include <cstdint>
#include <vector>

#include "dsp/Biquad.h"
#include "dsp/Fft.h"
#include "dsp/PitchDetector.h"

namespace echo {

class VoiceShifter {
public:
    // clear: one period of the voice turns into the next gradually, so what is
    // uneven or rough about it goes. Not so at the top, from 2 kHz up, where a
    // voice is half breath: each piece's top comes whole from one of the last
    // few periods, with as much breath as setBreath() says.
    void prepare(double sampleRate, bool clear = false);
    void reset();
    int latency() const { return latency_; } // 21 ms

    void setPitchRatio(float r) { pitch_ = clampRatio(r); }
    void setFormantRatio(float r) { size_ = clampRatio(r); }
    // For speech, instead of setPitchRatio(): a voice that is `own` Hz high in
    // the middle becomes one of `target` Hz, its ups and downs `spread` times
    // as wide (in octaves; the far ends drawn in), its periods a little uneven,
    // as people's are. target 0 = off.
    void setPitchMap(float target, float own, float spread) {
        target_ = target;
        own_ = own < 30.0f ? 30.0f : own;
        spread_ = spread;
    }
    // Clear voices only: how much breath, 0 to 2; 1 = as much as the voice has.
    void setBreath(float gain) { breathLevel_ = gain; }
    // Clear voices only: the new voice's top, from 5 kHz up, by so many dB.
    // Sounds without a pitch (s, sh) keep theirs.
    void setTop(float db);

    // One or two channels; both get the same marks, so a stereo voice keeps its place.
    void process(float* const* ch, int numCh, int n);

    float heardHz() const { return heard_; } // the voice's pitch now, 0 = none
    float madeHz() const { return made_; }   // the new voice's, with a map

private:
    struct Mark {
        double pos = 0.0;     // samples since the start
        float period = 0.0f;  // to the next one, as the detector saw it
        float breath = 0.0f;  // energy of what differs from the period before
        int run = 0;          // marks before it in the same voiced stretch
        // Clear voices only, for the sound above kTopHz:
        float high = 0.0f;    // its energy,
        float air = 0.0f;     // that of the breath in it, as far as one can tell,
        float grown = 0.0f;   // how loud the period before is in this one,
        float slip = 0.0f;    // and how much later that lies, samples
    };
    // What a piece is made from.
    struct Mix {
        const Mark* own = nullptr;    // its period; none = the sound where the piece is
        const Mark* breath = nullptr; // the one its breath comes from; none = left as it is
        float gain = 1.0f, breathGain = 0.0f;
        // Clear voices, below kTopHz: how much is `own`, the rest the period
        // before.
        float newer = 0.5f;
        // Above: how much comes from `breath`, how much of what that doesn't
        // share with the period before it comes on top, and the level that
        // makes it all as loud as `own`.
        float borrowed = 1.0f, extra = 0.0f, top = 1.0f;
    };
    static constexpr int kMarks = 64;
    static constexpr int kReach = 512; // samples either side when lining periods up (at 192 kHz: 15 % of 60 Hz)

    static float clampRatio(float r) { return r < 0.25f ? 0.25f : (r > 4.0f ? 4.0f : r); }
    const Mark& mark(int64_t i) const { return marks_[static_cast<size_t>(i) % kMarks]; }
    void listen();
    void follow();
    void startRun();
    double align(double from, double lag, float* likeness) const;
    void add(double pos, int run);
    void findBreath(Mark& m, const Mark& before) const;
    float mapped(double at) const;
    void make();
    double onward(double s, double periods) const;
    int64_t markBefore(double s) const; // the last one at or before s, -1 = none
    void piece(double at, double half, double flat, const Mix& mix);
    void noise(int64_t at);
    uint32_t random() {
        seed_ ^= seed_ << 13;
        seed_ ^= seed_ >> 17;
        return seed_ ^= seed_ << 5;
    }
    float bell() { // random, around 0, spread 1
        float sum = 0.0f;
        for (int i = 0; i < 6; ++i) sum += static_cast<float>(random() >> 8) * (1.0f / 16777216.0f) - 0.5f;
        return sum * 1.4142f;
    }

    double sr_ = 48000.0;
    float pitch_ = 1.0f, size_ = 1.0f, heard_ = 0.0f, made_ = 0.0f;
    float target_ = 0.0f, own_ = 120.0f, spread_ = 1.0f, breathLevel_ = 1.0f;
    bool clear_ = false;
    int latency_ = 0, hop_ = 64, longest_ = 0, channels_ = 1, filled_ = 0, hops_ = 0;
    int64_t mask_ = 0, now_ = 0; // samples taken in
    PitchDetector detector_;
    OnePole dull_; // clear voices: what it listens through

    // Rings, each written twice so any piece can be read in one go.
    std::vector<float> in_[2], low_[2], high_[2], mono_; // (low_ and high_: in_ below and above kTopHz)
    std::vector<float> out_[2], weight_;
    std::vector<float> grain_[2], window_, root_, a_, b_;

    // For sounds without a pitch.
    RealFft fft_;
    int half_ = 240; // half a piece, samples
    std::vector<float> hann_, spectrum_[2], power_, sums_, filter_;

    Mark marks_[kMarks];
    int64_t count_ = 0;             // marks made; the oldest still kept is count_ - kMarks
    int64_t runStart_ = 0;          // the first mark of the latest voiced stretch
    bool voiced_ = false;           // the detector's word
    bool running_ = false;          // a voiced stretch is being followed
    float period_ = 0.0f;
    int missed_ = 0;
    // Clear voices: the crossover at kTopHz (Linkwitz-Riley, 24 dB per octave:
    // both parts in phase, so they add up to the voice again), and the shelf of
    // setTop().
    struct Split {
        Biquad low[2], high[2], shelf;
    } split_[2];
    float topDb_ = 0.0f;
    double topHz_ = 0.0;
    static constexpr int kTrack = 64; // the pitch lately, every other hop
    float track_[kTrack] = {};        // Hz
    double trackAt_[kTrack] = {};
    int64_t tracked_ = 0;

    double last_ = 0.0;      // where the last piece was set down
    bool lastVoiced_ = false;
    int64_t used_ = -1, breathUsed_ = -1; // the marks the last piece came from
    float longer_ = 1.0f, louder_ = 1.0f; // with a map: how far the next period is off, at random
    uint32_t seed_ = 1;
};

} // namespace echo
