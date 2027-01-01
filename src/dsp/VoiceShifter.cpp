#include "dsp/VoiceShifter.h"

#include <algorithm>
#include <cmath>

#include "core/Simd.h"
#include "dsp/VecMath.h"

namespace echo {

namespace {

constexpr double kLowestHz = 60.0, kHighestHz = 900.0;
constexpr double kUnvoiced = 0.005; // s, half a piece without a pitch
constexpr int kRecent = 4;          // periods a borrowed breath may come from
constexpr double kAhead = 0.05;     // periods a mark may lie after the place it is used for
constexpr double kLeastStep = 16.0; // samples from piece to piece: every one moves on
constexpr double kLeastRise = 0.001; // s, how fast a piece may come in where there is no time for more
constexpr double kTopHz = 2000.0;   // from here up a voice's breath can be heard; from about 4 kHz it is as loud as the harmonics
constexpr float kMostGain = 2.3f;   // see noise(): 20 dB
constexpr float kMoreBreath = 0.25f; // what overlapping pieces take from the breath
constexpr double kShelfHz = 5000.0;  // see setTop()
// With a map: how much each period differs at random from what is right for it,
// in length and level. (People's do by about that much; an even voice sounds
// like a machine.)
constexpr float kUnevenPitch = 0.003f, kUnevenLevel = 0.018f;

// `count` samples of a twice-written ring (`mask` + 1 long) from `start` on, a
// step of `step` apart, by cubic (Catmull-Rom) interpolation.
void read(const std::vector<float>& ring, int64_t mask, double start, double step, float* out, int count) {
    const int64_t whole = static_cast<int64_t>(std::floor(start));
    const float* x = ring.data() + ((whole - 1) & mask);
    const float from = static_cast<float>(start - static_cast<double>(whole)), by = static_cast<float>(step);
    const __m128 half = _mm_set1_ps(0.5f);
    __m128 lane = _mm_setr_ps(0.0f, 1.0f, 2.0f, 3.0f);
    for (int k = 0; k < count; k += 4) { // (out has room for whole groups of four)
        const __m128 p = _mm_add_ps(_mm_set1_ps(from), _mm_mul_ps(lane, _mm_set1_ps(by)));
        const __m128i i = _mm_cvttps_epi32(p);
        const __m128 f = _mm_sub_ps(p, _mm_cvtepi32_ps(i));
        __m128 a = _mm_loadu_ps(x + _mm_cvtsi128_si32(i)), b = _mm_loadu_ps(x + _mm_extract_epi32(i, 1));
        __m128 c = _mm_loadu_ps(x + _mm_extract_epi32(i, 2)), d = _mm_loadu_ps(x + _mm_extract_epi32(i, 3));
        _MM_TRANSPOSE4_PS(a, b, c, d); // now the sample before, the two around, the one after
        const __m128 bc = _mm_sub_ps(b, c);
        // b + f/2 (c - a + f (2a - 5b + 4c - d + f (3 (b - c) + d - a)))
        __m128 y = _mm_add_ps(_mm_add_ps(bc, _mm_add_ps(bc, bc)), _mm_sub_ps(d, a)); // 3 (b - c) + d - a
        const __m128 mid = _mm_sub_ps(_mm_sub_ps(_mm_add_ps(a, a), _mm_mul_ps(_mm_set1_ps(5.0f), b)), _mm_sub_ps(d, _mm_mul_ps(_mm_set1_ps(4.0f), c)));
        y = _mm_add_ps(mid, _mm_mul_ps(f, y));
        y = _mm_add_ps(_mm_sub_ps(c, a), _mm_mul_ps(f, y));
        _mm_storeu_ps(out + k, _mm_add_ps(b, _mm_mul_ps(_mm_mul_ps(half, f), y)));
        lane = _mm_add_ps(lane, _mm_set1_ps(4.0f));
    }
}

} // namespace

void VoiceShifter::prepare(double sampleRate, bool clear) {
    sr_ = sampleRate;
    clear_ = clear;
    hop_ = std::max(16, static_cast<int>(std::lround(sr_ / 750.0)));
    latency_ = static_cast<int>(std::lround(0.021 * sr_));
    longest_ = static_cast<int>(std::ceil(sr_ / (0.95 * kLowestHz))) + 1;
    detector_.prepare(sr_, kLowestHz, kHighestHz);
    // Clear voices: the pitch is at the bottom of a voice. Without the top, it
    // is heard under the hiss of a "z", and from thin microphones.
    dull_.setLowpass(800.0, sr_);
    detector_.setThresholds(0.2f, -60.0f);
    int64_t size = 1;
    while (size < latency_ + (kRecent + 3) * longest_ + 4 * hop_) size <<= 1;
    mask_ = size - 1;
    for (auto& c : split_)
        for (int k = 0; k < 2; ++k) {
            c.low[k].set(designBiquad(FilterType::LowPass, sr_, kTopHz, 0.70710678));
            c.high[k].set(designBiquad(FilterType::HighPass, sr_, kTopHz, 0.70710678));
        }
    topHz_ = 0.0;
    setTop(topDb_);
    for (auto* v : {&in_[0], &in_[1], &mono_}) v->assign(static_cast<size_t>(2 * size) + 8, 0.0f);
    for (auto* v : {&low_[0], &low_[1], &high_[0], &high_[1]}) v->assign(clear_ ? static_cast<size_t>(2 * size) + 8 : 0, 0.0f);
    for (auto* v : {&out_[0], &out_[1], &weight_}) v->assign(static_cast<size_t>(size), 0.0f);
    for (auto* v : {&grain_[0], &grain_[1], &window_, &root_, &a_, &b_}) v->assign(static_cast<size_t>(2 * latency_) + 16, 0.0f);
    half_ = static_cast<int>(std::lround(kUnvoiced * sr_));
    int points = 256; // room for a piece and as much again for the filter to ring out
    while (points < 4 * half_) points <<= 1;
    fft_.prepare(points);
    hann_.resize(static_cast<size_t>(2 * half_) + 1);
    makeHann(hann_.data(), 2 * half_ + 1, false);
    for (auto* v : {&spectrum_[0], &spectrum_[1], &filter_}) v->assign(static_cast<size_t>(points) + 8, 0.0f);
    for (auto* v : {&a_, &b_}) v->resize(std::max(v->size(), static_cast<size_t>(points) + 8), 0.0f);
    for (auto* v : {&power_, &sums_}) v->assign(static_cast<size_t>(points / 2) + 8, 0.0f);
    reset();
}

void VoiceShifter::reset() {
    detector_.reset();
    dull_.reset();
    for (auto& c : split_)
        for (auto* f : {&c.low[0], &c.low[1], &c.high[0], &c.high[1], &c.shelf}) f->reset();
    for (auto* v : {&in_[0], &in_[1], &low_[0], &low_[1], &high_[0], &high_[1], &mono_, &out_[0], &out_[1], &weight_}) std::fill(v->begin(), v->end(), 0.0f);
    now_ = count_ = runStart_ = tracked_ = 0;
    filled_ = hops_ = missed_ = 0;
    voiced_ = running_ = lastVoiced_ = false;
    period_ = heard_ = made_ = 0.0f;
    last_ = -static_cast<double>(latency_);
    used_ = breathUsed_ = -1;
    longer_ = louder_ = 1.0f;
    seed_ = 0x9E3779B9u;
}

void VoiceShifter::setTop(float db) {
    const double hz = std::min(kShelfHz / size_, 0.4 * sr_); // (before the formants move)
    if (std::fabs(db - topDb_) < 0.05f && std::fabs(hz - topHz_) < 0.01 * hz) return;
    topDb_ = db;
    topHz_ = hz;
    for (auto& c : split_) c.shelf.set(designBiquad(FilterType::HighShelf, sr_, hz, 0.7071, db));
}

void VoiceShifter::process(float* const* ch, int numCh, int n) {
    if (numCh > 1 && channels_ == 1) { // mono so far: the same on both sides
        std::copy(in_[0].begin(), in_[0].end(), in_[1].begin());
        std::copy(low_[0].begin(), low_[0].end(), low_[1].begin());
        std::copy(high_[0].begin(), high_[0].end(), high_[1].begin());
        split_[1] = split_[0];
        std::copy(out_[0].begin(), out_[0].end(), out_[1].begin());
    }
    channels_ = std::clamp(numCh, 1, 2);
    const int64_t size = mask_ + 1;
    for (int done = 0; done < n;) {
        const int part = std::min(n - done, hop_ - filled_);
        for (int i = 0; i < part; ++i) {
            const int64_t at = (now_ + i) & mask_;
            float sum = 0.0f;
            for (int c = 0; c < channels_; ++c) {
                float v = ch[c][done + i];
                sum += v;
                if (clear_) {
                    Split& f = split_[c];
                    const float low = f.low[1].process(f.low[0].process(v)), high = f.high[1].process(f.high[0].process(v));
                    low_[c][at] = low_[c][at + size] = low;
                    high_[c][at] = high_[c][at + size] = f.shelf.process(high);
                    v = low + high; // (sounds without a pitch: in phase with the others)
                }
                in_[c][at] = in_[c][at + size] = v;
            }
            sum /= static_cast<float>(channels_);
            mono_[at] = mono_[at + size] = sum;
            detector_.push(clear_ ? dull_.lowpass(sum) : sum);
            // What is due: the pieces that reach here, by how much they overlap.
            const int64_t o = (now_ + i - latency_) & mask_;
            const float share = 1.0f / std::max(weight_[o], 0.5f);
            for (int c = 0; c < channels_; ++c) {
                ch[c][done + i] = out_[c][o] * share;
                out_[c][o] = 0.0f;
            }
            weight_[o] = 0.0f;
        }
        now_ += part;
        filled_ += part;
        done += part;
        if (filled_ == hop_) {
            filled_ = 0;
            if (++hops_ % 2 == 0) listen();
            follow();
            make();
        }
    }
}

// --- the voice as it comes in ----------------------------------------------

void VoiceShifter::listen() {
    detector_.setUsual(target_ > 0.0f ? static_cast<float>(sr_ / own_) : 0.0f);
    const PitchDetector::Result r = detector_.analyze();
    if (r.voiced) {
        missed_ = 0;
        voiced_ = true;
        period_ = r.periodSamples;
        heard_ = r.hz;
        detector_.setPrior(period_);
        track_[tracked_ % kTrack] = r.hz;
        trackAt_[tracked_ % kTrack] = static_cast<double>(now_) - 0.5 * (0.02 * sr_ + period_); // the middle of what it looked at
        ++tracked_;
        return;
    }
    // A gap of up to 10 ms inside a word (a rough period, a click) is passed over.
    ++missed_;
    if (voiced_ && missed_ <= 4 && r.rmsDb > -55.0f) return;
    voiced_ = false;
    heard_ = 0.0f;
    if (missed_ > 20) detector_.setPrior(0.0f);
}

double VoiceShifter::align(double from, double lag, float* likeness) const {
    // Where the period around `from` comes again, near `lag` later (or
    // earlier): the same point of the waveform, to a fraction of a sample.
    // (The loudest sample would jump between similar peaks of a period.)
    const int half = static_cast<int>(period_ * 0.5f), reach = std::max(2, static_cast<int>(period_ * 0.15f));
    const int64_t base = std::llround(from), to = std::llround(from + lag);
    const float* a = mono_.data() + ((base - half) & mask_);
    const float* b = mono_.data() + ((to - reach - half) & mask_);
    const int len = 2 * half + 1;
    float aa = 0.0f;
    double bb = 0.0;
    for (int k = 0; k < len; ++k) aa += a[k] * a[k];
    for (int k = 0; k < len; ++k) bb += static_cast<double>(b[k]) * b[k];
    float score[2 * kReach + 3];
    const int tries = 2 * std::min(reach, kReach) + 1;
    int best = tries / 2;
    float top = -2.0f;
    for (int i = 0; i < tries; ++i) {
        const float* y = b + i;
        float ab = 0.0f;
        for (int k = 0; k < len; ++k) ab += a[k] * y[k];
        score[i] = ab / std::sqrt(static_cast<float>(std::max(bb, 0.0)) * aa + 1e-20f);
        if (score[i] > top) {
            top = score[i];
            best = i;
        }
        bb += static_cast<double>(y[len]) * y[len] - static_cast<double>(y[0]) * y[0];
    }
    double part = 0.0;
    if (best > 0 && best < tries - 1) {
        const double l = score[best - 1], m = score[best], r = score[best + 1], bend = l - 2.0 * m + r;
        if (bend < -1e-9) part = std::clamp(0.5 * (l - r) / bend, -0.5, 0.5);
    }
    if (likeness) *likeness = top;
    return static_cast<double>(to - reach + best) + part + (from - static_cast<double>(base));
}

void VoiceShifter::add(double pos, int run) {
    Mark m;
    m.pos = pos;
    m.period = period_;
    m.run = run;
    if (run > 0) {
        const int half = static_cast<int>(period_ * 0.5f);
        const float* a = mono_.data() + ((std::llround(pos) - half) & mask_);
        const float* b = mono_.data() + ((std::llround(mark(count_ - 1).pos) - half) & mask_);
        float e = 0.0f;
        for (int k = 0; k <= 2 * half; ++k) e += (a[k] - b[k]) * (a[k] - b[k]);
        m.breath = e / static_cast<float>(2 * half + 1);
        if (clear_) findBreath(m, mark(count_ - 1));
    } else {
        runStart_ = count_;
    }
    marks_[static_cast<size_t>(count_++) % kMarks] = m;
}

void VoiceShifter::findBreath(Mark& m, const Mark& before) const {
    // Breath is what the period before doesn't explain, however much louder or
    // softer this one is and even if it comes a little early or late (up here a
    // fraction of a sample matters): x = a y + d y', least squares.
    const int half = static_cast<int>(m.period * 0.5f);
    const int64_t at = std::llround(m.pos), was = std::llround(before.pos);
    float xx = 1e-12f, yy = 1e-12f, xy = 0.0f, dd = 1e-12f, xd = 0.0f;
    for (int c = 0; c < channels_; ++c) {
        const float* x = high_[c].data() + ((at - half) & mask_);
        const float* y = high_[c].data() + ((was - half) & mask_);
        for (int k = 1; k < 2 * half; ++k) xx += x[k] * x[k];
        for (int k = 1; k < 2 * half; ++k) yy += y[k] * y[k];
        for (int k = 1; k < 2 * half; ++k) xy += x[k] * y[k];
        for (int k = 1; k < 2 * half; ++k) dd += (y[k + 1] - y[k - 1]) * (y[k + 1] - y[k - 1]);
        for (int k = 1; k < 2 * half; ++k) xd += x[k] * (y[k + 1] - y[k - 1]);
    }
    const float a = xy / yy, d = xd / dd; // (y' = the samples either side; it is even where y is odd, so the two don't mix)
    const float grown = std::min(std::sqrt(a * a + d * d * dd / yy), 4.0f), most = static_cast<float>(sr_ / 12000.0);
    const double whole = (static_cast<double>(was) - before.pos) - (static_cast<double>(at) - m.pos);
    m.high = xx;
    m.grown = grown;
    m.slip = static_cast<float>(whole) + (a > 0.05f ? std::clamp(2.0f * d / a, -most, most) : 0.0f);
    m.air = std::clamp((xx - xy * xy / yy - xd * xd / dd) / (1.0f + grown * grown), 1e-12f, xx); // (what's left holds the breath of both)
}

void VoiceShifter::startRun() {
    // The first mark: the loudest moment of the newest period, just after a
    // pulse. From there back over the periods that can still be used.
    const double t = period_;
    const int64_t hi = now_ - static_cast<int64_t>(0.65 * t) - 2, lo = hi - static_cast<int64_t>(t);
    int64_t peak = hi;
    float most = -1.0f;
    for (int64_t i = lo; i <= hi; ++i)
        if (const float v = std::fabs(mono_[i & mask_]); v > most) {
            most = v;
            peak = i;
        }
    double before = last_ - t;
    if (count_ > 0) before = std::max(before, mark(count_ - 1).pos + 0.6 * t);
    double back[24];
    int n = 0;
    back[n++] = static_cast<double>(peak);
    while (n < 24 && back[n - 1] - t > before) {
        float like = 0.0f;
        const double p = align(back[n - 1], -t, &like);
        if (!(like > 0.6f)) break;
        back[n++] = p;
    }
    for (int i = n - 1; i >= 0; --i) add(back[i], n - 1 - i);
    running_ = true;
}

void VoiceShifter::follow() {
    if (!voiced_) {
        running_ = false;
        return;
    }
    if (running_ && std::fabs(mark(count_ - 1).period - period_) > 0.3f * period_) running_ = false; // the pitch jumped
    if (!running_) startRun();
    while (mark(count_ - 1).pos + 1.65 * period_ + 4.0 < static_cast<double>(now_)) add(align(mark(count_ - 1).pos, period_, nullptr), mark(count_ - 1).run + 1);
}

// --- the new voice -----------------------------------------------------------

int64_t VoiceShifter::markBefore(double s) const {
    const int64_t oldest = std::max<int64_t>(0, count_ - kMarks);
    for (int64_t i = count_ - 1; i >= oldest; --i)
        if (mark(i).pos <= s + kAhead * mark(i).period) return i;
    return -1;
}

double VoiceShifter::onward(double s, double periods) const {
    // `periods` of the voice's own periods after s, counted from mark to mark.
    int64_t i = markBefore(s);
    if (i < 0) return s + periods * period_;
    for (;;) {
        const Mark& m = mark(i);
        const bool more = i + 1 < count_ && mark(i + 1).run > 0;
        const double d = more ? mark(i + 1).pos - m.pos : static_cast<double>(m.period);
        const double left = 1.0 - (s - m.pos) / d;
        if (!more || periods <= left) return s + periods * d;
        s = mark(i + 1).pos;
        periods -= left;
        ++i;
    }
}

float VoiceShifter::mapped(double at) const {
    // The new voice's pitch at a moment (or the last known before it), from the
    // mean of three readings.
    int64_t i = tracked_ - 1;
    while (i > 0 && i > tracked_ - kTrack && trackAt_[i % kTrack] > at) --i;
    float sum = 0.0f;
    int n = 0;
    for (int64_t k = i; k >= 0 && k > i - 3 && k > tracked_ - kTrack && trackAt_[k % kTrack] > at - 0.03 * sr_; --k, ++n) sum += std::log2(track_[k % kTrack]);
    const float hz = n > 0 ? std::exp2(sum / static_cast<float>(n)) : static_cast<float>(sr_ / period_);
    const auto soft = [](float x, float from, float room) { return x <= from ? x : from + room * std::tanh((x - from) / room); };
    float x = std::log2(hz / own_) * spread_;
    x = soft(x, 0.75f, 0.5f);
    x = -soft(-x, 0.35f, 0.3f);
    return target_ * std::exp2(x);
}

void VoiceShifter::make() {
    // Everything that reaches into the next hop to be played. A piece can be as
    // long as the delay has room for what it reads and what it makes.
    const double due = static_cast<double>(now_ - latency_ + hop_);
    const double room = static_cast<double>(latency_ - hop_ - 4) - kAhead * longest_;
    const double most = room / (1.0 + size_);
    const bool map = target_ > 0.0f, same = !map && std::fabs(pitch_ - 1.0f) < 0.002f, resized = std::fabs(size_ - 1.0f) > 0.002f;
    for (;;) {
        double s = 0.0;
        int64_t own = -1;
        bool alone = false;
        if (lastVoiced_) {
            s = map ? last_ + longer_ * sr_ / mapped(last_) : onward(last_, 1.0 / pitch_);
            own = markBefore(s);
            // After a stretch's last mark the voice has ended, unless the next
            // mark just isn't there yet.
            const bool goesOn = own >= 0 && own + 1 < count_ && mark(own + 1).run > 0;
            const double reach = running_ && own == count_ - 1 ? 2.5 : 0.75;
            if (own < 0 || (!goesOn && s - mark(own).pos > reach * mark(own).period)) {
                own = -1; // the voice has ended
                s = std::min(s, last_ + 0.8 * half_);
            } else if (same && own > used_) {
                s = mark(own).pos; // every period where it was
            } else if (own <= used_ && used_ < count_ && mark(own).run == 0) {
                // The period a word starts with may hold the burst of a "b" or
                // "d", which is to be heard once: the next one stands in for it.
                if (own == used_ && own + 1 < count_ && mark(own + 1).run > 0) ++own;
                else own = used_;
                alone = mark(own).run > 0;
            }
        } else {
            s = last_ + half_;
            // A voice begins: from its first mark on.
            for (int64_t i = std::max(runStart_, count_ - kMarks); i < count_; ++i)
                if (mark(i).pos > last_ + 0.25 * half_) {
                    if (mark(i).pos <= s + 0.25 * half_) {
                        s = mark(i).pos;
                        own = i;
                    }
                    break;
                }
        }
        // A piece fades in from what is played next at the earliest (where a
        // word begins or the pitch jumps, its first half can be too long).
        s = std::max({s, last_ + kLeastStep, static_cast<double>(now_ - latency_) + kLeastRise * sr_});
        if (own >= 0) {
            const Mark& m = mark(own);
            const float hz = map ? mapped(s) : 0.0f;
            const float up = map ? std::clamp(hz * m.period / static_cast<float>(sr_), 0.25f, 6.0f) : pitch_;
            const double whole = m.period / static_cast<double>(size_), half = std::max(8.0, std::min(whole, most));
            const double flat = std::clamp(std::min(whole, m.period / static_cast<double>(up)) - half, 0.0, 0.7 * half);
            if (s - half >= due) return;
            // A higher voice has fewer harmonics, a bigger spread of them more:
            // kept as loud.
            Mix mix;
            mix.own = &m;
            mix.gain = std::sqrt(std::clamp(up / size_, 1.0f, 3.0f));
            if (map) mix.gain *= louder_;
            if (!same && m.run > 0 && !alone) {
                // A period's own breath once, then that of others like it.
                int64_t from = own;
                if (own == used_) {
                    int64_t like[kRecent];
                    int n = 0;
                    for (int64_t i = own; i > own - kRecent && i >= std::max<int64_t>(0, count_ - kMarks) && mark(i).run > 0; --i)
                        if (i != breathUsed_ && mark(i).breath < 2.5f * m.breath && mark(i).breath > 0.4f * m.breath) like[n++] = i;
                    if (n > 0) from = like[random() % static_cast<uint32_t>(n)];
                }
                breathUsed_ = from;
                mix.breath = &mark(from);
                // Breaths overlap without adding up as the periods do. This much
                // of what differs, with the breath left in what is shared,
                // keeps the breath as loud as it was.
                const float overlap = static_cast<float>(std::max(0.5, half * up / m.period)), loud = mix.gain * mix.gain;
                if (!clear_) {
                    mix.breathGain = std::sqrt(std::max(0.25f, 2.0f * overlap - 0.75f * loud));
                } else {
                    mix.newer = static_cast<float>(std::clamp((s - m.pos) / m.period, 0.0, 1.0));
                    const Mark& b = *mix.breath;
                    mix.borrowed = std::min(breathLevel_, 1.0f);
                    mix.extra = kMoreBreath + 2.0f * std::max(breathLevel_ - 1.0f, 0.0f);
                    const float own = 1.0f - mix.borrowed, air = std::min(b.air / (b.high + 1e-12f), 1.0f);
                    const float breath = 0.5f * own * own + mix.borrowed * mix.borrowed * (1.0f + 2.0f * mix.extra * (1.0f + mix.extra));
                    mix.top = std::sqrt(std::clamp(m.high / (b.high + 1e-12f), 0.1f, 10.0f) / (1.0f - air + air * breath));
                }
            }
            piece(s, half, flat, mix);
            if (map) {
                made_ = hz;
                longer_ = 1.0f + kUnevenPitch * bell();
                louder_ = 1.0f + kUnevenLevel * bell();
            }
            used_ = own;
            lastVoiced_ = true;
        } else {
            if (s - half_ >= due) return;
            s = std::round(s);
            if (resized) noise(static_cast<int64_t>(s));
            else piece(s, half_, 0.0, {});
            made_ = 0.0f;
            lastVoiced_ = false;
        }
        last_ = s;
    }
}

void VoiceShifter::piece(double at, double half, double flat, const Mix& mix) {
    const int64_t middle = std::llround(at);
    const double part = at - static_cast<double>(middle);
    const int n = static_cast<int>(half) + 1, count = 2 * n + 1;
    const double before = (n + part) * size_; // of the source, from the piece's first sample to its middle

    // Hann windows (with a flat top where the delay has no room for two whole
    // periods): pieces that match add up to an even level. Where they don't
    // match (breath), the square root does that.
    // Neither side is longer than what is still to be played and what has come
    // in by now: where a word begins, a period can be asked for a little early.
    const double rise = std::clamp(at - static_cast<double>(now_ - latency_), 1.0, half), risen = std::min(flat, 0.7 * rise);
    const double fall = std::clamp((static_cast<double>(now_ - 3) - (mix.own ? mix.own->pos : at)) / size_, 1.0, half), falling = std::min(flat, 0.7 * fall);
    const auto slope = [&](double middleOf, double from, double to) { // for samples from .. to around the middle
        const double angle = kPiD / (to - from), turn = 2.0 * std::cos(angle);
        int k = std::max(0, static_cast<int>(std::ceil(n + part + from)));
        const int end = std::min(count, static_cast<int>(std::ceil(n + part + to)));
        double c1 = std::cos(angle * (k - n - part - middleOf)), c0 = std::cos(angle * (k - 1 - n - part - middleOf));
        for (; k < end; ++k) {
            window_[k] = static_cast<float>(std::max(0.0, 0.5 + 0.5 * c1)); // (rounding can leave it just below 0)
            const double c2 = turn * c1 - c0;
            c0 = c1;
            c1 = c2;
        }
    };
    std::fill(window_.begin(), window_.begin() + count, 0.0f);
    slope(-risen, -rise, -risen);
    for (int k = std::max(0, static_cast<int>(std::ceil(n + part - risen))); k < n + part + falling; ++k) window_[k] = 1.0f;
    slope(falling, falling, fall);
    for (int k = 0; k < count; ++k) root_[k] = std::sqrt(window_[k]);

    const auto oneBefore = [&](const Mark* m) { return m == marks_ ? marks_ + kMarks - 1 : m - 1; };
    const Mark *own = mix.own, *breath = mix.breath;
    for (int c = 0; c < channels_; ++c) {
        float* g = grain_[c].data();
        if (breath && clear_) {
            // Below kTopHz a period turns into the next; above, it is all from
            // one of the last few, or with less breath wanted partly from what
            // two in a row share.
            const float newer = mix.newer;
            read(low_[c], mask_, own->pos - before, size_, g, count);
            read(low_[c], mask_, oneBefore(own)->pos - before, size_, a_.data(), count);
            for (int k = 0; k < count; ++k) g[k] = newer * g[k] + (1.0f - newer) * a_[k];
            double late = 0.0;
            for (const Mark* m = own; m != breath; m = oneBefore(m)) late += m->slip;
            read(high_[c], mask_, breath->pos + late - before, size_, a_.data(), count);
            read(high_[c], mask_, oneBefore(breath)->pos + late + breath->slip - before, size_, b_.data(), count);
            const float one = mix.top * mix.borrowed * (1.0f + mix.extra), other = mix.top * mix.borrowed * mix.extra * breath->grown;
            for (int k = 0; k < count; ++k) g[k] += one * a_[k] - other * b_[k];
            if (mix.borrowed < 1.0f) {
                read(high_[c], mask_, own->pos - before, size_, a_.data(), count);
                read(high_[c], mask_, oneBefore(own)->pos + own->slip - before, size_, b_.data(), count);
                const float half = 0.5f * mix.top * (1.0f - mix.borrowed);
                for (int k = 0; k < count; ++k) g[k] += half * (a_[k] + b_[k]);
            }
            for (int k = 0; k < count; ++k) g[k] *= mix.gain * window_[k];
            continue;
        }
        read(in_[c], mask_, (own ? own->pos : at) - before, size_, g, count);
        if (!breath) {
            for (int k = 0; k < count; ++k) g[k] *= mix.gain * window_[k];
            continue;
        }
        // What two periods in a row share, and what differs between two.
        read(in_[c], mask_, oneBefore(own)->pos - before, size_, a_.data(), count);
        const float same = 0.5f * mix.gain, differs = 0.5f * mix.breathGain;
        if (own == breath) {
            for (int k = 0; k < count; ++k) g[k] = same * window_[k] * (g[k] + a_[k]) + differs * root_[k] * (g[k] - a_[k]);
        } else {
            for (int k = 0; k < count; ++k) g[k] = same * window_[k] * (g[k] + a_[k]);
            read(in_[c], mask_, breath->pos - before, size_, a_.data(), count);
            read(in_[c], mask_, oneBefore(breath)->pos - before, size_, b_.data(), count);
            for (int k = 0; k < count; ++k) g[k] += differs * root_[k] * (a_[k] - b_[k]);
        }
    }
    // Into the ring, in up to two parts. (What should have been heard already
    // is left out: it would come round again.)
    int k = static_cast<int>(std::clamp<int64_t>(now_ - latency_ - (middle - n), 0, count));
    int64_t o = (middle - n + k) & mask_;
    while (k < count) {
        const int len = static_cast<int>(std::min<int64_t>(count - k, mask_ + 1 - o));
        for (int c = 0; c < channels_; ++c)
            for (int i = 0; i < len; ++i) out_[c][o + i] += grain_[c][k + i];
        for (int i = 0; i < len; ++i) weight_[o + i] += window_[k + i];
        k += len;
        o = 0;
    }
}

void VoiceShifter::noise(int64_t at) {
    // One piece of a sound without a pitch, with its formants moved: how its
    // energy lies over the frequencies (smoothed, so only the broad shape) is
    // compared with the same shape stretched, and a filter makes the one into
    // the other. The filter never answers before it is asked (minimum phase):
    // nothing is heard ahead of a burst.
    const int n = fft_.size(), bins = n / 2 + 1, size = 2 * half_ + 1;
    const int64_t from = at - half_;
    const auto toRing = [&](std::vector<float>& ring, const float* x, int count) {
        int k = static_cast<int>(std::clamp<int64_t>(now_ - latency_ - from, 0, count)); // (what is over is over)
        for (int64_t o = (from + k) & mask_; k < count; o = 0) {
            const int len = static_cast<int>(std::min<int64_t>(count - k, mask_ + 1 - o));
            for (int i = 0; i < len; ++i) ring[o + i] += x[k + i];
            k += len;
        }
    };
    // (Fading in from what is played next at the earliest, as in piece().)
    const float* window = hann_.data();
    const int over = std::max(0, static_cast<int>(now_ - latency_ - from));
    if (over > 0) {
        std::copy(hann_.begin(), hann_.end(), window_.begin());
        for (int k = 0; k < half_; ++k)
            window_[k] = k <= over ? 0.0f : 0.5f - 0.5f * static_cast<float>(std::cos(kPiD * (k - over) / (half_ - over)));
        window = window_.data();
    }
    std::fill(power_.begin(), power_.end(), 0.0f);
    for (int c = 0; c < channels_; ++c) {
        const float* x = in_[c].data() + (from & mask_);
        for (int k = 0; k < size; ++k) a_[k] = window[k] * x[k];
        std::fill(a_.begin() + size, a_.begin() + n, 0.0f);
        fft_.forward(a_.data(), spectrum_[c].data());
        const float* s = spectrum_[c].data();
        for (int k = 0; k < bins; ++k) power_[k] += s[2 * k] * s[2 * k] + s[2 * k + 1] * s[2 * k + 1];
    }
    toRing(weight_, window, size);
    // The broad shape: averages over 100 Hz either side and more further up,
    // twice. (Wider ones move the formants less than asked, narrower ones
    // would take the harmonics of a high voice for formants.)
    const float perBin = static_cast<float>(sr_ / n);
    float loudest = 0.0f;
    for (int pass = 0; pass < 2; ++pass) {
        double sum = 0.0;
        for (int k = 0; k < bins; ++k) {
            sums_[k] = static_cast<float>(sum);
            sum += power_[k];
        }
        sums_[bins] = static_cast<float>(sum);
        if (sum < 1e-9) return; // silence
        for (int k = 0; k < bins; ++k) {
            const int wide = static_cast<int>(100.0f / perBin + 0.03f * static_cast<float>(k)) + 1;
            const int lo = std::max(0, k - wide), hi = std::min(bins, k + wide + 1);
            power_[k] = (sums_[hi] - sums_[lo]) / static_cast<float>(hi - lo);
            loudest = std::max(loudest, power_[k]);
        }
    }
    const float least = 1e-9f * loudest + 1e-20f;
    for (int k = 0; k < bins + 3; k += 4) {
        const __m128 v = _mm_add_ps(_mm_max_ps(_mm_loadu_ps(power_.data() + k), _mm_setzero_ps()), _mm_set1_ps(least));
        _mm_storeu_ps(power_.data() + k, vec::log(v));
    }
    // The filter, as the logarithm of its gain; then its phase. (Going up:
    // where a sound ends, as at 8 kHz from a Bluetooth headset, there is
    // nothing to raise, so 20 dB at most.)
    const float level = std::log(size_), most = size_ > 1.0f ? kMostGain : 100.0f;
    for (int k = 0; k < bins; ++k) {
        const float p = std::min(static_cast<float>(k) / size_, static_cast<float>(bins - 1)); // where this came from
        const int i = std::min(static_cast<int>(p), bins - 2);
        filter_[2 * k] = std::min(0.5f * (power_[i] + (p - static_cast<float>(i)) * (power_[i + 1] - power_[i]) - power_[k] - level), most);
        filter_[2 * k + 1] = 0.0f;
    }
    fft_.inverse(filter_.data(), b_.data());
    for (int k = 1; k < n / 2; ++k) b_[k] *= 2.0f;
    std::fill(b_.begin() + n / 2 + 1, b_.begin() + n, 0.0f);
    fft_.forward(b_.data(), filter_.data());
    for (int k = 0; k < bins; k += 2) {
        const __m128 v = _mm_loadu_ps(filter_.data() + 2 * k);
        __m128 s, c;
        vec::sincos(_mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 1, 1)), s, c);
        const __m128 g = vec::exp(_mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 0, 0)));
        _mm_storeu_ps(filter_.data() + 2 * k, _mm_mul_ps(g, _mm_blend_ps(c, s, 0b1010)));
    }
    for (int c = 0; c < channels_; ++c) {
        float* s = spectrum_[c].data();
        for (int k = 0; k < bins; ++k) {
            const float re = s[2 * k], im = s[2 * k + 1], a = filter_[2 * k], b = filter_[2 * k + 1];
            s[2 * k] = re * a - im * b;
            s[2 * k + 1] = re * b + im * a;
        }
        fft_.inverse(s, a_.data());
        // A filter that rings on for longer than there is room breaks off at
        // the end and comes round to the front: faint, but not at once.
        const int soft = half_ / 5;
        for (int k = 0; k < soft; ++k) {
            const float g = static_cast<float>(k) / static_cast<float>(soft);
            a_[over + k] *= g;
            a_[n - 1 - k] *= g;
        }
        toRing(out_[c], a_.data(), n);
    }
}

} // namespace echo
