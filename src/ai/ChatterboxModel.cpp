#include "ai/ChatterboxModel.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <mutex>

#include "ai/OnnxGraph.h"

namespace echo::ai {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int64_t kHead = 64; // width of an attention head, everywhere

struct Weights {
    std::vector<float> v;
    std::vector<int64_t> shape;
};

std::string at(const std::string& prefix, int n) { return prefix + "." + std::to_string(n); }

} // namespace

// The layers the four networks are made of. A tensor used more than once (a
// flow has several steps) is stored once. Most are only read when the graph is
// complete, by several threads.
class ChatterboxModel::Layers {
public:
    explicit Layers(const SafeTensors& file) : file_(file) {}

    OnnxGraph g;
    std::string missing; // the first tensor the file didn't have

    Weights need(const std::string& name) {
        Weights w;
        if (!load(name, w)) lacks(name);
        return w;
    }
    void lacks(const std::string& name) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (missing.empty()) missing = name;
    }
    // The tensor as a constant; `t`: a matrix with rows and columns swapped.
    std::string weight(const std::string& name, bool t = false) {
        std::vector<int64_t> shape = shapeOf(name);
        if (t && shape.size() == 2) std::swap(shape[0], shape[1]);
        return worked(name + (t ? "'" : ""), shape, [this, name, t] {
            Weights w = need(name);
            return t && w.shape.size() == 2 ? transposed(w.v, w.shape[0], w.shape[1]) : std::move(w.v);
        });
    }
    // A constant that `make` works out from tensors: once, too, and later.
    std::string worked(const std::string& name, const std::vector<int64_t>& shape, std::function<std::vector<float>()> make) {
        std::string& made = made_[name + (g.half() ? "h" : "")];
        return made.empty() ? made = g.constantLater(shape, std::move(make)) : made;
    }
    // [.., in] -> [.., out]
    std::string linear(const std::string& x, const std::string& prefix, bool bias = true) {
        const std::string y = g.op("MatMul", {x, weight(prefix + ".weight", true)});
        return bias ? g.op("Add", {y, weight(prefix + ".bias")}) : y;
    }
    // [1, channels, time], with this many zeros before and after.
    std::string conv(const std::string& x, const std::string& prefix, int before = 0, int after = 0, int stride = 1, int dilation = 1,
                     int groups = 1, bool bias = true) {
        std::vector<std::string> in = {x, weight(prefix + ".weight")};
        if (bias) in.push_back(weight(prefix + ".bias"));
        return g.op("Conv", in,
                    {attrInts("pads", {before, after}), attrInts("strides", {stride}), attrInts("dilations", {dilation}),
                     attrInt("group", groups)});
    }
    // Over the last axis.
    std::string norm(const std::string& x, const std::string& prefix, float epsilon = 1e-5f) {
        return g.op("LayerNormalization", {x, weight(prefix + ".weight"), weight(prefix + ".bias")},
                    {attrInt("axis", -1), attrFloat("epsilon", epsilon)});
    }
    std::string add(const std::string& a, const std::string& b) { return g.op("Add", {a, b}); }
    std::string mul(const std::string& a, const std::string& b) { return g.op("Mul", {a, b}); }
    std::string scaled(const std::string& x, double s) { return mul(x, g.scalar(static_cast<float>(s))); }
    std::string gelu(const std::string& x) { return g.op("com.microsoft.Gelu", {x}); } // exact (erf), in one go
    std::string mish(const std::string& x) { return mul(x, g.op("Tanh", {g.op("Softplus", {x})})); }
    std::string leaky(const std::string& x, float slope) { return g.op("LeakyRelu", {x}, {attrFloat("alpha", slope)}); }
    std::string permuted(const std::string& x, std::vector<int64_t> perm) { return g.op("Transpose", {x}, {attrInts("perm", std::move(perm))}); }
    std::string turned(const std::string& x) { return permuted(x, {0, 2, 1}); } // [1, a, b] -> [1, b, a]
    std::string reshaped(const std::string& x, const std::vector<int64_t>& shape) { return g.op("Reshape", {x, g.ints(shape)}); }
    std::string sliced(const std::string& x, int64_t from, int64_t to, int64_t axis) {
        return g.op("Slice", {x, g.ints({from}), g.ints({to}), g.ints({axis})});
    }
    std::string joined(const std::vector<std::string>& parts, int64_t axis) { return g.op("Concat", parts, {attrInt("axis", axis)}); }
    // [batch, time, heads * size] -> [batch, heads, time, size]
    std::string heads(const std::string& x, int64_t batch, int64_t time, int64_t count, int64_t size) {
        return permuted(reshaped(x, {batch, time, count, size}), {0, 2, 1, 3});
    }
    // Attention's end: scores (already scaled) and values -> [batch, time, heads * size]
    std::string attended(const std::string& scores, const std::string& values, int64_t batch, int64_t time, int64_t width) {
        const std::string o = g.op("MatMul", {g.op("Softmax", {scores}, {attrInt("axis", -1)}), values});
        return reshaped(permuted(o, {0, 2, 1, 3}), {batch, time, width});
    }

    bool finish(std::vector<uint8_t>& out, std::string* error) {
        out.clear();
        if (missing.empty()) out = g.finish();
        if (missing.empty() && !out.empty()) return true;
        if (error) *error = missing.empty() ? "The voice model is damaged" : "The voice model is missing '" + missing + "'";
        return false;
    }

private:
    static constexpr const char* kSize = ".parametrizations.weight.original0", * kDirection = ".parametrizations.weight.original1";
    static std::string baseOf(const std::string& name) { // without ".weight"
        return name.size() > 7 && name.compare(name.size() - 7, 7, ".weight") == 0 ? name.substr(0, name.size() - 7) : name;
    }
    std::vector<int64_t> shapeOf(const std::string& name) {
        const SafeTensors::Entry* e = file_.find(name);
        if (!e) e = file_.find(baseOf(name) + kDirection);
        if (!e) lacks(name);
        return !e ? std::vector<int64_t>{0} : e->shape.empty() ? std::vector<int64_t>{1} : e->shape;
    }
    bool load(const std::string& name, Weights& w) const {
        const auto read = [&](const std::string& key, Weights& to) {
            const SafeTensors::Entry* e = file_.find(key);
            std::string why;
            if (!e || !file_.read(key, to.v, &why)) return false;
            to.shape = e->shape;
            return true;
        };
        if (read(name, w)) return true;
        // Weight norm: w = size * direction / |direction|, per output channel.
        Weights size, dir;
        if (!read(baseOf(name) + kSize, size) || !read(baseOf(name) + kDirection, dir)) return false;
        const size_t rows = size.v.size();
        if (rows == 0 || dir.v.empty() || dir.v.size() % rows) return false;
        const size_t per = dir.v.size() / rows;
        for (size_t r = 0; r < rows; ++r) {
            double n = 0.0;
            for (size_t k = 0; k < per; ++k) n += static_cast<double>(dir.v[r * per + k]) * dir.v[r * per + k];
            const float s = n > 0.0 ? static_cast<float>(size.v[r] / std::sqrt(n)) : 0.0f;
            for (size_t k = 0; k < per; ++k) dir.v[r * per + k] *= s;
        }
        w = std::move(dir);
        return true;
    }

    const SafeTensors& file_;
    std::mutex mutex_;
    std::map<std::string, std::string> made_;
};

int64_t ChatterboxModel::size(const std::string& name, size_t axis) const {
    const SafeTensors::Entry* e = file_.find(name);
    return e && axis < e->shape.size() ? e->shape[axis] : 0;
}

int ChatterboxModel::count(const std::string& before, const std::string& after) const {
    int n = 0;
    while (file_.find(before + std::to_string(n) + after)) ++n;
    return n;
}

bool ChatterboxModel::open(const std::wstring& file, std::string* error) {
    if (!file_.open(file, error)) return false;
    const std::string flow = "flow.decoder.estimator.";
    const int64_t digits = size("tokenizer.quantizer._codebook.project_down.weight", 0);
    tokens_ = 1;
    for (int64_t k = 0; k < digits && k < 9; ++k) tokens_ *= 3;
    print_ = static_cast<int>(size("flow.spk_embed_affine_layer.weight", 1));
    time_ = static_cast<int>(size(flow + "time_mlp.linear_2.weight", 0));
    distilled_ = size(flow + "time_embed_mixer.weight", 0) > 0;
    // What Echo relies on; the rest is found (or missed) while building.
    const bool ok = digits > 0 && digits < 9 && size("flow.input_embedding.weight", 0) == tokens_ && print_ > 0 && time_ > 0 &&
                    size("tokenizer.encoder.conv1.weight", 1) == kMelBands && size("tokenizer.encoder.conv1.weight", 0) % kHead == 0 &&
                    size("flow.encoder.encoders.0.self_attn.pos_bias_u", 1) == kHead && size("flow.encoder_proj.weight", 0) == kMels &&
                    size("flow.spk_embed_affine_layer.weight", 0) == kMels && size(flow + "final_proj.weight", 0) == kMels &&
                    size(flow + "down_blocks.0.1.0.attn1.to_q.weight", 0) % kHead == 0 &&
                    size("mel2wav.conv_pre.parametrizations.weight.original1", 1) == kMels && size("mel2wav.m_source.l_linear.weight", 1) == kNoiseBands;
    if (ok) return true;
    file_.close();
    if (error) *error = "This file is not the voice model Echo expects";
    return false;
}

bool ChatterboxModel::voiceVector(const std::vector<float>& print, std::vector<float>& out, std::string* error) const {
    Layers l(file_);
    const Weights w = l.need("flow.spk_embed_affine_layer.weight"), b = l.need("flow.spk_embed_affine_layer.bias");
    if (!l.missing.empty() || print.size() != static_cast<size_t>(print_)) {
        if (error) *error = l.missing.empty() ? "The voice's file is damaged" : "The voice model is missing '" + l.missing + "'";
        return false;
    }
    double size = 0.0;
    for (float v : print) size += static_cast<double>(v) * v;
    size = std::max(std::sqrt(size), 1e-12);
    out = b.v;
    for (size_t o = 0; o < out.size(); ++o) {
        double s = 0.0;
        for (size_t k = 0; k < print.size(); ++k) s += static_cast<double>(w.v[o * print.size() + k]) * print[k];
        out[o] += static_cast<float>(s / size);
    }
    return true;
}

bool ChatterboxModel::buildTokenizer(int tokens, For device, std::vector<uint8_t>& out, std::string* error) const {
    Layers l(file_);
    const std::string mel = l.g.input("mel", OnnxType::Float, {1, kMelBands, 4 * tokens});
    l.g.output(tokenizer(l, mel, tokens, device == For::GpuHalf), "tokens", OnnxType::Float, {1, tokens});
    return l.finish(out, error);
}

std::string ChatterboxModel::tokenizer(Layers& l, std::string x, int tokens, bool half) const {
    const int64_t T = tokens, width = size("tokenizer.encoder.conv1.weight", 0), heads = width / kHead;
    const int layers = count("tokenizer.encoder.blocks.", ".attn_ln.weight"), digits = static_cast<int>(size("tokenizer.quantizer._codebook.project_down.weight", 0));
    OnnxGraph& g = l.g;
    g.useHalf(half);
    if (half) x = g.cast(x, OnnxType::Float16);
    x = l.gelu(l.conv(x, "tokenizer.encoder.conv1", 1, 1, 2));
    x = l.turned(l.gelu(l.conv(x, "tokenizer.encoder.conv2", 1, 1, 2)));
    // Rotary positions: the two halves of a head turn by an angle that grows with time.
    std::vector<float> c(static_cast<size_t>(T * kHead / 2)), s(c.size());
    for (int64_t t = 0; t < T; ++t)
        for (int64_t k = 0; k < kHead / 2; ++k) {
            const double a = static_cast<double>(t) / std::pow(10000.0, 2.0 * static_cast<double>(k) / kHead);
            c[static_cast<size_t>(t * kHead / 2 + k)] = static_cast<float>(std::cos(a));
            s[static_cast<size_t>(t * kHead / 2 + k)] = static_cast<float>(std::sin(a));
        }
    const std::string cosine = g.constant({1, 1, T, kHead / 2}, std::move(c)), sine = g.constant({1, 1, T, kHead / 2}, std::move(s));
    const auto rotated = [&](const std::string& v) {
        const std::string a = l.sliced(v, 0, kHead / 2, 3), b = l.sliced(v, kHead / 2, kHead, 3);
        return l.joined({g.op("Sub", {l.mul(a, cosine), l.mul(b, sine)}), l.add(l.mul(a, sine), l.mul(b, cosine))}, 3);
    };
    const int memoryReach = static_cast<int>(size("tokenizer.encoder.blocks.0.attn.fsmn_block.weight", 2) / 2);
    for (int n = 0; n < layers; ++n) {
        const std::string p = at("tokenizer.encoder.blocks", n);
        const std::string h = l.norm(x, p + ".attn_ln", 1e-6f);
        const std::string v = l.linear(h, p + ".attn.value");
        // Beside the attention, a memory of what is said within half a second.
        const std::string memory =
            l.add(l.turned(l.conv(l.turned(v), p + ".attn.fsmn_block", memoryReach, memoryReach, 1, 1, static_cast<int>(width), false)), v);
        const std::string q = l.scaled(rotated(l.heads(l.linear(h, p + ".attn.query"), 1, T, heads, kHead)), 1.0 / std::sqrt(static_cast<double>(kHead)));
        const std::string k = rotated(l.heads(l.linear(h, p + ".attn.key", false), 1, T, heads, kHead));
        const std::string scores = g.op("MatMul", {q, l.permuted(k, {0, 1, 3, 2})});
        const std::string o = l.linear(l.attended(scores, l.heads(v, 1, T, heads, kHead), 1, T, width), p + ".attn.out");
        x = l.add(x, l.add(o, memory));
        x = l.add(x, l.linear(l.gelu(l.linear(l.norm(x, p + ".mlp_ln"), p + ".mlp.0")), p + ".mlp.2"));
    }
    // Digits of -1, 0 or 1: a number to the base of three. The numbers go up
    // to 6560, more than half precision can hold.
    x = l.scaled(g.op("Tanh", {l.linear(x, "tokenizer.quantizer._codebook.project_down")}), 0.9990000128746033);
    if (half) x = g.cast(x, OnnxType::Float);
    g.useHalf(false);
    x = l.add(g.op("Round", {x}), g.scalar(1.0f));
    std::vector<float> worth(static_cast<size_t>(digits), 1.0f);
    for (size_t k = 1; k < worth.size(); ++k) worth[k] = 3.0f * worth[k - 1];
    x = g.op("MatMul", {x, g.constant({digits, 1}, std::move(worth))});
    return l.reshaped(x, {1, T});
}

bool ChatterboxModel::buildEncoder(int tokens, For device, std::vector<uint8_t>& out, std::string* error) const {
    Layers l(file_);
    const std::string in = l.g.input("tokens", OnnxType::Int64, {1, tokens});
    l.g.output(encoder(l, in, tokens, device == For::GpuHalf), "outline", OnnxType::Float, {1, kMels, 2 * tokens});
    return l.finish(out, error);
}

std::string ChatterboxModel::encoder(Layers& l, const std::string& in, int tokens, bool half) const {
    const std::string e = "flow.encoder";
    const int64_t width = size("flow.input_embedding.weight", 1), heads = size(e + ".encoders.0.self_attn.pos_bias_u", 0);
    OnnxGraph& g = l.g;
    // Transformer layers whose attention knows how far apart two places are.
    const auto layers = [&](std::string x, const std::string& prefix, int count, int64_t T) {
        // Sines and cosines of every distance, the furthest ahead first.
        const int64_t D = 2 * T - 1;
        std::vector<float> places(static_cast<size_t>(D * width));
        for (int64_t i = 0; i < D; ++i)
            for (int64_t k = 0; k < width; k += 2) {
                const double a = static_cast<double>(T - 1 - i) * std::exp(-std::log(10000.0) * static_cast<double>(k) / width);
                places[static_cast<size_t>(i * width + k)] = static_cast<float>(std::sin(a));
                places[static_cast<size_t>(i * width + k + 1)] = static_cast<float>(std::cos(a));
            }
        g.useHalf(false); // (worked out once, when the graph is loaded)
        const std::string where = g.constant({1, D, width}, std::move(places));
        g.useHalf(half);
        for (int n = 0; n < count; ++n) {
            const std::string p = at(prefix, n), h = l.norm(x, p + ".norm_mha");
            const double scale = 1.0 / std::sqrt(static_cast<double>(kHead));
            const std::string q = l.reshaped(l.linear(h, p + ".self_attn.linear_q"), {1, T, heads, kHead});
            const std::string k = l.heads(l.linear(h, p + ".self_attn.linear_k"), 1, T, heads, kHead);
            const std::string v = l.heads(l.linear(h, p + ".self_attn.linear_v"), 1, T, heads, kHead);
            g.useHalf(false);
            std::string away = l.heads(l.linear(where, p + ".self_attn.linear_pos", false), 1, D, heads, kHead);
            away = l.permuted(away, {0, 1, 3, 2});
            if (half) away = g.cast(away, OnnxType::Float16);
            g.useHalf(half);
            const auto asked = [&](const char* bias) {
                return l.scaled(l.permuted(l.add(q, l.weight(p + ".self_attn." + bias)), {0, 2, 1, 3}), scale);
            };
            const std::string what = g.op("MatMul", {asked("pos_bias_u"), l.permuted(k, {0, 1, 3, 2})});
            // [.., time, distance] -> [.., time, time]: the row of each place moved to its own distances.
            std::string far = g.op("MatMul", {asked("pos_bias_v"), away});
            far = g.op("Pad", {far, g.ints({0, 0, 0, 1, 0, 0, 0, 0})});
            far = l.sliced(l.reshaped(far, {1, heads, 2 * T, T}), 1, 2 * T, 2);
            far = l.sliced(l.reshaped(far, {1, heads, T, D}), 0, T, 3);
            x = l.add(x, l.linear(l.attended(l.add(what, far), v, 1, T, width), p + ".self_attn.linear_out"));
            const std::string f = l.linear(l.norm(x, p + ".norm_ff"), p + ".feed_forward.w_1");
            x = l.add(x, l.linear(l.mul(f, g.op("Sigmoid", {f})), p + ".feed_forward.w_2"));
        }
        return x;
    };
    const auto embedded = [&](const std::string& x, const std::string& prefix) {
        return l.scaled(l.norm(l.linear(x, prefix + ".out.0"), prefix + ".out.1"), std::sqrt(static_cast<double>(width)));
    };
    g.useHalf(half);
    std::string x = embedded(g.op("Gather", {l.weight("flow.input_embedding.weight"), in}, {attrInt("axis", 0)}), e + ".embed");
    std::string t = l.leaky(l.conv(l.turned(x), e + ".pre_lookahead_layer.conv1", 0, 3), 0.01f);
    x = l.add(l.turned(l.conv(t, e + ".pre_lookahead_layer.conv2", 2, 0)), x);
    x = layers(x, e + ".encoders", count(e + ".encoders.", ".norm_ff.weight"), tokens);
    // Every token twice: 50 frames a second.
    t = g.op("Unsqueeze", {l.turned(x), g.ints({3})});
    t = l.reshaped(l.joined({t, t}, 3), {1, width, 2 * tokens});
    x = embedded(l.turned(l.conv(t, e + ".up_layer.conv", 4, 0)), e + ".up_embed");
    x = layers(x, e + ".up_encoders", count(e + ".up_encoders.", ".norm_ff.weight"), 2 * tokens);
    x = l.turned(l.linear(l.norm(x, e + ".after_norm"), "flow.encoder_proj"));
    if (half) x = g.cast(x, OnnxType::Float);
    g.useHalf(false);
    return x;
}

bool ChatterboxModel::timeVector(double from, double to, std::vector<float>& out, std::string* error) const {
    const std::string p = "flow.decoder.estimator.";
    Layers l(file_);
    const Weights w1 = l.need(p + "time_mlp.linear_1.weight"), b1 = l.need(p + "time_mlp.linear_1.bias"),
                  w2 = l.need(p + "time_mlp.linear_2.weight"), b2 = l.need(p + "time_mlp.linear_2.bias");
    const auto times = [](const Weights& w, const std::vector<float>& v, const std::vector<float>* bias) {
        std::vector<float> r(static_cast<size_t>(w.shape.empty() ? 0 : w.shape[0]));
        for (size_t o = 0; o < r.size() && (o + 1) * v.size() <= w.v.size(); ++o) {
            double s = bias && o < bias->size() ? (*bias)[o] : 0.0;
            for (size_t k = 0; k < v.size(); ++k) s += static_cast<double>(w.v[o * v.size() + k]) * v[k];
            r[o] = static_cast<float>(s);
        }
        return r;
    };
    const int waves = static_cast<int>(size(p + "time_mlp.linear_1.weight", 1) / 2);
    const auto vectorOf = [&](double at) {
        std::vector<float> v(static_cast<size_t>(2 * waves));
        for (int k = 0; k < waves; ++k) {
            const double a = 1000.0 * at * std::exp(-std::log(10000.0) * k / std::max(1, waves - 1));
            v[static_cast<size_t>(k)] = static_cast<float>(std::sin(a));
            v[static_cast<size_t>(waves + k)] = static_cast<float>(std::cos(a));
        }
        v = times(w1, v, &b1.v);
        for (float& x : v) x = static_cast<float>(x / (1.0 + std::exp(-static_cast<double>(x)))); // SiLU
        return times(w2, v, &b2.v);
    };
    out = vectorOf(from);
    if (distilled_) {
        const std::vector<float> r = vectorOf(to);
        out.insert(out.end(), r.begin(), r.end());
        out = times(l.need(p + "time_embed_mixer.weight"), out, nullptr);
    }
    for (float& v : out) v = static_cast<float>(v * std::tanh(std::log1p(std::exp(static_cast<double>(v))))); // Mish
    if (l.missing.empty()) return true;
    if (error) *error = "The voice model is missing '" + l.missing + "'";
    return false;
}

bool ChatterboxModel::buildStep(int tokens, For device, std::vector<uint8_t>& out, std::string* error, int before, bool keep,
                                std::vector<Tensor>* kept) const {
    Layers l(file_);
    OnnxGraph& g = l.g;
    const int64_t T = 2 * tokens;
    Step in;
    in.x = g.input("x", OnnxType::Float, {1, kMels, T});
    in.given = g.input("given", OnnxType::Float, {1, 3 * kMels, T});
    in.time = g.input("time", OnnxType::Float, {1, time_});
    in.length = g.input("far", OnnxType::Float, {1});
    if (!distilled_) in.guidance = g.input("guidance", OnnxType::Float, {1});
    g.output(step(l, in, tokens, device, before, keep, kept), "next", OnnxType::Float, {1, kMels, T});
    return l.finish(out, error);
}

std::string ChatterboxModel::step(Layers& l, const Step& given, int tokens, For device, int before, bool keep, std::vector<Tensor>* kept) const {
    const std::string e = "flow.decoder.estimator.";
    const bool half = device == For::GpuHalf;
    const int64_t T = 2 * tokens, past = 2 * before, batch = distilled_ ? 1 : 2;
    const int64_t inner = size(e + "down_blocks.0.1.0.attn1.to_q.weight", 0), heads = inner / kHead;
    OnnxGraph& g = l.g;
    g.useHalf(half);
    // [batch, time, channels] from here on.
    std::string in = l.turned(l.joined({given.x, given.given}, 1));
    if (half) in = g.cast(in, OnnxType::Float16);
    if (batch == 2) { // the second half of the batch is told nothing but the noise
        std::vector<float> told(static_cast<size_t>(2 * 4 * kMels), 1.0f);
        std::fill(told.begin() + 5 * kMels, told.end(), 0.0f);
        in = l.mul(l.joined({in, in}, 0), g.constant({2, 1, 4 * kMels}, std::move(told)));
    }

    // What these tokens need to know of the ones before them, and hand out for
    // the ones after them.
    const OnnxType inside = half ? OnnxType::Float16 : OnnxType::Float;
    int taken = 0, handed = 0;
    const auto take = [&](const std::vector<int64_t>& shape) { return g.input(given.mark + "kept" + std::to_string(taken++), inside, shape); };
    const auto hand = [&](const std::string& v, const std::vector<int64_t>& shape) {
        const std::string name = given.mark + "kept" + std::to_string(handed++);
        if (kept) kept->push_back({name, shape});
        g.output(v, name, inside, shape);
    };
    // A convolution over each place and the two before it, as one matrix
    // product: graphics cards do that far faster than so small a convolution.
    const auto back = [&](const std::string& v, const std::string& p) {
        const int64_t to = size(p + ".weight", 0), from = size(p + ".weight", 1), reach = size(p + ".weight", 2);
        if (reach != 3) {
            l.lacks(p + ".weight");
            return v;
        }
        const std::string matrix = l.worked(p + ".weight as a matrix", {reach * from, to}, [&l, p, to, from, reach] {
            const Weights w = l.need(p + ".weight");
            std::vector<float> m(w.v.size());
            if (m.size() != static_cast<size_t>(reach * from * to)) return std::vector<float>();
            for (int64_t o = 0; o < to; ++o)
                for (int64_t c = 0; c < from; ++c)
                    for (int64_t k = 0; k < reach; ++k)
                        m[static_cast<size_t>((k * from + c) * to + o)] = w.v[static_cast<size_t>((o * from + c) * reach + k)];
            return m;
        });
        const std::string all = before > 0 ? l.joined({take({batch, 2, from}), v}, 1) : g.op("Pad", {v, g.ints({0, 2, 0, 0, 0, 0})});
        if (keep) hand(l.sliced(v, T - 2, T, 1), {batch, 2, from});
        const std::string wide = l.joined({l.sliced(all, 0, T, 1), l.sliced(all, 1, T + 1, 1), l.sliced(all, 2, T + 2, 1)}, 2);
        return l.add(g.op("MatMul", {wide, matrix}), l.weight(p + ".bias"));
    };
    const auto each = [&](const std::string& v, const std::string& p) { // a convolution over single places
        const int64_t to = size(p + ".weight", 0), from = size(p + ".weight", 1);
        const std::string matrix = l.worked(p + ".weight as a matrix", {from, to}, [&l, p, to, from] {
            Weights w = l.need(p + ".weight");
            return w.v.size() == static_cast<size_t>(to * from) ? transposed(w.v, to, from) : w.v;
        });
        return l.add(g.op("MatMul", {v, matrix}), l.weight(p + ".bias"));
    };
    const auto attention = [&](const std::string& v, const std::string& p) {
        const std::vector<int64_t> all = {batch, heads, past + T, kHead};
        if (device == For::Cpu) {
            const auto part = [&](const char* name) { return l.heads(l.linear(v, p + name, false), batch, T, heads, kHead); };
            const std::string q = part(".to_q");
            std::string k = part(".to_k"), what = part(".to_v");
            if (before > 0) {
                k = l.joined({take({batch, heads, past, kHead}), k}, 2);
                what = l.joined({take({batch, heads, past, kHead}), what}, 2);
            }
            if (keep) {
                hand(l.add(k, g.scalar(0.0f)), all); // (a tensor of its own, whatever the graph becomes)
                hand(l.add(what, g.scalar(0.0f)), all);
            }
            const std::string scores = l.scaled(g.op("MatMul", {q, l.permuted(k, {0, 1, 3, 2})}), 1.0 / std::sqrt(static_cast<double>(kHead)));
            return l.linear(l.attended(scores, what, batch, T, inner), p + ".to_out.0");
        }
        // One layer for all three, sorted by head, as the operator for
        // graphics cards takes them.
        const int64_t width = size(p + ".to_q.weight", 1);
        const std::string matrix = l.worked(p + ".to_q, to_k and to_v", {width, 3 * inner}, [&l, p, inner, width] {
            const Weights w[] = {l.need(p + ".to_q.weight"), l.need(p + ".to_k.weight"), l.need(p + ".to_v.weight")};
            std::vector<float> m(static_cast<size_t>(3 * inner * width));
            for (int64_t o = 0; o < 3 * inner; ++o) {
                const int64_t head = o / (3 * kHead), which = o / kHead % 3, row = head * kHead + o % kHead;
                const std::vector<float>& from = w[which].v;
                if (from.size() == static_cast<size_t>(inner * width))
                    for (int64_t c = 0; c < width; ++c) m[static_cast<size_t>(c * 3 * inner + o)] = from[static_cast<size_t>(row * width + c)];
            }
            return m;
        });
        std::vector<std::string> parts = {l.reshaped(g.op("MatMul", {v, matrix}), {batch, T, heads, 3, kHead})};
        if (before > 0) {
            parts.resize(6); // (nothing for what lies between)
            for (int k = 0; k < 2; ++k) parts.push_back(take({batch, heads, past, kHead}));
        }
        const std::vector<std::string> made = g.opN("com.microsoft.MultiHeadAttention", parts, keep ? 3 : 1, {attrInt("num_heads", heads)});
        if (keep)
            for (int k = 1; k < 3; ++k) hand(made[static_cast<size_t>(k)], all);
        return l.linear(made[0], p + ".to_out.0");
    };
    const auto block = [&](const std::string& v, const std::string& p) { return l.mish(l.norm(back(v, p + ".block.0"), p + ".block.2")); };
    const auto stage = [&](const std::string& v, const std::string& p) {
        g.useHalf(false); // (where the step is known before, this is worked out when the graph is loaded)
        std::string shift = g.op("Unsqueeze", {l.linear(given.time, p + ".0.mlp.1"), g.ints({1})});
        if (half) shift = g.cast(shift, OnnxType::Float16);
        g.useHalf(half);
        std::string h = block(l.add(block(v, p + ".0.block1"), shift), p + ".0.block2");
        h = l.add(h, each(v, p + ".0.res_conv"));
        const int blocks = count(p + ".1.", ".norm1.weight");
        for (int n = 0; n < blocks; ++n) {
            const std::string t = at(p + ".1", n);
            h = l.add(h, attention(l.norm(h, t + ".norm1"), t + ".attn1"));
            h = l.add(h, l.linear(l.gelu(l.linear(l.norm(h, t + ".norm3"), t + ".ff.net.0.proj")), t + ".ff.net.2"));
        }
        return h;
    };
    std::string v = stage(in, e + "down_blocks.0");
    const std::string early = v;
    v = back(v, e + "down_blocks.0.2");
    const int mids = count(e + "mid_blocks.", ".0.res_conv.weight");
    for (int m = 0; m < mids; ++m) v = stage(v, at(e + "mid_blocks", m));
    v = stage(l.joined({v, early}, 2), e + "up_blocks.0");
    v = back(v, e + "up_blocks.0.2");
    v = l.turned(each(block(v, e + "final_block"), e + "final_proj"));
    if (half) v = g.cast(v, OnnxType::Float);
    g.useHalf(false);
    if (batch == 2) {
        const std::string told = l.sliced(v, 0, 1, 0);
        v = l.add(told, l.mul(g.op("Sub", {told, l.sliced(v, 1, 2, 0)}), given.guidance));
    }
    return l.add(given.x, l.mul(v, given.length));
}

bool ChatterboxModel::buildVocoder(int frames, For device, std::vector<uint8_t>& out, std::string* error) const {
    Layers l(file_);
    const int64_t samples = static_cast<int64_t>(frames) * kFrameSamples;
    const std::string mel = l.g.input("mel", OnnxType::Float, {1, kMels, frames}), noise = l.g.input("noise", OnnxType::Float, {1, kNoiseBands, samples});
    l.g.output(vocoder(l, mel, noise, frames, device == For::GpuHalf), "audio", OnnxType::Float, {1, samples});
    return l.finish(out, error);
}

std::string ChatterboxModel::vocoder(Layers& l, std::string x, std::string noise, int frames, bool half) const {
    constexpr int kFft = 16, kHop = 4, kBins = kFft / 2 + 1, kKernels = 3;
    constexpr int kUp[] = {8, 5, 3}; // 24000 / 50 / kHop
    const int64_t samples = static_cast<int64_t>(frames) * kFrameSamples, steps = samples / kHop + 1;
    const std::string p = "mel2wav.";
    OnnxGraph& g = l.g;
    g.useHalf(half);
    if (half) {
        x = g.cast(x, OnnxType::Float16);
        noise = g.cast(noise, OnnxType::Float16);
    }
    // Short spectra, there and back, as convolutions.
    std::vector<double> window(kFft);
    for (int n = 0; n < kFft; ++n) window[static_cast<size_t>(n)] = 0.5 - 0.5 * std::cos(2.0 * kPi * n / kFft);
    std::vector<float> there(static_cast<size_t>(2 * kBins * kFft)), back(there.size());
    for (int k = 0; k < kBins; ++k)
        for (int n = 0; n < kFft; ++n) {
            const double a = 2.0 * kPi * k * n / kFft, c = std::cos(a) * window[static_cast<size_t>(n)], s = -std::sin(a) * window[static_cast<size_t>(n)];
            const double share = (k == 0 || k == kBins - 1 ? 1.0 : 2.0) / kFft;
            there[static_cast<size_t>(k * kFft + n)] = static_cast<float>(c);
            there[static_cast<size_t>((kBins + k) * kFft + n)] = static_cast<float>(s);
            back[static_cast<size_t>(k * kFft + n)] = static_cast<float>(share * c);
            back[static_cast<size_t>((kBins + k) * kFft + n)] = static_cast<float>(share * s);
        }
    // What the vocoder starts from: noise, through a layer of its own. (It has
    // room for the pitch too, but this model leaves that empty.)
    const Weights sw = l.need(p + "m_source.l_linear.weight"), sb = l.need(p + "m_source.l_linear.bias");
    std::vector<float> mix = sw.v;
    for (float& v : mix) v *= 0.1f / 3.0f;
    std::string source = g.op("Conv", {noise, g.constant({1, kNoiseBands, 1}, std::move(mix)), g.constant({1}, sb.v)});
    source = g.op("Pad", {g.op("Tanh", {source}), g.ints({0, 0, kFft / 2, 0, 0, kFft / 2})}, {attrString("mode", "reflect")});
    source = g.op("Conv", {source, g.constant({2 * kBins, 1, kFft}, std::move(there))}, {attrInts("strides", {kHop})});

    const auto snake = [&](const std::string& v, const std::string& name) { // v + sin^2(a v) / a
        const Weights a = l.need(name + ".alpha");
        const int64_t n = static_cast<int64_t>(a.v.size());
        std::vector<float> inverse(a.v.size());
        for (size_t k = 0; k < inverse.size(); ++k) inverse[k] = static_cast<float>(1.0 / (static_cast<double>(a.v[k]) + 1e-9));
        const std::string s = g.op("Sin", {l.mul(v, g.constant({1, n, 1}, a.v))});
        return l.add(v, l.mul(l.mul(s, s), g.constant({1, n, 1}, std::move(inverse))));
    };
    const auto rounds = [&](std::string v, const std::string& name) {
        const int width = static_cast<int>(size(name + ".convs1.0.parametrizations.weight.original1", 2));
        for (int d = 0; d < 3; ++d) {
            const int dilation = 2 * d + 1;
            std::string t = l.conv(snake(v, at(name + ".activations1", d)), at(name + ".convs1", d), (width - 1) * dilation / 2, (width - 1) * dilation / 2, 1, dilation);
            t = l.conv(snake(t, at(name + ".activations2", d)), at(name + ".convs2", d), (width - 1) / 2, (width - 1) / 2);
            v = l.add(t, v);
        }
        return v;
    };
    x = l.conv(x, p + "conv_pre", 3, 3);
    for (int i = 0; i < 3; ++i) {
        const int pad = static_cast<int>(size(at(p + "ups", i) + ".parametrizations.weight.original1", 2) - kUp[i]) / 2;
        x = g.op("ConvTranspose", {l.leaky(x, 0.1f), l.weight(at(p + "ups", i) + ".weight"), l.weight(at(p + "ups", i) + ".bias")},
                 {attrInts("strides", {kUp[i]}), attrInts("pads", {pad, pad})});
        if (i == 2) x = l.joined({l.sliced(x, 1, 2, 2), x}, 2); // one more, as the spectra have
        const int stride = i == 0 ? 15 : i == 1 ? 3 : 1;
        const std::string own = l.conv(source, at(p + "source_downs", i), stride / 2, stride / 2, stride);
        x = l.add(x, rounds(own, at(p + "source_resblocks", i)));
        std::string sum;
        for (int k = 0; k < kKernels; ++k) {
            const std::string r = rounds(x, at(p + "resblocks", i * kKernels + k));
            sum = sum.empty() ? r : l.add(sum, r);
        }
        x = l.scaled(sum, 1.0 / kKernels);
    }
    // The last layer says how strong each short spectrum is and where in its
    // period: half precision is too coarse for that.
    if (half) x = g.cast(x, OnnxType::Float);
    g.useHalf(false);
    x = l.conv(l.leaky(x, 0.01f), p + "conv_post", 3, 3);
    const std::string strong = g.op("Min", {g.op("Exp", {l.sliced(x, 0, kBins, 1)}), g.constant({1}, {100.0f})});
    const std::string turn = g.op("Sin", {l.sliced(x, kBins, 2 * kBins, 1)});
    const std::string spectra = l.joined({l.mul(strong, g.op("Cos", {turn})), l.mul(strong, g.op("Sin", {turn}))}, 1);
    std::vector<double> overlap(static_cast<size_t>((steps - 1) * kHop + kFft), 0.0);
    for (int64_t s = 0; s < steps; ++s)
        for (int n = 0; n < kFft; ++n) overlap[static_cast<size_t>(s * kHop + n)] += window[static_cast<size_t>(n)] * window[static_cast<size_t>(n)];
    const int64_t whole = static_cast<int64_t>(overlap.size());
    std::vector<float> even(overlap.size());
    for (size_t k = 0; k < even.size(); ++k) even[k] = static_cast<float>(1.0 / std::max(overlap[k], 1e-8));
    std::string y = g.op("ConvTranspose", {spectra, g.constant({2 * kBins, 1, kFft}, std::move(back))}, {attrInts("strides", {kHop})});
    // (The cut comes last: DirectML refuses graphs that calculate on with it.)
    y = l.mul(y, g.constant({1, 1, whole}, std::move(even)));
    return l.reshaped(l.sliced(y, kFft / 2, kFft / 2 + samples, 2), {1, samples});
}

bool ChatterboxModel::buildWhole(const Whole& plan, For device, std::vector<uint8_t>& out, std::string* error) const {
    const bool half = device == For::GpuHalf;
    const int V = plan.view, L = 2 * V, all = plan.example + V, F = plan.sound;
    Layers l(file_);
    OnnxGraph& g = l.g;
    // What is said: heard now, or known from before. (Not cut out as a slice:
    // DirectML refuses some of those between two calculations.)
    std::string tokens = tokenizer(l, g.input("mel", OnnxType::Float, {1, kMelBands, 4 * plan.heard}), plan.heard, half);
    std::vector<int64_t> last;
    for (int k = plan.heard - V; k < plan.heard; ++k) last.push_back(k);
    tokens = g.op("Gather", {tokens, g.ints(last)}, {attrInt("axis", 1)});
    tokens = l.mul(tokens, g.input("new", OnnxType::Float, {1, V}));
    tokens = g.op("Clip", {l.add(tokens, g.input("said", OnnxType::Float, {1, V})), g.scalar(0.0f), g.scalar(static_cast<float>(tokens_ - 1))});
    g.output(tokens, "tokens", OnnxType::Float, {1, V});
    const std::string row = g.cast(l.joined({g.input("example", OnnxType::Float, {1, plan.example}), tokens}, 1), OnnxType::Int32);
    const std::string outline = l.sliced(encoder(l, row, all, half), 2 * plan.example, 2 * all, 2);
    // How the voice says it.
    Step s;
    s.x = g.input("x", OnnxType::Float, {1, kMels, L});
    s.given = l.joined({outline, g.input("voice", OnnxType::Float, {1, kMels, L}), g.input("known", OnnxType::Float, {1, kMels, L})}, 1);
    s.guidance = g.constant({1}, {plan.guidance});
    for (size_t k = 0; k < plan.steps.size(); ++k) {
        const double from = plan.steps[k], to = k + 1 < plan.steps.size() ? plan.steps[k + 1] : 1.0;
        std::vector<float> time;
        if (!timeVector(from, to, time, error)) return false;
        s.time = g.constant({1, time_}, std::move(time));
        s.length = g.constant({1}, {static_cast<float>(to - from)});
        s.mark = std::to_string(k) + ".";
        s.x = step(l, s, V, device, plan.example, false, nullptr);
    }
    g.output(s.x, "next", OnnxType::Float, {1, kMels, L});
    // The vocoder sees it after what came before.
    std::string made = l.mul(s.x, g.input("made", OnnxType::Float, {1, 1, L}));
    if (F > L) made = g.op("Pad", {made, g.ints({0, 0, F - L, 0, 0, 0})});
    const std::string mel = l.add(made, g.input("before", OnnxType::Float, {1, kMels, F}));
    const int64_t samples = static_cast<int64_t>(F) * kFrameSamples;
    g.output(vocoder(l, mel, g.input("noise", OnnxType::Float, {1, kNoiseBands, samples}), F, half), "audio", OnnxType::Float, {1, samples});
    return l.finish(out, error);
}

} // namespace echo::ai
