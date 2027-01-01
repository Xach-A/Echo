// Carries a voice from the audio thread to a thread that makes another voice
// of it, piece by piece, and back.
//
// Real-time safety: the audio thread only copies samples into a bounded queue
// and reads finished ones from another. The new voice comes back late by a
// delay that is as short as the pieces and the time they take allow. Where one
// isn't ready in time, something else is heard (just as late) and counted as
// an underrun, instead of a gap. Where that happens again and again, the new
// voice waits once, for as long as it takes.
#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "core/SpscRing.h"
#include "dsp/effects/EffectUtil.h"

namespace echo::ai {

// Where a new piece lines up best with the end of the last one (SOLA): the
// shift (0..search) at which `wav` correlates best with the `n` samples of
// `tail` (wav holds n + search samples or more). Shifts about as good as the
// middle one lose to it, so a steady tone keeps its timing; silence: the middle.
int solaOffset(const float* wav, const float* tail, int n, int search);

class PieceStream : NonCopyable {
public:
    PieceStream();
    ~PieceStream();

    // While neither thread runs.
    void prepare(double sampleRate, int maxBlock);
    // Rendering to a file: the audio thread waits for the other.
    void setOffline(bool offline) { offline_ = offline; }
    bool offline() const { return offline_.load(); }

    // ------------------------------------------------------- the audio thread
    // One block. `speech`: the voice (one channel). `ch`: what is heard where
    // the new voice isn't there; it already lies `late` samples behind
    // `speech`. The new voice takes its place, with the share `mix` (0..1).
    // `least`: the shortest delay wanted (samples).
    // Leaves `ch` alone while no voice is running.
    void process(const float* speech, float* const* ch, int numCh, int n, int late, float mix, int least);
    void reset();

    // ------------------------------------------------------------- the worker
    // A voice is ready. Samples are the engine's.
    //   piece: how much it takes at a time
    //   lag:   sample i of what it returns is the voice of sample i - lag
    //   run:   seconds a piece takes to make
    void start(int piece, double lag, double run);
    // Pieces of another length from now on.
    void setPiece(int piece, double run);
    void stop();
    bool running() const { return active_.load(std::memory_order_acquire); }
    // The stream starts afresh: forget what came before. Ask before next().
    bool restarted();
    // The next piece, once it is complete. Returns how many samples were left
    // out before it: the worker is too slow, and they would come too late.
    bool next(std::vector<float>& piece, size_t* leftOut);
    // What was made of it, as long as the piece (more or less now and then,
    // as long as it adds up).
    void put(const float* x, int n);
    // Until there is something to do.
    void wait(int milliseconds);
    void wake(); // from any thread

    // Samples from a sound to the new voice saying it (0: no voice running).
    int latency() const { return running() ? latencyPub_.load() : 0; }
    // Seconds of it kept for making a piece.
    double room() const { return (latencyPub_.load() - (minLatency_.load() - margin_.load())) / sr_; }

    std::atomic<uint64_t> underrunSamples{0}; // heard something else instead, or nothing
    std::atomic<uint64_t> skippedSamples{0};  // left out

private:
    void setDelay(int samples);
    int wantedDelay() const;
    void adaptDelay(const float* out, int n);
    void changeDelay(int by);

    double sr_ = 48000.0;
    int maxBlock_ = 0;

    // The audio thread
    SpscRing<float> inRing_, outRing_;
    AlignDelay insteadDelay_[2];
    std::vector<float> instead_[2], wet_;
    uint64_t inCount_ = 0;   // samples given to the worker
    uint64_t readIndex_ = 0; // index of the next sample in outRing_
    float wetGain_ = 0.0f;   // fades between the new voice and what is heard instead
    float inGain_ = 0.0f;    // and between the delayed sound and `ch` as it came (0)
    int latency_ = 0, late_ = 0, least_ = 0;
    // The delay leaves room for making a piece. How much that takes depends
    // on the graphics card and on what else uses it, so the delay follows
    // what is seen (wantedDelay): the least audio that was still ready while
    // someone spoke, in this stretch of speech and the one before.
    int asked_ = 0;            // the delay the stream started with
    int64_t spare_[2] = {};    // samples; below 0: a piece came too late
    int64_t spoken_ = 0, spokenHere_ = 0; // samples of speech seen: in all, in this stretch,
    int64_t spokenSince_ = 0;             // and since the pieces got shorter (below 0: just now)
    int seenShorter_ = 0;
    int64_t inputCalm_ = 0, outputCalm_ = 0; // samples since the last sound
    float lastWet_ = 0.0f;
    // Pieces that come late while somebody speaks without a pause.
    bool isLate_ = false;       // one is missing right now,
    int lateTimes_ = 0;         // so many have been, soon after each other,
    int64_t sinceLate_ = 0;     // the last one this many samples ago
    bool waiting_ = false;      // the delay grew for them: silence until the voice goes on
    float insteadGain_ = 1.0f;
    int seenStart_ = 0;
    bool lastActive_ = false, fresh_ = true;
    int maxDelay_ = 0;

    // Both
    void* wake_ = nullptr; // event: there is something to do
    std::atomic<bool> active_{false}, offline_{false};
    // A restart: the audio thread bumps syncRequest_; the worker drops what it
    // was given and echoes the value in syncAck_.
    std::atomic<uint64_t> syncRequest_{0}, syncAck_{0};
    std::atomic<int> starts_{0}, shorter_{0}; // times it was started, and that pieces got shorter
    std::atomic<int> piece_{0}, wetOffset_{0};
    std::atomic<int> startLatency_{0}; // the delay to begin with
    std::atomic<int> minLatency_{0};   // piece + lag + margin_
    std::atomic<int> margin_{0};       // the time first allowed for making a piece
    std::atomic<int> latencyPub_{0};   // latency_ for the other threads
};

} // namespace echo::ai
