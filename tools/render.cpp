// Renderiza uma música para um WAV multicanal, sem placa de som.
// Útil para conferir o roteamento: cada canal do WAV é uma saída física.
//
//   palco_render <musica.palco | --demo> <saida.wav> [--outputs N] [--split]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "miniaudio.h"
#include "palco/Engine.h"
#include "palco/SongLoader.h"

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "uso: palco_render <musica.palco | --demo> <saida.wav> [--outputs N] [--split]\n");
        return 1;
    }
    palco::EngineConfig cfg;
    cfg.sampleRate = 48000;
    cfg.numOutputs = 4;
    for (int i = 3; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--outputs") && i + 1 < argc) cfg.numOutputs = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--split")) cfg.splitStereo = true;
    }
    std::string err;
    auto song = std::strcmp(argv[1], "--demo") ? palco::loadSongFile(argv[1], cfg.sampleRate, err)
                                               : palco::makeDemoSong(cfg.sampleRate, 90, 0, "Demo");
    if (!song) {
        std::fprintf(stderr, "erro: %s\n", err.c_str());
        return 1;
    }
    const int64_t total = song->lengthFrames;
    palco::Engine engine(cfg);
    engine.setSong(std::move(song));
    engine.play();

    ma_encoder_config ecfg = ma_encoder_config_init(ma_encoding_format_wav, ma_format_f32, ma_uint32(cfg.numOutputs),
                                                    ma_uint32(cfg.sampleRate));
    ma_encoder enc;
    if (ma_encoder_init_file(argv[2], &ecfg, &enc) != MA_SUCCESS) {
        std::fprintf(stderr, "erro: não consegui criar %s\n", argv[2]);
        return 1;
    }
    std::vector<float> buf(512 * size_t(cfg.numOutputs));
    for (int64_t done = 0; done < total; done += 512) {
        engine.processInterleaved(buf.data(), 512);
        ma_encoder_write_pcm_frames(&enc, buf.data(), 512, nullptr);
    }
    ma_encoder_uninit(&enc);
    std::printf("ok: %s (%d canais, %.1f s)\n", argv[2], cfg.numOutputs, double(total) / cfg.sampleRate);
    return 0;
}
