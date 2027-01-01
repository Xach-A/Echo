// Decides when the engine processes its next block: evenly spaced in time, at
// the pace of the clock device (which asks for slightly longer or shorter
// intervals). Blocks missed during a short hold-up are made up for at once;
// after a long one they are skipped, so the delay never builds up.
#pragma once

#include <algorithm>

namespace echo {

class BlockClock {
public:
    static constexpr double kMakeUpSeconds = 0.020;

    // The first block is due at once.
    void start(double blockSeconds, double now) {
        block_ = blockSeconds;
        due_ = now;
    }
    // Seconds until the next block is due (0 or less: it is).
    double wait(double now) const { return due_ - now; }
    // A block was processed. `pace`: the next interval relative to nominal.
    void advance(double pace) { due_ += block_ * pace; }
    // How many blocks to skip after a hold-up (normally 0).
    int skipMissed(double now) {
        const double late = now - due_;
        if (late <= std::max(kMakeUpSeconds, 1.5 * block_)) return 0;
        const int n = static_cast<int>(late / block_);
        due_ += n * block_;
        return n;
    }

private:
    double block_ = 0.01;
    double due_ = 0.0;
};

} // namespace echo
