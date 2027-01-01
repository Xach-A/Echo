// Device-agnostic endpoint interfaces. The engine talks to capture and render
// devices only through these, which keeps the engine testable with fake
// devices and keeps all WASAPI code in src/audio.
//
// An endpoint object has a fixed format for its whole lifetime. If a device
// changes format or disappears, the platform layer creates a new object and
// the session controller swaps it in; the engine never reconfigures streams.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "core/SpscRing.h"

namespace echo {

enum class EndpointStatus : int {
    Starting = 0,
    Running = 1,
    Lost = 2,     // device removed / invalidated; will be reopened
    Error = 3,    // failed to open or fatal stream error
    Stopped = 4,
};

const char* endpointStatusName(EndpointStatus s);

struct EndpointStats {
    std::atomic<uint64_t> frames{0};         // frames moved by the device thread
    std::atomic<uint64_t> underruns{0};      // render: ring empty when device needed data
    std::atomic<uint64_t> overruns{0};       // capture: ring full, data dropped
    std::atomic<uint64_t> discontinuities{0};// device-reported glitches
    std::atomic<uint64_t> late{0};           // render: the device thread woke up too late (audible)
    std::atomic<uint64_t> wakeups{0};
};

// Timing of the device thread's newest ring transfer: total frames moved so
// far, the size of the newest transfer and when it happened. With it the
// engine can estimate the buffer level as a smooth line instead of the
// packet sawtooth, so clock-drift control reacts to real drift only (not to
// the phase between device packets and engine blocks).
// Capture: `last` is the newest packet. Render: the frames the device could
// play after its newest read before it needs the next frame of the ring.
struct FlowStamp {
    uint64_t total = 0;
    int32_t last = 0;
    double time = 0.0; // seconds on the endpoint's flow clock
    uint64_t made = 0; // capture: how many of `total` stand in for lost audio
};

// Single-writer, lock-free publication of a FlowStamp (sequence lock).
class FlowStampCell {
public:
    void publish(uint64_t total, int32_t last, double time, uint64_t made = 0) {
        const uint32_t s = seq_.load(std::memory_order_relaxed);
        seq_.store(s + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        total_.store(total, std::memory_order_relaxed);
        last_.store(last, std::memory_order_relaxed);
        time_.store(time, std::memory_order_relaxed);
        made_.store(made, std::memory_order_relaxed);
        seq_.store(s + 2, std::memory_order_release);
    }
    bool read(FlowStamp& out) const {
        for (int tries = 0; tries < 4; ++tries) {
            const uint32_t s1 = seq_.load(std::memory_order_acquire);
            if (s1 & 1u) continue;
            out.total = total_.load(std::memory_order_relaxed);
            out.last = last_.load(std::memory_order_relaxed);
            out.time = time_.load(std::memory_order_relaxed);
            out.made = made_.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (seq_.load(std::memory_order_relaxed) == s1) return s1 != 0;
        }
        return false;
    }

private:
    std::atomic<uint32_t> seq_{0};
    std::atomic<uint64_t> total_{0};
    std::atomic<int32_t> last_{0};
    std::atomic<double> time_{0.0};
    std::atomic<uint64_t> made_{0};
};

// Something the engine can be woken through (an output is running low).
struct WakeTarget {
    virtual ~WakeTarget() = default;
    virtual void wake() = 0;
};

class CaptureEndpoint {
public:
    virtual ~CaptureEndpoint() = default;
    virtual int channels() const = 0;
    virtual int sampleRate() const = 0;
    virtual int periodFrames() const = 0;
    // Interleaved float samples at the device rate, written by the device
    // thread and read by the engine thread.
    virtual SpscRing<float>& ring() = 0;
    virtual EndpointStatus status() const = 0;
    // Loopback-style sources deliver no packets while nothing is playing;
    // running dry is then silence, not an error.
    virtual bool isSparse() const = 0;
    virtual double deviceLatencySeconds() const = 0;
    virtual const std::string& describe() const = 0;
    // Why the stream failed (status Error), if known.
    virtual std::string lastError() const { return {}; }
    // Newest packet written into ring() (false if not available) and the
    // current time on the same clock.
    virtual bool flowStamp(FlowStamp& /*out*/) const { return false; }
    virtual double flowClockNow() const { return 0.0; }
    EndpointStats stats;
};

class RenderFeed;

class RenderEndpoint {
public:
    virtual ~RenderEndpoint() = default;
    virtual int channels() const = 0;
    virtual int sampleRate() const = 0;
    virtual int periodFrames() const = 0;
    // Interleaved float samples at the device rate, written by the engine
    // thread and consumed by the device thread.
    virtual SpscRing<float>& ring() = 0;
    virtual EndpointStatus status() const = 0;
    virtual double deviceLatencySeconds() const = 0;
    virtual const std::string& describe() const = 0;
    // After consuming data, if the ring holds fewer than `thresholdFrames`
    // frames (the engine is late), the device thread calls target->wake().
    virtual void setWakeTarget(WakeTarget* target, int thresholdFrames) = 0;
    // Why the stream failed (status Error), if known.
    virtual std::string lastError() const { return {}; }
    // Whether the stream holds its device in exclusive mode (it may have
    // been asked to and fallen back to shared mode).
    virtual bool isExclusive() const { return false; }
    // The device thread's side of ring(): read times, spare audio, gaps
    // (null if the endpoint does not report them), and the clock it uses.
    virtual RenderFeed* feed() { return nullptr; }
    virtual double flowClockNow() const { return 0.0; }
    EndpointStats stats;
};

} // namespace echo
