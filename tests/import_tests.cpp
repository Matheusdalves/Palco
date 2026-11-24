// Testes do reconhecimento de VS. Rodar com: ctest --output-on-failure
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "miniaudio.h"
#include "palco/Engine.h"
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
static std::vector<float> makeClick(double sr, double bpm, int beatsPerBar, double offsetSec, double seconds) {
    std::vector<float> v(size_t(sr * seconds), 0.0f);
    const double fpb = sr * 60.0 / bpm;
    for (int k = 0;; ++k) {
        const int64_t start = int64_t(std::llround(offsetSec * sr + k * fpb));
        if (start >= int64_t(v.size())) break;
        const float amp = (k % beatsPerBar == 0) ? 0.9f : 0.5f;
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
    fs::remove_all(base);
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
    fs::remove_all(base);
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

int main() {
    const std::pair<const char*, std::function<void()>> tests[] = {
        {"reconhece stems pelo nome", test_classify_names},
        {"tom e BPM pelo nome", test_key_and_bpm_from_names},
        {"BPM, início e compasso pelo click", test_analyze_click},
        {"importa pasta de VS, grava e reabre .palco, setlist", test_import_folder},
        {"VS com click próprio: só contagem", test_engine_click_off_counts_in_only},
    };
    for (auto& [name, fn] : tests) {
        const int before = g_failures;
        fn();
        std::printf("%s %s\n", g_failures == before ? "ok    " : "FALHOU", name);
    }
    std::printf("\n%s (%d falha(s))\n", g_failures ? "FALHOU" : "TODOS OS TESTES PASSARAM", g_failures);
    return g_failures ? 1 : 0;
}
