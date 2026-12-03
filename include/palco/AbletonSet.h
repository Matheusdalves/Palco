#pragma once
// Leitura do projeto do Ableton (.als) que vem nos pacotes de multitrack
// (ex.: MultiTracks.com): andamento exato (com o mapa de tempo), fórmula de
// compasso e os marcadores (locators) com o nome de cada seção.
#include <string>
#include <vector>

namespace palco {

struct AbletonSet {
    struct TempoPoint { double beat, bpm; };
    struct Locator { double beat; std::string name; };
    std::vector<TempoPoint> tempo;   // ordem de tempo; o primeiro vale desde o começo
    std::vector<Locator> locators;   // ordem de tempo
    int beatsPerBar = 4;
    int beatUnit = 4;
    double clipStartBeat = 0.0;      // onde os áudios começam na linha do tempo

    double initialBpm() const { return tempo.empty() ? 0.0 : tempo.front().bpm; }
    bool tempoChanges() const;       // muda de andamento em algum ponto
    double beatToSeconds(double beat) const;  // segundos desde o início dos áudios
};

// Descompacta um arquivo gzip inteiro (o .als é XML em gzip).
bool gunzip(const std::vector<unsigned char>& in, std::string& out);

bool readAbletonSet(const std::string& path, AbletonSet& out, std::string& error);

}  // namespace palco
