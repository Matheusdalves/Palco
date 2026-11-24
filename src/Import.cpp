#include "palco/Import.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <regex>

#include "palco/Song.h"

namespace palco {

namespace {

// Minúsculas e sem acentos (entrada em UTF-8).
std::string normalize(const std::string& in) {
    static const struct { const char* from; char to; } map[] = {
        {"á", 'a'}, {"à", 'a'}, {"â", 'a'}, {"ã", 'a'}, {"ä", 'a'}, {"é", 'e'}, {"ê", 'e'}, {"è", 'e'},
        {"í", 'i'}, {"î", 'i'}, {"ó", 'o'}, {"ô", 'o'}, {"õ", 'o'}, {"ö", 'o'}, {"ú", 'u'}, {"ü", 'u'},
        {"ç", 'c'}, {"ñ", 'n'}, {"Á", 'a'}, {"À", 'a'}, {"Â", 'a'}, {"Ã", 'a'}, {"É", 'e'}, {"Ê", 'e'},
        {"Í", 'i'}, {"Ó", 'o'}, {"Ô", 'o'}, {"Õ", 'o'}, {"Ú", 'u'}, {"Ç", 'c'}, {"Ñ", 'n'}};
    std::string s;
    for (size_t i = 0; i < in.size();) {
        bool replaced = false;
        if (static_cast<unsigned char>(in[i]) >= 0x80) {
            for (const auto& m : map) {
                const size_t len = std::char_traits<char>::length(m.from);
                if (in.compare(i, len, m.from) == 0) {
                    s += m.to;
                    i += len;
                    replaced = true;
                    break;
                }
            }
        }
        if (!replaced) {
            const char c = in[i++];
            s += (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
        }
    }
    return s;
}

bool hasWord(const std::string& s, const char* word) {
    // Palavra inteira ou começo de palavra (ex.: "guitarras" casa com "guitarra").
    // Palavras curtas (até 3 letras) precisam ser inteiras: "eg" não casa com "egito".
    const std::string w = word;
    for (size_t p = s.find(w); p != std::string::npos; p = s.find(w, p + 1)) {
        const bool startOk = p == 0 || !std::isalpha(static_cast<unsigned char>(s[p - 1]));
        const size_t e = p + w.size();
        const bool endOk = w.size() > 3 || e >= s.size() || !std::isalpha(static_cast<unsigned char>(s[e]));
        if (startOk && endOk) return true;
    }
    return false;
}

}  // namespace

StemRole classifyStem(const std::string& fileName) {
    std::string s = normalize(fileName);
    if (auto dot = s.find_last_of('.'); dot != std::string::npos && s.size() - dot <= 5) s.resize(dot);
    auto any = [&](std::initializer_list<const char*> words) {
        for (const char* w : words)
            if (hasWord(s, w)) return true;
        return false;
    };
    if (any({"click", "clique", "metronomo", "metronome", "clk"})) return {BusClick, "Click"};
    if (any({"guia", "guide", "cue", "cues", "guias", "contagem", "count", "voice cue"})) return {BusGuide, "Guia"};
    if (any({"pad", "ambiente", "ambience", "drone", "atmos", "colchao"})) return {BusPad, "Pad"};
    if (any({"bateria", "drum", "kick", "bumbo", "snare", "caixa", "perc", "hat", "toms", "overhead",
             "loop", "bpm loop", "cajon"}))
        return {BusBand, "Bateria"};
    if (any({"baixo", "bass", "sub", "contrabaixo"})) return {BusBand, "Baixo"};
    if (any({"guitarra", "guitar", "gtr", "violao", "acoustic", "eg", "ag", "electric"})) return {BusBand, "Guitarras"};
    if (any({"teclado", "keys", "piano", "synth", "sintetizador", "organ", "orgao", "rhodes", "wurli", "kb"}))
        return {BusBand, "Teclas"};
    if (any({"voz", "vozes", "vocal", "vox", "bgv", "coro", "choir", "backing", "back"})) return {BusBand, "Vozes"};
    if (any({"cordas", "strings", "violino", "cello", "orquestra", "orchestra"})) return {BusBand, "Cordas"};
    if (any({"metais", "brass", "sopro", "horns", "trompete", "sax"})) return {BusBand, "Metais"};
    return {BusBand, "Outros"};
}

int keyFromText(const std::string& text) {
    const std::string s = normalize(text);
    static const std::regex patterns[] = {
        std::regex(R"((?:^|[^a-z])(?:tom|key|tono)\s*[:=]?\s*([a-g])([#b]?)(m?)(?:[^a-z]|$))"),
        std::regex(R"([\[\(]\s*([a-g])([#b]?)(m?)\s*[\]\)])"),
        std::regex(R"((?:^|\s|_|-)([a-g])([#b]?)(m?)(?:\s*-|\s*_|$))"),
    };
    for (const auto& re : patterns) {
        std::smatch m;
        if (std::regex_search(s, m, re)) {
            std::string k = m[1].str();
            k[0] = char(k[0] - 'a' + 'A');
            return parseKey(k + m[2].str());
        }
    }
    return -1;
}

double bpmFromText(const std::string& text) {
    static const std::regex re(R"((\d{2,3}(?:[\.,]\d+)?)\s*bpm)");
    const std::string s = normalize(text);
    std::smatch m;
    if (!std::regex_search(s, m, re)) return 0.0;
    std::string n = m[1].str();
    std::replace(n.begin(), n.end(), ',', '.');
    const double bpm = std::atof(n.c_str());
    return (bpm >= 30 && bpm <= 300) ? bpm : 0.0;
}

ClickAnalysis analyzeClick(const float* samples, int64_t frames, int channels, double sr) {
    ClickAnalysis out;
    if (frames <= 0 || channels <= 0) return out;
    float peak = 0.0f;
    for (int64_t i = 0; i < frames * channels; ++i) peak = std::max(peak, std::fabs(samples[i]));
    if (peak <= 0.0f) return out;

    // Detecta inícios de click: passa do limiar depois de um tempo em silêncio relativo.
    const float threshold = peak * 0.3f;
    const int64_t refractory = int64_t(sr * 0.15);  // até 400 bpm
    struct Onset { int64_t frame; float level; };
    std::vector<Onset> onsets;
    int64_t last = -refractory;
    for (int64_t f = 0; f < frames; ++f) {
        float v = 0.0f;
        for (int c = 0; c < channels; ++c) v = std::max(v, std::fabs(samples[f * channels + c]));
        if (v >= threshold && f - last >= refractory) {
            // nível do click: pico nos próximos 20 ms
            float lvl = 0.0f;
            for (int64_t g = f; g < std::min(frames, f + int64_t(sr * 0.02)); ++g)
                for (int c = 0; c < channels; ++c) lvl = std::max(lvl, std::fabs(samples[g * channels + c]));
            onsets.push_back({f, lvl});
            last = f;
        }
    }
    if (onsets.size() < 4) return out;

    std::vector<int64_t> gaps;
    for (size_t i = 1; i < onsets.size(); ++i) gaps.push_back(onsets[i].frame - onsets[i - 1].frame);
    std::vector<int64_t> sorted = gaps;
    std::nth_element(sorted.begin(), sorted.begin() + std::ptrdiff_t(sorted.size() / 2), sorted.end());
    const double median = double(sorted[sorted.size() / 2]);

    // Média dos intervalos próximos da mediana para ganhar precisão.
    double sum = 0.0;
    int n = 0;
    for (int64_t g : gaps)
        if (std::fabs(double(g) - median) < median * 0.1) { sum += double(g); ++n; }
    double bpm = 60.0 * sr / (sum / n);
    const double rounded = std::round(bpm);
    bpm = std::fabs(bpm - rounded) < 0.15 ? rounded : std::round(bpm * 10.0) / 10.0;
    out.bpm = bpm;
    out.firstBeat = onsets.front().frame;

    // Compasso pelo acento: procura o período (2..7) em que os clicks fortes se repetem.
    float maxLvl = 0.0f, minLvl = peak;
    for (const auto& o : onsets) { maxLvl = std::max(maxLvl, o.level); minLvl = std::min(minLvl, o.level); }
    if (maxLvl > minLvl * 1.15f) {
        // Só o nível mais forte conta como tempo 1. Muitos clicks têm três níveis
        // (tempo 1 forte, tempo 3 médio, resto fraco); usar o meio do caminho
        // confundiria 4/4 com 2/4.
        const float top = maxLvl - (maxLvl - minLvl) * 0.2f;
        std::vector<size_t> strong;
        for (size_t i = 0; i < onsets.size(); ++i)
            if (onsets[i].level >= top) strong.push_back(i);
        if (strong.size() >= 2) {
            std::vector<size_t> d;
            for (size_t i = 1; i < strong.size(); ++i) d.push_back(strong[i] - strong[i - 1]);
            std::nth_element(d.begin(), d.begin() + std::ptrdiff_t(d.size() / 2), d.end());
            const size_t period = d[d.size() / 2];
            if (period >= 2 && period <= 7) {
                // Acento a cada 2 tempos quase sempre é 4/4 com o tempo 3 acentuado (2/4 é raro em VS); o usuário pode corrigir no .palco.
                out.beatsPerBar = period == 2 ? 4 : int(period);
                // primeiro tempo 1: o primeiro click forte, recuando compassos inteiros
                size_t first = strong.front();
                while (first >= period) first -= period;
                out.firstBeat = onsets[first].frame;
            }
        }
    }
    return out;
}

}  // namespace palco
