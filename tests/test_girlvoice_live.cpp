// The Girl Voice as an effect with its realistic voice (ai/GirlVoiceEffect.cpp):
// what is heard while that isn't there, that it comes in time, rests in pauses
// and can be changed or taken out at any moment; and what it is made of: the
// stream of pieces (ai/PieceStream.h) and the speech detector. The voice is the
// tiny made-up one of TinyChatterbox.h, on the processor.
#include "doctest/doctest.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "TestUtil.h"
#include "TinyChatterbox.h"
#include "ai/GirlVoiceEffect.h"
#include "ai/OrtRuntime.h"
#include "ai/PieceStream.h"
#include "core/Resampler.h"
#include "core/Text.h"
#include "core/WavFile.h"
#include "dsp/SpeechDetector.h"
#include "dsp/effects/GirlVoice.h"

using namespace echo;
using namespace echo::test;
using ai::GirlVoiceEffect;
using State = GirlVoiceEffect::State;

#ifndef ECHO_TEST_SPEECH_DIR
#define ECHO_TEST_SPEECH_DIR "test-speech"
#endif

namespace {

// The files the effect uses, for one test.
struct Files {
    Files(const std::wstring& model, const std::wstring& voices) { GirlVoiceEffect::useForTesting(model, voices, true); }
    ~Files() { GirlVoiceEffect::useForTesting(L"C:\\nowhere\\model.safetensors", L"", true); }
};
const std::wstring kNoModel = L"C:\\nowhere\\model.safetensors";

bool engineThere() {
    if (ai::OrtRuntime::instance().ensureLoaded()) return true;
    MESSAGE("SKIPPED: ONNX Runtime not installed next to the tests");
    return false;
}

template <class Ready> bool waitFor(double seconds, Ready&& ready) {
    const auto start = std::chrono::steady_clock::now();
    while (!ready()) {
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() > seconds) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

// Real speech at -26 dBFS where there is some (made by Windows' own voices for
// the tests), otherwise something the detector takes for it.
std::vector<float> spoken(double seconds, double rate = 48000.0) {
    WavData w;
    std::vector<float> x;
    if (readWav(utf8ToWide(std::string(ECHO_TEST_SPEECH_DIR) + "/speech_a.wav"), w) && w.channels == 1) x = resampleOffline(w.samples, 1, w.sampleRate, rate);
    if (x.empty()) return x;
    size_t first = 0; // (without the silence before it)
    while (first < x.size() && std::fabs(x[first]) < 0.01f) ++first;
    x.erase(x.begin(), x.begin() + static_cast<long>(first));
    x.resize(std::min(x.size(), static_cast<size_t>(seconds * rate)));
    const float level = 0.05f / rms(x);
    for (float& v : x) v *= level;
    return x;
}

std::vector<float> through(Effect& e, std::vector<float> x, int block = 480) {
    for (size_t i = 0; i < x.size(); i += static_cast<size_t>(block)) {
        float* ch[1] = {x.data() + i};
        e.process(ch, 1, static_cast<int>(std::min<size_t>(static_cast<size_t>(block), x.size() - i)));
    }
    return x;
}

std::unique_ptr<GirlVoiceEffect> girl(double rate = 48000.0, int block = 480) {
    auto fx = std::make_unique<GirlVoiceEffect>();
    fx->setOffline(true); // it waits for the voice instead of running in real time
    fx->prepare(rate, block);
    return fx;
}

} // namespace

TEST_CASE("girl voice, realistic: until it is there the quick voice is heard, never the speaker's own") {
    const Files files(kNoModel, tinyVoices());
    auto fx = girl();
    const State expected = ai::OrtRuntime::instance().ensureLoaded() ? State::NeedsModel : State::NeedsEngine;
    REQUIRE(waitFor(5.0, [&] { return fx->state() == expected; }));
    auto quick = makeQuickGirlVoice();
    quick->prepare(48000.0, 480);
    CHECK(fx->latencySamples() == quick->latencySamples());
    std::vector<float> x = sine(140.0, 48000.0, 96000, 0.1f);
    for (size_t i = 0; i < x.size(); ++i) x[i] += 0.04f * static_cast<float>(std::sin(2.0 * kPiD * 700.0 * static_cast<double>(i) / 48000.0));
    const std::vector<float> a = through(*fx, x), b = through(*quick, x);
    CHECK(a == b);
    CHECK(rms(a, 48000) > 0.01f);
    CHECK(fx->delay() == 0.0);
    // The same when the quick one is chosen; its sliders are the effect's.
    fx->setParam("style", GirlVoiceEffect::Quick);
    REQUIRE(waitFor(5.0, [&] {
        through(*fx, std::vector<float>(480, 0.0f));
        through(*quick, std::vector<float>(480, 0.0f));
        return fx->state() == State::Quick;
    }));
    fx->setParam("pitch", 3.0f);
    quick->setParam("pitch", 3.0f);
    CHECK(through(*fx, x) == through(*quick, x));
}

TEST_CASE("girl voice, realistic: every word in time, silence in pauses, at any rate and block size") {
    if (!engineThere()) return;
    const std::vector<float> check = spoken(1.0);
    if (check.empty()) {
        MESSAGE("SKIPPED: no test speech (tools/make_speech_samples.ps1)");
        return;
    }
    const Files files(tinyChatterbox(), tinyVoices());
    struct Case {
        double rate;
        int block;
    };
    for (const Case& c : {Case{48000.0, 480}, Case{44100.0, 1024}, Case{96000.0, 64}}) {
        CAPTURE(c.rate);
        auto fx = girl(c.rate, c.block);
        REQUIRE(waitFor(30.0, [&] { return fx->state() != State::Loading; }));
        REQUIRE_MESSAGE(fx->state() == State::Running, fx->problem());
        // Nothing for 1 s, 2.5 s of speech, 1.5 s of nothing, 1 s of speech, nothing.
        const auto at = [&](double s) { return static_cast<size_t>(s * c.rate); };
        std::vector<float> x(at(7.5), 0.0f);
        const std::vector<float> said = spoken(2.5, c.rate);
        std::copy(said.begin(), said.end(), x.begin() + static_cast<long>(at(1.0)));
        std::copy(said.begin(), said.begin() + static_cast<long>(at(1.0)), x.begin() + static_cast<long>(at(5.0)));
        const std::vector<float> y = through(*fx, x, c.block);
        REQUIRE(allFinite(y));
        const double late = fx->latencySamples() / c.rate;
        CHECK(late == doctest::Approx(fx->delay()));
        CHECK(late > 0.36); // a piece and what follows it
        CHECK(late < 0.70); // (0.46; a slow PC needs more time for a piece)
        CHECK(fx->missed() == 0);
        CHECK(fx->rested() > 10);
        CHECK(fx->pieces() > 20);
        const auto level = [&](double from, double to) { return gainToDb(rms(y, at(from), at(to) - at(from)) + 1e-9f); };
        MESSAGE(c.rate, " Hz: ", late, " s late; before ", level(0.0, 1.0 + late - 0.25), ", speech ", level(1.2 + late, 3.3 + late), ", pause ", level(4.1 + late, 5.0 + late - 0.25),
                ", speech ", level(5.2 + late, 5.9 + late), " dBFS");
        CHECK(level(0.0, 1.0 + late - 0.25) < -90.0f);
        CHECK(level(1.2 + late, 3.3 + late) == doctest::Approx(-26.0).epsilon(0.2));
        CHECK(level(4.1 + late, 5.0 + late - 0.25) < -90.0f);
        CHECK(level(5.2 + late, 5.9 + late) == doctest::Approx(-26.0).epsilon(0.2));
        // Not a word is cut off at its start: it sounds within 50 ms.
        CHECK(level(1.0 + late, 1.05 + late) > -50.0f);
    }
}

// What the network makes of the silence after a phrase is turned down as far as
// the microphone was silent. Its very last hundredth of a second, too: it came
// at the network's own loudness once, a crackle after every phrase.
TEST_CASE("girl voice, realistic: a soft speaker's voice falls silent without a crackle") {
    if (!engineThere()) return;
    std::vector<float> x = spoken(2.5);
    if (x.empty()) {
        MESSAGE("SKIPPED: no test speech (tools/make_speech_samples.ps1)");
        return;
    }
    const Files files(tinyChatterbox(), tinyVoices());
    auto fx = girl();
    REQUIRE(waitFor(30.0, [&] { return fx->state() != State::Loading; }));
    REQUIRE_MESSAGE(fx->state() == State::Running, fx->problem());
    for (float& v : x) v *= 0.1f; // -46 dBFS
    x.resize(x.size() + 96000, 0.0f);
    const std::vector<float> y = through(*fx, x);
    CHECK(fx->rested() > 3);
    size_t end = y.size();
    while (end > 0 && std::fabs(y[end - 1]) < 1e-9f) --end;
    REQUIRE(end > 9600);
    REQUIRE(end < y.size() - 4800);
    const float last = peak(y, end - 720, 720), before = peak(y, end - 4800, 4080), voice = peak(y, 48000, 48000);
    MESSAGE("the voice ", gainToDb(voice), ", the silence after it ", gainToDb(before), ", its last moment ", gainToDb(last), " dBFS");
    CHECK(last < 1.5f * before);
    CHECK(before < 0.25f * voice);
}

TEST_CASE("girl voice, realistic: noise stays noise-free, the network rests") {
    if (!engineThere()) return;
    const Files files(tinyChatterbox(), tinyVoices());
    auto fx = girl();
    REQUIRE(waitFor(30.0, [&] { return fx->state() == State::Running; }));
    std::mt19937 rng(2);
    std::normal_distribution<float> nd;
    std::vector<float> fan(96000);
    float low = 0.0f;
    for (float& v : fan) v = low += 0.1f * (0.1f * nd(rng) - low);
    for (float& v : fan) v *= 0.02f / 0.022f;
    const std::vector<float> y = through(*fx, fan);
    CHECK(fx->pieces() == 0);
    CHECK(fx->rested() > 5);
    CHECK(rms(y, 48000) == 0.0f);
}

TEST_CASE("girl voice, realistic: another woman, the quick voice and back, while somebody speaks") {
    if (!engineThere()) return;
    const std::vector<float> x = spoken(1.5);
    if (x.empty()) return;
    const Files files(tinyChatterbox(), tinyVoices());
    auto fx = girl();
    REQUIRE(waitFor(30.0, [&] { return fx->state() == State::Running; }));
    std::vector<float> all = through(*fx, x);
    const auto settle = [&](State s) {
        // (It hears of it with the next block.)
        return waitFor(30.0, [&] {
            const std::vector<float> y = through(*fx, std::vector<float>(x.begin(), x.begin() + 480));
            all.insert(all.end(), y.begin(), y.end());
            return fx->state() == s;
        });
    };
    const int realistic = fx->latencySamples();
    const auto asLate = [&] { return std::fabs(fx->latencySamples() - realistic) < 7200.0; }; // (a piece never takes exactly as long)
    fx->setParam("woman", 3.0f);
    CHECK(settle(State::Loading));
    CHECK(fx->latencySamples() < realistic); // the quick voice meanwhile
    CHECK(settle(State::Running));
    CHECK(asLate());
    fx->setParam("style", GirlVoiceEffect::Quick);
    CHECK(settle(State::Quick));
    CHECK(fx->latencySamples() < realistic);
    const std::vector<float> quick = through(*fx, x);
    CHECK(rms(quick, 9600) > 0.01f);
    fx->setParam("style", GirlVoiceEffect::Realistic);
    CHECK(settle(State::Running)); // at once: it was kept
    fx->requestReset();
    const std::vector<float> after = through(*fx, x);
    CHECK(rms(after, 38400) > 0.01f);
    // Another rate of the engine.
    const int before = fx->latencySamples();
    fx->prepare(44100.0, 512);
    REQUIRE(waitFor(30.0, [&] {
        through(*fx, std::vector<float>(512, 0.0f), 512);
        return fx->state() == State::Running && fx->latencySamples() > 10000 && fx->latencySamples() != before;
    }));
    const std::vector<float> slower = through(*fx, spoken(1.5, 44100.0), 512);
    CHECK(rms(slower, 35280) > 0.01f);
    CHECK(allFinite(all));
    CHECK(peak(all) < 1.0f);
}

TEST_CASE("girl voice, realistic: taking it out never waits, and it is back quickly") {
    if (!engineThere()) return;
    const Files files(tinyChatterbox(), tinyVoices());
    for (int k = 0; k < 4; ++k) {
        auto fx = girl();
        if (k > 1) std::this_thread::sleep_for(std::chrono::milliseconds(40 * k)); // somewhere in loading
        const auto t = std::chrono::steady_clock::now();
        fx.reset();
        CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count() < 0.1);
    }
    {
        auto fx = girl();
        REQUIRE(waitFor(30.0, [&] { return fx->state() == State::Running; }));
    }
    auto fx = girl(); // takes the voice over
    CHECK(waitFor(30.0, [&] { return fx->state() == State::Running; }));
}

TEST_CASE("girl voice, realistic: gone again while the AI engine starts (the next test runs this on its own)") {
    GirlVoiceEffect fx;
    fx.prepare(48000, 256);
    if (const char* ms = std::getenv("ECHO_TEST_WAIT")) std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(ms)));
}

TEST_CASE("girl voice, realistic: closing Echo while the AI engine starts ends it") {
    wchar_t exe[MAX_PATH] = {};
    REQUIRE(GetModuleFileNameW(nullptr, exe, MAX_PATH) > 0);
    for (const wchar_t* ms : {L"0", L"10", L"30", L"60", L"120"}) {
        SetEnvironmentVariableW(L"ECHO_TEST_WAIT", ms);
        std::wstring command = L"\"" + std::wstring(exe) + L"\" \"-tc=girl voice, realistic: gone again*\"";
        for (size_t i; (i = command.find(L"voice, ")) != std::wstring::npos;) command.replace(i, 7, L"voice? "); // (a comma ends a pattern)
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        REQUIRE(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
        const bool ended = WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0;
        if (!ended) TerminateProcess(pi.hProcess, 99);
        DWORD code = 99;
        if (ended) GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CHECK_MESSAGE(ended, "closed " << std::atoi(wideToUtf8(ms).c_str()) << " ms after the start");
        CHECK(code == 0);
    }
    SetEnvironmentVariableW(L"ECHO_TEST_WAIT", nullptr);
}

TEST_CASE("girl voice, realistic: what is wrong is told, and trying again helps") {
    if (!engineThere()) return;
    {
        const Files files(tinyChatterbox(), L"C:\\nowhere\\voices.safetensors");
        auto fx = girl();
        REQUIRE(waitFor(10.0, [&] { return fx->state() == State::Problem; }));
        CHECK(fx->problem().find("Install Echo again") != std::string::npos);
        CHECK(fx->latencySamples() == 1008); // the quick voice meanwhile
        GirlVoiceEffect::useForTesting(tinyChatterbox(), tinyVoices({"chloe"}), true);
        fx->retry();
        REQUIRE(waitFor(10.0, [&] { return fx->problem().find("are damaged") != std::string::npos; })); // (Mia isn't in it)
        GirlVoiceEffect::useForTesting(tinyChatterbox(), tinyVoices(), true);
    }
    {
        const Files files(tinyChatterbox(false, "flow.encoder.after_norm.bias"), tinyVoices());
        auto fx = girl();
        REQUIRE(waitFor(20.0, [&] { return fx->state() == State::Problem; }));
        CHECK(fx->problem().find("missing 'flow.encoder.after_norm.bias'") != std::string::npos);
        GirlVoiceEffect::useForTesting(tinyChatterbox(), tinyVoices(), true);
        fx->retry();
        CHECK(waitFor(30.0, [&] { return fx->state() == State::Running; }));
    }
}

TEST_CASE("girl voice, realistic: a graphics card that fails for a moment is tried again") {
    if (!engineThere()) return;
    const Files files(tinyChatterbox(), tinyVoices());
    struct Card {
        ~Card() { GirlVoiceEffect::failForTesting(0); }
    } const card;
    const auto settled = [](GirlVoiceEffect& fx) {
        return waitFor(30.0, [&] { return fx.state() == State::Running || fx.state() == State::Problem; }) && fx.state() == State::Running;
    };
    { // twice while it loads
        GirlVoiceEffect::failForTesting(2);
        auto fx = girl();
        CHECK(settled(*fx)); // (nobody had to press anything)
        CHECK(fx->problem().empty());
    }
    if (const std::vector<float> x = spoken(1.5); !x.empty()) { // while somebody speaks
        auto fx = girl();
        REQUIRE(settled(*fx));
        CHECK(rms(through(*fx, x), 38400) > 0.01f);
        GirlVoiceEffect::failForTesting(1);
        // (It can be back before the sentence is over, so this is watched all along.)
        bool quickMeanwhile = false, gaveUp = false;
        std::vector<float> y;
        for (size_t i = 0; i + 480 <= x.size(); i += 480) {
            const auto at = x.begin() + static_cast<std::ptrdiff_t>(i);
            const std::vector<float> b = through(*fx, std::vector<float>(at, at + 480));
            y.insert(y.end(), b.begin(), b.end());
            const State s = fx->state();
            quickMeanwhile = quickMeanwhile || (s == State::Loading && fx->latencySamples() == 1008);
            gaveUp = gaveUp || s == State::Problem;
        }
        CHECK(quickMeanwhile);
        CHECK(!gaveUp);
        CHECK(rms(y, 48000) > 0.01f);
        CHECK(settled(*fx));
        CHECK(rms(through(*fx, x), 38400) > 0.01f);
    }
    { // for good
        GirlVoiceEffect::failForTesting(1000);
        auto fx = girl();
        REQUIRE(waitFor(30.0, [&] { return fx->state() == State::Problem; }));
        CHECK(fx->problem() == "Your graphics card stopped answering.");
        CHECK(fx->latencySamples() == 1008); // the quick voice
        GirlVoiceEffect::failForTesting(0);
        fx->retry();
        CHECK(waitFor(30.0, [&] { return fx->state() == State::Running; }));
    }
}

TEST_CASE("girl voice, realistic: while the graphics card is busy the quick voice is heard, then it comes back by itself") {
    if (!engineThere()) return;
    const std::vector<float> x = spoken(1.5);
    if (x.empty()) return;
    const Files files(tinyChatterbox(), tinyVoices());
    struct Slow {
        explicit Slow(double s) { GirlVoiceEffect::slowDownForTesting(s); }
        ~Slow() { GirlVoiceEffect::slowDownForTesting(0.0); }
    };
    auto fx = girl();
    std::vector<float> all;
    const auto settle = [&](State s) {
        return waitFor(30.0, [&] {
            if (fx->state() == s) return true;
            const std::vector<float> y = through(*fx, x);
            all.insert(all.end(), y.begin(), y.end());
            return false;
        });
    };
    {
        const Slow slow(0.33); // for 0.32 s of speech
        REQUIRE(settle(State::Busy));
        CHECK(fx->problem().empty());
        CHECK(fx->latencySamples() == 1008); // the quick voice
        CHECK(rms(through(*fx, x), 9600) > 0.01f);
    }
    REQUIRE(settle(State::Running));
    CHECK(rms(through(*fx, x), 38400) > 0.01f);
    CHECK(fx->latencySamples() > 10000);
    {
        const Slow slow(0.4); // somebody starts a game
        REQUIRE(settle(State::Busy));
        CHECK(fx->latencySamples() == 1008);
    }
    CHECK(settle(State::Running)); // and leaves it
    CHECK(rms(through(*fx, x), 38400) > 0.01f);
    CHECK(allFinite(all));
    CHECK(peak(all) < 1.0f);
}

TEST_CASE("girl voice, realistic: beside a game it starts with pieces as long as they need on average, not at best") {
    if (!engineThere()) return;
    const Files files(tinyChatterbox(), tinyVoices());
    struct Game {
        Game() { GirlVoiceEffect::slowDownForTesting(0.05, 0.0, 0.3); } // two pieces in 0.05 s, the third in 0.35 s
        ~Game() { GirlVoiceEffect::slowDownForTesting(0.0); }
    } game;
    auto fx = girl();
    REQUIRE(waitFor(30.0, [&] { return fx->state() == State::Running; }));
    through(*fx, std::vector<float>(480, 0.0f));
    // Two of three pieces of 0.16 s would be there in time, but all three take 0.45 s: longer ones, and time for them.
    CHECK(fx->delay() > 0.24 + 0.2 + 0.2);
    CHECK(fx->delay() < 1.0);
}

TEST_CASE("girl voice, realistic: a graphics chip that falls asleep in pauses makes one word late, not every first one") {
    if (!engineThere()) return;
    const std::vector<float> x = spoken(1.2);
    if (x.empty()) return;
    const Files files(tinyChatterbox(), tinyVoices());
    struct Sleepy {
        Sleepy() { GirlVoiceEffect::slowDownForTesting(0.0, 0.6); }
        ~Sleepy() { GirlVoiceEffect::slowDownForTesting(0.0); }
    } sleepy;
    auto fx = girl();
    REQUIRE(waitFor(30.0, [&] { return fx->state() == State::Running; }));
    fx->setOffline(false);
    // In real time: a pause of 1.6 s and a word. How much of it is late?
    const auto afterPause = [&] {
        auto next = std::chrono::steady_clock::now();
        std::vector<float> y(76800, 0.0f);
        y.insert(y.end(), x.begin(), x.end());
        const uint64_t before = fx->missed();
        for (size_t i = 0; i + 480 <= y.size(); i += 480) {
            float* ch[1] = {&y[i]};
            fx->process(ch, 1, 480);
            std::this_thread::sleep_until(next += std::chrono::milliseconds(10));
        }
        return fx->missed() - before;
    };
    const uint64_t late[3] = {afterPause(), afterPause(), afterPause()};
    MESSAGE("late after a pause: ", late[0] / 48, ", ", late[1] / 48, ", ", late[2] / 48, " ms");
    CHECK(late[0] > 9600);
    CHECK(late[2] < late[0] / 4);
    // A pause too long to be kept awake for, and it is awake all the same: it
    // needn't be kept awake any more (so the next time it does fall asleep).
    GirlVoiceEffect::slowDownForTesting(0.0);
    fx->setOffline(true);
    through(*fx, std::vector<float>(48000 * 13, 0.0f));
    through(*fx, x);
    fx->setOffline(false);
    GirlVoiceEffect::slowDownForTesting(0.0, 0.6);
    const uint64_t again = afterPause();
    MESSAGE("late once it isn't kept awake any more: ", again / 48, " ms");
    CHECK(again > 9600);
}

// -------------------------------------------------------------- its two halves

namespace {
// A voice for a stream: the same upside down, 100 samples late.
class UpsideDown {
public:
    explicit UpsideDown(ai::PieceStream& s, int pieces) : length(pieces), s_(s), thread_([this] { work(); }) {}
    ~UpsideDown() { finish(); }
    void finish() {
        stop_ = true;
        s_.wake();
        if (thread_.joinable()) thread_.join();
    }
    std::atomic<int> length;

private:
    void work() {
        std::vector<float> piece, line(100, 0.0f);
        size_t leftOut = 0;
        int now = length;
        s_.start(now, 100.0, 0.001);
        while (!stop_) {
            if (s_.restarted()) line.assign(100, 0.0f);
            if (const int want = length; want != now) s_.setPiece(now = want, 0.001);
            if (!s_.next(piece, &leftOut)) {
                s_.wait(5);
                continue;
            }
            line.insert(line.end(), piece.begin(), piece.end());
            std::vector<float> out(line.begin(), line.begin() + static_cast<long>(piece.size()));
            line.erase(line.begin(), line.begin() + static_cast<long>(piece.size()));
            for (float& v : out) v = -v;
            s_.put(out.data(), static_cast<int>(out.size()));
        }
        s_.stop();
    }
    ai::PieceStream& s_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

std::vector<float> anySound(double seconds, int block) {
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-0.5f, 0.5f);
    std::vector<float> x(static_cast<size_t>(seconds * 48000.0) / static_cast<size_t>(block) * static_cast<size_t>(block));
    for (float& v : x) v = u(rng);
    return x;
}
} // namespace

TEST_CASE("piece stream: exact to the sample, also when the pieces change their length") {
    for (const int block : {64, 480, 1000}) {
        CAPTURE(block);
        ai::PieceStream s;
        s.setOffline(true);
        s.prepare(48000.0, block);
        UpsideDown voice(s, 4800);
        REQUIRE(waitFor(5.0, [&] { return s.running(); }));
        const std::vector<float> x = anySound(3.0, block);
        std::vector<float> y, none(static_cast<size_t>(block), 0.0f);
        for (size_t i = 0; i < x.size(); i += static_cast<size_t>(block)) {
            if (i > 48000) voice.length = 2400;
            if (i > 96000) voice.length = 3600;
            std::fill(none.begin(), none.end(), 0.0f);
            float* ch[1] = {none.data()};
            s.process(&x[i], ch, 1, block, 0, 1.0f, 0);
            y.insert(y.end(), none.begin(), none.end());
        }
        voice.finish();
        const size_t late = static_cast<size_t>(4800 + 100 + 4080); // piece, lag and the room to make one in
        float most = 0.0f;
        for (size_t i = late + 960; i < y.size(); ++i) most = std::max(most, std::fabs(y[i] + x[i - late]));
        CHECK(most < 1e-6f);
        CHECK(rms(y, 0, late - 480) == 0.0f);
        CHECK(s.underrunSamples == 0);
        CHECK(s.skippedSamples == 0);
        // Without the voice what was given is heard, after a short fade.
        std::vector<float> z(4800, 0.25f);
        for (size_t i = 0; i + static_cast<size_t>(block) <= z.size(); i += static_cast<size_t>(block)) {
            float* ch[1] = {&z[i]};
            s.process(x.data(), ch, 1, block, 0, 1.0f, 0);
        }
        CHECK(z[2000] == 0.25f);
    }
}

TEST_CASE("piece stream: rendering goes on when pieces get longer than the delay") {
    for (const int block : {64, 480, 1000}) {
        CAPTURE(block);
        ai::PieceStream s;
        s.setOffline(true);
        s.prepare(48000.0, block);
        UpsideDown voice(s, 2400);
        REQUIRE(waitFor(5.0, [&] { return s.running(); }));
        const std::vector<float> x = anySound(3.0, block);
        std::vector<float> y, none(static_cast<size_t>(block), 0.0f);
        for (size_t i = 0; i < x.size(); i += static_cast<size_t>(block)) {
            if (i > 48000) voice.length = 24000; // (the delay was 5980)
            std::fill(none.begin(), none.end(), 0.0f);
            float* ch[1] = {none.data()};
            s.process(&x[i], ch, 1, block, 0, 1.0f, 0);
            y.insert(y.end(), none.begin(), none.end());
        }
        voice.finish();
        const size_t late = static_cast<size_t>(24000 + 100 + 8880);
        float most = 0.0f;
        for (size_t i = 100000; i < y.size(); ++i) most = std::max(most, std::fabs(y[i] + x[i - late]));
        CHECK(most < 1e-6f);
        CHECK(s.skippedSamples == 0);
        CHECK(s.underrunSamples <= static_cast<uint64_t>(block)); // (where it changed)
    }
}

namespace {
// UpsideDown without a thread, by the clock of the blocks: pieces of 120 ms
// (60 ms from 9 s on), each made in 10 ms, from 3 to 9 s in 110 ms, which is
// longer than the stream first allows.
struct Simulated {
    std::vector<float> y;         // what comes out,
    std::vector<int> late;        // how late it says it is, and
    std::vector<uint64_t> missed; // how much was too late so far, every 10 ms
    Simulated(const std::vector<float>& x, const std::vector<float>& instead, int block) : y(instead) {
        ai::PieceStream s;
        s.prepare(48000.0, block);
        s.start(5760, 100.0, 0.01); // (and 90 ms to make one in)
        std::vector<float> piece, made, line(100, 0.0f);
        size_t readyAt = 0, leftOut = 0;
        bool busy = false, shorter = false;
        for (size_t i = 0; i + static_cast<size_t>(block) <= x.size(); i += static_cast<size_t>(block)) {
            if (i / 480 >= late.size()) late.push_back(s.latency());
            float* ch[1] = {&y[i]};
            s.process(&x[i], ch, 1, block, 0, 1.0f, 0);
            if (i / 480 >= missed.size()) missed.push_back(s.underrunSamples);
            if (busy && i >= readyAt) {
                s.put(made.data(), static_cast<int>(made.size()));
                busy = false;
            }
            if (busy) continue;
            if (s.restarted()) line.assign(100, 0.0f);
            if (i >= 48000 * 9 && !shorter) {
                s.setPiece(2880, 0.01);
                shorter = true;
            }
            if (!s.next(piece, &leftOut)) continue;
            line.insert(line.end(), piece.begin(), piece.end());
            made.assign(line.begin(), line.begin() + static_cast<long>(piece.size()));
            line.erase(line.begin(), line.begin() + static_cast<long>(piece.size()));
            for (float& v : made) v = -v;
            readyAt = i + (i >= 48000 * 3 && i < 48000 * 9 ? 5280 : 480);
            busy = true;
        }
    }
};
} // namespace

TEST_CASE("piece stream: where pieces keep coming late the voice waits once, and the delay comes down with their length") {
    const int blocks = 2100;
    std::vector<float> x = anySound(21.0, 480);
    std::fill(x.begin() + 1500 * 480, x.begin() + 1550 * 480, 0.0f); // the only pause
    const Simulated run(x, std::vector<float>(x.size(), 0.25f), 480);
    const std::vector<float>& y = run.y;
    const std::vector<int>& late = run.late;
    const std::vector<uint64_t>& missed = run.missed;
    const auto exact = [&](int from, int to) { // blocks: every sample is the voice, as late as it says
        float most = 0.0f;
        for (size_t i = static_cast<size_t>(from) * 480; i < static_cast<size_t>(to) * 480; ++i)
            most = std::max(most, std::fabs(y[i] + x[i - static_cast<size_t>(late[i / 480])]));
        return most < 1e-6f;
    };
    CHECK(late[299] == 5760 + 100 + 4320);
    CHECK(exact(30, 300));
    // From block 300 on a piece takes 110 ms: 20 ms more than there are. The
    // first one is bridged; at the second the voice waits.
    CHECK(missed[299] == 0);
    CHECK(missed[350] > 0);
    CHECK(missed[350] < 48 * 100);
    CHECK(missed.back() == missed[350]);
    CHECK(late[350] > late[299] + 48 * 20);
    CHECK(late[350] < late[299] + 48 * 80);
    size_t quiet = 0, longest = 0, holes = 0;
    for (size_t i = 300 * 480; i < 350 * 480; ++i) {
        quiet = std::fabs(y[i]) < 1e-6f ? quiet + 1 : 0;
        longest = std::max(longest, quiet);
        holes += quiet == 48;
    }
    CHECK(holes == 1); // silence, once
    CHECK(longest > 48 * 15);
    CHECK(exact(350, 1500));
    // Shorter pieces from block 900 on: the next pause takes the delay back.
    CHECK(late[1499] == late[350]);
    CHECK(late.back() < late[299] - 48 * 60);
    CHECK(exact(1600, blocks));
}

TEST_CASE("piece stream: no clicks where a piece is late, where the voice waits and where it goes on") {
    std::vector<float> x(48000 * 7), instead(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        x[i] = 0.3f * static_cast<float>(std::sin(2.0 * kPiD * 90.0 * static_cast<double>(i) / 48000.0));
        instead[i] = 0.3f * static_cast<float>(std::sin(2.0 * kPiD * 130.0 * static_cast<double>(i) / 48000.0));
    }
    for (const int block : {64, 160, 480}) {
        CAPTURE(block);
        const Simulated run(x, instead, block);
        CHECK(run.missed.back() > 480);
        float step = 0.0f;
        for (size_t i = 48000; i < x.size() - 480; ++i) step = std::max(step, std::fabs(run.y[i] - run.y[i - 1]));
        CHECK(step < 0.0075f); // (the sines' own: 0.0051, and the fades')
    }
}

TEST_CASE("speech detector: speech is speech, fans, breathing and typing aren't") {
    const std::vector<float> said = spoken(3.0);
    if (said.empty()) return;
    const auto share = [](const std::vector<float>& x, double rate) {
        SpeechDetector d;
        d.prepare(rate);
        int voice = 0, all = 0;
        for (size_t i = 0; i + 700 <= x.size(); i += 700)
            for (const SpeechDetector::Frame& f : d.hear(&x[i], 700)) {
                voice += f.voice > 0.5f;
                ++all;
            }
        CHECK(all == doctest::Approx(static_cast<double>(x.size()) / rate / d.frameSeconds()).epsilon(0.02));
        return static_cast<double>(voice) / all;
    };
    CHECK(share(said, 48000.0) > 0.5);
    CHECK(share(spoken(3.0, 44100.0), 44100.0) > 0.5);
    CHECK(share(spoken(3.0, 96000.0), 96000.0) > 0.5);
    std::vector<float> soft = said;
    for (float& v : soft) v *= 0.05f;
    CHECK(share(soft, 48000.0) > 0.4); // (how loud it is doesn't matter much)
    // (A fan as loud as the speaker is taken for speech now and then.)
    std::mt19937 rng(5);
    std::normal_distribution<float> nd;
    double loudFan = 0.0;
    for (int draw = 0; draw < 5; ++draw) {
        std::vector<float> fan(48000 * 3), breath(fan.size());
        float low = 0.0f, high = 0.0f;
        for (size_t i = 0; i < fan.size(); ++i) {
            fan[i] = low += 0.05f * (nd(rng) - low);
            const double t = static_cast<double>(i) / 48000.0;
            high += 0.4f * (0.05f * nd(rng) - high);
            breath[i] = high * static_cast<float>(std::pow(std::max(0.0, std::sin(2.0 * kPiD * t / 3.0)), 1.5));
        }
        const float level = dbToGain(-40.0f) / rms(fan);
        for (float& v : fan) v *= level;
        CHECK(share(fan, 48000.0) < 0.02);
        CHECK(share(breath, 48000.0) < 0.02);
        for (float& v : fan) v *= dbToGain(14.0f);
        loudFan += share(fan, 48000.0) / 5.0;
    }
    CHECK(loudFan < 0.15);
    CHECK(share(std::vector<float>(48000, 0.0f), 48000.0) == 0.0);
    WavData keys;
    REQUIRE(readWav(utf8ToWide(std::string(ECHO_TEST_DATA_DIR) + "/noise/keyboard_quick.wav"), keys));
    std::vector<float> typing = resampleOffline(keys.samples, keys.channels, keys.sampleRate, 48000.0);
    CHECK(share(typing, 48000.0) < 0.1);
}
