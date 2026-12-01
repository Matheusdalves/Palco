#pragma once
// Reconhecimento de VS (multitracks): a partir de uma pasta com um arquivo de
// áudio por instrumento, descobre o papel de cada stem pelo nome do arquivo,
// o tom e o BPM pelo nome da pasta e o BPM e o início pelo próprio click.
#include <cstdint>
#include <string>
#include <vector>

namespace palco {

// Cancelar importações em andamento (ao fechar o programa); as análises longas param no meio.
void setImportCancel(bool cancel);
bool importCancelled();

struct StemRole {
    int bus;           // BusBand, BusClick, BusGuide ou BusPad
    std::string role;  // "Click", "Guia", "Pad", "Bateria", "Baixo", ...
};

// Classifica pelo nome do arquivo (português, inglês e espanhol), sem acentos e
// sem diferenciar maiúsculas. Ex.: "03 Voz Guia.wav" -> Guia, "BATERIA.mp3" -> Bateria.
StemRole classifyStem(const std::string& fileName);

// Grupo do mixer/roteamento de um stem: BusDrums, BusPerc, BusBass, BusGtr, BusKeys,
// BusVox, ou -1 (sem grupo: sai pela Banda). Click e guia não têm grupo; pads do VS
// ficam em Teclas. Usa as palavras do nome e, por último, o papel do classifyStem.
int stemGroupBus(const std::string& fileName, int bus, const std::string& role);
// Preenche Stem::group de todos os stems da música (chamado ao abrir uma música).
void assignStemGroups(struct Song& song);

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

// Falas da guia ("Refrão", "Ponte", "1, 2, 3, 4"...): trechos com voz entre
// silêncios, em frames. Não reconhece as palavras, só onde elas estão.
struct GuideCue { int64_t start = 0, end = 0; };
std::vector<GuideCue> findGuideCues(const float* samples, int64_t frames, int channels, double sampleRate);
// Mesmo, lendo direto de um stem (WAV mapeado), em frames do arquivo.
std::vector<GuideCue> findGuideCues(const struct StemAudio& audio);

// Avisos da guia: falas a menos de um compasso uma da outra formam um aviso só
// ("Refrão... 1, 2, 3, 4"), e a seção começa no primeiro tempo 1 depois dele.
struct CueGroup {
    int bar = 1;                   // compasso (começando em 1) onde a seção começa
    size_t firstCue = 0, endCue = 0;  // falas [firstCue, endCue) do aviso
};
std::vector<CueGroup> groupGuideCues(const std::vector<GuideCue>& cues, int64_t gridOffset, double framesPerBar,
                                     int totalBars);
// Só os compassos.
std::vector<int> sectionBarsFromCues(const std::vector<GuideCue>& cues, int64_t gridOffset, double framesPerBar,
                                     int totalBars);

// Texto para comparar nomes de arquivo: minúsculas, sem acentos, tanto faz se
// o acento veio junto da letra (NFC, Windows) ou separado (NFD, Mac/Telegram).
std::string foldForCompare(const std::string& utf8);
// Junta letra + acento solto (NFD, como o Mac grava nomes) em letra acentuada (NFC).
std::string composeAccents(const std::string& utf8);

// Nome padronizado de seção a partir de um texto (marcador do WAV ou fala da
// guia): "chorus 2" -> "Refrão 2", "VERSO" -> "Verso". Vazio se não reconhecer.
std::string sectionNameFromText(const std::string& text);

}  // namespace palco
