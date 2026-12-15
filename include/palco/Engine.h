#pragma once
// Motor de playback ao vivo: setlist com transições, mixer de stems,
// barramentos, matriz de roteamento multicanal, click, pad contínuo,
// saltos de seção quantizados e loop.
//
// Regras de thread:
//  - Métodos de controle (play, jumpToSection, setRoute, ...) podem ser
//    chamados de qualquer thread que não seja a de áudio (interface, MIDI).
//    Eles só empurram comandos numa fila.
//  - process()/processInterleaved() são chamados pela thread de áudio e não
//    alocam memória, não usam mutex e não fazem I/O.
//  - collectGarbage() libera setlists antigas; chame da thread de interface.
#include <atomic>
#include <climits>
#include <cstdint>
#include <memory>

#include "palco/CountVoice.h"
#include "palco/PadSynth.h"
#include <mutex>
#include <vector>

#include "palco/Song.h"
#include "palco/SpscQueue.h"

namespace palco {

enum class Quantize { Immediate, NextBeat, NextBar, SectionEnd };

struct EngineConfig {
    double sampleRate = 48000.0;
    int numOutputs = 2;
    int maxBlockSize = 1024;
    // Com 2 saídas: click e guia no canal esquerdo (ponto), banda e pad em mono
    // no direito (PA). É o truque clássico para interfaces/aparelhos estéreo.
    bool splitStereo = false;
};

class Engine {
public:
    explicit Engine(const EngineConfig& config);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // ---- Controle (retornam false se a fila estiver cheia) ----
    // transitions[i] diz como a música i passa para a i+1 (pode ser menor que songs).
    bool setSetlist(std::vector<std::unique_ptr<Song>> songs, std::vector<Transition> transitions = {});
    bool setSong(std::unique_ptr<Song> song);  // setlist de uma música só
    bool play();
    bool pause();   // para e volta ao início da música (não existe pausa que guarde a posição)
    bool seek(int64_t frame);
    // Com arranjo (Song::order): vai para `frame` dentro do item `item` do arranjo (-1 = a
    // contagem antes do primeiro item). Sem arranjo é igual a seek().
    bool seekItem(int item, int64_t frame);
    bool goToSong(int index);    // parado: prepara a música; tocando: troca usando a transição da atual
    // Toca a música `index` do início. Parado: só começa. Tocando outra: a atual sai com fade
    // (fadeSeconds) e a nova começa já, cheia. Tocando a própria: nada muda.
    bool playSong(int index, double fadeSeconds);
    bool nextSong();
    bool previousSong();
    // Com arranjo ativo (Song::order), o índice é o do ITEM do arranjo; sem arranjo, o da seção.
    bool jumpToSection(int sectionIndex, Quantize q);
    bool cancelJump();  // desfaz um pulo agendado que ainda não aconteceu
    bool setLoopSection(bool enabled);       // repete a seção atual até desligar
    bool setStopAtSectionEnd(bool enabled);  // para no fim da seção atual
    bool setPadEnabled(bool enabled);        // pad contínuo no tom da música atual
    // Tom do pad do Palco para a música atual: 0..11 escolhe à mão; -1 volta a seguir a música
    // (tom + transposição). Troca com fade cruzado. Fica guardado na música (Song::padKey).
    bool setPadKey(int key);
    // Toca a música atual em outro tom (-12..12 semitons), sem mudar o andamento.
    // Muda a banda e os pads do VS; click e guia ficam como estão; o pad do Palco
    // acompanha o tom novo. Fica guardado na música (Song::transpose).
    bool setTranspose(int semitones);
    // Muda o andamento da música atual na hora (música só de click): continua no mesmo compasso e tempo.
    bool setSongTempo(double bpm);
    // Fade só da música (banda e pads do VS). Click e guia continuam, o transporte
    // segue andando e o pad do Palco não entra. `seconds` é o tempo do fade inteiro
    // (de cheio a mudo ou o contrário); chamado no meio de um fade, inverte dali.
    // fadeIn: parado, começa a tocar com a música em silêncio e sobe; tocando, sobe até cheio.
    // fadeOut: desce até o silêncio e a música continua tocando por baixo, sem som.
    bool fadeIn(double seconds);
    bool fadeOut(double seconds);
    // Click livre (metrônomo, sem música): sai pelo barramento do Click, com o mesmo som do click.
    // bpm 40..240; beatsPerBar 2/3/4/6; compound = 6/8 (acento no 1 e no 4); accent = tempo 1 mais agudo.
    // Ligar começa na hora, no tempo 1. Com a música tocando não liga; se a música começar, ele para.
    bool setFreeClick(bool on, double bpm, int beatsPerBar, bool compound, bool accent);
    // Contagem falada ("1, 2, 3, 4"): em cada tempo da contagem o motor fala o número do tempo
    // no compasso, junto com o click, no barramento do Click (nunca no PA). Contagem = antes da
    // 1ª seção, as seções "Contagem..." e o intervalo antes de uma música que segue sozinha
    // (posição negativa). Trechos de medley com contagem falada própria (TempoSeg::count) falam
    // mesmo com a opção desligada. gain: volume da voz em relação ao click (1 = igual).
    bool setSpokenCount(bool on, float gain = 1.0f);
    // As vozes dos números (copiadas; a antiga é liberada em collectGarbage()).
    bool setCountVoice(const CountVoice& voice);
    // Knobs do pad (qualquer thread; vale no próximo bloco). Ver PadSynth.h.
    void setPadParam(int param, float value);
    float padParam(int param) const;
    bool setStemGain(int stem, float gain);
    bool setStemMute(int stem, bool muted);
    bool setBusGain(int bus, float gain);
    bool setRoute(int bus, int busChannel, int output, float gain);
    bool clearRoutes(int bus);
    bool routeStereo(int bus, int outLeft, int outRight);  // L->outLeft, R->outRight
    bool routeMono(int bus, int out);                      // (L+R)/2 -> out
    void collectGarbage();

    // ---- Estado (qualquer thread) ----
    int64_t positionFrames() const { return position_.load(std::memory_order_relaxed); }
    bool isPlaying() const { return playingPub_.load(std::memory_order_relaxed); }
    int currentSection() const { return sectionPub_.load(std::memory_order_relaxed); }
    int pendingSection() const { return pendingPub_.load(std::memory_order_relaxed); }  // -1 se nenhum pulo agendado
    int currentSong() const { return songPub_.load(std::memory_order_relaxed); }
    // Item do arranjo que está tocando (-1 = contagem/antes do 1º item, ou sem arranjo).
    int currentItem() const { return itemPub_.load(std::memory_order_relaxed); }
    int pendingItem() const { return pendingItemPub_.load(std::memory_order_relaxed); }
    bool isLoopEnabled() const { return loopPub_.load(std::memory_order_relaxed); }
    bool isStopAtSectionEnd() const { return stopAtEndPub_.load(std::memory_order_relaxed); }
    bool isPadEnabled() const { return padPub_.load(std::memory_order_relaxed); }
    bool isFreeClickOn() const { return freeOnPub_.load(std::memory_order_relaxed); }
    int freeClickBeat() const { return freeBeatPub_.load(std::memory_order_relaxed); }  // tempo do compasso que soou por último
    bool isSpokenCountOn() const { return countOnPub_.load(std::memory_order_relaxed); }
    int spokenNumber() const { return countNumPub_.load(std::memory_order_relaxed); }  // último número falado (0 = nenhum ainda)
    int padKeyNow() const { return padKeyPub_.load(std::memory_order_relaxed); }  // tom em que o pad está (0..11)
    bool isCrossfading() const { return xfadePub_.load(std::memory_order_relaxed); }
    int transpose() const { return transposePub_.load(std::memory_order_relaxed); }  // da música atual
    int fadeState() const { return fadePub_.load(std::memory_order_relaxed); }       // 1 subindo, -1 descendo, 0 nada
    float fadeLevel() const { return fadeLevelPub_.load(std::memory_order_relaxed); }  // 0 = música sem som, 1 = cheia
    const EngineConfig& config() const { return config_; }

    // ---- Medidores (thread da interface) ----
    // Pico (valor absoluto, 1.0 = 0 dBFS) desde a última leitura; ler zera.
    // Faixas: da música atual, depois do volume/mudo. Barramentos: depois do
    // volume do barramento. Saídas: o que vai para a placa.
    static constexpr int kMaxMeteredStems = 128;
    // As versões "Peaks" dão o canal esquerdo e o direito separados (medidor estéreo).
    void takeStemPeaks(int stem, float& l, float& r) {
        const bool ok = stem >= 0 && stem < kMaxMeteredStems;
        l = ok ? stemPeak_[stem].exchange(0.0f, std::memory_order_relaxed) : 0.0f;
        r = ok ? stemPeakR_[stem].exchange(0.0f, std::memory_order_relaxed) : 0.0f;
    }
    void takeBusPeaks(int b, float& l, float& r) {
        const bool ok = b >= 0 && b < kNumBuses;
        l = ok ? busPeak_[b].exchange(0.0f, std::memory_order_relaxed) : 0.0f;
        r = ok ? busPeakR_[b].exchange(0.0f, std::memory_order_relaxed) : 0.0f;
    }
    float takeStemPeak(int stem) {
        float l, r;
        takeStemPeaks(stem, l, r);
        return l > r ? l : r;
    }
    float takeBusPeak(int b) {
        float l, r;
        takeBusPeaks(b, l, r);
        return l > r ? l : r;
    }
    float takeOutputPeak(int o) { return o >= 0 && o < config_.numOutputs ? outPeak_[o].exchange(0.0f, std::memory_order_relaxed) : 0.0f; }

    // ---- Thread de áudio ----
    void process(float* const* outputs, int numFrames);       // canais separados
    void processInterleaved(float* output, int numFrames);    // intercalado

    // Passa `frames` quadros intercalados de srcCh canais (saídas do Palco) para os dstCh
    // canais que a placa realmente abriu: a saída i vai para o canal i. Saídas que a placa
    // não tem ficam MUDAS (nunca são misturadas nos canais que existem, para o click e a
    // guia não vazarem para o PA); canais da placa sem saída do Palco recebem silêncio.
    static void mapToDevice(const float* src, int srcCh, float* dst, int dstCh, int frames) {
        const int keep = srcCh < dstCh ? srcCh : dstCh;
        for (int i = 0; i < frames; ++i) {
            const float* s = src + size_t(i) * size_t(srcCh);
            float* d = dst + size_t(i) * size_t(dstCh);
            for (int c = 0; c < keep; ++c) d[c] = s[c];
            for (int c = keep; c < dstCh; ++c) d[c] = 0.0f;
        }
    }

private:
    struct Setlist {
        std::vector<std::unique_ptr<Song>> songs;
        std::vector<Transition> transitions;
        Transition transitionAfter(int i) const {
            return (i >= 0 && i < int(transitions.size())) ? transitions[size_t(i)] : Transition{};
        }
    };
    // Uma "deck" toca uma música. A principal recebe todos os comandos; a de
    // saída só existe durante um crossfade, tocando o fim da música anterior.
    struct Deck {
        Song* song = nullptr;
        int index = -1;
        int64_t pos = 0;    // pode ser negativo: contagem antes da música começar
        float fade = 1.0f;
        float fadeStep = 0.0f;  // por frame
        bool active = false;
    };
    enum class CmdType {
        SetSetlist, Play, Pause, Seek, GoToSong, StepSong, Jump, Loop, StopAtEnd, Pad, PadKey, Transpose, Fade,
        StemGain, StemMute, BusGain, Route, ClearRoutes, FreeClick, Tempo, PlaySong, SpokenCount, SetCountVoice
    };
    struct Command {
        CmdType type{};
        Setlist* setlist = nullptr;
        CountVoice* voice = nullptr;
        int64_t frame = 0;
        int a = 0, b = 0, c = 0;
        float value = 0.0f;
        Quantize quantize = Quantize::Immediate;
    };
    enum class Event { None, Jump, StopAtEnd, Loop, CrossfadeStart, SongEnd, ArrStep };
    struct Boundary { int64_t frame; Event event; };

    bool send(const Command& c);
    void applyCommand(const Command& c);
    void processBlock(float* const* outputs, int numFrames);
    Boundary nextBoundary() const;
    void handleEvent(Event e);
    void loadIntoMain(int index, int64_t startPos);
    void changeSong(int index, bool keepPlaying);
    void startCrossfade(int index, double seconds);
    void renderDeck(Deck& d, int offset, int numFrames);
    // Guia redirecionada: antes de um pulo agendado (ou da volta do loop), os
    // stems de guia tocam o aviso da seção de destino, e não o da seção seguinte.
    struct GuideRedirect { bool on = false; int64_t entry = 0, at = 0, delta = 0; };
    GuideRedirect guideRedirect() const;
    // Quando o redirecionamento acaba antes do pulo (pulo cancelado ou trocado dentro da
    // janela), a guia volta ao áudio normal com o mesmo fade cruzado de 5 ms.
    GuideRedirect lastRedirect_;
    int64_t guideExitFrom_ = INT64_MIN;
    int64_t guideExitDelta_ = 0;
    // Próximo ponto onde a posição salta (pulo agendado ou volta do loop): em `at`
    // a música passa a tocar de `at + delta`. false se não há salto agendado.
    bool upcomingJump(int64_t& at, int64_t& delta) const;
    // Mudança de tom: os stems da música atual passam por aqui. Um stretcher estéreo
    // por DESTINO: os barramentos de música com o mesmo roteamento (e o mesmo volume)
    // somam juntos antes de mudar de tom; o resultado entra no primeiro deles.
    struct Stretcher;
    static constexpr int kMaxDest = 7;  // BusBand + 6 grupos
    void applyTranspose(int semitones);
    void primeStretcher();
    void updateDestinations();
    int padKey() const;
    // A música passa pelo stretcher: tom mudado ou andamento mudado (correção de tom).
    bool stretching() const { return transpose_ != 0 || (main_.song && (main_.song->pitchFix != 0.0 || main_.song->pitchMapActive)); }
    const PitchSeg* appliedPitch_ = nullptr;  // medley: trecho cujo tom está aplicado
    float padGate_ = 1.0f;                    // medley: pad nos compassos vazios (1 = soando)
    void renderClick(int offset, int numFrames);
    void renderCount(int offset, int numFrames);
    void applyDefaultRouting();
    // Arranjo: a música toca os itens de Song::order em sequência; no fim de cada item há um
    // pulo para o próximo (ou segue direto, se ele for a continuação no áudio).
    bool arranged() const { return main_.song && !main_.song->order.empty(); }
    int64_t itemEnd() const;          // fim do item atual (ou da contagem, se item_ = -1)
    int findItem(int64_t pos) const;  // item que contém pos (o primeiro, se a seção se repete)
    void computePreEnd();
    float* bus(int b, int ch) { return busBuffers_.data() + (size_t(b) * 2 + size_t(ch)) * size_t(config_.maxBlockSize); }
    float& route(int b, int ch, int out) { return matrix_[(size_t(b) * 2 + size_t(ch)) * size_t(config_.numOutputs) + size_t(out)]; }

    EngineConfig config_;
    std::mutex sendMutex_;  // só entre threads de controle; a de áudio nunca trava
    SpscQueue<Command, 1024> commands_;
    SpscQueue<Setlist*, 64> retired_;

    // Estado da thread de áudio
    Setlist* setlist_ = nullptr;
    Deck main_, out_;
    bool playing_ = false;
    bool loopSection_ = false;
    bool stopAtSectionEnd_ = false;
    bool jumpPending_ = false;
    int64_t jumpAt_ = 0;
    int64_t jumpTarget_ = 0;
    int jumpSection_ = -1;
    int jumpItem_ = -1;      // item do arranjo de destino do pulo agendado
    int item_ = -1;          // item do arranjo tocando (-1 = contagem / antes do 1º item)
    int64_t preEnd_ = 0;     // fim da contagem que toca antes do 1º item
    int64_t jumpScheduledAt_ = 0;               // posição quando o pulo foi agendado
    int64_t loopSetAt_ = INT64_MIN;             // posição quando o loop foi ligado (até a 1ª volta)
    std::vector<float> matrix_;  // [bus][canal][saída]
    float busGain_[kNumBuses];
    float busGainCurrent_[kNumBuses];
    std::vector<float> busBuffers_;  // [bus][canal][frame]
    std::vector<float> scratch_;     // para processInterleaved
    std::vector<float*> scratchPtrs_;

    // Mudança de tom (signalsmith-stretch). Os stems de banda/pad da música atual
    // são lidos `stretchLatency_` quadros adiantados, para sair alinhados com o click.
    std::vector<std::unique_ptr<Stretcher>> stretch_;  // kMaxDest, criados no construtor (nada aloca no áudio)
    int destOf_[kNumBuses] = {};  // destino de cada barramento de música (-1: não é música)
    int destBus_[kMaxDest] = {};  // barramento que recebe a saída de cada destino
    int nDest_ = 0;
    // Andamento mudado: o click e a guia do VS passam por stretchers próprios (só a correção de
    // tom do andamento, nunca o transpose), para não subirem/descerem de tom. 0 = guia, 1 = click.
    std::unique_ptr<Stretcher> cueStretch_[2];
    bool cueStretching() const { return main_.song && (main_.song->pitchFix != 0.0 || main_.song->cueMapActive); }
    int transpose_ = 0;
    int stretchLatency_ = 0;
    bool stretchSeek_ = true;  // precisa preparar o stretcher antes do próximo bloco tocado

    // Fade da música (banda e pads do VS; click, guia e o pad do Palco não entram).
    float master_ = 1.0f;
    float masterStep_ = 0.0f;  // por quadro

    // Pad sintetizado (troca de tom com fade cruzado dentro dele).
    PadSynth pad_;
    bool padEnabled_ = false;
    std::atomic<float> padParams_[kPadParamCount];

    std::atomic<int64_t> position_{0};
    std::atomic<bool> playingPub_{false};
    std::atomic<int> sectionPub_{-1};
    std::atomic<int> pendingPub_{-1};
    std::atomic<int> songPub_{-1};
    std::atomic<int> itemPub_{-1};
    std::atomic<int> pendingItemPub_{-1};
    std::atomic<bool> loopPub_{false};
    std::atomic<bool> stopAtEndPub_{false};
    std::atomic<bool> padPub_{false};
    std::atomic<bool> freeOnPub_{false};
    std::atomic<int> freeBeatPub_{0};
    // click livre (só a thread de áudio)
    bool freeOn_ = false, freeCompound_ = false, freeAccent_ = true;
    double freeBpm_ = 120.0, freeNext_ = 0.0, freeFreq_ = 1000.0;
    int freeBeats_ = 4, freeBeatIdx_ = 0, freeLast_ = 0;
    int64_t freeAge_ = 1 << 30;
    void renderFreeClick(int n);
    // contagem falada (só a thread de áudio)
    CountVoice* voice_ = nullptr;
    SpscQueue<CountVoice*, 16> retiredVoices_;
    bool countOn_ = false;
    float countGain_ = 1.0f;
    struct VoicePlay {
        const std::vector<float>* word = nullptr;
        double pos = 0;
        float fade = 1.0f, fadeStep = 0.0f;
    };
    VoicePlay voicePlay_[2];  // [0] a palavra atual, [1] a anterior saindo (5 ms)
    void mixVoice(float* L, float* R, int n);
    std::atomic<bool> countOnPub_{false};
    std::atomic<int> countNumPub_{0};
    std::atomic<int> padKeyPub_{0};
    std::atomic<bool> xfadePub_{false};
    std::atomic<int> transposePub_{0};
    std::atomic<int> fadePub_{0};
    std::atomic<float> fadeLevelPub_{1.0f};
    std::atomic<float> stemPeak_[kMaxMeteredStems] = {};   // canal esquerdo
    std::atomic<float> stemPeakR_[kMaxMeteredStems] = {};  // canal direito
    std::atomic<float> busPeak_[kNumBuses] = {};
    std::atomic<float> busPeakR_[kNumBuses] = {};
    std::unique_ptr<std::atomic<float>[]> outPeak_;
    static void raisePeak(std::atomic<float>& a, float v) {
        if (v > a.load(std::memory_order_relaxed)) a.store(v, std::memory_order_relaxed);
    }
};

}  // namespace palco
