#include "palco/Import.h"

#include <atomic>

#include <algorithm>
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
                // Acento a cada 2 tempos quase sempre é 4/4 com o tempo 3 acentuado
                // (2/4 é raro em VS); o usuário pode corrigir no .palco.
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
    std::vector<CueGroup> groups;
    if (framesPerBar <= 0) return groups;
    size_t i = 0;
    while (i < cues.size()) {
        int64_t end = cues[i].end;
        size_t j = i + 1;
        while (j < cues.size() && double(cues[j].start - end) < framesPerBar) end = std::max(end, cues[j++].end);
        // Primeiro tempo 1 depois do aviso (folga de 1/8 de compasso para falas que encostam no tempo).
        const double pos = double(end - gridOffset) / framesPerBar - 0.125;
        const int bar = int(std::ceil(pos)) + 1;
        if (bar > 1 && bar <= totalBars && (groups.empty() || bar > groups.back().bar)) groups.push_back({bar, i, j});
        i = j;
    }
    return groups;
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

std::string composeAccents(const std::string& in) {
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