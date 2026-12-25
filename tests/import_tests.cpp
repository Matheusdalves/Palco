// Testes do reconhecimento de VS. Rodar com: ctest --output-on-failure
#include "palco/AsioHost.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#ifdef __linux__
#include <unistd.h>
#endif
#include "miniaudio.h"
#include "palco/AudioFile.h"
#include "palco/Engine.h"
#include "palco/CountVoice.h"
#include "palco/Prefetcher.h"
#include "palco/Import.h"
#include "palco/SongLoader.h"

using namespace palco;
namespace fs = std::filesystem;

static int g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::printf("  FALHOU %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

static void test_classify_names() {
    struct { const char* file; int bus; const char* role; } cases[] = {
        {"01 Click.wav", BusClick, "Click"},
        {"CLICK + GUIA.mp3", BusClick, "Click"},
        {"02 Voz Guia.wav", BusGuide, "Guia"},
        {"Guide.wav", BusGuide, "Guia"},
        {"Voice.wav", BusBand, "Vozes"},
        {"Voice Cue.wav", BusGuide, "Guia"},
        {"Cues.flac", BusGuide, "Guia"},
        {"Pad.wav", BusPad, "Pad"},
        {"Ambiente.wav", BusPad, "Pad"},
        {"BATERIA.wav", BusBand, "Bateria"},
        {"Drums.wav", BusBand, "Bateria"},
        {"Percussão.wav", BusBand, "Bateria"},
        {"Baixo.wav", BusBand, "Baixo"},
        {"Bass Synth.wav", BusBand, "Baixo"},
        {"Guitarras.wav", BusBand, "Guitarras"},
        {"Violão.wav", BusBand, "Guitarras"},
        {"EG 1.wav", BusBand, "Guitarras"},
        {"Teclado - Tom E.wav", BusBand, "Teclas"},
        {"Piano.wav", BusBand, "Teclas"},
        {"Vozes.wav", BusBand, "Vozes"},
        {"BGV.wav", BusBand, "Vozes"},
        {"Cordas.wav", BusBand, "Cordas"},
        {"Egito.wav", BusBand, "Outros"},  // "eg" não pode casar com "egito"
    };
    for (const auto& c : cases) {
        const StemRole r = classifyStem(c.file);
        if (r.bus != c.bus || r.role != c.role) std::printf("  %s -> %s\n", c.file, r.role.c_str());
        CHECK(r.bus == c.bus && r.role == c.role);
    }
}

static void test_key_and_bpm_from_names() {
    CHECK(keyFromText("Luz da Manhã [E] 72bpm") == 4);
    CHECK(keyFromText("Rio de Graça - Tom Ab - 128 BPM") == 8);
    CHECK(keyFromText("Ao Teu Altar (F#m)") == 6);
    CHECK(keyFromText("Santo Lugar - Bb") == 10);
    CHECK(keyFromText("Novo_Dia_G_118bpm") == 7);
    CHECK(keyFromText("Ao Teu Altar") == -1);
    CHECK(keyFromText("Vem e Vê") == -1);
    CHECK(bpmFromText("Luz da Manhã [E] 72bpm") == 72.0);
    CHECK(bpmFromText("Rio - 128 BPM") == 128.0);
    CHECK(bpmFromText("Lento 67,5 bpm") == 67.5);
    CHECK(bpmFromText("Ao Teu Altar") == 0.0);
    CHECK(bpmFromText("Faixa 1000bpm") == 0.0);
}

// Click sintético: acento (mais forte) no tempo 1.
static std::vector<float> makeClick(double sr, double bpm, int beatsPerBar, double offsetSec, double seconds,
                                    float midAccent = 0.0f) {
    std::vector<float> v(size_t(sr * seconds), 0.0f);
    const double fpb = sr * 60.0 / bpm;
    for (int k = 0;; ++k) {
        const int64_t start = int64_t(std::llround(offsetSec * sr + k * fpb));
        if (start >= int64_t(v.size())) break;
        float amp = (k % beatsPerBar == 0) ? 0.9f : 0.5f;
        if (midAccent > 0 && k % beatsPerBar == beatsPerBar / 2) amp = midAccent;
        for (int64_t i = 0; i < int64_t(sr * 0.03) && start + i < int64_t(v.size()); ++i)
            v[size_t(start + i)] = amp * float(std::sin(2 * 3.14159265 * 1200 * double(i) / sr) * std::exp(-double(i) / (sr * 0.008)));
    }
    return v;
}

static void test_analyze_click() {
    const double sr = 48000;
    for (double bpm : {72.0, 128.0, 90.0, 140.5}) {
        auto c = makeClick(sr, bpm, 4, 0.25, 20);
        const ClickAnalysis a = analyzeClick(c.data(), int64_t(c.size()), 1, sr);
        if (std::fabs(a.bpm - bpm) > 0.1) std::printf("  bpm %g -> %g\n", bpm, a.bpm);
        CHECK(std::fabs(a.bpm - bpm) <= 0.1);
        CHECK(std::llabs(a.firstBeat - 12000) < 50);
        CHECK(a.beatsPerBar == 4);
    }
    // Click com três níveis (tempo 3 meio acentuado) continua sendo 4/4.
    auto c4 = makeClick(sr, 79, 4, 0.0, 30, 0.75f);
    CHECK(analyzeClick(c4.data(), int64_t(c4.size()), 1, sr).beatsPerBar == 4);
    // Acento a cada 2 tempos: tratado como 4/4.
    auto c2 = makeClick(sr, 79, 2, 0.0, 20);
    CHECK(analyzeClick(c2.data(), int64_t(c2.size()), 1, sr).beatsPerBar == 4);
    auto c3 = makeClick(sr, 90, 3, 0.0, 20);  // valsa
    CHECK(analyzeClick(c3.data(), int64_t(c3.size()), 1, sr).beatsPerBar == 3);
    std::vector<float> silence(48000, 0.0f);
    CHECK(analyzeClick(silence.data(), 48000, 1, sr).bpm == 0.0);
}

static void writeWav(const fs::path& path, const std::vector<float>& mono, double sr) {
    ma_encoder_config cfg = ma_encoder_config_init(ma_encoding_format_wav, ma_format_f32, 1, ma_uint32(sr));
    ma_encoder enc;
#ifdef _WIN32
    const ma_result r = ma_encoder_init_file_w(path.wstring().c_str(), &cfg, &enc);
#else
    const ma_result r = ma_encoder_init_file(path.string().c_str(), &cfg, &enc);
#endif
    CHECK(r == MA_SUCCESS);
    if (r != MA_SUCCESS) return;
    ma_encoder_write_pcm_frames(&enc, mono.data(), mono.size(), nullptr);
    ma_encoder_uninit(&enc);
}

static fs::path makeVsFolder(const fs::path& base, const std::string& name, bool bpmInName) {
    const double sr = 48000;
    const fs::path dir = base / fs::u8path(name) / fs::u8path(name);  // pasta dentro de pasta (zip extraído)
    fs::create_directories(dir);
    writeWav(dir / "01 Click.wav", makeClick(sr, 72, 4, 0.25, 12), sr);
    std::vector<float> tone(size_t(sr * 12));
    for (size_t i = 0; i < tone.size(); ++i) tone[i] = 0.1f * float(std::sin(2 * 3.14159265 * 110 * double(i) / sr));
    writeWav(dir / "02 Voz Guia.wav", tone, sr);
    writeWav(dir / "Bateria.wav", tone, sr);
    writeWav(dir / "Baixo.wav", tone, sr);
    writeWav(dir / fs::u8path("Teclado - Violão.wav"), tone, sr);
    (void)bpmInName;
    return base / fs::u8path(name);
}

static void test_import_folder() {
    const fs::path base = fs::temp_directory_path() / "palco_import_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    const fs::path folder = makeVsFolder(base, "Luz da Manhã [E]", false);
    std::string err;
    ImportReport rep;
    const auto u = folder.u8string();
    auto song = importFolder(std::string(u.begin(), u.end()), 48000, err, &rep);
    CHECK(song != nullptr);
    if (!song) { std::printf("  erro: %s\n", err.c_str()); return; }
    CHECK(song->title == "Luz da Manhã");
    CHECK(song->key == 4);
    CHECK(std::fabs(song->bpm - 72) < 0.1);
    CHECK(rep.bpmSource == "análise do click");
    CHECK(!song->generateClick);
    CHECK(std::llabs(song->gridOffset - 12000) < 50);
    CHECK(song->stems.size() == 5);
    CHECK(song->stems[0].bus == BusClick && song->stems[1].bus == BusGuide && song->stems[2].bus == BusBand);
    CHECK(song->sections.size() == 1);

    // Grava o .palco, edita uma seção e reabre: deve usar o .palco.
    const std::string palco = std::string(u.begin(), u.end()) + "/" + "Luz da Manhã [E]/Luz da Manhã.palco";
    CHECK(writeSongFile(*song, rep, palco, err));
    {
        std::ofstream f(fs::u8path(palco), std::ios::app);
        f << "section Refrão 3 2\n";
    }
    ImportReport rep2;
    auto again = openSong(std::string(u.begin(), u.end()), 48000, err, &rep2);
    CHECK(again && rep2.fromPalcoFile);
    if (again) {
        CHECK(again->sections.size() == 2 && again->sections[1].name == "Refrão");
        CHECK(std::fabs(again->bpm - 72) < 0.1 && again->key == 4 && !again->generateClick);
        CHECK(std::llabs(again->gridOffset - 12000) < 50);
        CHECK(again->stems.size() == 5);
    }

    // Setlist apontando para a pasta (nome com espaço, acento e colchetes).
    {
        std::ofstream f(base / "culto.setlist");
        f << "title Teste\nsong \"Luz da Manhã [E]\" auto 1\nsong demo 120 A\n";
    }
    LoadedSetlist list;
    const auto sl = (base / "culto.setlist").u8string();
    CHECK(loadSetlistFile(std::string(sl.begin(), sl.end()), 48000, list, err));
    CHECK(list.songs.size() == 2 && list.songs[0]->title == "Luz da Manhã");
    { std::error_code ec; fs::remove_all(base, ec); }
}

static void test_arrangements_roundtrip() {
    const fs::path base = fs::temp_directory_path() / "palco_arr_test";
    { std::error_code ec; fs::remove_all(base, ec); fs::create_directories(base, ec); }
    Song s;
    s.title = "Teste";
    s.bpm = 120;
    s.sections = {{"Intro", 1, 4}, {"Verso 1", 5, 8}, {"Refrão", 13, 8}, {"Final", 21, 4}};
    s.arrangements.push_back({"Culto", {{2, ""}, {1, "Verso curto"}, {2, ""}, {3, ""}}, 0});
    s.arrangements.push_back({"Curta", {{0, ""}, {2, ""}}, 0});
    s.activeArrangement = "Culto";
    const auto p = (base / "teste.palco").u8string();
    const std::string path(p.begin(), p.end());
    std::string err;
    CHECK(writeSongFile(s, ImportReport{}, path, err));
    auto back = loadSongFile(path, 48000, err);
    CHECK(back != nullptr);
    if (back) {
        CHECK(back->sections.size() == 4 && back->sections[2].name == "Refrão");  // original intacto
        CHECK(back->arrangements.size() == 2 && back->arrangements[0].name == "Culto");
        CHECK(back->arrangements[0].items.size() == 4 && back->arrangements[0].items[1].label == "Verso curto");
        CHECK(back->activeArrangement == "Culto");
        CHECK((back->order == std::vector<int>{2, 1, 2, 3}));
    }
    // Reimportação que muda a numeração (uma seção nova no começo, "Final" sumiu): os itens
    // acham as seções pelo compasso inicial; o que sumiu conta como faltando.
    {
        std::ifstream in(fs::u8path(path));
        std::string line, out;
        bool done = false;
        while (std::getline(in, line)) {
            if (line.rfind("section ", 0) == 0) {
                if (!done) out += "section Contagem 1 1\nsection Intro 2 3\nsection \"Verso 1\" 5 8\nsection Refrão 13 8\n";
                done = true;
                continue;
            }
            out += line + "\n";
        }
        in.close();
        std::ofstream o(fs::u8path(path), std::ios::trunc);
        o << out;
    }
    auto re = loadSongFile(path, 48000, err);
    CHECK(re != nullptr);
    if (re) {
        CHECK(re->arrangements[0].items.size() == 3 && re->arrangements[0].missing == 1);
        CHECK((re->order == std::vector<int>{3, 2, 3}));  // Refrão agora é a seção 3, Verso 1 a 2
    }
    { std::error_code ec; fs::remove_all(base, ec); }
}

static void test_engine_click_off_counts_in_only() {
    // VS com click próprio: motor não gera click dentro da música, só na contagem.
    Engine engine(EngineConfig{48000, 4, 512, false});
    std::vector<std::unique_ptr<Song>> v;
    for (int i = 0; i < 2; ++i) {
        auto s = std::make_unique<Song>();
        s->sampleRate = 48000; s->bpm = 120; s->generateClick = false;
        s->sections = {{"A", 1, 1}};
        v.push_back(std::move(s));
    }
    engine.setSetlist(std::move(v), {Transition{TransitionMode::AutoAdvance, 1.0, 0}});
    engine.play();
    std::vector<std::vector<float>> out(4, std::vector<float>(96000 + 48000 + 96000));
    float* p[4] = {out[0].data(), out[1].data(), out[2].data(), out[3].data()};
    engine.process(p, int(out[0].size()));
    double inSong = 0, countIn = 0;
    for (size_t i = 0; i < 96000; ++i) inSong += out[2][i] * out[2][i];
    for (size_t i = 96000; i < 144000; ++i) countIn += out[2][i] * out[2][i];
    CHECK(inSong == 0.0);
    CHECK(countIn > 1.0);
}


// WAV escrito à mão: formato PCM 16/24 bits ou float, com um chunk LIST de
// tamanho ímpar antes do "data" (para testar a leitura dos chunks).
struct WavMarker { uint32_t frame; std::string label; };
static void writeRawWav(const fs::path& path, const std::vector<float>& interleaved, int channels, int rate, int bits, bool isFloat,
                        const std::vector<WavMarker>& markers = {}) {
    std::vector<uint8_t> data;
    for (float v : interleaved) {
        if (isFloat) {
            uint8_t b[4];
            std::memcpy(b, &v, 4);
            data.insert(data.end(), b, b + 4);
        } else if (bits == 16) {
            const int16_t x = int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
            data.push_back(uint8_t(x & 0xFF));
            data.push_back(uint8_t((x >> 8) & 0xFF));
        } else {
            const int32_t x = int32_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 8388607.0f));
            data.push_back(uint8_t(x & 0xFF));
            data.push_back(uint8_t((x >> 8) & 0xFF));
            data.push_back(uint8_t((x >> 16) & 0xFF));
        }
    }
    auto u32 = [](std::vector<uint8_t>& o, uint32_t v) { for (int i = 0; i < 4; ++i) o.push_back(uint8_t(v >> (8 * i))); };
    auto u16 = [](std::vector<uint8_t>& o, uint16_t v) { o.push_back(uint8_t(v)); o.push_back(uint8_t(v >> 8)); };
    std::vector<uint8_t> f = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' '};
    u32(f, 16);
    u16(f, isFloat ? 3 : 1);
    u16(f, uint16_t(channels));
    u32(f, uint32_t(rate));
    u32(f, uint32_t(rate * channels * bits / 8));
    u16(f, uint16_t(channels * bits / 8));
    u16(f, uint16_t(bits));
    const char list[] = {'L', 'I', 'S', 'T', 3, 0, 0, 0, 'a', 'b', 'c', 0};  // tamanho 3 + 1 byte de alinhamento
    f.insert(f.end(), list, list + sizeof list);
    f.insert(f.end(), {'d', 'a', 't', 'a'});
    u32(f, uint32_t(data.size()));
    f.insert(f.end(), data.begin(), data.end());
    if (data.size() & 1) f.push_back(0);
    if (!markers.empty()) {
        // "cue " depois de "data", como fazem Reaper e Pro Tools.
        f.insert(f.end(), {'c', 'u', 'e', ' '});
        u32(f, uint32_t(4 + 24 * markers.size()));
        u32(f, uint32_t(markers.size()));
        for (size_t i = 0; i < markers.size(); ++i) {
            u32(f, uint32_t(i + 1));
            u32(f, markers[i].frame);
            f.insert(f.end(), {'d', 'a', 't', 'a'});
            u32(f, 0);
            u32(f, 0);
            u32(f, markers[i].frame);
        }
        std::vector<uint8_t> adtl = {'a', 'd', 't', 'l'};
        for (size_t i = 0; i < markers.size(); ++i) {
            const std::string& t = markers[i].label;
            adtl.insert(adtl.end(), {'l', 'a', 'b', 'l'});
            u32(adtl, uint32_t(4 + t.size() + 1));
            u32(adtl, uint32_t(i + 1));
            adtl.insert(adtl.end(), t.begin(), t.end());
            adtl.push_back(0);
            if ((t.size() + 1) & 1) adtl.push_back(0);
        }
        f.insert(f.end(), {'L', 'I', 'S', 'T'});
        u32(f, uint32_t(adtl.size()));
        f.insert(f.end(), adtl.begin(), adtl.end());
    }
    const uint32_t riff = uint32_t(f.size() - 8);
    std::memcpy(&f[4], &riff, 4);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(f.data()), std::streamsize(f.size()));
}

static void test_wav_is_memory_mapped() {
    const fs::path base = fs::temp_directory_path() / "palco_wav_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    fs::create_directories(base);
    const int rate = 44100;
    std::vector<float> st(size_t(rate) * 2);
    for (int i = 0; i < rate; ++i) { st[size_t(i) * 2] = 0.5f * std::sin(i * 0.01f); st[size_t(i) * 2 + 1] = -0.25f; }
    struct { const char* name; int bits; bool flt; float tol; } kinds[] = {
        {"i16.wav", 16, false, 1.0f / 16000}, {"i24.wav", 24, false, 1.0f / 4000000}, {"f32.wav", 32, true, 0.0f}};
    for (const auto& k : kinds) {
        writeRawWav(base / k.name, st, 2, rate, k.bits, k.flt);
        std::string err;
        const auto u = (base / k.name).u8string();
        auto a = openAudioFile(std::string(u.begin(), u.end()), 48000, err);
        CHECK(a != nullptr);
        if (!a) { std::printf("  %s: %s\n", k.name, err.c_str()); continue; }
        CHECK(a->memoryMapped());
        CHECK(a->owned.empty());
        CHECK(a->frames == rate && a->channels == 2 && a->sampleRate == rate);
        float maxErr = 0;
        for (int i = 0; i < rate; i += 37) {
            maxErr = std::max(maxErr, std::fabs(a->sample(i, 0) - st[size_t(i) * 2]));
            maxErr = std::max(maxErr, std::fabs(a->sample(i, 1) - st[size_t(i) * 2 + 1]));
        }
        if (maxErr > k.tol) std::printf("  %s: erro %g\n", k.name, maxErr);
        CHECK(maxErr <= k.tol);
    }
    { std::error_code ec; fs::remove_all(base, ec); }
}

static void test_engine_plays_mapped_wav_with_rate_conversion() {
    // WAV a 44,1 kHz tocando num Engine a 48 kHz: um tom de 441 Hz deve continuar em 441 Hz.
    const fs::path base = fs::temp_directory_path() / "palco_rate_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    fs::create_directories(base);
    const int rate = 44100;
    std::vector<float> tone(size_t(rate) * 2);
    for (size_t i = 0; i < tone.size(); ++i) tone[i] = 0.5f * float(std::sin(2 * 3.14159265358979 * 441 * double(i) / rate));
    writeRawWav(base / "Teclado.wav", tone, 1, rate, 16, false);
    std::string err;
    const auto u = base.u8string();
    auto song = importFolder(std::string(u.begin(), u.end()), 48000, err);
    CHECK(song != nullptr);
    if (!song) { std::printf("  %s\n", err.c_str()); return; }
    CHECK(song->stems[0].audio && song->stems[0].audio->memoryMapped());
    CHECK(std::fabs(song->stems[0].rate - 44100.0 / 48000.0) < 1e-12);
    CHECK(std::llabs(song->stems[0].numFrames() - 96000) <= 1);

    // Copiar a música não duplica o áudio.
    palco::Song copy = *song;
    CHECK(copy.stems[0].audio == song->stems[0].audio);

    Engine engine(EngineConfig{48000, 2, 512, false});
    engine.clearRoutes(BusClick);
    engine.setSong(std::make_unique<Song>(copy));
    engine.play();
    std::vector<float> l(48000), r(48000);
    float* p[2] = {l.data(), r.data()};
    engine.process(p, 48000);
    int crossings = 0;
    for (size_t i = 1; i < l.size(); ++i) crossings += (l[i - 1] < 0) != (l[i] < 0);
    if (std::abs(crossings - 882) > 2) std::printf("  cruzamentos: %d\n", crossings);
    CHECK(std::abs(crossings - 882) <= 2);  // 441 Hz por 1 s = 882 cruzamentos
    float peak = 0;
    for (float v : l) peak = std::max(peak, std::fabs(v));
    CHECK(peak > 0.49f && peak < 0.51f);
    { std::error_code ec; fs::remove_all(base, ec); }
}

static void test_prefetcher_runs_alongside_engine() {
    const fs::path base = fs::temp_directory_path() / "palco_prefetch_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    fs::create_directories(base);
    std::vector<float> noise(size_t(48000) * 10 * 2);
    for (size_t i = 0; i < noise.size(); ++i) noise[i] = float((i * 2654435761u) % 1000) / 2000.0f - 0.25f;
    for (const char* n : {"01 Click.wav", "Bateria.wav", "Baixo.wav"}) writeRawWav(base / n, noise, 2, 48000, 24, false);
    std::string err;
    const auto u = base.u8string();
    auto song = importFolder(std::string(u.begin(), u.end()), 48000, err);
    CHECK(song != nullptr);
    if (!song) return;
    Engine engine(EngineConfig{48000, 2, 256, false});
    {
        Prefetcher prefetch(engine);
        prefetch.setSongs({song.get()});
        engine.setSong(std::make_unique<Song>(*song));
        engine.play();
        std::vector<float> l(256), r(256);
        float* p[2] = {l.data(), r.data()};
        for (int i = 0; i < 400; ++i) {
            engine.process(p, 256);
            if (i % 50 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        prefetch.setSongs({});
    }
    CHECK(engine.positionFrames() == 400 * 256);
    { std::error_code ec; fs::remove_all(base, ec); }
}

#ifdef __linux__
static int64_t residentBytes() {
    std::ifstream f("/proc/self/statm");
    long long size = 0, rss = 0;
    f >> size >> rss;
    return int64_t(rss) * sysconf(_SC_PAGESIZE);
}
#endif

static void test_release_played_pages() {
    const fs::path base = fs::temp_directory_path() / "palco_release_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    fs::create_directories(base);
    std::vector<float> noise(size_t(48000) * 60 * 2);  // 60 s estéreo, 16 bits = 11 MB
    for (size_t i = 0; i < noise.size(); ++i) noise[i] = float((i * 2654435761u) % 1000) / 2000.0f - 0.25f;
    writeRawWav(base / "Bateria.wav", noise, 2, 48000, 16, false);
    std::string err;
    const auto u = (base / "Bateria.wav").u8string();
    {
        auto a = openAudioFile(std::string(u.begin(), u.end()), 48000, err);
        CHECK(a && a->memoryMapped());
        if (!a) return;
        auto sum = [&] { double t = 0; for (int64_t f = 0; f < a->frames; f += 7) t += a->sample(f, f % 2); return t; };
        const double before = sum();
#ifdef __linux__
        const int64_t loaded = residentBytes();
#endif
        releasePages(*a, 0, a->frames);
#ifdef __linux__
        const int64_t released = residentBytes();
        if (loaded - released < 8 * 1024 * 1024)
            std::printf("  memória: %lld -> %lld\n", (long long)loaded, (long long)released);
        CHECK(loaded - released >= 8 * 1024 * 1024);
#endif
        CHECK(sum() == before);  // os dados voltam do disco iguais
        releasePages(*a, -5, a->frames + 99);  // fora dos limites: ignora
    }
    // Motor tocando com leitura antecipada e liberação depois de um salto para frente.
    writeRawWav(base / "01 Click.wav", noise, 2, 48000, 16, false);
    const auto ud = base.u8string();
    auto song = importFolder(std::string(ud.begin(), ud.end()), 48000, err);
    CHECK(song != nullptr);
    if (song) {
        Engine engine(EngineConfig{48000, 2, 256, false});
        Prefetcher prefetch(engine);
        prefetch.setSongs({song.get()});
        engine.setSong(std::make_unique<Song>(*song));
        engine.play();
        std::vector<float> l(256), r(256);
        float* p[2] = {l.data(), r.data()};
        for (int i = 0; i < 20; ++i) engine.process(p, 256);
        engine.seek(48000 * 40);
        for (int i = 0; i < 200; ++i) {
            engine.process(p, 256);
            if (i % 20 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(60));
        }
        CHECK(engine.positionFrames() > 48000 * 40);
        prefetch.setSongs({});
    }
    { std::error_code ec; fs::remove_all(base, ec); }
}

static void test_section_names() {
    CHECK(sectionNameFromText("Chorus 2") == "Refrão 2");
    CHECK(sectionNameFromText("PRÉ-REFRÃO") == "Pré-refrão");
    CHECK(sectionNameFromText("Pre-Chorus") == "Pré-refrão");
    CHECK(sectionNameFromText("verse") == "Verso");
    CHECK(sectionNameFromText("Ponte") == "Ponte");
    // O que o reconhecimento ouviu na guia da Estações.
    CHECK(sectionNameFromText("Repair...") == "Pré-refrão");
    CHECK(sectionNameFromText("Repeat chorus") == "Refrão");
    CHECK(sectionNameFromText("Turn around...") == "Turnaround");
    CHECK(sectionNameFromText("Acapela") == "A cappella");
    CHECK(sectionNameFromText("Capela") == "A cappella");
    CHECK(sectionNameFromText("Tinal.") == "Final");
    CHECK(sectionNameFromText("Pongti") == "Ponte");
    CHECK(sectionNameFromText("Pongchi") == "Ponte");
    CHECK(sectionNameFromText("Pinti") == "");
    CHECK(sectionNameFromText("Penti") == "");
    CHECK(sectionNameFromText("Ponti, Pongti") == "Ponte");
    CHECK(sectionNameFromText("Refrão, Um") == "Refrão 1");
    CHECK(sectionNameFromText("Verse two") == "Verso 2");
    CHECK(sectionNameFromText("Verso, V, Verso") == "Verso");
    CHECK(sectionNameFromText("Repeat") == "");    CHECK(composeAccents("Estac\xCC\xA7" "o\xCC\x83" "es") == "Esta\xC3\xA7\xC3\xB5" "es");
    CHECK(composeAccents("Estações") == "Estações");
    CHECK(sectionNameFromText("Outro") == "Final");
    CHECK(sectionNameFromText("Instrumental 1") == "Instrumental 1");
    CHECK(sectionNameFromText("Montagem") == "");
    CHECK(sectionNameFromText(" Interlude.") == "Interlúdio");
    CHECK(sectionNameFromText("Refrain") == "Refrão");
    CHECK(sectionNameFromText("Intro, Lude, Entralude") == "Interlúdio");
    CHECK(sectionNameFromText("Intro") == "Intro");
    CHECK(sectionNameFromText("Verso 2, Verso 2, Vers") == "Verso 2");
    CHECK(sectionNameFromText("Bridge 2") == "Ponte 2");
    CHECK(sectionNameFromText("Drums in") == "");
    CHECK(sectionNameFromText("All in") == "");
    CHECK(sectionNameFromText("Slowly build") == "");
    CHECK(sectionNameFromText("Corris,") == "Refrão");
    CHECK(sectionNameFromText("Corus.") == "Refrão");
    CHECK(sectionNameFromText("Brige 2") == "Ponte 2");
    CHECK(sectionNameFromText("Versus 1") == "Verso 1");
    CHECK(sectionNameFromText("Troms in") == "");
    CHECK(sectionNameFromText("Door") == "");
    CHECK(sectionNameFromText("Beld") == "");
    CHECK(sectionNameFromText("Hits") == "");
    CHECK(sectionNameFromText("") == "");
}

// "Fala" sintética: tom de 300 Hz com variação de volume.
static void addSpeech(std::vector<float>& v, double sr, double from, double seconds) {
    const int64_t a = int64_t(from * sr), n = int64_t(seconds * sr);
    for (int64_t i = 0; i < n && a + i < int64_t(v.size()); ++i) {
        const double t = double(i) / sr;
        v[size_t(a + i)] += float(0.4 * std::sin(2 * 3.14159265 * 300 * t) * (0.6 + 0.4 * std::sin(2 * 3.14159265 * 4 * t)));
    }
}

static void test_sections_from_guide_and_markers() {
    const double sr = 48000;
    const fs::path base = fs::temp_directory_path() / "palco_sections_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    // 120 bpm, 4/4: compasso de 2 s. 30 s = 15 compassos.
    const fs::path dir = base / "Teste Secoes - C - 120bpm";
    fs::create_directories(dir);
    writeWav(dir / "01 Click.wav", makeClick(sr, 120, 4, 0.0, 30), sr);
    std::vector<float> guide(size_t(sr * 30), 0.0f);
    for (size_t i = 0; i < guide.size(); ++i) guide[i] = float((i * 2654435761u) % 1000) / 1000.0f * 0.002f;  // chiado
    addSpeech(guide, sr, 6.5, 0.6);  // "Verso" no compasso 4 -> seção no compasso 5
    addSpeech(guide, sr, 21.5, 0.6);  // "Refrão" no compasso 11...
    for (double t : {22.5, 23.0, 23.5}) addSpeech(guide, sr, t, 0.2);  // "...2, 3, 4" -> seção no compasso 13
    writeWav(dir / "02 Guia.wav", guide, sr);
    writeWav(dir / "Bateria.wav", std::vector<float>(size_t(sr * 30), 0.1f), sr);

    const auto cues = findGuideCues(guide.data(), int64_t(guide.size()), 1, sr);
    CHECK(cues.size() == 5);
    std::string err;
    ImportReport rep;
    const auto u = dir.u8string();
    // Modelo de voz que não abre: avisa e continua com nomes provisórios.
    setSpeechModel((base / "nao-existe.bin").string());
    auto song = importFolder(std::string(u.begin(), u.end()), sr, err, &rep);
    setSpeechModel("");
    bool warned = false;
    for (const auto& w : rep.warnings) warned |= w.find("modelo de voz") != std::string::npos || w.find("voz") != std::string::npos;
    CHECK(warned);
    CHECK(song != nullptr);
    if (song) {
        CHECK(song->sections.size() == 3);
        if (song->sections.size() == 3) {
            CHECK(song->sections[0].name == "Intro" && song->sections[0].startBar == 1 && song->sections[0].lengthBars == 4);
            CHECK(song->sections[1].startBar == 5 && song->sections[1].lengthBars == 8);
            CHECK(song->sections[2].startBar == 13 && song->sections[2].lengthBars == 3);
        }
        CHECK(rep.sectionSource.find("guia") != std::string::npos);
    }

    // Marcadores no WAV têm prioridade e trazem os nomes.
    const fs::path dir2 = base / "Com Marcadores - D - 120bpm";
    fs::create_directories(dir2);
    writeWav(dir2 / "01 Click.wav", makeClick(sr, 120, 4, 0.0, 30), sr);
    std::vector<float> g2(size_t(sr * 30), 0.0f);
    writeRawWav(dir2 / "02 Guia.wav", g2, 1, 48000, 16, false,
                {{0, "Intro"}, {uint32_t(sr * 8), "Verse 1"}, {uint32_t(sr * 16 + 300), "CHORUS"}, {uint32_t(sr * 24), "Montagem"}});
    const auto u2 = dir2.u8string();
    ImportReport rep2;
    auto s2 = importFolder(std::string(u2.begin(), u2.end()), sr, err, &rep2);
    CHECK(s2 != nullptr);
    if (s2) {
        CHECK(s2->sections.size() == 4);
        if (s2->sections.size() == 4) {
            CHECK(s2->sections[0].name == "Intro" && s2->sections[0].lengthBars == 4);
            CHECK(s2->sections[1].name == "Verso 1" && s2->sections[1].startBar == 5);
            CHECK(s2->sections[2].name == "Refrão" && s2->sections[2].startBar == 9);
            CHECK(s2->sections[3].name == "Montagem" && s2->sections[3].startBar == 13 && s2->sections[3].lengthBars == 3);
        }
        CHECK(rep2.sectionSource.find("marcadores") != std::string::npos);
    }
    { std::error_code ec; fs::remove_all(base, ec); }
}

// Zip do Logic/Telegram: todo WAV com marcador "Tempo: 76.0" no início, nome da
// pasta com acento separado (NFD), lixo __MACOSX e um .palco sem seções.
static void test_logic_export_with_tempo_marker() {
    const double sr = 48000;
    const fs::path base = fs::temp_directory_path() / "palco_logic_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    // "Estações" com ç e õ decompostos (c + U+0327, o + U+0303).
    const std::string nfd = "Esta\x63\xCC\xA7o\xCC\x83" "es - C - 120 BPM";
    const fs::path dir = base / fs::u8path(nfd);
    fs::create_directories(dir / "__MACOSX");
    const std::vector<WavMarker> tempo = {{0, "Tempo: 120.0"}};
    std::vector<float> click = makeClick(sr, 120, 4, 0.0, 30);
    writeRawWav(dir / "Click.wav", click, 1, 48000, 16, false, tempo);
    std::vector<float> guide(size_t(sr * 30), 0.0f);
    for (size_t i = 0; i < guide.size(); ++i) guide[i] = float((i * 2654435761u) % 1000) / 1000.0f * 0.002f;
    addSpeech(guide, sr, 6.5, 0.6);
    addSpeech(guide, sr, 21.5, 0.6);
    writeRawWav(dir / "Guide.wav", guide, 1, 48000, 16, false, tempo);
    writeRawWav(dir / "Drums.wav", std::vector<float>(size_t(sr * 30), 0.1f), 1, 48000, 16, false, tempo);
    writeRawWav(dir / "__MACOSX" / "._Drums.wav", std::vector<float>(16, 0.0f), 1, 48000, 16, false);
    writeRawWav(dir / "._Drums.wav", std::vector<float>(16, 0.0f), 1, 48000, 16, false);

    // Digitado com acentos compostos (como no Windows).
    const std::string typed = (base / fs::u8path("Esta\xC3\xA7\xC3\xB5" "es - C - 120 BPM")).u8string();
    std::string err;
    ImportReport rep;
    auto song = openSong(typed, sr, err, &rep);
    CHECK(song != nullptr);
    if (!song) { std::printf("  %s\n", err.c_str()); return; }
    CHECK(song->stems.size() == 3);
    CHECK(song->sections.size() == 3);
    CHECK(rep.sectionSource.find("guia") != std::string::npos);

    // .palco gravado antes, com a música inteira numa seção só: as seções são procuradas de novo.
    {
        std::ofstream f(dir / "Esta.palco");
        f << "title Estacoes\nbpm 120\nbeats 4\nsection \"Música\" 1 15\n"
          << "stem \"Click.wav\" click\nstem \"Guide.wav\" guide\nstem \"Drums.wav\" band\n";
    }
    ImportReport rep2;
    auto s2 = openSong(typed, sr, err, &rep2);
    CHECK(s2 != nullptr);
    if (s2) {
        CHECK(rep2.fromPalcoFile);
        CHECK(s2->sections.size() == 3);
    }
    { std::error_code ec; fs::remove_all(base, ec); }
}
// Lista de arquivos com tamanho e data: para ver que a varredura não grava nada.
static std::vector<std::string> snapshot(const fs::path& base) {
    std::vector<std::string> v;
    for (const auto& e : fs::recursive_directory_iterator(base)) {
        std::error_code ec;
        const auto t = fs::last_write_time(e.path(), ec).time_since_epoch().count();
        const auto u = e.path().u8string();
        v.push_back(std::string(u.begin(), u.end()) + "|" + (e.is_regular_file() ? std::to_string(e.file_size()) : "d") + "|" +
                    std::to_string(static_cast<long long>(t)));
    }
    std::sort(v.begin(), v.end());
    return v;
}

static void test_library_scan() {
    const fs::path base = fs::temp_directory_path() / "palco_library_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    const double sr = 48000;
    std::vector<float> tone(size_t(sr * 6), 0.05f);
    // 1) VS já importado (.palco válido)
    const fs::path a = base / fs::u8path("Água Viva [D] 90bpm");
    fs::create_directories(a);
    writeWav(a / "Bateria.wav", tone, sr);
    writeWav(a / "Click.wav", tone, sr);
    {
        std::ofstream p(a / "Água Viva.palco");
        p << "title Água Viva\nbpm 90\nbeats 3\nkey D\nsection Intro 1 2\nstem Bateria.wav band\nstem Click.wav click\n";
    }
    // 2) VS novo com artista no nome, 3) VS novo com tom e BPM separados por " - "
    makeVsFolder(base, "Rio de Graça - Banda Exemplo [E] 72bpm", true);  // pasta dentro de pasta (zip)
    const fs::path c = base / fs::u8path("Canção Nova - G - 120 BPM");
    fs::create_directories(c);
    writeWav(c / "Guia.wav", tone, sr);
    fs::create_directories(base / "__MACOSX");  // lixo de zip: ignorado

    const auto before = snapshot(base);
    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<VsInfo> lib = scanLibrary(base.u8string());
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(snapshot(base) == before);  // nada gravado
    CHECK(ms < 2000);
    CHECK(lib.size() == 3);
    auto find = [&](const char* t) -> const VsInfo* {
        for (const auto& v : lib)
            if (v.title == t) return &v;
        return nullptr;
    };
    const VsInfo* va = find("Água Viva");
    const VsInfo* vb = find("Rio de Graça");
    const VsInfo* vc = find("Canção Nova");
    CHECK(va && vb && vc);
    if (va) {
        CHECK(va->ready);
        CHECK(va->key == 2 && va->bpm == 90 && va->beatsPerBar == 3 && va->stems == 2);
        CHECK(std::fabs(va->seconds - 6.0) < 0.01);
    }
    if (vb) {
        CHECK(!vb->ready && vb->palcoFile.empty());
        CHECK(vb->artist == "Banda Exemplo");
        CHECK(vb->key == 4 && vb->bpm == 72 && vb->stems == 5);
        CHECK(std::fabs(vb->seconds - 12.0) < 0.01);
    }
    if (vc) {
        CHECK(!vc->ready && vc->artist.empty() && vc->key == 7 && vc->bpm == 120);
        // preparar: importa e grava o .palco; na próxima varredura está "Pronto"
        std::string palcoPath, err;
        CHECK(prepareVs(vc->folder, sr, palcoPath, err));
        CHECK(fs::exists(fs::u8path(palcoPath)));
        VsInfo again;
        CHECK(scanVs(vc->folder, again) && again.ready && again.title == "Canção Nova");
    }
    { std::error_code ec; fs::remove_all(base, ec); }
}

static void test_setlist_paths_portable() {
    const fs::path base = fs::temp_directory_path() / "palco_portable_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    const fs::path lib1 = base / "SSD_E" / "VS", lib2 = base / "SSD_F" / "Meus VS";
    const std::string song = "Estações - C - 76 BPM";
    fs::create_directories(lib1 / fs::u8path(song));
    fs::create_directories(lib2 / fs::u8path(song));
    const std::string abs1 = (lib1 / fs::u8path(song)).u8string();
    // dentro da biblioteca: relativo; fora: absoluto
    const std::string stored = toSetlistPath(abs1, lib1.u8string());
    CHECK(stored == "lib:" + song);
    CHECK(toSetlistPath((base / "outra").u8string(), lib1.u8string()) == (base / "outra").u8string());
    CHECK(toSetlistPath("demo", lib1.u8string()) == "demo");
    // outra letra / outro PC: a mesma música é achada na biblioteca nova
    const std::string back = fromSetlistPath(stored, lib2.u8string());
    CHECK(fs::equivalent(fs::u8path(back), lib2 / fs::u8path(song)));
    // setlist antiga com caminho absoluto que não existe mais: procura pelo nome na biblioteca
    fs::remove_all(lib1);
    const std::string back2 = fromSetlistPath(abs1, lib2.u8string());
    CHECK(fs::exists(fs::u8path(back2)) && fs::equivalent(fs::u8path(back2), lib2 / fs::u8path(song)));
    // biblioteca ausente (SSD desconectado): devolve um caminho que não existe, sem exceção
    const std::string gone = fromSetlistPath(stored, (base / "Z_desconectado").u8string());
    CHECK(!fs::exists(fs::u8path(gone)));
    CHECK(scanLibrary((base / "Z_desconectado").u8string()).empty());
    std::string err;
    CHECK(!openSong(gone, 48000, err));
    { std::error_code ec; fs::remove_all(base, ec); }
}

// Nome estragado por zip (UTF-8 lido como CP437 ou CP1252) volta a ficar certo; texto bom não muda.
static void test_mojibake_names() {
    const std::string ate = "At\xC3\xA9 Que o Senhor Venha";                    // "Até" (NFC)
    CHECK(composeAccents("Ate\xE2\x95\xA0\xC3\xBC Que o Senhor Venha") == ate);   // "Ate╠ü": CP437 de "e" + acento solto
    CHECK(composeAccents("At\xC3\x83\xC2\xA9 Que o Senhor Venha") == ate);        // "AtÃ©": CP1252 de "é"
    CHECK(composeAccents("Ate\xCC\x81 Que o Senhor Venha") == ate);               // NFD do Mac
    CHECK(composeAccents(ate) == ate);                                            // já certo
    CHECK(composeAccents("A\xC3\xA7\xC3\xA3o") == "A\xC3\xA7\xC3\xA3o");          // "Ação" fica igual
    CHECK(composeAccents("Caf\xC3\xA9 \xE2\x80\x94 Ao Vivo") == "Caf\xC3\xA9 \xE2\x80\x94 Ao Vivo");
    // pasta com o nome estragado: a biblioteca mostra o nome certo
    const fs::path base = fs::temp_directory_path() / "palco_mojibake_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    const fs::path dir = base / fs::u8path("Ate\xE2\x95\xA0\xC3\xBC Que o Senhor Venha - 134bpm");
    fs::create_directories(dir);
    writeWav(dir / "Guia.wav", std::vector<float>(4800, 0.01f), 48000);
    VsInfo v;
    CHECK(scanVs(dir.u8string(), v) && v.title == ate && v.bpm == 134);
    { std::error_code ec; fs::remove_all(base, ec); }
}
// Vozes da contagem falada: 1.wav..N.wav, silêncio cortado, normalizadas; 44,1 kHz e estéreo também.
static void test_count_voice_folder() {
    const fs::path dir = fs::temp_directory_path() / "palco_contagem_test";
    { std::error_code ec; fs::remove_all(dir, ec); }
    fs::create_directories(dir);
    CountVoice v;
    std::string err;
    CHECK(!loadCountVoice(dir.u8string(), v, err) && !err.empty());  // pasta vazia
    auto word = [](double sr, double freq) {
        std::vector<float> w(size_t(sr * 0.5), 0.0f);  // 0,1 s de silêncio + 0,3 s de "fala" + 0,1 s
        for (size_t i = size_t(sr * 0.1); i < size_t(sr * 0.4); ++i) w[i] = 0.2f * float(std::sin(2 * 3.14159265 * freq * double(i) / sr));
        return w;
    };
    writeWav(dir / "1.wav", word(48000, 300), 48000);
    writeWav(dir / "2.wav", word(48000, 350), 48000);
    writeWav(dir / "4.wav", word(44100, 400), 44100);  // outra taxa: convertida para a do 1.wav
    writeWav(dir / "leia-me.wav", word(48000, 500), 48000);  // ignorado
    CHECK(loadCountVoice(dir.u8string(), v, err));
    CHECK(v.sampleRate == 48000);
    CHECK(!v.number[0].empty() && !v.number[1].empty() && v.number[2].empty() && !v.number[3].empty());
    for (int n : {0, 1, 3}) {
        const auto& w = v.number[size_t(n)];
        float peak = 0;
        for (float x : w) peak = std::max(peak, std::fabs(x));
        CHECK(std::fabs(peak - 0.6f) < 0.02f);                       // normalizada como o click
        CHECK(w.size() > size_t(48000 * 0.28) && w.size() < size_t(48000 * 0.34));  // sem o silêncio das pontas
        CHECK(std::fabs(w.front()) < 0.01f && std::fabs(w.back()) < 0.01f);         // rampas nas pontas
    }
    { std::error_code ec; fs::remove_all(dir, ec); }
}

static void test_asio_sample_conversion() {
    using namespace palco::asio;
    const float src[] = {0.0f, 9.0f, 1.0f, 9.0f, -1.0f, 9.0f, 0.5f, 9.0f, 2.0f, 9.0f};  // canal 0 de 2 (o 9 é o outro canal)
    {
        int16_t o[5];
        CHECK(writeChannel(src, 2, 5, o, Int16LSB));
        CHECK(o[0] == 0 && o[1] == 32767 && o[2] == -32767 && o[3] == 16384 && o[4] == 32767);  // 2.0 é cortado
    }
    {
        unsigned char o[15];
        CHECK(writeChannel(src, 2, 5, o, Int24LSB));
        auto at = [&](int i) { int32_t v = o[i * 3] | (o[i * 3 + 1] << 8) | (int32_t(int8_t(o[i * 3 + 2])) << 16); return v; };
        CHECK(at(0) == 0 && at(1) == 8388607 && at(2) == -8388607 && at(4) == 8388607);
    }
    {
        int32_t o[5];
        CHECK(writeChannel(src, 2, 5, o, Int32LSB));
        CHECK(o[1] == 2147483647 && o[2] == -2147483647);
        CHECK(writeChannel(src, 2, 5, o, Int32LSB24));
        CHECK(o[1] == 8388607 && o[2] == -8388607);
        CHECK(writeChannel(src, 2, 5, o, Int32LSB16));
        CHECK(o[1] == 32767);
    }
    {
        float o[5];
        CHECK(writeChannel(src, 2, 5, o, Float32LSB));
        CHECK(o[0] == 0.0f && o[2] == -1.0f && o[3] == 0.5f && o[4] == 1.0f);
        double d[5];
        CHECK(writeChannel(src, 2, 5, d, Float64LSB));
        CHECK(d[3] == 0.5 && d[4] == 1.0);
    }
    {
        int32_t o[5] = {7, 7, 7, 7, 7};
        CHECK(!writeChannel(src, 2, 5, o, 2));  // big-endian (Mac antigo): recusado, nada escrito
        CHECK(o[0] == 7 && !sampleTypeSupported(2) && sampleTypeBytes(Int24LSB) == 3);
    }
#if !defined(_WIN32)
    CHECK(!supported() && listDrivers().empty());
#endif
}
// Click sem acento (todos iguais, volume variando um pouco), contagem de 2 compassos mais
// rápida (152) e o resto a 146; guia que fala o nome 2 compassos antes da seção; banda que
// muda de volume onde a seção começa de verdade.
static void test_click_tempo_map_and_guide_lead() {
    const double sr = 48000;
    const int bars = 44;
    std::vector<double> beats;
    double t = 0;
    for (int k = 0; k <= bars * 4; ++k) {
        beats.push_back(t);
        t += 60.0 / (k < 7 ? 152.0 : 146.0);
    }
    const double total = beats.back() + 2.0;
    std::vector<float> click(size_t(sr * total), 0.0f);
    uint32_t rnd = 12345;
    auto next = [&] { rnd = rnd * 1664525u + 1013904223u; return float(rnd >> 8) / float(1u << 24); };
    for (double b : beats) {
        const float amp = 0.8f + 0.2f * next();  // sem acento: só variação
        const int64_t start = int64_t(std::llround(b * sr));
        for (int64_t i = 0; i < int64_t(sr * 0.03) && start + i < int64_t(click.size()); ++i)
            click[size_t(start + i)] = amp * float(std::sin(2 * 3.14159265 * 1200 * double(i) / sr) * std::exp(-double(i) / (sr * 0.008)));
    }
    {
        const ClickAnalysis a = analyzeClick(click.data(), int64_t(click.size()), 1, sr);
        CHECK(!a.accent);
        CHECK(a.firstBeat < 50);  // compasso 1 no primeiro click (antes ia para o 2º)
        CHECK(a.barStarts.size() >= size_t(bars));
        const auto segs = tempoFromBarStarts(a.barStarts, 4, sr);
        CHECK(segs.size() >= 2 && segs.front().first == 1 && segs.front().second > 149);
        if (!segs.empty()) CHECK(std::fabs(segs.back().second - 146.0) < 0.1);
    }
    const fs::path base = fs::temp_directory_path() / "palco_tempo_map_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    const fs::path dir = base / "Mapa - E";
    fs::create_directories(dir);
    writeWav(dir / "Click.wav", click, sr);
    auto barTime = [&](int bar) { return beats[size_t((bar - 1) * 4)]; };
    std::vector<float> guide(click.size(), 0.0f);
    for (size_t i = 0; i < guide.size(); ++i) guide[i] = float((i * 2654435761u) % 1000) / 1000.0f * 0.002f;
    for (int bar : {9, 21, 33}) addSpeech(guide, sr, barTime(bar) + 0.05, 0.6);  // fala no começo do compasso
    writeWav(dir / "Guide.wav", guide, sr);
    // banda: muda no compasso 11, 23 e 35 (2 depois da fala), com variação a cada tempo
    std::vector<float> drums(click.size(), 0.0f), bass(click.size(), 0.0f);
    for (size_t i = 0; i < drums.size(); ++i) {
        const double tt = double(i) / sr;
        const float lvl = tt < barTime(11) ? 0.03f : tt < barTime(23) ? 0.3f : tt < barTime(35) ? 0.08f : 0.4f;
        const float beatEnv = float(std::exp(-std::fmod(tt, 0.41) * 8.0));
        drums[i] = lvl * beatEnv * (next() * 2.0f - 1.0f);
        bass[i] = lvl * 0.5f * float(std::sin(2 * 3.14159265 * 55 * tt));
    }
    writeWav(dir / "Drums.wav", drums, sr);
    writeWav(dir / "Bass.wav", bass, sr);

    std::string err;
    ImportReport rep;
    const auto u = dir.u8string();
    auto song = importFolder(std::string(u.begin(), u.end()), sr, err, &rep);
    CHECK(song != nullptr);
    if (!song) return;
    CHECK(song->gridOffset < 50);
    CHECK(!song->barTempos.empty());
    CHECK(std::fabs(song->tempoReviewBpm - 146.0) < 0.1);
    // a grade segue o click: compasso 11 cai no click certo
    CHECK(std::llabs(song->barToFrame(11) - int64_t(barTime(11) * sr)) < int64_t(sr * 0.01));
    std::vector<int> startsGot;
    for (const auto& sec : song->sections) startsGot.push_back(sec.startBar);
    const bool okStarts = startsGot.size() == 4 && startsGot[1] == 11 && startsGot[2] == 23 && startsGot[3] == 35;
    if (!okStarts) {
        std::printf("  seções:");
        for (int b : startsGot) std::printf(" %d", b);
        std::printf("\n");
    }
    CHECK(okStarts);
    CHECK(song->reviewSections.empty());
    // grava e reabre: mapa e pergunta continuam
    const std::string palco = (std::string(u.begin(), u.end())) + "/Mapa.palco";
    CHECK(writeSongFile(*song, rep, palco, err));
    auto again = loadSongFile(palco, sr, err);
    CHECK(again != nullptr);
    if (again) {
        CHECK(again->barTempos.size() == song->barTempos.size());
        CHECK(std::fabs(again->tempoReviewBpm - song->tempoReviewBpm) < 0.01);
        CHECK(std::llabs(again->sectionStart(1) - song->sectionStart(1)) < 100);
    }
    // seção para conferir também volta
    song->reviewSections = {2};
    CHECK(writeSongFile(*song, rep, palco, err));
    again = loadSongFile(palco, sr, err);
    CHECK(again && again->reviewSections.size() == 1 && again->reviewSections[0] == 2);
    { std::error_code ec; fs::remove_all(base, ec); }
}

// Guia que fala o nome e depois conta "1, 2, 3, 4" no compasso antes da seção; a banda muda de volume
// 1 compasso ANTES (virada/preparação). A seção tem de começar depois da contagem, não no meio dela.
static void guideCountFloor(int numbers) {
    const double sr = 48000;
    const int bars = 44;
    const double beat = 0.5, bar = 2.0;  // 120 bpm
    const double total = bars * bar + 2.0;
    std::vector<float> click(size_t(sr * total), 0.0f);
    for (int k = 0; k <= bars * 4; ++k) {
        const int64_t start = int64_t(std::llround(double(k) * beat * sr));
        for (int64_t i = 0; i < int64_t(sr * 0.03) && start + i < int64_t(click.size()); ++i)
            click[size_t(start + i)] = (k % 4 == 0 ? 0.9f : 0.5f) * float(std::sin(2 * 3.14159265 * 1200 * double(i) / sr) * std::exp(-double(i) / (sr * 0.008)));
    }
    const fs::path base = fs::temp_directory_path() / "palco_count_floor_test";
    { std::error_code ec; fs::remove_all(base, ec); }
    const fs::path dir = base / "Contagem - E";
    fs::create_directories(dir);
    writeWav(dir / "Click.wav", click, sr);
    auto barTime = [&](int b) { return double(b - 1) * bar; };
    std::vector<float> guide(click.size(), 0.0f);
    for (size_t i = 0; i < guide.size(); ++i) guide[i] = float((i * 2654435761u) % 1000) / 1000.0f * 0.002f;
    for (int b : {9, 21, 33}) {
        addSpeech(guide, sr, barTime(b) + 0.05, 0.6);                                                  // o nome da seção
        for (int k = 0; k < numbers; ++k) addSpeech(guide, sr, barTime(b + 1) + double(k) * beat + 0.05, 0.2);  // 1, 2, 3, 4
    }
    writeWav(dir / "Guide.wav", guide, sr);
    uint32_t rnd = 777;
    auto next = [&] { rnd = rnd * 1664525u + 1013904223u; return float(rnd >> 8) / float(1u << 24); };
    std::vector<float> drums(click.size(), 0.0f), bass(click.size(), 0.0f);
    for (size_t i = 0; i < drums.size(); ++i) {
        const double tt = double(i) / sr;
        const float lvl = tt < barTime(10) ? 0.03f : tt < barTime(22) ? 0.3f : tt < barTime(34) ? 0.08f : 0.4f;
        drums[i] = lvl * float(std::exp(-std::fmod(tt, 0.41) * 8.0)) * (next() * 2.0f - 1.0f);
        bass[i] = lvl * 0.5f * float(std::sin(2 * 3.14159265 * 55 * tt));
    }
    writeWav(dir / "Drums.wav", drums, sr);
    writeWav(dir / "Bass.wav", bass, sr);
    std::string err;
    ImportReport rep;
    const auto u = dir.u8string();
    auto song = importFolder(std::string(u.begin(), u.end()), sr, err, &rep);
    CHECK(song != nullptr);
    if (!song) return;
    std::vector<int> got;
    for (const auto& sec : song->sections) got.push_back(sec.startBar);
    const bool ok = got.size() == 4 && got[1] == 11 && got[2] == 23 && got[3] == 35;
    if (!ok) {
        std::printf("  seções:");
        for (int b : got) std::printf(" %d", b);
        std::printf("\n");
    }
    CHECK(ok);
    { std::error_code ec; fs::remove_all(base, ec); }
}

static void test_guide_count_floor() { guideCountFloor(4); }
// O app só reconhece "1, 2" (o "3" e o "4" ficam baixos): a seção continua no tempo 1 seguinte.
static void test_guide_count_partial() { guideCountFloor(2); }

static void test_guide_lead_from_energy() {
    // 3 avisos; a banda muda 2 compassos depois de cada um (um deles, 1 compasso depois).
    std::vector<float> e(40, -40.0f);
    for (int b = 0; b < 40; ++b) e[size_t(b)] = b >= 10 && b < 20 ? -10.0f : b >= 25 ? -5.0f : -40.0f;  // muda no 11, 21, 26
    const GuideLead gl = guideLeadFromEnergy({e}, {9, 19, 25});
    CHECK(gl.lead == 2);
    CHECK(gl.bars.size() == 3 && gl.bars[0] == 11 && gl.bars[1] == 21 && gl.bars[2] == 27);
    CHECK(gl.unsure.size() == 3 && !gl.unsure[0] && !gl.unsure[1] && gl.unsure[2]);
    // banda parada: não decide
    CHECK(guideLeadFromEnergy({std::vector<float>(40, -20.0f)}, {9, 19}).lead < 0);
}

int main() {
    const std::pair<const char*, std::function<void()>> tests[] = {
        {"contagem falada: vozes 1.wav..N.wav", test_count_voice_folder},
        {"biblioteca: varredura leve, estados, preparar", test_library_scan},
        {"nomes estragados por zip (CP437/CP1252) e NFD", test_mojibake_names},
        {"setlist portátil: caminho relativo à biblioteca", test_setlist_paths_portable},
        {"reconhece stems pelo nome", test_classify_names},
        {"tom e BPM pelo nome", test_key_and_bpm_from_names},
        {"BPM, início e compasso pelo click", test_analyze_click},
        {"click sem acento com contagem mais rápida: compasso 1 certo e mapa de andamento", test_click_tempo_map_and_guide_lead},
        {"guia que fala antes: seção onde a banda muda", test_guide_lead_from_energy},
        {"contagem da guia: a seção começa depois dela, mesmo que a banda mude antes", test_guide_count_floor},
        {"contagem da guia só com o 1 e o 2 reconhecidos: seção no tempo 1 seguinte", test_guide_count_partial},
        {"importa pasta de VS, grava e reabre .palco, setlist", test_import_folder},
        {"arranjos: grava, lê e sobrevive a reimportação", test_arrangements_roundtrip},
        {"VS com click próprio: só contagem", test_engine_click_off_counts_in_only},
        {"WAV 16/24/float lido direto do disco", test_wav_is_memory_mapped},
        {"WAV 44,1 kHz tocando a 48 kHz, sem duplicar ao copiar", test_engine_plays_mapped_wav_with_rate_conversion},
        {"leitura antecipada do disco junto com o motor", test_prefetcher_runs_alongside_engine},
        {"devolve ao sistema o trecho que já tocou", test_release_played_pages},
        {"nomes de seção (PT/EN)", test_section_names},
        {"seções pelas falas da guia e pelos marcadores do WAV", test_sections_from_guide_and_markers},
        {"ASIO: conversão para os formatos do driver", test_asio_sample_conversion},
        {"export do Logic: marcador de tempo, acentos NFD, __MACOSX, .palco sem seções", test_logic_export_with_tempo_marker},
    };
    for (auto& [name, fn] : tests) {
        const int before = g_failures;
        fn();
        std::printf("%s %s\n", g_failures == before ? "ok    " : "FALHOU", name);
    }
    std::printf("\n%s (%d falha(s))\n", g_failures ? "FALHOU" : "TODOS OS TESTES PASSARAM", g_failures);
    return g_failures ? 1 : 0;
}
