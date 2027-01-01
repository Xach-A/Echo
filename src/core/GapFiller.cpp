#include "core/GapFiller.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace echo {

void GapFiller::prepare(int channels, double sampleRate) {
    ch_ = std::max(1, channels);
    const double sr = sampleRate > 0 ? sampleRate : 48000.0;
    auto frames = [sr](double seconds) { return std::max(1, static_cast<int>(seconds * sr + 0.5)); };
    minLag_ = frames(0.0025); // 400 Hz
    maxLag_ = frames(0.015);  // 67 Hz
    match_ = frames(0.008);
    decim_ = std::max(1, static_cast<int>(sr / 12000.0 + 0.5));
    hist_ = 2 * maxLag_ + match_ + 8 * decim_;
    hold_ = frames(0.010);
    fade_ = frames(0.030);
    blend_ = frames(0.003);
    settle_ = frames(0.0015);
    ring_.assign(static_cast<size_t>(hist_) * ch_, 0.0f);
    tail_.assign(ring_.size(), 0.0f);
    mono_.assign(static_cast<size_t>(hist_ / decim_) + 1, 0.0f);
    loop_.assign(static_cast<size_t>(maxLag_ + 8 * decim_) * ch_, 0.0f);
    step_.assign(static_cast<size_t>(ch_), 0.0f);
    reset();
}

void GapFiller::reset() {
    std::fill(ring_.begin(), ring_.end(), 0.0f);
    ringPos_ = 0;
    seen_ = 0;
    pos_ = blendPos_ = 0;
    state_ = State::Idle;
}

void GapFiller::remember(const float* x, int frames) {
    if (hist_ <= 0) return;
    if (frames > hist_) {
        x += static_cast<size_t>(frames - hist_) * ch_;
        frames = hist_;
    }
    const int first = std::min(frames, hist_ - static_cast<int>(ringPos_));
    std::memcpy(ring_.data() + ringPos_ * ch_, x, sizeof(float) * static_cast<size_t>(first) * ch_);
    if (frames > first)
        std::memcpy(ring_.data(), x + static_cast<size_t>(first) * ch_, sizeof(float) * static_cast<size_t>(frames - first) * ch_);
    ringPos_ = (ringPos_ + static_cast<size_t>(frames)) % static_cast<size_t>(hist_);
    seen_ = std::min(seen_ + static_cast<size_t>(frames), static_cast<size_t>(hist_));
}

// Finds the period to repeat and builds one loop of it.
void GapFiller::start() {
    state_ = State::Filling;
    pos_ = 0;
    // History in order, newest frame last.
    const size_t firstFrames = static_cast<size_t>(hist_) - ringPos_;
    std::memcpy(tail_.data(), ring_.data() + ringPos_ * ch_, sizeof(float) * firstFrames * ch_);
    std::memcpy(tail_.data() + firstFrames * ch_, ring_.data(), sizeof(float) * ringPos_ * ch_);

    const int nd = hist_ / decim_;
    const int offset = hist_ - nd * decim_; // the last decimated frame ends at the newest one
    double power = 0.0;
    for (int i = 0; i < nd; ++i) {
        float s = 0.0f;
        const float* f = tail_.data() + static_cast<size_t>(offset + i * decim_) * ch_;
        for (int k = 0; k < decim_ * ch_; ++k) s += f[k];
        s /= static_cast<float>(decim_ * ch_);
        mono_[static_cast<size_t>(i)] = s;
        power += static_cast<double>(s) * s;
    }
    silent_ = seen_ < static_cast<size_t>(minLag_ * 2) || power < 1e-9 * nd; // below about -90 dBFS
    periodic_ = false;
    lag_ = maxLag_ - maxLag_ % decim_;
    if (silent_) return;

    // Best normalised match between the last few milliseconds and the same
    // stretch one lag earlier.
    const int m = match_ / decim_;
    const float* ref = mono_.data() + nd - m;
    double eRef = 1e-12;
    for (int i = 0; i < m; ++i) eRef += static_cast<double>(ref[i]) * ref[i];
    double best = 0.0;
    int bestLag = 0;
    for (int lag = std::max(1, minLag_ / decim_); lag <= maxLag_ / decim_; ++lag) {
        const float* c = ref - lag;
        double xy = 0.0, yy = 1e-12;
        for (int i = 0; i < m; ++i) {
            xy += static_cast<double>(ref[i]) * c[i];
            yy += static_cast<double>(c[i]) * c[i];
        }
        const double r = xy / std::sqrt(eRef * yy);
        if (r > best + 0.01) { // prefer the shorter of two equal matches
            best = r;
            bestLag = lag;
        }
    }
    if (best >= 0.5 && bestLag > 0) {
        periodic_ = true;
        // Refine on the full-rate signal.
        const int centre = bestLag * decim_;
        double fine = -1e30;
        const float* end = tail_.data() + static_cast<size_t>(hist_ - match_) * ch_;
        for (int lag = std::max(minLag_, centre - decim_); lag <= std::min(maxLag_ + decim_, centre + decim_); ++lag) {
            const float* c = end - static_cast<size_t>(lag) * ch_;
            double xy = 0.0, yy = 1e-12;
            for (int i = 0; i < match_ * ch_; ++i) {
                xy += static_cast<double>(end[i]) * c[i];
                yy += static_cast<double>(c[i]) * c[i];
            }
            const double r = xy / std::sqrt(yy);
            if (r > fine) {
                fine = r;
                lag_ = lag;
            }
        }
    }

    // One loop: the last `lag_` frames, whose end is blended towards what came
    // before them so the loop has no seam.
    const float* src = tail_.data() + static_cast<size_t>(hist_ - lag_) * ch_;
    std::memcpy(loop_.data(), src, sizeof(float) * static_cast<size_t>(lag_) * ch_);
    const int seam = std::min(settle_, lag_ / 4);
    const float* before = src - static_cast<size_t>(seam) * ch_;
    for (int i = 0; i < seam; ++i) {
        const float w = static_cast<float>(i + 1) / static_cast<float>(seam + 1);
        float* d = loop_.data() + static_cast<size_t>(lag_ - seam + i) * ch_;
        for (int c = 0; c < ch_; ++c) d[c] += (before[static_cast<size_t>(i) * ch_ + c] - d[c]) * w;
    }
    // The first repeated frame follows frame hist-lag-1; what was really
    // played last is frame hist-1. The difference is faded out.
    for (int c = 0; c < ch_; ++c)
        step_[static_cast<size_t>(c)] = tail_[static_cast<size_t>(hist_ - 1) * ch_ + c] - src[-ch_ + c];
}

float GapFiller::envelope(int pos) const {
    const int hold = periodic_ ? hold_ : hold_ / 2;
    const int fade = periodic_ ? fade_ : fade_ / 2;
    if (pos < hold) return 1.0f;
    if (pos >= hold + fade) return 0.0f;
    return 1.0f - static_cast<float>(pos - hold) / static_cast<float>(fade);
}

void GapFiller::continuation(float* out, int frames) {
    for (int i = 0; i < frames; ++i, ++pos_) {
        const float env = silent_ ? 0.0f : envelope(pos_);
        float* d = out + static_cast<size_t>(i) * ch_;
        if (env <= 0.0f) { // faded out (and pos_ stays: a gap can last for hours)
            std::memset(d, 0, sizeof(float) * static_cast<size_t>(frames - i) * ch_);
            return;
        }
        const float* s = loop_.data() + static_cast<size_t>(pos_ % lag_) * ch_;
        const float st = pos_ < settle_ ? 1.0f - static_cast<float>(pos_ + 1) / static_cast<float>(settle_ + 1) : 0.0f;
        for (int c = 0; c < ch_; ++c) d[c] = (s[c] + step_[static_cast<size_t>(c)] * st) * env;
    }
}

void GapFiller::fill(float* x, int frames) {
    if (frames <= 0) return;
    if (hist_ <= 0) {
        std::memset(x, 0, sizeof(float) * static_cast<size_t>(frames) * std::max(1, ch_));
        return;
    }
    // A new gap starts from what was played last, even while still blending
    // out of the previous one.
    if (state_ != State::Filling) start();
    continuation(x, frames);
    remember(x, frames);
}

void GapFiller::markJump() {
    if (hist_ <= 0 || state_ == State::Filling) return;
    start();
}

int GapFiller::alignFrames() const {
    if (state_ != State::Filling || silent_ || !periodic_ || pos_ == 0 || lag_ <= 0) return 0;
    const int rest = pos_ % lag_;
    if (rest == 0) return 0;
    const int need = lag_ - rest;
    return envelope(pos_ + need) > 0.4f ? need : 0;
}

void GapFiller::pass(float* x, int frames) {
    if (frames <= 0 || hist_ <= 0) return;
    if (state_ == State::Filling) {
        state_ = State::Blending;
        blendPos_ = 0;
    }
    if (state_ == State::Blending) {
        const int n = std::min(frames, blend_ - blendPos_);
        float tmp[8 * 64];
        for (int done = 0; done < n;) {
            const int k = std::min({n - done, 64, static_cast<int>(sizeof(tmp) / sizeof(float)) / ch_});
            if (k <= 0) break; // more than 512 channels: no blending
            continuation(tmp, k);
            for (int i = 0; i < k; ++i) {
                const float w = static_cast<float>(blendPos_ + i + 1) / static_cast<float>(blend_ + 1);
                float* d = x + static_cast<size_t>(done + i) * ch_;
                for (int c = 0; c < ch_; ++c) d[c] = tmp[i * ch_ + c] * (1.0f - w) + d[c] * w;
            }
            blendPos_ += k;
            done += k;
        }
        if (blendPos_ >= blend_) state_ = State::Idle;
    }
    remember(x, frames);
}

} // namespace echo
