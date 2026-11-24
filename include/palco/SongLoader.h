#pragma once
#include <memory>
#include <string>

#include "palco/Song.h"

namespace palco {

// Lê um arquivo de música em texto simples (.palco). Exemplo:
//
//   title Minha Música
//   bpm 72
//   beats 4
//   key E                    # tom (usado pelo pad contínuo)
//   section Intro 1 4        # nome, compasso inicial, número de compassos
//   section Verso 5 8
//   stem bateria.wav band    # arquivo (relativo a este .palco) e barramento
//   stem guia.wav guide      # barramentos: band, click, guide, pad
//
// Os stems (WAV, FLAC ou MP3) são decodificados e convertidos para sampleRate.
std::unique_ptr<Song> loadSongFile(const std::string& path, double sampleRate, std::string& error);

// Música de demonstração sintetizada, para testar roteamento sem ter stems.
// key: 0=C ... 11=B.
std::unique_ptr<Song> makeDemoSong(double sampleRate, double bpm = 90, int key = 0, const std::string& title = "Demo");

struct LoadedSetlist {
    std::string title;
    std::vector<std::unique_ptr<Song>> songs;
    std::vector<Transition> transitions;  // transitions[i]: da música i para a i+1
};

// Lê uma setlist em texto (.setlist). Exemplo:
//
//   title Culto de domingo
//   song luz-da-manha/musica.palco crossfade 4    # crossfade de 4 s para a próxima
//   song rio-de-graca/musica.palco auto 2         # emenda com 2 s de contagem
//   song ao-teu-altar/musica.palco stop           # para e prepara a próxima
//   song demo 120 A                               # música demo (bpm, tom)
bool loadSetlistFile(const std::string& path, double sampleRate, LoadedSetlist& out, std::string& error);

// Setlist de demonstração com três músicas e os três tipos de transição.
LoadedSetlist makeDemoSetlist(double sampleRate);

}  // namespace palco
