// A whole audio path in simulated time: a microphone that delivers packets,
// the engine's pacing, headphones in shared mode (they set the pace) and a
// virtual cable in exclusive mode. Every device has its own clock, and every
// thread wakes up late in the way measured on real PCs, plus optional hiccups.
//
// The sources, sinks, pacing and device feeds are Echo's own; only Windows'
// side is simulated. The microphone "hears" a ramp that encodes the time of
// capture, so each sample that reaches a device shows its own delay.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <queue>
#include <random>
#include <vector>

#include "core/BlockClock.h"
#include "core/CaptureFeed.h"
#include "core/RenderFeed.h"
#include "core/Sinks.h"
#include "core/Sources.h"

namespace echo::test {

class SimPath {
public:
    struct Hiccup {
        double at, length; // seconds
    };
    struct Setup {
        int block = 256;
        double seconds = 60.0;
        uint32_t seed = 1;
        // Wake-up delays: usually up to `usual`; one in `rareOneIn` is later by
        // an exponentially distributed time (mean `rareScale`).
        double usual = 0.00065, rareOneIn = 100, rareScale = 0.00043;
        double blockCost = 0.0004; // time to process a block
        double micPpm = 40, phonesPpm = -30, cablePpm = 80;
        std::vector<Hiccup> everything; // no thread runs
        std::vector<Hiccup> engine;     // the engine thread does not run
        std::vector<Hiccup> microphone; // packets arrive late
        std::vector<Hiccup> phones;     // the headphones stop taking audio
        std::vector<double> lostPackets;
    };
    struct Result {
        int micGaps = 0, cableGaps = 0, phonesGaps = 0; // covered by GapFiller
        int lateFills = 0;        // the cable's buffer was not filled in time
        int skippedBlocks = 0;
        double silence = 0.0;     // seconds without sound at the cable
        std::vector<float> delay; // seconds, microphone to cable, every 1/3 ms
        // Average delay between two times.
        double meanDelay(double from, double to) const {
            const size_t a = std::min(delay.size(), static_cast<size_t>(from * 3000));
            const size_t b = std::min(delay.size(), static_cast<size_t>(to * 3000));
            double sum = 0.0;
            size_t n = 0;
            for (size_t i = a; i < b; ++i)
                if (delay[i] > 0.0f) {
                    sum += delay[i];
                    ++n;
                }
            return n ? sum / static_cast<double>(n) : 0.0;
        }
        int gaps() const { return micGaps + cableGaps + phonesGaps + lateFills; }
    };

    static Result run(const Setup& setup) { return SimPath(setup).go(); }

private:
    static constexpr double kRate = 48000.0;
    static constexpr int kMicPacket = 480, kPhonesPeriod = 480, kCablePeriod = 240;

    struct Mic final : CaptureEndpoint {
        SpscRing<float> data{96000};
        std::string name = "microphone";
        CaptureFeed feed;
        const double* now = nullptr;
        Mic() { feed.prepare(1, kRate); }
        int channels() const override { return 1; }
        int sampleRate() const override { return 48000; }
        int periodFrames() const override { return kMicPacket; }
        SpscRing<float>& ring() override { return data; }
        EndpointStatus status() const override { return EndpointStatus::Running; }
        bool isSparse() const override { return false; }
        double deviceLatencySeconds() const override { return 0.01; }
        const std::string& describe() const override { return name; }
        bool flowStamp(FlowStamp& out) const override { return feed.flowStamp(out); }
        double flowClockNow() const override { return *now; }
    };
    struct Out final : RenderEndpoint {
        SpscRing<float> data{192000};
        std::string name = "output";
        RenderFeed reader;
        const double* now = nullptr;
        int period;
        Out(int periodFrames, int slack) : period(periodFrames) { reader.prepare(2, kRate, slack); }
        int channels() const override { return 2; }
        int sampleRate() const override { return 48000; }
        int periodFrames() const override { return period; }
        SpscRing<float>& ring() override { return data; }
        EndpointStatus status() const override { return EndpointStatus::Running; }
        double deviceLatencySeconds() const override { return 0.01; }
        const std::string& describe() const override { return name; }
        void setWakeTarget(WakeTarget*, int) override {}
        RenderFeed* feed() override { return &reader; }
        double flowClockNow() const override { return *now; }
    };

    enum Thread { MicThread, PhonesThread, CableThread, EngineThread };
    enum Kind { MicPacket, PhonesPeriod, PhonesService, CablePeriod, CableService, EngineWake, EngineDone };
    struct Event {
        double t;
        Kind kind;
        uint64_t order;
        bool operator<(const Event& o) const { return t != o.t ? t > o.t : order > o.order; }
    };

    explicit SimPath(const Setup& s) : s_(s), rng_(s.seed) {}

    void at(double t, Kind kind) { events_.push(Event{t, kind, order_++}); }
    static bool inside(const std::vector<Hiccup>& list, double& t) {
        for (const Hiccup& h : list)
            if (t >= h.at && t < h.at + h.length) {
                t = h.at + h.length;
                return true;
            }
        return false;
    }
    // When a thread that is signalled at `t` actually runs.
    double wake(Thread th, double t) {
        std::uniform_real_distribution<double> usual(0.0001, s_.usual), dice(0.0, s_.rareOneIn);
        t += usual(rng_);
        if (dice(rng_) < 1.0) t += std::exponential_distribution<double>(1.0 / s_.rareScale)(rng_);
        while (inside(s_.everything, t) || (th == EngineThread && inside(s_.engine, t)) ||
               (th == MicThread && inside(s_.microphone, t))) {}
        return t;
    }

    // Time of capture <-> sample value (repeats every 4 s).
    static float encode(double t) { return static_cast<float>(0.25 + 0.5 * (t / 4.0 - std::floor(t / 4.0))); }
    static double delayOf(float v, double played) {
        double t = (std::floor(played / 4.0) + (v - 0.25) / 0.5) * 4.0;
        if (t > played) t -= 4.0;
        return played - t;
    }

    Result go() {
        double now = 0.0;
        auto mic = std::make_shared<Mic>();
        auto phones = std::make_shared<Out>(kPhonesPeriod, kPhonesPeriod);
        auto cable = std::make_shared<Out>(kCablePeriod, 0);
        mic->now = phones->now = cable->now = &now;
        const double blockSec = s_.block / kRate;
        DeviceCaptureSource src(mic);
        DeviceRenderSink toPhones(phones), toCable(cable);
        src.prepare(kRate, s_.block, blockSec);
        toPhones.prepare(kRate, s_.block, blockSec);
        toCable.prepare(kRate, s_.block, blockSec);
        toPhones.setMaster(true, nullptr);

        const double micPeriod = kMicPacket / (kRate * (1.0 + s_.micPpm * 1e-6));
        const double phonesPeriod = kPhonesPeriod / (kRate * (1.0 + s_.phonesPpm * 1e-6));
        const double cablePeriod = kCablePeriod / (kRate * (1.0 + s_.cablePpm * 1e-6));
        uint64_t packets = 0, phonesCount = 0, cableCount = 0;
        int queued = kPhonesPeriod; // frames in the headphones' Windows buffer
        std::vector<float> next(2 * kCablePeriod, 0.0f), buf(8 * kPhonesPeriod);
        bool filled = false, phonesBusy = false, cableBusy = false, resync = false, lost = false;
        double pace = 1.0;
        BlockClock clock;
        clock.start(blockSec, 0.0);
        Result r;
        const double settled = 1.0;

        at(wake(MicThread, micPeriod), MicPacket);
        at(0.0021, PhonesPeriod);
        at(0.0008, CablePeriod);
        at(0.0001, EngineWake);
        while (!events_.empty()) {
            const Event e = events_.top();
            events_.pop();
            now = e.t;
            if (now > s_.seconds) break;
            switch (e.kind) {
            case MicPacket: // every packet that is complete by now
                for (; static_cast<double>(packets + 1) * micPeriod <= now; ++packets) {
                    const double t0 = static_cast<double>(packets) * micPeriod;
                    if (std::any_of(s_.lostPackets.begin(), s_.lostPackets.end(),
                                    [&](double t) { return t >= t0 && t < t0 + micPeriod; })) {
                        lost = true;
                        continue;
                    }
                    float pkt[kMicPacket];
                    for (int i = 0; i < kMicPacket; ++i) pkt[i] = encode(t0 + i * micPeriod / kMicPacket);
                    mic->feed.write(mic->data, pkt, kMicPacket, packets * kMicPacket, lost, now, mic->stats);
                    lost = false;
                }
                at(std::max(now, wake(MicThread, static_cast<double>(packets + 1) * micPeriod)), MicPacket);
                break;
            case PhonesPeriod: { // Windows takes one period of what is queued
                double t = now;
                if (inside(s_.phones, t)) { // the device is stuck
                    at(t, PhonesPeriod);
                    break;
                }
                queued = std::max(0, queued - kPhonesPeriod);
                ++phonesCount;
                at(std::max(now + 0.5 * phonesPeriod, 0.0021 + static_cast<double>(phonesCount) * phonesPeriod), PhonesPeriod);
                if (!phonesBusy) at(wake(PhonesThread, now), PhonesService);
                phonesBusy = true;
                break;
            }
            case PhonesService:
                phonesBusy = false;
                queued += phones->reader.read(phones->data, buf.data(), std::max(0, 2 * kPhonesPeriod - queued),
                                              std::max(0, kPhonesPeriod - queued), queued, now, phones->stats);
                break;
            case CablePeriod: // the buffer filled last starts playing
                if (!filled && now > settled) ++r.lateFills;
                for (int i = 0; i < kCablePeriod; i += 16) {
                    const double t = now + i / kRate;
                    const float v = filled ? next[2 * static_cast<size_t>(i)] : 0.0f;
                    r.delay.push_back(v > 0.1f ? static_cast<float>(delayOf(v, t)) : 0.0f);
                    if (v <= 0.1f && now > settled) r.silence += 16.0 / kRate;
                }
                filled = false;
                ++cableCount;
                at(0.0008 + static_cast<double>(cableCount) * cablePeriod, CablePeriod);
                if (!cableBusy) at(wake(CableThread, now), CableService);
                cableBusy = true;
                break;
            case CableService:
                cableBusy = false;
                cable->reader.read(cable->data, next.data(), kCablePeriod, kCablePeriod, 0, now, cable->stats);
                filled = true;
                break;
            case EngineWake: // as in Engine::threadMain
                if (const double wait = clock.wait(now); wait > 0.0) {
                    at(wake(EngineThread, now + wait), EngineWake);
                    break;
                }
                if (const int n = clock.skipMissed(now)) {
                    r.skippedBlocks += n;
                    resync = true;
                }
                if (resync) src.resync();
                src.setPace(pace);
                src.pull(s_.block);
                at(now + s_.blockCost, EngineDone);
                break;
            case EngineDone:
                for (DeviceRenderSink* k : {&toPhones, &toCable}) {
                    std::memcpy(k->left(), src.channel(0), sizeof(float) * static_cast<size_t>(s_.block));
                    std::memcpy(k->right(), src.channel(0), sizeof(float) * static_cast<size_t>(s_.block));
                    if (resync) k->resync();
                    k->setPace(pace);
                    k->push(s_.block);
                }
                resync = false;
                pace = toPhones.clockRatio();
                clock.advance(pace);
                at(now, EngineWake);
                break;
            }
        }
        r.micGaps = static_cast<int>(src.underruns.load());
        r.cableGaps = static_cast<int>(cable->stats.underruns.load());
        r.phonesGaps = static_cast<int>(phones->stats.underruns.load());
        return r;
    }

    const Setup& s_;
    std::mt19937 rng_;
    std::priority_queue<Event> events_;
    uint64_t order_ = 0;
};

} // namespace echo::test
