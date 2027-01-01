// "Girl Voice": whoever speaks comes out as a young woman, live. Two ways:
//
//   Realistic  a neural network on the graphics card says it again in the
//              voice of a woman who doesn't exist (ChatterboxVoice). Needs a
//              download; heard about 0.4 s later.
//   Quick      signal processing (dsp/effects/GirlVoice.cpp): heard almost at
//              once, nothing to download, but less like a real woman.
//
// The quick one is heard wherever the realistic one isn't there: not
// downloaded, still loading, or the graphics card is too busy. So nobody ever
// hears the speaker's own voice.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "dsp/Effect.h"

namespace echo::ai {

// The network behind the realistic voice (Chatterbox, Resemble AI, MIT
// license): downloaded only when the user clicks.
inline constexpr const char* kGirlVoiceUrl =
    "https://huggingface.co/ResembleAI/chatterbox/resolve/5bb1f6ee58e50c3b8d408bc82a6d3740c2db6e18/s3gen.safetensors";
inline constexpr const char* kGirlVoiceSha256 = "2b78103c654207393955e4900aac14a12de8ef25f4b09424f1ef91941f161d4e";
inline constexpr uint64_t kGirlVoiceBytes = 1056484620;
std::wstring girlVoicePath(); // where it is kept

class GirlVoiceMaker; // the thread that makes the realistic voice

class GirlVoiceEffect final : public Effect {
public:
    enum Style { Realistic = 0, Quick = 1 };
    enum class State : int {
        Quick,       // chosen
        NeedsEngine, // the realistic voice needs ONNX Runtime
        NeedsModel,  // ... and the download
        Loading,
        Running,
        Busy,    // the graphics card can't keep up now; it is tried again by itself
        Problem, // see problem()
    };

    GirlVoiceEffect();
    ~GirlVoiceEffect() override;

    State state() const;
    std::string problem() const;
    void retry(); // after a problem
    // While the realistic voice is running:
    double delay() const;   // seconds from the microphone to the voice
    double load() const;    // share of the time the graphics card needs (0..1)
    uint64_t missed() const; // samples the quick voice stood in for
    uint64_t pieces() const, rested() const;

    int latencySamples() const override;
    const char* visLabel(int slot) const override { return quick_->visLabel(slot); }
    // What the quick voice learned about the speaker.
    std::string saveState() const override { return quick_->saveState(); }
    void loadState(const std::string& state) override { quick_->loadState(state); }
    void setOffline(bool offline) override;

    // Tests: other files, and a processor instead of a graphics card.
    static void useForTesting(const std::wstring& model, const std::wstring& voices, bool onProcessor);
    // ... and one that takes this many seconds more for every piece, that many
    // more when it had nothing to do for half a second, and for every third one.
    static void slowDownForTesting(double seconds, double toWakeUp = 0.0, double everyThird = 0.0);
    // ... and one that fails at the next so many things it is asked to do.
    static void failForTesting(int times);

protected:
    void onPrepare() override;
    void onReset() override;
    void processImpl(float* const* ch, int numCh, int n) override;

private:
    std::unique_ptr<Effect> quick_;
    std::shared_ptr<GirlVoiceMaker> maker_;
    std::vector<float> mono_;
    bool started_ = false;
};

// One in main, before anything that may hold a Girl Voice, so that it goes
// last: waits for the threads of voices that are gone. Later it's too late:
// while the C runtime runs the exit handlers it holds a lock that the AI engine
// needs to start, and a thread in the middle of that would never end, nor would
// the program.
struct GirlVoiceThreads {
    GirlVoiceThreads() = default;
    GirlVoiceThreads(const GirlVoiceThreads&) = delete;
    GirlVoiceThreads& operator=(const GirlVoiceThreads&) = delete;
    ~GirlVoiceThreads();
};

} // namespace echo::ai
