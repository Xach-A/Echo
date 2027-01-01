// Variable-ratio windowed-sinc resampler.
//
// Used for two jobs at once: fixed sample-rate conversion between a device's
// native rate and the engine rate, and continuous clock-drift compensation
// (the ratio is nudged by a few ppm by a DriftController). The kernel is a
// Kaiser-windowed sinc stored as a polyphase table with linear interpolation
// between phases, so arbitrary (and time-varying) ratios are supported.
//
// ratio = input frames consumed per output frame (inRate / outRate).
//
// Threading: an instance belongs to a single thread (the engine thread).
// prepare() allocates and must not be called on the audio thread.
#pragma once

#include <algorithm>

#include <vector>

namespace echo {

enum class ResamplerQuality { Low = 0, Normal = 1, High = 2 };

// Converts a whole interleaved recording between sample rates (not real
// time: for loading sound files).
std::vector<float> resampleOffline(const std::vector<float>& in, int channels, double inRate, double outRate);

class Resampler {
public:
    // nominalRatio sets the anti-aliasing cutoff. maxInputChunk bounds a
    // single push() so the internal buffer never needs to grow.
    void prepare(int channels, double nominalRatio, int maxInputChunk,
                 ResamplerQuality quality = ResamplerQuality::Normal);
    void reset();

    int channels() const { return channels_; }
    int taps() const { return taps_; }
    double nominalRatio() const { return nominalRatio_; }

    // Appends interleaved input. Returns frames accepted (all, unless full).
    int push(const float* interleaved, int frames);
    int pushSilence(int frames);

    // Frames buffered but not yet consumed (including filter history).
    int bufferedInput() const { return writePos_ - readPos_; }

    // Output frames that can be produced right now at this ratio.
    int outputAvailable(double ratio) const;

    // Additional input frames required before `outFrames` can be produced.
    int inputNeeded(int outFrames, double ratio) const;

    // Produces up to `frames` interleaved output frames. Returns count.
    int pull(float* outInterleaved, int frames, double ratio);

    // Group delay in input frames.
    double latencyInputFrames() const { return taps_ * 0.5; }

    // Space left for push().
    int inputSpace() const { return capacity_ - writePos_ + compactableFrames(); }

private:
    int compactableFrames() const;
    void compact();
    void buildKernel(double cutoff, double beta);

    int channels_ = 0;
    int taps_ = 32;
    int phases_ = 256;
    double nominalRatio_ = 1.0;
    std::vector<float> table_;   // (phases_ + 1) * taps_
    std::vector<float> buffer_;  // capacity_ * channels_, interleaved
    int capacity_ = 0;
    int writePos_ = 0;           // next frame index to write
    int readPos_ = 0;            // integer part of the read position
    double frac_ = 0.0;          // fractional part of the read position
};

// resampleOffline() for many pieces at the same rates: the filter is made
// once, in prepare().
class OfflineResampler {
public:
    void prepare(int channels, double inRate, double outRate);
    std::vector<float> run(const float* in, size_t samples); // samples: of all channels together

private:
    Resampler rs_;
    std::vector<float> tmp_;
    double ratio_ = 1.0;
    int channels_ = 1;
    bool same_ = true;
};

// Extra device buffering. It watches how much audio was left over at the
// tightest moment of every hand-over: after a dropout, and already after a
// near miss, the buffer grows by what was lacking. After ten calm minutes it
// shrinks again in small steps. Stable systems keep the lowest delay; a system
// with regular hiccups stops dropping out after the first of them.
class AdaptiveMargin {
public:
    // `reserveFrames`: the spare audio the fixed part of the buffer aims for.
    void prepare(double reserveFrames, double maxFrames, double blockSeconds);
    double extra() const { return extra_; }
    // Once per block: frames left over at the tightest hand-over since the
    // last call (negative: missing). Returns true when extra() changed.
    bool observe(double spareFrames);

private:
    double reserve_ = 0.0, max_ = 0.0, dt_ = 0.01;
    double extra_ = 0.0;
    double event_ = 0.0; // growth caused by the current hiccup
    double calm_ = 0.0;  // seconds without a dropout or near miss
};

// PI controller that keeps a ring buffer near a target fill level by
// adjusting a resampler ratio. Works for both capture (consumer adjusts) and
// render (producer adjusts): in both cases, a ring that is too full asks for
// a larger in/out ratio. The engine's own pace follows its clock device the
// same way (a ring that is too full asks for a longer block interval).
class DriftController {
public:
    void prepare(double nominalRatio, double targetFillFrames, double deviceRate,
                 double blockSeconds);
    void reset();
    // Forget the level (audio was dropped or inserted) but keep the clock
    // difference learned so far.
    void restart() { primed_ = false; }
    // Feed the current fill (device frames); returns the ratio to use.
    double update(double fillFrames);
    double ratio() const { return ratio_; }
    double correctionPpm() const { return (ratio_ / nominalRatio_ - 1.0) * 1e6; }
    double smoothedFill() const { return fill_; }
    double targetFill() const { return target_; }
    void setTargetFill(double t) { target_ = t; }

private:
    double nominalRatio_ = 1.0, ratio_ = 1.0;
    double target_ = 0.0, fill_ = 0.0, integ_ = 0.0;
    double deviceRate_ = 48000.0, blockSeconds_ = 0.01;
    bool primed_ = false;
};

} // namespace echo
