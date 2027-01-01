#include "ai/LoudnessMatch.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace echo::ai {

namespace {
constexpr double kNothing = 1e-7;      // power: -70 dBFS
constexpr double kFirstGuess = 2.5e-3; // -26 dBFS: recordings of speech
constexpr double kSpeech = 0.025;      // -16 dB: softer than this isn't what a level is measured by
constexpr double kLearnFor = 1200.0;   // hundredths of speech
constexpr double kShare = 0.6;         // of them is no louder than the usual
constexpr double kEnough = 8.0;        // so many of them show how loud somebody speaks
constexpr double kSure = 30.0;         // and so many that they speak softly
constexpr double kOther = 6.0;         // 8 dB: so much louder at once is somebody else, or it was a breath before
constexpr double kLowest = -90.0;      // dB
constexpr int kAround = 15;            // hundredths: loudness is the loudest within this
constexpr float kLeeway = 6.0f;        // dB: the voice has a melody of its own
constexpr float kShout = 10.0f;        // dB above the usual: louder than stressed words get
constexpr float kLouder = 9.0f;        // dB at most
constexpr float kNever = 10.0f;        // dB: the voice is never so much louder than what was heard
constexpr int kNear = 3;               // hundredths: the voice may be this early or late
constexpr float kFaint = -38.0f;       // dB against the usual: softer than this is nothing said
constexpr float kRoom = 10.0f;         // dB above the room: nor is what's softer than this
constexpr float kLift = 12.0f;         // dB at most
constexpr float kQuiet = -45.0f;       // dB against the usual: in a room this quiet what's soft is soft speech,
constexpr float kNoisy = -35.0f;       // in one this loud it may as well be noise
constexpr int kSoon = kNear + 4;       // hundredths after a piece that count
constexpr int kBeside = 2;             // hundredths before and after a sound that belong to it
constexpr float kGap = -35.0f;         // dB against the usual: a gap is no louder than this
constexpr float kNobody = -55.0f;      // dB against the usual: in no room is this anybody
constexpr float kHiss = -28.0f;        // dB against the voice's usual: softer than this it is hiss, then
constexpr float kHush = 24.0f;         // dB at most
float db(double power) { return static_cast<float>(10.0 * std::log10(power + 1e-12)); }
} // namespace

void LoudnessMatch::Ear::prepare(double rate) {
    frame = static_cast<int>(std::lround(rate / 100.0));
    // (As loudness meters do, ITU-R BS.1770, but with less of a room's rumble.)
    low.set(designBiquad(FilterType::HighPass, rate, 80.0, 0.7071));
    high.set(designBiquad(FilterType::HighShelf, rate, 1680.0, 0.7071, 4.0));
    low.reset();
    high.reset();
}

double LoudnessMatch::Ear::power(const float* x) {
    double p = 0.0;
    for (int i = 0; i < frame; ++i) {
        const double v = high.process(low.process(x[i]));
        p += v * v;
    }
    return p / frame;
}

void LoudnessMatch::Usual::clear() {
    std::fill(std::begin(weight_), std::end(weight_), 0.0);
    std::fill(std::begin(sum_), std::end(sum_), 0.0);
    now_ = 1.0;
}

void LoudnessMatch::Usual::add(double power) {
    if (power < kNothing) return;
    const auto k = static_cast<size_t>(std::clamp(static_cast<int>(10.0 * std::log10(power) - kLowest), 0, kSteps - 1));
    now_ *= 1.0 + 1.0 / kLearnFor;
    if (now_ > 1e6) {
        for (int i = 0; i < kSteps; ++i) weight_[i] /= now_, sum_[i] /= now_;
        now_ = 1.0;
    }
    weight_[k] += now_;
    sum_[k] += now_ * power;
}

double LoudnessMatch::Usual::power(double guess) const {
    // The loudest that lasted; a cough louder than that counts as much.
    double top = 0.0, count = 0.0;
    for (int k = kSteps - 1; k >= 0 && count < kEnough * now_; --k) {
        if (weight_[k] <= 0.0) continue;
        count += weight_[k];
        top = sum_[k] / weight_[k];
    }
    if (count <= 0.0) return guess;
    // From there down to the one most of what isn't much softer stays below:
    // a shout now and then doesn't move it.
    const auto level = [&](int k) { return weight_[k] > 0.0 ? sum_[k] / weight_[k] : 0.0; };
    double usual = top, all = 0.0;
    for (int again = 0; again < 8; ++again) {
        const double least = usual * kSpeech;
        double below = 0.0, last = 0.0;
        all = 0.0;
        for (int k = 0; k < kSteps; ++k)
            if (level(k) > least) all += weight_[k];
        for (int k = 0; k < kSteps; ++k) {
            const double p = level(k);
            if (p <= least) continue;
            if (below + weight_[k] >= kShare * all) {
                usual = last > 0.0 ? last * std::pow(p / last, (kShare * all - below) / weight_[k]) : p;
                break;
            }
            below += weight_[k];
            last = p;
        }
    }
    // Loud is certain. Soft may be a breath before the first word, and that
    // word would be turned up as if it were as soft: it's believed little by
    // little.
    if (usual < guess) usual = guess * std::pow(usual / guess, std::min(1.0, all / (kSure * now_)));
    return usual;
}

void LoudnessMatch::prepare(double heardRate, double voiceRate, float voice) {
    ear_.prepare(heardRate);
    voiceEar_.prepare(voiceRate);
    heardLevels_.clear();
    voiceLevels_.clear();
    heardUsual_ = kFirstGuess;
    voiceUsual_ = voiceGuess_ = std::max(1e-6, static_cast<double>(voice) * voice);
    reset();
}

void LoudnessMatch::reset() {
    for (Ear* e : {&ear_, &voiceEar_}) e->low.reset(), e->high.reset();
    kept_.assign(kKept, {});
    made_.assign(kAround, 0.0f);
    turned_.assign(kAround, 0.0f);
    heard_ = 0;
    gain_ = 0.0f;
    lift_ = 1.0f;
}

void LoudnessMatch::hear(const float* x, int n, bool speech) {
    for (int done = 0; done + ear_.frame <= n; done += ear_.frame) {
        const double p = ear_.power(x + done);
        kept_[static_cast<size_t>(heard_++ % kKept)] = {static_cast<float>(p), speech};
        if (speech) heardLevels_.add(p);
    }
    const double before = std::exchange(heardUsual_, heardLevels_.power(kFirstGuess));
    if (heardUsual_ > kOther * before) voiceLevels_.clear(); // what the voice made of that doesn't show its usual, either
}

float LoudnessMatch::toKnown() const { return static_cast<float>(std::clamp(std::sqrt(kFirstGuess / std::max(heardUsual_, 1e-12)), 0.1, 100.0)); }

LoudnessMatch::Heard LoudnessMatch::at(long frame) const {
    return frame < 0 || frame >= heard_ || frame < heard_ - kKept ? Heard{} : kept_[static_cast<size_t>(frame % kKept)];
}

void LoudnessMatch::apply(float* y, int n, int ago, const float* next, int more) {
    const int size = voiceEar_.frame, frames = n / size, soon = std::min(more / size, kSoon);
    const long first = heard_ - ago - frames; // what the first of them says was heard then
    for (int k = 0; k < frames; ++k) {
        const double p = voiceEar_.power(y + k * size);
        made_.push_back(static_cast<float>(p));
        // (Only what is said at the usual loudness shows the voice's own.)
        if (const Heard h = at(first + k); h.speech && h.power > heardUsual_ * kSpeech) voiceLevels_.add(p);
    }
    voiceUsual_ = voiceLevels_.power(voiceGuess_);
    const float level = static_cast<float>(std::sqrt(heardUsual_ / voiceUsual_)), usualIn = db(heardUsual_), usualOut = db(voiceUsual_);
    Ear ear = voiceEar_;
    for (int k = 0; k < soon; ++k) made_.push_back(static_cast<float>(ear.power(next + k * size)));
    const int have = static_cast<int>(made_.size());
    // How loud the voice is, moment by moment, against its usual (dB): before
    // the piece, in it and after it.
    said_.clear();
    for (int k = 0; k < kAround; ++k) said_.push_back(db(made_[static_cast<size_t>(k)]) - usualOut + turned_[static_cast<size_t>(k)]);
    gains_.assign(1, gain_);
    for (int k = 0; k < frames; ++k) {
        float in = 0.0f, out = 0.0f;
        for (int d = -kAround; d <= kAround; ++d) {
            in = std::max(in, at(first + k + d).power);
            if (const int j = kAround + k + d; j < have) out = std::max(out, made_[static_cast<size_t>(j)]);
        }
        // How much louder it is than what was heard, each against its usual.
        // (Every change costs a little of how natural it sounds, so there is
        // none while somebody speaks as usual.)
        const float heard = db(in) - usualIn, over = db(out) - usualOut - heard;
        const float change = over > kLeeway ? kLeeway - over : std::clamp(std::min(heard - kShout, -over), 0.0f, kLouder);
        const float target = level * std::pow(10.0f, std::max(change, -60.0f) / 20.0f);
        // (Whatever was learned, a burst it must never be.)
        const float most = std::pow(10.0f, std::min(db(in) + kNever - db(out), 60.0f) / 20.0f);
        gain_ = std::min(gain_ + 0.3f * (target - gain_), most);
        gains_.push_back(gain_);
        turned_.push_back(20.0f * std::log10(gain_ / level + 1e-6f));
        said_.push_back(db(made_[static_cast<size_t>(kAround + k)]) - usualOut + turned_.back());
    }
    for (int k = 0; k < soon; ++k) said_.push_back(db(made_[static_cast<size_t>(kAround + frames + k)]) - usualOut + turned_.back());
    made_.resize(static_cast<size_t>(kAround + frames));

    // What it says much more softly than it was said is lifted. (A burst or a
    // syllable may come a little earlier or later than it was heard; what a
    // moment lacks counts for the ones beside it, too.) Not in a noisy room:
    // there it is noise, mostly, that the voice rightly leaves out.
    const auto loudest = [&](int k, int near) { // around k, a little smoothed
        const auto said = [&](int j) { return said_[static_cast<size_t>(std::clamp(j, 0, static_cast<int>(said_.size()) - 1))]; };
        float most = -200.0f;
        for (int j = k - near; j <= k + near; ++j) most = std::max(most, 0.5f * said(j) + 0.25f * (said(j - 1) + said(j + 1)));
        return most;
    };
    float quietest = 1.0f; // twentieth of a second lately: the room
    for (long i = std::max(0L, heard_ - kKept); i + 5 <= heard_; ++i)
        quietest = std::min(quietest, 0.2f * (at(i).power + at(i + 1).power + at(i + 2).power + at(i + 3).power + at(i + 4).power));
    const float still = db(quietest) - usualIn, room = still + kRoom;
    const float most = kLift * std::clamp((kNoisy - still) / (kNoisy - kQuiet), 0.0f, 1.0f);
    const auto lacks = [&](int k) {
        const float heard = db(at(first + k - kAround).power) - usualIn;
        return heard < std::max(kFaint, room) ? 0.0f : std::clamp(heard - loudest(k, kNear) - kLeeway, 0.0f, most);
    };
    // Where nobody speaks, the voice hisses: a recording is never quite silent,
    // so its example isn't, either. Behind noise removal, where all else is
    // silent, that is heard. So it's turned down there.
    const float gap = std::min(kGap, std::max(room, kNobody));
    const auto hiss = [&](int k) {
        float heard = 0.0f;
        for (int d = -kBeside; d <= kBeside; ++d) heard = std::max(heard, at(first + k - kAround + d).power);
        return std::clamp(0.25f * (gap - db(heard) + usualIn), 0.0f, 1.0f) * std::clamp(2.0f * (kHiss - loudest(k, 1)), 0.0f, kHush);
    };
    changes_.clear();
    for (int k = kAround - 1; k <= kAround + frames + 1; ++k) changes_.push_back(std::max({lacks(k - 1), lacks(k), lacks(k + 1)}) - hiss(k));
    for (int k = 0; k < frames; ++k) {
        const float* c = &changes_[static_cast<size_t>(k)]; // the hundredth before, this one, the next two
        // (From the middle between two hundredths to the next.)
        const float to = std::pow(10.0f, (0.125f * (c[0] + c[3]) + 0.375f * (c[1] + c[2])) / 20.0f);
        const float from = lift_, a = gains_[static_cast<size_t>(k)], b = gains_[static_cast<size_t>(k) + 1];
        for (int i = 0; i < size; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(size);
            y[k * size + i] *= (a + (b - a) * t) * (from + (to - from) * t);
        }
        lift_ = to;
    }
    made_.erase(made_.begin(), made_.end() - kAround);
    turned_.erase(turned_.begin(), turned_.end() - kAround);
}

float LoudnessMatch::activeLevel(const float* x, int n, double rate) {
    Ear ear;
    ear.prepare(rate);
    Usual levels;
    for (int done = 0; done + ear.frame <= n; done += ear.frame) levels.add(ear.power(x + done));
    return static_cast<float>(std::sqrt(levels.power(0.0)));
}

} // namespace echo::ai
