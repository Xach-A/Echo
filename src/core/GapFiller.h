// Covers short dropouts. When a stream has no audio left, the sound that was
// just playing is continued: its waveform repeats at the best-matching period
// and fades out if nothing follows. Audio that arrives later is blended in, in
// step with the waveform where possible. A hole of a few milliseconds is a
// loud click; a repeated pitch period is close to inaudible. (Packet-loss
// concealment as in ITU-T G.711 Appendix I, without its added delay.)
//
// Real-time safe after prepare(). One instance belongs to one thread.
#pragma once

#include <cstddef>
#include <vector>

namespace echo {

class GapFiller {
public:
    void prepare(int channels, double sampleRate);
    void reset();

    // Audio about to be played (interleaved). It is remembered, and right
    // after a gap its first milliseconds are blended with the continuation.
    void pass(float* x, int frames);
    // Nothing to play: writes `frames` frames that continue the sound.
    void fill(float* x, int frames);
    // The next audio does not follow from what was played (frames were
    // dropped): blend into it instead of jumping.
    void markJump();

    bool filling() const { return state_ == State::Filling; }
    // Continuation frames still missing to end the gap in step with the
    // waveform's period (0 when there is no gap or no clear period).
    int alignFrames() const;

private:
    enum class State { Idle, Filling, Blending };
    void start();
    void remember(const float* x, int frames);
    void continuation(float* out, int frames); // next frames of the loop
    float envelope(int pos) const;

    int ch_ = 0;
    int hist_ = 0;              // history length, frames
    int minLag_ = 0, maxLag_ = 0, match_ = 0, decim_ = 1;
    int hold_ = 0, fade_ = 0;   // continuation envelope, frames
    int blend_ = 0, settle_ = 0;
    std::vector<float> ring_;   // interleaved history ring
    size_t ringPos_ = 0;        // next frame to write
    size_t seen_ = 0;           // frames remembered (up to hist_)
    std::vector<float> tail_;   // history in order (interleaved)
    std::vector<float> mono_;   // decimated mono history
    std::vector<float> loop_;   // one period of the continuation (interleaved)
    std::vector<float> step_;   // per channel: level step at the start
    int lag_ = 0;
    int pos_ = 0;               // frames of continuation made so far
    int blendPos_ = 0;
    bool periodic_ = false;
    bool silent_ = true;
    State state_ = State::Idle;
};

} // namespace echo
