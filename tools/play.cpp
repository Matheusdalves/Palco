// Toca uma música ou setlist numa placa de som real, com controle pelo
// terminal e por MIDI.
//
//   palco_play --list
//   palco_play <pasta do VS | musica.palco | lista.setlist | --demo> [opções]
//
// Opções:
//   --device N        saída de áudio (veja --list)
//   --outputs N       número de saídas usadas (2, 4, 8...)
//   --buffer FRAMES   tamanho do buffer (padrão 256)
//   --split           2 saídas: click e guia no L, banda no R
//   --midi N          porta MIDI de entrada (veja --list)
//   --midi-map ARQ    mapa MIDI personalizado (veja README)
//
// Comandos (digite e aperte Enter):
//   p        tocar / pausar          j N   pular para a seção N no próximo compasso
//   jn N     pular agora             je N  pular no fim da seção atual
//   l        liga/desliga loop       e     parar no fim da seção
//   n / b    próxima / anterior      g N   ir para a música N
//   pad      liga/desliga o pad      m N   muta/desmuta stem N da música atual
//   v B G    volume do barramento B (0 banda, 1 click, 2 guia, 3 pad)
//   r B L R  rotear barramento B para saídas L e R (começando em 1)
//   s        status                  q     sair
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "RtMidi.h"
#include "Utf8Args.h"
#include "miniaudio.h"
#include "palco/Engine.h"
#include "palco/MidiControl.h"
#include "palco/Prefetcher.h"
#include "palco/SongLoader.h"

namespace {

void dataCallback(ma_device* device, void* output, const void*, ma_uint32 frames) {
    static_cast<palco::Engine*>(device->pUserData)->processInterleaved(static_cast<float*>(output), int(frames));
}

void midiCallback(double, std::vector<unsigned char>* msg, void* user) {
    if (msg && !msg->empty()) static_cast<palco::MidiController*>(user)->handleMessage(msg->data(), msg->size());
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

const char* transitionName(const palco::Transition& t) {
    switch (t.mode) {
        case palco::TransitionMode::Crossfade: return "crossfade";
        case palco::TransitionMode::AutoAdvance: return "automático";
        default: return "parar";
    }
}

void listMidiPorts() {
    try {
        RtMidiIn in;
        const unsigned n = in.getPortCount();
        std::printf("Entradas MIDI:%s\n", n ? "" : " nenhuma");
        for (unsigned i = 0; i < n; ++i) std::printf("  [%u] %s\n", i, in.getPortName(i).c_str());
    } catch (const RtMidiError& e) {
        std::printf("MIDI indisponível: %s\n", e.getMessage().c_str());
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args = utf8Args(argc, argv);
    argc = int(args.size());
    auto arg = [&](int i) { return args[size_t(i)].c_str(); };
    ma_context ctx;
    if (ma_context_init(nullptr, 0, nullptr, &ctx) != MA_SUCCESS) {
        std::fprintf(stderr, "erro: não consegui iniciar o áudio\n");
        return 1;
    }
    ma_device_info* infos = nullptr;
    ma_uint32 count = 0;
    ma_context_get_devices(&ctx, &infos, &count, nullptr, nullptr);

    if (argc < 2 || !std::strcmp(arg(1), "--list")) {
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
        listMidiPorts();
        if (argc < 2) std::printf("\nuso: palco_play <pasta do VS | musica.palco | lista.setlist | --demo> [--device N] [--outputs N] [--buffer FRAMES] [--split] [--midi N] [--midi-map ARQ]\n");
        ma_context_uninit(&ctx);
        return 0;
    }

    palco::EngineConfig cfg;
    cfg.sampleRate = 48000;
    cfg.numOutputs = 2;
    int deviceIndex = -1, midiPort = -1;
    std::string midiMapPath;
    ma_uint32 bufferFrames = 256;
    for (int i = 2; i < argc; ++i) {
        if (!std::strcmp(arg(i), "--device") && i + 1 < argc) deviceIndex = std::atoi(arg(++i));
        else if (!std::strcmp(arg(i), "--outputs") && i + 1 < argc) cfg.numOutputs = std::atoi(arg(++i));
        else if (!std::strcmp(arg(i), "--buffer") && i + 1 < argc) bufferFrames = ma_uint32(std::atoi(arg(++i)));
        else if (!std::strcmp(arg(i), "--split")) cfg.splitStereo = true;
        else if (!std::strcmp(arg(i), "--midi") && i + 1 < argc) midiPort = std::atoi(arg(++i));
        else if (!std::strcmp(arg(i), "--midi-map") && i + 1 < argc) midiMapPath = arg(++i);
    }

    // Carrega música, setlist ou demo.
    palco::LoadedSetlist list;
    std::string err;
    const std::string src = args[1];
    if (src == "--demo") {
        list = palco::makeDemoSetlist(cfg.sampleRate);
    } else if (endsWith(src, ".setlist")) {
        if (!palco::loadSetlistFile(src, cfg.sampleRate, list, err)) {
            std::fprintf(stderr, "erro: %s\n", err.c_str());
            return 1;
        }
    } else {
        palco::ImportReport rep;
        auto song = palco::openSong(src, cfg.sampleRate, err, &rep);
        if (!song) {
            std::fprintf(stderr, "erro: %s\n", err.c_str());
            return 1;
        }
        if (!rep.stems.empty()) {
            std::printf("VS reconhecido: %s  (%g BPM, %s)\n", song->title.c_str(), song->bpm, rep.bpmSource.c_str());
            for (const auto& s : rep.stems) std::printf("  %-10s %s\n", s.role.c_str(), s.file.c_str());
            for (const auto& w : rep.warnings) std::printf("  aviso: %s\n", w.c_str());
        }
        list.songs.push_back(std::move(song));
    }
    // Guarda nomes para o terminal antes de entregar as músicas ao motor.
    struct Info { std::string title; std::vector<std::string> sections, stems; };
    std::vector<Info> info;
    for (auto& s : list.songs) {
        Info in{s->title.empty() ? "Sem título" : s->title, {}, {}};
        for (auto& sec : s->sections) in.sections.push_back(sec.name);
        for (auto& st : s->stems) in.stems.push_back(st.name);
        info.push_back(in);
    }
    std::vector<palco::Transition> transitions = list.transitions;

    palco::Engine engine(cfg);
    palco::Prefetcher prefetch(engine);  // lê do disco antes de tocar
    {
        std::vector<const palco::Song*> refs;
        for (auto& s : list.songs) refs.push_back(s.get());
        prefetch.setSongs(refs);
    }
    engine.setSetlist(std::move(list.songs), list.transitions);

    // MIDI
    palco::MidiController midi(engine);
    if (!midiMapPath.empty()) {
        std::ifstream f(std::filesystem::u8path(midiMapPath));
        std::stringstream text;
        text << f.rdbuf();
        if (!f || !midi.loadMap(text.str(), err)) {
            std::fprintf(stderr, "erro no mapa MIDI: %s\n", f ? err.c_str() : "arquivo não encontrado");
            return 1;
        }
    }
    std::unique_ptr<RtMidiIn> midiIn;
    if (midiPort >= 0) {
        try {
            midiIn = std::make_unique<RtMidiIn>();
            midiIn->openPort(unsigned(midiPort));
            midiIn->setCallback(&midiCallback, &midi);
            std::printf("MIDI: ouvindo '%s'\n", midiIn->getPortName(unsigned(midiPort)).c_str());
        } catch (const RtMidiError& e) {
            std::fprintf(stderr, "erro MIDI: %s\n", e.getMessage().c_str());
            return 1;
        }
    }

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
    std::printf("Setlist:\n");
    for (size_t i = 0; i < info.size(); ++i)
        std::printf("  %zu. %s%s%s\n", i + 1, info[i].title.c_str(), i + 1 < info.size() ? "  -> " : "",
                    i + 1 < info.size() ? transitionName(i < transitions.size() ? transitions[i] : palco::Transition{}) : "");
    std::printf("Digite p para tocar, s para status, q para sair.\n");

    std::vector<std::vector<bool>> muted;
    for (auto& in : info) muted.emplace_back(in.stems.size(), false);
    std::string line;
    while (std::printf("> "), std::fflush(stdout), std::getline(std::cin, line)) {
        std::istringstream ss(line);
        std::string cmd;
        ss >> cmd;
        int a = 0, b = 0;
        float g = 0;
        const int songIdx = std::max(0, engine.currentSong());
        if (cmd == "q") break;
        else if (cmd == "p") engine.isPlaying() ? engine.pause() : engine.play();
        else if (cmd == "j" && ss >> a) engine.jumpToSection(a - 1, palco::Quantize::NextBar);
        else if (cmd == "jn" && ss >> a) engine.jumpToSection(a - 1, palco::Quantize::Immediate);
        else if (cmd == "je" && ss >> a) engine.jumpToSection(a - 1, palco::Quantize::SectionEnd);
        else if (cmd == "l") { engine.setLoopSection(!engine.isLoopEnabled()); std::printf("loop %s\n", engine.isLoopEnabled() ? "desligado" : "ligado"); }
        else if (cmd == "e") engine.setStopAtSectionEnd(true);
        else if (cmd == "n") engine.nextSong();
        else if (cmd == "b") engine.previousSong();
        else if (cmd == "g" && ss >> a) engine.goToSong(a - 1);
        else if (cmd == "pad") { engine.setPadEnabled(!engine.isPadEnabled()); std::printf("pad %s\n", engine.isPadEnabled() ? "desligado" : "ligado"); }
        else if (cmd == "m" && ss >> a && size_t(songIdx) < muted.size() && a >= 1 && a <= int(muted[size_t(songIdx)].size())) {
            auto&& m = muted[size_t(songIdx)][size_t(a - 1)];
            m = !m;
            engine.setStemMute(a - 1, m);
        }
        else if (cmd == "v" && ss >> a >> g) engine.setBusGain(a, g);
        else if (cmd == "r" && ss >> a >> b) { int c = b; ss >> c; engine.routeStereo(a, b - 1, c - 1); }
        else if (cmd == "s" || cmd.empty()) {
            const int s = engine.currentSection();
            const Info& in = info[size_t(songIdx)];
            std::printf("%s  música %d/%zu: %s  %.2f s  seção: %s%s%s%s\n", engine.isPlaying() ? "tocando" : "parado",
                        songIdx + 1, info.size(), in.title.c_str(), double(engine.positionFrames()) / cfg.sampleRate,
                        s >= 0 && size_t(s) < in.sections.size() ? in.sections[size_t(s)].c_str() : "-",
                        engine.isLoopEnabled() ? "  [loop]" : "", engine.isPadEnabled() ? "  [pad]" : "",
                        engine.isCrossfading() ? "  [crossfade]" : "");
        } else std::printf("comando não reconhecido\n");
        engine.collectGarbage();
    }
    if (midiIn) midiIn->closePort();
    ma_device_uninit(&device);
    ma_context_uninit(&ctx);
    return 0;
}
