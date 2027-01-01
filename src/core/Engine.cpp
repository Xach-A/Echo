#include "core/Engine.h"

#include <cstring>

#include "core/BlockClock.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <avrt.h>
#include <timeapi.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace echo {

struct Engine::Impl : WakeTarget {
    HANDLE wakeEvent = nullptr;
    HANDLE stopEvent = nullptr;
    HANDLE timer = nullptr;
    bool coarseTimer = false; // no high-resolution timers (before Windows 10 1803)
    LARGE_INTEGER qpcFreq{};
    void wake() override { SetEvent(wakeEvent); }
};

Engine::Engine() : impl_(std::make_unique<Impl>()) {
    impl_->wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    impl_->stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    impl_->timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);
    if (!impl_->timer) {
        impl_->timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        impl_->coarseTimer = true;
    }
    QueryPerformanceFrequency(&impl_->qpcFreq);

    busBuf_.assign(static_cast<size_t>(kMaxBuses) * 2 * kMaxBlockSize, 0.0f);
    for (int b = 0; b < kMaxBuses; ++b) {
        acc_.l[b] = busBuf_.data() + static_cast<size_t>(b) * 2 * kMaxBlockSize;
        acc_.r[b] = acc_.l[b] + kMaxBlockSize;
    }
}

Engine::~Engine() {
    stop();
    delete current_.exchange(nullptr);
    for (auto& r : retired_) delete r.snap;
    retired_.clear();
    if (impl_->wakeEvent) CloseHandle(impl_->wakeEvent);
    if (impl_->stopEvent) CloseHandle(impl_->stopEvent);
    if (impl_->timer) CloseHandle(impl_->timer);
}

void Engine::setFormat(int sampleRate, int blockSize) {
    if (running()) return;
    sampleRate_ = clampv(sampleRate, 8000, 384000);
    blockSize_ = clampv(blockSize, 16, kMaxBlockSize);
}

WakeTarget* Engine::wakeTarget() { return impl_.get(); }

void Engine::publish(std::unique_ptr<GraphSnapshot> snapshot) {
    GraphSnapshot* old = current_.exchange(snapshot.release(), std::memory_order_acq_rel);
    if (old) retired_.push_back(Retired{old, epoch_.load(std::memory_order_acquire)});
    collectGarbage();
}

void Engine::collectGarbage() {
    if (retired_.empty()) return;
    const bool live = running();
    const uint64_t now = epoch_.load(std::memory_order_acquire);
    auto it = retired_.begin();
    while (it != retired_.end()) {
        // Two completed blocks after the swap, the engine can no longer hold
        // the old pointer.
        if (!live || now >= it->epoch + 2) {
            delete it->snap;
            it = retired_.erase(it);
        } else {
            ++it;
        }
    }
}

bool Engine::start() {
    if (running()) return true;
    stopRequested_.store(false);
    ResetEvent(impl_->stopEvent);
    running_.store(true, std::memory_order_release);
    thread_ = std::thread(&Engine::threadMain, this);
    return true;
}

void Engine::stop() {
    if (!running()) return;
    stopRequested_.store(true);
    SetEvent(impl_->stopEvent);
    if (thread_.joinable()) thread_.join();
    running_.store(false, std::memory_order_release);
    stats_.clockMode.store(static_cast<int>(ClockMode::Stopped));
    collectGarbage();
}

void Engine::processBlock() {
    GraphSnapshot* g = current_.load(std::memory_order_acquire);
    processBlockImpl(g, blockSize_);
    epoch_.fetch_add(1, std::memory_order_acq_rel);
}

void Engine::processBlockImpl(GraphSnapshot* g, int n) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    if (g) {
        try {
            for (int s = 0; s < g->numSources; ++s) {
                if (resync_) g->sources[s]->resync();
                g->sources[s]->setPace(pace_);
                g->sources[s]->pull(n);
            }

            const bool talkOpen = micGate_.load(std::memory_order_relaxed);
            bool anySolo = false;
            for (int s = 0; s < g->numStrips; ++s)
                anySolo |= g->strips[s].rt->solo.load(std::memory_order_relaxed);

            std::memset(acc_.used, 0, sizeof(acc_.used));
            for (int b = 0; b < g->numBuses; ++b) {
                const int slot = g->buses[b].slot;
                acc_.used[slot] = true;
                std::memset(acc_.l[slot], 0, sizeof(float) * n);
                std::memset(acc_.r[slot], 0, sizeof(float) * n);
            }

            for (int s = 0; s < g->numStrips; ++s) {
                StripSnap& st = g->strips[s];
                const SourceRuntime* src = st.source >= 0 ? g->sources[st.source] : nullptr;
                const SourceRuntime* ref = st.reference >= 0 ? g->sources[st.reference] : nullptr;
                st.rt->process(src, st.chain, n, anySolo, acc_, ref, talkOpen);
            }

            for (int k = 0; k < g->numSinks; ++k) g->sinks[k]->clear(n);

            for (int b = 0; b < g->numBuses; ++b) {
                BusSnap& bs = g->buses[b];
                float* l = acc_.l[bs.slot];
                float* r = acc_.r[bs.slot];
                bs.rt->process(bs.chain, l, r, n);
                if (bs.sink >= 0) {
                    float* dl = g->sinks[bs.sink]->left();
                    float* dr = g->sinks[bs.sink]->right();
                    for (int i = 0; i < n; ++i) {
                        dl[i] += l[i];
                        dr[i] += r[i];
                    }
                }
            }

            for (int t = 0; t < g->numTaps; ++t) {
                TapSnap& ts = g->taps[t];
                const float* l = nullptr;
                const float* r = nullptr;
                if (ts.kind == RecordTap::Bus && ts.index < g->numBuses) {
                    l = acc_.l[g->buses[ts.index].slot];
                    r = acc_.r[g->buses[ts.index].slot];
                } else if (ts.index < g->numStrips) {
                    StripRuntime* rt = g->strips[ts.index].rt;
                    l = ts.kind == RecordTap::StripPre ? rt->preL() : ts.kind == RecordTap::StripRaw ? rt->rawL() : rt->outL();
                    r = ts.kind == RecordTap::StripPre ? rt->preR() : ts.kind == RecordTap::StripRaw ? rt->rawR() : rt->outR();
                }
                if (!l) continue;
                float* sc = ts.tap->scratch;
                for (int i = 0; i < n; ++i) {
                    sc[2 * i] = l[i];
                    sc[2 * i + 1] = r[i];
                }
                const size_t w = ts.tap->ring.write(sc, static_cast<size_t>(n) * 2);
                ts.tap->capturedFrames.fetch_add(w / 2, std::memory_order_relaxed);
                if (w < static_cast<size_t>(n) * 2)
                    ts.tap->droppedFrames.fetch_add(n - w / 2, std::memory_order_relaxed);
            }

            for (int k = 0; k < g->numSinks; ++k) {
                if (resync_) g->sinks[k]->resync();
                g->sinks[k]->setPace(pace_);
                g->sinks[k]->push(n);
            }
            followMaster(g->masterSink >= 0 && g->masterSink < g->numSinks ? g->sinks[g->masterSink] : nullptr);
        } catch (...) {
            stats_.exceptions.fetch_add(1, std::memory_order_relaxed);
        }
    }
    resync_ = false;
    QueryPerformanceCounter(&t1);
    const double dt = static_cast<double>(t1.QuadPart - t0.QuadPart) /
                      static_cast<double>(impl_->qpcFreq.QuadPart);
    const float load = static_cast<float>(dt / (static_cast<double>(n) / sampleRate_));
    const float prev = stats_.cpuLoad.load(std::memory_order_relaxed);
    stats_.cpuLoad.store(prev + 0.05f * (load - prev), std::memory_order_relaxed);
    atomicMax(stats_.cpuPeak, load);
    stats_.blockMicros.store(static_cast<float>(dt * 1e6), std::memory_order_relaxed);
    stats_.blocks.fetch_add(1, std::memory_order_relaxed);
    framesProcessed_.fetch_add(static_cast<uint64_t>(n), std::memory_order_relaxed);
}

// Takes the pace of the next block from the clock device. While that device is
// gone or stuck, the engine carries on at the last known pace.
void Engine::followMaster(const SinkRuntime* master) {
    const bool usable = master && master->clockUsable();
    const bool stalled = usable && master->clockStalled();
    if (stalled && !stalled_) stats_.deviceStalls.fetch_add(1, std::memory_order_relaxed);
    stalled_ = stalled;
    if (usable) pace_ = master->clockRatio();
    if (running())
        stats_.clockMode.store(static_cast<int>(usable ? ClockMode::Device : ClockMode::Timer), std::memory_order_relaxed);
}

void Engine::threadMain() {
    enableFlushDenormals();
    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    if (mmcss) AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_HIGH);
    else SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    if (impl_->coarseTimer) timeBeginPeriod(1);
    BlockClock clock;
    clock.start(blockSeconds(), monotonicSeconds());
    HANDLE hs[3] = {impl_->stopEvent, impl_->timer, impl_->wakeEvent};
    while (!stopRequested_.load(std::memory_order_acquire)) {
        const double now = monotonicSeconds();
        const double wait = clock.wait(now);
        if (wait > 0.0) {
            // An output that is running low wakes us too, in case the timer is
            // late.
            LARGE_INTEGER due100ns;
            due100ns.QuadPart = -std::max<LONGLONG>(1, static_cast<LONGLONG>(wait * 1e7));
            SetWaitableTimer(impl_->timer, &due100ns, 0, nullptr, nullptr, FALSE);
            if (WaitForMultipleObjects(3, hs, FALSE, 200) == WAIT_OBJECT_0) break;
            continue;
        }
        if (const int skipped = clock.skipMissed(now)) {
            stats_.lateBlocks.fetch_add(static_cast<uint64_t>(skipped), std::memory_order_relaxed);
            resync_ = true;
        }
        processBlock();
        clock.advance(pace_);
    }
    if (impl_->coarseTimer) timeEndPeriod(1);
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    stats_.clockMode.store(static_cast<int>(ClockMode::Stopped));
}

} // namespace echo
