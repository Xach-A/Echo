#include "ai/OnnxGraph.h"

#include <immintrin.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <future>
#include <thread>

#include "core/Common.h"

namespace echo::ai {

namespace {

// Protocol buffers wire format.
class Proto {
public:
    std::vector<uint8_t> bytes;
    void varint(uint64_t v) {
        while (v >= 0x80) {
            bytes.push_back(static_cast<uint8_t>(v | 0x80));
            v >>= 7;
        }
        bytes.push_back(static_cast<uint8_t>(v));
    }
    void tag(int field, int wire) { varint(static_cast<uint64_t>(field) << 3 | static_cast<uint64_t>(wire)); }
    void int64(int field, int64_t v) {
        tag(field, 0);
        varint(static_cast<uint64_t>(v));
    }
    void fixed32(int field, float v) {
        tag(field, 5);
        uint32_t b;
        std::memcpy(&b, &v, 4);
        for (int k = 0; k < 4; ++k) bytes.push_back(static_cast<uint8_t>(b >> (8 * k)));
    }
    void blob(int field, const void* data, size_t n) {
        tag(field, 2);
        varint(n);
        const auto* p = static_cast<const uint8_t*>(data);
        bytes.insert(bytes.end(), p, p + n);
    }
    // A length-delimited field whose content follows separately.
    void open(int field, size_t n) {
        tag(field, 2);
        varint(n);
    }
    void str(int field, const std::string& s) { blob(field, s.data(), s.size()); }
    void msg(int field, const Proto& m) { blob(field, m.bytes.data(), m.bytes.size()); }
};

Proto typeProto(OnnxType type, const std::vector<int64_t>& dims) {
    Proto shape;
    for (int64_t d : dims) {
        Proto dim;
        dim.int64(1, d); // dim_value
        shape.msg(1, dim);
    }
    Proto tensor;
    tensor.int64(1, static_cast<int64_t>(type)); // elem_type
    tensor.msg(2, shape);
    Proto t;
    t.msg(1, tensor); // tensor_type
    return t;
}

} // namespace

OnnxAttr attrInt(const std::string& name, int64_t v) {
    OnnxAttr a;
    a.name = name;
    a.kind = OnnxAttr::Kind::Int;
    a.i = v;
    return a;
}
OnnxAttr attrInts(const std::string& name, std::vector<int64_t> v) {
    OnnxAttr a;
    a.name = name;
    a.kind = OnnxAttr::Kind::Ints;
    a.ints = std::move(v);
    return a;
}
OnnxAttr attrFloat(const std::string& name, float v) {
    OnnxAttr a;
    a.name = name;
    a.kind = OnnxAttr::Kind::Float;
    a.f = v;
    return a;
}
OnnxAttr attrString(const std::string& name, std::string v) {
    OnnxAttr a;
    a.name = name;
    a.kind = OnnxAttr::Kind::String;
    a.s = std::move(v);
    return a;
}

std::string OnnxGraph::fresh(const std::string& hint) { return hint + "_" + std::to_string(counter_++); }

std::string OnnxGraph::input(const std::string& name, OnnxType type, std::vector<int64_t> dims) {
    inputs_.push_back({name, type, std::move(dims)});
    return name;
}

void OnnxGraph::output(const std::string& value, const std::string& name, OnnxType type, std::vector<int64_t> dims) {
    if (value != name) {
        Node n;
        n.type = "Identity";
        n.name = fresh("out");
        n.inputs = {value};
        n.outputs = {name};
        nodes_.push_back(std::move(n));
    }
    outputs_.push_back({name, type, std::move(dims)});
}

size_t OnnxGraph::Tensor::bytes() const {
    if (!later) return f.size() * 4 + i.size() * 8 + h.size() * 2;
    size_t n = type == OnnxType::Float16 ? 2 : 4;
    for (int64_t d : dims) n *= static_cast<size_t>(d);
    return n;
}

bool OnnxGraph::Tensor::write(uint8_t* to) const {
    const auto copy = [&](const auto& v) {
        if (!v.empty()) std::memcpy(to, v.data(), v.size() * sizeof(v[0]));
    };
    if (!later) {
        copy(f), copy(i), copy(h);
        return true;
    }
    const std::vector<float> v = later();
    if (v.size() * (type == OnnxType::Float16 ? 2 : 4) != bytes()) return false;
    if (type == OnnxType::Float16) {
        std::vector<uint16_t> half(v.size());
        floatToHalf(v.data(), half.data(), v.size());
        copy(half);
    } else {
        copy(v);
    }
    return true;
}

std::string OnnxGraph::constant(std::vector<int64_t> dims, std::vector<float> data) {
    Tensor t;
    t.name = fresh("w");
    t.type = half_ ? OnnxType::Float16 : OnnxType::Float;
    t.dims = std::move(dims);
    if (half_) {
        t.h.resize(data.size());
        floatToHalf(data.data(), t.h.data(), data.size());
    } else {
        t.f = std::move(data);
    }
    constants_.push_back(std::move(t));
    return constants_.back().name;
}

std::string OnnxGraph::constantLater(std::vector<int64_t> dims, std::function<std::vector<float>()> values) {
    Tensor t;
    t.name = fresh("w");
    t.type = half_ ? OnnxType::Float16 : OnnxType::Float;
    t.dims = std::move(dims);
    t.later = std::move(values);
    constants_.push_back(std::move(t));
    return constants_.back().name;
}

std::string OnnxGraph::constantInt64(std::vector<int64_t> dims, std::vector<int64_t> data) {
    Tensor t;
    t.name = fresh("i");
    t.type = OnnxType::Int64;
    t.dims = std::move(dims);
    t.i = std::move(data);
    constants_.push_back(std::move(t));
    return constants_.back().name;
}

std::string OnnxGraph::op(const std::string& type, const std::vector<std::string>& inputs, const std::vector<OnnxAttr>& attrs) {
    return opN(type, inputs, 1, attrs)[0];
}

std::vector<std::string> OnnxGraph::opN(const std::string& type, const std::vector<std::string>& inputs, int outputs,
                                        const std::vector<OnnxAttr>& attrs) {
    Node n;
    const size_t dot = type.rfind('.');
    n.type = dot == std::string::npos ? type : type.substr(dot + 1);
    if (dot != std::string::npos) n.domain = type.substr(0, dot);
    n.name = fresh(n.type);
    n.inputs = inputs;
    for (int k = 0; k < outputs; ++k) n.outputs.push_back(n.name + "_o" + std::to_string(k));
    n.attrs = attrs;
    nodes_.push_back(n);
    return n.outputs;
}

std::vector<uint8_t> OnnxGraph::write(int opset, std::vector<Tensor>* giveUp) const {
    Proto graph;
    for (const Node& n : nodes_) {
        Proto node;
        for (const auto& i : n.inputs) node.str(1, i);
        for (const auto& o : n.outputs) node.str(2, o);
        node.str(3, n.name);
        node.str(4, n.type);
        for (const OnnxAttr& a : n.attrs) {
            Proto attr;
            attr.str(1, a.name);
            switch (a.kind) {
            case OnnxAttr::Kind::Int:
                attr.int64(3, a.i);
                attr.int64(20, 2);
                break;
            case OnnxAttr::Kind::Ints:
                for (int64_t v : a.ints) attr.int64(8, v);
                attr.int64(20, 7);
                break;
            case OnnxAttr::Kind::Float:
                attr.fixed32(2, a.f);
                attr.int64(20, 1);
                break;
            case OnnxAttr::Kind::Floats:
                for (float v : a.floats) attr.fixed32(7, v);
                attr.int64(20, 6);
                break;
            case OnnxAttr::Kind::String:
                attr.str(4, a.s);
                attr.int64(20, 3);
                break;
            }
            node.msg(5, attr);
        }
        if (!n.domain.empty()) node.str(7, n.domain);
        graph.msg(1, node);
    }
    graph.str(2, "echo");
    // The weights are most of the file: everything around them is made first,
    // so the whole file is laid out once at its exact size.
    std::vector<Proto> headers;
    size_t weights = 0;
    for (const Tensor& t : constants_) {
        Proto inner;
        for (int64_t d : t.dims) inner.int64(1, d);
        inner.int64(2, static_cast<int64_t>(t.type));
        inner.str(8, t.name);
        inner.open(9, t.bytes());
        Proto outer;
        outer.open(5, inner.bytes.size() + t.bytes());
        outer.bytes.insert(outer.bytes.end(), inner.bytes.begin(), inner.bytes.end());
        weights += outer.bytes.size() + t.bytes();
        headers.push_back(std::move(outer));
    }
    Proto values;
    for (const ValueInfo& v : inputs_) {
        Proto vi;
        vi.str(1, v.name);
        vi.msg(2, typeProto(v.type, v.dims));
        values.msg(11, vi);
    }
    for (const ValueInfo& v : outputs_) {
        Proto vi;
        vi.str(1, v.name);
        vi.msg(2, typeProto(v.type, v.dims));
        values.msg(12, vi);
    }
    Proto model;
    model.int64(1, 8); // IR version 8 (opset 17)
    model.str(2, "Echo");
    Proto opsetId;
    opsetId.str(1, "");
    opsetId.int64(2, opset);
    model.msg(8, opsetId);
    for (const Node& n : nodes_)
        if (!n.domain.empty()) { // (there is only one other set)
            Proto own;
            own.str(1, n.domain);
            own.int64(2, 1);
            model.msg(8, own);
            break;
        }
    const size_t graphSize = graph.bytes.size() + weights + values.bytes.size();
    model.open(7, graphSize);
    std::vector<uint8_t> out(model.bytes.size() + graphSize);
    uint8_t* at = out.data();
    const auto add = [&](const Proto& p) { at = std::copy(p.bytes.begin(), p.bytes.end(), at); };
    add(model);
    add(graph);
    std::vector<uint8_t*> places;
    for (size_t k = 0; k < constants_.size(); ++k) {
        add(headers[k]);
        places.push_back(at);
        at += constants_[k].bytes();
    }
    add(values);
    // The weights themselves, by several threads.
    std::atomic<size_t> next{0};
    std::atomic<bool> right{true};
    const auto fill = [&] {
        for (size_t k; (k = next++) < constants_.size();) {
            if (!constants_[k].write(places[k])) right = false;
            if (giveUp) (*giveUp)[k] = {};
        }
    };
    std::vector<std::future<void>> others;
    const bool much = out.size() > (16u << 20);
    for (unsigned k = 1; much && k < std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u); ++k) others.push_back(std::async(std::launch::async, fill));
    fill();
    for (auto& o : others) o.get();
    if (giveUp) giveUp->clear();
    if (!right) out.clear();
    return out;
}

std::vector<float> transposed(const std::vector<float>& m, int64_t rows, int64_t cols) {
    std::vector<float> out(m.size());
    constexpr int64_t kTile = 32; // small squares stay in the cache
    for (int64_t r0 = 0; r0 < rows; r0 += kTile)
        for (int64_t c0 = 0; c0 < cols; c0 += kTile)
            for (int64_t r = r0; r < std::min(r0 + kTile, rows); ++r)
                for (int64_t c = c0; c < std::min(c0 + kTile, cols); ++c)
                    out[static_cast<size_t>(c * rows + r)] = m[static_cast<size_t>(r * cols + c)];
    return out;
}

uint16_t floatToHalf(float v) {
    uint32_t x;
    std::memcpy(&x, &v, 4);
    const uint32_t sign = (x >> 16) & 0x8000u;
    x &= 0x7FFFFFFFu;
    if (x >= 0x7F800000u) return static_cast<uint16_t>(sign | (x > 0x7F800000u ? 0x7E00u : 0x7C00u)); // NaN, infinity
    if (x >= 0x477FF000u) return static_cast<uint16_t>(sign | 0x7C00u);                               // rounds past the largest
    if (x < 0x38800000u) { // subnormal or zero: the value in units of 2^-24, rounded to even
        if (x < 0x33000000u) return static_cast<uint16_t>(sign);
        const uint32_t shift = 126 - (x >> 23), mant = (x & 0x7FFFFFu) | 0x800000u;
        const uint32_t half = 1u << (shift - 1), rest = mant & ((1u << shift) - 1);
        uint32_t r = mant >> shift;
        if (rest > half || (rest == half && (r & 1))) ++r;
        return static_cast<uint16_t>(sign | r);
    }
    uint32_t r = (x - 0x38000000u) >> 13;
    const uint32_t rest = x & 0x1FFFu;
    if (rest > 0x1000u || (rest == 0x1000u && (r & 1))) ++r;
    return static_cast<uint16_t>(sign | r);
}

namespace {
#if defined(__clang__) || defined(__GNUC__)
__attribute__((target("avx,f16c")))
#endif
size_t toHalfWide(const float* in, uint16_t* out, size_t n) {
    size_t k = 0;
    for (; k + 8 <= n; k += 8)
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + k), _mm256_cvtps_ph(_mm256_loadu_ps(in + k), _MM_FROUND_TO_NEAREST_INT));
    return k;
}
} // namespace

void floatToHalf(const float* in, uint16_t* out, size_t n) {
    static const bool f16c = [] {
        int info[4] = {};
        __cpuid(info, 1);
        return (info[2] & (1 << 29)) != 0;
    }();
    for (size_t k = f16c && cpuHasAvx2() ? toHalfWide(in, out, n) : 0; k < n; ++k) out[k] = floatToHalf(in[k]);
}

float halfToFloat(uint16_t h) {
    const uint32_t sign = static_cast<uint32_t>(h & 0x8000) << 16;
    uint32_t exp = (h >> 10) & 0x1F, mant = h & 0x3FF, bits;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else { // subnormal
            exp = 127 - 15 + 1;
            while (!(mant & 0x400)) {
                mant <<= 1;
                --exp;
            }
            mant &= 0x3FF;
            bits = sign | (exp << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp - 15 + 127) << 23) | (mant << 13);
    }
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

} // namespace echo::ai
