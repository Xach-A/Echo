// Output sinks. Each distinct output device is one sink; every bus assigned
// to that device is summed into it once per block.
#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "core/Common.h"
#include "core/Endpoint.h"
#include "core/Meter.h"
#include "core/RenderFeed.h"
#include "core/Resampler.h"

namespace echo {

class SinkRuntime : NonCopyable {
public:
    virtual ~SinkRuntime() = default;

    virtual void prepare(double engineRate, int maxBlock, double blockSeconds);
    float* left() { return l_.data(); }
    float* right() { return r_.data(); }
    void clear(int frames) {
        std::memset(l_.data(), 0, sizeof(float) * frames);
        std::memset(r_.data(), 0, sizeof(float) * frames);
    }
    // Real-time: consume `frames` frames from left()/right().
    virtual void push(int frames) = 0;

    // Clock support (only device sinks can pace the engine): whether the
    // device runs, how much longer than nominal the next block interval
    // should be to follow it, and whether it stopped taking audio.
    virtual bool clockUsable() const { return false; }
    virtual double clockRatio() const { return 1.0; }
    virtual bool clockStalled() const { return false; }
    virtual double latencySeconds() const { return 0.0; }
    // The engine was held up and has skipped blocks: start over.
    virtual void resync() {}
    // Current block interval relative to nominal (see SourceRuntime).
    void setPace(double pace) { pace_ = pace; }

    std::string key;
    std::string label;
    MeterState meter;
    std::atomic<uint64_t> underruns{0}; // the device had no (new) audio to play
    std::atomic<uint64_t> overruns{0};
    std::atomic<float> fillMs{0.0f};
    std::atomic<float> driftPpm{0.0f};
    std::atomic<float> marginMs{0.0f}; // adaptive extra buffering after dropouts
    std::atomic<bool> online{false};

protected:
    double engineRate_ = 48000.0;
    int maxBlock_ = 0;
    double blockSeconds_ = 0.01;
    double pace_ = 1.0;
    std::vector<float> l_, r_;
};

// Feeds an output device through its ring. The audio waiting there (plus what
// the device still has to play of its last read) is held at one device period
// plus a small cushion: by the resampler, or for the clock device, which plays
// without resampling, by the pace of the engine.
class DeviceRenderSink final : public SinkRuntime {
public:
    explicit DeviceRenderSink(std::shared_ptr<RenderEndpoint> endpoint,
                              ResamplerQuality quality = ResamplerQuality::Normal);
    ~DeviceRenderSink() override;

    // Non-real-time: make this sink the engine clock (or not). `wake` is
    // signalled when the device is about to run out of audio.
    void setMaster(bool master, WakeTarget* wake);
    bool isMaster() const { return master_; }

    void prepare(double engineRate, int maxBlock, double blockSeconds) override;
    void push(int frames) override;
    void resync() override { primed_ = false; }
    bool clockUsable() const override;
    double clockRatio() const override { return clockRatio_; }
    bool clockStalled() const override;
    double latencySeconds() const override;

    RenderEndpoint* endpoint() const { return ep_.get(); }
    const std::shared_ptr<RenderEndpoint>& endpointPtr() const { return ep_; }

private:
    void applyTarget();
    double level(bool& stalled);
    void write(const float* frames, int count);
    void collect(int count, double level);

    std::shared_ptr<RenderEndpoint> ep_;
    RenderFeed* feed_ = nullptr;  // null: the endpoint reports no read times
    ResamplerQuality quality_;
    Resampler rs_;
    DriftController dc_;
    std::vector<float> stereo_;   // interleaved engine-rate input
    std::vector<float> out_;      // interleaved stereo device-rate output
    std::vector<float> dev_;      // interleaved device-channel output
    std::vector<float> held_;     // audio collected before the start
    int heldFrames_ = 0;
    int devCh_ = 2;
    std::atomic<bool> master_{false};
    WakeTarget* wake_ = nullptr;
    bool primed_ = false;
    double period_ = 480.0;       // device frames, like all levels here
    double baseTarget_ = 0.0;     // level just before a block is added
    double target_ = 0.0;         // current target (base + adaptive margin)
    double trimAt_ = 0.0;         // this far above the target audio is dropped
    double clockRatio_ = 1.0;
    AdaptiveMargin margin_;
    uint64_t writtenTotal_ = 0;   // frames written into the ring
    uint64_t lateSeen_ = 0;       // late device wake-ups already counted
};

// Collects output in memory (tests, latency probes). Preallocated; frames
// beyond capacity are counted as overruns.
class MemorySink final : public SinkRuntime {
public:
    explicit MemorySink(size_t capacityFrames) : capacity_(capacityFrames) {}
    void prepare(double engineRate, int maxBlock, double blockSeconds) override;
    void push(int frames) override;
    const std::vector<float>& leftData() const { return outL_; }
    const std::vector<float>& rightData() const { return outR_; }
    size_t written() const { return written_; }
    void rewind() { written_ = 0; }

private:
    size_t capacity_;
    size_t written_ = 0;
    std::vector<float> outL_, outR_;
};

} // namespace echo
