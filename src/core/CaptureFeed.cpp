#include "core/CaptureFeed.h"

#include <algorithm>

namespace echo {

namespace {
constexpr double kCoverSeconds = 0.060; // more than this is not made up, only blended over
constexpr double kPauseSeconds = 0.100; // no packets for this long: the old sound is over
constexpr int kTrusted = 5;             // packets in a row whose positions fitted
} // namespace

void CaptureFeed::prepare(int channels, double sampleRate) {
    ch_ = std::max(1, channels);
    rate_ = sampleRate > 0 ? sampleRate : 48000.0;
    gap_.prepare(ch_, rate_);
    piece_.assign(static_cast<size_t>(rate_ * kCoverSeconds + 1.0) * ch_, 0.0f);
    total_ = madeUp_ = next_ = 0;
    last_ = 0.0;
    trust_ = 0;
    started_ = false;
}

int CaptureFeed::put(SpscRing<float>& ring, const float* data, int frames, EndpointStats& stats) {
    const size_t samples = static_cast<size_t>(frames) * ch_;
    const size_t written = ring.write(data, samples);
    if (written < samples) stats.overruns.fetch_add(1, std::memory_order_relaxed);
    total_ += written / static_cast<size_t>(ch_);
    return static_cast<int>(written / static_cast<size_t>(ch_));
}

void CaptureFeed::write(SpscRing<float>& ring, float* data, int frames, uint64_t position, bool broken, double now,
                        EndpointStats& stats) {
    if (started_) {
        const int64_t lost = static_cast<int64_t>(position - next_);
        const bool recent = now - last_ <= kPauseSeconds;
        const bool moved = recent && trust_ >= kTrusted && lost != 0;
        if (broken || moved) stats.discontinuities.fetch_add(1, std::memory_order_relaxed);
        if (!recent) {
            gap_.reset(); // (a loopback delivers nothing while nothing plays)
        } else if (moved && lost > 0 && static_cast<double>(lost) <= rate_ * kCoverSeconds) {
            gap_.fill(piece_.data(), static_cast<int>(lost));
            madeUp_ += static_cast<uint64_t>(put(ring, piece_.data(), static_cast<int>(lost), stats));
        } else if (broken || moved) {
            gap_.markJump();
        }
        trust_ = lost == 0 ? std::min(trust_ + 1, 4 * kTrusted) : std::max(trust_ - kTrusted, 0);
    }
    gap_.pass(data, frames);
    put(ring, data, frames, stats);
    started_ = true;
    next_ = position + static_cast<uint64_t>(frames);
    last_ = now;
    flow_.publish(total_, frames, now, madeUp_);
}

} // namespace echo
