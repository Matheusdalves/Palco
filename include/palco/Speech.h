#pragma once
// Reconhecimento de voz offline (whisper.cpp) para entender as falas da guia:
// "Refrão", "Ponte", "Verse 2"... Só é usado na importação, nunca durante o
// show. Sem o arquivo do modelo (ou num build sem PALCO_SPEECH), tudo continua
// funcionando, só que as seções ficam com nomes provisórios.
#include <memory>
#include <string>
#include <vector>

#include "palco/Import.h"
#include "palco/StemAudio.h"

namespace palco {

class SpeechRecognizer {
public:
    // Carrega o modelo (ex.: ggml-base-q5_1.bin). nullptr se não der.
    static std::unique_ptr<SpeechRecognizer> open(const std::string& modelPathUtf8, std::string& error);
    ~SpeechRecognizer();

    // Texto falado em cada trecho (em frames do arquivo), um por trecho.
    // Seguro para chamar de várias threads (uma de cada vez por dentro).
    std::vector<std::string> transcribe(const StemAudio& audio, const std::vector<GuideCue>& cues);

    static bool available();  // false se o build não tem reconhecimento de voz

private:
    SpeechRecognizer() = default;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace palco
