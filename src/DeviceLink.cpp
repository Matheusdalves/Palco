#include "palco/DeviceLink.h"

#include <algorithm>
#include <cmath>

namespace palco {

void DeviceLink::init(int channels, int targetFrames, int capacityFrames) {
    ch_ = std::max(1, channels);
    target_ = std::max(64, targetFrames);
    cap_ = std::max(capacityFrames, target_.load() * 4);
    buf_.assign(size_t(cap_) * size_t(ch_), 0.0f);
    w_ = 0;
    r_ = 0;
    frac_ = 0;
    fillAvg_ = double(target_.load());
    fillPub_ = fillAvg_;
    integ_ = 0;
    primed_ = false;
    ratio_ = 1.0;
    underruns_ = 0;
    overruns_ = 0;
    resetReq_ = false;
}

void DeviceLink::setTarget(int frames) { target_.store(std::clamp(frames, 64, std::max(64, cap_ / 2)), std::memory_order_relaxed); }

void DeviceLink::reset() { resetReq_.store(true, std::memory_order_release); }

int DeviceLink::fill() const { return int(w_.load(std::memory_order_acquire) - r_.load(std::memory_order_acquire)); }

void DeviceLink::push(const float* in, int frames, int stride, int offset) {
    if (buf_.empty()) return;
    int64_t w = w_.load(std::memory_order_relaxed);
    const int64_t r = r_.load(std::memory_order_acquire);
    for (int i = 0; i < frames; ++i) {
        if (w - r >= int64_t(cap_) - 4) {  // cheio (a secundária parou?): descarta o resto
            overruns_.fetch_add(1, std::memory_order_relaxed);
            break;
        }
        float* dst = &buf_[size_t(w % cap_) * size_t(ch_)];
        const float* src = in + size_t(i) * size_t(stride) + size_t(offset);
        for (int c = 0; c < ch_; ++c) dst[c] = src[c];
        ++w;
    }
    w_.store(w, std::memory_order_release);
}

void DeviceLink::pull(float* out, int frames) {
    if (buf_.empty()) {
        std::fill(out, out + size_t(frames) * size_t(ch_), 0.0f);
        return;
    }
    if (resetReq_.exchange(false, std::memory_order_acq_rel)) primed_ = false;
    const int target = target_.load(std::memory_order_relaxed);
    const int64_t w = w_.load(std::memory_order_acquire);
    int64_t r = r_.load(std::memory_order_relaxed);
    int64_t avail = w - r;
    if (!primed_) {  // espera chegar no alvo antes de começar (ou depois de faltar áudio)
        if (avail < target + 2) {
            std::fill(out, out + size_t(frames) * size_t(ch_), 0.0f);
            return;
        }
        r = w - target;  // começa exatamente no alvo
        r_.store(r, std::memory_order_release);
        frac_ = 0;
        fillAvg_ = double(target);
        integ_ = 0;
        primed_ = true;
        avail = target;
    }
    // PI sobre o nível médio do FIFO (normalizado pelo alvo); dt = duração deste bloco
    const double dt = double(frames) / 48000.0;
    fillAvg_ += (double(avail) - fillAvg_) * std::min(1.0, dt / 2.0);
    fillPub_.store(fillAvg_, std::memory_order_relaxed);
    const double err = (fillAvg_ - double(target)) / double(target);
    integ_ = std::clamp(integ_ + err * dt, -2.0, 2.0);
    const double rt = 1.0 + std::clamp(0.0012 * err + 0.00012 * integ_, -0.005, 0.005);
    ratio_.store(rt, std::memory_order_relaxed);
    // reamostragem cúbica (Catmull-Rom): precisa de 1 frame antes e 2 depois
    auto at = [&](int64_t i) -> const float* { return &buf_[size_t(((i % cap_) + cap_) % cap_) * size_t(ch_)]; };
    double pos = frac_;
    for (int i = 0; i < frames; ++i) {
        const int64_t i0 = r + int64_t(pos);
        if (i0 + 2 >= w) {  // faltou áudio: silêncio e volta a encher até o alvo
            std::fill(out + size_t(i) * size_t(ch_), out + size_t(frames) * size_t(ch_), 0.0f);
            underruns_.fetch_add(1, std::memory_order_relaxed);
            primed_ = false;
            r_.store(std::max(r, w - 2), std::memory_order_release);
            frac_ = 0;
            return;
        }
        const float t = float(pos - std::floor(pos));
        const float *pm = at(i0 - 1), *p0 = at(i0), *p1 = at(i0 + 1), *p2 = at(i0 + 2);
        for (int c = 0; c < ch_; ++c) {
            const float a = -0.5f * pm[c] + 1.5f * p0[c] - 1.5f * p1[c] + 0.5f * p2[c];
            const float b = pm[c] - 2.5f * p0[c] + 2.0f * p1[c] - 0.5f * p2[c];
            const float cc = -0.5f * pm[c] + 0.5f * p1[c];
            out[size_t(i) * size_t(ch_) + size_t(c)] = ((a * t + b) * t + cc) * t + p0[c];
        }
        pos += rt;
    }
    const int64_t adv = int64_t(std::floor(pos));
    frac_ = pos - double(adv);
    r_.store(r + adv, std::memory_order_release);
}

}  // namespace palco
