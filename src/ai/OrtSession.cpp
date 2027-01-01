#include "ai/OrtSession.h"

#include <cstring>

namespace echo::ai {

namespace {
size_t widthOf(ONNXTensorElementDataType t) {
    return t == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64 ? 8 : t == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16 ? 2 : 4;
}
void toFloat(ONNXTensorElementDataType type, const void* data, size_t count, std::vector<float>& out) {
    if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
        out.resize(count);
        for (size_t k = 0; k < count; ++k) out[k] = halfToFloat(static_cast<const uint16_t*>(data)[k]);
    } else {
        out.assign(static_cast<const float*>(data), static_cast<const float*>(data) + count);
    }
}
} // namespace

void OrtGraphSession::release() {
    OrtRuntime& rt = OrtRuntime::instance();
    if (!rt.loaded()) return;
    const OrtApi* api = rt.api();
    if (held_) api->ReleaseIoBinding(held_);
    if (session_) api->ReleaseSession(session_);
    if (opts_) api->ReleaseSessionOptions(opts_);
    if (mem_) api->ReleaseMemoryInfo(mem_);
    session_ = nullptr;
    opts_ = nullptr;
    mem_ = nullptr;
    held_ = nullptr;
    heldValues_.clear();
}

bool OrtGraphSession::create(std::vector<uint8_t> model, bool preferGpu, int threads, std::string* error) {
    OrtRuntime& rt = OrtRuntime::instance();
    if (!rt.ensureLoaded(error)) return false;
    release();
    const OrtApi* api = rt.api();
    if (!rt.check(api->CreateSessionOptions(&opts_), error)) return false;
    api->SetSessionGraphOptimizationLevel(opts_, ORT_ENABLE_ALL);
    if (threads > 0) api->SetIntraOpNumThreads(opts_, threads);
    // Between blocks the threads sleep instead of spinning: the CPU is
    // shared with the audio engine and the game.
    if (OrtStatus* st = api->AddSessionConfigEntry(opts_, "session.intra_op.allow_spinning", "0")) api->ReleaseStatus(st);
    provider_ = "CPU";
    gpu_ = false;
    if (preferGpu) {
        const std::string gpu = rt.addGpu(opts_);
        if (!gpu.empty()) {
            provider_ = gpu;
            gpu_ = true;
        }
    }
    if (!rt.check(api->CreateSessionFromArray(rt.env(), model.data(), model.size(), opts_, &session_), error)) return false;
    return rt.check(api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &mem_), error);
}

bool OrtGraphSession::makeValue(const Input& i, OrtValue** v, std::string* error) const {
    OrtRuntime& rt = OrtRuntime::instance();
    size_t count = 1;
    for (int64_t d : i.shape) count *= static_cast<size_t>(d);
    const ONNXTensorElementDataType t = i.type == OnnxType::Int64     ? ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64
                                        : i.type == OnnxType::Float16 ? ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16
                                                                      : ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT;
    return rt.check(rt.api()->CreateTensorWithDataAsOrtValue(mem_, const_cast<void*>(i.data), count * widthOf(t), i.shape.data(),
                                                             i.shape.size(), t, v),
                    error);
}

template <class Take> bool OrtGraphSession::read(OrtValue* v, Take&& take, std::string* error) const {
    OrtRuntime& rt = OrtRuntime::instance();
    const OrtApi* api = rt.api();
    OrtTensorTypeAndShapeInfo* info = nullptr;
    size_t count = 0;
    void* data = nullptr;
    ONNXTensorElementDataType type = ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT;
    const bool ok = rt.check(api->GetTensorTypeAndShape(v, &info), error) && rt.check(api->GetTensorShapeElementCount(info, &count), error) &&
                    rt.check(api->GetTensorElementType(info, &type), error) && rt.check(api->GetTensorMutableData(v, &data), error);
    if (info) api->ReleaseTensorTypeAndShapeInfo(info);
    if (ok) take(type, data, count);
    return ok;
}

template <class Take>
bool OrtGraphSession::call(const std::vector<Input>& inputs, const std::vector<const char*>& outputs, Take&& take, std::string* error) {
    OrtRuntime& rt = OrtRuntime::instance();
    const OrtApi* api = rt.api();
    if (!session_) {
        if (error) *error = "No session";
        return false;
    }
    std::vector<OrtValue*> in(inputs.size(), nullptr), out(outputs.size(), nullptr);
    std::vector<const char*> names;
    bool ok = true;
    for (size_t k = 0; k < inputs.size() && ok; ++k) {
        ok = makeValue(inputs[k], &in[k], error);
        names.push_back(inputs[k].name);
    }
    if (ok) ok = rt.check(api->Run(session_, nullptr, names.data(), in.data(), in.size(), outputs.data(), outputs.size(), out.data()), error);
    for (size_t k = 0; k < outputs.size() && ok; ++k)
        ok = read(out[k], [&](ONNXTensorElementDataType type, const void* data, size_t count) { take(k, type, data, count); }, error);
    for (OrtValue* v : in)
        if (v) api->ReleaseValue(v);
    for (OrtValue* v : out)
        if (v) api->ReleaseValue(v);
    return ok;
}

bool OrtGraphSession::run(const std::vector<Input>& inputs, const std::vector<const char*>& outputs,
                          std::vector<std::vector<float>>& results, std::string* error) {
    results.resize(outputs.size());
    return call(inputs, outputs, [&](size_t k, ONNXTensorElementDataType type, const void* data, size_t count) { toFloat(type, data, count, results[k]); }, error);
}

bool OrtGraphSession::runRaw(const std::vector<Input>& inputs, const std::vector<const char*>& outputs,
                             std::vector<std::vector<uint8_t>>& results, std::string* error) {
    results.resize(outputs.size());
    return call(
        inputs, outputs,
        [&](size_t k, ONNXTensorElementDataType type, const void* data, size_t count) {
            results[k].resize(count * widthOf(type));
            std::memcpy(results[k].data(), data, results[k].size());
        },
        error);
}

bool OrtGraphSession::hold(const std::vector<Input>& inputs, std::string* error) {
    OrtRuntime& rt = OrtRuntime::instance();
    const OrtApi* api = rt.api();
    if (!session_) {
        if (error) *error = "No session";
        return false;
    }
    if (held_) api->ReleaseIoBinding(held_);
    held_ = nullptr;
    heldValues_.clear();
    if (!rt.check(api->CreateIoBinding(session_, &held_), error)) return false;
    // ONNX Runtime keeps as much memory as was ever on its way to the card at
    // once: that much, then it waits until it is there.
    constexpr size_t kAtOnce = 8u << 20;
    size_t underWay = 0;
    for (Input i : inputs) {
        size_t bytes = i.type == OnnxType::Int64 ? 8 : i.type == OnnxType::Float16 ? 2 : 4;
        for (int64_t d : i.shape) bytes *= static_cast<size_t>(d);
        // Binding a value copies it to the graphics card. A session on the
        // processor reads it from where it is: from a copy that stays.
        if (!gpu_) {
            const auto* from = static_cast<const uint8_t*>(i.data);
            i.data = heldValues_.emplace_back(from, from + bytes).data();
        }
        OrtValue* v = nullptr;
        bool ok = makeValue(i, &v, error) && rt.check(api->BindInput(held_, i.name, v), error);
        if (v) api->ReleaseValue(v);
        if ((underWay += bytes) >= kAtOnce) {
            ok = ok && rt.check(api->SynchronizeBoundInputs(held_), error);
            underWay = 0;
        }
        if (!ok) return false;
    }
    return rt.check(api->SynchronizeBoundInputs(held_), error);
}

bool OrtGraphSession::runHeld(const std::vector<Input>& inputs, const std::vector<const char*>& outputs, std::vector<std::vector<float>>& results,
                              std::string* error) {
    OrtRuntime& rt = OrtRuntime::instance();
    const OrtApi* api = rt.api();
    if (!session_ || !held_) {
        if (error) *error = "No session";
        return false;
    }
    std::vector<OrtValue*> in(inputs.size(), nullptr);
    bool ok = true;
    for (size_t k = 0; k < inputs.size() && ok; ++k)
        ok = makeValue(inputs[k], &in[k], error) && rt.check(api->BindInput(held_, inputs[k].name, in[k]), error);
    api->ClearBoundOutputs(held_);
    for (size_t k = 0; k < outputs.size() && ok; ++k) ok = rt.check(api->BindOutputToDevice(held_, outputs[k], mem_), error);
    ok = ok && rt.check(api->RunWithBinding(session_, nullptr, held_), error);
    OrtAllocator* memory = nullptr;
    OrtValue** out = nullptr;
    size_t count = 0;
    ok = ok && rt.check(api->GetAllocatorWithDefaultOptions(&memory), error) && rt.check(api->GetBoundOutputValues(held_, memory, &out, &count), error);
    results.resize(outputs.size());
    for (size_t k = 0; k < count; ++k) {
        if (ok && k < results.size())
            ok = read(out[k], [&](ONNXTensorElementDataType type, const void* data, size_t n) { toFloat(type, data, n, results[k]); }, error);
        api->ReleaseValue(out[k]);
    }
    if (out) api->AllocatorFree(memory, out);
    for (OrtValue* v : in)
        if (v) api->ReleaseValue(v);
    return ok;
}

} // namespace echo::ai
