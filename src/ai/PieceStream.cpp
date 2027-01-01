#include "ai/PieceStream.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace echo::ai {

namespace {
constexpr float kQuiet = 0.001f; // below this nobody speaks
constexpr float kCalm = 0.003f;  // the delay may change where the voice is below this
constexpr int64_t kUnknown = std::numeric_limits<int64_t>::max() / 4;
constexpr double kStepSeconds = 0.008; // smaller changes of the delay aren't worth it
constexpr double kAgainSeconds = 1.0;  // pieces late within this time of each other: more will be
constexpr double kSettleSeconds = 0.5; // so long after pieces got shorter, the last long one still counts
} // namespace

int solaOffset(const float* wav, const float* tail, int n, int search) {
    const int mid = search / 2;
    double eTail = 0.0;
    for (int k = 0; k < n; ++k) eTail += static_cast<double>(tail[k]) * tail[k];
    if (eTail < 1e-9) return mid;
    int bestOff = mid;
    double best = -1e30;
    for (int o = 0; o <= search; ++o) {
        double num = 0.0, e = 0.0;
        for (int k = 0; k < n; ++k) {
            const double w = wav[o + k];
            num += w * tail[k];
            e += w * w;
        }
        const double score = num / std::sqrt(e * eTail + 1e-12) - 0.05 * std::abs(o - mid) / std::max(1, mid);
        if (score > best) best = score, bestOff = o;
    }
    return bestOff;
}

PieceStream::PieceStream() {
    inRing_.allocate(48000 * 8);
    outRing_.allocate(48000 * 8);
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

PieceStream::~PieceStream() { CloseHandle(wake_); }

void PieceStream::wait(int milliseconds) { WaitForSingleObject(wake_, static_cast<DWORD>(milliseconds)); }
void PieceStream::wake() { SetEvent(wake_); }

void PieceStream::prepare(double sampleRate, int maxBlock) {
    sr_ = sampleRate;
    maxBlock_ = maxBlock;
    maxDelay_ = static_cast<int>(sr_ * 2.5);
    for (int c = 0; c < 2; ++c) {
        insteadDelay_[c].prepare(maxDelay_, maxBlock_);
        instead_[c].assign(static_cast<size_t>(maxBlock_), 0.0f);
    }
    wet_.assign(static_cast<size_t>(maxBlock_), 0.0f);
    lastActive_ = false;
    inGain_ = 0.0f;
}

void PieceStream::reset() {
    syncRequest_.fetch_add(1);
    SetEvent(wake_);
    fresh_ = true;
    inCount_ = 0;
    readIndex_ = 0;
    wetGain_ = lastWet_ = 0.0f;
    for (auto& d : insteadDelay_) d.reset();
    spare_[0] = spare_[1] = kUnknown;
    spoken_ = spokenHere_ = spokenSince_ = 0;
    outputCalm_ = 0;
    inputCalm_ = kUnknown;
    isLate_ = waiting_ = false;
    lateTimes_ = 0;
    sinceLate_ = 0;
    insteadGain_ = 1.0f;
}

void PieceStream::setDelay(int samples) {
    latency_ = samples;
    latencyPub_.store(latency_, std::memory_order_relaxed);
}

// The delay that what making the voice really takes calls for.
int PieceStream::wantedDelay() const {
    const int64_t least = std::min(spare_[0], spare_[1]);
    if (least >= kUnknown) return latency_;
    // Keep 20 ms more than the longest run so far needed; twice that until
    // half a minute of speech has shown how long they get.
    const double seen = std::min(1.0, static_cast<double>(spoken_) / (sr_ * 30.0));
    const int reserve = static_cast<int>(sr_ * (0.04 - 0.02 * seen));
    const int lowest = std::max(least_, minLatency_.load() - margin_.load() + static_cast<int>(sr_ * 0.025));
    const int most = std::min(std::max(asked_, minLatency_.load() + static_cast<int>(sr_ * 0.1)), maxDelay_ - 1);
    return static_cast<int>(std::clamp<int64_t>(latency_ + reserve - least, lowest, std::max(lowest, most)));
}

void PieceStream::changeDelay(int by) {
    setDelay(latency_ + by);
    for (int64_t& s : spare_)
        if (s < kUnknown) s += by;
    lateTimes_ = 0;
}

// Changes the delay where it can't be heard: while the voice is quiet.
void PieceStream::adaptDelay(const float* out, int n) {
    int calm = 0;
    while (calm < n && std::fabs(out[n - 1 - calm]) < kCalm) ++calm;
    outputCalm_ = calm == n ? outputCalm_ + n : calm;
    if (outputCalm_ < static_cast<int64_t>(sr_ * 0.03)) return;
    const int step = static_cast<int>(sr_ * kStepSeconds);
    int move = wantedDelay() - latency_;
    if (move < 0) {
        if (move > -step || spokenSince_ < static_cast<int64_t>(sr_ * 3.0)) return;
        // What is skipped must be quiet too.
        float next[128];
        int quiet = 0;
        for (bool go = true; go && quiet < -move;) {
            const int k = static_cast<int>(outRing_.peek(next, std::min<size_t>(128, static_cast<size_t>(-move - quiet)), static_cast<size_t>(quiet)));
            int i = 0;
            while (i < k && std::fabs(next[i]) < kCalm) ++i;
            quiet += i;
            go = k > 0 && i == k;
        }
        if (quiet < step) return;
        move = -quiet;
        outRing_.skip(static_cast<size_t>(quiet));
        readIndex_ += static_cast<uint64_t>(quiet);
    } else if (move < step) {
        return;
    }
    changeDelay(move);
}

void PieceStream::process(const float* speech, float* const* ch, int numCh, int n, int late, float mix, int least) {
    const bool active = running();
    const float step = 1.0f / static_cast<float>(sr_ * 0.01);
    if (!active && inGain_ <= 0.0f) {
        lastActive_ = false;
        return;
    }
    least_ = least;
    late_ = late;
    const int want = std::min(std::max(least, startLatency_.load()), maxDelay_ - 1);
    if (const int now = starts_.load(); active && (!lastActive_ || want != asked_ || now != seenStart_)) {
        seenStart_ = now;
        // (Re)start: the sound lines up afresh.
        asked_ = want;
        setDelay(want);
        reset();
    }
    lastActive_ = active;
    // Longer pieces need a longer delay. Live it changes in a quiet moment;
    // rendering would wait for ever for a piece that waits for more sound.
    const bool offline = offline_;
    const auto needs = [&] { return std::min(minLatency_.load(), maxDelay_ - 1); };
    if (offline && active && latency_ < needs()) setDelay(needs());
    if (!waiting_ || insteadGain_ <= 0.0f) // (while it fades out it goes on as it was)
        for (auto& d : insteadDelay_) d.setDelay(latency_ - late_, maxBlock_);
    for (int c = 0; c < numCh; ++c) insteadDelay_[c].process(ch[c], instead_[c].data(), n);
    const auto waitFor = [&](auto&& ready) {
        while (offline && !ready() && running() && starts_.load() == seenStart_ && latency_ >= needs()) Sleep(1);
    };
    waitFor([&] { return syncAck_.load() == syncRequest_.load(); });
    const bool synced = active && syncAck_.load(std::memory_order_acquire) == syncRequest_.load(std::memory_order_relaxed);
    if (synced) {
        if (fresh_) { // (a piece begun before the restart may have come since)
            outRing_.skip(outRing_.readAvailable());
            fresh_ = false;
        }
        int calm = 0;
        while (calm < n && std::fabs(speech[n - 1 - calm]) < kQuiet) ++calm;
        inputCalm_ = calm == n ? inputCalm_ + n : calm;
        if (inRing_.writeAvailable() >= static_cast<size_t>(n)) inRing_.write(speech, static_cast<size_t>(n));
        // A piece is complete.
        if (const int piece = piece_.load(std::memory_order_relaxed); piece > 0 && inRing_.size() >= static_cast<size_t>(piece)) SetEvent(wake_);
    }
    // The new voice for this block: samples [w0, w0 + n) of what comes back.
    float* wet = wet_.data();
    const int64_t w0 = static_cast<int64_t>(inCount_) - latency_ + wetOffset_.load(std::memory_order_relaxed);
    if (synced) inCount_ += static_cast<uint64_t>(n);
    int have = 0, firstWet = 0;
    int hushTo = 0, hushFrom = n; // nothing at all is heard before and from here on: the voice waits
    int growBy = 0;
    if (const int s = shorter_.load(std::memory_order_relaxed); s != seenShorter_) {
        // The card is free again: what it took until now says nothing any more.
        seenShorter_ = s;
        spare_[0] = spare_[1] = kUnknown;
        spokenHere_ = 0;
        spokenSince_ = -static_cast<int64_t>(sr_ * kSettleSeconds);
    }
    if (synced && w0 + n > 0) {
        waitFor([&] { return static_cast<int64_t>(readIndex_ + outRing_.readAvailable()) >= w0 + n; });
        const int64_t start = std::max<int64_t>(w0, 0);
        firstWet = static_cast<int>(start - w0);
        size_t avail = outRing_.readAvailable();
        if (static_cast<int64_t>(readIndex_) < start) {
            const size_t skip = std::min<size_t>(avail, static_cast<size_t>(start - static_cast<int64_t>(readIndex_)));
            outRing_.skip(skip);
            readIndex_ += skip;
            avail -= skip;
        }
        if (static_cast<int64_t>(readIndex_) > start) {
            // The delay grew. In a quiet moment it stays quiet that much longer.
            const int k = static_cast<int>(std::min<int64_t>(static_cast<int64_t>(readIndex_) - start, n - firstWet));
            if (waiting_) {
                underrunSamples.fetch_add(static_cast<uint64_t>(k), std::memory_order_relaxed);
                hushTo = firstWet += k;
            } else {
                have = k;
                std::fill_n(wet + firstWet, have, 0.0f);
            }
        }
        if (static_cast<int64_t>(readIndex_) == start + have) {
            const int more = static_cast<int>(std::min<size_t>(avail, static_cast<size_t>(n - firstWet - have)));
            outRing_.read(wet + firstWet + have, static_cast<size_t>(more));
            readIndex_ += static_cast<uint64_t>(more);
            avail -= static_cast<size_t>(more);
            have += more;
        }
        // How much is ready beyond this block (less than none: too late).
        if (inputCalm_ < static_cast<int64_t>(sr_)) {
            spoken_ += n;
            spokenSince_ += n;
            if (spokenSince_ > 0) spare_[0] = std::min(spare_[0], static_cast<int64_t>(readIndex_ + avail) - (w0 + n));
            if ((spokenHere_ += n) >= static_cast<int64_t>(sr_ * 60.0)) {
                spare_[1] = spare_[0];
                spare_[0] = kUnknown;
                spokenHere_ = 0;
            }
        }
        const int missing = (n - firstWet) - have;
        sinceLate_ += n;
        if (missing > 0) {
            underrunSamples.fetch_add(static_cast<uint64_t>(missing), std::memory_order_relaxed);
            if (!isLate_) lateTimes_ = sinceLate_ < static_cast<int64_t>(sr_ * kAgainSeconds) ? lateTimes_ + 1 : 1;
            isLate_ = true;
            sinceLate_ = 0;
            // The second one: the delay grows now, not in the next pause.
            if (!offline && (waiting_ || lateTimes_ >= 2)) growBy = wantedDelay() - latency_;
            if (growBy >= static_cast<int>(sr_ * kStepSeconds)) hushFrom = firstWet + have;
        } else if (have > 0) {
            isLate_ = waiting_ = false;
        }
    }
    int skipped = 0;
    for (int i = 0; i < n; ++i) {
        // NaN marks what the overloaded worker left out.
        bool haveWet = i >= firstWet && i < firstWet + have;
        if (haveWet && !(wet[i] == wet[i])) {
            haveWet = false;
            ++skipped;
        }
        const float target = haveWet ? mix : 0.0f;
        wetGain_ = target > wetGain_ ? std::min(target, wetGain_ + step) : std::max(target, wetGain_ - step);
        inGain_ = active ? std::min(1.0f, inGain_ + step) : std::max(0.0f, inGain_ - step);
        if (i < hushTo || i >= hushFrom) insteadGain_ = std::max(0.0f, insteadGain_ - step);
        else if (!haveWet || wetGain_ >= target) insteadGain_ = std::min(1.0f, insteadGain_ + step);
        if (haveWet) lastWet_ = wet[i]; // (otherwise it fades out from where it stopped)
        const float w = lastWet_;
        for (int c = 0; c < numCh; ++c) {
            const float now = instead_[c][static_cast<size_t>(i)] * (1.0f - wetGain_) * insteadGain_ + w * wetGain_;
            ch[c][i] = ch[c][i] * (1.0f - inGain_) + now * inGain_;
        }
    }
    if (skipped > 0) underrunSamples.fetch_add(static_cast<uint64_t>(skipped), std::memory_order_relaxed);
    if (hushFrom < n) {
        changeDelay(growBy);
        waiting_ = true;
    } else if (synced && !offline) {
        adaptDelay(ch[0], n);
    }
}

void PieceStream::setPiece(int piece, double run) {
    // The delay must leave room for a run: 1.5x its time to begin with
    // (adaptDelay then sees what it really takes).
    margin_ = static_cast<int>(std::max(piece * 0.25 + sr_ * 0.06, 1.5 * run * sr_ + sr_ * 0.03));
    minLatency_ = piece + margin_.load() + wetOffset_.load();
    if (piece_.exchange(piece) > piece) shorter_.fetch_add(1);
}

void PieceStream::start(int piece, double lag, double run) {
    wetOffset_ = static_cast<int>(std::lround(lag));
    setPiece(piece, run);
    startLatency_ = minLatency_.load();
    starts_.fetch_add(1);
    active_.store(true, std::memory_order_release);
}

void PieceStream::stop() {
    active_ = false;
    piece_ = 0;
}

bool PieceStream::restarted() {
    const uint64_t request = syncRequest_.load(std::memory_order_acquire);
    if (request == syncAck_.load(std::memory_order_relaxed)) return false;
    inRing_.skip(inRing_.readAvailable());
    syncAck_.store(request, std::memory_order_release);
    return true;
}

bool PieceStream::next(std::vector<float>& piece, size_t* leftOut) {
    const size_t want = static_cast<size_t>(piece_.load()), waiting = inRing_.readAvailable();
    *leftOut = 0;
    if (want == 0 || waiting < want || syncRequest_.load() != syncAck_.load()) return false;
    // What waits longer than the delay can no longer be played in time (the
    // audio thread would throw it away), so skip to the newest piece instead
    // of working through a stale backlog. What is left out is marked (NaN):
    // something else is heard there.
    if (waiting > want + static_cast<size_t>(std::max(0, latencyPub_.load()))) {
        size_t left = *leftOut = waiting - want;
        inRing_.skip(left);
        skippedSamples.fetch_add(left);
        float marks[256];
        std::fill(std::begin(marks), std::end(marks), std::numeric_limits<float>::quiet_NaN());
        while (left > 0 && outRing_.writeAvailable() > 0) {
            const size_t k = std::min<size_t>(left, 256);
            outRing_.write(marks, k);
            left -= k;
        }
    }
    piece.resize(want);
    inRing_.read(piece.data(), want);
    return true;
}

void PieceStream::put(const float* x, int n) {
    if (n > 0 && outRing_.writeAvailable() >= static_cast<size_t>(n)) outRing_.write(x, static_cast<size_t>(n));
}

} // namespace echo::ai
