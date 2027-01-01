#include "ai/ChatterboxVoice.h"

#include <algorithm>
#include <cmath>
#include <future>
#include <thread>

#include "ai/LoudnessMatch.h"
#include "ai/PieceStream.h"
#include "core/Resampler.h"

namespace echo::ai {

namespace {

constexpr int kMels = ChatterboxModel::kMels, kFrame = ChatterboxModel::kFrameSamples, kToken = ChatterboxModel::kTokenSamples,
              kNoise = ChatterboxModel::kNoiseBands;
constexpr int kSoundFrames = 40;     // the vocoder's view
constexpr int kBlend = 240;          // 10 ms: where two pieces meet
constexpr int kReach = 48;           // 2 ms: how far one may move to line up with the last
constexpr int kKnown = 1920;         // 80 ms: what is told of the sound after a piece
constexpr float kNothing = -11.5f;   // silence in the mel
constexpr float kFloor = 3e-4f;      // faint noise under the speech: total silence is nothing speech ever comes with
constexpr float kLoudest = 8.0f;     // speech beyond this isn't speech
constexpr int kPauseTokens = 12;     // between the example and what is said first
constexpr int kMostNew = 13;         // tokens: the vocoder needs the frames before them

// `v` (rows x columns) moves on by n columns; `fill(r, to)` writes the n new ones of row r.
template <class Fill> void moveOn(std::vector<float>& v, int rows, int n, Fill&& fill) {
    const int columns = static_cast<int>(v.size()) / rows;
    for (int r = 0; r < rows; ++r) {
        float* row = &v[static_cast<size_t>(r) * columns];
        std::copy(row + n, row + columns, row);
        fill(r, row + columns - n);
    }
}

// Every piece builds on the last: a number that isn't one must not get in.
float sane(float v, float otherwise) { return std::isfinite(v) ? v : otherwise; }
// A sample of the voice as it may be heard.
float within(float v) { return std::clamp(sane(v, 0.0f), -0.99f, 0.99f); }

// Columns [at, at + n) of `v` (rows x width).
std::vector<float> columnsOf(const std::vector<float>& v, int rows, int width, int at, int n) {
    std::vector<float> out(static_cast<size_t>(rows) * n);
    for (int r = 0; r < rows; ++r) std::copy_n(&v[static_cast<size_t>(r) * width + at], n, &out[static_cast<size_t>(r) * n]);
    return out;
}

} // namespace

bool loadVoiceExamples(const std::wstring& file, std::vector<VoiceExample>& out, std::string* error) {
    SafeTensors f;
    if (!f.open(file, error)) return false;
    out.clear();
    for (const auto& [key, entry] : f.entries()) {
        const std::string end = ".tokens";
        if (key.size() <= end.size() || key.compare(key.size() - end.size(), end.size(), end) != 0) continue;
        VoiceExample v;
        v.id = key.substr(0, key.size() - end.size());
        v.name = f.note(v.id).empty() ? v.id : f.note(v.id);
        std::vector<float> tokens;
        if (!f.read(key, tokens, error) || !f.read(v.id + ".mel", v.mel, error) || !f.read(v.id + ".print", v.print, error)) return false;
        for (float t : tokens) v.tokens.push_back(static_cast<int64_t>(t));
        if (v.tokens.empty() || v.mel.size() != v.tokens.size() * 2 * kMels) {
            if (error) *error = "The voice '" + v.name + "' is damaged";
            return false;
        }
        out.push_back(std::move(v));
    }
    if (out.empty() && error) *error = "No voice in this file";
    return !out.empty();
}

void ChatterboxVoice::fresh(float* to, size_t n) {
    for (size_t k = 0; k < n; ++k) to[k] = normal_(rng_);
}

template <class Build> std::string ChatterboxVoice::make(OrtGraphSession& session, Build&& build) const {
    ChatterboxModel own; // (reads the file through a handle of its own)
    std::vector<uint8_t> graph;
    std::string e;
    if (own.open(file_, &e) && build(own, graph, &e) && session.create(std::move(graph), device_ != ChatterboxModel::For::Cpu, threads_, &e)) return {};
    return e.empty() ? "The voice model could not be loaded" : e;
}

bool ChatterboxVoice::load(const std::wstring& model, const VoiceExample& voice, const Plan& plan, std::string* error, bool cpu) {
    OrtRuntime& rt = OrtRuntime::instance();
    if (!rt.ensureLoaded(error)) return false;
    if (!cpu && !rt.hasGpu()) {
        if (error) *error = "This voice needs a graphics card";
        return false;
    }
    plan_ = plan;
    if (!model_.open(model, error)) return false;
    file_ = model;
    using For = ChatterboxModel::For;
    device_ = cpu ? For::Cpu : rt.gpuRunsHalf() ? For::GpuHalf : For::Gpu;
    threads_ = std::max(2, static_cast<int>(std::thread::hardware_concurrency()) / (cpu ? 1 : 4));
    // Both at once: either takes a few seconds.
    std::future<std::string> networks = std::async(std::launch::async, [this] {
        return make(whole_, [this](const ChatterboxModel& m, std::vector<uint8_t>& g, std::string* e) {
            return m.buildWhole({plan_.heard, plan_.example, plan_.view, kSoundFrames, plan_.steps, plan_.guidance}, device_, g, e);
        });
    });
    const bool known = prepareVoice(voice, error);
    const std::string wrong = networks.get();
    if (!known) return false;
    if (!wrong.empty() || (!cpu && !onGpu())) {
        if (error) *error = wrong.empty() ? "The graphics card can't be used" : wrong;
        return false;
    }
    heard_.prepare(plan.heard * kToken / SpeechMel::kHop);
    return takeVoice(error);
}

bool ChatterboxVoice::setVoice(const VoiceExample& voice, std::string* error) { return prepareVoice(voice, error) && takeVoice(error); }

// Works out what the networks need to know of a voice.
bool ChatterboxVoice::prepareVoice(const VoiceExample& voice, std::string* error) {
    if (static_cast<int>(voice.tokens.size()) < plan_.needed() || voice.mel.size() != voice.tokens.size() * 2 * kMels) {
        if (error) *error = "The voice's example is too short";
        return false;
    }
    for (int64_t t : voice.tokens)
        if (t < 0 || t >= model_.tokens()) {
            if (error) *error = "The voice's example is damaged";
            return false;
        }
    if (!model_.voiceVector(voice.print, voiceVector_, error)) return false;
    voice_ = voice;
    const int E = plan_.example, F = 2 * E, all = plan_.needed(), width = static_cast<int>(voice_.tokens.size()) * 2;
    OrtGraphSession encoder, step, vocoder;
    kept_.clear();
    const auto start = [&](OrtGraphSession& session, auto build) { return std::async(std::launch::async, [this, &session, build] { return make(session, build); }); };
    std::future<std::string> parts[] = {
        start(encoder, [&](const ChatterboxModel& m, std::vector<uint8_t>& g, std::string* e) { return m.buildEncoder(all, device_, g, e); }),
        start(step, [&](const ChatterboxModel& m, std::vector<uint8_t>& g, std::string* e) { return m.buildStep(E, device_, g, e, 0, true, &kept_); }),
        start(vocoder, [&](const ChatterboxModel& m, std::vector<uint8_t>& g, std::string* e) { return m.buildVocoder(kSoundFrames, device_, g, e); }),
    };
    std::string wrong;
    for (auto& p : parts)
        if (const std::string e = p.get(); !e.empty() && wrong.empty()) wrong = e;
    if (!wrong.empty()) {
        if (error) *error = wrong;
        return false;
    }
    // The flow over the example: what every step of it leaves behind.
    const int64_t tokens = all;
    if (!encoder.run({{"tokens", OnnxType::Int64, {1, tokens}, voice_.tokens.data()}}, {"outline"}, results_, error)) return false;
    std::vector<float> given = columnsOf(results_[0], kMels, 2 * all, 0, F);
    given.resize(static_cast<size_t>(2 * kMels) * F);
    for (int b = 0; b < kMels; ++b) std::fill_n(&given[static_cast<size_t>(kMels + b) * F], F, voiceVector_[static_cast<size_t>(b)]);
    const std::vector<float> mel = columnsOf(voice_.mel, kMels, width, 0, F);
    given.insert(given.end(), mel.begin(), mel.end());
    rng_.seed(1); // the example always starts from the same noise
    normal_.reset();
    std::vector<float> x(static_cast<size_t>(kMels) * F), time;
    fresh(x.data(), x.size());
    std::vector<const char*> names = {"next"};
    for (const auto& k : kept_) names.push_back(k.name.c_str());
    keptOf_.assign(plan_.steps.size(), {});
    for (size_t s = 0; s < plan_.steps.size(); ++s) {
        const double from = plan_.steps[s], to = s + 1 < plan_.steps.size() ? plan_.steps[s + 1] : 1.0;
        const float length = static_cast<float>(to - from);
        if (!model_.timeVector(from, to, time, error)) return false;
        std::vector<OrtGraphSession::Input> in = {{"x", OnnxType::Float, {1, kMels, F}, x.data()},
                                                  {"given", OnnxType::Float, {1, 3 * kMels, F}, given.data()},
                                                  {"time", OnnxType::Float, {1, model_.timeSize()}, time.data()},
                                                  {"far", OnnxType::Float, {1}, &length}};
        if (!model_.distilled()) in.push_back({"guidance", OnnxType::Float, {1}, &plan_.guidance});
        if (!step.runRaw(in, names, keptOf_[s], error)) return false;
        std::copy_n(reinterpret_cast<const float*>(keptOf_[s][0].data()), x.size(), x.data());
    }
    // The example as sound, for the tokenizer: whoever speaks first is heard
    // as if someone had been speaking just before.
    const int want = 2 * (plan_.heard - kPauseTokens), have = std::min(want, 2 * all), first = 2 * all - have;
    constexpr int kEdge = 11, kUse = kSoundFrames - 2 * kEdge;
    std::vector<float> speech, noise(static_cast<size_t>(kNoise) * kSoundFrames * kFrame);
    for (int f = 0; f < have; f += kUse) {
        Matrix view(static_cast<size_t>(kMels) * kSoundFrames, kNothing);
        for (int b = 0; b < kMels; ++b)
            for (int k = 0; k < kSoundFrames; ++k)
                if (const int at = first + f - kEdge + k; at >= 0 && at < width)
                    view[static_cast<size_t>(b) * kSoundFrames + static_cast<size_t>(k)] = voice_.mel[static_cast<size_t>(b) * width + static_cast<size_t>(at)];
        fresh(noise.data(), noise.size());
        if (!vocoder.run({{"mel", OnnxType::Float, {1, kMels, kSoundFrames}, view.data()},
                          {"noise", OnnxType::Float, {1, kNoise, kSoundFrames * kFrame}, noise.data()}},
                         {"audio"}, results_, error))
            return false;
        speech.insert(speech.end(), results_[0].begin() + kEdge * kFrame, results_[0].begin() + (kEdge + std::min(kUse, have - f)) * kFrame);
    }
    for (float& v : speech) v = within(v);
    exampleSpeech_ = resampleOffline(speech, 1, kOutRate, kInRate);
    level_ = LoudnessMatch::activeLevel(speech.data(), static_cast<int>(speech.size()), kOutRate);
    return true;
}

// Gives the networks what they need to know of the voice: it stays on the card.
bool ChatterboxVoice::takeVoice(std::string* error) {
    const OnnxType inside = device_ == ChatterboxModel::For::GpuHalf ? OnnxType::Float16 : OnnxType::Float;
    const int L = 2 * plan_.view;
    const std::vector<float> tokens(voice_.tokens.begin(), voice_.tokens.begin() + plan_.example);
    std::vector<float> voice;
    for (int b = 0; b < kMels; ++b) voice.insert(voice.end(), static_cast<size_t>(L), voiceVector_[static_cast<size_t>(b)]);
    std::vector<OrtGraphSession::Input> hold = {{"example", OnnxType::Float, {1, plan_.example}, tokens.data()}, {"voice", OnnxType::Float, {1, kMels, L}, voice.data()}};
    std::vector<std::string> names;
    names.reserve(keptOf_.size() * kept_.size());
    for (size_t s = 0; s < keptOf_.size(); ++s)
        for (size_t k = 0; k < kept_.size(); ++k) {
            names.push_back(std::to_string(s) + "." + kept_[k].name);
            hold.push_back({names.back().c_str(), inside, kept_[k].shape, keptOf_[s][k + 1].data()});
        }
    const bool ok = whole_.hold(hold, error);
    keptOf_ = {};
    if (ok) reset();
    return ok;
}

void ChatterboxVoice::reset() {
    const Plan& p = plan_;
    const int width = static_cast<int>(voice_.tokens.size()) * 2;
    rng_.seed(2);
    normal_.reset();
    // Heard so far: the example, then a short pause.
    std::vector<float> x(static_cast<size_t>(p.heard) * kToken, 0.0f);
    const size_t end = x.size() - static_cast<size_t>(std::min(kPauseTokens, p.heard)) * kToken, n = std::min(end, exampleSpeech_.size());
    std::copy(exampleSpeech_.end() - static_cast<long>(n), exampleSpeech_.end(), x.begin() + static_cast<long>(end - n));
    for (float& v : x) v += kFloor * normal_(rng_);
    heard_.set(x.data());
    // Said so far: the example's end.
    said_.assign(voice_.tokens.begin() + p.example, voice_.tokens.begin() + p.needed());
    saidMel_ = columnsOf(voice_.mel, kMels, width, 2 * p.example, 2 * p.view);
    noise_.resize(static_cast<size_t>(kMels) * 2 * p.view);
    fresh(noise_.data(), noise_.size());
    soundMel_.assign(static_cast<size_t>(kMels) * kSoundFrames, kNothing);
    soundNoise_.resize(static_cast<size_t>(kNoise) * kSoundFrames * kFrame);
    fresh(soundNoise_.data(), soundNoise_.size());
    tail_.assign(kBlend, 0.0f); // (the first piece fades in)
    next_.clear();
    unheard_.clear();
}

bool ChatterboxVoice::work(std::string* error) {
    const int64_t V = plan_.view, L = 2 * V;
    return whole_.runHeld({{"mel", OnnxType::Float, {1, SpeechMel::kBands, heard_.frames()}, mel_.data()},
                           {"said", OnnxType::Float, {1, V}, saidIn_.data()},
                           {"new", OnnxType::Float, {1, V}, newIn_.data()},
                           {"known", OnnxType::Float, {1, kMels, L}, known_.data()},
                           {"made", OnnxType::Float, {1, 1, L}, made_.data()},
                           {"x", OnnxType::Float, {1, kMels, L}, noise_.data()},
                           {"before", OnnxType::Float, {1, kMels, kSoundFrames}, before_.data()},
                           {"noise", OnnxType::Float, {1, kNoise, kSoundFrames * kFrame}, soundNoise_.data()}},
                          {"tokens", "next", "audio"}, results_, error);
}

bool ChatterboxVoice::run(const float* in, int piece, int ahead, std::vector<float>& out, std::string* error) {
    const Plan& p = plan_;
    const int C = 2 * piece, L = 2 * p.view, N = 2 * (piece + ahead), H = L - N; // frames: the piece, all, new, said before
    if (piece < 1 || ahead < 0 || piece + ahead > kMostNew || H <= 0) {
        if (error) *error = "Unsupported piece length";
        return false;
    }
    // Everything moves on by a piece.
    const auto noise = [&](int columns) { return [this, columns](int, float* to) { fresh(to, static_cast<size_t>(columns)); }; };
    moveOn(noise_, kMels, C, noise(C));
    moveOn(soundNoise_, kNoise, C * kFrame, noise(C * kFrame));
    const auto later = [&](int, float* to) { std::fill_n(to, C, 0.0f); };
    moveOn(saidMel_, kMels, C, later);
    moveOn(soundMel_, kMels, C, later);
    said_.erase(said_.begin(), said_.begin() + piece);
    said_.resize(static_cast<size_t>(p.view));
    // What is said.
    if (!unheard_.empty()) {
        const int n = std::min(ahead * kToken, static_cast<int>(unheard_.size()));
        for (float& v : unheard_) v += kFloor * normal_(rng_);
        heard_.replaceEnd(unheard_.data() + unheard_.size() - static_cast<size_t>(n), n);
        unheard_.clear();
    }
    piece_.assign(in, in + piece * kToken);
    for (float& v : piece_) v = std::clamp(sane(v, 0.0f), -kLoudest, kLoudest) + kFloor * normal_(rng_);
    heard_.push(piece_.data(), piece * kToken);
    heard_.get(mel_);
    // Of what is worked out now, the piece and what follows it count.
    const int V = p.view, H1 = V - piece - ahead;
    saidIn_.assign(static_cast<size_t>(V), 0.0f);
    newIn_.assign(static_cast<size_t>(V), 1.0f);
    for (size_t k = 0; k < static_cast<size_t>(H1); ++k) saidIn_[k] = static_cast<float>(said_[k]), newIn_[k] = 0.0f;
    made_.assign(static_cast<size_t>(L), 1.0f);
    std::fill_n(made_.begin(), H, 0.0f);
    known_ = saidMel_;
    before_ = soundMel_;
    for (int b = 0; b < kMels; ++b) {
        std::fill_n(&known_[static_cast<size_t>(b) * L + H], N, 0.0f);
        std::fill_n(&before_[static_cast<size_t>(b + 1) * kSoundFrames - N], N, 0.0f);
    }
    if (!work(error)) return false;
    for (size_t k = static_cast<size_t>(H1); k < static_cast<size_t>(V); ++k) said_[k] = static_cast<int64_t>(std::lround(sane(results_[0][k], 0.0f)));
    for (int b = 0; b < kMels; ++b) {
        float* made = &results_[1][static_cast<size_t>(b) * L + H];
        for (int k = 0; k < N; ++k) made[k] = sane(made[k], kNothing);
        std::copy_n(made, N, &saidMel_[static_cast<size_t>(b) * L + H]);
        std::copy_n(made, N, &soundMel_[static_cast<size_t>(b + 1) * kSoundFrames - N]);
    }
    std::vector<float>& audio = results_[2];
    for (float& v : audio) v = within(v);
    // (The vocoder starts anywhere in a voice's period: lined up, the end of
    // the last piece and the start of this one don't cancel out.)
    const int reach = ahead > 0 ? kReach : 0;
    const float* first = &audio[static_cast<size_t>(kSoundFrames - N) * kFrame - static_cast<size_t>(reach)];
    first += solaOffset(first, tail_.data(), kBlend, 2 * reach);
    const float* last = first + piece * kOutToken;
    out.assign(first, last);
    for (int k = 0; k < kBlend; ++k) {
        const float a = static_cast<float>(k) / kBlend;
        out[static_cast<size_t>(k)] = out[static_cast<size_t>(k)] * a + tail_[static_cast<size_t>(k)] * (1.0f - a);
    }
    next_.assign(last, last + std::max(0, std::min(ahead * kOutToken, kKnown) - reach));
    if (ahead > 0) std::copy_n(last, kBlend, tail_.begin());
    else std::fill(tail_.begin(), tail_.end(), 0.0f);
    return true;
}

void ChatterboxVoice::rest(const float* in, int piece, std::vector<float>& out) {
    for (int k = 0; k < piece * kToken; ++k) unheard_.push_back(std::clamp(sane(in[k], 0.0f), -kLoudest, kLoudest));
    if (const size_t most = static_cast<size_t>(kMostNew) * kToken; unheard_.size() > most) unheard_.erase(unheard_.begin(), unheard_.end() - static_cast<long>(most));
    out.assign(static_cast<size_t>(piece) * kOutToken, 0.0f);
    next_.clear();
    for (int k = 0; k < kBlend; ++k) out[static_cast<size_t>(k)] = tail_[static_cast<size_t>(k)] * (1.0f - static_cast<float>(k) / kBlend);
    std::fill(tail_.begin(), tail_.end(), 0.0f);
}

bool ChatterboxVoice::stayAwake(std::string* error) { return before_.empty() || work(error); }

} // namespace echo::ai
