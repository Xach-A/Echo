// How the engine keeps audio flowing: pacing, device buffers, late threads and
// hiding short gaps.
#include "doctest/doctest.h"

#include <cmath>
#include <random>
#include <vector>

#include "SimPath.h"
#include "core/BlockClock.h"
#include "core/CaptureFeed.h"
#include "core/GapFiller.h"
#include "core/RenderFeed.h"
#include "core/Resampler.h"

using namespace echo;
using echo::test::SimPath;

namespace {

// A voice-like test sound: a 140 Hz pulse-shaped wave with a slow swell.
std::vector<float> voicedSound(size_t n, double hz = 140.0) {
    std::vector<float> x(n);
    for (size_t i = 0; i < n; ++i) {
        const double p = 2.0 * 3.14159265358979 * hz * static_cast<double>(i) / 48000.0;
        double v = 0.0;
        for (int h = 1; h <= 12; ++h) v += std::sin(h * p + 0.3 * h * h) / h;
        x[i] = static_cast<float>(0.2 * v * (1.0 + 0.2 * std::sin(p / 70.0)));
    }
    return x;
}

double rmsError(const std::vector<float>& a, const std::vector<float>& b, size_t from, size_t to) {
    double e = 0.0;
    for (size_t i = from; i < to; ++i) e += (a[i] - b[i]) * static_cast<double>(a[i] - b[i]);
    return std::sqrt(e / static_cast<double>(to - from));
}

float largestStep(const std::vector<float>& x, size_t from, size_t to) {
    float m = 0.0f;
    for (size_t i = from + 1; i < to; ++i) m = std::max(m, std::fabs(x[i] - x[i - 1]));
    return m;
}

} // namespace

TEST_CASE("pacing: blocks are evenly spaced, short hold-ups are made up for, long ones skipped") {
    BlockClock c;
    c.start(0.005, 100.0);
    CHECK(c.wait(100.0) == doctest::Approx(0.0));
    c.advance(1.0);
    CHECK(c.wait(100.001) == doctest::Approx(0.004)); // however late the block was
    c.advance(1.0002);                                // the clock device runs slower
    CHECK(c.wait(100.0) == doctest::Approx(0.010001));
    // 12 ms late: nothing is skipped, the missed blocks are simply due.
    CHECK(c.skipMissed(100.022001) == 0);
    CHECK(c.wait(100.022001) < -0.010);
    // 60 ms late: whole blocks are skipped, the rhythm stays.
    CHECK(c.skipMissed(100.070001) == 12);
    CHECK(c.wait(100.070001) == doctest::Approx(0.0));
}

TEST_CASE("gaps: a short hole in a voice is filled by its own waveform, without clicks") {
    const std::vector<float> clean = voicedSound(48000);
    const float normalStep = largestStep(clean, 0, clean.size());
    for (const int hole : {144, 480}) { // 3 and 10 ms
        GapFiller g;
        g.prepare(1, 48000.0);
        std::vector<float> filled = clean, zeros = clean;
        const size_t at = 24000;
        const size_t end = at + static_cast<size_t>(hole);
        std::fill(filled.begin() + 24000, filled.begin() + static_cast<long>(end), 9.0f); // must be overwritten
        std::fill(zeros.begin() + 24000, zeros.begin() + static_cast<long>(end), 0.0f);
        for (size_t i = 0; i < at; i += 240) g.pass(&filled[i], 240);
        g.fill(&filled[at], 96); // in two pieces, as device periods come
        g.fill(&filled[at + 96], hole - 96);
        CHECK(g.filling());
        g.pass(&filled[end], 480);
        CHECK_FALSE(g.filling());
        const double error = rmsError(filled, clean, at, end + 144), before = rmsError(zeros, clean, at, end + 144);
        MESSAGE((hole / 48) << " ms hole: error " << error << " filled, " << before << " as silence");
        CHECK(error < 0.2 * before);
        CHECK(largestStep(filled, at - 48, end + 480) < 1.5f * normalStep);
        CHECK(rmsError(filled, clean, end + 200, end + 480) == 0.0); // then the sound itself again
    }
}

TEST_CASE("gaps: late audio continues in step with the voice; a long gap fades to silence") {
    const std::vector<float> clean = voicedSound(48000, 125.0); // a period is 384 frames
    GapFiller g;
    g.prepare(1, 48000.0);
    std::vector<float> out(clean.begin(), clean.begin() + 24000);
    for (size_t i = 0; i < out.size(); i += 240) g.pass(&out[i], 240);
    // 100 frames are missing, but nothing was lost: the rest of the period is
    // repeated too, so the waveform goes on where it left off.
    std::vector<float> more(384);
    g.fill(more.data(), 100);
    const int rest = g.alignFrames();
    CHECK(100 + rest == doctest::Approx(384).epsilon(0.01));
    g.fill(more.data() + 100, rest);
    more.resize(static_cast<size_t>(100 + rest));
    out.insert(out.end(), more.begin(), more.end());
    std::vector<float> after(clean.begin() + 24000, clean.begin() + 26400);
    g.pass(after.data(), 2400);
    out.insert(out.end(), after.begin(), after.end());
    CHECK(largestStep(out, 23900, 25000) < 1.2f * largestStep(clean, 0, clean.size()));

    std::vector<float> gone(4800, 1.0f);
    g.fill(gone.data(), 4800);
    CHECK(std::fabs(gone[4799]) == 0.0f);
    CHECK(largestStep(gone, 0, 4800) < 1.2f * largestStep(clean, 0, clean.size()));
    CHECK(g.alignFrames() == 0);
    // Silence stays silence, and other channels are kept apart.
    GapFiller s;
    s.prepare(2, 44100.0);
    std::vector<float> st(2 * 4410, 0.0f);
    for (size_t i = 0; i < 4410; ++i) st[2 * i] = clean[i];
    s.pass(st.data(), 4410);
    std::vector<float> hole(2 * 441, 5.0f);
    s.fill(hole.data(), 441);
    double left = 0.0, right = 0.0;
    for (size_t i = 0; i < 441; ++i) {
        left += std::fabs(hole[2 * i]);
        right += std::fabs(hole[2 * i + 1]);
    }
    CHECK(left > 1.0);
    CHECK(right == 0.0);
}

TEST_CASE("device feed: reads, gaps, spare audio and trimming are reported") {
    RenderFeed f;
    f.prepare(1, 48000.0, 0);
    SpscRing<float> ring(4096);
    EndpointStats stats;
    std::vector<float> out(480), in = voicedSound(4096);
    // Before the first audio: silence, and it is not a gap.
    CHECK(f.read(ring, out.data(), 240, 240, 0, 1.0, stats) == 240);
    CHECK(out[100] == 0.0f);
    CHECK(stats.underruns.load() == 0);
    CHECK(f.takeHeadroom() == RenderFeed::kNoReading);

    ring.write(in.data(), 600);
    CHECK(f.read(ring, out.data(), 240, 240, 0, 1.005, stats) == 240);
    CHECK(out[100] == doctest::Approx(in[100]).epsilon(0.5)); // (fades in)
    FlowStamp st;
    REQUIRE(f.flowStamp(st));
    CHECK(st.total == 240);
    CHECK(st.last == 240);
    CHECK(st.time == doctest::Approx(1.005));
    CHECK(f.takeHeadroom() == 360);
    f.read(ring, out.data(), 240, 240, 0, 1.010, stats);
    f.read(ring, out.data(), 240, 240, 0, 1.015, stats); // only 120 left
    CHECK(stats.underruns.load() == 1);
    CHECK(f.takeHeadroom() == -120);
    CHECK(std::fabs(out[200]) > 0.0f);
    f.read(ring, out.data(), 240, 240, 0, 1.020, stats); // still the same gap
    CHECK(stats.underruns.load() == 1);
    CHECK(f.takeHeadroom() == -360);

    // Trimming never takes what the device needs now.
    ring.write(in.data(), 2000);
    f.requestTrim(10000);
    CHECK(f.trimPending());
    f.read(ring, out.data(), 240, 240, 0, 1.025, stats);
    CHECK_FALSE(f.trimPending());
    CHECK(ring.readAvailable() <= 240);

    // Shared mode: what Windows still has queued may be used up without a gap.
    RenderFeed shared;
    shared.prepare(1, 48000.0, 480);
    SpscRing<float> r2(4096);
    r2.write(in.data(), 480);
    CHECK(shared.read(r2, out.data(), 480, 0, 480, 2.0, stats) == 480);
    REQUIRE(shared.flowStamp(st));
    CHECK(st.last == 480);
    CHECK(shared.read(r2, out.data(), 480, 0, 480, 2.01, stats) == 0);
    REQUIRE(shared.flowStamp(st));
    CHECK(st.last == 0);
    CHECK(stats.underruns.load() == 1);
}

TEST_CASE("input feed: what Windows loses between two packets is made up for where it was lost") {
    const std::vector<float> clean = voicedSound(48000);
    const float normalStep = largestStep(clean, 0, clean.size());
    for (const int lost : {96, 480, 864}) { // 2, 10 and 18 ms
        CaptureFeed f;
        f.prepare(1, 48000.0);
        SpscRing<float> ring(65536);
        EndpointStats stats;
        size_t at = 0;
        const auto packet = [&](bool broken) {
            std::vector<float> p(clean.begin() + static_cast<long>(at), clean.begin() + static_cast<long>(at) + 480);
            f.write(ring, p.data(), 480, 1000 + at, broken, 5.0 + static_cast<double>(at) / 48000.0, stats);
            at += 480;
        };
        for (int i = 0; i < 50; ++i) packet(false);
        at += static_cast<size_t>(lost);
        packet(lost != 96); // (Windows does not always say so)
        for (int i = 0; i < 9; ++i) packet(false);
        std::vector<float> out(ring.readAvailable());
        ring.read(out.data(), out.size());
        REQUIRE(out.size() == at); // the sound after it has kept its place
        CHECK(stats.discontinuities.load() == 1);
        FlowStamp st;
        REQUIRE(f.flowStamp(st));
        CHECK(st.total == at);
        CHECK(st.last == 480);
        CHECK(st.made == static_cast<uint64_t>(lost));

        const size_t end = 24000 + static_cast<size_t>(lost);
        std::vector<float> zeros(clean.begin(), clean.begin() + static_cast<long>(at));
        std::fill(zeros.begin() + 24000, zeros.begin() + static_cast<long>(end), 0.0f);
        const double error = rmsError(out, clean, 24000, end + 144), before = rmsError(zeros, clean, 24000, end + 144);
        MESSAGE((lost / 48) << " ms lost: error " << error << " made up, " << before << " as silence");
        CHECK(error < (lost > 480 ? 0.35 : 0.2) * before);
        CHECK(largestStep(out, 23900, end + 480) < 1.5f * normalStep);
        CHECK(rmsError(out, clean, 0, 24000) == 0.0);
        CHECK(rmsError(out, clean, end + 200, at) == 0.0);
    }
}

TEST_CASE("input feed: streams without positions, long losses and pauses") {
    const std::vector<float> clean = voicedSound(48000);
    const float normalStep = largestStep(clean, 0, clean.size());
    CaptureFeed f;
    f.prepare(1, 48000.0);
    SpscRing<float> ring(65536);
    EndpointStats stats;
    double now = 5.0;
    size_t at = 0;
    const auto packet = [&](uint64_t position, bool broken) {
        std::vector<float> p(clean.begin() + static_cast<long>(at), clean.begin() + static_cast<long>(at) + 480);
        f.write(ring, p.data(), 480, position, broken, now += 0.01, stats);
        at += 480;
    };
    std::vector<float> out(48000);
    // An app capture calls every packet the first one: nothing is made of it.
    for (int i = 0; i < 20; ++i) packet(0, false);
    CHECK(stats.discontinuities.load() == 0);
    REQUIRE(ring.read(out.data(), out.size()) == 9600);
    CHECK(rmsError(out, clean, 0, 9600) == 0.0);
    // Windows reports a break there, and what follows does not fit: no click.
    at += 170;
    packet(0, true);
    CHECK(stats.discontinuities.load() == 1);
    std::vector<float> seam(out.begin() + 9120, out.begin() + 9600);
    seam.resize(960);
    REQUIRE(ring.read(seam.data() + 480, 480) == 480);
    CHECK(largestStep(seam, 0, 960) < 1.5f * normalStep);

    // Positions that count, then a second is lost: only the seam is smoothed.
    f.prepare(1, 48000.0);
    at = 0;
    for (int i = 0; i < 20; ++i) packet(at, false);
    ring.skip(9120);
    packet(at + 48000, true);
    REQUIRE(ring.read(seam.data(), 960) == 960);
    CHECK(ring.readAvailable() == 0);
    CHECK(largestStep(seam, 0, 960) < 1.5f * normalStep);

    // Nothing came for a while: a new sound, which starts as it is.
    now += 2.0;
    const size_t start = at;
    packet(at + 96000, false);
    REQUIRE(ring.read(out.data(), out.size()) == 480);
    for (size_t i = 0; i < 480; i += 7) CHECK(out[i] == clean[start + i]);
}

TEST_CASE("device feed: late answers to buffer events are recognised") {
    WakeWatch w;
    w.prepare(0.005);
    std::mt19937 rng(3);
    std::uniform_real_distribution<double> usual(0.0001, 0.0007);
    int late = 0;
    double worst = 0.0;
    for (int k = 0; k < 20000; ++k) {
        double lag = usual(rng);
        if (k == 9000) lag = 0.0061;
        if (k == 9001) lag = 0.0011;
        const double d = w.late(k * 0.005 * (1.0 - 60e-6) + lag); // the device clock runs 60 ppm fast
        if (d > 0.005) ++late;
        else worst = std::max(worst, d);
    }
    CHECK(late == 1);
    CHECK(worst < 0.0015);
    // A lost event does not leave it a period behind for good.
    double t = 200.0;
    WakeWatch lost;
    lost.prepare(0.005);
    for (int k = 0; k < 100; ++k) lost.late(t += 0.005);
    t += 0.005;
    int flagged = 0;
    for (int k = 0; k < 100; ++k) flagged += lost.late(t += 0.005) > 0.004;
    CHECK(flagged <= 4);
}

TEST_CASE("buffers: the extra margin follows what was lacking and goes away again") {
    AdaptiveMargin m;
    m.prepare(240.0, 960.0, 0.01); // 5 ms reserve at 48 kHz
    CHECK_FALSE(m.observe(400.0));
    CHECK_FALSE(m.observe(80.0));
    CHECK(m.extra() == 0.0);
    CHECK(m.observe(40.0)); // a near miss
    const double afterMiss = m.extra();
    CHECK(afterMiss == doctest::Approx(120.0));
    CHECK_FALSE(m.observe(50.0)); // the same hiccup, seen again
    for (int i = 0; i < 200; ++i) m.observe(400.0);
    CHECK(m.observe(-100.0)); // a dropout: 100 frames were missing
    CHECK(m.extra() == doctest::Approx(afterMiss + 160.0));
    for (int i = 0; i < 100000; ++i) { // dropouts without end
        for (int k = 0; k < 150 && i % 1000 == 0; ++k) m.observe(400.0);
        m.observe(-5000.0);
    }
    CHECK(m.extra() <= 960.0);
    for (int i = 0; i < 59000; ++i) m.observe(400.0);
    CHECK(m.extra() > 0.0); // ten calm minutes first
    for (int i = 0; i < 120000; ++i) m.observe(400.0);
    CHECK(m.extra() == 0.0);
}

TEST_CASE("audio path: with a game's wake-up delays nothing drops out and the delay stays low") {
    for (const int block : {128, 256, 480}) {
        SimPath::Setup s;
        s.block = block;
        s.seconds = 120.0;
        const SimPath::Result r = SimPath::run(s);
        const double ms = 1000.0 * r.meanDelay(5.0, 120.0);
        const double blockMs = block / 48.0;
        MESSAGE("block " << block << ": microphone to virtual cable " << ms << " ms, gaps " << r.gaps());
        CHECK(r.gaps() == 0);
        CHECK(r.silence == 0.0);
        CHECK(r.skippedBlocks == 0);
        // A 10 ms packet, a block, the cable's two 5 ms buffers and the cushions of 10 and 5 ms.
        CHECK(ms < 10.0 + blockMs + 10.0 + 15.0 + 2.5);
        // The same all the way through: clocks that differ do not add up.
        CHECK(std::fabs(r.meanDelay(5.0, 20.0) - r.meanDelay(100.0, 119.0)) < 0.001);
    }
}

TEST_CASE("audio path: hiccups up to the cushion pass unnoticed, longer ones are covered") {
    SimPath::Setup s;
    s.seconds = 60.0;
    for (int k = 0; k < 10; ++k) {
        s.engine.push_back({10.0 + 2.0 * k, 0.0035});
        s.microphone.push_back({11.0 + 2.0 * k, 0.0085});
    }
    SimPath::Result r = SimPath::run(s);
    CHECK(r.gaps() == 0);
    CHECK(r.silence == 0.0);

    // The engine is stopped for 9 ms: one gap at the cable, filled with sound.
    // The margin it leaves covers the next ones.
    SimPath::Setup t;
    t.seconds = 60.0;
    for (int k = 0; k < 5; ++k) t.engine.push_back({10.0 + 8.0 * k, 0.009});
    r = SimPath::run(t);
    MESSAGE("five 9 ms engine hiccups: " << r.cableGaps << " gaps at the cable, " << r.micGaps << " at the microphone");
    CHECK(r.cableGaps >= 1);
    CHECK(r.cableGaps <= 2);
    CHECK(r.silence == 0.0);
    CHECK(r.skippedBlocks == 0);

    // The same for packets that arrive late.
    SimPath::Setup m;
    m.seconds = 60.0;
    for (int k = 0; k < 5; ++k) m.microphone.push_back({10.0 + 8.0 * k, 0.022});
    r = SimPath::run(m);
    MESSAGE("five 22 ms microphone hiccups: " << r.micGaps << " gaps");
    CHECK(r.micGaps >= 1);
    CHECK(r.micGaps <= 4);
    CHECK(r.cableGaps == 0);
    CHECK(r.silence == 0.0);
}

TEST_CASE("audio path: lost packets are made up for and cost no extra delay") {
    SimPath::Setup s;
    s.seconds = 60.0;
    for (int k = 0; k < 8; ++k) s.lostPackets.push_back(20.0 + 3.0 * k);
    const SimPath::Result r = SimPath::run(s);
    const double before = r.meanDelay(10.0, 19.0), after = r.meanDelay(50.0, 59.0);
    MESSAGE("eight lost packets: " << r.micGaps << " short gaps; delay before " << before * 1000 << ", after " << after * 1000 << " ms");
    CHECK(r.silence == 0.0);
    CHECK(r.cableGaps == 0);
    CHECK(after < before + 0.002);
}

TEST_CASE("audio path: after a long stall the delay returns to normal") {
    SimPath::Setup s;
    s.seconds = 60.0;
    s.everything = {{20.0, 0.080}, {40.0, 0.250}};
    const SimPath::Result r = SimPath::run(s);
    const double before = r.meanDelay(10.0, 19.0), after = r.meanDelay(30.0, 39.0), last = r.meanDelay(50.0, 59.0);
    MESSAGE("delay before " << before * 1000 << ", after an 80 ms stall " << after * 1000 << ", after 250 ms " << last * 1000 << " ms");
    CHECK(r.skippedBlocks > 20);
    CHECK(after < before + 0.013); // no more than the extra margins
    CHECK(last < before + 0.020);
    CHECK(r.silence < 0.080 + 0.250 + 0.060);
}

TEST_CASE("audio path: when the headphones get stuck, the virtual microphone carries on") {
    SimPath::Setup s;
    s.seconds = 40.0;
    s.phones = {{15.0, 5.0}};
    const SimPath::Result r = SimPath::run(s);
    CHECK(r.cableGaps == 0);
    CHECK(r.lateFills == 0);
    CHECK(r.silence == 0.0);
    CHECK(r.meanDelay(16.0, 19.0) == doctest::Approx(r.meanDelay(5.0, 14.0)).epsilon(0.03));
    CHECK(r.meanDelay(30.0, 39.0) == doctest::Approx(r.meanDelay(5.0, 14.0)).epsilon(0.03));
}
