#pragma once
// Contagem falada ("1, 2, 3, 4"): as vozes dos números que o motor fala em cada tempo da
// contagem, por cima do click (no barramento do Click, só no ponto/fone).
//
// As vozes ficam numa pasta com 1.wav, 2.wav, ... 12.wav (uma palavra por arquivo). O Palco
// grava essa pasta com a voz do sistema (Windows/Mac) na primeira vez; a pessoa pode trocar
// os arquivos pelas próprias gravações.
#include <string>
#include <vector>

namespace palco {

struct CountVoice {
    static constexpr int kMaxNumber = 12;
    double sampleRate = 48000.0;
    // number[n - 1] = a palavra "n" em mono, sem silêncio no começo. Vazio = esse número não fala.
    std::vector<float> number[kMaxNumber];
    bool empty() const {
        for (const auto& v : number)
            if (!v.empty()) return false;
        return true;
    }
};

// Lê <pasta>/1.wav..12.wav (os que existirem). Cada um vira mono, perde o silêncio do começo e
// do fim, ganha uma rampa curta nas pontas e é normalizado (pico 0,6, como o click). Os arquivos
// ficam na taxa original; o motor converte ao tocar. false se nenhum número foi lido.
bool loadCountVoice(const std::string& folder, CountVoice& out, std::string& error);

// Mesmo tratamento para amostras já na memória (testes e vozes geradas): mono, taxa `sr`.
std::vector<float> prepareCountWord(const std::vector<float>& mono, double sr);

}  // namespace palco
