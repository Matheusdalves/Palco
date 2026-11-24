#pragma once
// Programa de teste com janela: monta a setlist com pastas de VS, toca,
// escolhe placa de som e saídas, e testa o MIDI. Não é a interface final.
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "miniaudio.h"
#include "palco/Engine.h"
#include "palco/MidiControl.h"
#include "palco/Prefetcher.h"
#include "palco/SongLoader.h"

class RtMidiIn;

class TesterApp {
public:
    // pickFolder abre o seletor de pasta do sistema e devolve o caminho em UTF-8 ("" se cancelar).
    // settingsPath: onde guardar a setlist entre uma execução e outra.
    TesterApp(std::function<std::string()> pickFolder, std::string settingsPath);
    ~TesterApp();
    void draw();  // chame a cada quadro, dentro de um frame do ImGui

    void onMidi(const unsigned char* data, size_t size);  // chamado pela thread do MIDI

private:
    struct Entry {
        std::string source;  // pasta ou .palco; "demo" para música sintetizada
        double demoBpm = 90;
        int demoKey = 0;
        std::unique_ptr<palco::Song> master;
        palco::ImportReport report;
        palco::Transition transition;
        std::vector<float> stemDb;
        std::vector<bool> stemMute;
    };
    struct Device { std::string name; ma_device_id id; unsigned maxChannels; bool isDefault; };
    struct Route { int mode = 0; int a = 0; int b = 1; };  // mode: 0 estéreo, 1 mono, 2 desligado

    void refreshDevices();
    void openAudio();
    void closeAudio();
    void pushSetlist();
    void applyRoutes();
    void defaultRoutes();
    void applyStemState(int songIndex);
    bool addSource(const std::string& source, double bpm, int key, palco::Transition t, std::string& err);
    static std::unique_ptr<Entry> makeEntry(const std::string& source, double bpm, int key, palco::Transition t, std::string& err);
    void startLoad(const std::string& source, double bpm, int key, palco::Transition t);
    void collectLoads();
    void saveSettings();
    void loadSettings();
    void refreshMidiPorts();
    void connectMidi(int port);
    void disconnectMidi();

    void drawTransport();
    void drawSetlist();
    void drawPlay();
    void drawOutputs();
    void drawMidi();
    void drawHelp();

    std::function<std::string()> pickFolder_;
    std::string settingsPath_;

    // Áudio
    ma_context ctx_{};
    bool ctxOk_ = false;
    std::vector<Device> devices_;
    int deviceIdx_ = -1;
    int outputs_ = 2;
    bool split_ = true;
    int bufferIdx_ = 2;
    ma_device device_{};
    bool deviceOpen_ = false;
    std::string audioStatus_;
    std::unique_ptr<palco::Engine> engine_;
    std::unique_ptr<palco::Prefetcher> prefetch_;  // destruído antes do engine_ (declarado depois)

    // Setlist
    std::vector<Entry> songs_;
    int selected_ = -1;
    int lastSong_ = -1;
    std::string message_;
    char pathBuf_[1024] = {};
    struct LoadJob {
        std::string source;
        std::future<std::pair<std::unique_ptr<Entry>, std::string>> result;
    };
    std::deque<LoadJob> loads_;  // carregamentos em segundo plano, na ordem da setlist

    // Controles
    int quantize_ = 2;
    float busDb_[palco::kNumBuses] = {0, 0, 0, -6};
    Route routes_[palco::kNumBuses];

    // MIDI
    std::mutex midiMutex_;
    std::unique_ptr<RtMidiIn> midiIn_;
    std::unique_ptr<palco::MidiController> midi_;
    std::vector<std::string> midiPorts_;
    int midiPort_ = -1;
    std::deque<std::string> midiLog_;
    char mapText_[8192] = {};
    std::string mapStatus_;
};
