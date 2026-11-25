#include "palco/PadSynth.h"

#include <algorithm>
#include <cmath>

namespace palco {

namespace {
constexpr double kTwoPi = 6.283185307179586;
constexpr int kTable = 4096;

// Dente de serra com correção polyBLEP (sem serrilhado audível).
inline float polyBlep(double t, double dt) {
    if (t < dt) { t /= dt; return float(t + t - t * t - 1.0); }
    if (t > 1.0 - dt) { t = (t - 1.0) / dt; return float(t * t + t + t + 1.0); }
    return 0.0f;
}
}  // namespace

float PadParams::clampValue(int param, float value) {
    switch (param) {
        case PadAttack: return std::clamp(value, 0.2f, 12.0f);
        case PadOctave: return std::clamp(std::round(value), -1.0f, 1.0f);
        default: return std::clamp(value, 0.0f, 1.0f);
    }
}

float PadSynth::Comb::process(float in, float feedback, float damp) {
    const float out = buf[size_t(pos)];
    store = out * (1.0f - damp) + store * damp;
    buf[size_t(pos)] = in + store * feedback;
    if (++pos >= int(buf.size())) pos = 0;
    return out;
}

float PadSynth::Allpass::process(float in) {
    const float b = buf[size_t(pos)];
    buf[size_t(pos)] = in + b * 0.5f;
    if (++pos >= int(buf.size())) pos = 0;
    return b - in;
}

PadSynth::PadSynth(double sampleRate) : sr_(sampleRate) {
    sine_.resize(kTable + 1);
    for (int i = 0; i <= kTable; ++i) sine_[size_t(i)] = float(std::sin(kTwoPi * i / kTable));
    // Tamanhos do Freeverb (em 44,1 kHz), ajustados à taxa; R um pouco maior para abrir o estéreo.
    const int combs[4] = {1116, 1188, 1277, 1356};
    const int aps[2] = {556, 441};
    const double k = sampleRate / 44100.0;
    for (int i = 0; i < 4; ++i) {
        combL_[i].buf.assign(size_t(combs[i] * k), 0.0f);
        combR_[i].buf.assign(size_t((combs[i] + 23) * k), 0.0f);
    }
    for (int i = 0; i < 2; ++i) {
        apL_[i].buf.assign(size_t(aps[i] * k), 0.0f);
        apR_[i].buf.assign(size_t((aps[i] + 23) * k), 0.0f);
    }
}

void PadSynth::setKey(int key) {
    Voice& cur = voices_[current_];
    if (cur.key == key) return;
    if (cur.gain == 0.0f && cur.target == 0.0f) {
        cur.key = key;
        cur.target = enabled_ ? 1.0f : 0.0f;
        return;
    }
    cur.target = 0.0f;
    current_ = 1 - current_;
    Voice& nv = voices_[current_];
    nv = Voice{};
    nv.key = key;
    nv.target = enabled_ ? 1.0f : 0.0f;
}

void PadSynth::setEnabled(bool enabled) {
    enabled_ = enabled;
    Voice& v = voices_[current_];
    if (v.key < 0) v.key = 0;
    v.target = enabled ? 1.0f : 0.0f;
}

bool PadSynth::silent() const {
    for (const auto& v : voices_)
        if (v.gain != 0.0f || v.target != 0.0f) return false;
    return true;
}

void PadSynth::render(float* L, float* R, int n) {
    // Depois que o pad sai, o reverb ainda soa um pouco; passado isso, não gasta nada.
    if (silent()) {
        if (tail_ > int64_t(sr_ * 6)) return;
        tail_ += n;
        if (tail_ > int64_t(sr_ * 6)) {
            reset();
            return;
        }
    } else {
        tail_ = 0;
    }

    const PadParams& p = params_;
    const float rate = float(1.0 / (double(p[PadAttack]) * sr_));
    const double detuneCents = 3.0 + 14.0 * p[PadWidth];
    const float width = p[PadWidth];
    const float sawMix = p[PadTimbre];
    const float noteGain[kNotes] = {0.7f * p[PadSub], 1.0f, 0.75f, 0.6f, 0.45f * p[PadShimmer]};
    const double ratio[kNotes] = {0.5, 1.0, 1.4983, 2.0, 4.0};
    const double detune[kOsc] = {std::pow(2.0, -detuneCents / 1200.0), 1.0, std::pow(2.0, detuneCents / 1200.0)};
    const double octave = std::pow(2.0, double(p[PadOctave]));
    double inc[2][kNotes][kOsc];
    for (int vi = 0; vi < 2; ++vi) {
        const double root = 130.8128 * std::pow(2.0, double(std::max(0, voices_[vi].key)) / 12.0);  // C3
        for (int k = 0; k < kNotes; ++k)
            for (int o = 0; o < kOsc; ++o) inc[vi][k][o] = root * octave * ratio[k] * detune[o] / sr_;
    }
    const float pan[kOsc] = {-width, 0.0f, width};  // -1 = esquerda
    // Filtro: 120 Hz a ~12 kHz pelo brilho; o movimento varia até 1,5 oitava.
    const double lfoInc = kTwoPi * 0.08 / sr_;
    const float baseCut = float(120.0 * std::pow(2.0, 6.6 * double(p[PadBrightness])));
    const float motion = p[PadMotion];
    const float wet = 0.6f * p[PadAmbience];
    const float dry = 1.0f - 0.35f * p[PadAmbience];

    for (int i = 0; i < n; ++i) {
        float l = 0.0f, r = 0.0f;
        for (int vi = 0; vi < 2; ++vi) {
            Voice& v = voices_[vi];
            if (v.target > v.gain) v.gain = std::min(v.target, v.gain + rate);
            else if (v.target < v.gain) v.gain = std::max(v.target, v.gain - rate);
            if (v.gain == 0.0f) continue;
            for (int k = 0; k < kNotes; ++k) {
                if (noteGain[k] <= 0.0f) continue;
                for (int o = 0; o < kOsc; ++o) {
                    const double dt = inc[vi][k][o];
                    double& ph = v.phase[k][o];
                    const double t = ph;
                    ph += dt;
                    if (ph >= 1.0) ph -= 1.0;
                    const double ti = t * kTable;
                    const int idx = int(ti);
                    const float fr = float(ti - idx);
                    const float s = sine_[size_t(idx)] + (sine_[size_t(idx) + 1] - sine_[size_t(idx)]) * fr;
                    const float saw = float(2.0 * t - 1.0) - polyBlep(t, dt);
                    const float x = (s * (1.0f - sawMix) + saw * sawMix * 0.6f) * noteGain[k] * v.gain;
                    l += x * (1.0f - std::max(0.0f, pan[o]));
                    r += x * (1.0f + std::min(0.0f, pan[o]));
                }
            }
        }
        l *= 0.06f;
        r *= 0.06f;

        // Filtro com LFO (atualiza o corte a cada 32 amostras).
        if ((i & 31) == 0) {
            lfo_ += lfoInc * 32.0;
            if (lfo_ > kTwoPi) lfo_ -= kTwoPi;
            const float target = baseCut * float(std::pow(2.0, 1.5 * motion * std::sin(lfo_)));
            cutoffSmooth_ += (target - cutoffSmooth_) * 0.2f;
        }
        const float f = std::min(0.99f, float(2.0 * std::sin(3.14159265 * std::min<double>(cutoffSmooth_, sr_ * 0.2) / sr_)));
        const float q = 0.9f;  // amortecimento: sem ressonância forte
        // State variable: lp[0] = banda, lp[1] = passa-baixa.
        lpL_[1] += f * lpL_[0];
        lpL_[0] += f * (l - lpL_[1] - q * lpL_[0]);
        lpR_[1] += f * lpR_[0];
        lpR_[0] += f * (r - lpR_[1] - q * lpR_[0]);
        const float fl = lpL_[1], fr = lpR_[1];

        // Reverb.
        float revL = 0.0f, revR = 0.0f;
        if (wet > 0.0f) {
            const float in = (fl + fr) * 0.5f * 0.3f;
            for (int c = 0; c < 4; ++c) {
                revL += combL_[c].process(in, 0.86f, 0.3f);
                revR += combR_[c].process(in, 0.86f, 0.3f);
            }
            for (int a = 0; a < 2; ++a) {
                revL = apL_[a].process(revL);
                revR = apR_[a].process(revR);
            }
        }
        L[i] += fl * dry + revL * wet;
        R[i] += fr * dry + revR * wet;
    }
}

void PadSynth::reset() {
    lpL_[0] = lpL_[1] = lpR_[0] = lpR_[1] = 0.0f;
    for (auto* c : {combL_, combR_})
        for (int i = 0; i < 4; ++i) {
            std::fill(c[i].buf.begin(), c[i].buf.end(), 0.0f);
            c[i].store = 0.0f;
        }
    for (auto* a : {apL_, apR_})
        for (int i = 0; i < 2; ++i) std::fill(a[i].buf.begin(), a[i].buf.end(), 0.0f);
}

}  // namespace palco
