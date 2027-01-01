#include "core/RenderFeed.h"

#include <algorithm>

namespace echo {

void RenderFeed::prepare(int channels, double sampleRate, int slack) {
    ch_ = std::max(1, channels);
    slack_ = std::max(0, slack);
    gap_.prepare(ch_, sampleRate);
    total_ = 0;
    missing_ = 0;
    started_ = false;
    headroom_.store(kNoReading);
    trim_.store(0);
}

int RenderFeed::read(SpscRing<float>& ring, float* out, int want, int need, int queued, double now,
                     EndpointStats& stats) {
    int avail = static_cast<int>(ring.readAvailable() / static_cast<size_t>(ch_));
    if (const int drop = trim_.exchange(0, std::memory_order_acq_rel); drop > 0) {
        const int n = std::min(drop, avail - std::max(want, need));
        if (n > 0) {
            ring.skip(static_cast<size_t>(n) * ch_);
            total_ += static_cast<uint64_t>(n);
            avail -= n;
            gap_.markJump();
        }
    }
    int written = 0;
    if (gap_.filling() && avail > 0) {
        // Audio is back after a gap: finish the repeated period first, so the
        // sound continues in step (the ring stays that much fuller).
        written = std::min(gap_.alignFrames(), std::max(want, need));
        gap_.fill(out, written);
    }
    const int n = std::clamp(want - written, 0, avail);
    if (n > 0) {
        float* dst = out + static_cast<size_t>(written) * ch_;
        ring.read(dst, static_cast<size_t>(n) * ch_);
        gap_.pass(dst, n);
        total_ += static_cast<uint64_t>(n);
        written += n;
        started_ = true;
    }
    int spare = avail - need; // once the device has what it must have now
    if (written < need) {
        const int short_ = need - written;
        float* dst = out + static_cast<size_t>(written) * ch_;
        if (started_) {
            if (!gap_.filling()) {
                missing_ = 0;
                stats.underruns.fetch_add(1, std::memory_order_relaxed);
            }
            gap_.fill(dst, short_);
            missing_ = std::min(missing_ + short_, 1 << 24);
            spare = -missing_;
        } else {
            std::fill_n(dst, static_cast<size_t>(short_) * ch_, 0.0f);
        }
        written = need;
    }
    if (started_ && spare < headroom_.load(std::memory_order_relaxed))
        headroom_.store(spare, std::memory_order_release);
    flow_.publish(total_, queued + written - slack_, now);
    return written;
}

} // namespace echo
