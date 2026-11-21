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
//   section Intro 1 4        # nome, compasso inicial, número de compassos
//   section Verso 5 8
//   stem bateria.wav band    # arquivo (relativo a este .palco) e barramento
//   stem guia.wav guide      # barramentos: band, click, guide, pad
//
// Os stems (WAV, FLAC ou MP3) são decodificados e convertidos para sampleRate.
std::unique_ptr<Song> loadSongFile(const std::string& path, double sampleRate, std::string& error);

// Música de demonstração sintetizada, para testar roteamento sem ter stems.
std::unique_ptr<Song> makeDemoSong(double sampleRate);

}  // namespace palco
