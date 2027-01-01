// An ONNX Runtime session for a model built in memory (OnnxGraph), with
// named float / int64 inputs and float outputs.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ai/OnnxGraph.h"
#include "ai/OrtRuntime.h"

namespace echo::ai {

class OrtGraphSession {
public:
    OrtGraphSession() = default;
    OrtGraphSession(const OrtGraphSession&) = delete;
    OrtGraphSession& operator=(const OrtGraphSession&) = delete;
    ~OrtGraphSession() { release(); }
    // threads: intra-op threads (0 = ONNX Runtime's default). preferGpu
    // uses DirectML when the installed ONNX Runtime has it. The model's bytes
    // are only needed here: pass them with std::move.
    bool create(std::vector<uint8_t> model, bool preferGpu, int threads, std::string* error);
    bool loaded() const { return session_ != nullptr; }
    const std::string& provider() const { return provider_; }
    bool onGpu() const { return gpu_; }

    struct Input {
        const char* name;
        OnnxType type;
        std::vector<int64_t> shape;
        const void* data; // float, half precision or int64 values, row-major
    };
    bool run(const std::vector<Input>& inputs, const std::vector<const char*>& outputs, std::vector<std::vector<float>>& results,
             std::string* error);

    // Inputs that stay the same for many runs: they are copied once (to the
    // graphics card, if that runs the session), and runHeld() takes them from
    // there. `inputs` are the others.
    bool hold(const std::vector<Input>& inputs, std::string* error);
    bool runHeld(const std::vector<Input>& inputs, const std::vector<const char*>& outputs, std::vector<std::vector<float>>& results,
                 std::string* error);
    // As run(), with the outputs' values as they are (half precision too).
    bool runRaw(const std::vector<Input>& inputs, const std::vector<const char*>& outputs, std::vector<std::vector<uint8_t>>& results,
                std::string* error);

private:
    void release();
    bool makeValue(const Input& i, OrtValue** v, std::string* error) const;
    // Hands the values of an output to `take` (their type, address and number).
    template <class Take> bool read(OrtValue* v, Take&& take, std::string* error) const;
    template <class Take> bool call(const std::vector<Input>& inputs, const std::vector<const char*>& outputs, Take&& take, std::string* error);

    OrtSession* session_ = nullptr;
    OrtSessionOptions* opts_ = nullptr;
    OrtMemoryInfo* mem_ = nullptr; // the PC's memory
    OrtIoBinding* held_ = nullptr;
    std::vector<std::vector<uint8_t>> heldValues_; // on the processor
    std::string provider_ = "CPU";
    bool gpu_ = false;
};

} // namespace echo::ai
