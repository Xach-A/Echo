#include "core/Sinks.h"
#include "core/Simd.h"

#include <cstring>

namespace echo {

namespace {
// Spare audio an output keeps for an engine that is late with a block.
constexpr double kReserveSeconds = 0.005;
} // namespace

void SinkRuntime::prepare(double engineRate, int maxBlock, double blockSeconds) {
    engineRate_ = engineRate;
    maxBlock_ = maxBlock;
    blockSeconds_ = blockSeconds;
    l_.assign(maxBlock, 0.0f);
    r_.assign(maxBlock, 0.0f);
}

// --------------------------------------------------------------------------

DeviceRenderSink::DeviceRenderSink(std::shared_ptr<RenderEndpoint> endpoint, ResamplerQuality quality)
    : ep_(std::move(endpoint)), quality_(quality) {
    if (!ep_) return;
    devCh_ = std::max(1, ep_->channels());
    feed_ = ep_->feed();
    label = ep_->describe();
}

DeviceRenderSink::~DeviceRenderSink() {
    if (ep_) ep_->setWakeTarget(nullptr, 0);
}

void DeviceRenderSink::setMaster(bool master, WakeTarget* wake) {
    master_ = master;
    wake_ = wake;
    // Half the cushion left after a device read: the engine is late.
    if (ep_) ep_->setWakeTarget(wake, wake ? static_cast<int>(0.5 * (baseTarget_ - period_)) : 0);
}

void DeviceRenderSink::prepare(double engineRate, int maxBlock, double blockSeconds) {
    SinkRuntime::prepare(engineRate, maxBlock, blockSeconds);
    const double devRate = ep_ ? ep_->sampleRate() : engineRate;
    const double ratio = engineRate / devRate; // in (engine) per out (device)
    rs_.prepare(2, ratio, maxBlock, quality_);
    stereo_.assign(static_cast<size_t>(maxBlock) * 2, 0.0f);
    const int maxOut = static_cast<int>(maxBlock / ratio * 1.02) + 256;
    out_.assign(static_cast<size_t>(maxOut) * 2, 0.0f);
    dev_.assign(static_cast<size_t>(maxOut) * devCh_, 0.0f);

    period_ = ep_ ? std::max(1, ep_->periodFrames()) : 480;
    const double blockDev = maxBlock / ratio;
    const double reserve = devRate * kReserveSeconds;
    // The device takes a period at a time; the cushion on top covers an engine
    // that is late with a block, and so does audio queued inside the device.
    // Without read times the level looks lower by up to a period.
    baseTarget_ = feed_ ? period_ + std::max(devRate * 0.001, reserve - 0.5 * feed_->slackFrames())
                        : period_ + blockDev + devRate * 0.002;
    trimAt_ = devRate * 0.020 + blockDev;
    const double maxMargin = std::max(2.0 * period_, devRate * 0.020);
    margin_.prepare(reserve, maxMargin, blockSeconds);
    applyTarget();
    dc_.prepare(1.0, target_, devRate, blockSeconds); // a correction of the nominal ratio, or of the pace
    held_.assign(static_cast<size_t>(baseTarget_ + maxMargin + 2 * maxOut) * devCh_, 0.0f);
    heldFrames_ = 0;
    clockRatio_ = 1.0;
    primed_ = false;
    if (ep_) lateSeen_ = ep_->stats.late.load();
    setMaster(master_, wake_);
}

void DeviceRenderSink::applyTarget() {
    target_ = baseTarget_ + margin_.extra();
    const double devRate = ep_ ? ep_->sampleRate() : engineRate_;
    marginMs.store(static_cast<float>(margin_.extra() / devRate * 1000.0), std::memory_order_relaxed);
}

bool DeviceRenderSink::clockUsable() const {
    return master_ && ep_ && ep_->status() == EndpointStatus::Running;
}

bool DeviceRenderSink::clockStalled() const {
    FlowStamp st;
    return feed_ && feed_->flowStamp(st) &&
           ep_->flowClockNow() - st.time > 0.020 + 3.0 * period_ / ep_->sampleRate();
}

double DeviceRenderSink::latencySeconds() const {
    if (!ep_) return 0.0;
    return ep_->deviceLatencySeconds() + target_ / ep_->sampleRate() + rs_.latencyInputFrames() / engineRate_;
}

// Frames the device can play before it needs one that is written now. A
// smooth line: the ring empties in device periods, so what the device still
// has to play of its last read is added.
double DeviceRenderSink::level(bool& stalled) {
    const SpscRing<float>& ring = ep_->ring();
    auto fill = [&] { return ring.size() / static_cast<size_t>(devCh_); };
    size_t frames = fill();
    fillMs.store(static_cast<float>(static_cast<double>(frames) / ep_->sampleRate() * 1000.0), std::memory_order_relaxed);
    stalled = false;
    if (!feed_) return static_cast<double>(frames);
    FlowStamp st;
    if (!feed_->flowStamp(st)) return -1e9; // the device has not started yet
    if (!primed_) {
        // Line this side's count up with the device thread's.
        frames = fill();
        for (FlowStamp again; feed_->flowStamp(again) && again.total != st.total; frames = fill()) st = again;
        writtenTotal_ = st.total + frames;
    }
    const double since = std::max(0.0, ep_->flowClockNow() - st.time) * ep_->sampleRate();
    stalled = since > 3.0 * period_ + 0.020 * ep_->sampleRate();
    return static_cast<double>(static_cast<int64_t>(writtenTotal_ - st.total)) + st.last - since;
}

void DeviceRenderSink::write(const float* frames, int count) {
    const size_t want = static_cast<size_t>(count) * devCh_;
    const size_t wrote = ep_->ring().write(frames, want);
    writtenTotal_ += wrote / static_cast<size_t>(devCh_);
    if (wrote < want) overruns.fetch_add(1, std::memory_order_relaxed);
}

// Before the start, and after a long hold-up: collects blocks until the device
// can play on without a break, then hands them over in one go. If a sound was
// playing, the device thread is continuing it meanwhile.
void DeviceRenderSink::collect(int count, double level) {
    const bool enough = level + heldFrames_ >= target_;
    // The oldest audio goes: what is more than enough, or than fits.
    int drop = heldFrames_ + count - static_cast<int>(held_.size() / static_cast<size_t>(devCh_));
    if (enough) drop = std::max(drop, static_cast<int>(clampv(level + heldFrames_ - target_, 0.0, static_cast<double>(heldFrames_))));
    if (drop > 0) {
        heldFrames_ -= drop;
        std::memmove(held_.data(), held_.data() + static_cast<size_t>(drop) * devCh_,
                     sizeof(float) * static_cast<size_t>(heldFrames_) * devCh_);
    }
    std::memcpy(held_.data() + static_cast<size_t>(heldFrames_) * devCh_, dev_.data(),
                sizeof(float) * static_cast<size_t>(count) * devCh_);
    heldFrames_ += count;
    if (!enough) return;
    write(held_.data(), heldFrames_);
    heldFrames_ = 0;
    if (feed_) feed_->takeHeadroom();
    dc_.restart();
    primed_ = true;
}

void DeviceRenderSink::push(int frames) {
    meter.analyze(l_.data(), r_.data(), frames);
    if (!ep_ || ep_->status() != EndpointStatus::Running) {
        online.store(false, std::memory_order_relaxed);
        primed_ = false;
        heldFrames_ = 0;
        return;
    }
    online.store(true, std::memory_order_relaxed);
    if (const uint64_t late = ep_->stats.late.load(std::memory_order_relaxed); late != lateSeen_) {
        underruns.fetch_add(late - lateSeen_, std::memory_order_relaxed);
        lateSeen_ = late;
    }
    if (feed_ && primed_) {
        // What the device had to spare at its reads since the last block.
        const int spare = feed_->takeHeadroom();
        if (spare < 0) {
            underruns.fetch_add(1, std::memory_order_relaxed);
            dc_.restart(); // the gap was filled, so the level has moved up
        }
        if (margin_.observe(spare)) applyTarget();
    }
    bool stalled = false;
    const double lev = level(stalled);
    if (primed_) {
        if (lev > target_ + trimAt_) {
            // Audio piled up while the device was not taking any. Drop what
            // is too much instead of keeping the extra delay.
            const bool drop = stalled || !feed_; // this block: nobody is there to drop older audio
            const bool trim = !drop && !feed_->trimPending();
            if (drop || trim) overruns.fetch_add(1, std::memory_order_relaxed);
            if (trim) feed_->requestTrim(static_cast<int>(lev - target_));
            dc_.restart();
            if (drop) return;
        } else if (!stalled && (feed_ || !master_)) {
            dc_.setTargetFill(target_);
            dc_.update(lev);
        }
    }
    const double ratio = rs_.nominalRatio() * (master_ ? 1.0 : dc_.ratio() / pace_);
    clockRatio_ = master_ ? dc_.ratio() : 1.0;
    driftPpm.store(static_cast<float>(dc_.correctionPpm()), std::memory_order_relaxed);

    simd::interleave2(l_.data(), r_.data(), stereo_.data(), frames);
    rs_.push(stereo_.data(), frames);
    const int n = rs_.pull(out_.data(), static_cast<int>(out_.size() / 2), ratio);

    const float* o = out_.data();
    float* d = dev_.data();
    if (devCh_ == 2) {
        std::memcpy(d, o, sizeof(float) * static_cast<size_t>(n) * 2);
    } else if (devCh_ == 1) {
        for (int i = 0; i < n; ++i) d[i] = 0.5f * (o[2 * i] + o[2 * i + 1]);
    } else {
        for (int i = 0; i < n; ++i) {
            float* f = d + static_cast<size_t>(i) * devCh_;
            f[0] = o[2 * i];
            f[1] = o[2 * i + 1];
            for (int c = 2; c < devCh_; ++c) f[c] = 0.0f;
        }
    }
    if (primed_) write(d, n);
    else collect(n, lev);
}

// --------------------------------------------------------------------------

void MemorySink::prepare(double engineRate, int maxBlock, double blockSeconds) {
    SinkRuntime::prepare(engineRate, maxBlock, blockSeconds);
    outL_.assign(capacity_, 0.0f);
    outR_.assign(capacity_, 0.0f);
    written_ = 0;
    online.store(true);
}

void MemorySink::push(int frames) {
    meter.analyze(l_.data(), r_.data(), frames);
    const size_t n = std::min(static_cast<size_t>(frames), capacity_ - written_);
    std::memcpy(outL_.data() + written_, l_.data(), sizeof(float) * n);
    std::memcpy(outR_.data() + written_, r_.data(), sizeof(float) * n);
    written_ += n;
    if (n < static_cast<size_t>(frames)) overruns.fetch_add(1, std::memory_order_relaxed);
}

} // namespace echo
