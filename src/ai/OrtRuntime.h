// Optional ONNX Runtime, loaded dynamically at runtime. Echo runs normally
// when it is absent; only the AI voice effect needs it.
//
// Search order (full paths only, never the system search path, so Windows'
// own System32\onnxruntime.dll is never picked up by accident):
//   1. <exe dir>\ai\onnxruntime.dll
//   2. %APPDATA%\Echo\ai\onnxruntime.dll
//   3. the path in the ECHO_ONNXRUNTIME environment variable
#pragma once

#include <mutex>
#include <string>
#include <vector>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmacro-redefined"
#endif
#include "onnxruntime/include/onnxruntime_c_api.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace echo::ai {

// The first entries of OrtDmlApi (dml_provider_factory.h); Echo uses the
// first and, from ONNX Runtime 1.17, the sixth (pick a graphics card by
// preference).
struct OrtDmlApiPrefix {
    OrtStatus*(ORT_API_CALL* SessionOptionsAppendExecutionProvider_DML)(OrtSessionOptions* options, int device_id);
    void* SessionOptionsAppendExecutionProvider_DML1;
    void* CreateGPUAllocationFromD3DResource;
    void* FreeGPUAllocation;
    void* GetD3D12ResourceFromAllocation;
    OrtStatus*(ORT_API_CALL* SessionOptionsAppendExecutionProvider_DML2)(OrtSessionOptions* options, const void* deviceOptions);
};
// OrtDmlDeviceOptions: OrtDmlPerformancePreference (1 = high performance),
// OrtDmlDeviceFilter (1 = graphics cards).
struct OrtDmlDeviceOptionsAbi {
    uint32_t preference = 1;
    uint32_t filter = 1;
};

class OrtRuntime {
public:
    static OrtRuntime& instance();

    // Loads the DLL and creates the environment once. Thread-safe.
    bool ensureLoaded(std::string* error = nullptr);
    bool loaded() const { return api_ != nullptr; }
    const OrtApi* api() const { return api_; }
    OrtEnv* env() const { return env_; }
    std::string version() const { return version_; }
    std::string dllPath() const { return path_; }
    std::vector<std::string> providers() const { return providers_; }
    bool hasGpu() const; // DirectML is in this build
    // DirectML is here and the fastest card has its own memory (1 GB or
    // more): a graphics card, not built-in graphics that may be slower than
    // the CPU. New AI voices use the graphics card only then.
    bool gpuRecommended() const;
    // The fastest card calculates in half precision natively: networks run
    // faster there and take half the memory.
    bool gpuRunsHalf() const;
    // The OrtApi version agreed with the DLL (older DLLs offer older ones).
    uint32_t apiVersion() const { return apiVersion_; }
    // Adds DirectML on the fastest graphics card to `opts`. Returns a name
    // for the UI ("DirectML on <card>"), or "" when the CPU must be used.
    std::string addGpu(OrtSessionOptions* opts) const;
    std::string lastError() const;
    static std::vector<std::wstring> searchPaths();

    // Converts an OrtStatus to a message and releases it. Returns true if OK.
    bool check(OrtStatus* st, std::string* error) const;

private:
    mutable std::mutex mutex_;
    void* module_ = nullptr;
    const OrtApi* api_ = nullptr;
    OrtEnv* env_ = nullptr;
    std::string version_, path_, error_;
    std::vector<std::string> providers_;
    uint32_t apiVersion_ = 0;
};

} // namespace echo::ai
