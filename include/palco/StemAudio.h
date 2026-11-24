#pragma once
// Áudio de um stem, imutável depois de carregado e compartilhado entre cópias
// da música (shared_ptr): copiar uma Song não duplica o áudio.
//
// Pode apontar para um WAV mapeado na memória (lido direto do disco, sob
// demanda, sem ocupar RAM com a música inteira) ou para amostras decodificadas
// (MP3/FLAC) guardadas em float.
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace palco {

struct StemAudio {
    enum class Format { Float32, Int16, Int24, Int32 };
    Format format = Format::Float32;
    int channels = 1;           // canais no arquivo (usamos os dois primeiros)
    int64_t frames = 0;         // frames na taxa do arquivo
    double sampleRate = 48000;  // taxa do arquivo
    const uint8_t* data = nullptr;  // intercalado
    std::vector<float> owned;       // quando decodificado (data aponta para cá)
    std::shared_ptr<void> mapping;  // mantém o arquivo mapeado vivo
    // Marcadores gravados no WAV (chunk "cue " + rótulos "labl"), em frames do arquivo.
    struct Marker { int64_t frame; std::string label; };
    std::vector<Marker> markers;
    bool memoryMapped() const { return mapping != nullptr; }

    int bytesPerSample() const {
        switch (format) {
            case Format::Int16: return 2;
            case Format::Int24: return 3;
            default: return 4;
        }
    }

    // Amostra (frame, canal) em float -1..1. Sem verificação de limites.
    float sample(int64_t frame, int ch) const {
        const int bps = bytesPerSample();
        const uint8_t* p = data + (size_t(frame) * size_t(channels) + size_t(ch)) * size_t(bps);
        switch (format) {
            case Format::Int16: {
                int16_t v;
                std::memcpy(&v, p, 2);
                return float(v) * (1.0f / 32768.0f);
            }
            case Format::Int24: {
                const int32_t v = int32_t(uint32_t(p[0]) << 8 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 24) >> 8;
                return float(v) * (1.0f / 8388608.0f);
            }
            case Format::Int32: {
                int32_t v;
                std::memcpy(&v, p, 4);
                return float(double(v) * (1.0 / 2147483648.0));
            }
            default: {
                float v;
                std::memcpy(&v, p, 4);
                return v;
            }
        }
    }
};

}  // namespace palco
