// The networks of the realistic Girl Voice (ai/ChatterboxModel.cpp) against
// the published program, on a tiny model with made-up weights
// (TinyChatterbox.h), and running live (ai/ChatterboxVoice.cpp); the files it
// is read from, what it hears and how loud it speaks.
#include "doctest/doctest.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <vector>

#include "MemoryInUse.h"
#include "TestUtil.h"
#include "TinyChatterbox.h"
#include "ai/ChatterboxModel.h"
#include "ai/ChatterboxVoice.h"
#include "ai/LoudnessMatch.h"
#include "ai/OrtSession.h"
#include "ai/SafeTensors.h"
#include "ai/SpeechMel.h"

using namespace echo;
using namespace echo::test;
using ai::ChatterboxModel;
using ai::ChatterboxVoice;
using ai::OnnxType;
using For = ChatterboxModel::For;

namespace {

bool ortThere() {
    std::string err;
    if (ai::OrtRuntime::instance().ensureLoaded(&err)) return true;
    MESSAGE("SKIPPED: ONNX Runtime not installed next to the tests (" << err << ")");
    return false;
}

// What the published program makes of it.
std::vector<float> expected(const std::string& name) {
    ai::SafeTensors f;
    std::string err;
    std::vector<float> v;
    REQUIRE_MESSAGE(f.open(chatterboxData("expected.safetensors"), &err), err);
    REQUIRE_MESSAGE(f.read(name, v, &err), err);
    return v;
}

double apart(const std::vector<float>& a, const std::vector<float>& b) {
    double most = 0.0;
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) most = std::max(most, std::fabs(static_cast<double>(a[i]) - b[i]));
    return a.size() == b.size() ? most : 1e9;
}
// How far off `a` is, against how large `b` is.
double off(const std::vector<float>& a, const std::vector<float>& b) {
    std::vector<float> d(a.size());
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) d[i] = a[i] - b[i];
    return a.size() == b.size() ? rms(d) / rms(b) : 1e9;
}

// Rows x columns: `n` columns from `at` on.
std::vector<float> columns(const std::vector<float>& v, int rows, int at, int n) {
    const size_t width = v.size() / static_cast<size_t>(rows);
    std::vector<float> out;
    for (int r = 0; r < rows; ++r) out.insert(out.end(), v.begin() + static_cast<long>(r * width) + at, v.begin() + static_cast<long>(r * width) + at + n);
    return out;
}

// The sound the published program's tokenizer was given.
std::vector<float> testSound() {
    const size_t n = 30 * 640;
    std::vector<float> x(n);
    const std::vector<float> noise = madeOf("audio", n);
    for (size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / 16000.0;
        x[i] = static_cast<float>(0.2 * std::sin(2.0 * kPiD * (150.0 * t + 60.0 * t * t)) * (1.0 + std::sin(2.0 * kPiD * 3.0 * t))) + 0.02f * noise[i];
    }
    return x;
}

} // namespace

// ------------------------------------------------------------------ the files

TEST_CASE("safetensors: numbers of every kind, notes, and nothing but numbers") {
    const auto raw = [](const std::string& name, const std::string& type, std::vector<int64_t> shape, std::vector<uint8_t> bytes) {
        return Tensor{name, type, std::move(shape), std::move(bytes)};
    };
    const std::wstring path = tempFile(L"kinds.safetensors");
    writeFile(path, safeTensors({Tensor::floats("whole", {2, 2}, {1.5f, -2.0f, 0.25f, 1e-3f}),
                                 raw("half", "F16", {3}, {0x00, 0x3C, 0x00, 0xC0, 0x01, 0x00}),
                                 raw("brain", "BF16", {2}, {0x80, 0x3F, 0x20, 0xC1}),
                                 raw("long", "I64", {1}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}),
                                 raw("int", "I32", {2}, {5, 0, 0, 0, 0, 1, 0, 0}), raw("byte", "U8", {3}, {0, 7, 255}), Tensor::floats("none", {0, 4}, {}),
                                 raw("odd", "C64", {1}, {0, 0, 0, 0, 0, 0, 0, 0})},
                                {{"mia", "Mia"}}));
    ai::SafeTensors f;
    std::string err;
    REQUIRE_MESSAGE(f.open(path, &err), err);
    CHECK(f.entries().size() == 8);
    CHECK(f.note("mia") == "Mia");
    CHECK(f.note("chloe").empty());
    REQUIRE(f.find("whole"));
    CHECK(f.find("whole")->shape == std::vector<int64_t>{2, 2});
    std::vector<float> v;
    const auto values = [&](const char* name) {
        REQUIRE_MESSAGE(f.read(name, v, &err), err);
        return v;
    };
    CHECK(values("whole") == std::vector<float>{1.5f, -2.0f, 0.25f, 1e-3f});
    CHECK(values("half")[0] == 1.0f);
    CHECK(values("half")[1] == -2.0f);
    CHECK(values("half")[2] == doctest::Approx(5.9604645e-8));
    CHECK(values("brain") == std::vector<float>{1.0f, -10.0f});
    CHECK(values("long") == std::vector<float>{-1.0f});
    CHECK(values("int") == std::vector<float>{5.0f, 256.0f});
    CHECK(values("byte") == std::vector<float>{0.0f, 7.0f, 255.0f});
    CHECK(values("none").empty());
    CHECK_FALSE(f.read("odd", v, &err));
    CHECK(err.find("unknown number type") != std::string::npos);
    CHECK_FALSE(f.read("absent", v, &err));
    CHECK(err.find("'absent' is missing") != std::string::npos);
}

TEST_CASE("safetensors: damaged files are refused, not trusted") {
    const std::string good = safeTensors({Tensor::floats("a", {4}, {1, 2, 3, 4})});
    const std::wstring path = tempFile(L"damaged.safetensors");
    ai::SafeTensors f;
    std::string err;
    const auto refused = [&](const std::string& bytes) {
        writeFile(path, bytes);
        err.clear();
        return !f.open(path, &err) && !err.empty() && f.entries().empty();
    };
    writeFile(path, good);
    CHECK(f.open(path, &err));
    CHECK(refused(""));
    CHECK(refused(good.substr(0, 7)));
    CHECK(refused(good.substr(0, 30)));              // the table of contents is cut off
    CHECK(refused(good.substr(0, good.size() - 1))); // so are the numbers
    CHECK(refused("PK\x03\x04" + good.substr(4)));
    std::string text = good;
    text[8] = '[';
    CHECK(refused(text)); // not a table of contents
    const auto with = [&](const std::string& was, const std::string& now) {
        std::string s = good;
        const size_t at = s.find(was);
        REQUIRE(at != std::string::npos);
        REQUIRE(was.size() == now.size());
        return s.replace(at, was.size(), now);
    };
    CHECK(refused(with("[0,16]", "[0,99]"))); // beyond the end
    CHECK(refused(with("[0,16]", "[8,16]"))); // too few numbers
    CHECK(refused(with("[4]", "[5]")));
    CHECK(refused(with("[4]", "-4 ")));
    CHECK(refused(with("\"shape\"", "\"shapo\"")));
    // A size that would overflow.
    CHECK(refused(safeTensors({Tensor{"a", "F32", {int64_t{1} << 62, 8}, std::vector<uint8_t>(16)}})));
    CHECK_FALSE(f.open(tempFile(L"not-there.safetensors"), &err));
    // Every single byte of it damaged: refused or read, never worse.
    int read = 0;
    for (size_t k = 0; k < good.size() - 16; ++k) {
        std::string s = good;
        s[k] = static_cast<char>(s[k] ^ 0x15);
        writeFile(path, s);
        std::vector<float> v;
        if (!f.open(path, &err) || !f.read("a", v, &err)) continue;
        ++read;
        CHECK(v.size() == 4);
    }
    CHECK(read < static_cast<int>(good.size()) / 4);
    f.close();
    std::filesystem::remove(path);
}

// --------------------------------------------------------------- what it hears

TEST_CASE("speech mel: as the recognizers' own, and the same piece by piece") {
    const std::vector<float> x = testSound();
    ai::SpeechMel all;
    all.prepare(120);
    all.set(x.data());
    std::vector<float> mel;
    all.get(mel);
    CHECK(apart(mel, expected("heard")) < 2e-4);
    // Moving on: only the first two frames know more (what came before them).
    ai::SpeechMel moving;
    moving.prepare(60);
    moving.set(x.data());
    moving.push(&x[60 * 160], 7 * 160);
    moving.push(&x[67 * 160], 13 * 160);
    ai::SpeechMel fresh;
    fresh.prepare(60);
    fresh.set(&x[20 * 160]);
    std::vector<float> a, b;
    moving.get(a);
    fresh.get(b);
    CHECK(apart(columns(a, 128, 2, 58), columns(b, 128, 2, 58)) < 1e-5);
    // The end was something else after all.
    std::vector<float> other(x.begin() + 20 * 160, x.begin() + 80 * 160);
    for (size_t i = other.size() - 9 * 160; i < other.size(); ++i) other[i] = 0.01f * x[i];
    moving.replaceEnd(&other[other.size() - 9 * 160], 9 * 160);
    fresh.set(other.data());
    moving.get(a);
    fresh.get(b);
    CHECK(apart(columns(a, 128, 2, 58), columns(b, 128, 2, 58)) < 1e-5);
}

// ---------------------------------------------------------------- the networks

TEST_CASE("chatterbox: the networks match the published program") {
    if (!ortThere()) return;
    ChatterboxModel model, distilled;
    std::string err;
    REQUIRE_MESSAGE(model.open(tinyChatterbox(), &err), err);
    REQUIRE_MESSAGE(distilled.open(tinyChatterbox(true), &err), err);
    CHECK(model.tokens() == 27);
    CHECK(model.printSize() == 16);
    CHECK_FALSE(model.distilled());
    CHECK(distilled.distilled());

    std::vector<float> voice, time, times;
    REQUIRE_MESSAGE(model.voiceVector(madeOf("print", 16), voice, &err), err);
    CHECK(apart(voice, expected("voice")) < 1e-5);
    REQUIRE_MESSAGE(model.timeVector(0.3, 0.8, time, &err), err);
    CHECK(apart(time, expected("time")) < 1e-5);
    REQUIRE_MESSAGE(distilled.timeVector(0.3, 0.8, times, &err), err);
    CHECK(apart(time, times) > 1e-2); // (that one also tells where the step ends)

    const std::vector<float> heard = expected("heard"), tokens = expected("tokens"), outline = expected("outline");
    std::vector<int64_t> given;
    for (float v : madeOf("given tokens", 20)) given.push_back(static_cast<int64_t>(static_cast<float>(v * 13.5f + 13.5f)));
    std::vector<float> noise = madeOf("noise", 80 * 40), known = madeOf("known", 80 * 40), told = outline;
    for (float& v : noise) v *= 2.0f;
    for (int b = 0; b < 80; ++b) told.insert(told.end(), 40, expected("voice")[static_cast<size_t>(b)]);
    for (int b = 0; b < 80; ++b) std::fill_n(&known[static_cast<size_t>(b) * 40 + 32], 8, 0.0f);
    told.insert(told.end(), known.begin(), known.end());
    std::vector<float> mel = madeOf("mel", 80 * 8);
    for (float& v : mel) v = v * 2.0f - 3.0f;
    const std::vector<float> source = madeOf("source", 9 * 8 * 480);

    ai::OrtRuntime& rt = ai::OrtRuntime::instance();
    std::vector<For> devices = {For::Cpu};
    if (rt.hasGpu()) devices.push_back(For::Gpu);
    if (rt.hasGpu() && rt.gpuRunsHalf()) devices.push_back(For::GpuHalf);
    for (const For device : devices) {
        const bool half = device == For::GpuHalf;
        CAPTURE(static_cast<int>(device));
        std::vector<uint8_t> graph;
        std::vector<std::vector<float>> out;
        const auto run = [&](bool built, const std::vector<ai::OrtGraphSession::Input>& in, const char* name) {
            REQUIRE_MESSAGE(built, err);
            ai::OrtGraphSession s;
            REQUIRE_MESSAGE(s.create(std::move(graph), device != For::Cpu, 2, &err), err);
            CHECK(s.onGpu() == (device != For::Cpu));
            REQUIRE_MESSAGE(s.run(in, {name}, out, &err), err);
            return out[0];
        };
        // (Half precision is worse at made-up weights than at the real ones.)
        const double close = half ? 0.03 : 1e-5;
        const std::vector<float> t = run(model.buildTokenizer(30, device, graph, &err), {{"mel", OnnxType::Float, {1, 128, 120}, heard.data()}}, "tokens");
        CHECK(std::count_if(t.begin(), t.end(), [&](const float& v) { return v != tokens[static_cast<size_t>(&v - t.data())]; }) <= (half ? 1 : 0));
        CHECK(off(run(model.buildEncoder(20, device, graph, &err), {{"tokens", OnnxType::Int64, {1, 20}, given.data()}}, "outline"), outline) < close);
        const float guidance = 0.4f, whole = 1.0f;
        // (Going 1 far, it moves by the published program's number.)
        const auto moved = [](std::vector<float> to, const std::vector<float>& from) {
            for (size_t k = 0; k < to.size(); ++k) to[k] -= from[k];
            return to;
        };
        const auto step = [&](const ChatterboxModel& m, const std::vector<float>& when) {
            std::vector<ai::OrtGraphSession::Input> in = {{"x", OnnxType::Float, {1, 80, 40}, noise.data()},
                                                          {"given", OnnxType::Float, {1, 240, 40}, told.data()},
                                                          {"time", OnnxType::Float, {1, m.timeSize()}, when.data()},
                                                          {"far", OnnxType::Float, {1}, &whole}};
            if (!m.distilled()) in.push_back({"guidance", OnnxType::Float, {1}, &guidance});
            return moved(run(m.buildStep(20, device, graph, &err), in, "next"), noise);
        };
        CHECK(off(step(model, time), expected("way")) < close);
        CHECK(off(step(distilled, times), expected("way.distilled")) < close);
        std::vector<float> sound = run(model.buildVocoder(8, device, graph, &err),
                                       {{"mel", OnnxType::Float, {1, 80, 8}, mel.data()}, {"noise", OnnxType::Float, {1, 9, 8 * 480}, source.data()}}, "audio");
        for (float& v : sound) v = std::clamp(v, -0.99f, 0.99f); // (Echo does this later)
        CHECK(off(sound, expected("sound")) < (half ? 0.2 : 1e-3));

        // The first 12 tokens once, then the other eight with what was kept of them.
        std::vector<ChatterboxModel::Tensor> names;
        std::vector<std::vector<uint8_t>> kept;
        std::vector<float> next(80 * 40);
        const OnnxType inside = half ? OnnxType::Float16 : OnnxType::Float;
        int before = 0;
        for (const int part : {12, 8}) {
            const int frames = 2 * part, at = 2 * before;
            const std::vector<ChatterboxModel::Tensor> had = std::move(names);
            names.clear();
            REQUIRE_MESSAGE(model.buildStep(part, device, graph, &err, before, before == 0, &names), err);
            ai::OrtGraphSession s;
            REQUIRE_MESSAGE(s.create(std::move(graph), device != For::Cpu, 2, &err), err);
            const std::vector<float> x = columns(noise, 80, at, frames), g = columns(told, 240, at, frames);
            const std::vector<ai::OrtGraphSession::Input> in = {{"x", OnnxType::Float, {1, 80, frames}, x.data()},
                                                                {"given", OnnxType::Float, {1, 240, frames}, g.data()},
                                                                {"time", OnnxType::Float, {1, model.timeSize()}, time.data()},
                                                                {"guidance", OnnxType::Float, {1}, &guidance},
                                                                {"far", OnnxType::Float, {1}, &whole}};
            std::vector<const char*> outs = {"next"};
            for (const auto& n : names) outs.push_back(n.name.c_str());
            std::vector<std::vector<uint8_t>> made;
            if (before > 0) {
                std::vector<ai::OrtGraphSession::Input> hold;
                for (size_t k = 0; k < had.size(); ++k) hold.push_back({had[k].name.c_str(), inside, had[k].shape, kept[k + 1].data()});
                // Held on the card, or given again with every run: the same.
                std::vector<ai::OrtGraphSession::Input> both = in;
                both.insert(both.end(), hold.begin(), hold.end());
                REQUIRE_MESSAGE(s.runRaw(both, outs, made, &err), err);
                CHECK_FALSE(s.runHeld(in, {"next"}, out, &err)); // (nothing held yet)
                REQUIRE_MESSAGE(s.hold(hold, &err), err);
                for (auto& k : kept) std::fill(k.begin(), k.end(), uint8_t{0}); // (it has them)
                REQUIRE_MESSAGE(s.runHeld(in, {"next"}, out, &err), err);
                std::vector<float> again(out[0].size());
                std::memcpy(again.data(), made[0].data(), made[0].size());
                CHECK(off(again, out[0]) < close);
            } else {
                REQUIRE_MESSAGE(s.runRaw(in, outs, made, &err), err);
            }
            for (int b = 0; b < 80; ++b) std::memcpy(&next[static_cast<size_t>(b) * 40 + static_cast<size_t>(at)], &made[0][static_cast<size_t>(b * frames) * 4], static_cast<size_t>(frames) * 4);
            kept = std::move(made);
            before += part;
        }
        const std::vector<float> way = moved(next, noise);
        CHECK(off(way, expected("way.kept")) < close);
        CHECK(apart(columns(way, 80, 0, 24), columns(expected("way"), 80, 0, 24)) > 1e-3); // (the example doesn't know what follows)
    }
}

TEST_CASE("chatterbox: a piece as one network is what the four make of it in turn") {
    if (!ortThere()) return;
    ChatterboxModel model;
    std::string err;
    REQUIRE_MESSAGE(model.open(tinyChatterbox(), &err), err);
    // 12 tokens of the example, 8 in view, of which the last 5 are new; the
    // vocoder sees 4 more frames before those.
    constexpr int H = 20, E = 12, V = 8, New = 5, L = 2 * V, F = 20, M = 80;
    const ChatterboxModel::Whole plan{H, E, V, F, {0.0, 0.3}, 0.4f};
    const std::vector<float> heard = columns(expected("heard"), 128, 0, 4 * H), known = madeOf("known", M * 2 * (E + V)), source = madeOf("source", 9 * F * 480);
    std::vector<float> noise = madeOf("noise", M * 2 * (E + V)), before = madeOf("mel", M * F), voice, every;
    for (float& v : noise) v *= 2.0f;
    for (float& v : before) v = v * 2.0f - 3.0f;
    REQUIRE_MESSAGE(model.voiceVector(madeOf("print", 16), voice, &err), err);
    for (int b = 0; b < M; ++b) every.insert(every.end(), 2 * (E + V), voice[static_cast<size_t>(b)]);
    std::vector<int64_t> given;
    for (float v : madeOf("given tokens", E + V)) given.push_back(static_cast<int64_t>(static_cast<float>(v * 13.5f + 13.5f)));

    ai::OrtRuntime& rt = ai::OrtRuntime::instance();
    std::vector<For> devices = {For::Cpu};
    if (rt.hasGpu()) devices.push_back(For::Gpu);
    if (rt.hasGpu() && rt.gpuRunsHalf()) devices.push_back(For::GpuHalf);
    for (const For device : devices) {
        const bool half = device == For::GpuHalf;
        CAPTURE(static_cast<int>(device));
        using Input = ai::OrtGraphSession::Input;
        std::vector<uint8_t> graph;
        std::vector<std::vector<float>> out;
        const auto ready = [&](ai::OrtGraphSession& s, bool built, const std::string& what) {
            CAPTURE(what);
            REQUIRE_MESSAGE(built, err);
            REQUIRE_MESSAGE(s.create(std::move(graph), device != For::Cpu, 2, &err), err);
        };
        const auto run = [&](bool built, const std::vector<Input>& in, const char* name) {
            ai::OrtGraphSession s;
            ready(s, built, name);
            REQUIRE_MESSAGE(s.run(in, {name}, out, &err), err);
            return out[0];
        };
        // In turn: what is said, ...
        const std::vector<float> all = run(model.buildTokenizer(H, device, graph, &err), {{"mel", OnnxType::Float, {1, 128, 4 * H}, heard.data()}}, "tokens");
        std::vector<int64_t> row = given;
        for (int k = 0; k < New; ++k) row[static_cast<size_t>(E + V - New + k)] = std::lround(all[static_cast<size_t>(H - New + k)]);
        const std::vector<float> outline = run(model.buildEncoder(E + V, device, graph, &err), {{"tokens", OnnxType::Int64, {1, E + V}, row.data()}}, "outline");
        // ... how the voice says it, with what the flow kept of the example, ...
        std::vector<ChatterboxModel::Tensor> names;
        ai::OrtGraphSession first, later;
        ready(first, model.buildStep(E, device, graph, &err, 0, true, &names), "the example");
        ready(later, model.buildStep(V, device, graph, &err, E), "after the example");
        std::vector<float> x = noise;
        std::vector<std::vector<std::vector<uint8_t>>> kept(plan.steps.size());
        std::vector<float> knownNow = known;
        for (int b = 0; b < M; ++b) std::fill_n(&knownNow[static_cast<size_t>(b) * 2 * (E + V) + 2 * (E + V - New)], 2 * New, 0.0f);
        std::vector<float> told = outline;
        told.insert(told.end(), every.begin(), every.end());
        told.insert(told.end(), knownNow.begin(), knownNow.end());
        std::vector<float> next = columns(noise, M, 2 * E, L);
        std::vector<float> ahead = columns(noise, M, 0, 2 * E);
        for (size_t s = 0; s < plan.steps.size(); ++s) {
            const double to = s + 1 < plan.steps.size() ? plan.steps[s + 1] : 1.0;
            const float length = static_cast<float>(to - plan.steps[s]);
            std::vector<float> time;
            REQUIRE_MESSAGE(model.timeVector(plan.steps[s], to, time, &err), err);
            const auto inputs = [&](const std::vector<float>& from, const std::vector<float>& g, int frames) {
                return std::vector<Input>{{"x", OnnxType::Float, {1, M, frames}, from.data()},     {"given", OnnxType::Float, {1, 3 * M, frames}, g.data()},
                                          {"time", OnnxType::Float, {1, model.timeSize()}, time.data()}, {"far", OnnxType::Float, {1}, &length},
                                          {"guidance", OnnxType::Float, {1}, &plan.guidance}};
            };
            std::vector<const char*> outs = {"next"};
            for (const auto& n : names) outs.push_back(n.name.c_str());
            const std::vector<float> example = columns(told, 3 * M, 0, 2 * E), new_ = columns(told, 3 * M, 2 * E, L);
            REQUIRE_MESSAGE(first.runRaw(inputs(ahead, example, 2 * E), outs, kept[s], &err), err);
            std::memcpy(ahead.data(), kept[s][0].data(), kept[s][0].size());
            std::vector<Input> in = inputs(next, new_, L);
            for (size_t k = 0; k < names.size(); ++k)
                in.push_back({names[k].name.c_str(), half ? OnnxType::Float16 : OnnxType::Float, names[k].shape, kept[s][k + 1].data()});
            REQUIRE_MESSAGE(later.run(in, {"next"}, out, &err), err);
            next = out[0];
        }
        // ... and as sound, after what came before.
        std::vector<float> mel = before;
        for (int b = 0; b < M; ++b) std::copy_n(&next[static_cast<size_t>(b) * L + L - 2 * New], 2 * New, &mel[static_cast<size_t>(b + 1) * F - 2 * New]);
        const std::vector<float> sound = run(model.buildVocoder(F, device, graph, &err),
                                             {{"mel", OnnxType::Float, {1, M, F}, mel.data()}, {"noise", OnnxType::Float, {1, 9, F * 480}, source.data()}}, "audio");

        // As one.
        ai::OrtGraphSession s;
        ready(s, model.buildWhole(plan, device, graph, &err), "all");
        std::vector<float> said(V, 0.0f), isNew(V, 1.0f), made(static_cast<size_t>(L), 1.0f), example(given.begin(), given.begin() + E);
        for (int k = 0; k < V - New; ++k) said[static_cast<size_t>(k)] = static_cast<float>(given[static_cast<size_t>(E + k)]), isNew[static_cast<size_t>(k)] = 0.0f;
        std::fill_n(made.begin(), L - 2 * New, 0.0f);
        const std::vector<float> x2 = columns(noise, M, 2 * E, L), known2 = columns(knownNow, M, 2 * E, L), voice2 = columns(every, M, 0, L);
        std::vector<float> before2 = before;
        for (int b = 0; b < M; ++b) std::fill_n(&before2[static_cast<size_t>(b + 1) * F - 2 * New], 2 * New, 0.0f);
        std::vector<Input> hold = {{"example", OnnxType::Float, {1, E}, example.data()}, {"voice", OnnxType::Float, {1, M, L}, voice2.data()}};
        std::vector<std::string> called;
        called.reserve(plan.steps.size() * names.size());
        for (size_t k = 0; k < kept.size(); ++k)
            for (size_t n = 0; n < names.size(); ++n) {
                called.push_back(std::to_string(k) + "." + names[n].name);
                hold.push_back({called.back().c_str(), half ? OnnxType::Float16 : OnnxType::Float, names[n].shape, kept[k][n + 1].data()});
            }
        REQUIRE_MESSAGE(s.hold(hold, &err), err);
        REQUIRE_MESSAGE(s.runHeld({{"mel", OnnxType::Float, {1, 128, 4 * H}, heard.data()},
                                   {"said", OnnxType::Float, {1, V}, said.data()},
                                   {"new", OnnxType::Float, {1, V}, isNew.data()},
                                   {"known", OnnxType::Float, {1, M, L}, known2.data()},
                                   {"made", OnnxType::Float, {1, 1, L}, made.data()},
                                   {"x", OnnxType::Float, {1, M, L}, x2.data()},
                                   {"before", OnnxType::Float, {1, M, F}, before2.data()},
                                   {"noise", OnnxType::Float, {1, 9, F * 480}, source.data()}},
                                  {"tokens", "next", "audio"}, out, &err),
                        err);
        for (int k = 0; k < V; ++k) CHECK(out[0][static_cast<size_t>(k)] == static_cast<float>(row[static_cast<size_t>(E + k)]));
        CHECK(off(out[1], next) < (half ? 0.01 : 1e-5));
        CHECK(off(out[2], sound) < (half ? 0.1 : 1e-3));
    }
}

TEST_CASE("chatterbox: other files are refused, and a missing part is named") {
    ChatterboxModel m;
    std::string err;
    CHECK_FALSE(m.open(tinyVoices(), &err));
    CHECK(err == "This file is not the voice model Echo expects");
    CHECK_FALSE(m.open(chatterboxData("model.txt"), &err));
    std::vector<uint8_t> graph;
    REQUIRE(m.open(tinyChatterbox(false, "mel2wav.conv_post.bias"), &err));
    CHECK_FALSE(m.buildVocoder(8, For::Cpu, graph, &err));
    CHECK(err.find("missing 'mel2wav.conv_post.bias'") != std::string::npos);
    CHECK(m.buildEncoder(8, For::Cpu, graph, &err)); // (the rest is there)
    REQUIRE(m.open(tinyChatterbox(false, "flow.decoder.estimator.mid_blocks.1.1.0.attn1.to_k.weight"), &err));
    for (const For device : {For::Cpu, For::Gpu}) {
        CHECK_FALSE(m.buildStep(8, device, graph, &err));
        CHECK(err.find("mid_blocks.1.1.0.attn1.to_k.weight") != std::string::npos);
    }
}

// ----------------------------------------------------------------------- live

TEST_CASE("chatterbox: speaks live, in pieces of any length, and rests in pauses") {
    if (!ortThere()) return;
    std::vector<ai::VoiceExample> voices;
    std::string err;
    REQUIRE_MESSAGE(ai::loadVoiceExamples(tinyVoices(), voices, &err), err);
    CHECK(voices.size() == 6);
    CHECK(voices[0].id == "chloe"); // (by name)
    CHECK(voices[0].name == "The voice chloe");
    ChatterboxVoice v;
    ChatterboxVoice::Plan plan;
    plan.example = 30;
    plan.heard = 50;
    plan.steps = {0.0, 0.3};
    REQUIRE_MESSAGE(v.load(tinyChatterbox(), voices[0], plan, &err, true), err);
    CHECK(v.level() > 0.0f);
    CHECK(v.voice().id == "chloe");
    const std::vector<float> x = testSound();
    const auto speak = [&](const std::vector<int>& pieces, int ahead) {
        std::vector<float> all, out;
        size_t at = 0;
        for (const int piece : pieces) {
            REQUIRE_MESSAGE(v.run(&x[at * ChatterboxVoice::kInToken], piece, ahead, out, &err), err);
            CHECK(out.size() == static_cast<size_t>(piece * ChatterboxVoice::kOutToken));
            all.insert(all.end(), out.begin(), out.end());
            at += static_cast<size_t>(piece);
        }
        return all;
    };
    const std::vector<float> a = speak({4, 4, 4, 4, 4, 4}, 5);
    CHECK(allFinite(a));
    CHECK(peak(a) <= 0.99f);
    CHECK(rms(a) > 1e-3f);
    // The same again after a reset; not without one.
    const std::vector<float> further = speak({4, 4, 4, 4, 4, 4}, 5);
    CHECK(apart(a, further) > 1e-2);
    v.reset();
    CHECK(apart(a, speak({4, 4, 4, 4, 4, 4}, 5)) == 0.0);
    CHECK(allFinite(speak({4, 4, 4}, 0))); // (nothing of what follows)
    // Pieces of other lengths, one after another.
    v.reset();
    const std::vector<float> mixed = speak({4, 2, 6, 1, 8, 4}, 5);
    CHECK(allFinite(mixed));
    CHECK(apart(std::vector<float>(a.begin(), a.begin() + 4 * ChatterboxVoice::kOutToken), std::vector<float>(mixed.begin(), mixed.begin() + 4 * ChatterboxVoice::kOutToken)) == 0.0);
    std::vector<float> out;
    CHECK_FALSE(v.run(x.data(), 9, 5, out, &err));
    CHECK(err == "Unsupported piece length");
    CHECK_FALSE(v.run(x.data(), 0, 5, out, &err));
    // What isn't sound is heard as nothing, and is gone with its piece.
    std::vector<float> broken(x.begin(), x.begin() + 4 * ChatterboxVoice::kInToken);
    broken[7] = std::numeric_limits<float>::quiet_NaN();
    broken[900] = -std::numeric_limits<float>::infinity();
    for (size_t k = 1000; k < 1100; ++k) broken[k] = 1e30f;
    REQUIRE_MESSAGE(v.run(broken.data(), 4, 5, out, &err), err);
    CHECK(allFinite(out));
    const std::vector<float> after = speak({4, 4, 4, 4}, 5);
    CHECK(allFinite(after));
    CHECK(rms(after, ChatterboxVoice::kOutToken * 12) > 1e-3f);
    v.rest(broken.data(), 4, out);
    REQUIRE_MESSAGE(v.run(x.data(), 4, 5, out, &err), err);
    CHECK(allFinite(out));

    // Nobody speaks: it rings out for a moment and is silent.
    v.rest(x.data(), 4, out);
    CHECK(out.size() == 4 * ChatterboxVoice::kOutToken);
    CHECK(rms(out, 240) == 0.0f);
    v.rest(x.data(), 6, out);
    CHECK(rms(out) == 0.0f);
    REQUIRE(v.run(x.data(), 4, 5, out, &err));
    CHECK(rms(out) > 1e-3f);
    CHECK(std::fabs(out[0]) < 0.05f); // (fades in)

    // Another voice says the same differently.
    REQUIRE_MESSAGE(v.setVoice(voices[3], &err), err);
    CHECK(v.voice().id == "mia");
    CHECK(apart(a, speak({4, 4, 4, 4, 4, 4}, 5)) > 1e-2);
    ai::VoiceExample brief = voices[0], wrong = voices[0], other = voices[0];
    brief.tokens.resize(40);
    brief.mel.resize(80 * 80);
    CHECK_FALSE(v.setVoice(brief, &err));
    CHECK(err == "The voice's example is too short");
    wrong.tokens[5] = 27;
    CHECK_FALSE(v.setVoice(wrong, &err));
    CHECK(err == "The voice's example is damaged");
    other.print.resize(15);
    CHECK_FALSE(v.setVoice(other, &err));
    CHECK(err == "The voice's file is damaged");
}

TEST_CASE("chatterbox: loading it, changing the voice and letting it go, again and again, leaves nothing behind") {
    if (!ortThere()) return;
    std::vector<ai::VoiceExample> voices;
    std::string err;
    REQUIRE_MESSAGE(ai::loadVoiceExamples(tinyVoices(), voices, &err), err);
    ChatterboxVoice::Plan plan;
    plan.example = 30;
    plan.heard = 50;
    plan.steps = {0.0, 0.3};
    const std::wstring model = tinyChatterbox();
    const std::vector<float> x = testSound();
    const auto once = [&] {
        ChatterboxVoice v;
        REQUIRE_MESSAGE(v.load(model, voices[0], plan, &err, true), err);
        REQUIRE_MESSAGE(v.setVoice(voices[1], &err), err);
        std::vector<float> out;
        for (size_t k = 0; k < 4; ++k) REQUIRE_MESSAGE(v.run(&x[4 * k * ChatterboxVoice::kInToken], 4, 5, out, &err), err);
    };
    constexpr int kFirst = 2, kMore = 3; // (what the engine keeps is there after the first)
    for (int i = 0; i < kFirst; ++i) once();
    const double before = memoryInUse();
    for (int i = 0; i < kMore; ++i) once();
    const double kb = (memoryInUse() - before) / 1024.0 / kMore;
    MESSAGE(kb << " KB more every time");
    CHECK(kb < 16.0);
}

TEST_CASE("girl voice: the six women who come with Echo are whole, their examples reach up to 8 kHz and are silent in pauses") {
    std::vector<ai::VoiceExample> women;
    std::string err;
    REQUIRE_MESSAGE(ai::loadVoiceExamples(utf8ToWide(std::string(ECHO_TEST_DATA_DIR) + "/../../voices/girl-voices.safetensors"), women, &err), err);
    CHECK(women.size() == 6);
    constexpr size_t kBands = 80;
    for (const auto& w : women) {
        CAPTURE(w.name);
        CHECK(w.name != w.id); // (what Echo shows)
        CHECK(static_cast<int>(w.tokens.size()) >= ChatterboxVoice::Plan().needed());
        CHECK(w.print.size() == 192);
        CHECK(allFinite(w.print));
        REQUIRE(allFinite(w.mel));
        // The vocoder adds what is above 8 kHz itself, and only where the last
        // band isn't much softer than its neighbour in hissing sounds: 1 to 3 dB
        // in recordings that go on above 8 kHz, 12 in those that end there.
        const size_t frames = w.mel.size() / kBands;
        const auto power = [&](size_t band, size_t f) { return std::exp(2.0 * static_cast<double>(w.mel[band * frames + f])); };
        double last = 0.0, next = 0.0;
        int hissing = 0;
        for (size_t f = 0; f < frames; ++f) {
            double low = 0.0, high = 0.0;
            for (size_t b = 0; b < 40; ++b) low += std::sqrt(power(b, f));
            for (size_t b = 50; b < kBands; ++b) high += std::sqrt(power(b, f));
            if (high <= low) continue;
            last += power(kBands - 1, f), next += power(kBands - 2, f), ++hissing;
        }
        REQUIRE(hissing > 5);
        const double softer = 10.0 * std::log10(next / last);
        MESSAGE(w.name, ": the last band is ", softer, " dB softer than the one before it");
        CHECK(softer < 8.5);
        CHECK(softer > 0.0);
        // The voice picks up the noise of its example's pauses: a hiss between
        // the words that nobody said.
        std::vector<double> loud(frames);
        for (size_t f = 0; f < frames; ++f) {
            for (size_t b = 0; b < kBands; ++b) loud[f] += power(b, f);
            loud[f] = 10.0 * std::log10(loud[f] + 1e-12);
        }
        std::sort(loud.begin(), loud.end());
        const double usual = loud[frames * 19 / 20];
        const size_t pauses = static_cast<size_t>(std::count_if(loud.begin(), loud.end(), [&](double v) { return v < usual - 38.0; }));
        REQUIRE(pauses > 10);
        MESSAGE(w.name, ": the pauses are ", usual - loud[pauses / 2], " dB softer than the voice");
        CHECK(usual - loud[pauses / 2] > 57.0);
    }
}

TEST_CASE("chatterbox: files without a whole voice are refused") {
    std::vector<ai::VoiceExample> voices;
    std::string err;
    CHECK_FALSE(ai::loadVoiceExamples(tinyChatterbox(), voices, &err));
    CHECK(err == "No voice in this file");
    const std::wstring path = tempFile(L"half-a-voice.safetensors");
    writeFile(path, safeTensors({Tensor::floats("mia.tokens", {4}, {1, 2, 3, 4}), Tensor::floats("mia.mel", {80, 8}, madeOf("m", 640))}));
    CHECK_FALSE(ai::loadVoiceExamples(path, voices, &err));
    CHECK(err.find("'mia.print' is missing") != std::string::npos);
    writeFile(path, safeTensors({Tensor::floats("mia.tokens", {4}, {1, 2, 3, 4}), Tensor::floats("mia.mel", {80, 7}, madeOf("m", 560)), Tensor::floats("mia.print", {16}, madeOf("p", 16))}));
    CHECK_FALSE(ai::loadVoiceExamples(path, voices, &err));
    CHECK(err == "The voice 'mia' is damaged");
}

// ------------------------------------------------------------------- how loud

// Such a voice makes the very soft softer still: the last syllable of a
// sentence, or the burst of its "d".
TEST_CASE("loudness match: what the voice says much too softly is lifted, the rest is left alone") {
    constexpr int kPiece = 16, kAhead = 20, kAll = 400; // hundredths
    // Syllables of 0.2 s, every tenth left out. Every fifth is soft: 20 dB down
    // as it is heard, 34 dB as the voice says it (and `late` hundredths late).
    const auto level = [](int k, double soft) { return (k / 20) % 10 == 7 ? -90.0 : (k / 20) % 5 == 4 ? soft : 0.0; };
    const auto tone = [&](double rate, double db, double soft, int late) {
        const int size = static_cast<int>(rate) / 100;
        std::vector<float> x(static_cast<size_t>(kAll * size), 0.0f);
        for (int i = late * size; i < kAll * size; ++i) {
            const double t = static_cast<double>(i - late * size) / rate;
            const double shape = std::sin(kPiD * std::fmod(t, 0.2) / 0.2);
            x[static_cast<size_t>(i)] = static_cast<float>(std::pow(10.0, (db + level((i / size) - late, soft)) / 20.0) * shape * std::sin(2.0 * kPiD * 700.0 * t));
        }
        return x;
    };
    for (const int late : {0, 2}) {
        for (const bool known : {true, false}) {
            CAPTURE(late);
            CAPTURE(known);
            const std::vector<float> heard = tone(16000.0, -25.0, -20.0, 0), made = tone(24000.0, -12.0, -34.0, late);
            ai::LoudnessMatch m;
            m.prepare(16000.0, 24000.0, 0.2f);
            std::vector<float> y;
            for (int k = 0; k + kPiece <= kAll; k += kPiece) {
                m.hear(&heard[static_cast<size_t>(k) * 160], kPiece * 160, true);
                std::vector<float> part(kPiece * 240, 0.0f), next(8 * 240, 0.0f);
                if (k >= kAhead) std::copy_n(&made[static_cast<size_t>(k - kAhead) * 240], part.size(), part.begin());
                if (k + kPiece >= kAhead) std::copy_n(&made[static_cast<size_t>(k + kPiece - kAhead) * 240], next.size(), next.begin());
                m.apply(part.data(), static_cast<int>(part.size()), kAhead, known ? next.data() : nullptr, known ? static_cast<int>(next.size()) : 0);
                y.insert(y.end(), part.begin(), part.end());
            }
            REQUIRE(allFinite(y));
            // Syllable by syllable, against what the voice said: by how much
            // it was turned up, the usual ones being 0.
            const auto turned = [&](int syllable) {
                const size_t from = static_cast<size_t>((syllable * 20 + late + 4) * 240), n = 12 * 240;
                return gainToDb(rms(y, from + kAhead * 240, n)) - gainToDb(rms(made, from, n));
            };
            const float usual = turned(12); // (the 13th: loud, 2.4 s in)
            CHECK(turned(14) - usual > 6.0f); // soft
            CHECK(turned(14) - usual < 13.0f);
            CHECK(std::fabs(turned(13) - usual) < 1.0f); // beside it
            CHECK(std::fabs(turned(16) - usual) < 1.0f);
            // No steps: the voice goes on smoothly where pieces meet.
            float step = 0.0f, own = 0.0f;
            for (size_t i = 24000 + 1; i < y.size(); ++i) step = std::max(step, std::fabs(y[i] - y[i - 1]));
            for (size_t i = 1; i < made.size(); ++i) own = std::max(own, std::fabs(made[i] - made[i - 1]));
            CHECK(step < 1.1f * own * dbToGain(usual));
        }
    }
}

TEST_CASE("loudness match: where nobody speaks the voice's hiss goes, a soft sound stays") {
    constexpr int kPiece = 16, kAhead = 20, kAll = 480; // hundredths
    std::mt19937 rng(8);
    std::normal_distribution<float> nd;
    // Syllables of 0.2 s, gaps of 0.2 s with noise in them; every third gap has
    // a soft sound of 60 ms in its middle.
    const auto sound = [&](double rate, double loud, double noise, double soft) {
        const int size = static_cast<int>(rate) / 100;
        std::vector<float> x(static_cast<size_t>(kAll * size));
        for (int i = 0; i < kAll * size; ++i) {
            const int k = i / size, at = k % 40;
            const double t = static_cast<double>(i) / rate, shape = at < 20 ? std::sin(kPiD * (i % (40 * size)) / (20.0 * size)) : 0.0;
            const double hush = (k / 40) % 3 == 2 && at >= 27 && at < 33 ? soft : noise;
            x[static_cast<size_t>(i)] = dbToGain(static_cast<float>(loud)) * static_cast<float>(1.8 * shape * std::sin(2.0 * kPiD * 600.0 * t)) + dbToGain(static_cast<float>(loud + hush)) * nd(rng);
        }
        return x;
    };
    // Behind noise removal, and in a noisy room (where the voice's hiss is
    // softer than the room was, and the sound in the gap a noise that the voice
    // left out).
    for (const double room : {-90.0, -25.0}) {
        CAPTURE(room);
        const bool noisy = room > -50.0;
        const std::vector<float> heard = sound(16000.0, -30.0, room, noisy ? -10.0 : -30.0), made = sound(24000.0, -20.0, -46.0, noisy ? -46.0 : -30.0);
        ai::LoudnessMatch m;
        m.prepare(16000.0, 24000.0, 0.1f);
        std::vector<float> y;
        for (int k = 0; k + kPiece <= kAll; k += kPiece) {
            m.hear(&heard[static_cast<size_t>(k) * 160], kPiece * 160, true);
            std::vector<float> all((kPiece + 8) * 240, 0.0f);
            for (int i = 0; i < static_cast<int>(all.size()); ++i)
                if (const int at = (k - kAhead) * 240 + i; at >= 0) all[static_cast<size_t>(i)] = made[static_cast<size_t>(at)];
            m.apply(all.data(), kPiece * 240, kAhead, &all[kPiece * 240], 8 * 240);
            y.insert(y.end(), all.begin(), all.begin() + kPiece * 240);
        }
        // How much each part was turned up, against the syllables.
        const auto turned = [&](int from, int n) {
            const size_t a = static_cast<size_t>(from) * 240, len = static_cast<size_t>(n) * 240;
            return gainToDb(rms(y, a + kAhead * 240, len)) - gainToDb(rms(made, a, len));
        };
        const float usual = turned(8 * 40 + 3, 14);
        CHECK(std::fabs(turned(9 * 40 + 3, 14) - usual) < 1.0f);
        const float gap = turned(9 * 40 + 26, 8) - usual, soft = turned(8 * 40 + 28, 4) - usual;
        MESSAGE("a room ", room, " dB below the voice: hiss in a gap ", gap, " dB, a soft sound in one ", soft, " dB");
        CHECK(std::fabs(soft) < 1.5f);
        if (noisy) CHECK(std::fabs(gap) < 1.0f);
        else CHECK(gap < -20.0f);
    }
}

TEST_CASE("loudness match: a breath before the first word doesn't make that word a burst") {
    constexpr int kPiece = 16, kAhead = 20; // hundredths
    std::mt19937 rng(6);
    std::normal_distribution<float> nd;
    // Noise, then a tone from the hundredth `from` on.
    const auto sound = [&](int from, int all, double rate, double breath, double word) {
        const int size = static_cast<int>(rate) / 100;
        std::vector<float> x(static_cast<size_t>(all * size));
        for (int i = 0; i < all * size; ++i) {
            const double t = static_cast<double>(i) / rate;
            x[static_cast<size_t>(i)] = i < from * size ? dbToGain(static_cast<float>(breath)) * nd(rng) : static_cast<float>(1.414 * std::pow(10.0, word / 20.0) * std::sin(2.0 * kPiD * 500.0 * t));
        }
        return x;
    };
    float worst = -200.0f;
    for (const int breath : {12, 30, 90}) {
        for (int shift = 0; shift < kPiece; shift += 3) {
            const int from = breath + shift, all = from + 160;
            const std::vector<float> heard = sound(from, all, 16000.0, -47.0, -18.0), made = sound(from, all, 24000.0, -60.0, -23.0);
            ai::LoudnessMatch m;
            m.prepare(16000.0, 24000.0, dbToGain(-23.0f));
            std::vector<float> y;
            for (int k = 0; k + kPiece <= all; k += kPiece) {
                m.hear(&heard[static_cast<size_t>(k) * 160], kPiece * 160, true); // (it is taken for speech)
                std::vector<float> part(kPiece * 240, 0.0f), next(8 * 240, 0.0f);
                for (int i = 0; i < static_cast<int>(part.size() + next.size()); ++i)
                    if (const int at = (k - kAhead) * 240 + i; at >= 0) (i < static_cast<int>(part.size()) ? part[static_cast<size_t>(i)] : next[static_cast<size_t>(i) - part.size()]) = made[static_cast<size_t>(at)];
                m.apply(part.data(), static_cast<int>(part.size()), kAhead, next.data(), static_cast<int>(next.size()));
                y.insert(y.end(), part.begin(), part.end());
            }
            for (size_t i = 0; i + 240 <= y.size(); i += 240) worst = std::max(worst, gainToDb(rms(y, i, 240)));
            CHECK(gainToDb(rms(y, y.size() - 12000, 12000)) == doctest::Approx(-18.0f).epsilon(0.1));
        }
    }
    MESSAGE("a word of -18 dBFS after a breath: at most ", worst, " dBFS");
    CHECK(worst < -11.0f);
}

TEST_CASE("loudness match: a voice as loud as the speaker, soft where they are soft and louder where they shout") {
    std::mt19937 rng(4);
    std::normal_distribution<float> nd;
    // Speech in syllables of 0.2 s, `db` against full scale where it is loud.
    const auto speech = [&](double seconds, double rate, double db) {
        std::vector<float> x(static_cast<size_t>(seconds * rate));
        for (size_t i = 0; i < x.size(); ++i) {
            const double t = static_cast<double>(i) / rate;
            const double syllable = std::pow(std::sin(kPiD * std::fmod(t, 0.2) / 0.2), 2);
            x[i] = static_cast<float>(std::pow(10.0, db / 20.0) * syllable * (std::sin(2.0 * kPiD * 220.0 * t) + 0.7 * std::sin(2.0 * kPiD * 1300.0 * t))) + 1e-5f * nd(rng);
        }
        return x;
    };
    const auto level = [](const std::vector<float>& x, double from, double to, double rate) {
        const size_t a = static_cast<size_t>(from * rate), b = static_cast<size_t>(to * rate);
        return 20.0 * std::log10(ai::LoudnessMatch::activeLevel(&x[a], static_cast<int>(b - a), rate) + 1e-9);
    };
    // The voice says everything at -12 dBFS, whatever is said to it.
    const auto through = [&](ai::LoudnessMatch& m, const std::vector<float>& heard, bool isSpeech = true) {
        std::vector<float> made = speech(static_cast<double>(heard.size()) / 16000.0, 24000.0, -12.0), y;
        const int piece = 16, ahead = 20; // hundredths
        for (int k = 0; (k + piece) * 160 <= static_cast<int>(heard.size()); k += piece) {
            m.hear(&heard[static_cast<size_t>(k) * 160], piece * 160, isSpeech);
            std::vector<float> part(piece * 240, 0.0f);
            if (k >= ahead) std::copy_n(&made[static_cast<size_t>(k - ahead) * 240], part.size(), part.begin());
            m.apply(part.data(), static_cast<int>(part.size()), ahead);
            y.insert(y.end(), part.begin(), part.end());
        }
        return y; // 0.2 s late
    };
    for (const double loud : {-12.0, -25.0, -45.0}) {
        CAPTURE(loud);
        ai::LoudnessMatch m;
        m.prepare(16000.0, 24000.0, 0.05f); // (a wrong guess of how loud the voice is)
        std::vector<float> x = speech(4.0, 16000.0, loud), y = through(m, x);
        CHECK(std::fabs(level(y, 0.5, 1.5, 24000.0) - level(x, 0.3, 1.3, 16000.0)) < 2.0); // right away
        CHECK(std::fabs(level(y, 2.0, 4.0, 24000.0) - level(x, 1.8, 3.8, 16000.0)) < 1.0);
        // The networks hear everyone at -26 dBFS.
        CHECK(level(x, 1.8, 3.8, 16000.0) + 20.0 * std::log10(m.toKnown()) == doctest::Approx(-26.0).epsilon(0.05));
        // Softly, a shout, then as usual. (How loud that is, is remembered.)
        m.reset();
        const double usually = level(y, 2.0, 4.0, 24000.0);
        const auto now = [&](double change) {
            y = through(m, speech(1.5, 16000.0, loud + change));
            return level(y, 0.6, 1.4, 24000.0) - usually;
        };
        CHECK(now(-20.0) < -12.0);
        CHECK(now(14.0) > 3.0);
        CHECK(std::fabs(now(0.0)) < 2.0);
    }
    // Noise isn't how loud somebody speaks.
    ai::LoudnessMatch m;
    m.prepare(16000.0, 24000.0, 0.1f);
    through(m, speech(2.0, 16000.0, -25.0));
    const double usual = m.usual();
    std::vector<float> noise(16000 * 3);
    for (float& v : noise) v = 0.2f * nd(rng);
    through(m, noise, false);
    CHECK(m.usual() == usual);
    // Someone softer from now on is the speaker after a while; louder at once.
    through(m, speech(15.0, 16000.0, -45.0));
    CHECK(10.0 * std::log10(m.usual() / usual) > -3.0);
    through(m, speech(45.0, 16000.0, -45.0));
    CHECK(10.0 * std::log10(m.usual() / usual) == doctest::Approx(-20.0).epsilon(0.1));
    through(m, speech(1.0, 16000.0, -25.0));
    CHECK(std::fabs(10.0 * std::log10(m.usual() / usual)) < 3.0);
    // Silence stays silent.
    std::vector<float> nothing(16000, 0.0f), y = through(m, nothing);
    CHECK(allFinite(y));
}
