// Chatterbox's voice converter (Resemble AI, MIT), built as ONNX graphs from
// its published weights (s3gen.safetensors). It says what it hears again in
// another voice, in four steps:
//   tokenizer  speech (16 kHz, as log-mel) -> 25 speech tokens a second: what
//              is said and how, hardly by whom
//   encoder    tokens -> an outline of the sound
//   flow       outline + an example of the voice -> the voice's mel
//              spectrogram, made from noise in a few steps
//   vocoder    mel -> sound at 24 kHz
// Every graph is built for one fixed length (graphics cards run those best).
// All four can be one graph: the graphics card then does a piece in one go,
// which is quicker and keeps up better beside a game.
// The sizes of the layers come from the file.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ai/SafeTensors.h"

namespace echo::ai {

class ChatterboxModel {
public:
    static constexpr int kTokenRate = 25;     // tokens a second
    static constexpr int kTokenSamples = 640; // 16 kHz samples of a token
    static constexpr int kMelBands = 128;     // the tokenizer's log-mel, 4 frames a token
    static constexpr int kMels = 80;          // the voice's mel, 2 frames a token
    static constexpr int kFrameSamples = 480; // 24 kHz samples of a mel frame
    static constexpr int kNoiseBands = 9;     // noise the vocoder is given per sample

    // Opens the weights and checks that they are this model's.
    bool open(const std::wstring& file, std::string* error);
    void close() { file_.close(); }
    int tokens() const { return tokens_; } // how many different ones there are
    int printSize() const { return print_; } // numbers in a voice print
    int timeSize() const { return time_; }
    // Its flow needs one or two steps and no guidance (Chatterbox Turbo's).
    bool distilled() const { return distilled_; }

    // What a graph is built for: the processor, a graphics card, or one that
    // calculates in half precision (the graph then does so inside).
    enum class For { Cpu, Gpu, GpuHalf };
    // "mel" [1, 128, 4 * tokens] -> "tokens" [1, tokens] (whole numbers).
    bool buildTokenizer(int tokens, For device, std::vector<uint8_t>& out, std::string* error) const;
    // "tokens" int64 [1, tokens] -> "outline" [1, 80, 2 * tokens].
    bool buildEncoder(int tokens, For device, std::vector<uint8_t>& out, std::string* error) const;
    // One step of the flow over `tokens` tokens, from "x" [1, 80, 2 * tokens]
    // to "next" (the same size). "given" [1, 240, 2 * tokens]: outline, voice
    // (voiceVector, on every frame), mel already known (0 elsewhere); "time"
    // [1, timeSize]: timeVector; "far" [1]: how far to go.
    // Unless distilled: "guidance" [1], how far the result is pushed away from
    // what the flow would do without being told anything (twice the work).
    //
    // Most of the tokens in view are the example of the voice, and it never
    // changes: `keep` makes a graph that also hands out what later tokens need
    // to know of these (the tensors in `kept`), and `before` > 0 one that
    // takes that of `before` tokens instead of working through them again.
    // (One or the other.)
    struct Tensor {
        std::string name;
        std::vector<int64_t> shape;
    };
    bool buildStep(int tokens, For device, std::vector<uint8_t>& out, std::string* error, int before = 0, bool keep = false,
                   std::vector<Tensor>* kept = nullptr) const;
    // "mel" [1, 80, frames], "noise" [1, 9, 480 * frames] -> "audio"
    // [1, 480 * frames] (may exceed 1).
    bool buildVocoder(int frames, For device, std::vector<uint8_t>& out, std::string* error) const;

    // From speech to the voice in one go. Of what it works out only the newest
    // part counts, the rest was made before: which, is up to every run.
    struct Whole {
        int heard = 0;             // tokens the tokenizer hears
        int example = 0, view = 0; // tokens of the example (see buildStep), and those after it
        int sound = 0;             // mel frames the vocoder sees
        std::vector<double> steps; // where the steps of the flow start (0: noise, 1: done)
        float guidance = 0.0f;     // (see buildStep)
    };
    //   "mel" [1, 128, 4 * heard]  the speech
    //   "said" [1, view]           tokens from before, 0 where "new" [1, view] is 1
    //   "known" [1, 80, 2 * view]  the voice's mel from before, 0 where "made" [1, 1, 2 * view] is 1
    //   "x" [1, 80, 2 * view]      noise
    //   "before" [1, 80, sound]    the vocoder's mel from before, 0 where "made" is 1
    //   "noise" [1, 9, 480 * sound]
    // and of the voice: "example" [1, example] (tokens), "voice" [1, 80, 2 * view]
    // (voiceVector, on every frame) and what buildStep keeps of the example, with
    // "<step>." before the names.
    // -> "tokens" [1, view], "next" [1, 80, 2 * view], "audio" [1, 480 * sound]
    bool buildWhole(const Whole& plan, For device, std::vector<uint8_t>& out, std::string* error) const;

    // A voice print as the flow takes it (80 values).
    bool voiceVector(const std::vector<float>& print, std::vector<float>& out, std::string* error) const;
    // What tells a step of the flow where it starts and ends (0: noise, 1: done).
    bool timeVector(double from, double to, std::vector<float>& out, std::string* error) const;

private:
    // The parts, each from the names of its inputs to that of its output.
    class Layers;
    struct Step { // of the flow
        std::string x, given, time, length, guidance;
        std::string mark; // before the names of what is kept
    };
    std::string tokenizer(Layers& l, std::string mel, int tokens, bool half) const;
    std::string encoder(Layers& l, const std::string& in, int tokens, bool half) const;
    std::string step(Layers& l, const Step& in, int tokens, For device, int before, bool keep, std::vector<Tensor>* kept) const;
    std::string vocoder(Layers& l, std::string x, std::string noise, int frames, bool half) const;

    int64_t size(const std::string& name, size_t axis) const; // 0 if it isn't there
    int count(const std::string& before, const std::string& after) const; // before0after, before1after, ...

    SafeTensors file_;
    bool distilled_ = false;
    int tokens_ = 0, print_ = 0, time_ = 0;
};

} // namespace echo::ai
