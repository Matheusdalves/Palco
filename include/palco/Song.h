#pragma once
#include <algorithm>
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

    // Duração em frames do Engine.
    int64_t numFrames() const {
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

    double framesPerBeat() const { return sampleRate * 60.0 / bpm; }
    double framesPerBar() const { return framesPerBeat() * beatsPerBar; }
    int64_t beatToFrame(int64_t beat) const { return gridOffset + std::llround(double(beat) * framesPerBeat()); }
    int64_t barToFrame(int bar1Based) const { return beatToFrame(int64_t(bar1Based - 1) * beatsPerBar); }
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
