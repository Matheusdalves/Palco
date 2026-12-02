// Renderiza uma música para um WAV multicanal, sem placa de som.
// Útil para conferir o roteamento: cada canal do WAV é uma saída física.
//
//   palco_render <musica.palco | --demo> <saida.wav> [--outputs N] [--split]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "Utf8Args.h"
#include "miniaudio.h"
#include "palco/Engine.h"
#include "palco/SongLoader.h"

int main(int argc, char** argv) {
    const std::vector<std::string> args = utf8Args(argc, argv);
    argc = int(args.size());
    std::vector<const char*> argvUtf8;
    for (const auto& a : args) argvUtf8.push_back(a.c_str());
    const char* const* av = argvUtf8.data();
    if (argc < 3) {
        std::fprintf(stderr, "uso: palco_render <musica.palco | --demo> <saida.wav> [--outputs N] [--split]\n");
        return 1;
    }
    palco::EngineConfig cfg;
    cfg.sampleRate = 48000;
    cfg.numOutputs = 4;
    for (int i = 3; i < argc; ++i) {
        if (!std::strcmp(av[i], "--outputs") && i + 1 < argc) cfg.numOutputs = std::atoi(av[++i]);
        else if (!std::strcmp(av[i], "--split")) cfg.splitStereo = true;
    }
    std::string err;
    const std::string a1 = av[1];
    const bool medley = a1.size() > 7 && a1.compare(a1.size() - 7, 7, ".medley") == 0;
    auto song = medley ? palco::openMedleyFile(a1, argc > 4 && !std::strcmp(av[argc - 2], "--lib") ? av[argc - 1] : "", err)
              : std::strcmp(av[1], "--demo") ? palco::openSong(av[1], cfg.sampleRate, err)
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
#ifdef _WIN32
    const ma_result opened = ma_encoder_init_file_w(std::filesystem::u8path(av[2]).wstring().c_str(), &ecfg, &enc);
#else
    const ma_result opened = ma_encoder_init_file(av[2], &ecfg, &enc);
#endif
    if (opened != MA_SUCCESS) {
        std::fprintf(stderr, "erro: não consegui criar %s\n", av[2]);
        return 1;
    }
    std::vector<float> buf(512 * size_t(cfg.numOutputs));
    for (int64_t done = 0; done < total; done += 512) {
        engine.processInterleaved(buf.data(), 512);
        ma_encoder_write_pcm_frames(&enc, buf.data(), 512, nullptr);
    }
    ma_encoder_uninit(&enc);
    std::printf("ok: %s (%d canais, %.1f s)\n", av[2], cfg.numOutputs, double(total) / cfg.sampleRate);
    return 0;
}
