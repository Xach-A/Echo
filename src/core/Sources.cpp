#include "core/Sources.h"
#include "core/Simd.h"

#include <cmath>
#include <cstring>

namespace echo {

namespace {
// Spare audio an input keeps for packets that arrive late. Windows hands them
// over up to 3 ms late on an idle PC and 5-6 ms on a busy one, but 8-11 ms at
// the moment a PC gets busy, before any measurement could have told.
constexpr double kReserveSeconds = 0.010;
constexpr double kPlenty = 1e9; // spare audio: nothing to report
} // namespace

void SourceRuntime::prepare(double engineRate, int maxBlock, double blockSeconds) {
    engineRate_ = engineRate;
    maxBlock_ = maxBlock;
    blockSeconds_ = blockSeconds;
    buf_.assign(static_cast<size_t>(std::max(1, channels_)) * maxBlock, 0.0f);
}

void SourceRuntime::zero(int frames) {
    for (int c = 0; c < channels_; ++c) std::memset(channelMut(c), 0, sizeof(float) * frames);
}

// --------------------------------------------------------------------------

DeviceCaptureSource::DeviceCaptureSource(std::shared_ptr<CaptureEndpoint> endpoint,
                                         ResamplerQuality quality)
    : ep_(std::move(endpoint)), quality_(quality) {
    devCh_ = ep_ ? std::max(1, ep_->channels()) : 1;
    keepCh_ = std::min(devCh_, kMaxSourceChannels);
    channels_ = keepCh_;
    if (ep_) label = ep_->describe();
}

void DeviceCaptureSource::prepare(double engineRate, int maxBlock, double blockSeconds) {
    SourceRuntime::prepare(engineRate, maxBlock, blockSeconds);
    const double devRate = ep_ ? ep_->sampleRate() : engineRate;
    const double ratio = devRate / engineRate;
    const int maxIn = static_cast<int>(maxBlock * ratio * 1.02) + 256;
    rs_.prepare(keepCh_, ratio, maxIn, quality_);
    gap_.prepare(keepCh_, engineRate);
    in_.assign(static_cast<size_t>(maxIn) * devCh_, 0.0f);
    out_.assign(static_cast<size_t>(maxBlock) * keepCh_, 0.0f);

    period_ = ep_ ? std::max(1, ep_->periodFrames()) : 480;
    const double blockDev = maxBlock * ratio;
    const double reserve = devRate * kReserveSeconds;
    baseTarget_ = period_ + blockDev + reserve;
    untimedTarget_ = period_ + blockDev + devRate * 0.003;
    trimAt_ = devRate * 0.020 + blockDev;
    margin_.prepare(reserve, std::max(2.0 * period_, devRate * 0.020), blockSeconds);
    applyTarget();
    dc_.prepare(1.0, target_, devRate, blockSeconds);
    primed_ = short_ = false;
    tightest_ = kPlenty;
}

void DeviceCaptureSource::applyTarget() {
    target_ = (timed_ ? baseTarget_ : untimedTarget_) + margin_.extra();
    const double devRate = ep_ ? ep_->sampleRate() : engineRate_;
    marginMs.store(static_cast<float>(margin_.extra() / devRate * 1000.0), std::memory_order_relaxed);
}

double DeviceCaptureSource::latencySeconds() const {
    if (!ep_) return 0.0;
    // The level counts from the moment a sample was captured, so the packet
    // that the device latency includes is already part of it.
    return ep_->deviceLatencySeconds() + (target_ - period_ + rs_.latencyInputFrames()) / ep_->sampleRate();
}

void DeviceCaptureSource::deliver(int frames) {
    if (keepCh_ == 1) std::memcpy(channelMut(0), out_.data(), sizeof(float) * static_cast<size_t>(frames));
    else if (keepCh_ == 2) simd::deinterleave2(out_.data(), channelMut(0), channelMut(1), frames);
    else
        for (int c = 0; c < keepCh_; ++c) {
            float* dst = channelMut(c);
            for (int f = 0; f < frames; ++f) dst[f] = out_[static_cast<size_t>(f) * keepCh_ + c];
        }
    meter.analyze(channel(0), channel(keepCh_ > 1 ? 1 : 0), frames);
}

void DeviceCaptureSource::pull(int frames) {
    if (!ep_ || ep_->status() != EndpointStatus::Running) {
        zero(frames);
        primed_ = short_ = false;
        state.store(static_cast<int>(SourceState::Offline), std::memory_order_relaxed);
        return;
    }
    SpscRing<float>& ring = ep_->ring();
    const bool sparse = ep_->isSparse();
    const double devRate = ep_->sampleRate();
    int fill = static_cast<int>(ring.readAvailable() / static_cast<size_t>(devCh_));
    fillMs.store(static_cast<float>(fill / devRate * 1000.0), std::memory_order_relaxed);

    // The level as a smooth line: packets arrive in one piece, so add what the
    // device has captured since the newest one (at most one packet). That is
    // the age of the oldest waiting sample, free of the packet sawtooth, whose
    // phase wanders with the clock difference and looks like drift.
    FlowStamp st;
    const double now = ep_->flowClockNow();
    const bool stamped = ep_->flowStamp(st);
    if (!primed_) {
        timed_ = stamped;
        if (stamped) readTotal_ = st.total - std::min<uint64_t>(st.total, static_cast<uint64_t>(fill));
        applyTarget();
    }
    const double ahead =
        stamped ? std::min(static_cast<double>(st.last), std::max(0.0, now - st.time) * devRate) : 0.0;
    double level = fill;
    if (timed_ && stamped && st.total >= readTotal_) level = static_cast<double>(st.total - readTotal_) + ahead;
    const bool quiet = sparse && stamped && now - st.time > 0.05; // nothing is playing

    // The tightest moment before a packet shows how late it was. A loopback or
    // app capture also runs dry when a sound simply ends; only a packet that
    // follows shortly after means there was a hole.
    double spare = kPlenty;
    if (stamped && st.total != seenTotal_) {
        if (st.time - seenTime_ < 0.25) {
            if (sparse && tightest_ < 0.0) gaps.fetch_add(1, std::memory_order_relaxed);
            // What was lost was not late: more spare audio would not help.
            spare = tightest_ + static_cast<double>(st.made - seenMade_);
        }
        tightest_ = kPlenty;
        seenTotal_ = st.total;
        seenTime_ = st.time;
        seenMade_ = st.made;
    } else if (!stamped && !sparse) {
        spare = tightest_;
        tightest_ = kPlenty;
    }
    if (margin_.observe(spare)) applyTarget();

    auto skip = [&](double excess) {
        const int n = std::min(fill, static_cast<int>(excess));
        if (n <= 0) return;
        ring.skip(static_cast<size_t>(n) * devCh_);
        readTotal_ += static_cast<uint64_t>(n);
        fill -= n;
        level -= n;
    };

    if (!primed_) {
        if (fill <= 0 || level < target_) {
            zero(frames);
            state.store(static_cast<int>(sparse ? SourceState::Idle : SourceState::Priming), std::memory_order_relaxed);
            return;
        }
        primed_ = true;
        short_ = false;
        rs_.reset();
        gap_.reset();
        gap_.markJump(); // fades in
        skip(level - target_);
        dc_.restart();
    } else if (level > target_ + (resync_ ? 0.0 : trimAt_)) {
        // Backlog (the engine was held up): drop what is too much instead of
        // keeping the extra delay.
        skip(level - target_);
        overruns.fetch_add(1, std::memory_order_relaxed);
        gap_.markJump();
        dc_.restart();
    }

    resync_ = false;

    dc_.setTargetFill(target_);
    const double ratio = rs_.nominalRatio() * pace_ * (short_ ? dc_.ratio() : dc_.update(level));
    const int need = std::min(rs_.inputNeeded(frames, ratio), static_cast<int>(in_.size() / static_cast<size_t>(devCh_)));

    // After a gap, wait until the cushion is back (at once when the packets
    // were only late) instead of running dry again with the next packet.
    const bool resume = !short_ || (fill >= need && (quiet || level >= target_ - 0.2 * period_));
    int made = 0;
    if (resume) {
        const int got = std::min(need, fill);
        if (got > 0) {
            ring.read(in_.data(), static_cast<size_t>(got) * devCh_);
            readTotal_ += static_cast<uint64_t>(got);
            if (keepCh_ != devCh_) {
                for (int f = 0; f < got; ++f)
                    for (int c = 0; c < keepCh_; ++c)
                        in_[static_cast<size_t>(f) * keepCh_ + c] = in_[static_cast<size_t>(f) * devCh_ + c];
            }
            rs_.push(in_.data(), got);
        }
        if (short_) { // finish the repeated period first, so the sound continues in step
            made = std::min(gap_.alignFrames(), frames);
            gap_.fill(out_.data(), made);
            short_ = false;
            dc_.restart();
        }
        const int real = rs_.pull(out_.data() + static_cast<size_t>(made) * keepCh_, frames - made, ratio);
        gap_.pass(out_.data() + static_cast<size_t>(made) * keepCh_, real);
        made += real;
        tightest_ = std::min(tightest_, static_cast<double>(fill - need));
    }
    if (made < frames) {
        if (!short_) {
            short_ = true;
            shortFrames_ = 0;
            if (!sparse) underruns.fetch_add(1, std::memory_order_relaxed);
        }
        gap_.fill(out_.data() + static_cast<size_t>(made) * keepCh_, frames - made);
        shortFrames_ += frames - made;
        tightest_ = std::min(tightest_, -shortFrames_ * rs_.nominalRatio());
        // The continuation has faded out: start afresh when audio returns.
        if (shortFrames_ > engineRate_ * 0.06) primed_ = false;
    }
    deliver(frames);
    driftPpm.store(static_cast<float>(dc_.correctionPpm()), std::memory_order_relaxed);
    state.store(static_cast<int>(SourceState::Running), std::memory_order_relaxed);
}

// --------------------------------------------------------------------------

const char* const ToneSource::kWaveNames[] = {"Sine", "Square", "White noise", "Pink noise",
                                              "Log sweep", "Impulse train", "Chirp train", nullptr};

float ToneSource::chirpSample(int i, double sampleRate) {
    if (i < 0 || i >= kChirpLength) return 0.0f;
    const double t = i / sampleRate;
    const double dur = kChirpLength / sampleRate;
    const double f0 = 500.0, f1 = 8000.0;
    const double ph = 2.0 * kPiD * (f0 * t + 0.5 * (f1 - f0) / dur * t * t);
    const double w = 0.5 - 0.5 * std::cos(2.0 * kPiD * i / (kChirpLength - 1));
    return static_cast<float>(std::sin(ph) * w);
}

ToneSource::ToneSource() {
    channels_ = 2;
    label = "Test signal generator";
}

void ToneSource::prepare(double engineRate, int maxBlock, double blockSeconds) {
    channels_ = 2;
    SourceRuntime::prepare(engineRate, maxBlock, blockSeconds);
    phase_ = 0.0;
    sweepPhase_ = 0.0;
    frameCounter_ = 0;
    nextImpulse_ = 0;
}

void ToneSource::pull(int frames) {
    float* out = channelMut(0);
    if (!enabled.load(std::memory_order_relaxed)) {
        zero(frames);
        frameCounter_ += frames;
        framesGenerated.store(frameCounter_, std::memory_order_relaxed);
        state.store(static_cast<int>(SourceState::Idle), std::memory_order_relaxed);
        return;
    }
    const float gain = dbToGain(levelDb.load(std::memory_order_relaxed));
    const int w = wave.load(std::memory_order_relaxed);
    const double f = clampv(static_cast<double>(frequency.load(std::memory_order_relaxed)), 1.0,
                            engineRate_ * 0.45);
    const double inc = f / engineRate_;

    auto white = [this]() {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        return static_cast<float>(static_cast<int32_t>(rng_)) * (1.0f / 2147483648.0f);
    };

    for (int i = 0; i < frames; ++i) {
        float s = 0.0f;
        switch (w) {
        case Sine:
            s = static_cast<float>(std::sin(2.0 * kPiD * phase_));
            phase_ += inc;
            if (phase_ >= 1.0) phase_ -= 1.0;
            break;
        case Square:
            s = phase_ < 0.5 ? 1.0f : -1.0f;
            phase_ += inc;
            if (phase_ >= 1.0) phase_ -= 1.0;
            break;
        case WhiteNoise: s = white(); break;
        case PinkNoise: {
            // Paul Kellet's refined pink filter (public-domain coefficients).
            const float wv = white();
            pink_[0] = 0.99886f * pink_[0] + wv * 0.0555179f;
            pink_[1] = 0.99332f * pink_[1] + wv * 0.0750759f;
            pink_[2] = 0.96900f * pink_[2] + wv * 0.1538520f;
            pink_[3] = 0.86650f * pink_[3] + wv * 0.3104856f;
            pink_[4] = 0.55000f * pink_[4] + wv * 0.5329522f;
            pink_[5] = -0.7616f * pink_[5] - wv * 0.0168980f;
            s = (pink_[0] + pink_[1] + pink_[2] + pink_[3] + pink_[4] + pink_[5] + pink_[6] +
                 wv * 0.5362f) * 0.11f;
            pink_[6] = wv * 0.115926f;
            break;
        }
        case Sweep: {
            // Exponential 20 Hz -> 20 kHz sweep, 10 s period.
            const double t = static_cast<double>(frameCounter_ % static_cast<uint64_t>(engineRate_ * 10.0)) /
                             engineRate_;
            const double fr = 20.0 * std::pow(1000.0, t / 10.0);
            sweepPhase_ += fr / engineRate_;
            if (sweepPhase_ >= 1.0) sweepPhase_ -= std::floor(sweepPhase_);
            s = static_cast<float>(std::sin(2.0 * kPiD * sweepPhase_));
            break;
        }
        case ChirpTrain: {
            if (frameCounter_ >= nextImpulse_) {
                lastImpulseFrame.store(frameCounter_, std::memory_order_relaxed);
                const double period = std::max(0.1f, impulsePeriodSec.load(std::memory_order_relaxed));
                nextImpulse_ = frameCounter_ + static_cast<uint64_t>(period * engineRate_);
            }
            const uint64_t start = lastImpulseFrame.load(std::memory_order_relaxed);
            if (frameCounter_ >= start)
                s = chirpSample(static_cast<int>(std::min<uint64_t>(frameCounter_ - start, kChirpLength)), engineRate_);
            break;
        }
        case ImpulseTrain: {
            if (frameCounter_ >= nextImpulse_) {
                s = 1.0f;
                lastImpulseFrame.store(frameCounter_, std::memory_order_relaxed);
                const double period = std::max(0.05f, impulsePeriodSec.load(std::memory_order_relaxed));
                nextImpulse_ = frameCounter_ + static_cast<uint64_t>(period * engineRate_);
            }
            break;
        }
        default: break;
        }
        out[i] = s * gain;
        ++frameCounter_;
    }
    std::memcpy(channelMut(1), out, sizeof(float) * frames);
    framesGenerated.store(frameCounter_, std::memory_order_relaxed);
    meter.analyze(out, out, frames);
    state.store(static_cast<int>(SourceState::Running), std::memory_order_relaxed);
}

} // namespace echo
