#pragma once
// Medley: uma "música virtual" feita de trechos (seções) de VS diferentes. O áudio é lido das
// pastas originais; nada nos VS é alterado. Cada trecho mantém o seu andamento e o seu tom
// (com ajuste opcional), e o motor recebe uma Song comum com mapa de andamento/tom por trecho.
//
// Arquivo .medley (texto UTF-8, em Documentos\Palco\VS\Medleys):
//   nome Louvor de abertura
//   trecho <tom> <andamento %> <junção 0 corte|1 crossfade> <compassos do crossfade> <compassos de pausa> <seção>\t<VS>\t<rótulo>
//   compassos <N> <0 seguinte|1 anterior> <click> <contagem falada> <pad>\t<rótulo>   (compassos vazios)
#include <memory>
#include <string>
#include <vector>

#include "palco/Song.h"

namespace palco {

struct MedleySegment {
    std::string source;  // pasta do VS (ou .palco); no arquivo, relativo à biblioteca ("lib:…")
    int section = 0;     // índice da seção no VS
    std::string label;   // nome no medley (vazio = nome da seção)
    int transpose = 0;   // semitons a mais neste trecho
    int tempoPct = 0;    // andamento a mais neste trecho (%)
    int join = 0;        // entrada vindo de outra música: 0 corte no compasso, 1 crossfade
    int xfadeBars = 1;   // 1..4
    int gapBars = 0;     // contagem/pausa antes deste trecho (vindo de outra música); -1 = meio compasso (os tempos finais)
    // "Compassos vazios" (pausa em qualquer ponto): a banda fica em silêncio; andamento e compasso
    // do trecho seguinte (ou do anterior); click e pad opcionais.
    bool rest = false;
    int restBars = 1;      // 1..16
    int restRef = 0;       // 0 = trecho seguinte, 1 = trecho anterior
    bool restClick = true, restCount = false, restPad = true;
};

struct Medley {
    std::string name;
    std::vector<MedleySegment> segments;
};

std::string medleyToText(const Medley& m);
bool medleyFromText(const std::string& text, Medley& m, std::string& err);

// Monta a música virtual. sources[i] = o VS do trecho i, já carregado (o mesmo ponteiro para
// trechos da mesma música). Os stems são casados por papel e grupo (bateria com bateria…); o que
// não existir num trecho fica em silêncio.
std::unique_ptr<Song> buildMedleySong(const Medley& m, const std::vector<const Song*>& sources, std::string& err);

}  // namespace palco
