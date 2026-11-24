#pragma once
// Abre arquivos de áudio para os stems.
//  - WAV PCM (16, 24 ou 32 bits) e WAV float: mapeado na memória, lido do
//    disco sob demanda. Um VS de 2 GB não ocupa 2 GB de RAM.
//  - MP3 e FLAC (e WAV em formatos raros): decodificados para float.
#include <memory>
#include <string>

#include "palco/StemAudio.h"

namespace palco {

// path em UTF-8. decodeRate: taxa para decodificar MP3/FLAC (a do Engine).
std::shared_ptr<const StemAudio> openAudioFile(const std::string& path, double decodeRate, std::string& error);

// Lê o começo do áudio (até maxFrames) em float intercalado, para análise.
std::vector<float> readFrames(const StemAudio& a, int64_t maxFrames);

// Tira da memória do programa as páginas de um WAV mapeado entre dois quadros
// (no arquivo). Os dados continuam no disco e voltam sozinhos se forem lidos de
// novo. Não faz nada se o áudio não for mapeado.
void releasePages(const StemAudio& a, int64_t fromFrame, int64_t toFrame);

}  // namespace palco
