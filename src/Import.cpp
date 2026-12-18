#include "palco/Import.h"

#include <atomic>

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <regex>

#include "palco/Song.h"
#include "palco/StemAudio.h"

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
    if (any({"voz", "vozes", "voice", "voices", "vocal", "vox", "bgv", "coro", "choir", "backing", "back"})) return {BusBand, "Vozes"};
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

namespace {

// Análise do click a partir de uma função que lê amostras (vetor na memória ou WAV mapeado).
template <class Sample>
ClickAnalysis analyzeClickImpl(int64_t frames, int channels, double sr, Sample sample) {
    ClickAnalysis out;
    if (frames <= 0 || channels <= 0 || sr <= 0) return out;
    // Lê de 4 em 4 quadros para achar o pico e os inícios; o início exato é refinado depois.
    auto absAt = [&](int64_t f) {
        float v = 0.0f;
        for (int c = 0; c < channels; ++c) v = std::max(v, std::fabs(sample(f, c)));
        return v;
    };
    float peak = 0.0f;
    for (int64_t f = 0; f < frames; ++f) {
        if ((f & 0xFFFFF) == 0 && importCancelled()) return out;
        peak = std::max(peak, absAt(f));
    }
    if (peak <= 0.0f) return out;

    // Detecta inícios de click: passa do limiar depois de um tempo em silêncio relativo.
    const float threshold = peak * 0.3f;
    const int64_t refractory = int64_t(sr * 0.15);  // até 400 bpm
    struct Onset { int64_t frame; float level; };
    std::vector<Onset> onsets;
    int64_t last = -refractory;
    for (int64_t f = 0; f < frames; ++f) {
        if (f - last < refractory) {
            f = last + refractory - 1;
            continue;
        }
        if (absAt(f) >= threshold) {
            // nível do click: pico nos próximos 20 ms
            float lvl = 0.0f;
            for (int64_t g = f; g < std::min(frames, f + int64_t(sr * 0.02)); ++g) lvl = std::max(lvl, absAt(g));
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
    // Sem acento confiável, o tempo 1 é o primeiro click (a contagem do VS começa no tempo 1).
    size_t first = 0;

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
                // O acento só vale se for regular: quase todos os clicks nessa posição do
                // compasso são fortes e quase nenhum dos outros. Click sem acento (todos
                // iguais, com o volume variando um pouco) não pode virar "tempo 1 falso".
                const size_t phase = strong.front() % period;
                size_t onPhase = 0, onPhaseStrong = 0, offPhase = 0, offPhaseStrong = 0;
                std::vector<char> isStrong(onsets.size(), 0);
                for (size_t i : strong) isStrong[i] = 1;
                for (size_t i = 0; i < onsets.size(); ++i) {
                    if (i % period == phase) {
                        ++onPhase;
                        onPhaseStrong += isStrong[i];
                    } else {
                        ++offPhase;
                        offPhaseStrong += isStrong[i];
                    }
                }
                const bool regular = onPhase >= 2 && double(onPhaseStrong) >= 0.7 * double(onPhase) &&
                                     double(offPhaseStrong) <= 0.1 * double(offPhase);
                if (regular) {
                    // Acento a cada 2 tempos quase sempre é 4/4 com o tempo 3 acentuado
                    // (2/4 é raro em VS); o usuário pode corrigir no .palco.
                    out.beatsPerBar = period == 2 ? 4 : int(period);
                    out.accent = true;
                    first = phase;  // primeiro click forte, recuando compassos inteiros
                }
            }
        }
    }
    out.firstBeat = onsets[first].frame;

    // Começo de cada compasso, medido nos próprios clicks (para seguir mudanças de andamento).
    // Cada click recebe o número do tempo pelo intervalo até o anterior (um click que falta
    // conta como dois tempos); o compasso começa no click do tempo 1.
    {
        const int bpb = out.beatsPerBar;
        out.barStarts.clear();
        double period = median;
        int64_t beat = 0;
        out.barStarts.push_back(onsets[first].frame);
        for (size_t i = first + 1; i < onsets.size(); ++i) {
            const double gap = double(onsets[i].frame - onsets[i - 1].frame);
            const int64_t k = std::llround(gap / period);
            if (k < 1) continue;
            if (k == 1) period = 0.7 * period + 0.3 * gap;  // acompanha o andamento aos poucos
            beat += k;
            if (beat % bpb == 0) {
                const size_t bar = size_t(beat / bpb);
                while (out.barStarts.size() < bar) out.barStarts.push_back(-1);  // compasso sem click no tempo 1
                out.barStarts.push_back(onsets[i].frame);
            }
        }
    }
    return out;
}

}  // namespace

ClickAnalysis analyzeClick(const float* samples, int64_t frames, int channels, double sr) {
    return analyzeClickImpl(frames, channels, sr, [&](int64_t f, int c) { return samples[f * channels + c]; });
}

ClickAnalysis analyzeClick(const StemAudio& a) {
    const int ch = std::min(a.channels, 2);
    return analyzeClickImpl(a.frames, ch, a.sampleRate, [&](int64_t f, int c) { return a.sample(f, c); });
}

std::vector<std::pair<int, double>> tempoFromBarStarts(const std::vector<int64_t>& barStartsIn, int beatsPerBar, double sr,
                                                       double toleranceSec) {
    std::vector<std::pair<int, double>> out;
    // Preenche compassos sem click no tempo 1 pela média dos vizinhos conhecidos.
    std::vector<double> t;
    for (int64_t f : barStartsIn) t.push_back(f < 0 ? -1.0 : double(f) / sr);
    size_t lastKnown = 0;
    for (size_t i = 1; i < t.size(); ++i) {
        if (t[i] < 0) continue;
        for (size_t j = lastKnown + 1; j < i; ++j)
            t[j] = t[lastKnown] + (t[i] - t[lastKnown]) * double(j - lastKnown) / double(i - lastKnown);
        lastKnown = i;
    }
    t.resize(lastKnown + 1);
    if (t.size() < 2 || t[0] < 0) return out;
    // Trechos de andamento constante: o mais longo possível em que todos os compassos do meio
    // caem a menos de `toleranceSec` da grade.
    size_t s = 0;
    while (s + 1 < t.size()) {
        size_t e = s + 1;
        while (e + 1 < t.size()) {
            const size_t ne = e + 1;
            const double per = (t[ne] - t[s]) / double(ne - s);
            bool ok = true;
            for (size_t j = s + 1; j < ne && ok; ++j) ok = std::fabs(t[s] + per * double(j - s) - t[j]) <= toleranceSec;
            if (!ok) break;
            e = ne;
        }
        const double per = (t[e] - t[s]) / double(e - s);
        if (per > 0) {
            const double bpm = std::round(60.0 * beatsPerBar / per * 10000.0) / 10000.0;
            if (out.empty() || std::fabs(out.back().second - bpm) > 0.0001) out.push_back({int(s) + 1, bpm});
        }
        s = e;
    }
    return out;
}

namespace {

// Falas a partir do envelope (RMS a cada `hop` frames).
std::vector<GuideCue> cuesFromEnvelope(const std::vector<float>& env, int64_t hop) {
    std::vector<GuideCue> out;
    const int64_t hops = int64_t(env.size());
    if (hops < 10) return out;
    std::vector<float> sorted = env;
    std::sort(sorted.begin(), sorted.end());
    const float peak = sorted.back();
    if (peak <= 1e-4f) return out;
    const float noise = sorted[sorted.size() / 10];
    const float threshold = std::max({noise * 4.0f, peak * 0.06f, 1e-4f});

    const int64_t maxGap = 25, minLen = 8, maxLen = 400;  // 250 ms, 80 ms, 4 s (passos de 10 ms)
    int64_t start = -1, lastOn = -1;
    auto close = [&] {
        if (start >= 0 && lastOn - start + 1 >= minLen && lastOn - start + 1 <= maxLen)
            out.push_back({start * hop, (lastOn + 1) * hop});
        start = -1;
    };
    for (int64_t h = 0; h < hops; ++h) {
        if (env[size_t(h)] < threshold) continue;
        if (start >= 0 && h - lastOn > maxGap) close();
        if (start < 0) start = h;
        lastOn = h;
    }
    close();
    return out;
}

template <class Sample>
std::vector<float> envelope(int64_t frames, int channels, int64_t hop, Sample sample) {
    std::vector<float> env;
    env.reserve(size_t(frames / hop) + 1);
    for (int64_t h = 0; (h + 1) * hop <= frames; ++h) {
        if ((h & 1023) == 0 && importCancelled()) break;  // fechando o programa
        double sum = 0.0;
        for (int64_t f = h * hop; f < (h + 1) * hop; ++f)
            for (int c = 0; c < channels; ++c) {
                const double v = sample(f, c);
                sum += v * v;
            }
        env.push_back(float(std::sqrt(sum / double(hop * channels))));
    }
    return env;
}

}  // namespace

namespace {
std::atomic<bool> g_importCancel{false};
}  // namespace
void setImportCancel(bool c) { g_importCancel.store(c); }
bool importCancelled() { return g_importCancel.load(std::memory_order_relaxed); }

std::vector<GuideCue> findGuideCues(const float* samples, int64_t frames, int channels, double sr) {
    const int64_t hop = std::max<int64_t>(1, int64_t(sr * 0.01));
    return cuesFromEnvelope(envelope(frames, channels, hop, [&](int64_t f, int c) { return samples[f * channels + c]; }), hop);
}

std::vector<GuideCue> findGuideCues(const StemAudio& a) {
    const int64_t hop = std::max<int64_t>(1, int64_t(a.sampleRate * 0.01));
    return cuesFromEnvelope(envelope(a.frames, std::min(a.channels, 2), hop, [&](int64_t f, int c) { return a.sample(f, c); }), hop);
}

std::vector<CueGroup> groupGuideCues(const std::vector<GuideCue>& cues, int64_t gridOffset, double framesPerBar,
                                     int totalBars) {
    if (framesPerBar <= 0) return {};
    return groupGuideCues(cues, [&](int64_t f) { return double(f - gridOffset) / framesPerBar; }, framesPerBar, totalBars);
}

std::vector<CueGroup> groupGuideCues(const std::vector<GuideCue>& cues, const std::function<double(int64_t)>& barPos,
                                     double barLen, int totalBars) {
    std::vector<CueGroup> groups;
    if (barLen <= 0) return groups;
    size_t i = 0;
    while (i < cues.size()) {
        int64_t end = cues[i].end;
        size_t j = i + 1;
        while (j < cues.size() && double(cues[j].start - end) < barLen) end = std::max(end, cues[j++].end);
        // Primeiro tempo 1 depois do aviso (folga de 1/8 de compasso para falas que encostam no tempo).
        const double pos = barPos(end) - 0.125;
        const int bar = int(std::ceil(pos)) + 1;
        if (bar > 1 && bar <= totalBars && (groups.empty() || bar > groups.back().bar))
            groups.push_back({bar, i, j, barPos(cues[i].start)});
        i = j;
    }
    return groups;
}

GuideLead guideLeadFromEnergy(const std::vector<std::vector<float>>& energy, const std::vector<int>& cueBars) {
    GuideLead out;
    const int kMax = 4, w = 2;
    if (energy.empty() || cueBars.size() < 2) return out;
    const int nBars = int(energy.front().size());
    // Mudança da banda no começo do compasso b (1..): soma, nos stems, da diferença de volume
    // entre os 2 compassos depois e os 2 antes (limitada a 24 dB por stem).
    auto change = [&](int b) -> double {
        const int i = b - 1;
        if (i - w < 0 || i + w > nBars) return 0.0;
        double sum = 0.0;
        for (const auto& e : energy) {
            double after = 0, before = 0;
            for (int k = 0; k < w; ++k) {
                after += e[size_t(i + k)];
                before += e[size_t(i - 1 - k)];
            }
            sum += std::min(24.0, std::fabs(after - before) / w);
        }
        return sum;
    };
    std::vector<std::array<double, kMax + 1>> sc(cueBars.size());
    std::vector<int> best(cueBars.size(), -1);
    std::array<int, kMax + 1> votes{};
    std::array<double, kMax + 1> total{};
    int voters = 0;
    for (size_t c = 0; c < cueBars.size(); ++c) {
        double mx = 0;
        for (int d = 0; d <= kMax; ++d) mx = std::max(mx, sc[c][size_t(d)] = change(cueBars[c] + d));
        if (mx <= 1.0) continue;  // banda parada ou fora da música
        ++voters;
        for (int d = 0; d <= kMax; ++d) {
            sc[c][size_t(d)] /= mx;
            total[size_t(d)] += sc[c][size_t(d)];
            if (sc[c][size_t(d)] >= 1.0 && best[c] < 0) best[c] = d;
        }
        if (best[c] >= 0) ++votes[size_t(best[c])];
    }
    int lead = 0;
    for (int d = 1; d <= kMax; ++d)
        if (votes[size_t(d)] > votes[size_t(lead)] || (votes[size_t(d)] == votes[size_t(lead)] && total[size_t(d)] > total[size_t(lead)]))
            lead = d;
    if (voters < 2 || votes[size_t(lead)] < std::max(2, (voters + 1) / 2)) return out;  // a banda não decide
    out.lead = lead;
    for (size_t c = 0; c < cueBars.size(); ++c) {
        out.bars.push_back(cueBars[c] + lead);
        out.unsure.push_back(best[c] != lead);
    }
    return out;
}

std::vector<int> sectionBarsFromCues(const std::vector<GuideCue>& cues, int64_t gridOffset, double framesPerBar,
                                     int totalBars) {
    std::vector<int> bars;
    for (const auto& g : groupGuideCues(cues, gridOffset, framesPerBar, totalBars)) bars.push_back(g.bar);
    return bars;
}

// Número logo depois do nome: "Verso 2", "chorus 3", "Refrão, um" -> " 2", " 3", " 1".
static std::string numberAfter(const std::string& s, size_t p) {
    for (size_t k = p; k < s.size(); ++k) {
        const unsigned char c = static_cast<unsigned char>(s[k]);
        if (std::isdigit(c)) {
            size_t e = k;
            while (e < s.size() && std::isdigit(static_cast<unsigned char>(s[e]))) ++e;
            return " " + s.substr(k, e - k);
        }
        if (std::isalpha(c)) {
            size_t e = k;
            while (e < s.size() && std::isalpha(static_cast<unsigned char>(s[e]))) ++e;
            const std::string w = s.substr(k, e - k);
            static const struct { const char* w; const char* n; } words[] = {
                {"um", "1"}, {"uma", "1"}, {"one", "1"}, {"dois", "2"}, {"duas", "2"}, {"two", "2"},
                {"tres", "3"}, {"three", "3"}, {"quatro", "4"}, {"four", "4"},
            };
            for (const auto& x : words)
                if (w == x.w) return std::string(" ") + x.n;
            return "";
        }
    }
    return "";
}

std::string sectionNameFromText(const std::string& text) {
    const std::string s = normalize(text);
    static const struct { const char* word; const char* name; } names[] = {
        {"pre-refrao", "Pré-refrão"}, {"pre refrao", "Pré-refrão"}, {"prerefrao", "Pré-refrão"},
        {"pre-chorus", "Pré-refrão"}, {"pre chorus", "Pré-refrão"}, {"prechorus", "Pré-refrão"},
        {"pre-coro", "Pré-refrão"}, {"pre coro", "Pré-refrão"},
        // "Interlude" às vezes sai partido ("Intro, Lude"): checar antes de "intro".
        {"interludio", "Interlúdio"}, {"interlude", "Interlúdio"}, {"lude", "Interlúdio"},
        {"intro", "Intro"}, {"introducao", "Intro"},
        {"verso", "Verso"}, {"verse", "Verso"}, {"estrofe", "Verso"},
        {"refrao", "Refrão"}, {"chorus", "Refrão"}, {"refrain", "Refrão"}, {"coro", "Refrão"},
        {"ponte", "Ponte"}, {"bridge", "Ponte"}, {"puente", "Ponte"},
        {"instrumental", "Instrumental"},
        {"turnaround", "Turnaround"}, {"turn around", "Turnaround"},
        {"a cappella", "A cappella"}, {"acappella", "A cappella"}, {"a capela", "A cappella"},
        {"acapela", "A cappella"}, {"cappella", "A cappella"}, {"capela", "A cappella"},
        {"solo", "Solo"}, {"tag", "Tag"}, {"vamp", "Vamp"}, {"breakdown", "Breakdown"}, {"break", "Breakdown"},
        {"final", "Final"}, {"outro", "Final"}, {"ending", "Final"}, {"fim", "Final"},
    };
    for (const auto& n : names) {
        if (!hasWord(s, n.word)) continue;
        std::string name = n.name;
        // Número logo depois: "Verso 2", "chorus 3".
        return name + numberAfter(s, s.find(n.word) + std::char_traits<char>::length(n.word));
    }
    // Aproximado: o reconhecimento às vezes erra a grafia ("Corris", "Corus",
    // "Brige"). Compara o "esqueleto" de consoantes de cada palavra (sem vogais,
    // sem h, sem letras repetidas) com o do vocabulário.
    static const struct { const char* skel; const char* name; } fuzzy[] = {
        {"crs", "Refrão"}, {"rfrn", "Refrão"}, {"rfr", "Refrão"}, {"vrs", "Verso"}, {"brdg", "Ponte"}, {"brg", "Ponte"},
        {"ntrld", "Interlúdio"}, {"ntrldr", "Interlúdio"}, {"ndng", "Final"}, {"brkdwn", "Breakdown"},
        {"nstrmntl", "Instrumental"}, {"prcrs", "Pré-refrão"},
        // "Pré-refrão" falado em português sai como "Repair", "Repo-te" ("rpt" não entra: casaria com "Repeat").
        {"rpr", "Pré-refrão"}, {"prfr", "Pré-refrão"}, {"prrfr", "Pré-refrão"},
        // Ponte ("Pongti", "Ponti", "Pongchi"): só palavras que começam com "po", senão
        // "Pinti"/"Penti" (o aviso do Pré-refrão mal ouvido) viram Ponte.
        {"pnt", "Ponte"}, {"pngt", "Ponte"}, {"pngc", "Ponte"}, {"pnc", "Ponte"}, {"pntc", "Ponte"},
        {"trnrnd", "Turnaround"}, {"cpl", "A cappella"}, {"tnl", "Final"}, {"fnl", "Final"},
    };
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && !std::isalpha(static_cast<unsigned char>(s[i]))) ++i;
        size_t e = i;
        while (e < s.size() && (std::isalpha(static_cast<unsigned char>(s[e])) || s[e] == '-')) ++e;
        if (e > i) {
            std::string skel;
            for (size_t k = i; k < e; ++k) {
                const char c = s[k];
                if (std::strchr("aeiouyh-", c)) continue;
                if (!skel.empty() && skel.back() == c) continue;
                skel += c;
            }
            if (skel.size() >= 3)
                for (const auto& f : fuzzy)
                    if (skel == f.skel &&
                        (f.skel[0] != 'p' || std::strcmp(f.name, "Ponte") != 0 || (e - i >= 2 && s[i] == 'p' && s[i + 1] == 'o'))) {
                        return std::string(f.name) + numberAfter(s, e);
                    }
        }
        i = e;
    }
    return "";
}

namespace {
// Nome estragado por um zip lido na codificação errada: os bytes UTF-8 viraram caracteres
// de outra tabela (CP437 nos zips, CP1252 no Windows). Ex.: "Ate╠ü" (CP437) e "AtÃ©" (CP1252).
const unsigned short kCp437[128] = {
    0xC7, 0xFC, 0xE9, 0xE2, 0xE4, 0xE0, 0xE5, 0xE7, 0xEA, 0xEB, 0xE8, 0xEF, 0xEE, 0xEC, 0xC4, 0xC5,
    0xC9, 0xE6, 0xC6, 0xF4, 0xF6, 0xF2, 0xFB, 0xF9, 0xFF, 0xD6, 0xDC, 0xA2, 0xA3, 0xA5, 0x20A7, 0x192,
    0xE1, 0xED, 0xF3, 0xFA, 0xF1, 0xD1, 0xAA, 0xBA, 0xBF, 0x2310, 0xAC, 0xBD, 0xBC, 0xA1, 0xAB, 0xBB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x3B1, 0xDF, 0x393, 0x3C0, 0x3A3, 0x3C3, 0xB5, 0x3C4, 0x3A6, 0x398, 0x3A9, 0x3B4, 0x221E, 0x3C6, 0x3B5, 0x2229,
    0x2261, 0xB1, 0x2265, 0x2264, 0x2320, 0x2321, 0xF7, 0x2248, 0xB0, 0x2219, 0xB7, 0x221A, 0x207F, 0xB2, 0x25A0, 0xA0,
};
const unsigned short kCp1252Low[32] = {  // 0x80..0x9F (0 = não existe); 0xA0..0xFF = Latin-1
    0x20AC, 0, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0, 0x17D, 0,
    0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0, 0x17E, 0x178,
};

bool decodeUtf8(const std::string& s, std::vector<unsigned>& cps) {
    cps.clear();
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        int n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (n < 0 || i + size_t(n) > s.size() - 1) return false;  // sequência cortada no fim
        unsigned cp = n == 0 ? c : n == 1 ? (c & 0x1Fu) : n == 2 ? (c & 0x0Fu) : (c & 0x07u);
        for (int k = 1; k <= n; ++k) {
            const unsigned char d = static_cast<unsigned char>(s[i + size_t(k)]);
            if ((d & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (d & 0x3Fu);
        }
        if ((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000)) return false;  // forma longa
        cps.push_back(cp);
        i += size_t(n) + 1;
    }
    return true;
}

// Tenta desfazer: cada caractere volta ao byte da tabela; se os bytes formam UTF-8 válido com
// letras fora do ASCII, era isso. Senão o texto fica como está.
std::string repairMojibake(const std::string& s) {
    bool ascii = true;
    for (char ch : s) ascii = ascii && static_cast<unsigned char>(ch) < 0x80;
    if (ascii) return s;
    std::vector<unsigned> cps, check;
    if (!decodeUtf8(s, cps)) return s;
    for (int table = 0; table < 2; ++table) {
        std::string bytes;
        bool ok = true, high = false;
        for (unsigned cp : cps) {
            if (cp < 0x80) {
                bytes += char(cp);
                continue;
            }
            int b = -1;
            if (table == 0) {
                for (int k = 0; k < 128 && b < 0; ++k)
                    if (kCp437[k] == cp) b = 0x80 + k;
            } else {
                if (cp >= 0xA0 && cp <= 0xFF) b = int(cp);
                for (int k = 0; k < 32 && b < 0; ++k)
                    if (kCp1252Low[k] && kCp1252Low[k] == cp) b = 0x80 + k;
            }
            if (b < 0) { ok = false; break; }
            bytes += char(b);
            high = true;
        }
        if (!ok || !high || !decodeUtf8(bytes, check)) continue;
        bool multi = false, sane = true;
        for (unsigned cp : check) {
            multi = multi || cp >= 0x80;
            sane = sane && !(cp >= 0x80 && cp < 0xA0);  // controles C1: não é texto
        }
        if (multi && sane) return bytes;
    }
    return s;
}
}  // namespace

std::string composeAccents(const std::string& in0) {
    const std::string in = repairMojibake(in0);
    // Letra + acento solto (como o Mac grava nomes: NFD) -> letra acentuada (NFC).
    static const struct { char base; unsigned mark; unsigned cp; } table[] = {
        {'A',0x300,0xC0}, {'A',0x301,0xC1}, {'A',0x302,0xC2}, {'A',0x303,0xC3}, {'A',0x308,0xC4}, {'E',0x300,0xC8},
        {'E',0x301,0xC9}, {'E',0x302,0xCA}, {'E',0x308,0xCB}, {'I',0x300,0xCC}, {'I',0x301,0xCD}, {'I',0x302,0xCE},
        {'I',0x308,0xCF}, {'O',0x300,0xD2}, {'O',0x301,0xD3}, {'O',0x302,0xD4}, {'O',0x303,0xD5}, {'O',0x308,0xD6},
        {'U',0x300,0xD9}, {'U',0x301,0xDA}, {'U',0x302,0xDB}, {'U',0x308,0xDC}, {'C',0x327,0xC7}, {'N',0x303,0xD1},
        {'Y',0x301,0xDD}, {'a',0x300,0xE0}, {'a',0x301,0xE1}, {'a',0x302,0xE2}, {'a',0x303,0xE3}, {'a',0x308,0xE4},
        {'e',0x300,0xE8}, {'e',0x301,0xE9}, {'e',0x302,0xEA}, {'e',0x308,0xEB}, {'i',0x300,0xEC}, {'i',0x301,0xED},
        {'i',0x302,0xEE}, {'i',0x308,0xEF}, {'o',0x300,0xF2}, {'o',0x301,0xF3}, {'o',0x302,0xF4}, {'o',0x303,0xF5},
        {'o',0x308,0xF6}, {'u',0x300,0xF9}, {'u',0x301,0xFA}, {'u',0x302,0xFB}, {'u',0x308,0xFC}, {'n',0x303,0xF1},
        {'c',0x327,0xE7}, {'y',0x301,0xFD}, {'y',0x308,0xFF},
    };
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (i + 2 < in.size()) {
            const unsigned char b1 = static_cast<unsigned char>(in[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(in[i + 2]);
            if ((b1 == 0xCC || b1 == 0xCD) && (b2 & 0xC0) == 0x80) {
                const unsigned mark = ((b1 & 0x1Fu) << 6) | (b2 & 0x3Fu);
                const auto* hit = std::find_if(std::begin(table), std::end(table),
                                               [&](const auto& t) { return t.base == in[i] && t.mark == mark; });
                if (hit != std::end(table)) {
                    out += char(0xC0 | (hit->cp >> 6));
                    out += char(0x80 | (hit->cp & 0x3F));
                    i += 2;
                    continue;
                }
            }
        }
        out += in[i];
    }
    return out;
}

std::string foldForCompare(const std::string& in) {
    // Tira os acentos "soltos" (U+0300..U+036F, em UTF-8: CC 80..CD AF) e depois normaliza.
    std::string base;
    for (size_t i = 0; i < in.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        if (i + 1 < in.size() && (c == 0xCC || (c == 0xCD && static_cast<unsigned char>(in[i + 1]) <= 0xAF))) {
            ++i;
            continue;
        }
        base += in[i];
    }
    return normalize(base);
}

int stemGroupBus(const std::string& fileName, int bus, const std::string& role) {
    if (bus == BusClick || bus == BusGuide) return -1;
    if (bus == BusPad) return BusKeys;  // pad do VS fica junto das teclas
    std::string n = fileName;
    if (auto dot = n.find_last_of('.'); dot != std::string::npos && n.size() - dot <= 5) n.resize(dot);
    std::vector<std::string> words;
    std::string w;
    for (char ch : foldForCompare(n)) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (std::isalpha(u)) w += char(std::tolower(u));
        else if (!w.empty()) {
            words.push_back(w);
            w.clear();
        }
    }
    if (!w.empty()) words.push_back(w);
    auto starts = [&](std::initializer_list<const char*> keys) {
        for (const auto& wd : words)
            for (const char* k : keys)
                if (wd.rfind(k, 0) == 0) return true;
        return false;
    };
    auto equals = [&](std::initializer_list<const char*> keys) {
        for (const auto& wd : words)
            for (const char* k : keys)
                if (wd == k) return true;
        return false;
    };
    if (starts({"perc", "loop", "shaker", "conga", "cajon", "tamb", "clap", "bongo"})) return BusPerc;
    if (equals({"oh", "tom", "toms"}) ||
        starts({"kick", "snare", "hat", "hihat", "drum", "overhead", "bateria", "bumbo", "caixa", "prato", "cymbal", "ride", "crash"}))
        return BusDrums;
    if (role == "Baixo" || starts({"bass", "baixo"})) return BusBass;
    if (role == "Guitarras" || starts({"gtr", "guitar", "guitarra", "viol", "acoustic"})) return BusGtr;
    if (role == "Teclas" || starts({"key", "piano", "synth", "organ", "orgao", "rhodes", "wurli", "pad", "teclado"})) return BusKeys;
    if (role == "Vozes" || starts({"vox", "vocal", "voz", "voice", "bgv", "choir", "coro"})) return BusVox;
    if (role == "Bateria") return BusDrums;
    return -1;
}

void assignStemGroups(Song& song) {
    for (auto& st : song.stems) st.group = stemGroupBus(st.name, st.bus, classifyStem(st.name).role);
}

}  // namespace palco