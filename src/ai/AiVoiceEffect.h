// AI voice conversion as an effect.
//
// Inference runs on a thread of its own (PieceStream carries the voice there
// and back). If it falls behind, the original voice is heard, equally late.
#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "ai/PieceStream.h"
#include "ai/VoiceModel.h"
#include "core/Resampler.h"
#include "dsp/Effect.h"

namespace echo::ai {

enum class AiStatus : int { NoModel = 0, Loading = 1, Running = 2, Error = 3 };

// How a voice is converted in pieces (milliseconds). Each run converts the
// newest `chunk` with up to `context` of audio before it, and `lookahead` of
// it is left after the part that is played, so that part isn't made at the
// very edge. Pieces are lined up (SOLA) and blended over `crossfade`.
// Delay: chunk + lookahead + crossfade + a margin for converting it.
// While a game keeps the graphics card busy, the pieces may get as long as
// `longest` (0: they always stay as they are).
struct StreamPlan {
    int chunkMs = 150;
    int contextMs = 2000;
    int crossfadeMs = 40;
    int lookaheadMs = 0;
    int longestMs = 0;
};
// The plan for each Quality step of an RVC voice (0 fastest .. 4 smoothest).
// A fast graphics card gets shorter pieces: heard sooner, just as smooth.
StreamPlan rvcStreamPlan(int quality, bool fastCard);
// Fits a plan to the PC. `runSec`: how long a run took, `featureSec` of it for
// the parts that grow with the context. Returns true when it changed the plan
// (load the voice with it and measure again): first the context gets shorter,
// then, where that isn't enough to keep up, the pieces get longer.
bool refitStreamPlan(StreamPlan& plan, double runSec, double featureSec);
// How long the pieces of a running voice should be, now that a run takes
// `runSec` and they are `nowMs` long.
int livePieceMs(const StreamPlan& plan, double runSec, int nowMs);

class AiVoiceEffect final : public Effect {
    PieceStream stream_;

public:
    AiVoiceEffect();
    ~AiVoiceEffect() override;

    // UI thread: select a model (empty manifest = unload). Loading happens
    // on the worker thread.
    void setModel(const ModelManifest& m, bool preferGpu);
    void clearModel();
    // Runs the voice on the graphics card (DirectML) or the CPU; a loaded
    // voice reloads.
    void setPreferGpu(bool gpu);
    bool prefersGpu() const;
    std::string modelName() const;
    std::string modelKind() const; // "rvc" or "onnx" ("" with no model)
    std::string statusText() const;
    std::string providerName() const;
    AiStatus status() const { return static_cast<AiStatus>(status_.load()); }

    int latencySamples() const override;
    // Seconds of delay with this Quality step: as it is now for the step that
    // is loaded, estimated for the others (RVC voices).
    double delayWith(int quality) const;
    void setOffline(bool offline) override { stream_.setOffline(offline); }
    const char* visLabel(int s) const override;
    // Persists the selected model ("<model folder>|gpu" or "|cpu"; a plain
    // "<model folder>", saved before there was a choice, means the graphics
    // card when Echo can use one).
    std::string saveState() const override;
    void loadState(const std::string& state) override;

    // Statistics (UI)
    std::atomic<float> inferenceMs{0.0f};
    std::atomic<float> realtimeFactor{0.0f};
    std::atomic<uint64_t>& underrunSamples = stream_.underrunSamples;
    std::atomic<uint64_t> chunksProcessed{0};
    // Input the worker dropped because it had fallen too far behind to be
    // useful (inference slower than real time): it skips to the newest audio.
    std::atomic<uint64_t>& skippedSamples = stream_.skippedSamples;
    // The context the loaded RVC voice really hears (ms; shorter than its
    // plan's when the PC can't convert that much in time).
    std::atomic<int> contextMs{0};
    std::atomic<int> pieceMs{0}; // and its pieces (longer than its plan's, for the same reason or beside a game)
    std::atomic<int> loadedQuality{-1}; // the Quality step the RVC voice was loaded with
    // Pieces not converted because nobody spoke (the graphics card rests).
    std::atomic<uint64_t> chunksRested{0};
    // Tests only: extra time added to every inference call.
    void setArtificialDelayForTesting(int ms) { testDelayMs_.store(ms); }
    // Tests and measurements only: voices load with this plan instead of their
    // own (context used as given).
    void setStreamPlanForTesting(const StreamPlan& p) {
        std::lock_guard<std::mutex> lock(modelMutex_);
        testPlan_ = p;
        haveTestPlan_ = true;
    }

protected:
    void onPrepare() override;
    void onReset() override { stream_.reset(); }
    void processImpl(float* const* ch, int numCh, int n) override;

private:
    void workerMain();
    void select(const ModelManifest& m, bool preferGpu, bool gpuAuto);
    void setStatus(AiStatus s, const std::string& text);

    std::vector<float> mono_;

    // Worker
    std::thread worker_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> modelDirty_{false};
    std::atomic<double> rate_{0.0}; // the engine's
    mutable std::mutex modelMutex_;
    ModelManifest pending_;
    bool pendingGpu_ = false;
    bool gpuAuto_ = false;         // no choice saved: the graphics card if Echo can use one
    std::string modelId_;          // folder name of the selected model
    std::string restoreId_;        // model to load after prepare()
    bool restoreGpu_ = false, restoreGpuAuto_ = false;
    std::string modelName_, modelKind_, statusText_, provider_;
    std::atomic<int> status_{static_cast<int>(AiStatus::NoModel)};
    std::atomic<bool> fastCard_{true}; // short pieces (until a voice turns out to be slow)
    std::atomic<int> testDelayMs_{0};
    StreamPlan testPlan_;
    bool haveTestPlan_ = false;
};

} // namespace echo::ai
