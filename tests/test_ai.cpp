// AI voice pipeline tests. These use a real ONNX Runtime when one is
// installed next to the test executable (ai\onnxruntime.dll) and the
// deterministic pipeline-test model in tests/data. Without ONNX Runtime the
// inference tests report themselves as skipped.
#include "doctest/doctest.h"

#include <chrono>
#include <filesystem>
#include <random>
#include <thread>

#include "TestUtil.h"
#include "ai/AiVoiceEffect.h"
#include "ai/OrtRuntime.h"
#include "core/Text.h"

using namespace echo;
using namespace echo::test;

#ifndef ECHO_TEST_DATA_DIR
#define ECHO_TEST_DATA_DIR "tests/data"
#endif

namespace {
std::wstring dataDir(const char* sub) { return utf8ToWide(std::string(ECHO_TEST_DATA_DIR) + "/" + sub); }
}

TEST_CASE("ai: manifest validation") {
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(dataDir("echo-test-lowpass"), m));
    CHECK(m.valid);
    CHECK(m.sampleRate == 16000);
    CHECK(m.license == "MIT");
    CHECK(m.pitchInputName == "pitch_shift");

    // A manifest without a license is refused.
    const auto tmp = std::filesystem::temp_directory_path() / "echo_bad_model";
    std::filesystem::remove_all(tmp);
    std::filesystem::create_directories(tmp);
    std::filesystem::copy_file(std::filesystem::path(dataDir("echo-test-lowpass")) / "model.onnx", tmp / "model.onnx");
    {
        FILE* f = _wfopen((tmp / "model.json").wstring().c_str(), L"wb");
        std::fputs(R"({"format":"echo.voice-model","version":1,"name":"x","onnx":"model.onnx"})", f);
        std::fclose(f);
    }
    ai::ModelManifest bad;
    CHECK_FALSE(ai::loadManifest(tmp.wstring(), bad));
    CHECK(bad.error.find("license") != std::string::npos);
    std::filesystem::remove_all(tmp);
}

TEST_CASE("ai: without a model the effect is transparent and adds no latency") {
    ai::AiVoiceEffect e;
    e.prepare(48000, 480);
    auto x = sine(440, 48000, 4800, 0.3f);
    std::vector<float> l = x, r = x;
    for (size_t pos = 0; pos < l.size(); pos += 480) {
        float* ch[2] = {l.data() + pos, r.data() + pos};
        e.process(ch, 2, 480);
    }
    CHECK(l == x);
    CHECK(e.latencySamples() == 0);
}

TEST_CASE("ai: real ONNX inference runs off the audio thread with fixed latency") {
    auto& rt = ai::OrtRuntime::instance();
    std::string err;
    if (!rt.ensureLoaded(&err)) {
        MESSAGE("SKIPPED: ONNX Runtime not installed next to the tests (" << err << ")");
        return;
    }
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(dataDir("echo-test-lowpass"), m));
    ai::AiVoiceEffect e;
    e.prepare(48000, 480);
    e.setParam("latency", 400.0f);
    e.setModel(m, false);
    for (int i = 0; i < 300 && e.status() != ai::AiStatus::Running; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(e.status() == ai::AiStatus::Running);

    // 440 Hz passes the model's 2 kHz low-pass (at half gain); 5 kHz does not.
    const int blocks = 450; // 4.5 s, paced like a real device
    auto lo = sine(440, 48000, blocks * 480, 0.3f), hi = sine(5000, 48000, blocks * 480, 0.3f);
    std::vector<float> out;
    out.reserve(blocks * 480);
    double maxCallMs = 0.0;
    uint64_t underrunAtWarm = 0;
    std::vector<float> l(480), r(480);
    for (int b = 0; b < blocks; ++b) {
        for (int i = 0; i < 480; ++i) l[i] = r[i] = lo[b * 480 + i] + hi[b * 480 + i];
        float* ch[2] = {l.data(), r.data()};
        const auto t0 = std::chrono::steady_clock::now();
        e.process(ch, 2, 480);
        maxCallMs = std::max(maxCallMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        out.insert(out.end(), l.begin(), l.end());
        if (b == 200) underrunAtWarm = e.underrunSamples.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    MESSAGE("inference " << e.inferenceMs.load() << " ms/chunk, RTF " << e.realtimeFactor.load() << ", max process() call "
                         << maxCallMs << " ms, chunks " << e.chunksProcessed.load());
    CHECK(e.chunksProcessed.load() > 20);
    CHECK(maxCallMs < 3.0);                                 // the audio thread never waits for inference
    CHECK(e.underrunSamples.load() == underrunAtWarm);     // steady state: no fallbacks to dry
    CHECK(e.latencySamples() >= static_cast<int>(0.4 * 48000) - 1);
    const size_t n = 48000, start = out.size() - n;
    const double a440 = toneAmplitude(out, start, n, 440.0, 48000.0);
    const double a5k = toneAmplitude(out, start, n, 5000.0, 48000.0);
    CHECK(a440 == doctest::Approx(0.15).epsilon(0.08)); // 0.5 x 0.3 through the model
    CHECK(a5k < 0.01);                                    // removed by the model's low-pass
    CHECK(allFinite(out));

    // Bypass returns to the dry signal (equally delayed).
    e.clearModel();
    for (int i = 0; i < 100 && e.status() != ai::AiStatus::NoModel; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(e.status() == ai::AiStatus::NoModel);
}

TEST_CASE("ai: with another rate of the engine a loaded voice stays the same") {
    std::string err;
    if (!ai::OrtRuntime::instance().ensureLoaded(&err)) {
        MESSAGE("SKIPPED: ONNX Runtime not installed next to the tests (" << err << ")");
        return;
    }
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(dataDir("echo-test-lowpass"), m));
    ai::AiVoiceEffect e;
    e.setOffline(true);
    e.prepare(48000, 512);
    e.setModel(m, false);
    const auto running = [&] {
        for (int i = 0; i < 500 && e.status() != ai::AiStatus::Running; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return e.status() == ai::AiStatus::Running;
    };
    REQUIRE(running());
    for (const double rate : {48000.0, 44100.0, 96000.0}) {
        CAPTURE(rate);
        if (rate != 48000.0) {
            e.prepare(rate, 512);
            std::this_thread::sleep_for(std::chrono::milliseconds(50)); // (it starts to load)
            REQUIRE(running());
        }
        // The model keeps 440 Hz (at half gain) and removes 3 kHz. Given
        // sound at the wrong rate it would take them for other tones.
        std::vector<float> x = sine(440, rate, static_cast<int>(3 * rate) / 512 * 512, 0.3f);
        const std::vector<float> high = sine(3000, rate, static_cast<int>(x.size()), 0.3f);
        for (size_t i = 0; i < x.size(); ++i) x[i] += high[i];
        for (size_t i = 0; i < x.size(); i += 512) {
            float* ch[1] = {&x[i]};
            e.process(ch, 1, 512);
        }
        const size_t n = static_cast<size_t>(rate), start = x.size() - n;
        CHECK(toneAmplitude(x, start, n, 440.0, rate) == doctest::Approx(0.15).epsilon(0.08));
        CHECK(toneAmplitude(x, start, n, 3000.0, rate) < 0.01);
    }
}

TEST_CASE("ai: a model that does not match its manifest fails gracefully") {
    auto& rt = ai::OrtRuntime::instance();
    if (!rt.ensureLoaded()) {
        MESSAGE("SKIPPED: ONNX Runtime not installed");
        return;
    }
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(dataDir("echo-test-lowpass"), m));
    m.inputName = "does_not_exist";
    ai::AiVoiceEffect e;
    e.prepare(48000, 480);
    e.setModel(m, false);
    for (int i = 0; i < 300 && e.status() == ai::AiStatus::Loading; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(e.status() == ai::AiStatus::Error);
    CHECK(e.statusText().find("does not match") != std::string::npos);
    auto x = sine(440, 48000, 4800, 0.3f);
    std::vector<float> l = x, r = x;
    for (size_t pos = 0; pos < l.size(); pos += 480) {
        float* ch[2] = {l.data() + pos, r.data() + pos};
        e.process(ch, 2, 480);
    }
    CHECK(l == x); // audio unaffected
}

TEST_CASE("ai: each piece is lined up with the last one before they blend (SOLA)") {
    std::mt19937 rng(3);
    std::normal_distribution<float> nd(0.0f, 1.0f);
    const int n = 1600, search = 400;
    std::vector<float> sig(static_cast<size_t>(n + search));
    for (float& v : sig) v = nd(rng);
    // The last piece ended with the signal from sample s on: shift by s.
    for (int s : {0, 37, 200, 333, 400}) {
        const std::vector<float> tail(sig.begin() + s, sig.begin() + s + n);
        CHECK(ai::solaOffset(sig.data(), tail.data(), n, search) == s);
    }
    // Silence, or a steady tone (about as good every period): no shift.
    const std::vector<float> silence(static_cast<size_t>(n + search), 0.0f);
    CHECK(ai::solaOffset(silence.data(), silence.data(), n, search) == search / 2);
    CHECK(ai::solaOffset(sig.data(), sig.data(), n, 0) == 0); // (nowhere to go)
    std::vector<float> tone(static_cast<size_t>(n + search)), toneTail(static_cast<size_t>(n));
    for (int i = 0; i < n + search; ++i) tone[static_cast<size_t>(i)] = static_cast<float>(std::sin(2 * kPiD * 440.0 * i / 40000.0));
    for (int i = 0; i < n; ++i) toneTail[static_cast<size_t>(i)] = tone[static_cast<size_t>(i + search / 2)];
    CHECK(ai::solaOffset(tone.data(), toneTail.data(), n, search) == search / 2);
    // The Quality steps: each smoother step waits longer for a cleaner voice.
    for (const bool fast : {false, true})
        for (int q = 1; q < 5; ++q) {
            const ai::StreamPlan a = ai::rvcStreamPlan(q - 1, fast), b = ai::rvcStreamPlan(q, fast);
            CHECK(b.chunkMs + b.lookaheadMs + b.crossfadeMs > a.chunkMs + a.lookaheadMs + a.crossfadeMs);
        }
}

TEST_CASE("ai: the selected model is saved with the effect's state") {
    ai::AiVoiceEffect e;
    CHECK(e.saveState().empty());
    e.loadState("my-voice|gpu");
    CHECK(e.saveState() == "my-voice|gpu");
    e.loadState("my-voice|cpu");
    CHECK(e.saveState() == "my-voice|cpu");
    CHECK_FALSE(e.prefersGpu());
    // Saved before there was a choice: decided when the voice loads.
    e.loadState("my-voice");
    CHECK(e.saveState() == "my-voice");
}

TEST_CASE("ai: overload (inference slower than real time) stays bounded and recovers quickly") {
    auto& rt = ai::OrtRuntime::instance();
    std::string err;
    if (!rt.ensureLoaded(&err)) {
        MESSAGE("SKIPPED: ONNX Runtime not installed next to the tests (" << err << ")");
        return;
    }
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(dataDir("echo-test-lowpass"), m)); // 160 ms chunks
    ai::AiVoiceEffect e;
    e.prepare(48000, 480);
    e.setParam("latency", 400.0f);
    e.setModel(m, false);
    for (int i = 0; i < 300 && e.status() != ai::AiStatus::Running; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(e.status() == ai::AiStatus::Running);

    std::vector<float> l(480), r(480), out;
    double maxCallMs = 0.0;
    int t = 0;
    auto run = [&](int blocks) {
        for (int b = 0; b < blocks; ++b, ++t) {
            for (int i = 0; i < 480; ++i) {
                const double s = (t * 480 + i) / 48000.0;
                l[i] = r[i] = static_cast<float>(0.3 * std::sin(2 * kPiD * 440.0 * s) + 0.3 * std::sin(2 * kPiD * 5000.0 * s));
            }
            float* ch[2] = {l.data(), r.data()};
            const auto t0 = std::chrono::steady_clock::now();
            e.process(ch, 2, 480);
            maxCallMs = std::max(maxCallMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            out.insert(out.end(), l.begin(), l.end());
            std::this_thread::sleep_for(std::chrono::milliseconds(10)); // paced like a device
        }
    };
    run(200);                               // 2 s normal
    const uint64_t under0 = e.underrunSamples.load();
    e.setArtificialDelayForTesting(400);    // ~2.5x real time: cannot keep up
    run(300);                               // 3 s overloaded
    const uint64_t under1 = e.underrunSamples.load(), skipped1 = e.skippedSamples.load();
    const float rtf1 = e.realtimeFactor.load();
    e.setArtificialDelayForTesting(60);     // ~0.4x real time: can keep up again
    run(100);                               // 1 s to recover
    const uint64_t under2 = e.underrunSamples.load();
    run(300);                               // 3 s: must be clean
    const uint64_t under3 = e.underrunSamples.load();
    MESSAGE("overload: RTF " << rtf1 << ", fallback samples " << under1 - under0 << ", skipped stale input "
                             << skipped1 << "; after recovery: " << under3 - under2 << " fallback samples in 3 s; max process() "
                             << maxCallMs << " ms");
    CHECK(maxCallMs < 3.0);         // the audio thread never waits for inference
    CHECK(rtf1 > 1.0);              // the overload is visible to the UI
    CHECK(under1 > under0);         // and handled by falling back to the dry voice
    CHECK(skipped1 > 0);            // stale input was skipped, not queued
    CHECK(under3 == under2);        // back to full AI output within 1 s
    const size_t n = 48000, start = out.size() - n;
    CHECK(toneAmplitude(out, start, n, 5000.0, 48000.0) < 0.01); // model output again (its low-pass)
    CHECK(allFinite(out));
    e.clearModel();
}

TEST_CASE("ai: nothing is converted while nobody speaks, and the words around a pause stay whole") {
    auto& rt = ai::OrtRuntime::instance();
    std::string err;
    if (!rt.ensureLoaded(&err)) {
        MESSAGE("SKIPPED: ONNX Runtime not installed next to the tests (" << err << ")");
        return;
    }
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(dataDir("echo-test-lowpass"), m)); // 160 ms chunks
    ai::AiVoiceEffect e;
    e.prepare(48000, 480);
    e.setParam("latency", 400.0f);
    e.setModel(m, false);
    for (int i = 0; i < 300 && e.status() != ai::AiStatus::Running; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(e.status() == ai::AiStatus::Running);

    // "Speech" until 1.2 s and from 3 s on, with room noise far below it in between.
    const auto speaking = [](double s) { return s < 1.2 || s >= 3.0; };
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> hiss(-0.0005f, 0.0005f);
    std::vector<float> l(480), r(480), out;
    uint64_t made = 0, rested = 0;
    for (int b = 0; b < 480; ++b) {
        for (int i = 0; i < 480; ++i) {
            const double s = (b * 480 + i) / 48000.0;
            l[i] = r[i] = speaking(s) ? static_cast<float>(0.3 * std::sin(2 * kPiD * 440.0 * s)) : hiss(rng);
        }
        float* ch[2] = {l.data(), r.data()};
        e.process(ch, 2, 480);
        out.insert(out.end(), l.begin(), l.end());
        if (b == 200) made = e.chunksProcessed.load();
        if (b == 295) {
            CHECK(e.chunksProcessed.load() == made); // not one run in the pause
            rested = e.chunksRested.load();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(rested >= 5);
    CHECK(e.underrunSamples.load() == 0);
    const size_t lat = static_cast<size_t>(e.latencySamples());
    const auto level = [&](double from, double secs) {
        return toneAmplitude(out, static_cast<size_t>(from * 48000) + lat, static_cast<size_t>(secs * 48000), 440.0, 48000.0);
    };
    const double full = level(0.8, 0.1);
    CHECK(full > 0.1);
    CHECK(level(1.14, 0.05) == doctest::Approx(full).epsilon(0.05)); // the last word's end
    CHECK(level(3.01, 0.05) == doctest::Approx(full).epsilon(0.05)); // the next word's start
    CHECK(level(3.10, 0.05) == doctest::Approx(full).epsilon(0.05));
    float loudest = 0.0f;
    for (size_t i = static_cast<size_t>(2.0 * 48000) + lat; i < static_cast<size_t>(2.8 * 48000) + lat; ++i) loudest = std::max(loudest, std::fabs(out[i]));
    CHECK(loudest < 1e-6f); // silence, not a voice made from room noise
    e.clearModel();
}

TEST_CASE("ai: the delay settles in pauses at what converting really takes, and grows when that gets longer") {
    auto& rt = ai::OrtRuntime::instance();
    std::string err;
    if (!rt.ensureLoaded(&err)) {
        MESSAGE("SKIPPED: ONNX Runtime not installed next to the tests (" << err << ")");
        return;
    }
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(dataDir("echo-test-lowpass"), m)); // 160 ms chunks
    ai::AiVoiceEffect e;
    e.prepare(48000, 480);
    e.setModel(m, false);
    for (int i = 0; i < 300 && e.status() != ai::AiStatus::Running; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(e.status() == ai::AiStatus::Running);
    // Words of 150 to 400 ms with short pauses between them.
    const int blocks = 1000;
    std::vector<float> in(static_cast<size_t>(blocks) * 480), out(in.size());
    std::mt19937 rng(4);
    std::uniform_int_distribution<int> word(7200, 19200), pause(9600, 19200);
    for (size_t at = 0; at < in.size();) {
        const size_t end = std::min(in.size(), at + static_cast<size_t>(word(rng)));
        for (size_t i = at; i < end; ++i) in[i] = static_cast<float>(0.3 * std::sin(2 * kPiD * 440.0 * static_cast<double>(i) / 48000.0));
        at = end + static_cast<size_t>(pause(rng));
    }
    int first = 0, settled = 0;
    uint64_t lateBefore = 0, lateAfter = 0;
    std::vector<float> l(480), r(480);
    const double t0 = monotonicSeconds();
    for (int b = 0; b < blocks; ++b) {
        const size_t pos = static_cast<size_t>(b) * 480;
        std::copy_n(in.begin() + static_cast<long>(pos), 480, l.begin());
        r = l;
        float* ch[2] = {l.data(), r.data()};
        e.process(ch, 2, 480);
        // The delay this block had: a change shows from the next block on.
        static int lat = 0;
        if (b == 0) first = lat = e.latencySamples();
        for (size_t i = pos; i < pos + 480; ++i)
            if (i >= static_cast<size_t>(lat)) out[i - static_cast<size_t>(lat)] = l[i - pos];
        lat = e.latencySamples();
        if (b == 599) {
            settled = lat;
            CHECK(e.underrunSamples.load() == 0);
            e.setArtificialDelayForTesting(90); // the card is busy: later than there is room for now
        }
        if (b == 749) lateBefore = e.underrunSamples.load();
        while (monotonicSeconds() - t0 < (b + 1) * 0.010) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    lateAfter = e.underrunSamples.load();
    MESSAGE("delay " << first / 48.0 << " ms at first, " << settled / 48.0 << " settled, " << e.latencySamples() / 48.0
                     << " with slower runs; came too late: " << lateBefore / 48.0 << " ms while it adjusted, then "
                     << (lateAfter - lateBefore) / 48.0);
    CHECK(settled < first - 48 * 30);
    CHECK(e.latencySamples() > settled + 48 * 30);
    CHECK(lateBefore < 48 * 100); // (none if a pause comes first)
    CHECK(lateAfter == lateBefore);
    // Every word is whole and in its place, before and after (within the few
    // samples the model's low-pass itself takes).
    const auto same = [&](size_t from, size_t to) {
        double best = 0.0;
        for (size_t lag = 0; lag < 12; ++lag) {
            double xy = 0.0, xx = 0.0, yy = 0.0;
            for (size_t i = from; i < to; ++i) {
                const double x = in[i], y = out[i + lag];
                xy += x * y, xx += x * x, yy += y * y;
            }
            best = std::max(best, xy / std::sqrt(xx * yy));
        }
        return best;
    };
    CHECK(same(48000, 48000 * 5) > 0.99);
    CHECK(same(48000 * 77 / 10, 48000 * 95 / 10) > 0.99);
    CHECK(allFinite(out));
    e.clearModel();
}

TEST_CASE("ai: pieces get longer while a game keeps the graphics card busy, and shorter again after it") {
    // What a run takes: alone, beside a game limited to 60 pictures a second,
    // beside one that takes all of the card (measured, docs/TESTING.md).
    const ai::StreamPlan fastest = ai::rvcStreamPlan(0, true), balanced = ai::rvcStreamPlan(2, true);
    CHECK(ai::livePieceMs(balanced, 0.0077, 80) == 80);
    CHECK(ai::livePieceMs(balanced, 0.015, 80) == 80);
    CHECK(ai::livePieceMs(balanced, 0.062, 80) == 120);
    CHECK(ai::livePieceMs(balanced, 0.100, 80) == 240);
    CHECK(ai::livePieceMs(balanced, 0.062, 240) == 160);
    CHECK(ai::livePieceMs(balanced, 0.0077, 240) == 80);
    CHECK(ai::livePieceMs(fastest, 0.0083, 40) == 40);
    CHECK(ai::livePieceMs(fastest, 0.062, 40) == 120);
    // A slow PC's pieces were made to fit when the voice was loaded.
    CHECK(ai::livePieceMs(ai::rvcStreamPlan(2, false), 0.5, 120) == 120);
    // It comes to rest, wherever it starts from.
    for (int quality = 0; quality < 5; ++quality)
        for (double run = 0.001; run < 0.3; run += 0.001)
            for (int now : {40, 60, 80, 120, 160, 200, 240}) {
                const ai::StreamPlan p = ai::rvcStreamPlan(quality, true);
                if (now < p.chunkMs) continue;
                const int next = ai::livePieceMs(p, run, now);
                REQUIRE(ai::livePieceMs(p, run, next) == next);
                REQUIRE(next >= p.chunkMs);
                REQUIRE((next == 240 || run <= next * 0.0006));
            }

    // Live, with runs that take 54 ms for a while. (Pieces of 120 ms are for
    // runs of 48 to 72 ms: the middle, as this counts real time and the PC may
    // be busy with something else.)
    auto& rt = ai::OrtRuntime::instance();
    std::string err;
    if (!rt.ensureLoaded(&err)) {
        MESSAGE("SKIPPED: ONNX Runtime not installed next to the tests (" << err << ")");
        return;
    }
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(dataDir("echo-test-lowpass"), m));
    ai::AiVoiceEffect e;
    e.setStreamPlanForTesting({80, 320, 10, 0, 240});
    e.prepare(48000, 480);
    e.setModel(m, false);
    for (int i = 0; i < 300 && e.status() != ai::AiStatus::Running; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(e.status() == ai::AiStatus::Running);
    // Words of 150 to 400 ms with short pauses between them.
    const int blocks = 1500, busyFrom = 400, busyTo = 800;
    std::vector<float> in(static_cast<size_t>(blocks) * 480), out(in.size());
    std::mt19937 rng(4);
    std::uniform_int_distribution<int> word(7200, 19200), pause(9600, 19200);
    for (size_t at = 0; at < in.size();) {
        const size_t end = std::min(in.size(), at + static_cast<size_t>(word(rng)));
        for (size_t i = at; i < end; ++i) in[i] = static_cast<float>(0.3 * std::sin(2 * kPiD * 440.0 * static_cast<double>(i) / 48000.0));
        at = end + static_cast<size_t>(pause(rng));
    }
    std::vector<int> late, length;
    std::vector<uint64_t> missed;
    std::vector<float> l(480);
    const double t0 = monotonicSeconds();
    for (int b = 0; b < blocks; ++b) {
        if (b == busyFrom) e.setArtificialDelayForTesting(54);
        if (b == busyTo) e.setArtificialDelayForTesting(0);
        const size_t pos = static_cast<size_t>(b) * 480;
        std::copy_n(in.begin() + static_cast<long>(pos), 480, l.begin());
        float* ch[1] = {l.data()};
        e.process(ch, 1, 480);
        const size_t lat = static_cast<size_t>(late.empty() ? e.latencySamples() : late.back());
        for (size_t i = pos; i < pos + 480; ++i)
            if (i >= lat) out[i - lat] = l[i - pos];
        late.push_back(e.latencySamples());
        length.push_back(e.pieceMs.load());
        missed.push_back(e.underrunSamples.load());
        while (monotonicSeconds() - t0 < (b + 1) * 0.010) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto ms = [](int samples) { return samples / 48.0; };
    MESSAGE("pieces of " << length[busyFrom - 1] << ", " << length[busyTo - 1] << " and " << length.back() << " ms; delay " << ms(late[busyFrom - 1]) << ", "
                         << ms(late[busyTo - 1]) << " and " << ms(late.back()) << " ms; came too late: "
                         << static_cast<double>(missed.back() - missed[busyFrom - 1]) / 48.0 << " ms");
    CHECK(length[busyFrom - 1] == 80);
    CHECK(length[busyTo - 1] == 120);
    CHECK(length.back() == 80);
    CHECK(missed[busyFrom - 1] == 0);
    CHECK(missed[busyTo - 1] < 48 * 250);
    CHECK(missed.back() == missed[busyFrom + 200]); // all of it in the first two seconds
    CHECK(late[busyTo - 1] > late[busyFrom - 1] + 48 * 20);
    CHECK(late.back() < late[busyTo - 1] - 48 * 30);
    // Every word is whole and in its place, whatever the pieces' length.
    const auto same = [&](size_t from, size_t to) {
        double best = 0.0;
        for (size_t lag = 0; lag < 12; ++lag) {
            double xy = 0.0, xx = 0.0, yy = 0.0;
            for (size_t i = from; i < to; ++i) {
                const double x = in[i], y = out[i + lag];
                xy += x * y, xx += x * x, yy += y * y;
            }
            best = std::max(best, xy / std::sqrt(xx * yy));
        }
        return best;
    };
    CHECK(same(48000, 48000 * 35 / 10) > 0.99);
    CHECK(same(48000 * 6, 48000 * 75 / 10) > 0.99);
    CHECK(same(48000 * 10, 48000 * 145 / 10) > 0.99);
    CHECK(allFinite(out));
    e.clearModel();
}

TEST_CASE("ai: the converted voice lands exactly at the reported latency") {
    auto& rt = ai::OrtRuntime::instance();
    std::string err;
    if (!rt.ensureLoaded(&err)) {
        MESSAGE("SKIPPED: ONNX Runtime not installed next to the tests (" << err << ")");
        return;
    }
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(dataDir("echo-test-lowpass"), m));
    ai::AiVoiceEffect e;
    e.prepare(48000, 480);
    e.setParam("latency", 400.0f);
    e.setModel(m, false);
    for (int i = 0; i < 300 && e.status() != ai::AiStatus::Running; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(e.status() == ai::AiStatus::Running);
    // 440 Hz bursts of 60 ms at irregular gaps: their envelope shows any offset.
    const int blocks = 400;
    std::vector<float> in(static_cast<size_t>(blocks) * 480), out;
    std::mt19937 rng(9);
    std::uniform_int_distribution<int> gap(4800, 14400);
    for (size_t start = 2400; start + 2880 < in.size(); start += 2880 + static_cast<size_t>(gap(rng)))
        for (size_t i = start; i < start + 2880; ++i)
            in[i] = 0.3f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 440.0 * (i / 48000.0)));
    std::vector<float> l(480), r(480);
    for (int b = 0; b < blocks; ++b) {
        std::copy_n(in.begin() + b * 480, 480, l.begin());
        std::copy_n(in.begin() + b * 480, 480, r.begin());
        float* ch[2] = {l.data(), r.data()};
        e.process(ch, 2, 480);
        out.insert(out.end(), l.begin(), l.end());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const int lat = e.latencySamples();
    // 1 ms envelopes over the last 2 seconds; the lag that lines them up.
    auto env = [](const std::vector<float>& x, size_t from, size_t n) {
        std::vector<double> e2(n / 48);
        for (size_t k = 0; k < e2.size(); ++k)
            for (size_t i = 0; i < 48; ++i) e2[k] += std::fabs(x[from + k * 48 + i]);
        return e2;
    };
    const size_t n = 96000, from = out.size() - n - 4800;
    const auto eo = env(out, from, n);
    int bestLag = 0;
    double best = -1.0;
    for (int lag = -100; lag <= 100; ++lag) {
        // Output at `from` should be the input `lat` earlier; try offsets around it.
        const auto ei = env(in, from - static_cast<size_t>(lat) + static_cast<size_t>(lag * 48 + 4800) - 4800, n);
        double c = 0.0;
        for (size_t k = 0; k < eo.size(); ++k) c += eo[k] * ei[k];
        if (c > best) best = c, bestLag = lag;
    }
    MESSAGE("reported latency " << lat / 48.0 << " ms; the converted voice is off by " << bestLag << " ms");
    CHECK(std::abs(bestLag) <= 1);
}

TEST_CASE("ai: a PC that is too slow for the plan gets less context, then longer pieces, until it keeps up") {
    // Simulated PCs: how long the parts of a run take for a block of `block`
    // ms of which `made` ms are made (s).
    struct Pc {
        const char* name;
        double features, featuresPerMs, voice, voicePerMs;
        double run(const ai::StreamPlan& p, double* f) const {
            *f = features + featuresPerMs * (p.contextMs + p.chunkMs);
            return *f + voice + voicePerMs * (p.chunkMs + p.crossfadeMs + 10 + p.lookaheadMs + 60);
        }
    };
    const Pc pcs[] = {{"fast card", 0.002, 1.5e-6, 0.003, 4e-6},
                      {"slow card", 0.004, 8e-6, 0.008, 4e-5},
                      {"processor", 0.006, 7e-5, 0.036, 1.8e-4}, // measured: 12 threads of a Core Ultra 9, live
                      {"slow processor", 0.008, 9e-5, 0.045, 2.6e-4}};
    for (const Pc& pc : pcs)
        for (int quality = 0; quality < 5; ++quality) {
            CAPTURE(pc.name);
            CAPTURE(quality);
            const ai::StreamPlan asked = ai::rvcStreamPlan(quality, false);
            ai::StreamPlan p = asked;
            double f = 0.0, t = pc.run(p, &f);
            int loads = 1;
            while (loads < 5 && ai::refitStreamPlan(p, t, f)) {
                ++loads;
                t = pc.run(p, &f);
            }
            CHECK(loads <= 3); // every one takes a second or two on a processor
            CHECK(p.chunkMs >= asked.chunkMs);
            CHECK(p.crossfadeMs == asked.crossfadeMs);
            CHECK(p.lookaheadMs == asked.lookaheadMs);
            CHECK(p.contextMs >= 390);
            const std::string name = pc.name;
            if (name == "fast card") CHECK((p.contextMs == 2000 && p.chunkMs == asked.chunkMs));
            if (name.find("card") != std::string::npos) CHECK(p.chunkMs == asked.chunkMs); // never slower than needed
            CHECK(t < p.chunkMs * (name == "slow processor" ? 0.00085 : 0.0008)); // keeps up, with a reserve
            if (name == "processor") CHECK(p.chunkMs <= 220); // and no longer pieces than that takes
        }
    // Far too slow for anything: the longest pieces, and it ends.
    ai::StreamPlan p = ai::rvcStreamPlan(2, false);
    int loads = 1;
    while (loads < 10 && ai::refitStreamPlan(p, 2.0, 0.8)) ++loads;
    CHECK(loads <= 3);
    CHECK(p.chunkMs == 300);
}
