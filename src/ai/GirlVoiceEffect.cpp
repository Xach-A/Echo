#include "ai/GirlVoiceEffect.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <thread>
#include <utility>

#include "ai/ChatterboxVoice.h"
#include "ai/LoudnessMatch.h"
#include "ai/OrtRuntime.h"
#include "ai/PieceStream.h"
#include "core/Log.h"
#include "core/Resampler.h"
#include "dsp/EffectRegistry.h"
#include "dsp/SpeechDetector.h"
#include "dsp/effects/GirlVoice.h"
#include "session/Paths.h"

namespace echo {

namespace {
const char* const kStyles[] = {"Realistic", "Quick", nullptr};
// Nobody's voices: each is a blend of several people's (docs/AI_VOICE.md).
const char* const kWomen[] = {"Mia", "Chloe", "Ella", "Ruby", "Nora", "Lena", nullptr};
const ParamInfo kGirlParams[] = {
    {"style", "Style", 0.0f, 1.0f, 0.0f, "", ParamScale::Enum, kStyles,
     "Realistic: an AI voice on your graphics card, heard a moment later. Quick: heard almost at once, less like a real woman."},
    {"woman", "Voice", 0.0f, static_cast<float>(std::size(kWomen) - 2), 0.0f, "", ParamScale::Enum, kWomen, "Who you sound like (Realistic)."},
    // Of the quick voice, in its own order.
    {"pitch", "Pitch", -8.0f, 8.0f, 0.0f, "st", ParamScale::Linear, nullptr,
     "Quick: higher or lower. At 0 the middle of your voice becomes that of a young woman's, however high or low you speak."},
    {"lively", "Expression", 0.0f, 200.0f, 100.0f, "%", ParamScale::Linear, nullptr,
     "Quick: how far the pitch goes up and down as you speak. 0% = monotone, 100% = as lively as women usually speak."},
    {"size", "Tone", -2.0f, 2.0f, 0.0f, "", ParamScale::Linear, nullptr,
     "Quick: a darker, larger-sounding voice or a brighter, smaller-sounding one."},
    {"breath", "Breath", 0.0f, 200.0f, 100.0f, "%", ParamScale::Linear, nullptr, "Quick: how breathy the voice is."},
};
constexpr int kStyle = 0, kWoman = 1, kOfQuick = 2;
ECHO_EFFECT_INFO(kGirlInfo, "girl_voice", "Girl Voice", "Voice",
                 "Turns whoever speaks into a young woman, live. Realistic with AI on the graphics card, or quick.", kGirlParams, false);
} // namespace

void registerGirlVoiceEffects(EffectRegistry& r) { registerEffect<ai::GirlVoiceEffect>(r, kGirlInfo); }

namespace ai {

using clock = std::chrono::steady_clock;

namespace {
// Pieces, in tokens (40 ms). A slow or busy graphics card gets longer ones:
// they are hardly more work.
constexpr int kPieces[] = {4, 6, 8}, kPiece = kPieces[0], kLongest = kPieces[2], kAhead = 5;
constexpr double kRingOut = 0.15;   // seconds the last word may ring out
constexpr float kVoice = 0.5f;      // the speech detector's: more is speech,
constexpr float kFar = 1e-3f;       // unless it is this much softer than the speaker (-30 dB: someone else, far away)
constexpr int kPrime = 16;          // samples at 16 kHz, so that a piece is never one short
constexpr auto kKeepFor = std::chrono::seconds(60);
constexpr int kTries = 3;
constexpr double kAfterFailure = 1.0; // seconds before it tries again, longer every time
// A card that needs a larger share of the time than this can't keep up. It is
// left alone for a while then, longer every time (seconds).
constexpr double kBusyAtStart = 0.75, kBusy = 0.9;
constexpr double kFirstWait = 5.0, kLongestWait = 60.0;
// Graphics chips built into processors fall asleep within the first second of
// a pause, and waking one takes up to half a second: too long for the first
// word after it. A slow one, or one that is seen doing that, is kept awake
// for a while (seconds). One that is only slow because of a game isn't.
constexpr double kSlow = 0.1, kStayAwake = 10.0, kAsleep = 0.1;

std::wstring g_model, g_voices; // tests
bool g_onProcessor = false;
std::atomic<double> g_slower{0.0}, g_toWakeUp{0.0}, g_everyThird{0.0};
std::atomic<int> g_failures{0};
bool failsNow(std::string* error) {
    if (g_failures.load() <= 0 || g_failures.fetch_sub(1) <= 0) return false;
    *error = "887A0006 (made up by a test)";
    return true;
}
std::wstring voicesFile() {
    return g_voices.empty() ? (std::filesystem::path(paths::executableDir()) / L"voices" / L"girl-voices.safetensors").wstring() : g_voices;
}

// Someone's id in the voices file.
std::string idOf(int woman) {
    std::string id = kWomen[std::clamp(woman, 0, static_cast<int>(std::size(kWomen)) - 2)];
    id[0] = static_cast<char>(id[0] - 'A' + 'a');
    return id;
}

// Threads whose effect is gone. Taking a voice out doesn't wait for its
// thread, which may be loading for seconds; and a loaded voice stays ready for
// a minute, so that coming back to it takes no loading.
class Backstage {
public:
    static Backstage& instance() {
        OrtRuntime::instance(); // (has to outlive this)
        static Backstage b;
        return b;
    }
    ~Backstage() { finish(); }
    // Waits for all of them; none stays from now on.
    void finish() {
        std::vector<Old> old;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closing_ = true;
            changed_.notify_all();
            std::swap(old, old_);
        }
        for (Old& o : old)
            if (o.thread.joinable()) o.thread.join();
    }
    void retire(std::thread thread, std::shared_ptr<std::atomic<bool>> done) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = old_.begin(); it != old_.end();) {
            if (it->done->load()) {
                it->thread.join();
                it = old_.erase(it);
            } else {
                ++it;
            }
        }
        old_.push_back({std::move(thread), std::move(done)});
    }
    // Called by a thread that is done: returns when the voice was taken over,
    // or after a while.
    void keep(std::unique_ptr<ChatterboxVoice> voice) {
        std::unique_ptr<ChatterboxVoice> gone;
        std::unique_lock<std::mutex> lock(mutex_);
        if (closing_) return;
        std::swap(gone, kept_);
        kept_ = std::move(voice);
        const int mine = ++turn_;
        changed_.notify_all();
        changed_.wait_for(lock, kKeepFor, [&] { return closing_ || turn_ != mine; });
        if (turn_ == mine) gone = std::move(kept_);
        lock.unlock();
    }
    // The one kept, if it was made from this file.
    std::unique_ptr<ChatterboxVoice> take(const std::wstring& file) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!kept_ || kept_->file() != file) return nullptr;
        ++turn_;
        changed_.notify_all();
        return std::move(kept_);
    }

private:
    struct Old {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<Old> old_;
    std::unique_ptr<ChatterboxVoice> kept_;
    int turn_ = 0;
    bool closing_ = false;
};

// How long pieces should be for a card that takes `run` seconds for one, short
// or long.
int pieceFor(double run, int now) {
    const int* p = std::find(std::begin(kPieces), std::end(kPieces), now);
    while (*p < kLongest && run > 0.8 * 0.04 * *p) ++p;
    while (*p > kPiece && run < 0.6 * 0.04 * p[-1]) --p;
    return *p;
}

// For the panel; Windows' and ONNX Runtime's own words are in the log.
std::string inPlainWords(const std::string& error) {
    if (error.find("8007000E") != std::string::npos) return "Your graphics card has too little free memory for this voice.";
    if (error.find("887A00") != std::string::npos) return "Your graphics card stopped answering.";
    return error;
}
} // namespace

std::wstring girlVoicePath() { return g_model.empty() ? paths::appDataDir() + L"\\ai\\chatterbox-s3gen.safetensors" : g_model; }

// Lives as long as the effect or its thread, whichever ends later.
class GirlVoiceMaker {
public:
    PieceStream stream;
    std::atomic<bool> stop{false}, again{false};
    std::atomic<int> style{GirlVoiceEffect::Realistic}, woman{0};
    std::atomic<double> rate{0.0};
    std::atomic<int> state{static_cast<int>(GirlVoiceEffect::State::Loading)};
    std::atomic<double> load{0.0};
    std::atomic<uint64_t> pieces{0}, rested{0};

    void work();
    std::string problem() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return problem_;
    }

private:
    using State = GirlVoiceEffect::State;
    void set(State s) { state.store(static_cast<int>(s)); }
    void fail(const std::string& what) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            problem_ = inPlainWords(what);
        }
        ECHO_LOG_WARN("Girl Voice: %s", what.c_str());
        set(State::Problem);
        failed_ = true;
        voice_.reset();
    }
    // The graphics card may have started afresh (a driver update, a crash; weak
    // ones hang now and then while the voice loads): so does the voice, a few
    // times.
    void lost(const std::string& what) {
        const bool goesOn = ++tries_ < kTries;
        if (goesOn) set(State::Loading); // (first: letting go of the card can take a while)
        stream.stop();
        rate_ = 0.0;
        if (!goesOn) {
            fail(what);
            return;
        }
        voice_.reset(); // (Windows gives no new access to the card while the old one is held)
        const double wait = (g_onProcessor ? 0.1 : 1.0) * kAfterFailure * tries_;
        nextTry_ = clock::now() + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(wait));
        ECHO_LOG_WARN("Girl Voice: %s (next try in %.0f s)", what.c_str(), wait);
    }
    bool wanted() const { return !stop.load() && style.load() == GirlVoiceEffect::Realistic; }
    // Rendering to a file takes the time it takes.
    bool timeMatters() const { return (!g_onProcessor && !stream.offline()) || g_slower.load() > 0.0; }
    bool prepare();  // everything needed for the stream; false: not (yet) possible
    void restart();  // the stream starts afresh
    bool make(const float* in, int length, std::vector<float>& out, double* took, std::string* error);
    bool measure(std::string* error); // how long a piece takes
    bool piece();    // makes the voice of the first piece in in_
    void busy();     // the graphics card can't keep up

    mutable std::mutex mutex_;
    std::string problem_;
    std::unique_ptr<ChatterboxVoice> voice_;
    std::vector<VoiceExample> women_;
    bool failed_ = false;
    int tries_ = 0;
    double rate_ = 0.0;
    double run_ = 0.0, longest_ = 0.0; // seconds a piece takes: on average, at most (lately)
    bool steady_ = false;              // about the same every time: no game is using the card
    int made_ = 0;
    double wait_ = 0.0; // before the next try, after it couldn't keep up
    clock::time_point nextTry_{}, began_{};
    int length_ = kPiece, row_ = 0;
    double silent_ = 0.0; // seconds since somebody spoke
    double rested_ = 0.0; // seconds since the graphics card had a piece to make
    bool dozes_ = false;  // it falls asleep then, and takes long to wake up
    clock::time_point worked_{}; // when it last had something to do
    SpeechDetector detector_;
    Resampler down_, up_;
    LoudnessMatch match_;
    float gain_ = 0.0f; // from the microphone to the networks
    std::vector<float> chunk_, in_, told_, out_, ready_;
};

void GirlVoiceMaker::restart() {
    down_.reset();
    up_.reset();
    match_.reset();
    detector_.reset();
    in_.assign(kPrime, 0.0f);
    silent_ = 1e3;
    row_ = 0;
    gain_ = 0.0f;
    voice_->reset();
}

bool GirlVoiceMaker::make(const float* in, int length, std::vector<float>& out, double* took, std::string* error) {
    const auto t = clock::now();
    if (failsNow(error) || !voice_->run(in, length, kAhead, out, error)) return false;
    const double more = g_slower.load() + (t - worked_ > std::chrono::milliseconds(500) ? g_toWakeUp.load() : 0.0) +
                        (++made_ % 3 == 0 ? g_everyThird.load() : 0.0);
    if (more > 0.0) std::this_thread::sleep_for(std::chrono::duration<double>(more));
    worked_ = clock::now();
    *took = std::chrono::duration<double>(worked_ - t).count();
    return true;
}

// A graphics card with nothing else to do takes about the same time for every
// piece: then a few will do. Beside a game it takes several times as long for
// one as for another: then it is the average of more.
bool GirlVoiceMaker::measure(std::string* error) {
    std::vector<float> in(static_cast<size_t>(kPiece) * ChatterboxVoice::kInToken), sound;
    for (size_t i = 0; i < in.size(); ++i) in[i] = 0.1f * static_cast<float>(std::sin(0.05 * static_cast<double>(i)));
    constexpr int kWarmUp = 3, kFew = 3, kMany = 12;
    double sum = 0.0, least = 0.0;
    int tooLong = 0;
    steady_ = false;
    longest_ = 0.0;
    for (int k = -kWarmUp; k < kMany && !steady_; ++k) {
        double took = 0.0;
        if (!make(in.data(), kPiece, sound, &took, error)) return false;
        tooLong = k > -kWarmUp && took > 2.0 * 0.04 * kLongest ? tooLong + 1 : 0;
        if (tooLong == 2) { // far too long: no need for more
            run_ = took;
            return true;
        }
        if (k < 0) continue; // (warming up)
        sum += std::min(took, 0.04 * kLongest); // (one long wait doesn't make a card busy)
        run_ = sum / (k + 1);
        least = k == 0 ? took : std::min(least, took);
        longest_ = std::max(longest_, took);
        steady_ = k + 1 >= kFew && longest_ < std::max(1.3 * least, 0.25 * 0.04 * kPiece);
    }
    return true;
}

void GirlVoiceMaker::busy() {
    stream.stop();
    rate_ = 0.0;
    wait_ = g_onProcessor ? 0.3 : std::clamp(2.0 * wait_, kFirstWait, kLongestWait);
    nextTry_ = clock::now() + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(wait_));
    set(State::Busy);
    ECHO_LOG_INFO("Girl Voice: the graphics card can't keep up (%.0f ms for a piece); next try in %.0f s", run_ * 1000.0, wait_);
}

bool GirlVoiceMaker::prepare() {
    const double rateNow = rate.load();
    std::string error;
    if (!voice_) {
        stream.stop();
        rate_ = 0.0;
        if (clock::now() < nextTry_) return false;
        if (!OrtRuntime::instance().ensureLoaded()) {
            set(State::NeedsEngine);
            return false;
        }
        std::error_code ec;
        if (!std::filesystem::exists(girlVoicePath(), ec)) {
            set(State::NeedsModel);
            return false;
        }
        set(State::Loading);
        if (women_.empty() && !loadVoiceExamples(voicesFile(), women_, &error)) {
            fail("The voices that come with Echo are missing or damaged. Install Echo again to bring them back.");
            return false;
        }
    }
    const std::string id = idOf(woman.load());
    const auto who = std::find_if(women_.begin(), women_.end(), [&](const VoiceExample& v) { return v.id == id; });
    if (who == women_.end()) {
        fail("The voices that come with Echo are damaged. Install Echo again to bring them back.");
        return false;
    }
    const auto start = clock::now();
    const auto since = [&] { return std::chrono::duration<double>(clock::now() - start).count(); };
    if (!voice_) voice_ = Backstage::instance().take(girlVoicePath());
    if (!voice_) {
        auto made = std::make_unique<ChatterboxVoice>();
        if (failsNow(&error) || !made->load(girlVoicePath(), *who, {}, &error, g_onProcessor)) {
            lost(error);
            return false;
        }
        voice_ = std::move(made);
        run_ = 0.0;
        ECHO_LOG_INFO("Girl Voice: loaded in %.1f s on %s", since(), voice_->provider().c_str());
    }
    if (voice_->voice().id != id) {
        stream.stop();
        rate_ = 0.0;
        set(State::Loading);
        if (!voice_->setVoice(*who, &error)) {
            lost(error);
            return false;
        }
    }
    if (rate_ == rateNow || rateNow <= 0.0) return rate_ > 0.0;
    stream.stop();
    if (clock::now() < nextTry_) return false;
    if (!measure(&error)) {
        lost(error);
        return false;
    }
    if (timeMatters() && run_ > kBusyAtStart * 0.04 * kLongest) {
        busy();
        return false;
    }
    length_ = timeMatters() ? pieceFor(run_, kPiece) : kPiece;
    dozes_ = timeMatters() && steady_ && run_ > kSlow;
    rested_ = 0.0;
    const double in = ChatterboxVoice::kInRate, outRate = ChatterboxVoice::kOutRate;
    down_.prepare(1, rateNow / in, static_cast<int>(rateNow * 0.04 * kLongest) + 64, ResamplerQuality::High);
    up_.prepare(1, outRate / rateNow, kLongest * ChatterboxVoice::kOutToken + 64, ResamplerQuality::High);
    detector_.prepare(rateNow);
    match_.prepare(in, outRate, voice_->level());
    rate_ = rateNow;
    restart();
    stream.start(static_cast<int>(std::lround(rateNow * 0.04 * length_)), rateNow * (0.04 * kAhead + kPrime / in), run_);
    began_ = clock::now();
    set(State::Running);
    ECHO_LOG_INFO("Girl Voice: %s, ready after %.1f s, %.0f ms for a piece of %d", idOf(woman.load()).c_str(), since(), run_ * 1000.0, length_ * 40);
    return true;
}

bool GirlVoiceMaker::piece() {
    const int n = length_ * ChatterboxVoice::kInToken;
    match_.hear(in_.data(), n, silent_ < 0.04 * length_);
    const float gain = match_.toKnown(), from = gain_ > 0.0f ? std::min(gain_, gain) : gain; // (down at once, up over the piece)
    told_.resize(static_cast<size_t>(n));
    for (int k = 0; k < n; ++k) told_[static_cast<size_t>(k)] = in_[static_cast<size_t>(k)] * (from + (gain - from) * static_cast<float>(k) / static_cast<float>(n));
    gain_ = gain;
    if (silent_ >= 0.04 * (length_ + kAhead) + kRingOut) {
        voice_->rest(told_.data(), length_, out_); // nobody speaks: the graphics card rests, and noise stays noise
        match_.apply(out_.data(), static_cast<int>(out_.size()), kAhead * 4); // (the last of the voice fades out in it)
        rested.fetch_add(1);
        rested_ += 0.04 * length_;
        if (dozes_ && rested_ < kStayAwake) {
            std::string error;
            voice_->stayAwake(&error); // (if that fails, so does the next piece)
            worked_ = clock::now();
        }
    } else {
        double took = 0.0;
        std::string error;
        if (!make(told_.data(), length_, out_, &took, &error)) {
            lost(error);
            return false;
        }
        const double piece = 0.04 * length_;
        if (rested_ <= 0.4) {
            longest_ = std::max(std::min(took, 2.0 * piece), 0.98 * longest_);
        } else if (!dozes_ || rested_ > kStayAwake + 1.0) { // it was left alone: did it fall asleep?
            const bool before = std::exchange(dozes_, took > longest_ + kAsleep);
            if (dozes_ && !before)
                ECHO_LOG_INFO("Girl Voice: the graphics card falls asleep in pauses (%.0f ms for the next piece); short ones keep it awake now", took * 1000.0);
        }
        rested_ = 0.0;
        run_ += 0.1 * (std::min(took, 2.0 * piece) - run_); // (one long wait doesn't make a card busy)
        load.store(run_ / piece);
        if (clock::now() - began_ > std::chrono::seconds(60)) wait_ = 0.0, tries_ = 0; // all is well (again)
        match_.apply(out_.data(), static_cast<int>(out_.size()), kAhead * 4, voice_->next().data(), static_cast<int>(voice_->next().size()));
        pieces.fetch_add(1);
    }
    in_.erase(in_.begin(), in_.begin() + n);
    return true;
}

void GirlVoiceMaker::work() {
    // A little ahead of a game's own threads: a run is short, and late ones
    // are heard.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    auto idleSince = clock::now();
    while (!stop.load()) {
        if (again.exchange(false)) {
            failed_ = false;
            tries_ = 0;
            nextTry_ = {};
        }
        if (style.load() != GirlVoiceEffect::Realistic || failed_) {
            stream.stop();
            rate_ = 0.0;
            if (!failed_) set(State::Quick);
            if (voice_ && clock::now() - idleSince > kKeepFor) voice_.reset();
            if (style.load() != GirlVoiceEffect::Realistic) {
                failed_ = false;
                tries_ = 0;
                nextTry_ = {};
                wait_ = 0.0;
            }
            stream.wait(1000);
            continue;
        }
        idleSince = clock::now();
        if (!prepare()) {
            if (!failed_) stream.wait(1000);
            continue;
        }
        if (stream.restarted()) restart();
        const int who = woman.load();
        size_t leftOut = 0;
        bool worked = false;
        while (wanted() && voice_ && woman.load() == who && rate.load() == rate_ && stream.next(chunk_, &leftOut)) {
            worked = true;
            if (leftOut > 0) restart(); // it goes on after the gap
            // (Three frames in a row: a key is shorter.)
            for (const SpeechDetector::Frame& f : detector_.hear(chunk_.data(), static_cast<int>(chunk_.size()))) {
                row_ = f.voice > kVoice && f.power > kFar * match_.usual() ? row_ + 1 : 0;
                silent_ = row_ >= 3 ? 0.0 : silent_ + detector_.frameSeconds();
            }
            down_.push(chunk_.data(), static_cast<int>(chunk_.size()));
            const double toIn = rate_ / ChatterboxVoice::kInRate, fromOut = ChatterboxVoice::kOutRate / rate_;
            const int got = down_.outputAvailable(toIn);
            const size_t had = in_.size();
            in_.resize(had + static_cast<size_t>(got));
            down_.pull(&in_[had], got, toIn);
            while (voice_ && in_.size() >= static_cast<size_t>(length_) * ChatterboxVoice::kInToken) {
                if (!piece()) break;
                up_.push(out_.data(), static_cast<int>(out_.size()));
                ready_.resize(static_cast<size_t>(up_.outputAvailable(fromOut)));
                up_.pull(ready_.data(), static_cast<int>(ready_.size()), fromOut);
                stream.put(ready_.data(), static_cast<int>(ready_.size()));
            }
            if (!voice_ || !timeMatters()) continue;
            if (length_ == kLongest && run_ > kBusy * 0.04 * length_) {
                busy();
                break;
            }
            if (const int better = pieceFor(run_, length_); better != length_) {
                length_ = better;
                stream.setPiece(static_cast<int>(std::lround(rate_ * 0.04 * length_)), run_);
            }
        }
        if (!worked) stream.wait(200);
    }
    stream.stop();
    if (voice_) Backstage::instance().keep(std::move(voice_));
}

// ---------------------------------------------------------------------------

GirlVoiceEffect::GirlVoiceEffect() : Effect(kGirlInfo), quick_(makeQuickGirlVoice()), maker_(std::make_shared<GirlVoiceMaker>()) {}

GirlVoiceEffect::~GirlVoiceEffect() {
    maker_->stop = true;
    maker_->stream.wake();
}

GirlVoiceThreads::~GirlVoiceThreads() { Backstage::instance().finish(); }

void GirlVoiceEffect::useForTesting(const std::wstring& model, const std::wstring& voices, bool onProcessor) {
    g_model = model;
    g_voices = voices;
    g_onProcessor = onProcessor;
}

void GirlVoiceEffect::slowDownForTesting(double seconds, double toWakeUp, double everyThird) {
    g_slower = seconds;
    g_toWakeUp = toWakeUp;
    g_everyThird = everyThird;
}

void GirlVoiceEffect::failForTesting(int times) { g_failures = times; }

GirlVoiceEffect::State GirlVoiceEffect::state() const { return static_cast<State>(maker_->state.load()); }
std::string GirlVoiceEffect::problem() const { return maker_->problem(); }
void GirlVoiceEffect::retry() {
    maker_->again = true;
    maker_->stream.wake();
}
double GirlVoiceEffect::delay() const { return maker_->stream.latency() / sr_; }
double GirlVoiceEffect::load() const { return maker_->load.load(); }
uint64_t GirlVoiceEffect::missed() const { return maker_->stream.underrunSamples.load(); }
uint64_t GirlVoiceEffect::pieces() const { return maker_->pieces.load(); }
uint64_t GirlVoiceEffect::rested() const { return maker_->rested.load(); }

int GirlVoiceEffect::latencySamples() const { return maker_->stream.running() ? maker_->stream.latency() : quick_->latencySamples(); }

void GirlVoiceEffect::setOffline(bool offline) { maker_->stream.setOffline(offline); }

void GirlVoiceEffect::onPrepare() {
    quick_->prepare(sr_, maxBlock_);
    maker_->stream.prepare(sr_, maxBlock_);
    mono_.assign(static_cast<size_t>(maxBlock_), 0.0f);
    maker_->style = pi(kStyle);
    maker_->woman = pi(kWoman);
    maker_->rate = sr_;
    if (!started_) {
        started_ = true;
        auto done = std::make_shared<std::atomic<bool>>(false);
        Backstage::instance().retire(std::thread([maker = maker_, done] {
                                         maker->work();
                                         done->store(true);
                                     }),
                                     done);
    }
    maker_->stream.wake();
}

void GirlVoiceEffect::onReset() {
    quick_->resetState();
    maker_->stream.reset();
}

void GirlVoiceEffect::processImpl(float* const* ch, int numCh, int n) {
    if (const int s = pi(kStyle); maker_->style.exchange(s) != s) maker_->stream.wake();
    if (const int w = pi(kWoman); maker_->woman.exchange(w) != w) maker_->stream.wake();
    for (int i = 0; i < n; ++i) mono_[static_cast<size_t>(i)] = numCh > 1 ? 0.5f * (ch[0][i] + ch[1][i]) : ch[0][i];
    for (int k = 0; k < quick_->numParams(); ++k) quick_->setParam(k, p(kOfQuick + k));
    quick_->process(ch, numCh, n);
    for (int k = 0; k < kVisSlots; ++k) vis[k].store(quick_->vis[k].load(std::memory_order_relaxed), std::memory_order_relaxed);
    maker_->stream.process(mono_.data(), ch, numCh, n, quick_->latencySamples(), 1.0f, 0);
}

} // namespace ai
} // namespace echo
