// Toca uma música numa placa de som real, com controle pelo terminal.
//
//   palco_play --list
//   palco_play <musica.palco | --demo> [--device N] [--outputs N] [--buffer FRAMES] [--split]
//
// Comandos (digite e aperte Enter):
//   p        tocar / pausar          j N   pular para a seção N no próximo compasso
//   jn N     pular agora             je N  pular no fim da seção atual
//   l        liga/desliga loop       e     parar no fim da seção
//   m N      muta/desmuta stem N     v B G volume do barramento B (0 banda,1 click,2 guia,3 pad)
//   r B L R  rotear barramento B para saídas L e R (começando em 1)
//   s        status                  q     sair
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "miniaudio.h"
#include "palco/Engine.h"
#include "palco/SongLoader.h"

static void dataCallback(ma_device* device, void* output, const void*, ma_uint32 frames) {
    static_cast<palco::Engine*>(device->pUserData)->processInterleaved(static_cast<float*>(output), int(frames));
}

int main(int argc, char** argv) {
    ma_context ctx;
    if (ma_context_init(nullptr, 0, nullptr, &ctx) != MA_SUCCESS) {
        std::fprintf(stderr, "erro: não consegui iniciar o áudio\n");
        return 1;
    }
    ma_device_info* infos = nullptr;
    ma_uint32 count = 0;
    ma_context_get_devices(&ctx, &infos, &count, nullptr, nullptr);

    if (argc < 2 || !std::strcmp(argv[1], "--list")) {
        std::printf("Backend: %s\nSaídas de áudio:\n", ma_get_backend_name(ctx.backend));
        for (ma_uint32 i = 0; i < count; ++i) {
            ma_device_info full;
            ma_context_get_device_info(&ctx, ma_device_type_playback, &infos[i].id, &full);
            ma_uint32 maxCh = 0;
            for (ma_uint32 f = 0; f < full.nativeDataFormatCount; ++f)
                if (full.nativeDataFormats[f].channels > maxCh) maxCh = full.nativeDataFormats[f].channels;
            std::printf("  [%u] %s%s  (até %u canais)\n", i, infos[i].name, infos[i].isDefault ? "  [padrão]" : "",
                        maxCh);
        }
        if (argc < 2) std::printf("\nuso: palco_play <musica.palco | --demo> [--device N] [--outputs N] [--buffer FRAMES] [--split]\n");
        ma_context_uninit(&ctx);
        return 0;
    }

    palco::EngineConfig cfg;
    cfg.sampleRate = 48000;
    cfg.numOutputs = 2;
    int deviceIndex = -1;
    ma_uint32 bufferFrames = 256;
    for (int i = 2; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--device") && i + 1 < argc) deviceIndex = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--outputs") && i + 1 < argc) cfg.numOutputs = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--buffer") && i + 1 < argc) bufferFrames = ma_uint32(std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--split")) cfg.splitStereo = true;
    }

    std::string err;
    auto song = std::strcmp(argv[1], "--demo") ? palco::loadSongFile(argv[1], cfg.sampleRate, err)
                                               : palco::makeDemoSong(cfg.sampleRate);
    if (!song) {
        std::fprintf(stderr, "erro: %s\n", err.c_str());
        return 1;
    }
    std::vector<std::string> sectionNames, stemNames;
    for (auto& s : song->sections) sectionNames.push_back(s.name);
    for (auto& s : song->stems) stemNames.push_back(s.name);
    std::vector<bool> muted(stemNames.size(), false);

    palco::Engine engine(cfg);
    engine.setSong(std::move(song));

    ma_device_config dcfg = ma_device_config_init(ma_device_type_playback);
    dcfg.playback.format = ma_format_f32;
    dcfg.playback.channels = ma_uint32(engine.config().numOutputs);
    dcfg.sampleRate = ma_uint32(cfg.sampleRate);
    dcfg.periodSizeInFrames = bufferFrames;
    dcfg.performanceProfile = ma_performance_profile_low_latency;
    dcfg.noPreSilencedOutputBuffer = MA_TRUE;
    dcfg.dataCallback = dataCallback;
    dcfg.pUserData = &engine;
    if (deviceIndex >= 0 && ma_uint32(deviceIndex) < count) dcfg.playback.pDeviceID = &infos[deviceIndex].id;

    ma_device device;
    if (ma_device_init(&ctx, &dcfg, &device) != MA_SUCCESS || ma_device_start(&device) != MA_SUCCESS) {
        std::fprintf(stderr, "erro: não consegui abrir o dispositivo com %d canais\n", engine.config().numOutputs);
        return 1;
    }
    std::printf("Tocando em '%s' (%s), %u canais, %u Hz, buffer %u frames (~%.1f ms)\n", device.playback.name,
                ma_get_backend_name(ctx.backend), device.playback.channels, device.sampleRate,
                device.playback.internalPeriodSizeInFrames,
                1000.0 * device.playback.internalPeriodSizeInFrames / device.sampleRate);
    std::printf("Seções:");
    for (size_t i = 0; i < sectionNames.size(); ++i) std::printf(" %zu=%s", i + 1, sectionNames[i].c_str());
    std::printf("\nStems:");
    for (size_t i = 0; i < stemNames.size(); ++i) std::printf(" %zu=%s", i + 1, stemNames[i].c_str());
    std::printf("\nDigite p para tocar, q para sair.\n");

    bool loop = false;
    std::string line;
    while (std::printf("> "), std::fflush(stdout), std::getline(std::cin, line)) {
        std::istringstream ss(line);
        std::string cmd;
        ss >> cmd;
        int a = 0, b = 0;
        float g = 0;
        if (cmd == "q") break;
        else if (cmd == "p") engine.isPlaying() ? engine.pause() : engine.play();
        else if (cmd == "j" && ss >> a) engine.jumpToSection(a - 1, palco::Quantize::NextBar);
        else if (cmd == "jn" && ss >> a) engine.jumpToSection(a - 1, palco::Quantize::Immediate);
        else if (cmd == "je" && ss >> a) engine.jumpToSection(a - 1, palco::Quantize::SectionEnd);
        else if (cmd == "l") { loop = !loop; engine.setLoopSection(loop); std::printf("loop %s\n", loop ? "ligado" : "desligado"); }
        else if (cmd == "e") engine.setStopAtSectionEnd(true);
        else if (cmd == "m" && ss >> a && a >= 1 && a <= int(muted.size())) { muted[a - 1] = !muted[a - 1]; engine.setStemMute(a - 1, muted[a - 1]); }
        else if (cmd == "v" && ss >> a >> g) engine.setBusGain(a, g);
        else if (cmd == "r" && ss >> a >> b) { int c = b; ss >> c; engine.routeStereo(a, b - 1, c - 1); }
        else if (cmd == "s" || cmd.empty()) {
            const int s = engine.currentSection();
            std::printf("%s  %.2f s  seção: %s\n", engine.isPlaying() ? "tocando" : "parado",
                        double(engine.positionFrames()) / cfg.sampleRate, s >= 0 ? sectionNames[size_t(s)].c_str() : "-");
        } else std::printf("comando não reconhecido\n");
        engine.collectGarbage();
    }
    ma_device_uninit(&device);
    ma_context_uninit(&ctx);
    return 0;
}
