// Testes do motor sem placa de som. Rodar com: ctest --output-on-failure
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "palco/Engine.h"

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
    rig.run(300000);
    CHECK(rig.out[0][283999] == float(383999));
    CHECK(rig.out[0][284000] == float(1152000));
    rig.engine.jumpToSection(0, Quantize::Immediate);
    rig.run(10);
    CHECK(rig.out[0][0] == 0.0f);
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
    CHECK(rig.engine.positionFrames() == 384000);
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

int main() {
    const std::pair<const char*, std::function<void()>> tests[] = {
        {"roteamento: click nunca vai para o PA", test_routing_click_never_reaches_foh},
        {"click nos tempos com acento", test_click_on_beats_with_accent},
        {"salto quantizado no próximo compasso", test_jump_next_bar_lands_on_bar_line},
        {"salto no fim da seção e imediato", test_jump_at_section_end_and_immediate},
        {"loop de seção", test_loop_section},
        {"parar no fim da seção", test_stop_at_section_end},
        {"tamanho de buffer não altera o áudio", test_block_size_does_not_change_output},
        {"mute e volume com rampa", test_mute_and_bus_gain_are_smooth},
        {"modo estéreo dividido", test_split_stereo_mode},
        {"troca de música e coleta de lixo", test_song_swap_and_garbage},
        {"comandos vindos de outra thread", test_commands_from_another_thread},
    };
    for (auto& [name, fn] : tests) {
        const int before = g_failures;
        fn();
        std::printf("%s %s\n", g_failures == before ? "ok    " : "FALHOU", name);
    }
    std::printf("\n%s (%d falha(s))\n", g_failures ? "FALHOU" : "TODOS OS TESTES PASSARAM", g_failures);
    return g_failures ? 1 : 0;
}
