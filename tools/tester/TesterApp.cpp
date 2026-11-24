#include "TesterApp.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "RtMidi.h"
#include "imgui.h"

namespace fs = std::filesystem;
using palco::Quantize;
using palco::Transition;
using palco::TransitionMode;

namespace {

const char* kKeys[] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
const char* kBusNames[] = {"Banda (PA)", "Click", "Guia", "Pad"};
const int kBuffers[] = {64, 128, 256, 512, 1024};
const char* kBufferNames[] = {"64", "128", "256", "512", "1024"};
const char* kQuantNames[] = {"Agora", "Próximo tempo", "Próximo compasso", "Fim da seção"};
const char* kTransNames[] = {"Parar", "Automático", "Crossfade"};

const char* kDefaultMap =
    "# Uma regra por linha: <note|cc|program> <número|*> <ação> [argumento] [ch N]\n"
    "# Ações: playpause play pause next prev loop stopend pad\n"
    "#        song N  section N  sectionnow N  sectionend N\n"
    "program * song\n"
    "note 36 playpause\n"
    "note 37 next\n"
    "note 38 prev\n"
    "note 39 loop\n"
    "note 40 stopend\n"
    "note 41 pad\n"
    "note 48 section 1\nnote 49 section 2\nnote 50 section 3\nnote 51 section 4\n"
    "note 52 section 5\nnote 53 section 6\nnote 54 section 7\nnote 55 section 8\n"
    "cc 64 playpause\n";

float dbToGain(float db) { return db <= -40.0f ? 0.0f : std::pow(10.0f, db / 20.0f); }

ImVec4 sectionColor(const std::string& name) {
    std::string n = name;
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (n.find("intro") == 0) return ImVec4(0.23f, 0.49f, 0.55f, 1);
    if (n.find("verso") == 0 || n.find("verse") == 0) return ImVec4(0.18f, 0.44f, 0.84f, 1);
    if (n.find("pr") == 0) return ImVec4(0.55f, 0.36f, 0.96f, 1);
    if (n.find("refr") == 0 || n.find("chorus") == 0 || n.find("coro") == 0) return ImVec4(0.90f, 0.28f, 0.30f, 1);
    if (n.find("ponte") == 0 || n.find("bridge") == 0) return ImVec4(0.85f, 0.51f, 0.17f, 1);
    if (n.find("final") == 0 || n.find("outro") == 0) return ImVec4(0.34f, 0.38f, 0.44f, 1);
    return ImVec4(0.18f, 0.44f, 0.84f, 1);
}

std::string fmtTime(double s) {
    if (s < 0) s = 0;
    char b[32];
    std::snprintf(b, sizeof b, "%d:%02d", int(s) / 60, int(s) % 60);
    return b;
}

void audioCallback(ma_device* d, void* out, const void*, ma_uint32 frames) {
    auto* engine = static_cast<palco::Engine*>(d->pUserData);
    if (engine) engine->processInterleaved(static_cast<float*>(out), int(frames));
}

void midiCallback(double, std::vector<unsigned char>* msg, void* user) {
    if (msg && !msg->empty()) static_cast<TesterApp*>(user)->onMidi(msg->data(), msg->size());
}

}  // namespace

TesterApp::TesterApp(std::function<std::string()> pickFolder, std::string settingsPath)
    : pickFolder_(std::move(pickFolder)), settingsPath_(std::move(settingsPath)) {
    std::snprintf(mapText_, sizeof mapText_, "%s", kDefaultMap);
    ctxOk_ = ma_context_init(nullptr, 0, nullptr, &ctx_) == MA_SUCCESS;
    refreshDevices();
    loadSettings();
    if (songs_.empty() && loads_.empty()) {
        std::string err;
        addSource("demo", 90, 4, Transition{TransitionMode::Crossfade, 0, 4}, err);
        addSource("demo", 120, 9, Transition{TransitionMode::AutoAdvance, 2, 0}, err);
    }
    openAudio();
    refreshMidiPorts();
}

TesterApp::~TesterApp() {
    for (auto& l : loads_) l.result.wait();  // termina carregamentos antes de sair
    collectLoads();
    saveSettings();
    disconnectMidi();
    closeAudio();
    prefetch_.reset();
    if (ctxOk_) ma_context_uninit(&ctx_);
}

// ---------------- Áudio ----------------

void TesterApp::refreshDevices() {
    devices_.clear();
    if (!ctxOk_) return;
    ma_device_info* infos = nullptr;
    ma_uint32 count = 0;
    if (ma_context_get_devices(&ctx_, &infos, &count, nullptr, nullptr) != MA_SUCCESS) return;
    for (ma_uint32 i = 0; i < count; ++i) {
        ma_device_info full{};
        unsigned maxCh = 2;
        if (ma_context_get_device_info(&ctx_, ma_device_type_playback, &infos[i].id, &full) == MA_SUCCESS) {
            maxCh = 0;
            for (ma_uint32 f = 0; f < full.nativeDataFormatCount; ++f) maxCh = std::max<unsigned>(maxCh, full.nativeDataFormats[f].channels);
            if (maxCh == 0) maxCh = 2;
        }
        devices_.push_back({infos[i].name, infos[i].id, maxCh, infos[i].isDefault != 0});
        if (deviceIdx_ < 0 && infos[i].isDefault) deviceIdx_ = int(i);
    }
    if (deviceIdx_ >= int(devices_.size())) deviceIdx_ = devices_.empty() ? -1 : 0;
}

void TesterApp::closeAudio() {
    if (deviceOpen_) {
        ma_device_uninit(&device_);
        deviceOpen_ = false;
    }
}

void TesterApp::openAudio() {
    {
        std::lock_guard<std::mutex> lock(midiMutex_);
        closeAudio();
        midi_.reset();
        prefetch_.reset();
        engine_ = std::make_unique<palco::Engine>(palco::EngineConfig{48000, outputs_, 1024, split_});
        prefetch_ = std::make_unique<palco::Prefetcher>(*engine_);
        midi_ = std::make_unique<palco::MidiController>(*engine_);
        std::string err;
        midi_->loadMap(mapText_, err);
    }
    defaultRoutes();
    for (int b = 0; b < palco::kNumBuses; ++b) engine_->setBusGain(b, dbToGain(busDb_[b]));
    pushSetlist();
    if (!ctxOk_) {
        audioStatus_ = "Não consegui iniciar o sistema de áudio.";
        return;
    }
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = ma_uint32(outputs_);
    cfg.sampleRate = 48000;
    cfg.periodSizeInFrames = ma_uint32(kBuffers[bufferIdx_]);
    cfg.performanceProfile = ma_performance_profile_low_latency;
    cfg.dataCallback = audioCallback;
    cfg.pUserData = engine_.get();
    if (deviceIdx_ >= 0 && deviceIdx_ < int(devices_.size())) cfg.playback.pDeviceID = &devices_[size_t(deviceIdx_)].id;
    if (ma_device_init(&ctx_, &cfg, &device_) != MA_SUCCESS || ma_device_start(&device_) != MA_SUCCESS) {
        audioStatus_ = "Não consegui abrir a saída com " + std::to_string(outputs_) +
                       " canais. Tente menos saídas ou outra placa.";
        return;
    }
    deviceOpen_ = true;
    char b[256];
    std::snprintf(b, sizeof b, "Aberto: %s · %u canais · %u Hz · buffer %u (%.1f ms) · %s", device_.playback.name,
                  device_.playback.channels, device_.sampleRate, device_.playback.internalPeriodSizeInFrames,
                  1000.0 * device_.playback.internalPeriodSizeInFrames / device_.sampleRate,
                  ma_get_backend_name(ctx_.backend));
    audioStatus_ = b;
}

void TesterApp::defaultRoutes() {
    const int n = outputs_;
    for (auto& r : routes_) r = Route{};
    if (n >= 4) {
        routes_[palco::BusBand] = {0, 0, 1};
        routes_[palco::BusPad] = {0, 0, 1};
        routes_[palco::BusClick] = {1, 2, 2};
        routes_[palco::BusGuide] = {1, 3, 3};
    } else if (n >= 2 && split_) {
        routes_[palco::BusBand] = {1, 1, 1};
        routes_[palco::BusPad] = {1, 1, 1};
        routes_[palco::BusClick] = {1, 0, 0};
        routes_[palco::BusGuide] = {1, 0, 0};
    } else if (n >= 2) {
        for (auto& r : routes_) r = {0, 0, 1};
    } else {
        for (auto& r : routes_) r = {1, 0, 0};
    }
}

void TesterApp::applyRoutes() {
    for (int b = 0; b < palco::kNumBuses; ++b) {
        const Route& r = routes_[b];
        if (r.mode == 0) engine_->routeStereo(b, r.a, r.b);
        else if (r.mode == 1) engine_->routeMono(b, r.a);
        else engine_->clearRoutes(b);
    }
}

void TesterApp::pushSetlist() {
    if (!engine_) return;
    // Copiar a Song não copia o áudio: os stems compartilham o arquivo mapeado.
    std::vector<std::unique_ptr<palco::Song>> copies;
    std::vector<Transition> transitions;
    std::vector<const palco::Song*> refs;
    for (auto& e : songs_) {
        copies.push_back(std::make_unique<palco::Song>(*e.master));
        transitions.push_back(e.transition);
        refs.push_back(e.master.get());
    }
    if (prefetch_) prefetch_->setSongs(refs);
    engine_->setSetlist(std::move(copies), transitions);
    lastSong_ = -1;
}

void TesterApp::applyStemState(int i) {
    if (i < 0 || i >= int(songs_.size())) return;
    const Entry& e = songs_[size_t(i)];
    for (size_t s = 0; s < e.stemDb.size(); ++s) {
        engine_->setStemGain(int(s), dbToGain(e.stemDb[s]));
        engine_->setStemMute(int(s), e.stemMute[s]);
    }
}

std::unique_ptr<TesterApp::Entry> TesterApp::makeEntry(const std::string& source, double bpm, int key, Transition t,
                                                      std::string& err) {
    auto e = std::make_unique<Entry>();
    e->source = source;
    e->transition = t;
    if (source == "demo") {
        e->demoBpm = bpm;
        e->demoKey = key;
        e->master = palco::makeDemoSong(48000, bpm, key, std::string("Demo em ") + kKeys[((key % 12) + 12) % 12]);
    } else {
        e->master = palco::openSong(source, 48000, err, &e->report);
        if (!e->master) return nullptr;
        if (e->master->title.empty()) {
            const auto u = fs::u8path(source).filename().u8string();
            e->master->title = std::string(u.begin(), u.end());
        }
    }
    e->stemDb.assign(e->master->stems.size(), 0.0f);
    e->stemMute.assign(e->master->stems.size(), false);
    return e;
}

bool TesterApp::addSource(const std::string& source, double bpm, int key, Transition t, std::string& err) {
    auto e = makeEntry(source, bpm, key, t, err);
    if (!e) return false;
    songs_.push_back(std::move(*e));
    return true;
}

// Carrega em outra thread para a janela não travar enquanto decodifica os stems.
void TesterApp::startLoad(const std::string& source, double bpm, int key, Transition t) {
    LoadJob job;
    job.source = source;
    job.result = std::async(std::launch::async, [source, bpm, key, t] {
        std::string err;
        auto e = makeEntry(source, bpm, key, t, err);
        return std::make_pair(std::move(e), err);
    });
    loads_.push_back(std::move(job));
}

void TesterApp::collectLoads() {
    bool added = false;
    while (!loads_.empty() && loads_.front().result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto r = loads_.front().result.get();
        if (r.first) {
            songs_.push_back(std::move(*r.first));
            selected_ = int(songs_.size()) - 1;
            added = true;
        } else {
            message_ += "Não consegui abrir " + loads_.front().source + ": " + r.second + "\n";
        }
        loads_.pop_front();
    }
    if (added && loads_.empty()) {
        pushSetlist();
        saveSettings();
    }
}

// ---------------- Configurações ----------------

void TesterApp::saveSettings() {
    std::ofstream f(fs::u8path(settingsPath_));
    if (!f) return;
    f << "outputs " << outputs_ << "\nsplit " << split_ << "\nbuffer " << bufferIdx_ << "\n";
    if (deviceIdx_ >= 0 && deviceIdx_ < int(devices_.size())) f << "device " << devices_[size_t(deviceIdx_)].name << "\n";
    for (const auto& e : songs_)
        f << "song\t" << e.source << "\t" << int(e.transition.mode) << "\t" << e.transition.gapSeconds << "\t"
          << e.transition.crossfadeSeconds << "\t" << e.demoBpm << "\t" << e.demoKey << "\n";
}

void TesterApp::loadSettings() {
    std::ifstream f(fs::u8path(settingsPath_));
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("song\t", 0) == 0) {
            std::vector<std::string> p;
            std::stringstream ss(line);
            std::string tok;
            while (std::getline(ss, tok, '\t')) p.push_back(tok);
            if (p.size() < 8) continue;
            Transition t{TransitionMode(std::clamp(std::atoi(p[2].c_str()), 0, 2)), std::atof(p[3].c_str()), std::atof(p[4].c_str())};
            startLoad(p[1], std::atof(p[5].c_str()), std::atoi(p[6].c_str()), t);
            continue;
        }
        std::istringstream ss(line);
        std::string key;
        ss >> key;
        if (key == "outputs") ss >> outputs_;
        else if (key == "split") ss >> split_;
        else if (key == "buffer") ss >> bufferIdx_;
        else if (key == "device") {
            std::string name;
            std::getline(ss >> std::ws, name);
            for (size_t i = 0; i < devices_.size(); ++i)
                if (devices_[i].name == name) deviceIdx_ = int(i);
        }
    }
    outputs_ = std::clamp(outputs_, 1, 32);
    bufferIdx_ = std::clamp(bufferIdx_, 0, 4);
}

// ---------------- MIDI ----------------

void TesterApp::refreshMidiPorts() {
    midiPorts_.clear();
    try {
        RtMidiIn probe;
        for (unsigned i = 0; i < probe.getPortCount(); ++i) midiPorts_.push_back(probe.getPortName(i));
    } catch (const RtMidiError&) {
    }
}

void TesterApp::connectMidi(int port) {
    disconnectMidi();
    try {
        midiIn_ = std::make_unique<RtMidiIn>();
        midiIn_->openPort(unsigned(port));
        midiIn_->setCallback(&midiCallback, this);
        midiPort_ = port;
    } catch (const RtMidiError& e) {
        midiIn_.reset();
        midiPort_ = -1;
        std::lock_guard<std::mutex> lock(midiMutex_);
        midiLog_.push_front("Erro ao abrir a porta: " + e.getMessage());
    }
}

void TesterApp::disconnectMidi() {
    if (midiIn_) {
        try {
            midiIn_->cancelCallback();
            midiIn_->closePort();
        } catch (const RtMidiError&) {
        }
        midiIn_.reset();
    }
    midiPort_ = -1;
}

void TesterApp::onMidi(const unsigned char* data, size_t size) {
    std::lock_guard<std::mutex> lock(midiMutex_);
    const bool fired = midi_ && midi_->handleMessage(data, size);
    char b[96];
    const int st = data[0] & 0xF0, ch = (data[0] & 0x0F) + 1;
    if (st == 0x90 && size >= 3) std::snprintf(b, sizeof b, "Nota %d vel %d (canal %d)", data[1], data[2], ch);
    else if (st == 0x80 && size >= 3) std::snprintf(b, sizeof b, "Nota solta %d (canal %d)", data[1], ch);
    else if (st == 0xB0 && size >= 3) std::snprintf(b, sizeof b, "CC %d valor %d (canal %d)", data[1], data[2], ch);
    else if (st == 0xC0 && size >= 2) std::snprintf(b, sizeof b, "Program change %d (canal %d)", data[1], ch);
    else std::snprintf(b, sizeof b, "Mensagem 0x%02X", data[0]);
    midiLog_.push_front(std::string(b) + (fired ? "  -> acionou" : ""));
    while (midiLog_.size() > 40) midiLog_.pop_back();
}

// ---------------- Interface ----------------

void TesterApp::draw() {
    collectLoads();
    if (engine_) {
        engine_->collectGarbage();
        const int cur = engine_->currentSong();
        if (cur != lastSong_) {
            lastSong_ = cur;
            applyStemState(cur);
        }
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("Palco", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoBringToFrontOnFocus);
    drawTransport();
    ImGui::Separator();
    const float left = std::max(300.0f, ImGui::GetContentRegionAvail().x * 0.3f);
    ImGui::BeginChild("setlist", ImVec2(left, 0), ImGuiChildFlags_Borders);
    drawSetlist();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("main", ImVec2(0, 0), ImGuiChildFlags_Borders);
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("Tocar")) { drawPlay(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Placa de som e saídas")) { drawOutputs(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("MIDI")) { drawMidi(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Ajuda")) { drawHelp(); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();
    ImGui::End();

    // Atalho: barra de espaço toca/pausa quando nenhum campo de texto está ativo.
    if (engine_ && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Space, false))
        engine_->isPlaying() ? engine_->pause() : engine_->play();
}

void TesterApp::drawTransport() {
    const bool playing = engine_ && engine_->isPlaying();
    const int cur = engine_ ? engine_->currentSong() : -1;
    const ImVec2 big(110, 44), small(80, 44);
    if (ImGui::Button("<< Anterior", small) && engine_) engine_->previousSong();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, playing ? ImVec4(0.85f, 0.2f, 0.2f, 1) : ImVec4(0.2f, 0.55f, 0.3f, 1));
    if (ImGui::Button(playing ? "PAUSAR" : "TOCAR", big) && engine_) playing ? engine_->pause() : engine_->play();
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::Button("Parar", small) && engine_) { engine_->pause(); engine_->seek(0); }
    ImGui::SameLine();
    if (ImGui::Button("Próxima >>", small) && engine_) engine_->nextSong();
    ImGui::SameLine();
    ImGui::BeginGroup();
    if (cur >= 0 && cur < int(songs_.size())) {
        const palco::Song& s = *songs_[size_t(cur)].master;
        const double pos = double(engine_->positionFrames());
        const double bar = (pos - double(s.gridOffset)) / s.framesPerBar();
        const int beat = int(std::floor((bar - std::floor(bar)) * s.beatsPerBar)) + 1;
        const int sec = engine_->currentSection();
        ImGui::Text("%d/%d  %s", cur + 1, int(songs_.size()), s.title.c_str());
        ImGui::Text("%s / %s   compasso %d.%d   seção: %s%s%s%s", fmtTime(pos / s.sampleRate).c_str(),
                    fmtTime(double(s.lengthFrames) / s.sampleRate).c_str(), pos < 0 ? 0 : int(std::floor(bar)) + 1,
                    pos < 0 ? 0 : beat, sec >= 0 && sec < int(s.sections.size()) ? s.sections[size_t(sec)].name.c_str() : "-",
                    engine_->isLoopEnabled() ? "   [repetindo]" : "", engine_->isCrossfading() ? "   [crossfade]" : "",
                    pos < 0 ? "   [contagem]" : "");
    } else {
        ImGui::TextUnformatted("Nenhuma música na setlist");
        ImGui::TextDisabled("Use \"+ Pasta de VS\" à esquerda");
    }
    ImGui::EndGroup();
    if (!deviceOpen_) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "  Sem saída de áudio: veja a aba Placa de som");
    }
}

void TesterApp::drawSetlist() {
    ImGui::TextUnformatted("Setlist");
    if (ImGui::Button("+ Pasta de VS...")) {
        const std::string folder = pickFolder_ ? pickFolder_() : std::string();
        if (!folder.empty()) {
            message_.clear();
            startLoad(folder, 0, 0, Transition{});
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("+ Demo")) {
        std::string err;
        static int k = 0;
        k = (k + 5) % 12;
        addSource("demo", 80 + 10 * (k % 5), k, Transition{}, err);
        pushSetlist();
    }
    // Alternativa à janela de escolher pasta: colar o caminho.
    ImGui::SetNextItemWidth(-90);
    const bool enter = ImGui::InputTextWithHint("##path", "ou cole aqui o caminho da pasta do VS", pathBuf_, sizeof pathBuf_,
                                                ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((ImGui::Button("Adicionar") || enter) && pathBuf_[0]) {
        std::string p = pathBuf_;
        p.erase(std::remove(p.begin(), p.end(), '"'), p.end());
        while (!p.empty() && (p.back() == ' ' || p.back() == '\\' || p.back() == '/')) p.pop_back();
        while (!p.empty() && p.front() == ' ') p.erase(p.begin());
        if (!p.empty()) {
            message_.clear();
            startLoad(p, 0, 0, Transition{});
        }
        pathBuf_[0] = 0;
    }
    if (!loads_.empty()) {
        static const char* spin = "|/-\\";
        const auto u = fs::u8path(loads_.front().source).filename().u8string();
        ImGui::TextColored(ImVec4(0.4f, 0.7f, 1, 1), "%c Carregando %s%s", spin[int(ImGui::GetTime() * 8) % 4],
                           loads_.front().source == "demo" ? "demo" : std::string(u.begin(), u.end()).c_str(),
                           loads_.size() > 1 ? (" (+" + std::to_string(loads_.size() - 1) + ")").c_str() : "");
    }
    if (!message_.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", message_.c_str());
    ImGui::Separator();

    const int cur = engine_ ? engine_->currentSong() : -1;
    for (int i = 0; i < int(songs_.size()); ++i) {
        const Entry& e = songs_[size_t(i)];
        char label[512];
        std::snprintf(label, sizeof label, "%s%d. %s   (%s · %g BPM)##s%d", i == cur ? "> " : "  ", i + 1,
                      e.master->title.c_str(), e.master->key >= 0 ? kKeys[e.master->key] : "?", e.master->bpm, i);
        if (ImGui::Selectable(label, selected_ == i, ImGuiSelectableFlags_AllowDoubleClick)) {
            selected_ = i;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && engine_) engine_->goToSong(i);
        }
        if (i + 1 < int(songs_.size())) {
            const Transition& t = e.transition;
            if (t.mode == TransitionMode::Crossfade) ImGui::TextDisabled("      crossfade %g s", t.crossfadeSeconds);
            else if (t.mode == TransitionMode::AutoAdvance) ImGui::TextDisabled("      automático, contagem %g s", t.gapSeconds);
            else ImGui::TextDisabled("      parar");
        }
    }
    ImGui::TextDisabled("Clique duplo numa música para ir até ela.");
    ImGui::Separator();

    if (selected_ < 0 || selected_ >= int(songs_.size())) return;
    Entry& e = songs_[size_t(selected_)];
    ImGui::Text("Selecionada: %s", e.master->title.c_str());
    bool changed = false;
    int mode = int(e.transition.mode);
    ImGui::SetNextItemWidth(150);
    if (ImGui::Combo("Transição para a próxima", &mode, kTransNames, 3)) { e.transition.mode = TransitionMode(mode); changed = true; }
    if (e.transition.mode == TransitionMode::AutoAdvance) {
        ImGui::SetNextItemWidth(150);
        float g = float(e.transition.gapSeconds);
        if (ImGui::SliderFloat("Contagem (s)", &g, 0, 8, "%.1f")) { e.transition.gapSeconds = g; }
        if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;
    } else if (e.transition.mode == TransitionMode::Crossfade) {
        ImGui::SetNextItemWidth(150);
        float x = float(e.transition.crossfadeSeconds);
        if (ImGui::SliderFloat("Crossfade (s)", &x, 0.5f, 12, "%.1f")) { e.transition.crossfadeSeconds = x; }
        if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;
    }
    if (ImGui::Button("Subir") && selected_ > 0) { std::swap(songs_[size_t(selected_)], songs_[size_t(selected_ - 1)]); --selected_; changed = true; }
    ImGui::SameLine();
    if (ImGui::Button("Descer") && selected_ + 1 < int(songs_.size())) { std::swap(songs_[size_t(selected_)], songs_[size_t(selected_ + 1)]); ++selected_; changed = true; }
    ImGui::SameLine();
    if (ImGui::Button("Remover")) {
        songs_.erase(songs_.begin() + selected_);
        selected_ = std::min(selected_, int(songs_.size()) - 1);
        pushSetlist();
        saveSettings();
        return;
    }
    if (changed) { pushSetlist(); saveSettings(); }
    ImGui::TextDisabled("Mudar a setlist para a música que estiver tocando.");

    // O que foi reconhecido no VS
    if (e.source != "demo") {
        ImGui::Separator();
        ImGui::TextWrapped("Pasta: %s", e.report.folder.empty() ? e.source.c_str() : e.report.folder.c_str());
        if (e.report.fromPalcoFile) ImGui::TextUnformatted("Usando o arquivo .palco da pasta.");
        ImGui::Text("Tom: %s  (%s)", e.master->key >= 0 ? kKeys[e.master->key] : "?", e.report.keySource.empty() ? "-" : e.report.keySource.c_str());
        ImGui::Text("BPM: %g  (%s)", e.master->bpm, e.report.bpmSource.empty() ? "-" : e.report.bpmSource.c_str());
        ImGui::Text("Compasso: %d/4   Início: %.2f s   Click: %s", e.master->beatsPerBar,
                    double(e.master->gridOffset) / e.master->sampleRate, e.master->generateClick ? "gerado pelo app" : "do VS");
        for (const auto& w : e.report.warnings) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Aviso: %s", w.c_str());
        if (!e.report.fromPalcoFile && !e.report.stems.empty() && ImGui::Button("Gravar .palco na pasta (para marcar seções)")) {
            std::string err;
            const auto out = fs::u8path(e.report.folder) / fs::u8path(e.master->title + ".palco");
            const auto u = out.u8string();
            message_ = palco::writeSongFile(*e.master, e.report, std::string(u.begin(), u.end()), err)
                           ? "Gravado: " + std::string(u.begin(), u.end())
                           : err;
        }
    }
}

void TesterApp::drawPlay() {
    const int cur = engine_ ? engine_->currentSong() : -1;
    if (cur < 0 || cur >= int(songs_.size())) {
        ImGui::TextUnformatted("Adicione uma música na setlist para começar.");
        return;
    }
    Entry& e = songs_[size_t(cur)];
    const palco::Song& s = *e.master;

    // Posição
    float pos = float(std::max<int64_t>(0, engine_->positionFrames())) / float(s.sampleRate);
    const float len = float(s.lengthFrames) / float(s.sampleRate);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::SliderFloat("##pos", &pos, 0, len, fmtTime(pos).c_str())) engine_->seek(int64_t(pos * s.sampleRate));

    // Seções
    ImGui::Text("Seções (clique para pular):");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200);
    ImGui::Combo("Quando pular", &quantize_, kQuantNames, 4);
    const int curSec = engine_->currentSection();
    const float avail = ImGui::GetContentRegionAvail().x;
    float x = 0;
    for (int i = 0; i < int(s.sections.size()); ++i) {
        char label[160];
        std::snprintf(label, sizeof label, "%s\n%d compassos##sec%d", s.sections[size_t(i)].name.c_str(), s.sections[size_t(i)].lengthBars, i);
        const float w = 130;
        if (i > 0 && x + w < avail) ImGui::SameLine();
        else if (i > 0) x = 0;
        ImVec4 c = sectionColor(s.sections[size_t(i)].name);
        if (i != curSec) c.w = 0.55f;
        ImGui::PushStyleColor(ImGuiCol_Button, c);
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1, 1, 1, 1));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, i == curSec ? 3.0f : 0.0f);
        if (ImGui::Button(label, ImVec2(w, 52))) engine_->jumpToSection(i, Quantize(quantize_));
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
        x += w + ImGui::GetStyle().ItemSpacing.x;
    }
    bool loop = engine_->isLoopEnabled();
    if (ImGui::Checkbox("Repetir seção atual", &loop)) engine_->setLoopSection(loop);
    ImGui::SameLine();
    if (ImGui::Button("Parar no fim da seção")) engine_->setStopAtSectionEnd(true);
    ImGui::SameLine();
    bool pad = engine_->isPadEnabled();
    if (ImGui::Checkbox("Pad contínuo", &pad)) engine_->setPadEnabled(pad);

    ImGui::Separator();
    ImGui::Text("%s · tom %s · %g BPM · %d/4 · click %s", s.title.c_str(), s.key >= 0 ? kKeys[s.key] : "?", s.bpm,
                s.beatsPerBar, s.generateClick ? "gerado pelo app" : "do VS");

    // Volumes por barramento
    ImGui::Text("Volumes gerais");
    for (int b = 0; b < palco::kNumBuses; ++b) {
        ImGui::SetNextItemWidth(260);
        if (ImGui::SliderFloat(kBusNames[b], &busDb_[b], -40, 6, busDb_[b] <= -40 ? "desligado" : "%.0f dB"))
            engine_->setBusGain(b, dbToGain(busDb_[b]));
    }

    // Mixer por faixa
    ImGui::Separator();
    ImGui::Text("Faixas desta música");
    if (ImGui::BeginTable("stems", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Faixa", ImGuiTableColumnFlags_WidthStretch, 3);
        ImGui::TableSetupColumn("Tipo", ImGuiTableColumnFlags_WidthStretch, 1);
        ImGui::TableSetupColumn("Mudo", ImGuiTableColumnFlags_WidthFixed, 50);
        ImGui::TableSetupColumn("Volume", ImGuiTableColumnFlags_WidthStretch, 3);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < s.stems.size(); ++i) {
            ImGui::PushID(int(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(s.stems[i].name.c_str());
            ImGui::TableNextColumn();
            const char* role = i < e.report.stems.size() ? e.report.stems[i].role.c_str() : kBusNames[s.stems[i].bus];
            ImGui::TextUnformatted(role);
            ImGui::TableNextColumn();
            bool m = e.stemMute[i];
            if (ImGui::Checkbox("##m", &m)) { e.stemMute[i] = m; engine_->setStemMute(int(i), m); }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderFloat("##v", &e.stemDb[i], -40, 6, e.stemDb[i] <= -40 ? "desligado" : "%.0f dB"))
                engine_->setStemGain(int(i), dbToGain(e.stemDb[i]));
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

void TesterApp::drawOutputs() {
    ImGui::TextWrapped("%s", audioStatus_.c_str());
    ImGui::Separator();
    const char* preview = deviceIdx_ >= 0 && deviceIdx_ < int(devices_.size()) ? devices_[size_t(deviceIdx_)].name.c_str() : "(padrão)";
    ImGui::SetNextItemWidth(420);
    if (ImGui::BeginCombo("Placa de som", preview)) {
        for (int i = 0; i < int(devices_.size()); ++i) {
            char label[320];
            std::snprintf(label, sizeof label, "%s  (até %u canais)%s", devices_[size_t(i)].name.c_str(), devices_[size_t(i)].maxChannels,
                          devices_[size_t(i)].isDefault ? "  [padrão]" : "");
            if (ImGui::Selectable(label, i == deviceIdx_)) deviceIdx_ = i;
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Atualizar lista")) refreshDevices();
    ImGui::SetNextItemWidth(120);
    ImGui::InputInt("Número de saídas", &outputs_);
    outputs_ = std::clamp(outputs_, 1, 32);
    ImGui::Checkbox("Estéreo dividido (com 2 saídas: click e guia no esquerdo, banda no direito)", &split_);
    ImGui::SetNextItemWidth(120);
    ImGui::Combo("Buffer (frames)", &bufferIdx_, kBufferNames, 5);
    if (ImGui::Button("Aplicar e abrir a placa", ImVec2(240, 36))) {
        openAudio();
        saveSettings();
    }
    ImGui::TextDisabled("Aplicar recarrega a setlist e para a música.");

    ImGui::Separator();
    ImGui::Text("Para onde vai cada parte (saídas começando em 1)");
    const char* modes[] = {"Estéreo", "Mono", "Desligado"};
    std::vector<std::string> outNames;
    for (int o = 0; o < outputs_; ++o) outNames.push_back("Saída " + std::to_string(o + 1));
    bool changed = false;
    if (ImGui::BeginTable("routes", 4, ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Parte");
        ImGui::TableSetupColumn("Modo");
        ImGui::TableSetupColumn("Esquerda / mono");
        ImGui::TableSetupColumn("Direita");
        ImGui::TableHeadersRow();
        for (int b = 0; b < palco::kNumBuses; ++b) {
            Route& r = routes_[b];
            ImGui::PushID(b);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(kBusNames[b]);
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(120);
            changed |= ImGui::Combo("##mode", &r.mode, modes, 3);
            auto outCombo = [&](const char* id, int& v) {
                v = std::clamp(v, 0, outputs_ - 1);
                ImGui::SetNextItemWidth(120);
                if (ImGui::BeginCombo(id, outNames[size_t(v)].c_str())) {
                    for (int o = 0; o < outputs_; ++o)
                        if (ImGui::Selectable(outNames[size_t(o)].c_str(), o == v)) { v = o; changed = true; }
                    ImGui::EndCombo();
                }
            };
            ImGui::TableNextColumn();
            if (r.mode != 2) outCombo("##a", r.a);
            ImGui::TableNextColumn();
            if (r.mode == 0) outCombo("##b", r.b);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (changed) applyRoutes();
    if (ImGui::Button("Voltar ao roteamento padrão")) { defaultRoutes(); applyRoutes(); }
    const bool leak = [&] {
        const Route& band = routes_[palco::BusBand];
        for (int b : {int(palco::BusClick), int(palco::BusGuide)}) {
            const Route& r = routes_[b];
            if (r.mode == 2 || band.mode == 2) continue;
            for (int o : {r.a, r.mode == 0 ? r.b : r.a})
                if (o == band.a || (band.mode == 0 && o == band.b)) return true;
        }
        return false;
    }();
    if (leak) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Atenção: click ou guia está saindo junto com a banda (PA).");
}

void TesterApp::drawMidi() {
    ImGui::TextWrapped("Escolha a porta da sua pedaleira ou teclado. As mensagens recebidas aparecem abaixo, "
                       "e \"acionou\" indica que alguma regra do mapa foi usada.");
    const char* preview = midiPort_ >= 0 && midiPort_ < int(midiPorts_.size()) ? midiPorts_[size_t(midiPort_)].c_str() : "(nenhuma)";
    ImGui::SetNextItemWidth(320);
    if (ImGui::BeginCombo("Entrada MIDI", preview)) {
        if (ImGui::Selectable("(nenhuma)", midiPort_ < 0)) disconnectMidi();
        for (int i = 0; i < int(midiPorts_.size()); ++i)
            if (ImGui::Selectable(midiPorts_[size_t(i)].c_str(), i == midiPort_)) connectMidi(i);
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Atualizar portas")) refreshMidiPorts();

    ImGui::Separator();
    ImGui::Text("Mensagens recebidas");
    ImGui::BeginChild("log", ImVec2(0, 160), ImGuiChildFlags_Borders);
    {
        std::lock_guard<std::mutex> lock(midiMutex_);
        if (midiLog_.empty()) ImGui::TextDisabled("Nada ainda. Aperte um botão da pedaleira.");
        for (const auto& l : midiLog_) ImGui::TextUnformatted(l.c_str());
    }
    ImGui::EndChild();

    ImGui::Separator();
    ImGui::Text("Mapa MIDI (o que cada botão faz)");
    ImGui::InputTextMultiline("##map", mapText_, sizeof mapText_, ImVec2(-1, 260));
    if (ImGui::Button("Aplicar mapa")) {
        std::lock_guard<std::mutex> lock(midiMutex_);
        std::string err;
        mapStatus_ = midi_ && midi_->loadMap(mapText_, err) ? "Mapa aplicado." : "Erro: " + err;
    }
    ImGui::SameLine();
    if (ImGui::Button("Voltar ao mapa padrão")) std::snprintf(mapText_, sizeof mapText_, "%s", kDefaultMap);
    if (!mapStatus_.empty()) { ImGui::SameLine(); ImGui::TextUnformatted(mapStatus_.c_str()); }
}

void TesterApp::drawHelp() {
    ImGui::TextWrapped(
        "Como testar\n\n"
        "1. Na aba \"Placa de som e saídas\", escolha a placa e o número de saídas e clique em "
        "\"Aplicar e abrir a placa\". Nos alto-falantes do notebook use 2 saídas com \"Estéreo dividido\": "
        "o click e a guia saem no lado esquerdo e a banda no direito. Numa interface com 4 ou mais saídas, "
        "a banda vai na 1-2, o click na 3 e a guia na 4.\n\n"
        "2. Na setlist, clique em \"+ Pasta de VS...\" e escolha a pasta de uma música, com um arquivo de "
        "áudio por instrumento (WAV, MP3 ou FLAC). O app reconhece click, guia, pad e instrumentos pelo nome, "
        "e o tom e o BPM pelo nome da pasta (por exemplo \"Minha Música [E] 72bpm\") ou pelo próprio click. "
        "Selecione a música para ver o que foi reconhecido.\n\n"
        "3. Escolha a transição de cada música para a próxima: parar, automático (com contagem) ou crossfade.\n\n"
        "4. Clique em TOCAR (ou aperte a barra de espaço). Na aba \"Tocar\" você pula de seção, repete a "
        "seção, liga o pad e ajusta o volume de cada faixa.\n\n"
        "5. As seções de um VS novo ainda não estão marcadas. Clique em \"Gravar .palco na pasta\", abra o "
        "arquivo .palco no Bloco de Notas e acrescente linhas como \"section Refrão 9 8\" (nome, compasso "
        "inicial, número de compassos). Remova e adicione a pasta de novo para recarregar.\n\n"
        "6. Na aba MIDI, escolha a porta da pedaleira. Por padrão: program change escolhe a música, a nota 36 "
        "toca e pausa, 37 e 38 vão para a próxima e a anterior, e as notas 48 em diante pulam para as seções.\n\n"
        "A setlist e a placa escolhida ficam salvas para a próxima vez.");
}
