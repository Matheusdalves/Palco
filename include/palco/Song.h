#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "palco/StemAudio.h"

namespace palco {

// Barramentos. Cada barramento é estéreo e vai para as saídas físicas através da
// matriz de roteamento do Engine. A música soa em BusBand ("Outros") e nos
// barramentos dos grupos (Bateria, Percussão, Baixo, Guitarras, Teclas, Vozes),
// que por padrão saem por onde a Banda sai.
enum Bus : int {
    BusBand = 0,   // banda / outros instrumentos (vai para o PA / FOH)
    BusClick = 1,  // click (só no ponto)
    BusGuide = 2,  // guia falada (só no ponto)
    BusPad = 3,    // pad sintetizado pelo Palco (e pads do VS sem grupo)
    BusDrums = 4,  // grupos da música
    BusPerc = 5,
    BusBass = 6,
    BusGtr = 7,
    BusKeys = 8,
    BusVox = 9,
    kNumBuses = 10
};
// Barramentos que levam a música (entram no fade e na mudança de tom).
inline bool isMusicBus(int b) { return b == BusBand || (b >= BusDrums && b < kNumBuses); }

// Pedaço de áudio de um stem de medley: lê `audio` a partir de `src` (frames do arquivo) do frame
// `dst` do motor por `len` frames, com fades curtos (ou de crossfade) nas pontas.
struct StemPiece {
    std::shared_ptr<const StemAudio> audio;
    double rate = 1.0;      // frames do arquivo por frame do motor (andamento do trecho)
    int64_t dst = 0, len = 0;
    double src = 0;         // frame do arquivo no começo do pedaço
    int64_t fadeIn = 0, fadeOut = 0;
};

struct Stem {
    std::string name;
    int numChannels = 1;          // 1 ou 2 (canais que vão para o barramento)
    // Forma 1 (testes e música demo): amostras na taxa do Engine, intercaladas.
    std::vector<float> samples;
    // Forma 2 (arquivos): áudio compartilhado, lido do disco ou decodificado,
    // na taxa do arquivo. rate = frames do arquivo por frame do Engine.
    std::shared_ptr<const StemAudio> audio;
    double rate = 1.0;
    int bus = BusBand;            // papel: banda, click, guia ou pad (vem da importação ou do .palco)
    int group = -1;               // barramento do grupo (BusDrums..BusVox); -1 = sem grupo (vai pela Banda)
    float gain = 1.0f;
    bool muted = false;
    // Mix salvo desta música ("mix" no .palco): volume (dB), mudo e solo do mixer do Palco.
    float mixDb = 0.0f;
    bool mixMute = false, mixSolo = false;

    // Estado de execução, pertence à thread de áudio depois de setSong().
    float currentGain = 1.0f;

    // Medley: o stem é feito de pedaços de vários arquivos (vazio = stem comum).
    std::vector<StemPiece> pieces;

    // Duração em frames do Engine.
    int64_t numFrames() const {
        if (!pieces.empty()) {
            int64_t e = 0;
            for (const auto& pc : pieces) e = std::max(e, pc.dst + pc.len);
            return e;
        }
        if (audio) return audio->frames <= 0 ? 0 : int64_t(double(audio->frames - 1) / rate) + 1;
        const int64_t n = numChannels > 0 ? int64_t(samples.size()) / numChannels : 0;
        return rate == 1.0 || n <= 0 ? n : int64_t(double(n - 1) / rate) + 1;
    }
};

struct Section {
    std::string name;
    int startBar = 1;    // compasso inicial, começando em 1
    int lengthBars = 4;
};

// Arranjo: a ordem em que as seções tocam (o áudio nunca muda). Cada item aponta para
// uma seção do original; o nome do item é opcional (só aparece no arranjo).
struct ArrangementItem {
    int section = 0;
    std::string label;
};
struct Arrangement {
    std::string name;
    std::vector<ArrangementItem> items;
    int missing = 0;  // itens do arquivo cuja seção não existe mais (avisar)
};

// Medley: andamento, compasso e click por trecho (o tempo 1 de cada trecho cai num compasso inteiro).
struct TempoSeg {
    int64_t frame = 0;   // frame do motor onde o trecho começa
    int64_t beat = 0;    // tempo (global) nesse frame
    int bar = 1;         // compasso (global, a partir de 1) nesse frame
    double bpm = 120;
    int bpb = 4;
    bool click = true;   // gerar click neste trecho (o VS não tem click próprio)
    bool noAccent = false;  // meio compasso antes da seção (anacruse): os tempos finais, sem acento no 1º
    bool count = false;     // contagem falada neste trecho (medley: compassos vazios com "Contagem falada")
};
// Medley: tom por trecho (semitons no stretcher da música, correção no de click/guia e tom do pad).
struct PitchSeg {
    int64_t frame = 0;
    double semis = 0;    // transpose do trecho + correção do andamento
    double cueFix = 0;   // só a correção do andamento (click/guia do VS)
    int key = -1;        // tom do pad neste trecho (já com o transpose)
    bool padOff = false; // compassos vazios sem pad: o pad do Palco sai (com rampa)
};

struct Song {
    std::string title;
    double sampleRate = 48000.0;
    double bpm = 120.0;          // andamento constante nesta prova técnica
    int beatsPerBar = 4;
    int key = -1;                // tom: 0=C, 1=C#, ... 11=B; -1 = não informado
    int transpose = 0;           // semitons para cima/baixo ao tocar (-12..12), sem mudar o andamento
    int padKey = -1;             // tom do pad do Palco escolhido à mão (0..11); -1 = segue a música (tom + transpose)
    int64_t gridOffset = 0;      // frame do tempo 1 do compasso 1 (silêncio antes do click)
    bool generateClick = true;   // false quando o VS já traz um stem de click
    std::vector<Stem> stems;
    std::vector<Section> sections;
    int64_t lengthFrames = 0;    // calculado por finalize()
    // Arranjos do usuário (o "Original" é a ordem das seções e não fica aqui).
    std::vector<Arrangement> arrangements;
    std::string activeArrangement;  // vazio = Original
    // Ordem que o motor toca: índices de seção do arranjo ativo; vazio = Original (linear).
    std::vector<int> order;
    const Arrangement* findArrangement(const std::string& n) const {
        for (const auto& a : arrangements)
            if (a.name == n) return &a;
        return nullptr;
    }
    // Copia o arranjo ativo para `order` (vazio se for o Original ou não existir).
    void applyArrangement() {
        order.clear();
        if (const Arrangement* a = findArrangement(activeArrangement))
            for (const auto& it : a->items)
                if (it.section >= 0 && it.section < int(sections.size())) order.push_back(it.section);
    }

    // Medley: mapa de andamento e de tom por trecho (vazio = andamento e tom únicos).
    std::vector<TempoSeg> tempoMap;
    std::vector<PitchSeg> pitchMap;
    bool isMedley = false;
    bool pitchMapActive = false, cueMapActive = false;  // algum trecho muda o tom (música / click e guia)

    // VS com andamento que muda (ex.: ritardando no fim, música ao vivo): BPM de cada
    // compasso a partir de onde muda (compasso, BPM), sem o ajuste de andamento. O
    // tempoMap é montado a partir disso, sempre no começo dos compassos.
    std::vector<std::pair<int, double>> barTempos;
    // Conferir ao abrir (VS recém-preparado): tempoReviewBpm > 0 = o click muda de andamento e a
    // pessoa ainda não escolheu entre seguir o click (barTempos) ou tempo fixo neste BPM;
    // reviewSections = seções (índices) que a importação não teve certeza de onde começam.
    double tempoReviewBpm = 0;
    std::vector<int> reviewSections;
    void rebuildBarTempoMap() {
        if (barTempos.empty() || isMedley) return;
        tempoMap.clear();
        const double k = tempo > 0 ? tempo : 1.0;
        double frame = double(gridOffset), cur = bpm;
        int bar = 1;
        auto seg = [&](int64_t f, int b, double v) {
            TempoSeg t;
            t.frame = f;
            t.beat = int64_t(b - 1) * beatsPerBar;
            t.bar = b;
            t.bpm = v;
            t.bpb = beatsPerBar;
            t.click = generateClick;
            tempoMap.push_back(t);
        };
        seg(gridOffset, 1, bpm);
        for (const auto& bt : barTempos) {
            if (bt.first <= bar) {
                tempoMap.back().bpm = cur = bt.second * k;
                continue;
            }
            frame += double(bt.first - bar) * beatsPerBar * sampleRate * 60.0 / cur;
            bar = bt.first;
            cur = bt.second * k;
            seg(int64_t(std::llround(frame)), bar, cur);
        }
    }

    double framesPerBeat() const { return sampleRate * 60.0 / bpm; }
    double framesPerBar() const { return framesPerBeat() * beatsPerBar; }
    const TempoSeg& segForBeat(int64_t beat) const {
        size_t i = 0;
        while (i + 1 < tempoMap.size() && tempoMap[i + 1].beat <= beat) ++i;
        return tempoMap[i];
    }
    const TempoSeg& segForFrame(int64_t f) const {
        size_t i = 0;
        while (i + 1 < tempoMap.size() && tempoMap[i + 1].frame <= f) ++i;
        return tempoMap[i];
    }
    int64_t beatToFrame(int64_t beat) const {
        if (tempoMap.empty()) return gridOffset + std::llround(double(beat) * framesPerBeat());
        const TempoSeg& s = segForBeat(beat);
        return s.frame + std::llround(double(beat - s.beat) * sampleRate * 60.0 / s.bpm);
    }
    int64_t barToBeat(int bar1Based) const {
        if (tempoMap.empty()) return int64_t(bar1Based - 1) * beatsPerBar;
        size_t i = 0;
        while (i + 1 < tempoMap.size() && tempoMap[i + 1].bar <= bar1Based) ++i;
        return tempoMap[i].beat + int64_t(bar1Based - tempoMap[i].bar) * tempoMap[i].bpb;
    }
    int64_t barToFrame(int bar1Based) const { return beatToFrame(barToBeat(bar1Based)); }
    // Tempo que está soando no frame (o maior k com beatToFrame(k) <= f).
    int64_t beatAt(int64_t f) const {
        double fpb = framesPerBeat();
        int64_t k;
        if (tempoMap.empty()) k = int64_t(std::floor(double(f - gridOffset) / fpb));
        else {
            const TempoSeg& s = segForFrame(f);
            fpb = sampleRate * 60.0 / s.bpm;
            k = s.beat + int64_t(std::floor(double(f - s.frame) / fpb));
        }
        while (beatToFrame(k) > f) --k;
        while (beatToFrame(k + 1) <= f) ++k;
        return k;
    }
    // Compasso (a partir de 1) que está soando no frame.
    int barAt(int64_t f) const {
        const int64_t k = beatAt(f);
        if (tempoMap.empty()) return int(std::floor(double(k) / beatsPerBar)) + 1;
        const TempoSeg& s = segForBeat(k);
        return s.bar + int(std::floor(double(k - s.beat) / s.bpb));
    }
    bool isDownbeat(int64_t k) const {
        if (tempoMap.empty()) return ((k % beatsPerBar) + beatsPerBar) % beatsPerBar == 0;
        const TempoSeg& s = segForBeat(k);
        if (s.noAccent) return false;
        return ((k - s.beat) % s.bpb + s.bpb) % s.bpb == 0;
    }
    bool clickAt(int64_t f) const {  // o motor gera o click neste ponto?
        if (tempoMap.empty()) return generateClick || f < 0;
        return f < 0 || segForFrame(f).click;
    }
    // Contagem falada: o tempo que começa em f é da contagem? (antes da música, antes da 1ª seção
    // ou numa seção "Contagem..."). Trechos de medley marcados (TempoSeg::count) contam à parte.
    bool countAt(int64_t f) const {
        if (f < 0) return true;
        if (sections.empty()) return false;
        if (f < sectionStart(0)) return true;
        const int s = sectionAt(f);
        if (s < 0) return false;
        const std::string& n = sections[size_t(s)].name;
        static const char kPre[] = "contagem";
        if (n.size() < sizeof kPre - 1) return false;
        for (size_t i = 0; i + 1 < sizeof kPre; ++i)
            if (char(std::tolower(static_cast<unsigned char>(n[i]))) != kPre[i]) return false;
        return true;
    }
    bool forcedCountAt(int64_t f) const { return !tempoMap.empty() && f >= 0 && segForFrame(f).count; }
    // Número falado no tempo k (1 = tempo 1 do compasso). Meio compasso de anacruse fala os
    // tempos finais do compasso seguinte ("3, 4" em 4/4).
    int countNumber(int64_t k) const {
        if (tempoMap.empty()) return int(((k % beatsPerBar) + beatsPerBar) % beatsPerBar) + 1;
        size_t i = 0;
        while (i + 1 < tempoMap.size() && tempoMap[i + 1].beat <= k) ++i;
        const TempoSeg& s = tempoMap[i];
        const int idx = int(((k - s.beat) % s.bpb + s.bpb) % s.bpb);
        if (s.noAccent) {
            const int full = i + 1 < tempoMap.size() ? tempoMap[i + 1].bpb : s.bpb * 2;
            return std::max(1, full - s.bpb + idx + 1);
        }
        return idx + 1;
    }
    const PitchSeg* pitchAt(int64_t f) const {
        if (pitchMap.empty()) return nullptr;
        size_t i = 0;
        while (i + 1 < pitchMap.size() && pitchMap[i + 1].frame <= f) ++i;
        return &pitchMap[i];
    }
    int64_t sectionStart(int i) const { return barToFrame(sections[i].startBar); }
    int64_t sectionEnd(int i) const { return barToFrame(sections[i].startBar + sections[i].lengthBars); }

    // Índice da seção que contém o frame, ou -1.
    int sectionAt(int64_t frame) const {
        for (int i = int(sections.size()) - 1; i >= 0; --i)
            if (frame >= sectionStart(i) && frame < sectionEnd(i)) return i;
        return -1;
    }

    // Andamento ajustado (−20%..+20%): a música inteira é lida mais rápida/devagar (bpm, offset,
    // seções e stems escalados juntos) e o tom é corrigido no stretcher (pitchFix), então click,
    // guia, seções e pulos seguem o novo andamento sem mudar o tom da banda.
    int tempoPct = 0;        // o que fica no .palco ("tempo_pct")
    double tempo = 1.0;      // fator aplicado agora
    double pitchFix = 0.0;   // semitons de correção (−12·log2(tempo))
    double baseBpm = 0.0;    // valores sem o ajuste (guardados na 1ª vez)
    int64_t baseOffset = 0;
    void setTempoPct(int pct) {
        pct = std::clamp(pct, -20, 20);
        if (tempo == 1.0) {
            baseBpm = bpm;
            baseOffset = gridOffset;
        }
        const double k = 1.0 + double(pct) / 100.0;
        for (auto& s : stems) s.rate = s.rate / tempo * k;
        bpm = baseBpm * k;
        gridOffset = std::llround(double(baseOffset) / k);
        tempo = k;
        tempoPct = pct;
        pitchFix = pct == 0 ? 0.0 : -12.0 * std::log2(k);
        rebuildBarTempoMap();
        finalize();
    }

    // Duração = maior entre o stem mais longo e o fim da última seção.
    void finalize() {
        lengthFrames = 0;
        for (auto& s : stems) {
            lengthFrames = std::max(lengthFrames, s.numFrames());
            s.currentGain = s.muted ? 0.0f : s.gain;
        }
        for (int i = 0; i < int(sections.size()); ++i) lengthFrames = std::max(lengthFrames, sectionEnd(i));
    }
};

// Barramento em que o stem soa: click e guia ficam nos deles; o resto vai para o
// barramento do grupo ou para a Banda ("Outros").
inline int stemOutBus(const Stem& s) {
    if (s.bus == BusClick || s.bus == BusGuide) return s.bus;
    if (s.group >= BusDrums && s.group < kNumBuses) return s.group;
    return BusBand;
}

// Como a música i passa para a música i+1 na setlist.
enum class TransitionMode {
    Stop,         // para no fim e deixa a próxima preparada
    AutoAdvance,  // emenda na próxima, com contagem opcional (click) no intervalo
    Crossfade     // começa a próxima antes do fim, com fade cruzado
};

struct Transition {
    TransitionMode mode = TransitionMode::Stop;
    double gapSeconds = 0.0;        // AutoAdvance: intervalo com click antes da próxima
    double crossfadeSeconds = 4.0;  // Crossfade: duração do fade
};

// Converte "C", "C#", "Db", "Am", "F#m"... em 0..11. Retorna -1 se inválido.
inline int parseKey(const std::string& s) {
    if (s.empty()) return -1;
    static const int base[] = {9, 11, 0, 2, 4, 5, 7};  // A B C D E F G
    const char c = char(s[0] & ~0x20);
    if (c < 'A' || c > 'G') return -1;
    int k = base[c - 'A'];
    if (s.size() > 1 && s[1] == '#') ++k;
    if (s.size() > 1 && s[1] == 'b') --k;
    return (k + 12) % 12;
}

}  // namespace palco
