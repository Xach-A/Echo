#include "ai/AiVoiceEffect.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>

#include "ai/RvcVoice.h"
#include "core/Log.h"
#include "dsp/EffectRegistry.h"
#include "session/Paths.h"

namespace echo {

namespace {
const char* const kQualityNames[] = {"Fastest", "Fast", "Balanced", "Smooth", "Smoothest", nullptr};
const ParamInfo kAiParams[] = {
    {"pitch", "Pitch", -24.0f, 24.0f, 0.0f, "st", ParamScale::Linear, nullptr,
     "Pitch shift passed to the model (only if the model supports it)"},
    {"mix", "Mix", 0.0f, 100.0f, 100.0f, "%", ParamScale::Linear},
    {"latency", "Buffer", 100.0f, 2000.0f, 100.0f, "ms", ParamScale::Linear, nullptr,
     "Least delay. The delay is never shorter than the voice needs (see Quality). Raise it if you hear dropouts."},
    {"index", "Voice match", 0.0f, 100.0f, 50.0f, "%", ParamScale::Linear, nullptr,
     "RVC voices with an index: how strongly the index pulls your speech towards the voice's own sound"},
    // Saved as "response" (its name before Echo 0.1.2).
    {"response", "Quality", 0.0f, 4.0f, 2.0f, "", ParamScale::Enum, kQualityNames,
     "RVC voices: faster is heard sooner, smoother sounds cleaner but a little later"},
};
constexpr int kQualitySteps = 5;
constexpr int kSearchMs = 10; // how far a new piece may shift to line up with the last
constexpr int kDecodeMarginMs = 60; // made before the piece too, so it isn't at the vocoder's edge
constexpr int kLeastContextMs = 400, kLongestPieceMs = 300; // for slow PCs
ECHO_EFFECT_INFO(kAiInfo, "ai_voice", "AI Voice Conversion", "AI",
                 "Runs a voice model you added (RVC or ONNX) off the audio thread.", kAiParams, false);
} // namespace

void registerAiEffects(EffectRegistry& r) { registerEffect<ai::AiVoiceEffect>(r, kAiInfo); }

namespace ai {

namespace {
// Below this nobody speaks: noise removal leaves less, and a voice made from
// room noise is only more noise. A pause this long past the end of the piece
// being made lets the last word ring out.
constexpr float kQuiet = 0.001f;
constexpr int kRingOutMs = 150;
// A graphics card that converts a piece in this time gets short pieces.
constexpr double kFastRunSec = 0.024;
// So does one that is only busy: with a game in front of it, Windows leaves a
// voice about a seventh of the card. Its pieces get longer then. Being able to
// makes a run about 3 % longer on a fast card, a longer piece hardly more.
constexpr int kLongestLiveMs = 240;
constexpr double kTooBusy = 0.75; // of the longest piece's time
} // namespace

AiVoiceEffect::AiVoiceEffect() : Effect(kAiInfo) {
}

AiVoiceEffect::~AiVoiceEffect() {
    stop_ = true;
    stream_.wake();
    if (worker_.joinable()) worker_.join();
}

const char* AiVoiceEffect::visLabel(int s) const {
    switch (s) {
    case 0: return "Status";
    default: return nullptr;
    }
}

void AiVoiceEffect::setModel(const ModelManifest& m, bool preferGpu) { select(m, preferGpu, false); }

void AiVoiceEffect::select(const ModelManifest& m, bool preferGpu, bool gpuAuto) {
    {
        std::lock_guard<std::mutex> lock(modelMutex_);
        pending_ = m;
        pendingGpu_ = preferGpu;
        gpuAuto_ = gpuAuto;
        modelName_ = m.name;
        modelKind_ = m.kind;
        modelId_ = m.id;
    }
    setStatus(AiStatus::Loading, "Loading " + m.name + "...");
    modelDirty_ = true;
    stream_.wake();
    if (!worker_.joinable()) worker_ = std::thread(&AiVoiceEffect::workerMain, this);
}

void AiVoiceEffect::setPreferGpu(bool gpu) {
    bool reload = false;
    {
        std::lock_guard<std::mutex> lock(modelMutex_);
        if (pendingGpu_ == gpu && !gpuAuto_) return;
        pendingGpu_ = gpu;
        gpuAuto_ = false;
        reload = pending_.valid;
    }
    if (reload) {
        setStatus(AiStatus::Loading, "Loading " + modelName() + "...");
        modelDirty_ = true;
        stream_.wake();
    }
}

bool AiVoiceEffect::prefersGpu() const {
    std::lock_guard<std::mutex> lock(modelMutex_);
    return pendingGpu_;
}

void AiVoiceEffect::clearModel() {
    {
        std::lock_guard<std::mutex> lock(modelMutex_);
        pending_ = ModelManifest{};
        modelName_.clear();
        modelKind_.clear();
        modelId_.clear();
    }
    modelDirty_ = true;
    stream_.wake();
    if (!worker_.joinable()) setStatus(AiStatus::NoModel, "No model selected");
}

std::string AiVoiceEffect::saveState() const {
    std::lock_guard<std::mutex> lock(modelMutex_);
    if (modelId_.empty()) return {};
    if (gpuAuto_) return modelId_;
    return modelId_ + (pendingGpu_ ? "|gpu" : "|cpu");
}

void AiVoiceEffect::loadState(const std::string& state) {
    const auto bar = state.find('|');
    restoreId_ = state.substr(0, bar);
    restoreGpu_ = bar != std::string::npos && state.substr(bar + 1) == "gpu";
    restoreGpuAuto_ = bar == std::string::npos;
    std::lock_guard<std::mutex> lock(modelMutex_);
    modelId_ = restoreId_;
    pendingGpu_ = restoreGpu_;
    gpuAuto_ = restoreGpuAuto_;
}

std::string AiVoiceEffect::modelName() const {
    std::lock_guard<std::mutex> lock(modelMutex_);
    return modelName_;
}

std::string AiVoiceEffect::modelKind() const {
    std::lock_guard<std::mutex> lock(modelMutex_);
    return modelKind_;
}

std::string AiVoiceEffect::statusText() const {
    std::lock_guard<std::mutex> lock(modelMutex_);
    return statusText_;
}

std::string AiVoiceEffect::providerName() const {
    std::lock_guard<std::mutex> lock(modelMutex_);
    return provider_;
}

void AiVoiceEffect::setStatus(AiStatus s, const std::string& text) {
    {
        std::lock_guard<std::mutex> lock(modelMutex_);
        statusText_ = text;
    }
    status_ = static_cast<int>(s);
    vis[0].store(static_cast<float>(s), std::memory_order_relaxed);
}

int AiVoiceEffect::latencySamples() const { return stream_.latency(); }

double AiVoiceEffect::delayWith(int quality) const {
    const bool running = status() == AiStatus::Running && stream_.running();
    if (running && loadedQuality.load() == quality) return latencySamples() / sr_;
    const bool fast = prefersGpu() && fastCard_.load();
    StreamPlan plan = rvcStreamPlan(quality, fast);
    double room = plan.chunkMs * 0.00025 + 0.06;
    if (running) {
        room = stream_.room();
        // A slow PC needs pieces of this length with the other steps too.
        const int now = loadedQuality.load(), piece = pieceMs.load();
        if (now >= 0 && piece > rvcStreamPlan(now, fast).chunkMs) plan.chunkMs = std::max(plan.chunkMs, piece);
    }
    return plan.chunkMs * 0.001 + room + (std::min(plan.crossfadeMs, plan.chunkMs / 2) + plan.lookaheadMs + kSearchMs / 2) * 0.001;
}

void AiVoiceEffect::onPrepare() {
    if (const double was = rate_.exchange(sr_); was != sr_ && worker_.joinable()) {
        stream_.stop(); // (at the old rate it would speak lower or higher)
        modelDirty_ = true;
        stream_.wake();
    }
    stream_.prepare(sr_, maxBlock_);
    mono_.assign(static_cast<size_t>(maxBlock_), 0.0f);
    // Re-select the model saved with the session (the user chose it before).
    if (!restoreId_.empty()) {
        const std::string id = restoreId_;
        restoreId_.clear();
        for (const auto& m : scanModels(paths::modelsDir()))
            if (m.id == id && m.valid) {
                select(m, restoreGpu_, restoreGpuAuto_);
                return;
            }
        setStatus(AiStatus::Error, "Saved model '" + id + "' is no longer installed");
    }
}

void AiVoiceEffect::processImpl(float* const* ch, int numCh, int n) {
    for (int i = 0; i < n; ++i) mono_[static_cast<size_t>(i)] = numCh > 1 ? 0.5f * (ch[0][i] + ch[1][i]) : ch[0][i];
    stream_.process(mono_.data(), ch, numCh, n, 0, p(1) / 100.0f, static_cast<int>(p(2) * 0.001 * sr_));
}

namespace {

// How long one run takes on average, and whether they all take about the
// same: on a card that is busy with a game some take far longer than others.
struct RunTime {
    double seconds = 0.0;
    bool steady = true;
};

// Time a loaded voice on a voice-like buzz (silence would skip the pitch
// tracking), after a warm-up run: graphics cards are slow the first time. Two
// runs will do; on a `card` that turns out slower than most, more, with pauses
// of all lengths before them. (Back to back they fall into step with a game's
// pictures, each as slow as the last, and look like a slow card's.)
RunTime timeRuns(VoiceConverter& v, int samples, int sampleRate, bool card) {
    std::vector<float> in(static_cast<size_t>(samples), 0.0f), out;
    for (size_t i = 0; i < in.size(); ++i)
        for (int h = 1; h <= 8; ++h)
            in[i] += 0.1f / h * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 140.0 * h * static_cast<double>(i) / sampleRate));
    std::string err;
    v.run(in.data(), samples, 0.0f, out, &err);
    double total = 0.0, least = 1e9, longest = 0.0;
    for (int n = 1;; ++n) {
        if (n > 2 && card) std::this_thread::sleep_for(std::chrono::milliseconds(n * 7 % 17));
        const auto t0 = std::chrono::steady_clock::now();
        v.run(in.data(), samples, 0.0f, out, &err);
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        total += took;
        least = std::min(least, took);
        longest = std::max(longest, took);
        const bool same = longest < 1.15 * least;
        if (n >= 12 || (n >= 2 && (!card || longest < kFastRunSec)) || (n >= 7 && same)) return {total / n, same || longest < kFastRunSec};
    }
}

} // namespace

StreamPlan rvcStreamPlan(int quality, bool fastCard) {
    // chunk, context, crossfade, lookahead. Measured (docs/AI_VOICE.md): 2 s
    // of context sounded best, also right after a pause (longer is worse
    // after one); shorter pieces cost little with it. Lookahead is worth more
    // than a long crossfade: the pieces fit together (RvcVoice::setAdvance).
    static const StreamPlan kPlans[kQualitySteps] = {
        {80, 2000, 20, 0, 0}, {100, 2000, 20, 10, 0}, {120, 2000, 20, 40, 0}, {150, 2000, 20, 80, 0}, {200, 2000, 20, 130, 0}};
    static const StreamPlan kFast[kQualitySteps] = {{40, 2000, 20, 40, kLongestLiveMs},
                                                    {60, 2000, 20, 40, kLongestLiveMs},
                                                    {80, 2000, 20, 60, kLongestLiveMs},
                                                    {80, 2000, 20, 110, kLongestLiveMs},
                                                    {200, 2000, 20, 130, kLongestLiveMs}};
    return (fastCard ? kFast : kPlans)[std::clamp(quality, 0, kQualitySteps - 1)];
}

bool refitStreamPlan(StreamPlan& plan, double runSec, double featureSec) {
    // Fits when it adds no delay (see PieceStream::setPiece) or, on a slower
    // PC, when it still takes at most 55 % of the time.
    const double budget = std::max((plan.chunkMs * 0.00025 + 0.03) / 1.5, plan.chunkMs * 0.00055);
    if (runSec <= budget) return false;
    const int edge = plan.crossfadeMs + kSearchMs + plan.lookaheadMs + kDecodeMarginMs; // made besides the piece
    const int least = std::max(kLeastContextMs, edge + 100);
    // The speech features and the pitch grow with the block; the voice network
    // mostly makes the newest audio.
    const double features = std::clamp(featureSec, 1e-4, std::max(1e-4, runSec)), voice = std::max(0.0, runSec - features);
    const double block = plan.contextMs + plan.chunkMs;
    StreamPlan next = plan;
    if (plan.contextMs > least) { // aim a little under the budget with what is left for them
        const double fit = std::max(0.0, budget * 0.9 - voice) / features * block - plan.chunkMs;
        next.contextMs = std::max(least, std::min(plan.contextMs - 100, static_cast<int>(fit) / 100 * 100));
    }
    // It has to keep up, with something to spare: a run may take 75 % of its
    // piece. Longer pieces make less audio twice (and about half of a run is
    // the same work for any length).
    const auto takes = [&](int piece) {
        return features * (next.contextMs + piece) / block + voice * (0.45 + 0.55 * (piece + edge) / (plan.chunkMs + edge));
    };
    if (next.contextMs <= least)
        while (next.chunkMs < kLongestPieceMs && takes(next.chunkMs) > next.chunkMs * 0.00075) next.chunkMs += 20;
    if (next.contextMs == plan.contextMs && next.chunkMs == plan.chunkMs) return false;
    plan = next;
    return true;
}

int livePieceMs(const StreamPlan& plan, double runSec, int nowMs) {
    // Some runs take twice as long as others on a busy card, so they get no
    // more than 60 % of their piece on average; and a piece gets shorter
    // again only once there is clearly room for that.
    static constexpr int kSteps[] = {80, 120, 160, 240};
    const auto longer = [&](int ms) {
        for (int s : kSteps)
            if (s > ms && s <= plan.longestMs) return s;
        return ms;
    };
    const auto shorter = [&](int ms) {
        int best = plan.chunkMs;
        for (int s : kSteps)
            if (s > best && s < ms) best = s;
        return best;
    };
    while (runSec > nowMs * 0.0006 && longer(nowMs) > nowMs) nowMs = longer(nowMs);
    while (nowMs > plan.chunkMs && runSec < shorter(nowMs) * 0.00045) nowMs = shorter(nowMs);
    return nowMs;
}

void AiVoiceEffect::workerMain() {
    std::unique_ptr<VoiceConverter> model;
    ModelManifest m;
    Resampler down, up;
    StreamPlan plan;
    double ratioDown = 1.0, ratioUp = 1.0;
    double runSec = 0.0, lastRunSec = 0.0; // seconds a run takes: lately, and the last one
    int chunkEng = 0, ctxModel = 0, xfModel = 0, searchModel = 0, laModel = 0;
    std::vector<float> chunkIn, history, modelIn, modelOut, wav, emitted, tail, fadeIn, tmp, outEng;
    bool haveTail = false;
    bool continuous = false; // the next block follows on from the last
    int quiet = 0;           // model samples since the last sound
    // A little ahead of a game's own threads: a run is short, and late ones
    // are heard.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    using clock = std::chrono::steady_clock;
    float avgMs = 0.0f;

    // Pieces of this length from now on. The voice always hears as much: what a
    // longer piece takes is missing from the context.
    auto setPiece = [&](int ms) {
        chunkEng = static_cast<int>(rate_.load() * ms / 1000.0);
        ctxModel = m.sampleRate * (plan.contextMs + plan.chunkMs - ms) / 1000;
        pieceMs = ms;
    };
    auto resetStream = [&]() {
        down.reset();
        up.reset();
        std::fill(history.begin(), history.end(), 0.0f);
        haveTail = false;
        continuous = false;
        quiet = static_cast<int>(history.size());
    };
    auto emit = [&]() { // hands the finished piece over
        up.push(emitted.data(), static_cast<int>(emitted.size()));
        const int outN = up.outputAvailable(ratioUp);
        outEng.resize(static_cast<size_t>(outN));
        up.pull(outEng.data(), outN, ratioUp);
        stream_.put(outEng.data(), outN);
    };
    auto qualityParam = [&]() { return std::clamp(static_cast<int>(std::lround(p(4))), 0, kQualitySteps - 1); };

    int quality = -1;     // the Quality an RVC voice was loaded with
    int seenQuality = -1; // the newest value of the control, and since when
    clock::time_point seenAt{};
    while (!stop_.load()) {
        if (model && m.kind == "rvc") {
            // A new Quality rebuilds the voice: wait until the slider rests.
            const int q = qualityParam();
            if (q != seenQuality) {
                seenQuality = q;
                seenAt = clock::now();
            } else if (q != quality && clock::now() - seenAt >= std::chrono::milliseconds(400)) {
                modelDirty_ = true;
            }
        }
        if (modelDirty_.exchange(false)) {
            stream_.stop();
            model.reset();
            ModelManifest next;
            bool gpu = false, gpuAuto = false, fixedPlan = false;
            {
                std::lock_guard<std::mutex> lock(modelMutex_);
                next = pending_;
                gpu = pendingGpu_;
                gpuAuto = gpuAuto_;
                fixedPlan = haveTestPlan_;
                plan = testPlan_;
            }
            if (gpuAuto && next.valid) {
                OrtRuntime& rt = OrtRuntime::instance();
                gpu = rt.ensureLoaded() && rt.gpuRecommended();
                std::lock_guard<std::mutex> lock(modelMutex_);
                if (gpuAuto_) {
                    pendingGpu_ = gpu;
                    gpuAuto_ = false;
                }
            }
            if (!next.valid) {
                setStatus(AiStatus::NoModel, next.error.empty() ? "No model selected" : next.error);
            } else {
                setStatus(AiStatus::Loading, "Loading " + next.name + "...");
                std::unique_ptr<VoiceConverter> mdl;
                std::string err;
                bool loaded = false;
                runSec = lastRunSec = 0.0;
                if (next.kind == "rvc") {
                    quality = seenQuality = qualityParam();
                    seenAt = clock::now();
                    bool shortPieces = gpu && !fixedPlan;
                    fastCard_ = true;
                    if (!fixedPlan) plan = rvcStreamPlan(quality, shortPieces);
                    // The sizes change until the PC keeps up (the voice is
                    // rebuilt for each).
                    const int sr = next.sampleRate;
                    for (int attempt = 0;; ++attempt) {
                        auto rvc = std::make_unique<RvcVoice>();
                        // + 10 ms: the resampler hands over a sample more now and then.
                        const int block = sr * (plan.contextMs + plan.chunkMs + 10) / 1000;
                        const int decode = sr *
                                           (std::max(plan.chunkMs, plan.longestMs) + plan.crossfadeMs + kSearchMs + plan.lookaheadMs +
                                            kDecodeMarginMs) /
                                           1000;
                        loaded = rvc->load(next, gpu, block, &err, {}, decode);
                        if (!loaded) break;
                        const RunTime took = timeRuns(*rvc, block, sr, shortPieces);
                        runSec = took.seconds;
                        if (shortPieces && runSec > kFastRunSec && !took.steady && runSec < plan.longestMs * 0.001 * kTooBusy) {
                            ECHO_LOG_INFO("AI voice: %.0f ms per run, the graphics card is busy; pieces of %d ms for now", runSec * 1000.0,
                                          livePieceMs(plan, runSec, plan.chunkMs));
                            mdl = std::move(rvc);
                            break;
                        }
                        if (shortPieces && runSec > kFastRunSec) {
                            ECHO_LOG_INFO("AI voice: %.0f ms per run on %s, so it gets longer pieces", runSec * 1000.0, rvc->provider().c_str());
                            fastCard_ = shortPieces = false;
                            plan = rvcStreamPlan(quality, false);
                            attempt = -1;
                            continue;
                        }
                        const RvcVoice::StepTimes& t = rvc->lastTimes();
                        const StreamPlan was = plan;
                        if (fixedPlan || attempt >= 4 || !refitStreamPlan(plan, runSec, t.prep + t.encoder + t.index + t.pitch)) {
                            mdl = std::move(rvc);
                            break;
                        }
                        ECHO_LOG_INFO("AI voice: %.0f ms per run with %d ms of context and %d ms pieces; trying %d and %d ms", runSec * 1000.0,
                                      was.contextMs, was.chunkMs, plan.contextMs, plan.chunkMs);
                    }
                } else {
                    if (!fixedPlan) plan = StreamPlan{next.chunkMs, next.contextMs, next.crossfadeMs, 0, 0};
                    auto onnx = std::make_unique<OnnxVoiceModel>();
                    loaded = onnx->load(next, gpu, &err);
                    if (loaded) runSec = timeRuns(*onnx, next.sampleRate * (plan.contextMs + plan.chunkMs) / 1000, next.sampleRate, false).seconds;
                    mdl = std::move(onnx);
                }
                if (!loaded) {
                    setStatus(AiStatus::Error, "Could not load model: " + err);
                    ECHO_LOG_WARN("AI model '%s' failed to load: %s", next.name.c_str(), err.c_str());
                } else {
                    m = next;
                    model = std::move(mdl);
                    contextMs = plan.contextMs;
                    loadedQuality = m.kind == "rvc" && !fixedPlan ? quality : -1;
                    const double eng = rate_.load();
                    const int sr = m.sampleRate;
                    ratioDown = eng / sr;
                    ratioUp = sr / eng;
                    const int longest = std::max(plan.chunkMs, plan.longestMs);
                    setPiece(livePieceMs(plan, runSec, plan.chunkMs));
                    xfModel = sr * std::min(plan.crossfadeMs, plan.chunkMs / 2) / 1000;
                    laModel = sr * plan.lookaheadMs / 1000;
                    // The piece played, its blend and the search must lie within the context.
                    searchModel = std::clamp(sr * (plan.contextMs + plan.chunkMs - longest) / 1000 - xfModel - laModel, 0,
                                             sr * kSearchMs / 1000);
                    down.prepare(1, ratioDown, static_cast<int>(eng * longest / 1000.0) + 64, ResamplerQuality::High);
                    up.prepare(1, ratioUp, sr * longest / 1000 + 64, ResamplerQuality::High);
                    history.assign(static_cast<size_t>(sr * (plan.contextMs + plan.chunkMs) / 1000), 0.0f);
                    tail.assign(static_cast<size_t>(xfModel), 0.0f);
                    fadeIn.resize(static_cast<size_t>(xfModel));
                    for (int k = 0; k < xfModel; ++k) {
                        const double s = std::sin(0.5 * 3.14159265358979 * (k + 0.5) / xfModel);
                        fadeIn[static_cast<size_t>(k)] = static_cast<float>(s * s);
                    }
                    // Each piece played starts lookahead + crossfade + search
                    // before the newest audio of its run, less the shift that
                    // lines it up (half the search, as planned): converted
                    // sample i holds the voice of input sample i - that lag.
                    // (The resamplers add only about a sample.)
                    const double lag = (laModel + xfModel + searchModel - searchModel / 2) * eng / sr;
                    {
                        std::lock_guard<std::mutex> lock(modelMutex_);
                        provider_ = model->provider();
                    }
                    resetStream();
                    setStatus(AiStatus::Running, "Running " + m.name + " on " + model->provider());
                    stream_.start(chunkEng, lag, runSec);
                }
            }
        }
        if (!model) {
            stream_.wait(1000);
            continue;
        }
        if (stream_.restarted()) resetStream();
        bool worked = false;
        size_t leftOut = 0;
        while (!stop_.load() && !modelDirty_.load() && stream_.next(chunkIn, &leftOut)) {
            if (leftOut > 0) resetStream(); // it goes on after the gap
            down.push(chunkIn.data(), chunkEng);
            const int got = down.outputAvailable(ratioDown);
            tmp.resize(got);
            down.pull(tmp.data(), got, ratioDown);
            // Sliding history: [context | new chunk]
            const size_t keep = std::min(static_cast<size_t>(ctxModel), history.size());
            modelIn.assign(history.end() - static_cast<long>(keep), history.end());
            modelIn.insert(modelIn.end(), tmp.begin(), tmp.end());
            history = modelIn;
            const int chunk = static_cast<int>(tmp.size());
            const int need = chunk + xfModel + searchModel;
            int loud = chunk;
            while (loud > 0 && std::fabs(tmp[static_cast<size_t>(loud - 1)]) < kQuiet) --loud;
            quiet = loud > 0 ? chunk - loud : quiet + std::min(chunk, 1 << 24);
            if (quiet >= laModel + need + m.sampleRate * kRingOutMs / 1000) {
                // Nobody speaks: silence without running the voice.
                emitted.assign(static_cast<size_t>(chunk), 0.0f);
                if (haveTail)
                    for (int k = 0; k < xfModel; ++k) {
                        emitted[static_cast<size_t>(k)] = tail[static_cast<size_t>(k)] * (1.0f - fadeIn[static_cast<size_t>(k)]);
                        tail[static_cast<size_t>(k)] = 0.0f;
                    }
                haveTail = xfModel > 0;
                continuous = false;
                quiet = std::min(quiet, 1 << 28);
                chunksRested.fetch_add(1);
                emit();
                worked = true;
                continue;
            }
            const auto t0 = clock::now();
            std::string err;
            model->setIndexRate(p(3) / 100.0f);
            model->setAdvance(continuous ? static_cast<int>(tmp.size()) : 0);
            continuous = true;
            if (!model->run(modelIn.data(), static_cast<int>(modelIn.size()), p(0), modelOut, &err)) {
                setStatus(AiStatus::Error, "Inference failed: " + err);
                ECHO_LOG_WARN("AI inference failed: %s", err.c_str());
                stream_.stop();
                model.reset();
                break;
            }
            if (const int extra = testDelayMs_.load(); extra > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(extra));
            const double ms = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
            avgMs = chunksProcessed.load() == 0 ? static_cast<float>(ms) : avgMs * 0.9f + static_cast<float>(ms) * 0.1f;
            inferenceMs = avgMs;
            realtimeFactor = static_cast<float>(ms / pieceMs.load());
            // This run's piece: chunk + crossfade + search, ending lookahead
            // before the newest audio. Line it up with the last piece's end,
            // blend over the crossfade, keep its own end for the next.
            const int L = static_cast<int>(modelOut.size());
            const int begin = L - laModel - need;
            wav.assign(static_cast<size_t>(need), 0.0f);
            for (int k = 0; k < need; ++k) {
                const int idx = begin + k;
                const float v = (idx >= 0 && idx < L) ? modelOut[static_cast<size_t>(idx)] : 0.0f;
                wav[static_cast<size_t>(k)] = std::isfinite(v) ? v : 0.0f;
            }
            const int off = haveTail && searchModel > 0 ? solaOffset(wav.data(), tail.data(), xfModel, searchModel) : searchModel / 2;
            emitted.resize(static_cast<size_t>(chunk));
            for (int k = 0; k < chunk; ++k) {
                float v = wav[static_cast<size_t>(off + k)];
                if (haveTail && k < xfModel) {
                    const float a = fadeIn[static_cast<size_t>(k)];
                    v = v * a + tail[static_cast<size_t>(k)] * (1.0f - a);
                }
                emitted[static_cast<size_t>(k)] = v;
            }
            for (int k = 0; k < xfModel; ++k) tail[static_cast<size_t>(k)] = wav[static_cast<size_t>(off + chunk + k)];
            haveTail = xfModel > 0;
            emit();
            chunksProcessed.fetch_add(1);
            worked = true;
            if (plan.longestMs > 0 && !stream_.offline()) {
                // One long wait doesn't make a card busy. Two runs in a row
                // that took longer than their pieces do.
                const double took = std::min(ms, 2.0 * pieceMs.load()) * 0.001, both = std::min(took, lastRunSec);
                runSec += 0.1 * (took - runSec);
                if (both > pieceMs.load() * 0.001) runSec = std::max(runSec, both);
                lastRunSec = took;
                if (const int better = livePieceMs(plan, runSec, pieceMs.load()); better != pieceMs.load()) {
                    setPiece(better);
                    stream_.setPiece(chunkEng, runSec);
                }
            }
        }
        // (Wakes now and then to see whether Quality was changed.)
        if (!worked) stream_.wait(200);
    }
}

} // namespace ai
} // namespace echo
