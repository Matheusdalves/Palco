#pragma once
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace palco {

// Barramentos fixos da prova técnica. Cada barramento é estéreo e vai para as
// saídas físicas através da matriz de roteamento do Engine.
enum Bus : int {
    BusBand = 0,   // banda (vai para o PA / FOH)
    BusClick = 1,  // click gerado pelo motor (só no ponto)
    BusGuide = 2,  // guia falada (só no ponto)
    BusPad = 3,    // pads e ambiências
    kNumBuses = 4
};

struct Stem {
    std::string name;
    int numChannels = 1;          // 1 ou 2
    std::vector<float> samples;   // intercalado, na taxa de amostragem do Engine
    int bus = BusBand;
    float gain = 1.0f;
    bool muted = false;

    // Estado de execução, pertence à thread de áudio depois de setSong().
    float currentGain = 1.0f;

    int64_t numFrames() const { return numChannels > 0 ? int64_t(samples.size()) / numChannels : 0; }
};

struct Section {
    std::string name;
    int startBar = 1;    // compasso inicial, começando em 1
    int lengthBars = 4;
};

struct Song {
    std::string title;
    double sampleRate = 48000.0;
    double bpm = 120.0;          // andamento constante nesta prova técnica
    int beatsPerBar = 4;
    std::vector<Stem> stems;
    std::vector<Section> sections;
    int64_t lengthFrames = 0;    // calculado por finalize()

    double framesPerBeat() const { return sampleRate * 60.0 / bpm; }
    double framesPerBar() const { return framesPerBeat() * beatsPerBar; }
    int64_t beatToFrame(int64_t beat) const { return std::llround(double(beat) * framesPerBeat()); }
    int64_t barToFrame(int bar1Based) const { return beatToFrame(int64_t(bar1Based - 1) * beatsPerBar); }
    int64_t sectionStart(int i) const { return barToFrame(sections[i].startBar); }
    int64_t sectionEnd(int i) const { return barToFrame(sections[i].startBar + sections[i].lengthBars); }

    // Índice da seção que contém o frame, ou -1.
    int sectionAt(int64_t frame) const {
        for (int i = int(sections.size()) - 1; i >= 0; --i)
            if (frame >= sectionStart(i) && frame < sectionEnd(i)) return i;
        return -1;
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

}  // namespace palco
