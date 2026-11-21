#pragma once
// Motor de playback ao vivo: mixer de stems, barramentos, matriz de roteamento
// multicanal, click, saltos de seção quantizados e loop.
//
// Regras de thread:
//  - Métodos de controle (play, jumpToSection, setRoute, ...) são chamados por
//    UMA thread de controle (interface). Eles só empurram comandos numa fila.
//  - process()/processInterleaved() são chamados pela thread de áudio e não
//    alocam memória, não usam mutex e não fazem I/O.
//  - collectGarbage() roda na thread de controle e libera músicas antigas.
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "palco/Song.h"
#include "palco/SpscQueue.h"

namespace palco {

enum class Quantize { Immediate, NextBeat, NextBar, SectionEnd };

struct EngineConfig {
    double sampleRate = 48000.0;
    int numOutputs = 2;
    int maxBlockSize = 1024;
    // Com 2 saídas: click e guia no canal esquerdo (ponto), banda em mono no
    // direito (PA). É o truque clássico para interfaces/aparelhos estéreo.
    bool splitStereo = false;
};

class Engine {
public:
    explicit Engine(const EngineConfig& config);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // ---- Thread de controle (retornam false se a fila estiver cheia) ----
    bool setSong(std::unique_ptr<Song> song);
    bool play();
    bool pause();
    bool seek(int64_t frame);
    bool jumpToSection(int sectionIndex, Quantize q);
    bool setLoopSection(bool enabled);       // repete a seção atual até desligar
    bool setStopAtSectionEnd(bool enabled);  // para no fim da seção atual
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
    const EngineConfig& config() const { return config_; }

    // ---- Thread de áudio ----
    void process(float* const* outputs, int numFrames);       // canais separados
    void processInterleaved(float* output, int numFrames);    // intercalado

private:
    enum class CmdType {
        SetSong, Play, Pause, Seek, Jump, Loop, StopAtEnd,
        StemGain, StemMute, BusGain, Route, ClearRoutes
    };
    struct Command {
        CmdType type{};
        Song* song = nullptr;
        int64_t frame = 0;
        int a = 0, b = 0, c = 0;
        float value = 0.0f;
        Quantize quantize = Quantize::Immediate;
    };
    enum class Event { None, Jump, StopAtEnd, Loop, SongEnd };
    struct Boundary { int64_t frame; Event event; };

    bool send(const Command& c) { return commands_.push(c); }
    void applyCommand(const Command& c);
    void processBlock(float* const* outputs, int numFrames);
    Boundary nextBoundary() const;
    void handleEvent(Event e);
    void renderSegment(int offset, int numFrames);
    void applyDefaultRouting();
    float& route(int bus, int ch, int out) { return matrix_[(size_t(bus) * 2 + size_t(ch)) * size_t(config_.numOutputs) + size_t(out)]; }

    EngineConfig config_;
    SpscQueue<Command, 1024> commands_;
    SpscQueue<Song*, 64> retired_;

    // Estado da thread de áudio
    Song* song_ = nullptr;
    int64_t pos_ = 0;
    bool playing_ = false;
    bool loopSection_ = false;
    bool stopAtSectionEnd_ = false;
    bool jumpPending_ = false;
    int64_t jumpAt_ = 0;
    int64_t jumpTarget_ = 0;
    std::vector<float> matrix_;                 // [bus][canal][saída]
    float busGain_[kNumBuses];
    float busGainCurrent_[kNumBuses];
    std::vector<float> busBuffers_;             // [bus][canal][frame]
    std::vector<float> scratch_;                // para processInterleaved
    std::vector<float*> scratchPtrs_;

    std::atomic<int64_t> position_{0};
    std::atomic<bool> playingPub_{false};
    std::atomic<int> sectionPub_{-1};
};

}  // namespace palco
