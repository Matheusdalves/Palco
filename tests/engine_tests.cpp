// Testes do motor sem placa de som. Rodar com: ctest --output-on-failure
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "palco/Engine.h"
#include "palco/DeviceLink.h"
#include "palco/InterfaceProfile.h"
#include "palco/Medley.h"
#include "palco/MidiControl.h"

using namespace palco;

static int g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::printf("  FALHOU %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

constexpr double kSr = 48000;  // 120 bpm => 24000 frames por tempo, 96000 por compasso
constexpr double kPiTest = 3.14159265358979323846;

// Stem mono cujo valor em cada frame é o próprio índice do frame.
// Assim a saída mostra exatamente de que ponto da música o áudio veio.
static std::unique_ptr<Song> rampSong(int bars = 16, int bus = BusBand) {
    auto s = std::make_unique<Song>();
    s->sampleRate = kSr;
    s->bpm = 120;
    s->beatsPerBar = 4;
    s->sections = {{"A", 1, 4}, {"B", 5, 4}, {"C", 9, 4}, {"D", 13, 4}};
    Stem st;
    st.name = "rampa";
    st.numChannels = 1;
    st.bus = bus;
    const int64_t len = s->barToFrame(bars + 1);
    st.samples.resize(size_t(len));
    for (int64_t i = 0; i < len; ++i) st.samples[size_t(i)] = float(i);
    s->stems.push_back(std::move(st));
    return s;
}

struct Rig {
    Engine engine;
    std::vector<std::vector<float>> out;
    std::vector<float*> ptrs;
    // withClick=false tira o click das saídas, para ler a rampa sem interferência.
    explicit Rig(int outputs, int block = 512, bool withClick = false) : engine(EngineConfig{kSr, outputs, block, false}) {
        out.assign(size_t(outputs), {});
        ptrs.resize(size_t(outputs));
        if (!withClick) engine.clearRoutes(BusClick);
    }
    // Processa n frames e devolve as saídas desse trecho.
    void run(int64_t n, int block = 512) {
        for (auto& o : out) o.assign(size_t(n), 0.0f);
        for (int64_t done = 0; done < n; done += block) {
            const int len = int(std::min<int64_t>(block, n - done));
            for (size_t o = 0; o < out.size(); ++o) ptrs[o] = out[o].data() + done;
            engine.process(ptrs.data(), len);
        }
    }
};

static void test_routing_click_never_reaches_foh() {
    Rig rig(4, 512, true);
    auto song = rampSong();
    for (auto& v : song->stems[0].samples) v = 0.25f;  // banda constante
    rig.engine.setSong(std::move(song));
    rig.engine.play();
    rig.run(96000);
    bool clickOnOut3 = false, guideOutSilent = true, fohClean = true;
    for (size_t i = 0; i < 96000; ++i) {
        if (std::fabs(rig.out[0][i] - 0.25f) > 1e-6f || std::fabs(rig.out[1][i] - 0.25f) > 1e-6f) fohClean = false;
        if (std::fabs(rig.out[2][i]) > 0.05f) clickOnOut3 = true;
        if (rig.out[3][i] != 0.0f) guideOutSilent = false;
    }
    CHECK(fohClean);        // PA só tem banda, sem click
    CHECK(clickOnOut3);     // click na saída 3
    CHECK(guideOutSilent);  // sem stem de guia, saída 4 em silêncio
}

static void test_click_on_beats_with_accent() {
    Rig rig(4, 512, true);
    auto song = rampSong();
    song->stems.clear();
    rig.engine.setSong(std::move(song));
    rig.engine.play();
    rig.run(96000);
    const auto& c = rig.out[2];
    auto energy = [&](size_t from, size_t len) { double e = 0; for (size_t i = from; i < from + len; ++i) e += c[i] * c[i]; return e; };
    for (int beat = 0; beat < 4; ++beat) CHECK(energy(size_t(beat) * 24000, 1000) > 1.0);  // click no início do tempo
    CHECK(energy(12000, 10000) == 0.0);                                                      // silêncio no meio do tempo
    // Acento: no tempo 1 a frequência é mais alta (mais cruzamentos por zero).
    auto zeroCross = [&](size_t from) { int z = 0; for (size_t i = from + 1; i < from + 960; ++i) z += (c[i - 1] < 0) != (c[i] < 0); return z; };
    CHECK(zeroCross(0) > zeroCross(24000));
}

// Click livre: 120 BPM = um pulso a cada 24000 frames, acento no 1, sai pelo Click; para no Play.
static void test_free_click() {
    Rig rig(4, 512, true);
    auto song = rampSong();
    song->stems.clear();
    rig.engine.setSong(std::move(song));
    rig.engine.setFreeClick(true, 120, 4, false, true);
    rig.run(96000 * 2);
    CHECK(rig.engine.isFreeClickOn());
    const auto& c = rig.out[2];  // saída do click
    auto energy = [&](size_t from, size_t len) { double e = 0; for (size_t i = from; i < from + len && i < c.size(); ++i) e += c[i] * c[i]; return e; };
    std::vector<size_t> onsets;
    for (size_t i = 1; i < c.size(); ++i)
        if (c[i - 1] == 0.0f && c[i] != 0.0f && (onsets.empty() || i - onsets.back() > 4000)) onsets.push_back(i);
    // o primeiro pulso começa já (o seno começa em 0, então o primeiro valor diferente de zero é o frame 1)
    CHECK(onsets.size() == 8);
    if (onsets.size() == 8) {
        CHECK(onsets[0] <= 1);
        for (size_t k = 1; k < onsets.size(); ++k) CHECK(onsets[k] - onsets[k - 1] == 24000);
    }
    CHECK(energy(12000, 10000) == 0.0);  // silêncio entre os tempos
    auto zeroCross = [&](size_t from) { int z = 0; for (size_t i = from + 1; i < from + 960; ++i) z += (c[i - 1] < 0) != (c[i] < 0); return z; };
    CHECK(zeroCross(0) > zeroCross(24000));      // acento no tempo 1
    CHECK(zeroCross(96000) > zeroCross(72000));  // e de novo no compasso seguinte
    // o PA (saídas 1/2) não recebe o click livre
    double foh = 0;
    for (size_t i = 0; i < c.size(); ++i) foh += std::fabs(rig.out[0][i]) + std::fabs(rig.out[1][i]);
    CHECK(foh == 0.0);
    // Play na música: o click livre para sozinho
    rig.engine.play();
    rig.run(4800);
    CHECK(!rig.engine.isFreeClickOn());
    // com a música tocando, ligar não faz nada
    rig.engine.setFreeClick(true, 120, 4, false, true);
    rig.run(4800);
    CHECK(!rig.engine.isFreeClickOn());
}

// Estresse: outra thread troca rotas (inclusive para saídas que não existem) milhares de vezes
// enquanto o áudio roda. Sem falha, sem valores inválidos e nada fora das 4 saídas.
static void test_route_changes_while_processing() {
    Rig rig(4, 256, true);
    auto song = rampSong();
    for (auto& v : song->stems[0].samples) v = 0.1f;
    rig.engine.setSong(std::move(song));
    rig.engine.setFreeClick(true, 140, 4, false, true);
    std::atomic<bool> stop{false};
    std::thread ui([&] {
        for (int k = 0; k < 20000 && !stop; ++k) {
            const int b = k % kNumBuses;
            switch (k % 4) {
                case 0: rig.engine.routeStereo(b, k % 9 - 2, (k * 7) % 11 - 3); break;  // até -3..7: algumas não existem
                case 1: rig.engine.routeMono(b, (k * 5) % 12); break;
                case 2: rig.engine.clearRoutes(b); break;
                default: rig.engine.setRoute(b, k % 3, k % 40 - 10, 0.5f); break;
            }
            if (k % 500 == 0) rig.engine.play();
            if (k % 777 == 0) rig.engine.pause();
            if (k % 50 == 0) std::this_thread::yield();
        }
    });
    bool finite = true;
    for (int i = 0; i < 400; ++i) {
        rig.run(2048, 256);
        for (const auto& o : rig.out)
            for (float v : o)
                if (!std::isfinite(v) || std::fabs(v) > 100.0f) finite = false;
    }
    stop = true;
    ui.join();
    CHECK(finite);
    // rota para uma saída que não existe é ignorada: a banda continua só onde estava
    rig.engine.clearRoutes(BusBand);
    rig.engine.routeStereo(BusBand, 7, 9);
    rig.engine.play();
    rig.run(4096);
    double sum = 0;
    for (const auto& o : rig.out)
        for (float v : o) sum += std::fabs(v);
    CHECK(std::isfinite(sum));
}

// Música só de click (sem áudio): 100 BPM 4/4 = um pulso a cada 28800 frames, acento no 1,
// nada nos barramentos de música; com 8 compassos termina e segue para a próxima.
static std::unique_ptr<Song> clickOnlySong(double bpm, int bars) {
    auto s = std::make_unique<Song>();
    s->sampleRate = kSr;
    s->bpm = bpm;
    s->beatsPerBar = 4;
    s->sections = {{"Click", 1, bars}};
    s->finalize();
    return s;
}

static void test_click_only_song() {
    Rig rig(4, 512, true);
    std::vector<std::unique_ptr<Song>> songs;
    songs.push_back(clickOnlySong(100, 8));
    songs.push_back(clickOnlySong(120, 8));
    rig.engine.setSetlist(std::move(songs), {Transition{TransitionMode::AutoAdvance, 0, 0}});
    rig.engine.play();
    rig.run(28800 * 8);
    const auto& c = rig.out[2];
    std::vector<size_t> on;
    for (size_t i = 1; i < c.size(); ++i)
        if (c[i - 1] == 0.0f && c[i] != 0.0f && (on.empty() || i - on.back() > 4000)) on.push_back(i);
    CHECK(on.size() == 8);
    for (size_t k = 1; k < on.size(); ++k) CHECK(on[k] - on[k - 1] == 28800);
    auto zc = [&](size_t from) { int z = 0; for (size_t i = from + 1; i < from + 960; ++i) z += (c[i - 1] < 0) != (c[i] < 0); return z; };
    if (on.size() == 8) {
        CHECK(zc(on[0]) > zc(on[1]));  // acento no tempo 1
        CHECK(zc(on[4]) > zc(on[5]));
    }
    double music = 0;
    for (size_t i = 0; i < c.size(); ++i) music += std::fabs(rig.out[0][i]) + std::fabs(rig.out[1][i]);
    CHECK(music == 0.0);  // PA em silêncio: não há música
    // 8 compassos de 4 tempos a 100 BPM = 32 tempos; depois segue para a próxima (transição automática)
    rig.run(28800 * 26);
    CHECK(rig.engine.currentSong() == 1);
    // mudar o andamento tocando: o próximo pulso vem no intervalo novo
    rig.engine.setSongTempo(60);
    rig.run(48000 * 4);
    std::vector<size_t> on2;
    const auto& c2 = rig.out[2];
    for (size_t i = 1; i < c2.size(); ++i)
        if (c2[i - 1] == 0.0f && c2[i] != 0.0f && (on2.empty() || i - on2.back() > 4000)) on2.push_back(i);
    CHECK(on2.size() >= 3);
    for (size_t k = 2; k < on2.size(); ++k) CHECK(on2[k] - on2[k - 1] == 48000);
}

static void test_jump_next_bar_lands_on_bar_line() {
    Rig rig(2);
    rig.engine.setSong(rampSong());
    rig.engine.play();
    rig.run(130000);                                  // ~1,35 compasso
    rig.engine.jumpToSection(2, Quantize::NextBar);   // seção C = compasso 9 = frame 768000
    rig.run(100000);
    // O salto acontece no compasso 3 (frame 192000), ou seja, 62000 frames depois.
    CHECK(rig.out[0][61999] == float(191999));
    CHECK(rig.out[0][62000] == float(768000));
    CHECK(rig.out[0][62001] == float(768001));
    CHECK(rig.engine.currentSection() == 2);
}

static void test_jump_at_section_end_and_immediate() {
    Rig rig(2);
    rig.engine.setSong(rampSong());
    rig.engine.play();
    rig.run(100000);
    rig.engine.jumpToSection(3, Quantize::SectionEnd);  // fim de A = frame 384000
    rig.run(512);
    CHECK(rig.engine.pendingSection() == 3);
    rig.engine.cancelJump();
    rig.run(512);
    CHECK(rig.engine.pendingSection() == -1);
    rig.engine.jumpToSection(3, Quantize::SectionEnd);
    rig.run(300000 - 1024);
    CHECK(rig.engine.pendingSection() == -1);
    CHECK(rig.out[0][283999 - 1024] == float(383999));
    CHECK(rig.out[0][284000 - 1024] == float(1152000));
    rig.engine.jumpToSection(0, Quantize::Immediate);
    rig.run(10);
    CHECK(rig.out[0][0] == 0.0f);
}

// Antes de um pulo agendado, a guia toca o aviso da seção de destino (os 2
// compassos antes dela), e não o aviso da seção que viria a seguir.
static void test_guide_announces_jump_target() {
    Rig rig(4);
    rig.engine.setSong(rampSong(16, BusGuide));
    rig.engine.play();
    rig.run(100000);
    rig.engine.jumpToSection(2, Quantize::SectionEnd);  // fim de A = 384000; C começa em 768000
    rig.run(300000);                                     // frames 100000..399999
    const auto& g = rig.out[3];
    CHECK(g[150000 - 100000] == 150000.0f);              // antes da janela de 2 compassos: guia normal
    CHECK(g[300000 - 100000] == float(300000 + 384000)); // na janela: o trecho antes da seção C
    CHECK(g[383999 - 100000] == float(767999));
    CHECK(g[384000 - 100000] == 768000.0f);              // depois do pulo segue sem emenda
    CHECK(g[399999 - 100000] == 783999.0f);
    // Fade cruzado curto na entrada da janela (192000): sem degrau de uma vez.
    CHECK(g[192000 - 100000] < float(192000 + 384000));
    CHECK(g[192000 - 100000 + 240] == float(192000 + 240 + 384000));
}

static void test_guide_announces_loop_restart() {
    Rig rig(4);
    rig.engine.setSong(rampSong(16, BusGuide));
    rig.engine.play();
    rig.run(400000);                    // dentro de B (384000..767999)
    rig.engine.setLoopSection(true);
    rig.run(400000);                    // frames 400000..799999
    const auto& g = rig.out[3];
    CHECK(g[500000 - 400000] == 500000.0f);              // antes da janela
    CHECK(g[700000 - 400000] == float(700000 - 384000)); // na janela: o aviso do começo de B
    CHECK(g[768000 - 400000] == 384000.0f);              // voltou ao começo de B
}

static void test_guide_unchanged_when_target_is_next() {
    Rig rig(4);
    rig.engine.setSong(rampSong(16, BusGuide));
    rig.engine.play();
    rig.run(100000);
    rig.engine.jumpToSection(1, Quantize::SectionEnd);  // B já é a seguinte
    rig.run(300000);
    CHECK(rig.out[3][300000 - 100000] == 300000.0f);
}
static std::unique_ptr<Song> toneSong(double hzA, double hzC) {
    auto s = rampSong();
    auto& v = s->stems[0].samples;
    const int64_t cStart = s->sectionStart(2);
    for (size_t i = 0; i < v.size(); ++i) {
        const double hz = int64_t(i) >= cStart ? hzC : hzA;
        v[i] = float(0.5 * std::sin(2.0 * kPiTest * hz * double(i) / kSr));
    }
    return s;
}
static double zeroCrossHz(const std::vector<float>& x, size_t from, size_t len) {
    int z = 0;
    for (size_t i = from + 1; i < from + len; ++i) z += (x[i - 1] < 0) != (x[i] < 0);
    return z / 2.0 / (double(len) / kSr);
}

static void test_transpose_octave_keeps_tempo() {
    Rig rig(4);
    rig.engine.setSong(toneSong(220.0, 330.0));
    rig.engine.setTranspose(12);
    rig.engine.play();
    rig.run(96000);
    CHECK(rig.engine.transpose() == 12);
    const double hz = zeroCrossHz(rig.out[0], 20000, 48000);
    CHECK(std::fabs(hz - 440.0) < 5.0);
    rig.engine.jumpToSection(2, Quantize::SectionEnd);  // A termina em 384000
    rig.run(384000 - 96000 + 48000);                     // até 432000
    const auto& o = rig.out[0];
    const size_t jumpIdx = 384000 - 96000;
    CHECK(std::fabs(zeroCrossHz(o, jumpIdx - 30000, 24000) - 440.0) < 5.0);
    CHECK(std::fabs(zeroCrossHz(o, jumpIdx + 6000, 24000) - 660.0) < 5.0);
    rig.engine.setTranspose(0);
    rig.run(48000);
    CHECK(std::fabs(zeroCrossHz(rig.out[0], 4000, 40000) - 330.0) < 5.0);
}

static void test_transpose_aligned_with_grid() {
    for (int semis : {0, 3}) {
        Rig rig(4);
        auto song = rampSong();
        auto& v = song->stems[0].samples;
        std::fill(v.begin(), v.end(), 0.0f);
        const int64_t hit = song->barToFrame(3);
        for (int i = 0; i < 2400; ++i) v[size_t(hit + i)] = float(std::sin(2.0 * kPiTest * 500.0 * i / kSr));
        rig.engine.setSong(std::move(song));
        rig.engine.setTranspose(semis);
        rig.engine.play();
        rig.run(hit + 24000);
        int64_t first = -1;
        for (int64_t i = 0; i < hit + 24000; ++i)
            if (std::fabs(rig.out[0][size_t(i)]) > 0.05f) { first = i; break; }
        CHECK(first >= hit - 240 && first <= hit + 480);  // até 10 ms de diferença
    }
}

static void test_fade_only_music_click_and_guide_continue() {
    Rig rig(4);
    auto song = rampSong();
    for (auto& v : song->stems[0].samples) v = 0.25f;  // banda
    Stem guide = song->stems[0];
    guide.name = "guia";
    guide.bus = BusGuide;
    for (auto& v : guide.samples) v = 0.5f;
    song->stems.push_back(std::move(guide));
    rig.engine.setSong(std::move(song));
    rig.engine.play();
    rig.run(48000);
    rig.engine.fadeOut(0.5);
    rig.run(12000);
    CHECK(rig.engine.fadeState() == -1);
    CHECK(rig.out[0][11999] < 0.25f && rig.out[0][11999] > 0.1f);
    CHECK(std::fabs(rig.out[3][11999] - 0.5f) < 1e-6f);
    rig.run(20000);
    CHECK(rig.engine.isPlaying());
    CHECK(rig.out[0][19999] == 0.0f);
    CHECK(std::fabs(rig.out[3][19999] - 0.5f) < 1e-6f);
    CHECK(rig.engine.fadeLevel() == 0.0f);
    CHECK(rig.engine.positionFrames() == 48000 + 32000);
    rig.engine.fadeIn(0.5);
    rig.run(12000);
    CHECK(rig.out[0][100] < 0.01f);
    CHECK(rig.out[0][11999] > 0.1f && rig.out[0][11999] < 0.25f);
    rig.run(24000);
    CHECK(std::fabs(rig.out[0][23999] - 0.25f) < 1e-5f);
    CHECK(rig.engine.fadeState() == 0);
    CHECK(rig.engine.fadeLevel() == 1.0f);
    rig.engine.pause();
    rig.run(512);
    rig.engine.fadeIn(0.5);
    rig.run(6000);
    CHECK(rig.engine.isPlaying());
    CHECK(rig.out[0][100] < 0.01f);
    CHECK(std::fabs(rig.out[3][100] - 0.5f) < 1e-6f);
}static void test_pad_key_override() {
    Rig rig(2);
    auto song = rampSong();
    song->key = 2;  // D
    rig.engine.setSong(std::move(song));
    rig.engine.setPadEnabled(true);
    rig.run(512);
    CHECK(rig.engine.padKeyNow() == 2);
    rig.engine.setTranspose(2);
    rig.run(512);
    CHECK(rig.engine.padKeyNow() == 4);  // segue a música + transposição
    rig.engine.setPadKey(7);
    rig.run(512);
    CHECK(rig.engine.padKeyNow() == 7);  // escolhido à mão
    rig.engine.setTranspose(-1);
    rig.run(512);
    CHECK(rig.engine.padKeyNow() == 7);  // à mão não muda com a transposição
    rig.engine.setPadKey(-1);
    rig.run(512);
    CHECK(rig.engine.padKeyNow() == 1);  // volta a seguir: D - 1 = C#
}
// Música com dois stems constantes em grupos diferentes (Bateria e Baixo).
static std::unique_ptr<Song> twoGroupSong(float drums, float bass) {
    auto song = rampSong();
    song->stems[0].name = "bateria";
    song->stems[0].group = BusDrums;
    for (auto& v : song->stems[0].samples) v = drums;
    Stem b = song->stems[0];
    b.name = "baixo";
    b.group = BusBass;
    for (auto& v : b.samples) v = bass;
    song->stems.push_back(std::move(b));
    return song;
}

static void test_group_routing_no_leak() {
    Rig rig(4);
    rig.engine.setSong(twoGroupSong(0.25f, 0.5f));
    for (int b : {int(BusDrums), int(BusBass)}) rig.engine.clearRoutes(b);
    rig.engine.routeMono(BusDrums, 0);  // bateria só na saída 1
    rig.engine.routeMono(BusBass, 3);   // baixo só na saída 4
    rig.engine.play();
    rig.run(24000);
    CHECK(std::fabs(rig.out[0][20000] - 0.25f) < 1e-6f);
    CHECK(std::fabs(rig.out[3][20000] - 0.5f) < 1e-6f);
    CHECK(rig.out[1][20000] == 0.0f);  // nada vaza para as outras saídas
    CHECK(rig.out[2][20000] == 0.0f);
}

static void test_group_follows_band_by_default() {
    Rig rig(4);
    rig.engine.setSong(twoGroupSong(0.25f, 0.0f));
    rig.engine.play();
    rig.run(24000);
    // padrão: os grupos saem por onde a Banda sai (1/2), nada no click (3) e na guia (4)
    CHECK(std::fabs(rig.out[0][20000] - 0.25f) < 1e-6f);
    CHECK(std::fabs(rig.out[1][20000] - 0.25f) < 1e-6f);
    CHECK(rig.out[2][20000] == 0.0f && rig.out[3][20000] == 0.0f);
}

static void test_transpose_aligned_two_destinations() {
    // O mesmo sinal em dois grupos que saem por saídas diferentes: com o tom mudado,
    // cada destino tem o seu stretcher e as duas saídas têm de sair iguais (alinhadas).
    Rig rig(4);
    auto song = twoGroupSong(0.0f, 0.0f);
    for (auto* st : {&song->stems[0], &song->stems[1]})
        for (size_t i = 0; i < st->samples.size(); ++i) st->samples[i] = 0.3f * float(std::sin(2 * kPiTest * 220.0 * double(i) / kSr));
    rig.engine.setSong(std::move(song));
    for (int b : {int(BusDrums), int(BusBass)}) rig.engine.clearRoutes(b);
    rig.engine.routeMono(BusDrums, 0);
    rig.engine.routeMono(BusBass, 1);
    rig.engine.setTranspose(2);
    rig.engine.play();
    rig.run(48000);
    double diff = 0, energy = 0;
    for (size_t i = 0; i < 48000; ++i) {
        diff = std::max(diff, double(std::fabs(rig.out[0][i] - rig.out[1][i])));
        energy += double(rig.out[0][i]) * rig.out[0][i];
    }
    CHECK(energy > 100.0);   // os dois destinos tocam
    CHECK(diff < 1e-4);      // e saem alinhados
}

static void test_fade_hits_groups_not_click_guide() {
    Rig rig(4);
    auto song = twoGroupSong(0.25f, 0.25f);
    Stem guide = song->stems[0];
    guide.name = "guia";
    guide.bus = BusGuide;
    guide.group = -1;
    for (auto& v : guide.samples) v = 0.5f;
    song->stems.push_back(std::move(guide));
    rig.engine.setSong(std::move(song));
    rig.engine.play();
    rig.run(4800);
    rig.engine.fadeOut(0.1);
    rig.run(9600);
    CHECK(rig.out[0][9000] == 0.0f && rig.out[1][9000] == 0.0f);  // grupos em silêncio
    CHECK(std::fabs(rig.out[3][9000] - 0.5f) < 1e-6f);             // guia continua
}

static void test_device_with_fewer_channels_never_leaks_click() {
    // Palco com 4 saídas (click na saída 3), placa que só abriu 2 canais.
    Engine engine(EngineConfig{kSr, 4, 512, false});
    auto song = rampSong();
    for (auto& v : song->stems[0].samples) v = 0.0f;  // banda em silêncio: só o click soa
    engine.setSong(std::move(song));
    engine.play();
    std::vector<float> src(size_t(512) * 4), dev(size_t(512) * 2);
    float clickPeak = 0.0f, leak = 0.0f;
    for (int k = 0; k < 200; ++k) {  // ~2 s: vários clicks
        engine.processInterleaved(src.data(), 512);
        Engine::mapToDevice(src.data(), 4, dev.data(), 2, 512);
        for (int i = 0; i < 512; ++i) {
            clickPeak = std::max(clickPeak, std::fabs(src[size_t(i) * 4 + 2]));
            leak = std::max(leak, std::max(std::fabs(dev[size_t(i) * 2]), std::fabs(dev[size_t(i) * 2 + 1])));
        }
    }
    CHECK(clickPeak > 0.1f);  // o click existe na saída 3 do Palco
    CHECK(leak == 0.0f);      // e não aparece nos 2 canais da placa
    // placa com mais canais que o Palco: os canais a mais recebem silêncio
    std::vector<float> wide(size_t(512) * 6, 1.0f);
    Engine::mapToDevice(src.data(), 4, wide.data(), 6, 512);
    CHECK(wide[4] == 0.0f && wide[5] == 0.0f);
}
static void test_stop_returns_to_start_and_seek_while_stopped() {
    Rig rig(2);
    rig.engine.setSong(rampSong());
    rig.engine.play();
    rig.run(100000);
    rig.engine.pause();  // parar
    rig.run(512);
    CHECK(!rig.engine.isPlaying());
    CHECK(rig.engine.positionFrames() == 0);  // voltou ao início
    rig.engine.seek(200000);                  // parado, escolhe outro ponto
    rig.engine.play();
    rig.run(10);
    CHECK(rig.out[0][0] == 200000.0f);        // e o Play começa dali
}

static void test_cancel_jump_plays_linear() {
    Rig rig(2);
    rig.engine.setSong(rampSong());
    rig.engine.play();
    rig.run(100000);
    rig.engine.jumpToSection(2, Quantize::SectionEnd);  // agenda C (768000) no fim de A (384000)
    rig.run(1000);
    rig.engine.cancelJump();
    rig.run(300000);  // passa pelo fim de A
    CHECK(rig.engine.positionFrames() == 401000);  // seguiu linear, sem pular
    CHECK(rig.out[0][282999] == 383999.0f && rig.out[0][283000] == 384000.0f);  // (o trecho começa em 101000)
}

static void test_cancel_inside_guide_preroll_is_smooth() {
    // Guia com senoide: o aviso redirecionado (lido do destino) e o normal têm fases diferentes.
    Rig rig(4);
    auto song = rampSong(16, BusGuide);
    for (size_t i = 0; i < song->stems[0].samples.size(); ++i)
        song->stems[0].samples[i] = 0.5f * float(std::sin(2 * kPiTest * 440.0 * double(i) / kSr));
    std::vector<float> ref = song->stems[0].samples;
    rig.engine.setSong(std::move(song));
    rig.engine.play();
    rig.run(100000);
    rig.engine.jumpToSection(2, Quantize::SectionEnd);  // janela do aviso: 192000..384000
    rig.run(150000);                                    // agora em 250000, dentro da janela
    rig.engine.cancelJump();
    rig.run(2000);
    float maxStep = 0.0f;
    float prev = rig.out[3][0];
    for (size_t i = 1; i < 2000; ++i) {
        maxStep = std::max(maxStep, std::fabs(rig.out[3][i] - prev));
        prev = rig.out[3][i];
    }
    CHECK(maxStep < 0.06f);  // sem estalo (a senoide sozinha varia até ~0,03 por amostra)
    // depois dos 5 ms, a guia é o áudio normal da posição
    CHECK(std::fabs(rig.out[3][1000] - ref[size_t(250000 + 1000)]) < 1e-5f);
}

// Arranjo: C, A, A, D (B fora). rampSong: A=0..384000, B=..768000, C=..1152000, D=..1536000.
static void test_arrangement_order_dup_delete() {
    Rig rig(2);
    auto song = rampSong();
    song->arrangements.push_back({"Teste", {{2, ""}, {0, ""}, {0, ""}, {3, ""}}, 0});
    song->activeArrangement = "Teste";
    song->applyArrangement();
    rig.engine.setSong(std::move(song));
    rig.engine.play();
    rig.run(4 * 384000 + 1000);
    CHECK(rig.out[0][0] == 768000.0f);           // começa pelo C
    CHECK(rig.out[0][383999] == 1151999.0f);
    CHECK(rig.out[0][384000] == 0.0f);           // depois A
    CHECK(rig.out[0][768000] == 0.0f);           // A de novo (duplicado)
    CHECK(rig.out[0][1151999] == 383999.0f);
    CHECK(rig.out[0][1152000] == 1152000.0f);    // D (o B foi excluído)
    CHECK(rig.out[0][1535999] == 1535999.0f);
    CHECK(!rig.engine.isPlaying());              // fim do arranjo = fim da música
    CHECK(rig.engine.positionFrames() == 0);
}

static void test_arrangement_guide_announces_next_item() {
    // A e depois C: nos 2 compassos antes do fim de A a guia lê o aviso de C (posição + 384000).
    Rig rig(4);
    auto song = rampSong(16, BusGuide);
    song->arrangements.push_back({"Teste", {{0, ""}, {2, ""}}, 0});
    song->activeArrangement = "Teste";
    song->applyArrangement();
    rig.engine.setSong(std::move(song));
    rig.engine.play();
    rig.run(384000 + 1000);
    CHECK(rig.out[3][100000] == 100000.0f);           // antes da janela: a guia de A
    CHECK(rig.out[3][200000] == 200000.0f + 384000);  // na janela: o aviso de C
    CHECK(rig.out[3][384000] == 768000.0f);           // e então C
}

static void test_arrangement_transpose_aligned() {
    // C e depois A com tom +2 tem de sair igual a um áudio já montado C+A tocado linear com +2.
    auto tone = [](int64_t i) {
        const int sec = int(i / 384000);
        return 0.3f * float(std::sin(2 * kPiTest * (220.0 + 110.0 * sec) * double(i) / kSr));
    };
    auto song = rampSong();
    for (size_t i = 0; i < song->stems[0].samples.size(); ++i) song->stems[0].samples[i] = tone(int64_t(i));
    song->arrangements.push_back({"Teste", {{2, ""}, {0, ""}}, 0});
    song->activeArrangement = "Teste";
    song->applyArrangement();
    auto lin = rampSong(8);
    lin->sections = {{"C", 1, 4}, {"A", 5, 4}};
    for (int64_t j = 0; j < 384000; ++j) {
        lin->stems[0].samples[size_t(j)] = tone(768000 + j);
        lin->stems[0].samples[size_t(384000 + j)] = tone(j);
    }
    lin->finalize();
    Rig a(2), b(2);
    a.engine.setSong(std::move(song));
    b.engine.setSong(std::move(lin));
    a.engine.setTranspose(2);
    b.engine.setTranspose(2);
    a.engine.play();
    b.engine.play();
    a.run(700000);
    b.run(700000);
    double diff = 0, energy = 0;
    for (size_t i = 0; i < 700000; ++i) {
        diff = std::max(diff, double(std::fabs(a.out[0][i] - b.out[0][i])));
        energy += double(a.out[0][i]) * a.out[0][i];
    }
    CHECK(energy > 100.0);
    CHECK(diff < 1e-4);  // os pulos do arranjo saem alinhados como um áudio contínuo
}

static void test_loop_section() {
    Rig rig(2);
    rig.engine.setSong(rampSong());
    rig.engine.play();
    rig.engine.jumpToSection(1, Quantize::Immediate);  // B: 384000..768000
    rig.engine.setLoopSection(true);
    rig.run(384000 + 1000);
    CHECK(rig.out[0][383999] == float(767999));
    CHECK(rig.out[0][384000] == float(384000));  // voltou ao início de B
    rig.engine.setLoopSection(false);
    rig.run(384000);
    CHECK(rig.out[0][383000 - 1] == float(767999));
    CHECK(rig.out[0][383000] == float(768000));  // seguiu para C
}

static void test_stop_at_section_end() {
    Rig rig(2);
    rig.engine.setSong(rampSong());
    rig.engine.play();
    rig.run(1000);
    rig.engine.setStopAtSectionEnd(true);
    rig.run(400000);
    CHECK(rig.out[0][382999] == float(383999));
    CHECK(rig.out[0][383000] == 0.0f);
    CHECK(!rig.engine.isPlaying());
    CHECK(rig.engine.positionFrames() == 0);  // parou: a agulha volta ao início da música
}

static void test_end_of_last_song_returns_to_start() {
    Rig rig(2);
    auto song = rampSong(2);  // música curta (2 compassos)
    song->sections = {{"A", 1, 2}};
    song->finalize();
    rig.engine.setSong(std::move(song));
    rig.engine.play();
    rig.run(int64_t(96000) * 2 + 10000);
    CHECK(!rig.engine.isPlaying());
    CHECK(rig.engine.positionFrames() == 0);
    rig.engine.play();  // tocar de novo começa do início
    rig.run(10);
    CHECK(rig.out[0][0] == 0.0f && rig.out[0][9] == 9.0f);
}

static void test_block_size_does_not_change_output() {
    auto render = [](int block) {
        Rig rig(4, 1024, true);
        rig.engine.setSong(rampSong());
        rig.engine.play();
        rig.engine.jumpToSection(2, Quantize::NextBeat);
        rig.run(200000, block);
        return rig.out;
    };
    auto a = render(64), b = render(512), c = render(1000);
    CHECK(a == b);
    CHECK(b == c);
}

static void test_mute_and_bus_gain_are_smooth() {
    Rig rig(2);
    auto song = rampSong();
    for (auto& v : song->stems[0].samples) v = 1.0f;
    rig.engine.setSong(std::move(song));
    rig.engine.setBusGain(BusClick, 0.0f);
    rig.engine.play();
    rig.run(512);
    rig.engine.setStemMute(0, true);
    rig.run(512);
    // Rampa: cai gradualmente em vez de cortar seco (sem estalo).
    CHECK(rig.out[0][0] < 1.0f && rig.out[0][0] > 0.9f);
    CHECK(rig.out[0][255] > 0.4f && rig.out[0][255] < 0.6f);
    CHECK(rig.out[0][511] == 0.0f);
}

static void test_meters() {
    Rig rig(2);
    auto song = rampSong();
    for (auto& v : song->stems[0].samples) v = 0.5f;
    rig.engine.setSong(std::move(song));
    rig.engine.setBusGain(BusClick, 0.0f);
    rig.engine.setStemGain(0, 0.5f);
    rig.engine.play();
    rig.run(1024);
    rig.engine.takeStemPeak(0);  // descarta a rampa inicial do volume
    rig.run(1024);
    CHECK(std::fabs(rig.engine.takeStemPeak(0) - 0.25f) < 1e-4f);
    CHECK(rig.engine.takeStemPeak(0) == 0.0f);  // ler zera
    CHECK(rig.engine.takeBusPeak(BusBand) > 0.2f);
    CHECK(rig.engine.takeOutputPeak(0) > 0.0f);
    CHECK(rig.engine.takeStemPeak(5) == 0.0f && rig.engine.takeStemPeak(-1) == 0.0f && rig.engine.takeOutputPeak(9) == 0.0f);
    rig.engine.setStemMute(0, true);
    rig.run(1024);
    rig.engine.takeStemPeak(0);
    rig.run(512);
    CHECK(rig.engine.takeStemPeak(0) == 0.0f);
}

static void test_split_stereo_mode() {
    Engine engine(EngineConfig{kSr, 2, 512, true});
    auto song = rampSong();
    for (auto& v : song->stems[0].samples) v = 0.5f;
    engine.setSong(std::move(song));
    engine.play();
    std::vector<float> l(24000), r(24000);
    float* p[2] = {l.data(), r.data()};
    engine.process(p, 24000);
    bool rightIsBandOnly = true;
    for (float v : r) rightIsBandOnly &= std::fabs(v - 0.5f) < 1e-6f;
    CHECK(rightIsBandOnly);          // direito = PA, só banda
    CHECK(std::fabs(l[100]) > 0.0f); // esquerdo = click
    CHECK(l[20000] == 0.0f);         // e nada de banda no esquerdo
}

static void test_song_swap_and_garbage() {
    Rig rig(2);
    rig.engine.setSong(rampSong());
    rig.engine.play();
    rig.run(1000);
    rig.engine.setSong(rampSong());  // troca com a anterior tocando
    rig.run(10);
    CHECK(!rig.engine.isPlaying());  // nova música entra parada
    rig.engine.collectGarbage();     // libera a anterior fora da thread de áudio
    rig.engine.play();
    rig.run(10);
    CHECK(rig.out[0][0] == 0.0f && rig.out[0][9] == 9.0f);
}

static void test_commands_from_another_thread() {
    Rig rig(2, 256);
    rig.engine.setSong(rampSong());
    rig.engine.play();
    std::thread ui([&] {
        for (int i = 0; i < 2000; ++i) {
            rig.engine.setStemGain(0, (i % 2) ? 1.0f : 0.5f);
            if (i % 100 == 0) rig.engine.jumpToSection(i / 100 % 4, Quantize::NextBeat);
            std::this_thread::yield();
        }
    });
    rig.run(48000 * 20, 256);
    ui.join();
    CHECK(true);  // não travou nem corrompeu memória (rode com -fsanitize=thread/address)
}


// Música curta (2 compassos = 192000 frames) cujo valor é offset + frame.
static std::unique_ptr<Song> shortSong(float offset, int key = 0) {
    auto s = std::make_unique<Song>();
    s->sampleRate = kSr;
    s->bpm = 120;
    s->beatsPerBar = 4;
    s->key = key;
    s->sections = {{"A", 1, 1}, {"B", 2, 1}};
    Stem st;
    st.name = "rampa";
    st.numChannels = 1;
    st.samples.resize(192000);
    for (int64_t i = 0; i < 192000; ++i) st.samples[size_t(i)] = offset + float(i);
    s->stems.push_back(std::move(st));
    return s;
}
constexpr float kSong2 = 10000000.0f;

// Contagem falada: voz de teste com um valor constante por número (n * 0,01), sem click.
static CountVoice testVoice() {
    CountVoice v;
    v.sampleRate = kSr;
    for (int n = 1; n <= CountVoice::kMaxNumber; ++n) v.number[n - 1].assign(2000, float(n) * 0.01f);
    return v;
}

static void test_spoken_count() {
    auto make = [] {
        auto song = rampSong(8);
        for (auto& x : song->stems[0].samples) x = 0.0f;
        song->generateClick = false;  // no bus do Click só a voz
        song->sections = {{"Contagem", 1, 1}, {"Intro", 2, 3}, {"Contagem 2", 5, 1}, {"Verso", 6, 3}};
        return song;
    };
    auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
    {  // ligada: "1, 2, 3, 4" nos tempos da contagem; nada na Intro; de novo na 2ª contagem
        Rig rig(4, 512, true);
        rig.engine.setCountVoice(testVoice());
        rig.engine.setSpokenCount(true, 1.0f);
        rig.engine.setSong(make());
        rig.engine.play();
        rig.run(96000 * 6);
        const auto& c = rig.out[2];
        for (int b = 0; b < 4; ++b) CHECK(near(c[size_t(b) * 24000 + 100], float(b + 1) * 0.01f));
        CHECK(near(c[23999], 0.0f));                       // a palavra acabou antes do tempo seguinte
        for (int b = 4; b < 16; ++b) CHECK(near(c[size_t(b) * 24000 + 100], 0.0f));  // Intro: só música
        for (int b = 16; b < 20; ++b) CHECK(near(c[size_t(b) * 24000 + 100], float(b - 16 + 1) * 0.01f));
        CHECK(near(c[size_t(20) * 24000 + 100], 0.0f));    // Verso
        CHECK(rig.engine.isSpokenCountOn());
        CHECK(rig.out[0][100] == 0.0f && rig.out[1][100] == 0.0f);  // nunca no PA
    }
    {  // desligada: silêncio
        Rig rig(4, 512, true);
        rig.engine.setCountVoice(testVoice());
        rig.engine.setSong(make());
        rig.engine.play();
        rig.run(96000);
        double e = 0;
        for (float x : rig.out[2]) e += double(x) * x;
        CHECK(e == 0.0);
    }
    {  // volume da voz e palavra que passa do tempo: a anterior sai sem cortar seco
        Rig rig(4, 512, true);
        CountVoice v = testVoice();
        v.number[0].assign(30000, 0.01f);  // "1" mais longo que um tempo
        rig.engine.setCountVoice(v);
        rig.engine.setSpokenCount(true, 0.5f);
        rig.engine.setSong(make());
        rig.engine.play();
        rig.run(96000);
        const auto& c = rig.out[2];
        CHECK(near(c[100], 0.005f));
        CHECK(near(c[24000 + 1000], 0.01f));  // depois dos 5 ms só o "2"
        float jump = 0;
        for (size_t i = 23990; i < 24300; ++i)
            if (i != 24000) jump = std::max(jump, std::fabs(c[i] - c[i - 1]));  // em 24000 entra o "2"
        CHECK(jump < 0.0002f);                 // o "1" sai em rampa, sem degrau
    }
}

// Medley: compassos vazios com "Contagem falada" falam mesmo com a opção geral desligada;
// meio compasso de anacruse fala os tempos finais ("3, 4").
static void test_spoken_count_medley_and_pickup() {
    auto song = std::make_unique<Song>();
    song->sampleRate = kSr;
    song->bpm = 120;
    song->beatsPerBar = 4;
    song->generateClick = false;
    TempoSeg a{0, 0, 1, 120, 4, false};
    a.count = true;
    TempoSeg b{96000, 4, 2, 120, 4, false};
    song->tempoMap = {a, b};
    song->sections = {{"Pausa 1", 1, 1}, {"A", 2, 2}};
    Stem st;
    st.name = "silencio";
    st.numChannels = 1;
    st.samples.assign(size_t(96000 * 3), 0.0f);
    song->stems.push_back(std::move(st));
    Rig rig(4, 512, true);
    rig.engine.setCountVoice(testVoice());
    rig.engine.setSong(std::move(song));
    rig.engine.play();
    rig.run(96000 * 2);
    const auto& c = rig.out[2];
    for (int k = 0; k < 4; ++k) CHECK(std::fabs(c[size_t(k) * 24000 + 100] - float(k + 1) * 0.01f) < 1e-4f);
    CHECK(std::fabs(c[96000 + 100]) < 1e-6f);

    Song p;
    p.sampleRate = kSr;
    TempoSeg h{0, 0, 1, 120, 2, true};
    h.noAccent = true;
    p.tempoMap = {h, TempoSeg{48000, 2, 2, 120, 4, true}};
    CHECK(p.countNumber(0) == 3 && p.countNumber(1) == 4 && p.countNumber(2) == 1 && p.countNumber(5) == 4);
}

static void setTwo(Engine& e, Transition t) {
    std::vector<std::unique_ptr<Song>> v;
    v.push_back(shortSong(0));
    v.push_back(shortSong(kSong2, 7));
    e.setSetlist(std::move(v), {t});
}

static void test_setlist_stop_cues_next() {
    Rig rig(2);
    setTwo(rig.engine, Transition{TransitionMode::Stop, 0, 0});
    rig.engine.play();
    rig.run(200000);
    CHECK(rig.out[0][191999] == 191999.0f);
    CHECK(rig.out[0][192000] == 0.0f);
    CHECK(!rig.engine.isPlaying());
    CHECK(rig.engine.currentSong() == 1);
    CHECK(rig.engine.positionFrames() == 0);
    rig.engine.play();
    rig.run(10);
    CHECK(rig.out[0][0] == kSong2);
}

static void test_setlist_auto_advance_with_count_in() {
    Rig rig(4, 512, true);  // click na saída 3, banda nas 1-2
    setTwo(rig.engine, Transition{TransitionMode::AutoAdvance, 1.0, 0});
    rig.engine.play();
    rig.run(192000 + 48000 + 100);
    CHECK(rig.out[0][191999] == 191999.0f);
    bool gapSilent = true;
    double clickEnergy = 0;
    for (size_t i = 192000; i < 240000; ++i) {
        gapSilent &= rig.out[0][i] == 0.0f;
        clickEnergy += double(rig.out[2][i]) * rig.out[2][i];
    }
    CHECK(gapSilent);              // banda em silêncio durante a contagem
    CHECK(clickEnergy > 1.0);      // mas o click conta no ponto
    CHECK(rig.out[0][240000] == kSong2);
    CHECK(rig.engine.isPlaying());
    CHECK(rig.engine.currentSong() == 1);
}

static void test_setlist_crossfade() {
    Rig rig(2);
    setTwo(rig.engine, Transition{TransitionMode::Crossfade, 0, 1.0});  // começa em 144000
    rig.engine.play();
    rig.run(168000);
    CHECK(rig.engine.isCrossfading());
    CHECK(rig.engine.currentSong() == 1);
    rig.run(1);  // frame 168000: meio do fade
    const float expected = 0.5f * 168000.0f + 0.5f * (kSong2 + 24000.0f);
    CHECK(std::fabs(rig.out[0][0] - expected) / expected < 0.001f);
    rig.run(48000);
    CHECK(!rig.engine.isCrossfading());
    CHECK(rig.out[0][47999] == kSong2 + 72000.0f);  // só a nova, volume cheio
}

static void test_play_song_fades_out_current() {
    Rig rig(2);
    setTwo(rig.engine, Transition{TransitionMode::Stop, 0, 0});
    rig.engine.playSong(1, 1.0);  // parado: só começa a escolhida
    rig.run(10);
    CHECK(rig.engine.isPlaying());
    CHECK(rig.engine.currentSong() == 1);
    CHECK(rig.out[0][0] == kSong2);
    rig.engine.playSong(0, 1.0);  // tocando a 2: ela sai com fade de 1 s e a 1 começa cheia
    rig.run(24000);
    CHECK(rig.engine.currentSong() == 0);
    CHECK(rig.engine.isCrossfading());
    rig.run(1);  // meio do fade: metade da 2 (no frame 24010) + a 1 inteira (frame 24000)
    const float expected = 0.5f * (kSong2 + 24010.0f) + 24000.0f;
    CHECK(std::fabs(rig.out[0][0] - expected) / expected < 0.001f);
    rig.run(30000);
    CHECK(!rig.engine.isCrossfading());
    CHECK(rig.out[0][29999] == 54000.0f);  // só a nova
    rig.engine.playSong(0, 1.0);  // a própria: nada muda
    rig.run(1);
    CHECK(!rig.engine.isCrossfading());
    CHECK(rig.out[0][0] == 54001.0f);
}

static void test_seek_past_crossfade_point() {
    Rig rig(2);
    setTwo(rig.engine, Transition{TransitionMode::Crossfade, 0, 1.0});
    rig.engine.seek(190000);
    rig.engine.play();
    rig.run(100000);
    CHECK(rig.engine.currentSong() == 1);
    CHECK(rig.engine.isPlaying());
}

static void test_go_to_song_and_steps() {
    Rig rig(2);
    setTwo(rig.engine, Transition{});
    rig.engine.goToSong(1);
    rig.run(10);
    CHECK(rig.engine.currentSong() == 1);
    rig.engine.nextSong();  // já é a última: ignora
    rig.run(10);
    CHECK(rig.engine.currentSong() == 1);
    rig.engine.previousSong();
    rig.engine.play();
    rig.run(10);
    CHECK(rig.engine.currentSong() == 0);
    CHECK(rig.out[0][9] == 9.0f);
    rig.engine.goToSong(1);  // tocando, transição Stop: corta e segue tocando
    rig.run(10);
    CHECK(rig.out[0][0] == kSong2 && rig.engine.isPlaying());
}

static double energy(const std::vector<float>& v, size_t from, size_t to) {
    double e = 0;
    for (size_t i = from; i < to; ++i) e += double(v[i]) * v[i];
    return e;
}

static void test_pad_continuous_between_songs() {
    Rig rig(2);
    setTwo(rig.engine, Transition{});
    rig.engine.setPadEnabled(true);
    rig.run(96000);  // parado: pad soa mesmo assim
    CHECK(energy(rig.out[0], 72000, 96000) > 1.0);
    CHECK(rig.engine.isPadEnabled());
    rig.engine.goToSong(1);  // muda o tom: pad faz fade, sem buraco
    rig.run(96000);
    double minWindow = 1e9;
    for (size_t w = 0; w + 4800 <= 96000; w += 4800) minWindow = std::min(minWindow, energy(rig.out[0], w, w + 4800));
    CHECK(minWindow > 0.05);
    rig.engine.setPadEnabled(false);
    rig.run(48000 * 9);  // saída de 2,5 s + cauda do reverb: depois disso, silêncio total
    CHECK(energy(rig.out[0], 48000 * 8, 48000 * 9) == 0.0);
    // Knobs: valores fora da faixa são limitados.
    rig.engine.setPadParam(PadBrightness, 3.0f);
    CHECK(rig.engine.padParam(PadBrightness) == 1.0f);
    rig.engine.setPadParam(PadAttack, 0.0f);
    CHECK(rig.engine.padParam(PadAttack) == 0.2f);
    rig.engine.setPadParam(PadOctave, -0.7f);
    CHECK(rig.engine.padParam(PadOctave) == -1.0f);
}

static void test_midi_default_map() {
    Rig rig(2);
    setTwo(rig.engine, Transition{});
    MidiController midi(rig.engine);
    const uint8_t pc[] = {0xC0, 1};
    CHECK(midi.handleMessage(pc, 2));
    rig.run(10);
    CHECK(rig.engine.currentSong() == 1);
    const uint8_t prev[] = {0x90, 38, 100};
    midi.handleMessage(prev, 3);
    const uint8_t play[] = {0x90, 36, 100};
    midi.handleMessage(play, 3);
    rig.run(10);
    CHECK(rig.engine.isPlaying() && rig.engine.currentSong() == 0);
    const uint8_t noteOff[] = {0x90, 36, 0};
    CHECK(!midi.handleMessage(noteOff, 3));  // velocidade 0 = soltar
    const uint8_t pedalUp[] = {0xB0, 64, 0};
    CHECK(!midi.handleMessage(pedalUp, 3));
    const uint8_t section2[] = {0x90, 49, 90};
    midi.handleMessage(section2, 3);
    rig.run(96000 + 10);
    CHECK(rig.engine.currentSection() == 1);
    const uint8_t pedalDown[] = {0xB0, 64, 127};
    midi.handleMessage(pedalDown, 3);
    rig.run(10);
    CHECK(!rig.engine.isPlaying());
}

static void test_midi_custom_map() {
    Rig rig(2);
    setTwo(rig.engine, Transition{});
    MidiController midi(rig.engine);
    std::string err;
    CHECK(midi.loadMap("# pedaleira\ncc 80 next\nnote 60 song 1 ch 10\nprogram * song\n", err));
    CHECK(midi.bindings().size() == 3);
    const uint8_t cc[] = {0xB0, 80, 127};
    midi.handleMessage(cc, 3);
    rig.run(10);
    CHECK(rig.engine.currentSong() == 1);
    const uint8_t wrongCh[] = {0x90, 60, 100};  // canal 1, regra pede 10
    CHECK(!midi.handleMessage(wrongCh, 3));
    const uint8_t ch10[] = {0x99, 60, 100};
    CHECK(midi.handleMessage(ch10, 3));
    rig.run(10);
    CHECK(rig.engine.currentSong() == 0);
    CHECK(!midi.loadMap("note 60 voar", err) && err.find("linha 1") != std::string::npos);
    CHECK(midi.bindings().size() == 3);  // mapa anterior mantido
    CHECK(!midi.loadMap("note 200 next", err));
    CHECK(!midi.loadMap("note 60 song", err));
}

// Perfil de interface: tradução porta <-> canal da placa, leitura e gravação.
static const char* kCmediaProfile =
    "nome C-Media 7.1 USB\n"
    "detectar VID_0D8C&PID_0102\n"
    "canais 8\n"
    "exclusivo 1\n"
    "taxa 48000\n"
    "porta 2 1 Porta 1\n"
    "porta 8 7 Porta 2\n"
    "porta 4 3 Porta 3\n"
    "porta 6 5 Porta 4\n"
    "rota banda 0 1 0\n"
    "rota click 1 2 2\n"
    "rota guia 1 3 3\n";

static void test_profile_port_translation() {
    InterfaceProfile p;
    std::string err;
    CHECK(profileFromText(kCmediaProfile, p, err));
    CHECK(p.name == "C-Media 7.1 USB" && p.channels == 8 && p.exclusive && p.sampleRate == 48000);
    CHECK(p.ports.size() == 4);
    const auto c = portChoices(p);
    CHECK(c.size() == 12);  // 4 portas x (estéreo, Esq, Dir), na ordem física
    CHECK(c[0].label == "Porta 1 (estéreo)" && c[0].mode == 0 && c[0].a == 1 && c[0].b == 0);
    CHECK(c[1].label == "Porta 1 Esq" && c[1].mode == 1 && c[1].a == 1);
    CHECK(c[2].label == "Porta 1 Dir" && c[2].a == 0);
    CHECK(c[3].label == "Porta 2 (estéreo)" && c[3].a == 7 && c[3].b == 6);
    CHECK(c[7].label == "Porta 3 Esq" && c[7].a == 3);
    CHECK(c[8].label == "Porta 3 Dir" && c[8].a == 2);
    // rota em canais -> escolha da tela (e de volta)
    CHECK(findPortChoice(c, 1, 2, 2) == 8);   // canal 3 da placa = Porta 3 Dir
    CHECK(findPortChoice(c, 1, 3, 3) == 7);   // canal 4 = Porta 3 Esq
    CHECK(findPortChoice(c, 0, 1, 0) == 0);   // Porta 1 com os lados certos
    CHECK(findPortChoice(c, 0, 0, 1) == -1);  // lados trocados não é uma porta
    CHECK(channelLabel(p, 6) == "Porta 2 Dir" && channelLabel(p, 5) == "Porta 4 Esq");
    // mono
    InterfaceProfile m;
    CHECK(profileFromText("nome Mono\ncanais 2\nporta 1 0 Saída A\nporta 2 0 Saída B\n", m, err));
    const auto cm = portChoices(m);
    CHECK(cm.size() == 2 && cm[1].label == "Saída B" && cm[1].mode == 1 && cm[1].a == 1);
    // erros
    CHECK(!profileFromText("canais 2\n", m, err));                       // sem nome
    CHECK(!profileFromText("nome X\ncanais 2\nporta 3 4 P\n", m, err));  // canal acima da placa
    // detecção
    CHECK(profileMatches(p, "{2}.\\\\?\\usb#vid_0d8c&pid_0102&mi_00#6&316f2383", "Alto-falantes (USB Sound Device)"));
    CHECK(!profileMatches(p, "{2}.\\\\?\\usb#vid_1234&pid_0102", "Alto-falantes"));
    InterfaceProfile byName;
    CHECK(profileFromText("nome N\ndetectar_nome usb sound\ncanais 2\n", byName, err));
    CHECK(profileMatches(byName, "", "Alto-falantes (USB Sound Device)"));
}

static void test_profile_save_and_load() {
    InterfaceProfile p;
    std::string err;
    CHECK(profileFromText(kCmediaProfile, p, err));
    // ida e volta pelo texto
    InterfaceProfile q;
    CHECK(profileFromText(profileToText(p), q, err));
    CHECK(q.name == p.name && q.channels == 8 && q.ports.size() == 4 && q.routes.size() == 3);
    CHECK(q.ports[1].left == 7 && q.ports[1].right == 6 && q.ports[1].label == "Porta 2");
    CHECK(q.routes[0].bus == "banda" && q.routes[0].mode == 0 && q.routes[0].a == 1 && q.routes[0].b == 0);
    // gravar e ler da pasta
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path() / "palco_perfis_teste";
    fs::remove_all(dir, ec);
    const auto file = (dir / fs::u8path(profileFileName(p.name))).u8string();
    CHECK(saveProfile(std::string(file.begin(), file.end()), p, err));
    std::vector<std::string> files;
    const auto du = dir.u8string();
    const auto all = loadProfiles(std::string(du.begin(), du.end()), &files);
    CHECK(all.size() == 1 && files.size() == 1);
    CHECK(!all.empty() && all[0].name == "C-Media 7.1 USB" && all[0].routes.size() == 3);
    CHECK(profileFileName("A/B:C?") == "A_B_C_.txt");
    fs::remove_all(dir, ec);
}

// Caixa "Saídas da …": o que vai em cada saída física <-> rotas do Palco.
static void test_profile_outputs_to_routes() {
    InterfaceProfile p;
    std::string err;
    CHECK(profileFromText(kCmediaProfile, p, err));
    const auto outs = physicalOutputs(p);
    CHECK(outs.size() == 8);
    CHECK(outs[0].label == "Porta 1 Esq" && outs[0].channel == 1 && outs[1].channel == 0 && outs[1].port == 0);
    // rotas atuais do Matheus: Banda e Pad na Porta 1 (estéreo), Click canal 3, Guia canal 4, grupos igual à Banda
    std::vector<BusRoute> r(10, BusRoute{3, 0, 1});
    r[BusBand] = {0, 1, 0};
    r[BusClick] = {1, 2, 2};
    r[BusGuide] = {1, 3, 3};
    r[BusPad] = {0, 1, 0};
    const auto a = assignFromRoutes(outs, r);
    CHECK(a[0] == ((1u << BusBand) | (1u << BusPad)) && a[1] == a[0]);
    CHECK(a[4] == (1u << BusGuide) && a[5] == (1u << BusClick));  // Porta 3 Esq = canal 4, Porta 3 Dir = canal 3
    std::vector<BusRoute> back;
    CHECK(routesFromAssign(outs, a, 10, BusDrums, back, err));
    CHECK(back[BusBand].mode == 0 && back[BusBand].a == 1 && back[BusBand].b == 0);  // volta igual
    CHECK(back[BusClick].mode == 1 && back[BusClick].a == 2);
    CHECK(back[BusGuide].mode == 1 && back[BusGuide].a == 3);
    CHECK(back[BusPad].mode == 0 && back[BusPad].a == 1 && back[BusPad].b == 0);
    CHECK(back[BusDrums].mode == 3 && back[BusVox].mode == 3);  // grupos sem saída: igual à Banda
    // Click em 3 saídas: erro; saída desmarcada = sem sinal
    auto bad = a;
    bad[6] |= 1u << BusClick;
    bad[7] |= 1u << BusClick;
    CHECK(!routesFromAssign(outs, bad, 10, BusDrums, back, err));
    auto off = a;
    off[4] = 0;  // Guia sem saída
    CHECK(routesFromAssign(outs, off, 10, BusDrums, back, err) && back[BusGuide].mode == 2);
    // sem_uso: some das escolhas da tela
    InterfaceProfile u = p;
    u.unused = {6, 7};  // canais 7 e 8 = Porta 2
    const auto cu = portChoices(u);
    for (const auto& c : cu) CHECK(c.label.find("Porta 2") == std::string::npos);
    InterfaceProfile u2;
    CHECK(profileFromText(profileToText(u), u2, err) && u2.unused.size() == 2 && u2.isUnused(7));
}

static void test_catalog_and_name_detection() {
    const auto cat = parseCatalog(defaultCatalogText());
    CHECK(cat.size() == 24);
    const CatalogEntry* x32 = nullptr;
    const CatalogEntry* s4 = nullptr;
    const CatalogEntry* tf = nullptr;
    const CatalogEntry* cm = nullptr;
    for (const auto& e : cat) {
        if (e.profile.name.find("X32") != std::string::npos) x32 = &e;
        if (e.profile.name == "Focusrite Scarlett 4i4") s4 = &e;
        if (e.profile.name == "Yamaha TF") tf = &e;
        if (e.profile.name.find("C-Media") != std::string::npos) cm = &e;
    }
    CHECK(x32 && s4 && tf && cm);
    if (!x32 || !s4 || !tf || !cm) return;
    CHECK(x32->mixer() && x32->profile.channels == 32 && !x32->verified);
    CHECK(physicalOutputs(x32->profile)[4].label == "Canal USB 5");
    CHECK(s4->profile.ports.size() == 2 && s4->profile.ports[1].labelR == "Saída 4");
    CHECK(cm->verified && cm->profile.ports[0].left == 1);
    // detecção pelo nome do Windows
    CHECK(profileMatches(x32->profile, "", "Alto-falantes (X-USB)"));
    CHECK(profileMatches(s4->profile, "", "Speakers (Scarlett 4i4 USB)"));
    CHECK(!profileMatches(s4->profile, "", "Speakers (Scarlett 2i2 USB)"));
    CHECK(profileMatches(tf->profile, "", "Yamaha TF"));             // trecho curto: palavra inteira
    CHECK(!profileMatches(tf->profile, "", "Saída Digital (USB)"));  // não casa no meio de outra palavra
    CHECK(!profileMatches(tf->profile, "", "Alto-falantes (Realtek(R) Audio)"));
    CHECK(profileMatches(cm->profile, "{2}.\\\\?\\usb#vid_0d8c&pid_0102&mi_00", "Alto-falantes (USB Sound Device)"));
}

// Andamento: +10% com o click gerado; a banda (pelo stretcher, com correção de tom) cai na grade nova.
static double tempoAlignment(int pct, int transpose) {
    auto s = std::make_unique<Song>();
    s->sampleRate = kSr;
    s->bpm = 120;
    s->beatsPerBar = 4;
    s->sections = {{"A", 1, 8}};
    Stem st;
    st.name = "batidas";
    st.numChannels = 1;
    st.bus = BusBand;
    const int64_t len = s->barToFrame(9);
    st.samples.assign(size_t(len), 0.0f);
    for (int64_t b = 0; b < 32; ++b)  // 20 ms de 1 kHz no começo de cada tempo (120 bpm)
        for (int i = 0; i < 960; ++i) st.samples[size_t(b * 24000 + i)] = float(0.5 * std::sin(2 * kPiTest * 1000.0 * i / kSr));
    s->stems.push_back(std::move(st));
    s->finalize();
    s->transpose = transpose;
    s->setTempoPct(pct);
    const double fpb = s->framesPerBeat();
    const int64_t grid = s->gridOffset;
    Rig rig(4, 512, true);
    rig.engine.setSong(std::move(s));
    rig.engine.play();
    rig.run(int64_t(fpb * 24));
    double worst = 0;
    for (int k = 2; k < 22; ++k) {  // pico da banda perto de cada tempo do click (a grade nova)
        const int64_t c = grid + std::llround(double(k) * fpb);
        double e = 0, m = 0;  // centro de energia da batida (o stretcher espalha um pouco o ataque)
        for (int64_t f = c - 6000; f < c + 6000; ++f) {
            const double v = double(rig.out[0][size_t(f)]) * rig.out[0][size_t(f)];
            e += v;
            m += v * double(f - c);
        }
        const double center = e > 0 ? m / e - 480.0 : 1e9;  // a batida tem 20 ms: o centro fica 10 ms depois do tempo
        worst = std::max(worst, std::fabs(center) / kSr * 1000.0);
    }
    return worst;  // ms entre a batida da banda e o tempo do click
}

// Frequência de um trecho pelo número de cruzamentos de zero (subindo).
static double freqAt(const std::vector<float>& x, int64_t from, int64_t len) {
    int up = 0;
    int64_t first = -1, last = -1;
    for (int64_t f = from + 1; f < from + len; ++f)
        if (x[size_t(f - 1)] <= 0.0f && x[size_t(f)] > 0.0f) {
            if (first < 0) first = f;
            last = f;
            ++up;
        }
    return up > 1 ? double(up - 1) * kSr / double(last - first) : 0.0;
}

// Guia com um tom por seção (A 300 Hz, B 500, C 700, D 900): fácil de saber o que tocou e em que tom.
static std::unique_ptr<Song> toneGuideSong() {
    auto s = rampSong(16, BusGuide);
    auto& g = s->stems[0].samples;
    for (size_t i = 0; i < g.size(); ++i) {
        const int sec = std::min(3, int(i / 384000));
        const double fq = 300.0 + 200.0 * sec;
        g[i] = float(0.5 * std::sin(2 * kPiTest * fq * double(i) / kSr));
    }
    s->finalize();
    return s;
}

static void test_tempo_change() {
    auto s = toneGuideSong();
    const int64_t len0 = s->lengthFrames;
    s->setTempoPct(10);
    CHECK(std::fabs(s->bpm - 132.0) < 1e-9 && s->tempoPct == 10);
    CHECK(std::llabs(s->lengthFrames - std::llround(double(len0) / 1.1)) <= 2);
    CHECK(std::fabs(s->pitchFix + 12.0 * std::log2(1.1)) < 1e-9);
    const int64_t aEnd = s->sectionEnd(0), cStart = s->sectionStart(2);
    const double fpbar = s->framesPerBar();
    // guia (stretcher próprio): tom original, o aviso de 2 compassos e o pulo na grade nova
    Rig rig(4);
    rig.engine.setSong(std::move(s));
    rig.engine.play();
    rig.run(100000);
    rig.engine.jumpToSection(2, Quantize::SectionEnd);
    rig.run(300000);  // frames 100000..399999
    std::vector<float> g(size_t(400000), 0.0f);
    for (size_t i = 0; i < 300000; ++i) g[100000 + i] = rig.out[3][i];
    const int64_t winStart = aEnd - std::llround(2 * fpbar);
    const double f0 = freqAt(g, winStart - 14000, 9600);       // antes da janela: seção A (300 Hz)
    const double f1 = freqAt(g, aEnd - 14000, 9600);           // na janela: o fim da seção B (500 Hz)
    const double f2 = freqAt(g, aEnd + 6000, 9600);            // depois do pulo: seção C (700 Hz)
    std::printf("  guia com +10%%: %.1f / %.1f / %.1f Hz (esperado 300 / 500 / 700)\n", f0, f1, f2);
    CHECK(std::fabs(f0 / 300.0 - 1.0) < 0.01 && std::fabs(f1 / 500.0 - 1.0) < 0.01 && std::fabs(f2 / 700.0 - 1.0) < 0.01);
    CHECK(rig.engine.currentSection() == 2);
    (void)cStart;
    // banda alinhada com o click: sem ajuste, +10%, −15% e +10% com o tom mudado
    const double t2 = tempoAlignment(0, 2), a0 = tempoAlignment(0, 0), a1 = tempoAlignment(10, 0), a2 = tempoAlignment(-15, 0), a3 = tempoAlignment(10, 2);
    std::printf("  banda x click (centro): só tom +2 %.1f ms, 0%% %.1f ms, +10%% %.1f ms, -15%% %.1f ms, +10%% e +2 st %.1f ms\n", t2, a0, a1, a2, a3);
    CHECK(a0 < 3.0 && a1 < 6.0 && a2 < 6.0 && a3 < 6.0);
}

// Custo de CPU com tom e andamento mudados (banda + click + guia pelos stretchers).
static void test_tempo_cpu_cost() {
    auto s = toneGuideSong();
    Stem band = s->stems[0];
    band.bus = BusBand;
    s->stems.push_back(band);
    Stem clk = s->stems[0];
    clk.bus = BusClick;
    s->stems.push_back(clk);
    s->finalize();
    s->transpose = 2;
    s->setTempoPct(10);
    Rig rig(4, 512, true);
    rig.engine.setSong(std::move(s));
    rig.engine.play();
    const auto t0 = std::chrono::steady_clock::now();
    rig.run(int64_t(kSr * 10));
    const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  CPU com tom +2 e andamento +10%%: %.1f%% de um núcleo\n", sec / 10.0 * 100.0);
    CHECK(sec / 10.0 < 0.5);
}

// ---------- Medley ----------
// Áudio de arquivo em memória (o medley lê pedaços de StemAudio).
static std::shared_ptr<StemAudio> memAudio(const std::vector<float>& mono) {
    auto a = std::make_shared<StemAudio>();
    a->format = StemAudio::Format::Float32;
    a->channels = 1;
    a->frames = int64_t(mono.size());
    a->sampleRate = kSr;
    a->owned = mono;
    a->data = reinterpret_cast<const uint8_t*>(a->owned.data());
    return a;
}

// VS de teste: 4 seções de 4 compassos; banda com um tom por seção, guia com outro tom por seção.
static std::unique_ptr<Song> medleySource(double bpm, int key, double bandHz, double guideHz) {
    auto s = std::make_unique<Song>();
    s->sampleRate = kSr;
    s->bpm = bpm;
    s->beatsPerBar = 4;
    s->key = key;
    s->sections = {{"Intro", 1, 4}, {"Verso", 5, 4}, {"Refrão", 9, 4}, {"Final", 13, 4}};
    const int64_t len = s->barToFrame(17);
    std::vector<float> band(static_cast<size_t>(len)), guide(static_cast<size_t>(len));
    for (int64_t i = 0; i < len; ++i) {
        const int sec = std::max(0, std::min(3, s->sectionAt(i)));
        band[size_t(i)] = float(0.3 * std::sin(2 * kPiTest * bandHz * double(i) / kSr));
        guide[size_t(i)] = float(0.3 * std::sin(2 * kPiTest * (guideHz + 100.0 * sec) * double(i) / kSr));
    }
    Stem b;
    b.name = "banda";
    b.bus = BusBand;
    b.audio = memAudio(band);
    Stem g;
    g.name = "guia";
    g.bus = BusGuide;
    g.audio = memAudio(guide);
    s->stems.push_back(b);
    s->stems.push_back(g);
    s->finalize();
    return s;
}

static void test_medley_two_songs() {
    auto a = medleySource(120, 0, 440, 300);  // C, guia 300/400/500/600
    auto b = medleySource(100, 2, 660, 800);  // D, guia 800/900/1000/1100
    Medley m;
    m.name = "Teste";
    m.segments.push_back({"A", 1, "", 0, 0, 0, 1, 0});  // Verso de A
    m.segments.push_back({"B", 2, "", 0, 0, 0, 1, 0});  // Refrão de B (corte no compasso)
    // arquivo: ida e volta
    Medley back;
    std::string err;
    CHECK(medleyFromText(medleyToText(m), back, err));
    CHECK(back.segments.size() == 2 && back.segments[1].section == 2 && back.segments[1].source == "B" && back.name == "Teste");
    auto med = buildMedleySong(m, {a.get(), b.get()}, err);
    CHECK(med != nullptr);
    if (!med) return;
    const int64_t join = med->sectionStart(1);
    CHECK(med->sections.size() == 2 && med->sections[1].startBar == 5);
    CHECK(join == std::llround(4 * 4 * kSr * 60.0 / 120.0));                  // 4 compassos de A (120 bpm)
    CHECK(med->sectionEnd(1) - join == std::llround(4 * 4 * kSr * 60.0 / 100.0));  // 4 compassos de B (100 bpm)
    // click gerado: tempos de A antes da emenda, de B depois
    CHECK(med->beatToFrame(4) == std::llround(4 * kSr * 60.0 / 120.0));
    CHECK(med->beatToFrame(17) == join + std::llround(kSr * 60.0 / 100.0));
    Rig rig(4, 512, true);
    const int64_t total = med->sectionEnd(1);
    rig.engine.setSong(std::move(med));
    rig.engine.play();
    std::vector<int> keys;
    std::vector<float> click, band, guide;
    for (int64_t done = 0; done < total; done += 4800) {
        rig.run(4800);
        keys.push_back(rig.engine.padKeyNow());
        click.insert(click.end(), rig.out[2].begin(), rig.out[2].end());
        band.insert(band.end(), rig.out[0].begin(), rig.out[0].end());
        guide.insert(guide.end(), rig.out[3].begin(), rig.out[3].end());
    }
    // pad: tom de A (C=0) no 1º trecho e de B (D=2) no 2º
    CHECK(keys[2] == 0 && keys.back() == 2);
    // click: começo de cada tempo com som, na grade de cada trecho
    auto clickAt = [&](int64_t f) { return std::fabs(click[size_t(f + 100)]) > 0.05f; };
    CHECK(clickAt(std::llround(3 * kSr * 60.0 / 120.0)) && clickAt(join) && clickAt(join + std::llround(2 * kSr * 60.0 / 100.0)));
    // emenda no compasso, sem estalo: o maior salto entre amostras perto da emenda fica pequeno
    float jumpMax = 0;
    for (int64_t f = join - 2000; f < join + 2000; ++f) jumpMax = std::max(jumpMax, std::fabs(band[size_t(f + 1)] - band[size_t(f)]));
    std::printf("  medley: maior salto na emenda %.3f (tom puro de 660 Hz a 0,3: até ~0,026 por amostra)\n", jumpMax);
    CHECK(jumpMax < 0.06f);
    CHECK(std::fabs(freqAt(band, join + 4800, 9600) / 660.0 - 1.0) < 0.01);  // depois da emenda: a banda de B
    CHECK(std::fabs(freqAt(band, join - 14400, 9600) / 440.0 - 1.0) < 0.01);
    // guia: nos 2 compassos antes da emenda, o aviso do VS B (o fim do Verso de B: 900 Hz); depois, o Refrão de B (1000 Hz)
    const double gPre = freqAt(guide, join - 9600 - 2000, 9600), gIn = freqAt(guide, 40000, 9600), gPost = freqAt(guide, join + 4800, 9600);
    std::printf("  medley: guia %.0f Hz (Verso de A), %.0f Hz (aviso de B), %.0f Hz (Refrão de B)\n", gIn, gPre, gPost);
    CHECK(std::fabs(gIn / 400.0 - 1.0) < 0.02 && std::fabs(gPre / 900.0 - 1.0) < 0.02 && std::fabs(gPost / 1000.0 - 1.0) < 0.02);
}

static void test_medley_transpose_tempo_and_crossfade() {
    auto a = medleySource(120, 0, 440, 300);
    auto b = medleySource(100, 2, 660, 800);
    Medley m;
    m.segments.push_back({"A", 1, "", 0, 0, 0, 1, 0});
    MedleySegment s2{"B", 2, "Refrão B", 2, 10, 1, 2, 0};  // +2 semitons, +10%, crossfade de 2 compassos
    m.segments.push_back(s2);
    std::string err;
    auto med = buildMedleySong(m, {a.get(), b.get()}, err);
    CHECK(med != nullptr);
    if (!med) return;
    CHECK(med->sections[1].name == "Refrão B");
    CHECK(std::fabs(med->tempoMap[1].bpm - 110.0) < 1e-9);
    CHECK(med->pitchMapActive && std::fabs(med->pitchMap[1].semis - (2.0 - 12.0 * std::log2(1.1))) < 1e-9);
    CHECK(med->pitchMap[1].key == 4);  // D + 2 = E
    // crossfade: a banda de B começa 2 compassos antes da emenda
    const auto& lane = med->stems[0].pieces;
    CHECK(lane.size() == 2 && lane[1].dst < med->sectionStart(1) && lane[0].fadeOut > 1000);
    const int64_t join = med->sectionStart(1);
    Rig rig(4, 512, true);
    rig.engine.setSong(std::move(med));
    rig.engine.play();
    rig.run(join + 48000);
    // depois da emenda: banda de B com +2 semitons (660 Hz * 2^(2/12) = 740,8 Hz), no andamento +10% sem mudar o tom
    std::vector<float> band(rig.out[0].begin(), rig.out[0].end());
    const double fb = freqAt(band, join + 19200, 9600);
    std::printf("  medley: trecho +2 st e +10%%: %.1f Hz (esperado 740,8)\n", fb);
    CHECK(std::fabs(fb / 740.8 - 1.0) < 0.015);
}

// Medley: 1 compasso vazio entre 120 e 100 BPM (andamento do trecho seguinte) e meio compasso (anacruse).
static void test_medley_rest_and_pickup() {
    auto a = medleySource(120, 0, 440, 300);
    auto b = medleySource(100, 2, 660, 800);
    // 1) compassos vazios: A (Verso) + 1 compasso vazio + B (Refrão)
    Medley m;
    m.segments.push_back({"A", 1, "", 0, 0, 0, 1, 0});
    MedleySegment rest;
    rest.rest = true;
    rest.restBars = 1;
    m.segments.push_back(rest);
    m.segments.push_back({"B", 2, "", 0, 0, 0, 1, 0});
    Medley back;
    std::string err;
    CHECK(medleyFromText(medleyToText(m), back, err) && back.segments.size() == 3 && back.segments[1].rest && back.segments[1].restBars == 1);
    auto med = buildMedleySong(m, {a.get(), nullptr, b.get()}, err);
    CHECK(med != nullptr);
    if (!med) return;
    const int64_t aEnd = std::llround(16 * kSr * 60.0 / 120.0), bar100 = std::llround(4 * kSr * 60.0 / 100.0);
    CHECK(med->sections.size() == 3 && med->sections[1].name == "Pausa 1");
    CHECK(med->sectionStart(1) == aEnd && med->sectionStart(2) == aEnd + bar100);  // B entra no tempo 1 seguinte
    CHECK(med->beatToFrame(17) == aEnd + std::llround(kSr * 60.0 / 100.0));       // o click da pausa já no andamento de B
    Rig rig(4, 512, true);
    const int64_t total = med->sectionStart(2) + 48000;
    rig.engine.setSong(std::move(med));
    rig.engine.play();
    std::vector<float> click, band, guide;
    for (int64_t done = 0; done < total; done += 4800) {
        rig.run(4800);
        click.insert(click.end(), rig.out[2].begin(), rig.out[2].end());
        band.insert(band.end(), rig.out[0].begin(), rig.out[0].end());
        guide.insert(guide.end(), rig.out[3].begin(), rig.out[3].end());
    }
    auto loud = [&](const std::vector<float>& x, int64_t f, int64_t len) {
        float pk = 0;
        for (int64_t i = f; i < f + len; ++i) pk = std::max(pk, std::fabs(x[size_t(i)]));
        return pk;
    };
    // click nos tempos da pausa (100 BPM) e silêncio entre eles
    CHECK(loud(click, aEnd, 400) > 0.05f && loud(click, aEnd + 28800, 400) > 0.05f && loud(click, aEnd + 6000, 6000) < 0.01f);
    // banda em silêncio na pausa (fora das emendas de 5 ms); B entra no tempo 1
    CHECK(loud(band, aEnd + 600, bar100 - 1200) < 0.01f && loud(band, aEnd + bar100 + 600, 4800) > 0.1f);
    // guia: no fim da pausa, o aviso do VS B (fim do Verso de B: 900 Hz)
    const double g = freqAt(guide, aEnd + bar100 - 14000, 9600);
    std::printf("  medley com pausa: guia no fim da pausa %.0f Hz (esperado 900)\n", g);
    CHECK(std::fabs(g / 900.0 - 1.0) < 0.02);

    // 2) meio compasso antes da seção que entra: os tempos 3 e 4 sem acento, a seção no 1 com acento
    Medley h;
    h.segments.push_back({"A", 1, "", 0, 0, 0, 1, 0});
    h.segments.push_back({"B", 2, "", 0, 0, 0, 1, -1});
    CHECK(medleyFromText(medleyToText(h), back, err) && back.segments[1].gapBars == -1);
    auto hm = buildMedleySong(h, {a.get(), b.get()}, err);
    CHECK(hm != nullptr);
    if (!hm) return;
    const int64_t beat100 = std::llround(kSr * 60.0 / 100.0);
    CHECK(hm->sectionStart(1) == aEnd && hm->sectionStart(2) == aEnd + 2 * beat100);
    Rig r2(4, 512, true);
    r2.engine.setSong(std::move(hm));
    r2.engine.play();
    std::vector<float> c2;
    for (int64_t done = 0; done < aEnd + 3 * beat100 + 9600; done += 4800) {
        r2.run(4800);
        c2.insert(c2.end(), r2.out[2].begin(), r2.out[2].end());
    }
    const double f3 = freqAt(c2, aEnd + 10, 470), f4 = freqAt(c2, aEnd + beat100 + 10, 470), f1 = freqAt(c2, aEnd + 2 * beat100 + 10, 470);
    std::printf("  meio compasso: tempos 3 e 4 %.0f / %.0f Hz (sem acento: 1000), tempo 1 da seção %.0f Hz (acento: 1600)\n", f3, f4, f1);
    CHECK(std::fabs(f3 - 1000) < 80 && std::fabs(f4 - 1000) < 80 && std::fabs(f1 - 1600) < 120);
}

// Ponte da 2ª interface: relógios diferentes por 10 minutos simulados.
static void runLink(double secClock, int& under, int& over, double& minFill, double& maxFill, double& lastRatio, bool& smooth) {
    DeviceLink link;
    const int target = 480 + 512 + 256;
    link.init(2, target, 48000);
    const int p1 = 480, p2 = 512;                   // blocos das duas placas
    const double dt1 = p1 / 48000.0, dt2 = p2 / (48000.0 * secClock);
    std::vector<float> in(size_t(p1) * 4), out(size_t(p2) * 2);
    double t1 = 0, t2 = 0;
    int64_t n = 0;
    float prev = 0;
    double maxStep = 0, ratioSum = 0;
    int ratioN = 0;
    minFill = 1e9;
    maxFill = 0;
    while (t2 < 600.0) {
        if (t1 <= t2) {  // principal: 4 canais, os 2 últimos vão para a secundária (seno lento)
            for (int i = 0; i < p1; ++i, ++n) {
                const float s = float(std::sin(2 * kPiTest * 440.0 * double(n) / 48000.0));
                in[size_t(i) * 4 + 2] = s;
                in[size_t(i) * 4 + 3] = -s;
            }
            link.push(in.data(), p1, 4, 2);
            t1 += dt1;
        } else {
            link.pull(out.data(), p2);
            for (int i = 0; i < p2; ++i) {
                if (t2 > 5.0) maxStep = std::max(maxStep, double(std::fabs(out[size_t(i) * 2] - prev)));
                prev = out[size_t(i) * 2];
            }
            if (t2 > 540.0) {  // último minuto: razão média
                ratioSum += link.ratio();
                ++ratioN;
            }
            if (t2 > 60.0) {  // depois de assentar
                minFill = std::min(minFill, link.fillAverage());
                maxFill = std::max(maxFill, link.fillAverage());
            }
            t2 += dt2;
        }
    }
    under = link.underruns();
    over = link.overruns();
    lastRatio = ratioN ? ratioSum / ratioN : link.ratio();
    smooth = maxStep < 0.08;  // 440 Hz: passo máximo ~0,058 por amostra; um estalo passaria disso
}

static void test_device_link_same_blocks() {  // as duas placas com blocos de 960 (20 ms), alvo ajustado depois do init
    DeviceLink l;
    l.init(2, 1024, 24000);
    l.setTarget(2176);
    std::vector<float> in(size_t(960) * 10, 0.1f), out(size_t(960) * 2);
    for (int k = 0; k < 3000; ++k) {
        l.push(in.data(), 960, 10, 8);
        l.pull(out.data(), 960);
    }
    std::printf("  blocos 960: fifo %d, média %.0f, razão %.6f, faltas %d\n", l.fill(), l.fillAverage(), l.ratio(), l.underruns());
    CHECK(l.underruns() == 0);
}

static void test_device_link_drift() {
    for (double clk : {1.0001, 0.9999}) {
        int under = 0, over = 0;
        double mn = 0, mx = 0, ratio = 0;
        bool smooth = false;
        runLink(clk, under, over, mn, mx, ratio, smooth);
        CHECK(under == 0 && over == 0);
        CHECK(mn > 1248 * 0.8 && mx < 1248 * 1.2);           // FIFO estável perto do alvo
        CHECK(std::fabs(ratio - 1.0 / clk) < 0.00005);       // a razão achou a deriva
        CHECK(smooth);
        std::printf("  relógio %.4f: FIFO %.0f..%.0f (alvo 1248), razão %.6f\n", clk, mn, mx, ratio);
    }
}

// Duas interfaces: portas com o nome de cada uma e rotas para qualquer uma delas.
static void test_two_devices_mapping() {
    InterfaceProfile cm;
    std::string err;
    CHECK(profileFromText(kCmediaProfile, cm, err));
    CHECK(shortDeviceName("Alto-falantes (Realtek(R) Audio)") == "Realtek");
    CHECK(shortDeviceName("C-Media 7.1 USB") == "C-Media");
    const auto combo = combineProfiles(&cm, 8, "C-Media", nullptr, 2, "Realtek");
    CHECK(combo.channels == 10 && combo.ports.size() == 5);
    const auto outs = physicalOutputs(combo);
    CHECK(outs.size() == 10);
    CHECK(outs[0].label == "C-Media · Porta 1 Esq" && outs[0].channel == 1);
    CHECK(outs[8].label == "Realtek · Saída 1" && outs[8].channel == 8 && outs[9].channel == 9);
    // Banda na C-Media (Porta 1), Click na Realtek (Saída 1), Guia na Realtek (Saída 2)
    std::vector<uint32_t> a(outs.size(), 0);
    a[0] = a[1] = 1u << BusBand;
    a[8] = 1u << BusClick;
    a[9] = 1u << BusGuide;
    std::vector<BusRoute> r;
    CHECK(routesFromAssign(outs, a, 10, BusDrums, r, err));
    CHECK(r[BusBand].mode == 0 && r[BusBand].a == 1 && r[BusBand].b == 0);
    CHECK(r[BusClick].mode == 1 && r[BusClick].a == 8);
    CHECK(r[BusGuide].mode == 1 && r[BusGuide].a == 9);
    const auto ch = portChoices(combo);
    CHECK(findPortChoice(ch, 1, 8, 8) >= 0 && ch[size_t(findPortChoice(ch, 1, 8, 8))].label == "Realtek · Saída 1");
    // motor com 10 saídas: o click vai só para o canal 8 (o da secundária)
    Rig rig(10, 512, true);
    auto song = rampSong();
    for (auto& v : song->stems[0].samples) v = 0.25f;  // banda constante
    rig.engine.setSong(std::move(song));
    rig.engine.routeMono(BusClick, 8);
    rig.engine.routeStereo(BusBand, 1, 0);
    rig.engine.play();
    rig.run(96000);
    bool bandClean = true, clickOn8 = false, othersSilent = true;
    for (size_t i = 0; i < 96000; ++i) {
        if (std::fabs(rig.out[0][i] - 0.25f) > 1e-6f || std::fabs(rig.out[1][i] - 0.25f) > 1e-6f) bandClean = false;
        if (std::fabs(rig.out[8][i]) > 0.05f) clickOn8 = true;
        for (int c = 2; c < 8; ++c)
            if (rig.out[size_t(c)][i] != 0.0f) othersSilent = false;
    }
    CHECK(bandClean && clickOn8 && othersSilent);  // click só na secundária; banda limpa na principal
    std::vector<float> buf(size_t(512) * 10, 0.1f);
    // a secundária desconectada (ninguém lê a ponte): a principal continua escrevendo sem travar
    DeviceLink link;
    link.init(2, 1248, 24000);
    for (int k = 0; k < 2000; ++k) link.push(buf.data(), 512, 10, 8);
    CHECK(link.overruns() > 0 && link.fill() <= 24000);
    link.reset();  // voltou: recomeça no alvo
    std::vector<float> o(size_t(256) * 2);
    link.pull(o.data(), 256);
    CHECK(link.underruns() == 0);
}

int main() {
    const std::pair<const char*, std::function<void()>> tests[] = {
        {"roteamento: click nunca vai para o PA", test_routing_click_never_reaches_foh},
        {"click nos tempos com acento", test_click_on_beats_with_accent},
        {"click livre: 120 BPM, acento, para no Play", test_free_click},
        {"música só de click: 100 BPM, acento, fim e tempo ao vivo", test_click_only_song},
        {"rotas trocadas em outra thread com o áudio rodando", test_route_changes_while_processing},
        {"salto quantizado no próximo compasso", test_jump_next_bar_lands_on_bar_line},
        {"salto no fim da seção e imediato", test_jump_at_section_end_and_immediate},
        {"guia avisa a seção escolhida", test_guide_announces_jump_target},
        {"guia avisa a volta do loop", test_guide_announces_loop_restart},
        {"guia normal quando o destino é a seguinte", test_guide_unchanged_when_target_is_next},
        {"mudar o tom: oitava acima, mesmo andamento, pulo", test_transpose_octave_keeps_tempo},
        {"mudar o tom: alinhado com a grade", test_transpose_aligned_with_grid},
        {"fade só da música; click e guia seguem", test_fade_only_music_click_and_guide_continue},
        {"tom do pad à mão ou seguindo a música", test_pad_key_override},
        {"saída por grupo sem vazamento", test_group_routing_no_leak},
        {"arranjo: reordenar, duplicar e excluir", test_arrangement_order_dup_delete},
        {"arranjo: guia anuncia o próximo item", test_arrangement_guide_announces_next_item},
        {"arranjo: tom mudado alinhado nos pulos", test_arrangement_transpose_aligned},
        {"cancelar o pulo: segue linear", test_cancel_jump_plays_linear},
        {"parar volta ao início; parado, posiciona", test_stop_returns_to_start_and_seek_while_stopped},
        {"cancelar dentro do aviso da guia: sem estalo", test_cancel_inside_guide_preroll_is_smooth},
        {"fim da última música volta ao início", test_end_of_last_song_returns_to_start},
        {"placa com menos canais: click não vaza", test_device_with_fewer_channels_never_leaks_click},
        {"grupo segue a Banda por padrão", test_group_follows_band_by_default},
        {"tom mudado alinhado com 2 destinos", test_transpose_aligned_two_destinations},
        {"fade nos grupos, não no click e na guia", test_fade_hits_groups_not_click_guide},
        {"loop de seção", test_loop_section},
        {"parar no fim da seção", test_stop_at_section_end},
        {"tamanho de buffer não altera o áudio", test_block_size_does_not_change_output},
        {"mute e volume com rampa", test_mute_and_bus_gain_are_smooth},
        {"modo estéreo dividido", test_split_stereo_mode},
        {"medidores de nível", test_meters},
        {"troca de música e coleta de lixo", test_song_swap_and_garbage},
        {"comandos vindos de outra thread", test_commands_from_another_thread},
        {"setlist: parar e preparar a próxima", test_setlist_stop_cues_next},
        {"setlist: automático com contagem", test_setlist_auto_advance_with_count_in},
        {"setlist: crossfade", test_setlist_crossfade},
        {"setlist: avançar além do ponto de crossfade", test_seek_past_crossfade_point},
        {"setlist: tocar outra música com fade da atual", test_play_song_fades_out_current},
        {"setlist: ir para música, próxima e anterior", test_go_to_song_and_steps},
        {"pad contínuo entre músicas", test_pad_continuous_between_songs},
        {"MIDI: mapa padrão", test_midi_default_map},
        {"MIDI: mapa personalizado", test_midi_custom_map},
        {"perfil de interface: porta <-> canal", test_profile_port_translation},
        {"perfil de interface: gravar e ler", test_profile_save_and_load},
        {"perfil: saídas físicas <-> rotas", test_profile_outputs_to_routes},
        {"catálogo e detecção pelo nome", test_catalog_and_name_detection},
        {"andamento ±20%: grade, guia e tom", test_tempo_change},
        {"andamento: custo de CPU", test_tempo_cpu_cost},
        {"medley: 2 músicas, click, emenda, guia e pad", test_medley_two_songs},
        {"medley: tom, andamento e crossfade por trecho", test_medley_transpose_tempo_and_crossfade},
        {"medley: compassos vazios e meio compasso", test_medley_rest_and_pickup},
        {"contagem falada: 1, 2, 3, 4 na contagem, volume, nunca no PA", test_spoken_count},
        {"contagem falada: medley e meio compasso", test_spoken_count_medley_and_pickup},
        {"2ª interface: blocos iguais", test_device_link_same_blocks},
        {"2ª interface: deriva de relógio por 10 min", test_device_link_drift},
        {"duas interfaces: portas e rotas", test_two_devices_mapping},
    };
    for (auto& [name, fn] : tests) {
        const int before = g_failures;
        fn();
        std::printf("%s %s\n", g_failures == before ? "ok    " : "FALHOU", name);
    }
    std::printf("\n%s (%d falha(s))\n", g_failures ? "FALHOU" : "TODOS OS TESTES PASSARAM", g_failures);
    return g_failures ? 1 : 0;
}
