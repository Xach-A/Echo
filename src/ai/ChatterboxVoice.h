// Chatterbox's voice converter running live: it is given speech piece by
// piece and says it again, a moment later, in another voice.
//
// For every piece the networks have in view: an example of the voice, the end
// of what was just said, the piece and a little of what follows it. Most of
// the work would go into the example, the same every time. Here it is done
// once per voice: what the later parts need to know of it (the keys and values
// of every attention layer, at each step of the flow) stays on the graphics
// card. And a piece is one job for the card, from speech to voice: that is
// quicker than one part after another, and keeps up better beside a game.
#pragma once

#include <memory>
#include <random>
#include <string>
#include <vector>

#include "ai/ChatterboxModel.h"
#include "ai/OrtSession.h"
#include "ai/SpeechMel.h"

namespace echo::ai {

// How somebody sounds, in the converter's own terms: a few seconds of speech.
struct VoiceExample {
    std::string id, name;
    std::vector<int64_t> tokens;
    std::vector<float> mel; // 80 bands x 2 frames a token, band by band
    std::vector<float> print;
};
// All voices in a file ("<id>.tokens", "<id>.mel", "<id>.print" as
// .safetensors; the note "<id>" is the name).
bool loadVoiceExamples(const std::wstring& file, std::vector<VoiceExample>& out, std::string* error);

class ChatterboxVoice {
public:
    // Lengths in tokens (40 ms).
    struct Plan {
        int example = 115;     // in view of the voice's example
        int view = 17;         // and of what is said: the end of what was made before, the piece, what follows it
        int heard = 100;       // of the speaker, to make out what is said
        float guidance = 0.4f; // how strictly the flow keeps to what it is told
        // Where the steps of the flow start on the way from noise (0) to the
        // voice (1). More of them make it no better (docs/TESTING.md).
        std::vector<double> steps = {0.0, 0.19, 0.69};
        int needed() const { return example + view; } // the length of an example, at least
    };

    // Builds the networks and gets the voice ready. `cpu`: on the processor
    // (far too slow to use live; for tests).
    bool load(const std::wstring& model, const VoiceExample& voice, const Plan& plan, std::string* error, bool cpu = false);
    // Changes the voice (takes a second or two).
    bool setVoice(const VoiceExample& voice, std::string* error);
    const Plan& plan() const { return plan_; }
    const std::wstring& file() const { return file_; } // of the networks
    const VoiceExample& voice() const { return voice_; }
    float level() const { return level_; } // how loud it speaks (LoudnessMatch::activeLevel)
    const std::string& provider() const { return whole_.provider(); }
    bool onGpu() const { return whole_.onGpu(); }

    static constexpr double kInRate = 16000.0, kOutRate = 24000.0;
    static constexpr int kInToken = ChatterboxModel::kTokenSamples, kOutToken = 2 * ChatterboxModel::kFrameSamples; // samples

    // Forgets what was said.
    void reset();
    // Hears the next `piece` tokens of speech and says as many: those `ahead`
    // tokens before the newest. The more it hears beyond what it says, the
    // better it knows what that was; longer pieces are less work. Pieces may
    // be of any length, one after another (piece + ahead: 13 at most).
    bool run(const float* in, int piece, int ahead, std::vector<float>& out, std::string* error);
    // What follows that, as far as it is known (the next run makes it anew).
    const std::vector<float>& next() const { return next_; }
    // Instead of run() while nobody speaks: silence. The networks don't hear
    // of it, so a long pause is a short one to them. (What is given then only
    // counts if speech follows at once: its start may lie in it.)
    void rest(const float* in, int piece, std::vector<float>& out);
    // The last piece again, for nothing: a graphics chip without work falls
    // asleep.
    bool stayAwake(std::string* error);

private:
    using Matrix = std::vector<float>; // bands x frames, band by band
    void fresh(float* to, size_t n);   // noise
    template <class Build> std::string make(OrtGraphSession& session, Build&& build) const; // what went wrong
    bool prepareVoice(const VoiceExample& voice, std::string* error);
    bool takeVoice(std::string* error);
    bool work(std::string* error);

    Plan plan_;
    std::wstring file_;
    ChatterboxModel model_;
    ChatterboxModel::For device_ = ChatterboxModel::For::Cpu;
    int threads_ = 2;
    OrtGraphSession whole_;
    // What the networks need to know of the example, on its way to the card.
    std::vector<ChatterboxModel::Tensor> kept_;
    std::vector<std::vector<std::vector<uint8_t>>> keptOf_; // of each step

    VoiceExample voice_;
    std::vector<float> voiceVector_;
    std::vector<float> exampleSpeech_; // 16 kHz: what the tokenizer has heard at the start
    float level_ = 0.0f;

    // The stream: each of these covers a view that ends now. The noise
    // belongs to its moment: the same whenever that is in view.
    SpeechMel heard_;
    std::vector<int64_t> said_;
    Matrix saidMel_, noise_;
    Matrix soundMel_, soundNoise_; // the vocoder's view
    std::vector<float> tail_;      // of the last piece, to blend into the next
    std::vector<float> next_;
    std::vector<float> unheard_;   // the end of what was given to rest(), for run()
    std::mt19937 rng_{1};
    std::normal_distribution<float> normal_;
    // What the networks are given and what they make of it.
    std::vector<float> piece_, mel_, saidIn_, newIn_, known_, made_, before_;
    std::vector<std::vector<float>> results_;
};

} // namespace echo::ai
