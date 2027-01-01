// The output device thread's side of an endpoint's ring: hands the device its
// next frames, continues the sound when the ring runs dry (GapFiller) and
// reports how close it came to that.
//
// read() and prepare() belong to the device thread. The engine thread uses the
// rest to steer the level of the ring.
#pragma once

#include <atomic>
#include <cstdint>

#include "core/Endpoint.h"
#include "core/GapFiller.h"
#include "core/SpscRing.h"

namespace echo {

class RenderFeed {
public:
    static constexpr int kNoReading = INT32_MAX;

    // `slack`: frames the device keeps queued beyond what it takes next
    // (shared mode); the ring may run dry that long without a gap.
    void prepare(int channels, double sampleRate, int slack);

    // Writes the device's next frames to `out` (interleaved, room for
    // max(want, need) frames) and returns how many: as much of `want` as the
    // ring holds, but at least `need`. `queued` is what the device still has
    // to play (0 when it takes whole buffers, as in exclusive mode).
    int read(SpscRing<float>& ring, float* out, int want, int need, int queued, double now, EndpointStats& stats);

    int slackFrames() const { return slack_; }
    // When the device last read, and how much it then had left to play before
    // it needs the ring's next frame.
    bool flowStamp(FlowStamp& out) const { return flow_.read(out); }
    // Frames that were left over at the tightest read since the last call
    // (negative: that many have been missing), or kNoReading.
    int takeHeadroom() { return headroom_.exchange(kNoReading, std::memory_order_acq_rel); }
    // Asks for `frames` queued frames to be dropped (after a stall).
    void requestTrim(int frames) { trim_.store(frames, std::memory_order_release); }
    bool trimPending() const { return trim_.load(std::memory_order_acquire) > 0; }

private:
    int ch_ = 2;
    int slack_ = 0;
    GapFiller gap_;
    FlowStampCell flow_;
    uint64_t total_ = 0; // frames taken from the ring
    int missing_ = 0;    // frames made up in the current gap
    bool started_ = false;
    std::atomic<int> headroom_{kNoReading};
    std::atomic<int> trim_{0};
};

// Works out how late a device thread answers its buffer events. The events are
// evenly spaced, so the earliest wake-ups show when they really happen.
class WakeWatch {
public:
    void prepare(double periodSeconds) {
        period_ = periodSeconds;
        started_ = false;
        behind_ = 0;
    }
    // Call at every wake-up; returns the seconds since its event.
    double late(double now) {
        if (!started_) {
            started_ = true;
            event_ = now;
            return 0.0;
        }
        event_ += period_;
        double d = now - event_;
        // A whole period late several times in a row: an event got lost.
        behind_ = d > 0.75 * period_ ? behind_ + 1 : 0;
        if (behind_ >= 4 || d > 8.0 * period_) {
            event_ = now;
            behind_ = 0;
            return d;
        }
        if (d < 0.0) event_ = now;
        else event_ += 0.002 * d; // follow the device's own clock
        return d > 0.0 ? d : 0.0;
    }

private:
    double period_ = 0.01;
    double event_ = 0.0;
    int behind_ = 0;
    bool started_ = false;
};

} // namespace echo
