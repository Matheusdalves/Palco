#pragma once
// Reconhecimento de VS (multitracks): a partir de uma pasta com um arquivo de
// áudio por instrumento, descobre o papel de cada stem pelo nome do arquivo,
// o tom e o BPM pelo nome da pasta e o BPM e o início pelo próprio click.
#include <cstdint>
#include <string>
#include <vector>

namespace palco {

struct StemRole {
    int bus;           // BusBand, BusClick, BusGuide ou BusPad
    std::string role;  // "Click", "Guia", "Pad", "Bateria", "Baixo", ...
};

// Classifica pelo nome do arquivo (português, inglês e espanhol), sem acentos e
// sem diferenciar maiúsculas. Ex.: "03 Voz Guia.wav" -> Guia, "BATERIA.mp3" -> Bateria.
StemRole classifyStem(const std::string& fileName);

// Procura o tom em textos como "Luz da Manhã [E]", "Rio - Tom Ab - 72bpm", "(F#m)".
// Retorna 0..11 ou -1. Tom menor vira a tônica (Am -> A).
int keyFromText(const std::string& text);

// Procura o BPM em textos como "72bpm", "128 BPM". Retorna 0 se não achar.
double bpmFromText(const std::string& text);

struct ClickAnalysis {
    double bpm = 0.0;        // 0 se não deu para estimar
    int64_t firstBeat = 0;   // frame do primeiro click
    int beatsPerBar = 4;     // pelo acento (click mais forte), quando dá
};

// Analisa um stem de click (mono ou estéreo intercalado) e estima o andamento.
ClickAnalysis analyzeClick(const float* samples, int64_t frames, int channels, double sampleRate);

}  // namespace palco
