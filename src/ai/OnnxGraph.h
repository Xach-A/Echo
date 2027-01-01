// Builds ONNX models in memory (for ONNX Runtime): nodes, constant tensors
// and fixed-shape inputs/outputs, serialized as an ONNX ModelProto. Used to
// turn voice models from other formats (RVC checkpoints) into graphs.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace echo::ai {

enum class OnnxType : int { Float = 1, Int32 = 6, Int64 = 7, Bool = 9, Float16 = 10 };

struct OnnxAttr {
    enum class Kind { Int, Ints, Float, Floats, String };
    std::string name;
    Kind kind = Kind::Int;
    int64_t i = 0;
    std::vector<int64_t> ints;
    float f = 0.0f;
    std::vector<float> floats;
    std::string s;
};
OnnxAttr attrInt(const std::string& name, int64_t v);
OnnxAttr attrInts(const std::string& name, std::vector<int64_t> v);
OnnxAttr attrFloat(const std::string& name, float v);
OnnxAttr attrString(const std::string& name, std::string v);

class OnnxGraph {
public:
    std::string input(const std::string& name, OnnxType type, std::vector<int64_t> dims);
    // Makes `value` a graph output under `name`.
    void output(const std::string& value, const std::string& name, OnnxType type, std::vector<int64_t> dims);

    // Weights are large: pass them with std::move where possible.
    std::string constant(std::vector<int64_t> dims, std::vector<float> data);
    // The same, but `values` is only asked for them when the model is written,
    // on one of several threads: large models are made faster that way, and in
    // less memory.
    std::string constantLater(std::vector<int64_t> dims, std::function<std::vector<float>()> values);
    std::string constantInt64(std::vector<int64_t> dims, std::vector<int64_t> data);
    std::string scalar(float v) { return constant({}, std::vector<float>{v}); }

    // From now on constants are stored in half precision (graphics cards run
    // it about twice as fast) or in full precision again.
    void useHalf(bool half) { half_ = half; }
    bool half() const { return half_; }
    // Converts a value to another number type.
    std::string cast(const std::string& x, OnnxType type) { return op("Cast", {x}, {attrInt("to", static_cast<int64_t>(type))}); }
    std::string ints(const std::vector<int64_t>& v) { return constantInt64({static_cast<int64_t>(v.size())}, v); }

    // A node with one output; returns the output's name. ONNX Runtime's own
    // operators are called "com.microsoft.<name>".
    std::string op(const std::string& type, const std::vector<std::string>& inputs, const std::vector<OnnxAttr>& attrs = {});
    // A node with several outputs.
    std::vector<std::string> opN(const std::string& type, const std::vector<std::string>& inputs, int outputs,
                                 const std::vector<OnnxAttr>& attrs = {});

    // The model file (empty: some constantLater() didn't get as many values as
    // it should have). finish() is the same but gives up the weights as it
    // goes, so they never take twice the memory.
    std::vector<uint8_t> serialize(int opset = 17) const { return write(opset, nullptr); }
    std::vector<uint8_t> finish(int opset = 17) { return write(opset, &constants_); }
    size_t nodeCount() const { return nodes_.size(); }

private:
    struct Node {
        std::string type, name, domain;
        std::vector<std::string> inputs, outputs;
        std::vector<OnnxAttr> attrs;
    };
    struct Tensor {
        std::string name;
        OnnxType type;
        std::vector<int64_t> dims;
        std::vector<float> f; // one of these holds the values
        std::vector<int64_t> i;
        std::vector<uint16_t> h;
        std::function<std::vector<float>()> later;
        size_t bytes() const; // of its values
        bool write(uint8_t* to) const;
    };
    struct ValueInfo {
        std::string name;
        OnnxType type;
        std::vector<int64_t> dims;
    };
    std::string fresh(const std::string& hint);
    std::vector<uint8_t> write(int opset, std::vector<Tensor>* giveUp) const;

    std::vector<Node> nodes_;
    std::vector<Tensor> constants_;
    std::vector<ValueInfo> inputs_, outputs_;
    int counter_ = 0;
    bool half_ = false;
};

// A matrix stored row by row, with rows and columns swapped.
std::vector<float> transposed(const std::vector<float>& m, int64_t rows, int64_t cols);

// The nearest half-precision number (ties to even; too large becomes infinity).
uint16_t floatToHalf(float v);
float halfToFloat(uint16_t h);
// The same for many values (with the processor's own instruction if it has it).
void floatToHalf(const float* in, uint16_t* out, size_t n);

} // namespace echo::ai
