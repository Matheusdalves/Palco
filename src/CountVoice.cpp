#include "palco/CountVoice.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

#include "palco/AudioFile.h"

namespace fs = std::filesystem;

namespace palco {

std::vector<float> prepareCountWord(const std::vector<float>& mono, double sr) {
    if (mono.empty() || sr <= 0) return {};
    float peak = 0.0f;
    for (float v : mono) peak = std::max(peak, std::fabs(v));
    if (peak < 1e-4f) return {};
    // Corta o silêncio das pontas (abaixo de 3% do pico), com 3 ms de folga antes da fala.
    const float thr = peak * 0.03f;
    size_t a = 0, b = mono.size();
    while (a < b && std::fabs(mono[a]) < thr) ++a;
    while (b > a && std::fabs(mono[b - 1]) < thr) --b;
    const size_t pad = size_t(sr * 0.003);
    a = a > pad ? a - pad : 0;
    b = std::min(mono.size(), b + size_t(sr * 0.02));
    // No máximo 0,9 s por palavra (nenhum número demora mais que isso).
    b = std::min(b, a + size_t(sr * 0.9));
    std::vector<float> w(mono.begin() + std::ptrdiff_t(a), mono.begin() + std::ptrdiff_t(b));
    const float g = 0.6f / peak;
    const size_t fin = std::min(w.size() / 2, size_t(sr * 0.002));
    const size_t fout = std::min(w.size() / 2, size_t(sr * 0.015));
    for (size_t i = 0; i < w.size(); ++i) {
        float e = g;
        if (i < fin) e *= float(i) / float(fin);
        if (i + fout > w.size()) e *= float(w.size() - i) / float(fout);
        w[i] *= e;
    }
    return w;
}

bool loadCountVoice(const std::string& folder, CountVoice& out, std::string& error) {
    out = CountVoice{};
    error.clear();
    double rate = 0;
    int loaded = 0;
    for (int n = 1; n <= CountVoice::kMaxNumber; ++n) {
        const fs::path p = fs::u8path(folder) / (std::to_string(n) + ".wav");
        std::error_code ec;
        if (!fs::exists(p, ec)) continue;
        const auto u = p.u8string();
        std::string err;
        auto a = openAudioFile(std::string(u.begin(), u.end()), 48000.0, err);
        if (!a || a->frames <= 0) {
            if (error.empty()) error = std::to_string(n) + ".wav: " + (err.empty() ? "arquivo vazio" : err);
            continue;
        }
        if (rate == 0) rate = a->sampleRate;
        // Todas as palavras na mesma taxa (a da primeira); uma diferente é convertida aqui.
        const std::vector<float> in = readFrames(*a, std::min<int64_t>(a->frames, int64_t(a->sampleRate * 3)));
        const int ch = std::max(1, a->channels);
        std::vector<float> mono(in.size() / size_t(ch));
        for (size_t i = 0; i < mono.size(); ++i) {
            float s = 0;
            for (int c = 0; c < std::min(ch, 2); ++c) s += in[i * size_t(ch) + size_t(c)];
            mono[i] = s / float(std::min(ch, 2));
        }
        if (a->sampleRate != rate) {
            const double k = a->sampleRate / rate;
            std::vector<float> r(size_t(double(mono.size()) / k));
            for (size_t i = 0; i < r.size(); ++i) {
                const double x = double(i) * k;
                const size_t j = size_t(x);
                const float t = float(x - double(j));
                r[i] = mono[j] + (j + 1 < mono.size() ? (mono[j + 1] - mono[j]) * t : 0.0f);
            }
            mono.swap(r);
        }
        out.number[n - 1] = prepareCountWord(mono, rate);
        if (!out.number[n - 1].empty()) ++loaded;
    }
    out.sampleRate = rate > 0 ? rate : 48000.0;
    if (!loaded && error.empty()) error = "nenhum número (1.wav, 2.wav...) na pasta";
    return loaded > 0;
}

}  // namespace palco
