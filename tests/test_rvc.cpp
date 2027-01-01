// RVC voices: reading PyTorch checkpoints, the voice network and ContentVec
// built as ONNX graphs (checked against the official implementations' output
// on tiny random models, tests/data/rvc, made by tools/make_rvc_test_data.py),
// FAISS index retrieval, and the real-time pipeline.
#include "doctest/doctest.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "TestUtil.h"
#include "ai/ContentVec.h"
#include "ai/FaissIndex.h"
#include "ai/OnnxGraph.h"
#include "ai/OrtSession.h"
#include "ai/RvcModel.h"
#include "ai/RvcVoice.h"
#include "ai/TorchFile.h"
#include "audio/Download.h"
#include "core/Text.h"

using namespace echo;
using namespace echo::test;

namespace {
const float kPhase = 0.0f; // of the pitch where a block starts

std::wstring rvcData(const std::string& name) { return utf8ToWide(std::string(ECHO_TEST_DATA_DIR) + "/rvc/" + name); }

template <typename T>
std::vector<T> readBin(const std::string& name) {
    std::vector<T> v;
    FILE* f = _wfopen(rvcData(name).c_str(), L"rb");
    if (!f) return v;
    std::fseek(f, 0, SEEK_END);
    v.resize(static_cast<size_t>(std::ftell(f)) / sizeof(T));
    std::fseek(f, 0, SEEK_SET);
    const size_t got = std::fread(v.data(), sizeof(T), v.size(), f);
    std::fclose(f);
    v.resize(got);
    return v;
}

bool ortAvailable() {
    std::string err;
    if (ai::OrtRuntime::instance().ensureLoaded(&err)) return true;
    MESSAGE("SKIPPED: ONNX Runtime not installed next to the tests (" << err << ")");
    return false;
}

double maxAbsDiff(const std::vector<float>& a, const std::vector<float>& b) {
    double m = 0.0;
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) m = std::max(m, static_cast<double>(std::fabs(a[i] - b[i])));
    return a.size() == b.size() ? m : 1e9;
}

} // namespace

TEST_CASE("rvc: a PyTorch checkpoint is read without running anything in it") {
    ai::TorchCheckpoint ck;
    std::string err;
    REQUIRE_MESSAGE(ck.open(rvcData("tiny-voice/tiny.pth"), &err), err);
    const ai::PyRef root = ck.root();
    REQUIRE(root);
    CHECK(root->get("version")->s == "v2");
    CHECK(root->get("sr")->number() == 32000.0);
    const ai::PyRef config = root->get("config");
    REQUIRE(config);
    CHECK(config->items.size() == 18);
    CHECK(config->items[12]->items.size() == 4); // upsample rates
    const auto tensors = ai::TorchCheckpoint::tensors(root->get("weight"));
    CHECK(tensors.size() > 100);
    const auto it = tensors.find("enc_p.emb_phone.weight");
    REQUIRE(it != tensors.end());
    CHECK(it->second.dtype == "float16");
    CHECK(it->second.shape == std::vector<int64_t>{16, 128});
    std::vector<float> w;
    REQUIRE(ck.read(it->second, w, &err));
    CHECK(w.size() == 16u * 128u);
    CHECK(allFinite(w));
    // Not a checkpoint: a clear message.
    ai::TorchCheckpoint bad;
    CHECK_FALSE(bad.open(rvcData("cv_audio.bin"), &err));
    CHECK(err.find("Not a PyTorch checkpoint") != std::string::npos);
}

TEST_CASE("rvc: the voice network matches the official implementation") {
    if (!ortAvailable()) return;
    ai::RvcModel model;
    std::string err;
    REQUIRE_MESSAGE(model.load(rvcData("tiny-voice/tiny.pth"), &err), err);
    const ai::RvcInfo& i = model.info();
    CHECK(i.sampleRate == 32000);
    CHECK(i.hop == 320);
    CHECK(i.embDim == 128);
    const int T = 40;
    std::vector<uint8_t> onnx;
    REQUIRE_MESSAGE(model.buildGenerator(T, 0, onnx, &err), err);
    ai::OrtGraphSession s;
    REQUIRE_MESSAGE(s.create(onnx, false, 2, &err), err);
    const auto phone = readBin<float>("gen_phone.bin"), pitchf = readBin<float>("gen_pitchf.bin"), rnd = readBin<float>("gen_rnd.bin"),
               noise = readBin<float>("gen_noise.bin"), expected = readBin<float>("gen_audio.bin");
    const auto pitch = readBin<int64_t>("gen_pitch.bin");
    std::vector<std::vector<float>> out;
    REQUIRE_MESSAGE(s.run({{"phone", ai::OnnxType::Float, {1, T, 128}, phone.data()},
                           {"pitch", ai::OnnxType::Int64, {1, T}, pitch.data()},
                           {"pitchf", ai::OnnxType::Float, {1, T}, pitchf.data()},
                           {"rnd", ai::OnnxType::Float, {1, 16, T}, rnd.data()},
                           {"noise", ai::OnnxType::Float, {1, T * 320}, noise.data()},
                           {"phase", ai::OnnxType::Float, {1, 1, 1}, &kPhase}},
                          {"audio"}, out, &err),
                    err);
    double rmsRef = 0.0;
    for (float v : expected) rmsRef += v * v;
    rmsRef = std::sqrt(rmsRef / std::max<size_t>(1, expected.size()));
    const double err1 = maxAbsDiff(out[0], expected);
    MESSAGE("voice network: " << out[0].size() << " samples, max difference " << err1 << " (signal rms " << rmsRef << ")");
    CHECK(out[0].size() == expected.size());
    CHECK(rmsRef > 1e-3);
    CHECK(err1 < 1e-4);
}

TEST_CASE("rvc: making only the newest frames gives the same audio there as the whole block") {
    if (!ortAvailable()) return;
    ai::RvcModel model;
    std::string err;
    REQUIRE_MESSAGE(model.load(rvcData("tiny-voice/tiny.pth"), &err), err);
    const int T = 90, D = 30, hop = model.info().hop, inter = model.info().inter, dim = model.info().embDim;
    const int Tf = ai::RvcModel::flowFrames(T, D);
    CHECK(Tf == D + ai::RvcModel::kFlowReach);
    CHECK(ai::RvcModel::flowFrames(T, 0) == T);
    CHECK(ai::RvcModel::flowFrames(T, T - 10) == T);
    // A voice-like input: features that drift, a gliding pitch with a gap.
    std::mt19937 rng(7);
    std::normal_distribution<float> nd(0.0f, 1.0f);
    std::vector<float> phone(static_cast<size_t>(T) * dim), pitchf(T), rnd(static_cast<size_t>(inter) * T), noise(static_cast<size_t>(T) * hop);
    std::vector<int64_t> pitch(T);
    for (int t = 0; t < T; ++t) {
        for (int d = 0; d < dim; ++d) phone[static_cast<size_t>(t) * dim + d] = std::sin(0.07f * t * (d % 7 + 1) + d) + 0.3f * nd(rng);
        pitchf[t] = (t >= 40 && t < 46) ? 0.0f : 140.0f + 60.0f * std::sin(0.05f * t);
        pitch[t] = ai::rvcCoarsePitch(pitchf[t]);
    }
    for (float& v : rnd) v = nd(rng);
    for (float& v : noise) v = nd(rng);
    auto run = [&](int decode) {
        std::vector<uint8_t> onnx;
        REQUIRE_MESSAGE(model.buildGenerator(T, 0, onnx, &err, decode), err);
        ai::OrtGraphSession s;
        REQUIRE_MESSAGE(s.create(onnx, false, 2, &err), err);
        const int d = decode > 0 ? decode : T, tf = ai::RvcModel::flowFrames(T, d);
        // The newest frames of the latent noise and the newest samples of the source noise.
        std::vector<float> r(static_cast<size_t>(inter) * tf);
        for (int c = 0; c < inter; ++c)
            std::copy_n(&rnd[static_cast<size_t>(c) * T + (T - tf)], tf, &r[static_cast<size_t>(c) * tf]);
        const std::vector<float> nz(noise.end() - static_cast<long>(d) * hop, noise.end());
        std::vector<std::vector<float>> out;
        REQUIRE_MESSAGE(s.run({{"phone", ai::OnnxType::Float, {1, T, dim}, phone.data()},
                               {"pitch", ai::OnnxType::Int64, {1, T}, pitch.data()},
                               {"pitchf", ai::OnnxType::Float, {1, T}, pitchf.data()},
                               {"rnd", ai::OnnxType::Float, {1, inter, tf}, r.data()},
                               {"noise", ai::OnnxType::Float, {1, static_cast<int64_t>(nz.size())}, nz.data()},
                               {"phase", ai::OnnxType::Float, {1, 1, 1}, &kPhase}},
                              {"audio"}, out, &err),
                        err);
        return out[0];
    };
    const std::vector<float> whole = run(0), part = run(D);
    REQUIRE(whole.size() == static_cast<size_t>(T) * hop);
    REQUIRE(part.size() == static_cast<size_t>(D) * hop);
    // Frame by frame from the newest: equal except where the vocoder starts
    // (its first frames see silence before them instead of the voice).
    double rmsAll = 0.0;
    for (float v : whole) rmsAll += v * v;
    rmsAll = std::sqrt(rmsAll / whole.size());
    int firstEqual = D;
    for (int f = D - 1; f >= 0; --f) {
        double e = 0.0;
        for (int k = 0; k < hop; ++k) {
            const size_t i = static_cast<size_t>(f) * hop + k;
            e = std::max(e, static_cast<double>(std::fabs(part[i] - whole[whole.size() - part.size() + i])));
        }
        if (e > 1e-3 * rmsAll) break;
        firstEqual = f;
    }
    MESSAGE("newest " << D << " frames made alone: equal to the whole block from frame " << firstEqual << " on (signal rms " << rmsAll
                      << ")");
    CHECK(rmsAll > 1e-3);
    CHECK(firstEqual <= 6); // the vocoder's reach back: Echo makes 60 ms more than it plays
}

TEST_CASE("rvc: ContentVec matches the official implementation") {
    if (!ortAvailable()) return;
    ai::ContentVecModel cv;
    std::string err;
    REQUIRE_MESSAGE(cv.load(rvcData("contentvec-tiny.bin"), &err), err);
    CHECK(cv.dim() == 128);
    CHECK(cv.layers() == 2);
    const auto audio = readBin<float>("cv_audio.bin"), expected = readBin<float>("cv_feats.bin");
    const int n = static_cast<int>(audio.size());
    CHECK(ai::ContentVecModel::framesFor(n) == static_cast<int>(expected.size() / 128));
    std::vector<uint8_t> onnx;
    REQUIRE_MESSAGE(cv.buildGraph(n, 0, false, onnx, &err), err);
    ai::OrtGraphSession s;
    REQUIRE_MESSAGE(s.create(onnx, false, 2, &err), err);
    std::vector<std::vector<float>> out;
    REQUIRE_MESSAGE(s.run({{"audio", ai::OnnxType::Float, {1, n}, audio.data()}}, {"features"}, out, &err), err);
    const double d = maxAbsDiff(out[0], expected);
    MESSAGE("ContentVec: " << expected.size() / 128 << " frames, max difference " << d);
    CHECK(d < 1e-3);
}

TEST_CASE("rvc: on the graphics card (DirectML) the voice network and ContentVec give the same result") {
    if (!ortAvailable()) return;
    if (!ai::OrtRuntime::instance().hasGpu()) {
        MESSAGE("SKIPPED: this ONNX Runtime has no DirectML (the CPU build)");
        return;
    }
    std::string err;
    // The voice network.
    ai::RvcModel model;
    REQUIRE_MESSAGE(model.load(rvcData("tiny-voice/tiny.pth"), &err), err);
    const int T = 40;
    std::vector<uint8_t> onnx;
    REQUIRE_MESSAGE(model.buildGenerator(T, 0, onnx, &err), err);
    ai::OrtGraphSession s;
    REQUIRE_MESSAGE(s.create(onnx, true, 2, &err), err);
    MESSAGE("running on " << s.provider());
    CHECK(s.provider().rfind("DirectML", 0) == 0);
    const auto phone = readBin<float>("gen_phone.bin"), pitchf = readBin<float>("gen_pitchf.bin"), rnd = readBin<float>("gen_rnd.bin"),
               noise = readBin<float>("gen_noise.bin"), expected = readBin<float>("gen_audio.bin");
    const auto pitch = readBin<int64_t>("gen_pitch.bin");
    std::vector<std::vector<float>> out;
    REQUIRE_MESSAGE(s.run({{"phone", ai::OnnxType::Float, {1, T, 128}, phone.data()},
                           {"pitch", ai::OnnxType::Int64, {1, T}, pitch.data()},
                           {"pitchf", ai::OnnxType::Float, {1, T}, pitchf.data()},
                           {"rnd", ai::OnnxType::Float, {1, 16, T}, rnd.data()},
                           {"noise", ai::OnnxType::Float, {1, T * 320}, noise.data()},
                           {"phase", ai::OnnxType::Float, {1, 1, 1}, &kPhase}},
                          {"audio"}, out, &err),
                    err);
    const double d1 = maxAbsDiff(out[0], expected);
    MESSAGE("voice network on the graphics card: max difference " << d1);
    CHECK(d1 < 1e-3);
    // ContentVec.
    ai::ContentVecModel cv;
    REQUIRE_MESSAGE(cv.load(rvcData("contentvec-tiny.bin"), &err), err);
    const auto audio = readBin<float>("cv_audio.bin"), feats = readBin<float>("cv_feats.bin");
    const int n = static_cast<int>(audio.size());
    std::vector<uint8_t> cvOnnx;
    REQUIRE_MESSAGE(cv.buildGraph(n, 0, false, cvOnnx, &err), err);
    ai::OrtGraphSession c;
    REQUIRE_MESSAGE(c.create(cvOnnx, true, 2, &err), err);
    REQUIRE_MESSAGE(c.run({{"audio", ai::OnnxType::Float, {1, n}, audio.data()}}, {"features"}, out, &err), err);
    const double d2 = maxAbsDiff(out[0], feats);
    MESSAGE("ContentVec on the graphics card: max difference " << d2);
    CHECK(d2 < 1e-2);
    // Both in half precision, as Echo runs them on cards that can.
    if (!ai::OrtRuntime::instance().gpuRunsHalf()) {
        MESSAGE("SKIPPED: this graphics card has no half precision of its own");
        return;
    }
    REQUIRE_MESSAGE(model.buildGenerator(T, 0, onnx, &err, 0, true), err);
    REQUIRE_MESSAGE(s.create(onnx, true, 2, &err), err);
    CHECK(s.onGpu());
    REQUIRE_MESSAGE(s.run({{"phone", ai::OnnxType::Float, {1, T, 128}, phone.data()},
                           {"pitch", ai::OnnxType::Int64, {1, T}, pitch.data()},
                           {"pitchf", ai::OnnxType::Float, {1, T}, pitchf.data()},
                           {"rnd", ai::OnnxType::Float, {1, 16, T}, rnd.data()},
                           {"noise", ai::OnnxType::Float, {1, T * 320}, noise.data()},
                           {"phase", ai::OnnxType::Float, {1, 1, 1}, &kPhase}},
                          {"audio"}, out, &err),
                    err);
    const double h1 = maxAbsDiff(out[0], expected);
    REQUIRE_MESSAGE(cv.buildGraph(n, 0, false, cvOnnx, &err, true), err);
    REQUIRE_MESSAGE(c.create(cvOnnx, true, 2, &err), err);
    REQUIRE_MESSAGE(c.run({{"audio", ai::OnnxType::Float, {1, n}, audio.data()}}, {"features"}, out, &err), err);
    const double h2 = maxAbsDiff(out[0], feats);
    MESSAGE("in half precision: voice network " << h1 << ", ContentVec " << h2);
    CHECK(h1 < 2e-2);
    CHECK(h2 < 5e-2);
}

TEST_CASE("rvc: weights: half precision, both ways of writing the model, tensors stored out of order") {
    // Every half-precision number survives a round trip.
    for (uint32_t h = 0; h < 65536; ++h) {
        const float f = ai::halfToFloat(static_cast<uint16_t>(h));
        if (std::isnan(f)) continue;
        REQUIRE(ai::floatToHalf(f) == h);
    }
    // Rounded to the nearest (to even in the middle), the same one by one, in
    // bulk, and on processors without the instruction for it.
    CHECK(ai::floatToHalf(1.0f + 1.0f / 2048.0f) == 0x3C00);
    CHECK(ai::floatToHalf(1.0f + 3.0f / 2048.0f) == 0x3C02);
    CHECK(ai::floatToHalf(65519.0f) == 0x7BFF);
    CHECK(ai::floatToHalf(65520.0f) == 0x7C00);
    std::mt19937 rng(3);
    std::vector<float> x(4099);
    for (float& v : x) v = std::ldexp(static_cast<float>(rng()) / 4.0e9f - 0.5f, static_cast<int>(rng() % 48) - 30);
    std::vector<uint16_t> bulk(x.size()), basic(x.size());
    ai::floatToHalf(x.data(), bulk.data(), x.size());
    pretendBasicCpu(true);
    ai::floatToHalf(x.data(), basic.data(), x.size());
    pretendBasicCpu(false);
    CHECK(bulk == basic);
    for (size_t k = 0; k < x.size(); ++k) REQUIRE(bulk[k] == ai::floatToHalf(x[k]));

    // finish() writes what serialize() writes.
    ai::OnnxGraph g;
    g.input("x", ai::OnnxType::Float, {1, 4});
    g.output(g.op("Add", {g.op("Mul", {"x", g.scalar(2.0f)}), g.constant({1, 4}, {1.0f, 2.0f, 3.0f, 4.0f})}), "y", ai::OnnxType::Float, {1, 4});
    const std::vector<uint8_t> kept = g.serialize();
    CHECK(g.serialize() == kept);
    CHECK(g.finish() == kept);
    // Weights that are only asked for then, by several threads: the same file.
    // (More than 16 MB, or one thread does it.)
    const auto many = [&](bool later, bool half, int wrong = -1) {
        ai::OnnxGraph m;
        std::string y = m.input("x", half ? ai::OnnxType::Float16 : ai::OnnxType::Float, {1, 1000});
        m.useHalf(half);
        for (int k = 0; k < 18; ++k) {
            const int64_t rows = k % 2 ? 1000 : 1;
            const auto values = [k, rows, wrong] {
                std::vector<float> v(static_cast<size_t>(rows * 1000 - (k == wrong)));
                for (size_t i = 0; i < v.size(); ++i) v[i] = std::sin(static_cast<float>(i % 977) + static_cast<float>(k));
                return v;
            };
            y = m.op("Add", {y, later ? m.constantLater({rows, 1000}, values) : m.constant({rows, 1000}, values())});
        }
        m.output(y, "y", half ? ai::OnnxType::Float16 : ai::OnnxType::Float, {1000, 1000});
        return m.finish();
    };
    for (const bool half : {false, true}) {
        const std::vector<uint8_t> file = many(false, half);
        CHECK(file.size() > (half ? 18u : 36u) * 1000000u);
        CHECK(many(true, half) == file);
    }
    CHECK(many(true, false, 5).empty()); // one gives too few

    // Reading a tensor straight from the file or value by value: the same.
    ai::TorchCheckpoint ck;
    std::string err;
    REQUIRE_MESSAGE(ck.open(rvcData("tiny-voice/tiny.pth"), &err), err);
    ai::TensorRef t = ai::TorchCheckpoint::tensors(ck.root()->get("weight")).at("enc_p.emb_phone.weight");
    std::vector<float> plain, swapped;
    REQUIRE(ck.read(t, plain, &err));
    std::swap(t.shape[0], t.shape[1]); // the same storage read as its transpose
    std::swap(t.strides[0], t.strides[1]);
    REQUIRE(ck.read(t, swapped, &err));
    CHECK(ai::transposed(plain, 16, 128) == swapped);
    t.offset = 16 * 128; // past the end
    CHECK_FALSE(ck.read(t, swapped, &err));
    std::swap(t.shape[0], t.shape[1]);
    std::swap(t.strides[0], t.strides[1]);
    CHECK_FALSE(ck.read(t, plain, &err));
}

TEST_CASE("rvc: an odd upsampling rate built in 2-D (for DirectML) equals the 1-D transposed convolution") {
    if (!ortAvailable()) return;
    // Rate 3, kernel 7: the 1-D form with output padding vs the 2-D form the
    // voice network uses for odd rates.
    const int cin = 4, cout = 3, L = 25, k = 7, u = 3, pad = u / 2 + u % 2;
    std::vector<float> w(static_cast<size_t>(cin * cout * k)), b(cout), x(static_cast<size_t>(cin * L));
    for (size_t i = 0; i < w.size(); ++i) w[i] = std::sin(0.37f * static_cast<float>(i));
    for (size_t i = 0; i < b.size(); ++i) b[i] = 0.1f * static_cast<float>(i);
    for (size_t i = 0; i < x.size(); ++i) x[i] = std::cos(0.11f * static_cast<float>(i));
    const int outLen = (L - 1) * u - 2 * pad + k + 1;
    auto run = [&](bool twoD) {
        ai::OnnxGraph g;
        g.input("x", ai::OnnxType::Float, {1, cin, L});
        std::string y;
        if (!twoD) {
            y = g.op("ConvTranspose", {"x", g.constant({cin, cout, k}, w), g.constant({cout}, b)},
                     {ai::attrInts("kernel_shape", {k}), ai::attrInts("strides", {u}), ai::attrInts("pads", {pad, pad}),
                      ai::attrInts("output_padding", {1})});
        } else {
            const std::string y2 = g.op("ConvTranspose", {g.op("Unsqueeze", {"x", g.ints({2})}), g.constant({cin, cout, 1, k}, w),
                                                          g.constant({cout}, b)},
                                        {ai::attrInts("kernel_shape", {1, k}), ai::attrInts("strides", {1, u}),
                                         ai::attrInts("pads", {0, pad, 0, pad}), ai::attrInts("output_padding", {0, 1})});
            y = g.op("Squeeze", {y2, g.ints({2})});
        }
        g.output(y, "y", ai::OnnxType::Float, {1, cout, outLen});
        ai::OrtGraphSession s;
        std::string err;
        std::vector<std::vector<float>> out;
        REQUIRE_MESSAGE(s.create(g.serialize(), false, 1, &err), err);
        REQUIRE_MESSAGE(s.run({{"x", ai::OnnxType::Float, {1, cin, L}, x.data()}}, {"y"}, out, &err), err);
        return out[0];
    };
    const std::vector<float> a = run(false), c = run(true);
    CHECK(a.size() == static_cast<size_t>(cout * outLen));
    CHECK(maxAbsDiff(a, c) < 1e-6);
}

TEST_CASE("rvc: index retrieval finds the voice's nearest features like RVC does") {
    ai::FaissIndex idx;
    std::string err;
    REQUIRE_MESSAGE(idx.load(rvcData("tiny-voice/tiny.index"), &err), err);
    CHECK(idx.dim() == 128);
    CHECK(idx.size() == 100);
    const auto q = readBin<float>("index_queries.bin"), expected = readBin<float>("index_expected.bin");
    std::vector<float> out(128);
    for (int k = 0; k < 2; ++k) {
        idx.retrieve(&q[static_cast<size_t>(k) * 128], 8, out.data());
        const std::vector<float> e(expected.begin() + k * 128, expected.begin() + (k + 1) * 128);
        CHECK(maxAbsDiff(out, e) < 1e-4);
    }
    // Both queries at once: the same.
    std::vector<float> both(2 * 128);
    idx.retrieveMany(q.data(), 2, 8, both.data());
    CHECK(maxAbsDiff(both, std::vector<float>(expected.begin(), expected.begin() + 2 * 128)) < 1e-4);
    // Not an index: refused with a message.
    ai::FaissIndex bad;
    CHECK_FALSE(bad.load(rvcData("cv_audio.bin"), &err));
    CHECK_FALSE(err.empty());
}

TEST_CASE("rvc: coarse pitch follows RVC's mel scale") {
    CHECK(ai::rvcCoarsePitch(0.0f) == 1);
    CHECK(ai::rvcCoarsePitch(50.0f) == 1);
    CHECK(ai::rvcCoarsePitch(1100.0f) == 255);
    CHECK(ai::rvcCoarsePitch(5000.0f) == 255);
    const int64_t mid = ai::rvcCoarsePitch(200.0f);
    CHECK(mid > 40);
    CHECK(mid < 120);
    CHECK(ai::rvcCoarsePitch(220.0f) > mid);
}

TEST_CASE("rvc: voice folders: an RVC voice is found, a folder without one says what to do") {
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(rvcData("tiny-voice"), m));
    CHECK(m.kind == "rvc");
    CHECK(m.valid);
    CHECK(m.name == "Tiny test voice");
    CHECK(m.sampleRate == 32000);
    CHECK_FALSE(m.indexPath.empty());
    CHECK(m.description.find("with index") != std::string::npos);
    // An empty folder.
    const std::filesystem::path empty = std::filesystem::temp_directory_path() / "echo-test-empty-voice";
    std::error_code ec;
    std::filesystem::create_directories(empty, ec);
    ai::ModelManifest none;
    CHECK_FALSE(ai::loadManifest(empty.wstring(), none));
    CHECK(none.error.find(".pth") != std::string::npos);
    std::filesystem::remove_all(empty, ec);
}

TEST_CASE("rvc: voices are found in subfolders, several to a folder and loose; training files are skipped") {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "echo-test-voices";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path voice = rvcData("tiny-voice/tiny.pth"), index = rvcData("tiny-voice/tiny.index"), junk = rvcData("cv_audio.bin");
    auto put = [&](const fs::path& from, const fs::path& to) {
        fs::create_directories(to.parent_path(), ec);
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        REQUIRE_FALSE(ec);
    };
    // RVC's own layout: the voice in weights\, its index next to the training
    // checkpoints in logs\<name>\.
    put(voice, root / "Classic" / "weights" / "Tiny_e300_s1200.pth");
    put(junk, root / "Classic" / "logs" / "Tiny" / "G_2333.pth");
    put(junk, root / "Classic" / "logs" / "Tiny" / "D_2333.pth");
    put(index, root / "Classic" / "logs" / "Tiny" / "trained_IVF4_Flat_nprobe_1_Tiny_v2.index");
    put(index, root / "Classic" / "logs" / "Tiny" / "added_IVF4_Flat_nprobe_1_Tiny_v2.index");
    // Two voices in one folder, one of them with an index.
    put(voice, root / "Pack" / "a" / "alpha.pth");
    put(index, root / "Pack" / "a" / "alpha.index");
    put(voice, root / "Pack" / "b" / "beta.pth");
    // Straight into the voices folder.
    put(voice, root / "loose.pth");
    put(index, root / "added_loose.index");
    // Nothing playable.
    put(junk, root / "Junk" / "D_1.pth");

    const std::vector<ai::ModelManifest> all = ai::scanModels(root.wstring());
    auto byId = [&](const std::string& id) -> const ai::ModelManifest* {
        for (const auto& m : all)
            if (m.id == id) return &m;
        return nullptr;
    };
    CHECK(all.size() == 5);
    const ai::ModelManifest* classic = byId("Classic");
    REQUIRE(classic);
    CHECK(classic->valid);
    CHECK(fs::path(classic->pthPath).filename() == "Tiny_e300_s1200.pth");
    CHECK(fs::path(classic->indexPath).filename() == "added_IVF4_Flat_nprobe_1_Tiny_v2.index");
    CHECK(classic->name == "Tiny test voice");
    const ai::ModelManifest* alpha = byId("Pack/alpha");
    const ai::ModelManifest* beta = byId("Pack/beta");
    REQUIRE(alpha);
    REQUIRE(beta);
    CHECK(alpha->valid);
    CHECK(fs::path(alpha->indexPath).filename() == "alpha.index");
    CHECK(beta->valid);
    CHECK(beta->indexPath.empty()); // alpha's index is not beta's
    CHECK(alpha->name == "Tiny test voice (alpha)");
    CHECK(beta->name == "Tiny test voice (beta)");
    const ai::ModelManifest* loose = byId("loose.pth");
    REQUIRE(loose);
    CHECK(loose->valid);
    CHECK(fs::path(loose->indexPath).filename() == "added_loose.index");
    const ai::ModelManifest* bad = byId("Junk");
    REQUIRE(bad);
    CHECK_FALSE(bad->valid);
    CHECK(bad->error.find("No playable voice") != std::string::npos);
    fs::remove_all(root, ec);
}

TEST_CASE("rvc: the real-time pipeline converts blocks of voice") {
    if (!ortAvailable()) return;
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(rvcData("tiny-voice"), m));
    ai::RvcVoice voice;
    std::string err;
    const int block = 32000 * 650 / 1000; // 400 ms context + 250 ms
    REQUIRE_MESSAGE(voice.load(m, false, block, &err, rvcData("contentvec-tiny.bin")), err);
    CHECK(voice.hasIndex());
    // A voiced sound at 150 Hz.
    std::vector<float> in(static_cast<size_t>(block));
    for (size_t i = 0; i < in.size(); ++i)
        in[i] = 0.2f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 150.0 * i / 32000.0) +
                                          0.5 * std::sin(2.0 * 3.14159265358979 * 300.0 * i / 32000.0));
    std::vector<float> out;
    voice.setIndexRate(0.5f);
    REQUIRE_MESSAGE(voice.run(in.data(), block, 0.0f, out, &err), err);
    CHECK(out.size() == in.size());
    CHECK(allFinite(out));
    CHECK(rms(out, 0, out.size()) > 1e-4f);
    // A block one sample short (the resampler varies) works too.
    REQUIRE(voice.run(in.data(), block - 1, 12.0f, out, &err));
    CHECK(out.size() == in.size() - 1);
    // The pitch tracker finds 150 Hz.
    std::vector<float> x16(8000), f0;
    for (size_t i = 0; i < x16.size(); ++i) x16[i] = 0.3f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 150.0 * i / 16000.0));
    ai::RvcVoice::trackPitch(x16, 50, f0);
    CHECK(f0[30] == doctest::Approx(150.0).epsilon(0.02));
    // Tracking only the end (the frames before kept) gives the same pitch.
    std::vector<float> glide(16000), all, end;
    double ph = 0.0;
    for (size_t i = 0; i < glide.size(); ++i) {
        ph += 2.0 * 3.14159265358979 * (120.0 + 120.0 * i / 16000.0) / 16000.0;
        glide[i] = 0.3f * static_cast<float>(std::sin(ph) + 0.4 * std::sin(2.0 * ph));
    }
    ai::RvcVoice::trackPitch(glide, 100, all);
    end = all;
    std::fill(end.begin() + 80, end.end(), -1.0f);
    ai::RvcVoice::trackPitch(glide, 100, end, 80);
    CHECK(maxAbsDiff(end, all) < 0.5);
    CHECK(all[90] > all[20]); // it glides up
}

TEST_CASE("rvc: the index pulls less on sounds without a pitch, so consonants stay clear") {
    if (!ortAvailable()) return;
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(rvcData("tiny-voice"), m));
    const int block = 32000 * 400 / 1000;
    ai::RvcVoice voice;
    std::string err;
    REQUIRE_MESSAGE(voice.load(m, false, block, &err, rvcData("contentvec-tiny.bin")), err);
    REQUIRE(voice.hasIndex());
    const auto run = [&](const std::vector<float>& in, float rate, float unvoicedPull) {
        std::vector<float> out;
        voice.seed(7);
        voice.setIndexRate(rate);
        voice.setUnvoicedPull(unvoicedPull);
        REQUIRE_MESSAGE(voice.run(in.data(), block, 0.0f, out, &err), err);
        return out;
    };
    std::vector<float> hiss(static_cast<size_t>(block)), tone(static_cast<size_t>(block));
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> noise(-0.2f, 0.2f);
    for (size_t i = 0; i < hiss.size(); ++i) {
        hiss[i] = noise(rng);
        tone[i] = 0.2f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * 150.0 * i / 32000.0) + 0.5 * std::sin(2.0 * 3.14159265358979 * 300.0 * i / 32000.0));
    }
    // On a hiss, a quarter of the pull is the same as a quarter of the index.
    CHECK(maxAbsDiff(run(hiss, 1.0f, 0.25f), run(hiss, 0.25f, 1.0f)) < 1e-6);
    CHECK(maxAbsDiff(run(hiss, 1.0f, 0.25f), run(hiss, 1.0f, 1.0f)) > 1e-4);
    // On a voiced sound the index pulls in full.
    CHECK(maxAbsDiff(run(tone, 1.0f, 0.25f), run(tone, 0.25f, 1.0f)) > 1e-4);
}

TEST_CASE("rvc: blocks that move on fit together, however far each one moves") {
    if (!ortAvailable()) return;
    ai::ModelManifest m;
    REQUIRE(ai::loadManifest(rvcData("tiny-voice"), m));
    const int ms = 32, block = 800 * ms, step = 150 * ms, made = 300 * ms; // 800 ms blocks, the newest 300 ms made
    std::vector<float> speech(static_cast<size_t>(block + step));
    double ph = 0.0;
    for (size_t i = 0; i < speech.size(); ++i) {
        ph += 2.0 * 3.14159265358979 * (130.0 + 40.0 * std::sin(i / 6000.0)) / 32000.0;
        speech[i] = 0.2f * static_cast<float>(std::sin(ph) + 0.5 * std::sin(2.0 * ph) + 0.25 * std::sin(3.0 * ph));
    }
    ai::RvcVoice voices[3];
    std::string err;
    std::vector<float> out, second[3];
    for (int k = 0; k < 3; ++k) {
        ai::RvcVoice& v = voices[k];
        REQUIRE_MESSAGE(v.load(m, false, block, &err, rvcData("contentvec-tiny.bin"), made), err);
        CHECK(v.decodedSamples() == made);
        v.seed(5);
        REQUIRE(v.run(speech.data(), block, 3.0f, out, &err));
        if (k == 0) v.setAdvance(step); // moves on at once
        if (k == 1) {                   // in two steps
            v.setAdvance(100 * ms);
            REQUIRE(v.run(speech.data() + 100 * ms, block, 3.0f, out, &err));
            v.setAdvance(step - 100 * ms);
        } // the third one starts afresh
        REQUIRE(v.run(speech.data() + step, block, 3.0f, second[k], &err));
        CHECK(rms(second[k], static_cast<size_t>(block - made), second[k].size()) > 1e-3f);
        // The context before what is made stays silent.
        CHECK(rms(second[k], 0, static_cast<size_t>(block - made)) == 0.0f);
    }
    // The pitch, its phase and the noise belong to their moment: it doesn't
    // matter how the voice got there. (Afresh, the noise is another.)
    CHECK(maxAbsDiff(second[0], second[1]) < 1e-4);
    CHECK(maxAbsDiff(second[0], second[2]) > 1e-3);
}

TEST_CASE("rvc: the pitch carries on where the last block left it") {
    if (!ortAvailable()) return;
    ai::RvcModel model;
    std::string err;
    REQUIRE_MESSAGE(model.load(rvcData("tiny-voice/tiny.pth"), &err), err);
    const int T = 40, hop = 320, later = 7;
    std::vector<uint8_t> onnx;
    REQUIRE_MESSAGE(model.buildGenerator(T, 0, onnx, &err), err);
    ai::OrtGraphSession s;
    REQUIRE_MESSAGE(s.create(onnx, false, 2, &err), err);
    // The same sound all the time: only the phase of the pitch moves on.
    const float hz = 173.0f;
    std::vector<float> phone(static_cast<size_t>(T) * 128), pitchf(static_cast<size_t>(T), hz), rnd(static_cast<size_t>(T) * 16), noise(static_cast<size_t>(T) * hop);
    for (size_t i = 0; i < phone.size(); ++i) phone[i] = static_cast<float>(std::sin(0.7 * static_cast<double>(i % 128)));
    const std::vector<int64_t> pitch(static_cast<size_t>(T), ai::rvcCoarsePitch(hz));
    const auto run = [&](float phase) {
        std::vector<std::vector<float>> out;
        REQUIRE_MESSAGE(s.run({{"phone", ai::OnnxType::Float, {1, T, 128}, phone.data()},
                               {"pitch", ai::OnnxType::Int64, {1, T}, pitch.data()},
                               {"pitchf", ai::OnnxType::Float, {1, T}, pitchf.data()},
                               {"rnd", ai::OnnxType::Float, {1, 16, T}, rnd.data()},
                               {"noise", ai::OnnxType::Float, {1, T * hop}, noise.data()},
                               {"phase", ai::OnnxType::Float, {1, 1, 1}, &phase}},
                              {"audio"}, out, &err),
                        err);
        return out[0];
    };
    const float moved = static_cast<float>(std::fmod(static_cast<double>(hz) * later * hop / 32000.0, 1.0));
    const std::vector<float> a = run(0.0f), b = run(moved), c = run(0.0f);
    // (The middle: at the ends a block sounds different.)
    double same = 0.0, wrong = 0.0;
    for (size_t i = 14 * hop; i < 24 * hop; ++i) {
        same = std::max(same, std::fabs(static_cast<double>(a[i + later * hop]) - b[i]));
        wrong = std::max(wrong, std::fabs(static_cast<double>(a[i + later * hop]) - c[i]));
    }
    MESSAGE("carried on: " << same << " off, not carried on: " << wrong);
    CHECK(same < 0.05 * wrong);
}

TEST_CASE("rvc: ContentVec is found where Echo keeps it, and checked by its SHA-256") {
    CHECK(ai::contentVecPath().find(L"\\ai\\contentvec.bin") != std::wstring::npos);
    CHECK(std::string(ai::kContentVecUrl).rfind("https://huggingface.co/IAHispano/Applio/", 0) == 0);
    // SHA-256 of a known file ("abc" -> the standard test vector).
    const std::filesystem::path f = std::filesystem::temp_directory_path() / "echo-test-sha.txt";
    FILE* fp = _wfopen(f.wstring().c_str(), L"wb");
    REQUIRE(fp);
    std::fwrite("abc", 1, 3, fp);
    std::fclose(fp);
    CHECK(win::sha256File(f.wstring()) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    std::error_code ec;
    std::filesystem::remove(f, ec);
}
