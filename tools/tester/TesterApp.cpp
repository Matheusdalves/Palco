#include "TesterApp.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "RtMidi.h"
#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "palco/Import.h"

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
    applyBusGains();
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
    for (size_t s = 0; s < e.stemDb.size(); ++s) engine_->setStemGain(int(s), dbToGain(e.stemDb[s]));
    applyStemMutes(i);
}

void TesterApp::applyStemMutes(int i) {
    if (!engine_ || i < 0 || i >= int(songs_.size())) return;
    const Entry& e = songs_[size_t(i)];
    const bool anySolo = std::find(e.stemSolo.begin(), e.stemSolo.end(), true) != e.stemSolo.end();
    for (size_t s = 0; s < e.stemMute.size(); ++s) engine_->setStemMute(int(s), e.stemMute[s] || (anySolo && !e.stemSolo[s]));
}

void TesterApp::applyBusGains() {
    if (!engine_) return;
    for (int b = 0; b < palco::kNumBuses; ++b) engine_->setBusGain(b, dbToGain(busDb_[b]) * dbToGain(masterDb_));
}

namespace {

// Amostra de um stem num frame do Engine (canal esquerdo), nas duas formas de guardar áudio.
float stemSampleAt(const palco::Stem& st, int64_t frame) {
    if (st.audio) {
        const int64_t f = int64_t(double(frame) * st.rate);
        return f >= 0 && f < st.audio->frames ? st.audio->sample(f, 0) : 0.0f;
    }
    const size_t i = size_t(frame) * size_t(std::max(1, st.numChannels));
    return frame >= 0 && i < st.samples.size() ? st.samples[i] : 0.0f;
}

// Forma de onda resumida para a linha do tempo. Lê só trechos curtos espalhados
// de até 6 stems da banda (não lê os arquivos inteiros).
std::vector<float> computeOverview(const palco::Song& s, int bins) {
    std::vector<float> out(size_t(bins), 0.0f);
    if (s.lengthFrames <= 0) return out;
    std::vector<const palco::Stem*> band;
    for (const auto& st : s.stems)
        if (st.bus == palco::BusBand || st.bus == palco::BusPad) band.push_back(&st);
    if (band.empty())
        for (const auto& st : s.stems) band.push_back(&st);
    std::vector<const palco::Stem*> pick;
    const size_t want = std::min<size_t>(6, band.size());
    for (size_t k = 0; k < want; ++k) pick.push_back(band[k * band.size() / std::max<size_t>(1, want)]);
    float top = 0;
    for (int b = 0; b < bins; ++b) {
        const int64_t f0 = s.lengthFrames * b / bins, f1 = s.lengthFrames * (b + 1) / bins;
        float sum = 0;
        for (const palco::Stem* st : pick) {
            float peak = 0;
            for (int k = 0; k < 4; ++k) {
                const int64_t start = f0 + (f1 - f0) * k / 4;
                for (int j = 0; j < 48; ++j) peak = std::max(peak, std::fabs(stemSampleAt(*st, start + j)));
            }
            sum += peak;
        }
        out[size_t(b)] = sum;
        top = std::max(top, sum);
    }
    if (top > 0)
        for (float& v : out) v = std::sqrt(v / top);  // raiz: partes baixas continuam visíveis
    return out;
}

}  // namespace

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
    e->stemSolo.assign(e->master->stems.size(), false);
    e->overview = computeOverview(*e->master, 1200);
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
            if (p.size() < 7) continue;  // song, origem, modo, pausa, crossfade, bpm e tom da demo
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
//
// Uma barra fixa em cima (andamento, tempo, transporte e as telas) e uma tela
// por vez: Ao vivo (setlist em cartões, linha do tempo e mixer), Setlist
// (montar e ajustar), Saídas, MIDI e Ajuda.

namespace {

enum Icon { IconPlay, IconPause, IconStop, IconPrev, IconNext, IconLoop, IconStopEnd };

const ImVec4 kAccent(0.32f, 0.89f, 0.64f, 1);  // verde do Palco: tocando / ligado
const ImVec4 kBlue(0.45f, 0.62f, 0.95f, 1);
const ImVec4 kText(0.88f, 0.90f, 0.93f, 1);
const ImVec4 kMuted(0.55f, 0.58f, 0.64f, 1);
const ImVec4 kTile(0.10f, 0.11f, 0.13f, 1);
const char* kBusShort[] = {"Banda", "Click", "Guia", "Pad"};

float ui() { return ImGui::GetFontSize() / 18.0f; }  // escala (DPI) para medidas em pixels
ImU32 col(const ImVec4& c, float a = -1) { return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, a < 0 ? c.w : a)); }
ImU32 col(float r, float g, float b, float a = 1) { return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a)); }

ImFont* bigFont() {
    ImFontAtlas* a = ImGui::GetIO().Fonts;
    return a->Fonts.Size > 1 ? a->Fonts[1] : ImGui::GetFont();
}
float bigSize() { return bigFont() == ImGui::GetFont() ? ImGui::GetFontSize() * 1.6f : bigFont()->FontSize; }

ImVec4 busColor(int bus) {
    switch (bus) {
        case palco::BusClick: return {0.95f, 0.62f, 0.20f, 1};
        case palco::BusGuide: return {0.98f, 0.80f, 0.30f, 1};
        case palco::BusPad: return {0.40f, 0.78f, 0.55f, 1};
        default: return kBlue;
    }
}

ImVec4 roleColor(const std::string& role, int bus) {
    if (bus != palco::BusBand) return busColor(bus);
    if (role == "Bateria") return {0.90f, 0.33f, 0.33f, 1};
    if (role == "Baixo") return {0.62f, 0.42f, 0.95f, 1};
    if (role == "Guitarras") return {0.95f, 0.50f, 0.25f, 1};
    if (role == "Teclas") return {0.30f, 0.60f, 0.98f, 1};
    if (role == "Vozes") return {0.93f, 0.42f, 0.72f, 1};
    if (role == "Cordas") return {0.25f, 0.75f, 0.80f, 1};
    if (role == "Metais") return {0.85f, 0.72f, 0.30f, 1};
    return {0.55f, 0.58f, 0.64f, 1};
}

ImVec4 songColor(const std::string& title) {
    static const ImVec4 pal[] = {{0.16f, 0.40f, 0.78f, 1}, {0.46f, 0.30f, 0.85f, 1}, {0.80f, 0.25f, 0.30f, 1},
                                 {0.80f, 0.47f, 0.15f, 1}, {0.10f, 0.55f, 0.47f, 1}, {0.72f, 0.26f, 0.56f, 1},
                                 {0.30f, 0.50f, 0.22f, 1}};
    unsigned h = 2166136261u;
    for (unsigned char c : title) h = (h ^ c) * 16777619u;
    return pal[h % (sizeof pal / sizeof pal[0])];
}

// Iniciais das duas primeiras palavras (para o "cartão" da música).
std::string initials(const std::string& t) {
    std::string out;
    bool start = true;
    for (size_t i = 0; i < t.size() && out.size() < 2; ++i) {
        const unsigned char c = (unsigned char)t[i];
        if (c == ' ' || c == '-' || c == '_' || c == '(' || c == '[') {
            start = true;
            continue;
        }
        if (start && c < 128 && std::isalnum(c)) out += char(std::toupper(c));
        start = false;
    }
    return out.empty() ? "?" : out;
}

std::string stemLabel(const std::string& name) {
    std::string n = name;
    if (auto dot = n.find_last_of('.'); dot != std::string::npos && n.size() - dot <= 5) n.resize(dot);
    return n;
}

std::string stemRole(const palco::Song& s, const palco::ImportReport& rep, size_t i) {
    const palco::Stem& st = s.stems[i];
    if (st.bus == palco::BusClick) return "Click";
    if (st.bus == palco::BusGuide) return "Guia";
    if (st.bus == palco::BusPad) return "Pad";
    if (i < rep.stems.size() && !rep.stems[i].role.empty()) return rep.stems[i].role;
    return palco::classifyStem(st.name).role;
}

void drawIcon(ImDrawList* dl, int icon, ImVec2 c, float r, ImU32 fg) {
    switch (icon) {
        case IconPlay: dl->AddTriangleFilled({c.x - r * 0.7f, c.y - r}, {c.x - r * 0.7f, c.y + r}, {c.x + r, c.y}, fg); break;
        case IconPause:
            dl->AddRectFilled({c.x - r * 0.8f, c.y - r}, {c.x - r * 0.25f, c.y + r}, fg, 2);
            dl->AddRectFilled({c.x + r * 0.25f, c.y - r}, {c.x + r * 0.8f, c.y + r}, fg, 2);
            break;
        case IconStop: dl->AddRectFilled({c.x - r * 0.8f, c.y - r * 0.8f}, {c.x + r * 0.8f, c.y + r * 0.8f}, fg, 3); break;
        case IconPrev:
            dl->AddRectFilled({c.x - r, c.y - r}, {c.x - r * 0.72f, c.y + r}, fg);
            dl->AddTriangleFilled({c.x + r * 0.8f, c.y - r}, {c.x + r * 0.8f, c.y + r}, {c.x - r * 0.55f, c.y}, fg);
            break;
        case IconNext:
            dl->AddRectFilled({c.x + r * 0.72f, c.y - r}, {c.x + r, c.y + r}, fg);
            dl->AddTriangleFilled({c.x - r * 0.8f, c.y - r}, {c.x - r * 0.8f, c.y + r}, {c.x + r * 0.55f, c.y}, fg);
            break;
        case IconLoop:
            dl->PathArcTo(c, r * 0.85f, 0.6f, 5.6f, 24);
            dl->PathStroke(fg, 0, r * 0.28f);
            dl->AddTriangleFilled({c.x + r * 0.35f, c.y - r * 0.95f}, {c.x + r * 1.05f, c.y - r * 0.35f},
                                  {c.x + r * 0.35f, c.y - r * 0.05f}, fg);
            break;
        case IconStopEnd:
            dl->AddTriangleFilled({c.x - r, c.y - r * 0.8f}, {c.x - r, c.y + r * 0.8f}, {c.x + r * 0.35f, c.y}, fg);
            dl->AddRectFilled({c.x + r * 0.5f, c.y - r}, {c.x + r * 0.85f, c.y + r}, fg);
            break;
    }
}

// Fundo de botão desenhado (normal, passando o mouse, apertado, aceso).
void buttonFrame(ImDrawList* dl, ImVec2 p, ImVec2 size, bool active, const ImVec4& activeCol) {
    const float S = ui();
    const bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    ImVec4 bg = held ? ImVec4(0.24f, 0.27f, 0.33f, 1) : hov ? ImVec4(0.19f, 0.21f, 0.26f, 1) : ImVec4(0.13f, 0.14f, 0.17f, 1);
    if (active) bg = ImVec4(activeCol.x * 0.30f, activeCol.y * 0.30f, activeCol.z * 0.30f, 1);
    dl->AddRectFilled(p, p + size, col(bg), 8 * S);
    if (active) dl->AddRect(p, p + size, col(activeCol, 0.9f), 8 * S, 0, 1.5f * S);
}

// Botão com ícone (e legenda opcional), aceso quando "active".
bool iconButton(const char* id, int icon, ImVec2 size, bool active, const ImVec4& activeCol, const char* caption,
                const char* tip) {
    const float S = ui();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    buttonFrame(dl, p, size, active, activeCol);
    const ImU32 fg = col(active ? activeCol : kText);
    const float r = std::min(size.x, size.y) * (caption ? 0.17f : 0.22f);
    const ImVec2 c(p.x + size.x / 2, p.y + size.y * (caption ? 0.38f : 0.5f));
    drawIcon(dl, icon, c, r, fg);
    if (caption) {
        const ImVec2 ts = ImGui::CalcTextSize(caption);
        dl->AddText({p.x + (size.x - ts.x) / 2, p.y + size.y - ts.y - 5 * S}, col(active ? activeCol : kMuted), caption);
    }
    if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    return pressed;
}

bool textButton(const char* id, const char* text, ImVec2 size, bool active, const ImVec4& activeCol, const char* tip) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    buttonFrame(dl, p, size, active, activeCol);
    const ImVec2 ts = ImGui::CalcTextSize(text);
    dl->AddText({p.x + (size.x - ts.x) / 2, p.y + (size.y - ts.y) / 2}, col(active ? activeCol : kText), text);
    if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    return pressed;
}

void infoTile(const char* id, ImVec2 size, const char* big, const char* small, const ImVec4& bigCol) {
    const float S = ui();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, p + size, col(kTile), 8 * S);
    ImFont* f = bigFont();
    const float fs = bigSize();
    const ImVec2 bs = f->CalcTextSizeA(fs, FLT_MAX, 0, big);
    const ImVec2 ss = ImGui::CalcTextSize(small);
    const float y = p.y + (size.y - bs.y - ss.y) / 2;
    dl->AddText(f, fs, {p.x + (size.x - bs.x) / 2, y}, col(bigCol), big);
    dl->AddText({p.x + (size.x - ss.x) / 2, y + bs.y}, col(kMuted), small);
}

// Uma faixa do mixer: mudo/solo, fader vertical, valor e nome.
bool faderStrip(const char* id, const std::string& name, const ImVec4& c, float* db, bool* mute, bool* solo, float h,
                bool dimmed) {
    const float S = ui();
    const float w = 64 * S;
    bool changed = false;
    ImGui::PushID(id);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(p0, p0 + ImVec2(w, h), col(0.085f, 0.09f, 0.105f), 6 * S);
    dl->AddRectFilled(p0, p0 + ImVec2(w, 4 * S), col(c), 6 * S, ImDrawFlags_RoundCornersTop);

    const float bh = ImGui::GetFrameHeight() * 0.9f;
    const float bw = (w - 14 * S) / 2;
    ImGui::SetCursorScreenPos(p0 + ImVec2(5 * S, 10 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
    if (mute) {
        ImGui::PushStyleColor(ImGuiCol_Button, *mute ? ImVec4(0.85f, 0.25f, 0.25f, 1) : ImVec4(0.16f, 0.18f, 0.22f, 1));
        if (ImGui::Button("M", ImVec2(bw, bh))) {
            *mute = !*mute;
            changed = true;
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Mudo");
    }
    if (solo) {
        ImGui::SetCursorScreenPos(p0 + ImVec2(5 * S + bw + 4 * S, 10 * S));
        ImGui::PushStyleColor(ImGuiCol_Button, *solo ? ImVec4(0.95f, 0.75f, 0.20f, 1) : ImVec4(0.16f, 0.18f, 0.22f, 1));
        ImGui::PushStyleColor(ImGuiCol_Text, *solo ? ImVec4(0.1f, 0.1f, 0.1f, 1) : kText);
        if (ImGui::Button("S", ImVec2(bw, bh))) {
            *solo = !*solo;
            changed = true;
        }
        ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Solo (ouvir só as faixas em solo)");
    }
    ImGui::PopStyleVar();

    const float textH = ImGui::GetTextLineHeight();
    const float top = 10 * S + bh + 8 * S;
    const float fh = std::max(40.0f * S, h - top - textH * 2 - 14 * S);
    const float fw = 26 * S;
    const ImVec2 fp = p0 + ImVec2((w - fw) / 2, top);
    // trilho e marca de 0 dB
    dl->AddRectFilled(fp + ImVec2(fw / 2 - 2 * S, 0), fp + ImVec2(fw / 2 + 2 * S, fh), col(0.03f, 0.035f, 0.04f), 2 * S);
    const float y0 = fp.y + fh * (1 - 40.0f / 46.0f);
    dl->AddLine({fp.x - 3 * S, y0}, {fp.x + 4 * S, y0}, col(kMuted, 0.8f), 1);
    ImGui::SetCursorScreenPos(fp);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(1, 1, 1, 0.04f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(1, 1, 1, 0.06f));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(c.x, c.y, c.z, dimmed ? 0.35f : 1));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(1, 1, 1, 1));
    ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 14 * S);
    if (ImGui::VSliderFloat("##f", ImVec2(fw, fh), db, -40, 6, " ")) changed = true;
    char val[24];
    if (*db <= -40) std::snprintf(val, sizeof val, "-inf");
    else std::snprintf(val, sizeof val, "%+.0f dB", *db);
    if (ImGui::IsItemHovered()) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            *db = 0;
            changed = true;
        }
        ImGui::SetTooltip("%s\n%s\nClique duplo: volta a 0 dB", name.c_str(), val);
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(5);

    const float ty = fp.y + fh + 6 * S;
    const ImVec2 vs = ImGui::CalcTextSize(val);
    dl->AddText({p0.x + (w - vs.x) / 2, ty}, col(kMuted), val);
    const ImVec2 ns = ImGui::CalcTextSize(name.c_str());
    dl->PushClipRect(p0 + ImVec2(3 * S, 0), p0 + ImVec2(w - 3 * S, h), true);
    dl->AddText({ns.x < w - 6 * S ? p0.x + (w - ns.x) / 2 : p0.x + 3 * S, ty + textH + 2 * S}, col(dimmed ? kMuted : kText),
                name.c_str());
    dl->PopClipRect();

    ImGui::SetCursorScreenPos(p0);
    ImGui::Dummy(ImVec2(w, h));
    ImGui::PopID();
    return changed;
}

}  // namespace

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
    drawHeader();
    ImGui::Dummy(ImVec2(0, 2 * ui()));
    const float footerH = ImGui::GetTextLineHeightWithSpacing() + 4 * ui();
    ImGui::BeginChild("view", ImVec2(0, -footerH));
    switch (view_) {
        case 0: drawLive(); break;
        case 1: drawSetlistView(); break;
        case 2:
            ImGui::BeginChild("outs", ImVec2(0, 0), ImGuiChildFlags_Borders);
            drawOutputs();
            ImGui::EndChild();
            break;
        case 3:
            ImGui::BeginChild("midi", ImVec2(0, 0), ImGuiChildFlags_Borders);
            drawMidi();
            ImGui::EndChild();
            break;
        default:
            ImGui::BeginChild("help", ImVec2(0, 0), ImGuiChildFlags_Borders);
            drawHelp();
            ImGui::EndChild();
            break;
    }
    ImGui::EndChild();
    drawFooter();
    ImGui::End();

    // Atalho: barra de espaço toca/pausa quando nenhum campo de texto está ativo.
    if (engine_ && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Space, false))
        engine_->isPlaying() ? engine_->pause() : engine_->play();
}

void TesterApp::drawHeader() {
    const float S = ui();
    const float H = 64 * S;
    const int cur = engine_ ? engine_->currentSong() : -1;
    const palco::Song* s = cur >= 0 && cur < int(songs_.size()) ? songs_[size_t(cur)].master.get() : nullptr;
    const bool playing = engine_ && engine_->isPlaying();
    const float x0 = ImGui::GetCursorPosX();
    const float fullW = ImGui::GetContentRegionAvail().x;

    // Andamento e compasso
    char big[48], small[96];
    if (s) {
        std::snprintf(big, sizeof big, "%g", s->bpm);
        std::snprintf(small, sizeof small, "BPM · %d/4", s->beatsPerBar);
    } else {
        std::snprintf(big, sizeof big, "--");
        std::snprintf(small, sizeof small, "BPM");
    }
    infoTile("bpm", ImVec2(84 * S, H), big, small, kText);
    ImGui::SameLine();

    // Tempo e posição na música
    ImVec4 timeCol = kText;
    if (s) {
        const double pos = double(engine_->positionFrames());
        const double bar = (pos - double(s->gridOffset)) / s->framesPerBar();
        const int beat = int(std::floor((bar - std::floor(bar)) * s->beatsPerBar)) + 1;
        if (pos < 0) {
            std::snprintf(big, sizeof big, "contagem");
            timeCol = kAccent;
        } else {
            std::snprintf(big, sizeof big, "%s", fmtTime(pos / s->sampleRate).c_str());
        }
        std::snprintf(small, sizeof small, "compasso %d.%d · de %s", pos < 0 ? 0 : bar < 0 ? 1 : int(std::floor(bar)) + 1,
                      pos < 0 ? 0 : bar < 0 ? 1 : beat, fmtTime(double(s->lengthFrames) / s->sampleRate).c_str());
    } else {
        std::snprintf(big, sizeof big, "0:00");
        std::snprintf(small, sizeof small, "sem música");
    }
    infoTile("time", ImVec2(190 * S, H), big, small, timeCol);
    ImGui::SameLine();

    const bool pad = engine_ && engine_->isPadEnabled();
    if (textButton("pad", "PAD", ImVec2(64 * S, H), pad, busColor(palco::BusPad), "Pad contínuo no tom da música") && engine_)
        engine_->setPadEnabled(!pad);
    ImGui::SameLine(0, 14 * S);
    if (iconButton("prev", IconPrev, ImVec2(64 * S, H), false, kAccent, nullptr, "Música anterior") && engine_)
        engine_->previousSong();
    ImGui::SameLine();
    if (iconButton("play", playing ? IconPause : IconPlay, ImVec2(130 * S, H), playing, kAccent, nullptr,
                   playing ? "Pausar (espaço)" : "Tocar (espaço)") &&
        engine_)
        playing ? engine_->pause() : engine_->play();
    ImGui::SameLine();
    if (iconButton("stop", IconStop, ImVec2(64 * S, H), false, kAccent, nullptr, "Parar e voltar ao início") && engine_) {
        engine_->pause();
        engine_->seek(0);
    }
    ImGui::SameLine();
    if (iconButton("next", IconNext, ImVec2(64 * S, H), false, kAccent, nullptr, "Próxima música") && engine_)
        engine_->nextSong();
    ImGui::SameLine(0, 14 * S);
    const bool loop = engine_ && engine_->isLoopEnabled();
    if (iconButton("loop", IconLoop, ImVec2(78 * S, H), loop, kBlue, "Repetir", "Repetir a seção atual até desligar") && engine_)
        engine_->setLoopSection(!loop);
    ImGui::SameLine();
    if (iconButton("stopend", IconStopEnd, ImVec2(92 * S, H), false, kAccent, "Parar no fim", "Parar no fim da seção atual") &&
        engine_)
        engine_->setStopAtSectionEnd(true);

    // Telas, alinhadas à direita (ou na linha de baixo, se não couber)
    const char* views[] = {"Ao vivo", "Setlist", "Saídas", "MIDI", "Ajuda"};
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    float navW = -spacing;
    float widths[5];
    for (int i = 0; i < 5; ++i) {
        widths[i] = ImGui::CalcTextSize(views[i]).x + 28 * S;
        navW += widths[i] + spacing;
    }
    const float used = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + spacing * 2;
    if (used + navW <= x0 + fullW) ImGui::SameLine(x0 + fullW - navW);
    else ImGui::SetCursorPosX(x0 + fullW - navW);
    for (int i = 0; i < 5; ++i) {
        if (i) ImGui::SameLine();
        char id[16];
        std::snprintf(id, sizeof id, "view%d", i);
        if (textButton(id, views[i], ImVec2(widths[i], H), view_ == i, kBlue, nullptr)) view_ = i;
    }
}

void TesterApp::drawFooter() {
    const float S = ui();
    ImGui::Dummy(ImVec2(0, 2 * S));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float r = 4 * S, h = ImGui::GetTextLineHeight();
    dl->AddCircleFilled({p.x + r + 2 * S, p.y + h / 2}, r, col(deviceOpen_ ? kAccent : ImVec4(0.9f, 0.3f, 0.3f, 1)));
    ImGui::SetCursorScreenPos({p.x + 2 * r + 8 * S, p.y});
    if (deviceOpen_) ImGui::TextColored(kMuted, "%s", audioStatus_.c_str());
    else ImGui::TextColored(ImVec4(1, 0.45f, 0.45f, 1), "Sem saída de áudio: veja a tela Saídas. %s", audioStatus_.c_str());
    if (!loads_.empty()) {
        static const char* spin = "|/-\\";
        ImGui::SameLine(0, 24 * S);
        ImGui::TextColored(ImVec4(0.45f, 0.7f, 1, 1), "%c carregando %d música(s)", spin[int(ImGui::GetTime() * 8) % 4],
                           int(loads_.size()));
    }
    if (!message_.empty()) {
        ImGui::SameLine(0, 24 * S);
        const std::string first = message_.substr(0, message_.find('\n'));
        ImGui::TextColored(ImVec4(1, 0.55f, 0.4f, 1), "%s", first.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", message_.c_str());
    }
}

// ---------- Ao vivo ----------

void TesterApp::drawLive() {
    const float S = ui();
    drawSongStrip();
    const int cur = engine_ ? engine_->currentSong() : -1;
    if (cur < 0 || cur >= int(songs_.size())) {
        ImGui::Dummy(ImVec2(0, 30 * S));
        ImGui::TextColored(kMuted, "Nenhuma música na setlist.");
        if (ImGui::Button("Montar a setlist")) view_ = 1;
        return;
    }
    Entry& e = songs_[size_t(cur)];
    ImGui::BeginChild("timeline", ImVec2(0, 150 * S), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    drawTimeline(e);
    ImGui::EndChild();
    drawMixer(e);
}

void TesterApp::drawSongStrip() {
    const float S = ui();
    const float cardW = 184 * S, artH = 78 * S, titleH = ImGui::GetTextLineHeight() + 12 * S, cardH = artH + titleH;
    ImGui::BeginChild("strip", ImVec2(0, cardH + ImGui::GetStyle().ScrollbarSize + 10 * S), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const int cur = engine_ ? engine_->currentSong() : -1;
    ImFont* bf = bigFont();
    const float bs = bigSize();
    for (int i = 0; i < int(songs_.size()); ++i) {
        const Entry& e = songs_[size_t(i)];
        const palco::Song& s = *e.master;
        ImGui::PushID(i);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("card", ImVec2(cardW, cardH))) selected_ = i;
        const bool hov = ImGui::IsItemHovered();
        if (hov && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && engine_) engine_->goToSong(i);
        if (hov) ImGui::SetTooltip("%s\nClique duplo: ir para esta música", s.title.c_str());

        const ImVec4 c = songColor(s.title);
        dl->AddRectFilled(p, p + ImVec2(cardW, artH), col(c, hov ? 1.0f : 0.85f), 8 * S, ImDrawFlags_RoundCornersTop);
        // faixas diagonais discretas para dar textura ao cartão
        dl->PushClipRect(p, p + ImVec2(cardW, artH), true);
        for (float k = -artH; k < cardW; k += 22 * S)
            dl->AddLine({p.x + k, p.y + artH}, {p.x + k + artH, p.y}, col(1, 1, 1, 0.05f), 6 * S);
        dl->PopClipRect();
        const std::string ini = initials(s.title);
        const ImVec2 is = bf->CalcTextSizeA(bs, FLT_MAX, 0, ini.c_str());
        dl->AddText(bf, bs, {p.x + (cardW - is.x) / 2, p.y + (artH - is.y) / 2 - 4 * S}, col(1, 1, 1, 0.92f), ini.c_str());
        char tag[64];
        std::snprintf(tag, sizeof tag, "%d", i + 1);
        dl->AddText({p.x + 8 * S, p.y + 6 * S}, col(1, 1, 1, 0.8f), tag);
        std::snprintf(tag, sizeof tag, "%s · %g BPM", s.key >= 0 ? kKeys[s.key] : "?", s.bpm);
        const ImVec2 ts = ImGui::CalcTextSize(tag);
        dl->AddRectFilled({p.x + 6 * S, p.y + artH - ts.y - 10 * S}, {p.x + 14 * S + ts.x, p.y + artH - 4 * S}, col(0, 0, 0, 0.35f),
                          4 * S);
        dl->AddText({p.x + 10 * S, p.y + artH - ts.y - 7 * S}, col(1, 1, 1, 0.95f), tag);
        if (i + 1 < int(songs_.size())) {
            const Transition& t = e.transition;
            if (t.mode == TransitionMode::Crossfade) std::snprintf(tag, sizeof tag, "-> mistura %gs", t.crossfadeSeconds);
            else if (t.mode == TransitionMode::AutoAdvance) std::snprintf(tag, sizeof tag, "-> segue %gs", t.gapSeconds);
            else std::snprintf(tag, sizeof tag, "-> para");
            const ImVec2 trs = ImGui::CalcTextSize(tag);
            dl->AddRectFilled({p.x + cardW - trs.x - 14 * S, p.y + 4 * S}, {p.x + cardW - 4 * S, p.y + trs.y + 10 * S},
                              col(0, 0, 0, 0.35f), 4 * S);
            dl->AddText({p.x + cardW - trs.x - 9 * S, p.y + 7 * S}, col(1, 1, 1, 0.9f), tag);
        }
        dl->AddRectFilled({p.x, p.y + artH}, p + ImVec2(cardW, cardH), col(kTile), 8 * S, ImDrawFlags_RoundCornersBottom);
        float tx = p.x + 8 * S;
        const float ty = p.y + artH + 6 * S;
        if (i == cur) {
            const float th = ImGui::GetTextLineHeight();
            drawIcon(dl, IconPlay, {tx + 5 * S, ty + th / 2}, 5 * S, col(kAccent));
            tx += 16 * S;
        }
        dl->PushClipRect({tx, p.y + artH}, p + ImVec2(cardW - 6 * S, cardH), true);
        dl->AddText({tx, ty}, col(i == cur ? kAccent : kText), s.title.c_str());
        dl->PopClipRect();
        if (i == cur) dl->AddRect(p, p + ImVec2(cardW, cardH), col(kAccent), 8 * S, 0, 2.5f * S);
        else if (i == selected_) dl->AddRect(p, p + ImVec2(cardW, cardH), col(1, 1, 1, 0.55f), 8 * S, 0, 1.5f * S);
        ImGui::PopID();
        ImGui::SameLine(0, 10 * S);
    }
    // músicas ainda carregando
    for (size_t k = 0; k < loads_.size(); ++k) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(cardW, cardH));
        dl->AddRectFilled(p, p + ImVec2(cardW, cardH), col(kTile), 8 * S);
        const auto u = fs::u8path(loads_[k].source).filename().u8string();
        const std::string name = loads_[k].source == "demo" ? "demo" : std::string(u.begin(), u.end());
        static const char* spin = "|/-\\";
        char line[32];
        std::snprintf(line, sizeof line, "%c carregando", spin[int(ImGui::GetTime() * 8) % 4]);
        dl->AddText({p.x + 10 * S, p.y + 10 * S}, col(0.45f, 0.7f, 1, 1), line);
        dl->PushClipRect(p, p + ImVec2(cardW - 6 * S, cardH), true);
        dl->AddText({p.x + 10 * S, p.y + 34 * S}, col(kMuted), name.c_str());
        dl->PopClipRect();
        ImGui::SameLine(0, 10 * S);
    }
    // adicionar
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 sz(96 * S, cardH);
        if (ImGui::InvisibleButton("add", sz)) view_ = 1;
        const bool hov = ImGui::IsItemHovered();
        dl->AddRect(p, p + sz, col(1, 1, 1, hov ? 0.5f : 0.22f), 8 * S, 0, 1.5f * S);
        const ImVec2 ps = bf->CalcTextSizeA(bs, FLT_MAX, 0, "+");
        dl->AddText(bf, bs, {p.x + (sz.x - ps.x) / 2, p.y + sz.y * 0.22f}, col(kMuted), "+");
        const ImVec2 ls = ImGui::CalcTextSize("Adicionar");
        dl->AddText({p.x + (sz.x - ls.x) / 2, p.y + sz.y * 0.22f + ps.y}, col(kMuted), "Adicionar");
        if (hov) ImGui::SetTooltip("Adicionar música (tela Setlist)");
    }
    ImGui::EndChild();
}

void TesterApp::drawTimeline(Entry& e) {
    const float S = ui();
    const palco::Song& s = *e.master;
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Linha de informações e "quando pular"
    ImGui::TextUnformatted(s.title.c_str());
    ImGui::SameLine();
    ImGui::TextColored(kMuted, "  tom %s · %g BPM · %d/4 · click %s · %d seção(ões)", s.key >= 0 ? kKeys[s.key] : "?", s.bpm,
                       s.beatsPerBar, s.generateClick ? "do app" : "do VS", int(s.sections.size()));
    const float comboW = 170 * S;
    const float labelW = ImGui::CalcTextSize("Ao pular de seção:").x;
    ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - comboW - labelW - ImGui::GetStyle().ItemSpacing.x);
    ImGui::TextColored(kMuted, "Ao pular de seção:");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(comboW);
    ImGui::Combo("##quant", &quantize_, kQuantNames, 4);

    const float w = ImGui::GetContentRegionAvail().x;
    const float chipH = 26 * S;
    const float h = std::max(60.0f * S, ImGui::GetContentRegionAvail().y - ImGui::GetTextLineHeight() - 4 * S);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("tl", ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const double len = double(std::max<int64_t>(1, s.lengthFrames));
    auto X = [&](double f) { return p.x + float(std::clamp(f / len, 0.0, 1.0)) * w; };
    const ImVec2 b0(p.x, p.y + chipH + 4 * S), b1(p.x + w, p.y + h);
    dl->AddRectFilled(b0, b1, col(0.075f, 0.08f, 0.095f), 6 * S);

    // seções: etiqueta em cima, faixa de cor atrás da forma de onda
    const int curSec = engine_->currentSection();
    for (int i = 0; i < int(s.sections.size()); ++i) {
        const auto& sec = s.sections[size_t(i)];
        const float x0 = X(double(s.barToFrame(sec.startBar))), x1 = X(double(s.sectionEnd(i)));
        const ImVec4 c = sectionColor(sec.name);
        dl->AddRectFilled({x0, b0.y}, {x1, b1.y}, col(c, i == curSec ? 0.16f : 0.08f));
        dl->AddLine({x0, b0.y}, {x0, b1.y}, col(c, 0.7f), 1.5f * S);
        dl->AddRectFilled({x0 + 1, p.y}, {x1 - 1, p.y + chipH}, col(c, i == curSec ? 0.95f : 0.45f), 5 * S);
        dl->PushClipRect({x0 + 4 * S, p.y}, {x1 - 4 * S, p.y + chipH}, true);
        char lab[160];
        std::snprintf(lab, sizeof lab, "%s  (%d)", sec.name.c_str(), sec.lengthBars);
        dl->AddText({x0 + 8 * S, p.y + (chipH - ImGui::GetTextLineHeight()) / 2}, col(1, 1, 1, i == curSec ? 1.0f : 0.8f), lab);
        dl->PopClipRect();
    }
    // forma de onda
    const float mid = (b0.y + b1.y) / 2, amp = (b1.y - b0.y) * 0.42f;
    const double pos = double(std::max<int64_t>(0, engine_->positionFrames()));
    const float xp = X(pos);
    if (!e.overview.empty()) {
        const int n = int(e.overview.size());
        const float step = std::max(1.0f, 2 * S);
        for (float x = p.x; x < p.x + w; x += step) {
            const int k = std::clamp(int((x - p.x) / w * float(n)), 0, n - 1);
            const float a = std::max(1.0f, e.overview[size_t(k)] * amp);
            dl->AddLine({x, mid - a}, {x, mid + a}, x <= xp ? col(kAccent, 0.85f) : col(0.70f, 0.73f, 0.80f, 0.55f), step * 0.7f);
        }
    }
    // compassos
    const double fpb = s.framesPerBar();
    if (fpb > 0) {
        const float ppb = float(double(w) * fpb / len);
        int stepBars = 1;
        while (ppb * float(stepBars) < 8 * S && stepBars < 4096) stepBars *= 2;
        const int totalBars = int(std::ceil((len - double(s.gridOffset)) / fpb));
        for (int bar = 1; bar <= totalBars; bar += stepBars) {
            const float x = X(double(s.barToFrame(bar)));
            const bool major = ((bar - 1) / stepBars) % 4 == 0;
            dl->AddLine({x, b1.y - (major ? 9 : 5) * S}, {x, b1.y}, col(1, 1, 1, major ? 0.30f : 0.14f), 1);
        }
    }
    // cursor
    dl->AddLine({xp, p.y}, {xp, b1.y}, col(1, 1, 1), 2 * S);
    dl->AddTriangleFilled({xp - 6 * S, p.y}, {xp + 6 * S, p.y}, {xp, p.y + 8 * S}, col(1, 1, 1));

    // clique: na etiqueta pula para a seção (quantizado); na forma de onda vai para o ponto
    const ImVec2 m = ImGui::GetMousePos();
    const double fAt = std::clamp(double(m.x - p.x) / double(w), 0.0, 1.0) * len;
    int secAt = -1;
    for (int i = 0; i < int(s.sections.size()); ++i)
        if (fAt >= double(s.barToFrame(s.sections[size_t(i)].startBar)) && fAt < double(s.sectionEnd(i))) secAt = i;
    if (hov) {
        dl->AddLine({m.x, b0.y}, {m.x, b1.y}, col(1, 1, 1, 0.25f), 1);
        if (m.y < p.y + chipH && secAt >= 0)
            ImGui::SetTooltip("Pular para %s (%s)", s.sections[size_t(secAt)].name.c_str(), kQuantNames[quantize_]);
        else
            ImGui::SetTooltip("Ir para %s", fmtTime(fAt / s.sampleRate).c_str());
    }
    if (clicked) {
        if (m.y < p.y + chipH && secAt >= 0) engine_->jumpToSection(secAt, Quantize(quantize_));
        else engine_->seek(int64_t(fAt));
    }
    ImGui::TextColored(kMuted, "%s", fmtTime(pos / s.sampleRate).c_str());
    const std::string total = fmtTime(len / s.sampleRate);
    ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(total.c_str()).x);
    ImGui::TextColored(kMuted, "%s", total.c_str());
}

void TesterApp::drawMixer(Entry& e) {
    const float S = ui();
    const palco::Song& s = *e.master;
    const float stripStep = 64 * S + ImGui::GetStyle().ItemSpacing.x;
    const float busW = 5 * stripStep + ImGui::GetStyle().WindowPadding.x * 2;
    const float h = std::max(220.0f * S, ImGui::GetContentRegionAvail().y);
    const int cur = engine_->currentSong();

    ImGui::BeginChild("stems", ImVec2(-busW - ImGui::GetStyle().ItemSpacing.x, h), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_HorizontalScrollbar);
    const bool anySolo = std::find(e.stemSolo.begin(), e.stemSolo.end(), true) != e.stemSolo.end();
    ImGui::TextColored(kMuted, "FAIXAS (%d)%s", int(s.stems.size()), anySolo ? "   · solo ligado" : "");
    if (anySolo) {
        ImGui::SameLine();
        if (ImGui::SmallButton("tirar solos")) {
            std::fill(e.stemSolo.begin(), e.stemSolo.end(), false);
            applyStemMutes(cur);
        }
    }
    const float sh = ImGui::GetContentRegionAvail().y - ImGui::GetStyle().ScrollbarSize - 2 * S;
    for (size_t i = 0; i < s.stems.size(); ++i) {
        const std::string role = stemRole(s, e.report, i);
        bool m = e.stemMute[i], so = e.stemSolo[i];
        const bool silent = m || (anySolo && !so);
        if (i) ImGui::SameLine();
        if (faderStrip(std::to_string(i).c_str(), stemLabel(s.stems[i].name), roleColor(role, s.stems[i].bus), &e.stemDb[i], &m,
                       &so, sh, silent)) {
            engine_->setStemGain(int(i), dbToGain(e.stemDb[i]));
            if (m != bool(e.stemMute[i]) || so != bool(e.stemSolo[i])) {
                e.stemMute[i] = m;
                e.stemSolo[i] = so;
                applyStemMutes(cur);
            }
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginChild("buses", ImVec2(0, h), ImGuiChildFlags_Borders);
    ImGui::TextColored(kMuted, "GERAIS");
    const float bh = ImGui::GetContentRegionAvail().y - 2 * S;
    for (int b = 0; b < palco::kNumBuses; ++b) {
        if (b) ImGui::SameLine();
        if (faderStrip(kBusShort[b], kBusShort[b], busColor(b), &busDb_[b], nullptr, nullptr, bh, busDb_[b] <= -40))
            applyBusGains();
    }
    ImGui::SameLine();
    if (faderStrip("master", "Master", ImVec4(0.9f, 0.9f, 0.92f, 1), &masterDb_, nullptr, nullptr, bh, masterDb_ <= -40))
        applyBusGains();
    ImGui::EndChild();
}

// ---------- Setlist ----------

void TesterApp::drawSetlistView() {
    const float S = ui();
    const float leftW = std::max(380.0f * S, ImGui::GetContentRegionAvail().x * 0.48f);
    ImGui::BeginChild("sl_list", ImVec2(leftW, 0), ImGuiChildFlags_Borders);
    drawSetlistList();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("sl_song", ImVec2(0, 0), ImGuiChildFlags_Borders);
    drawSongDetails();
    ImGui::EndChild();
}

void TesterApp::drawSetlistList() {
    const float S = ui();
    ImGui::TextColored(kMuted, "ADICIONAR MÚSICA");
    ImGui::SetNextItemWidth(-110 * S);
    const bool enter = ImGui::InputTextWithHint("##path", "cole aqui o caminho da pasta do VS", pathBuf_, sizeof pathBuf_,
                                                ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((ImGui::Button("Adicionar", ImVec2(-1, 0)) || enter) && pathBuf_[0]) {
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
    if (ImGui::Button("Procurar pasta...")) {
        const std::string folder = pickFolder_ ? pickFolder_() : std::string();
        if (!folder.empty()) {
            message_.clear();
            startLoad(folder, 0, 0, Transition{});
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("+ Música demo")) {
        std::string err;
        static int k = 0;
        k = (k + 5) % 12;
        addSource("demo", 80 + 10 * (k % 5), k, Transition{}, err);
        pushSetlist();
        saveSettings();
    }
    if (!loads_.empty()) {
        static const char* spin = "|/-\\";
        const auto u = fs::u8path(loads_.front().source).filename().u8string();
        ImGui::TextColored(ImVec4(0.45f, 0.7f, 1, 1), "%c Carregando %s%s", spin[int(ImGui::GetTime() * 8) % 4],
                           loads_.front().source == "demo" ? "demo" : std::string(u.begin(), u.end()).c_str(),
                           loads_.size() > 1 ? (" (+" + std::to_string(loads_.size() - 1) + ")").c_str() : "");
    }
    if (!message_.empty()) ImGui::TextColored(ImVec4(1, 0.55f, 0.4f, 1), "%s", message_.c_str());
    ImGui::Dummy(ImVec2(0, 6 * S));
    ImGui::TextColored(kMuted, "ORDEM DAS MÚSICAS");
    ImGui::Separator();

    const int cur = engine_ ? engine_->currentSong() : -1;
    for (int i = 0; i < int(songs_.size()); ++i) {
        const Entry& e = songs_[size_t(i)];
        char label[512];
        std::snprintf(label, sizeof label, "%d.  %s##s%d", i + 1, e.master->title.c_str(), i);
        if (i == cur) ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
        if (ImGui::Selectable(label, selected_ == i, ImGuiSelectableFlags_AllowDoubleClick)) {
            selected_ = i;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && engine_) engine_->goToSong(i);
        }
        if (i == cur) ImGui::PopStyleColor();
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 130 * S);
        ImGui::TextColored(kMuted, "%s · %g BPM", e.master->key >= 0 ? kKeys[e.master->key] : "?", e.master->bpm);
        if (i + 1 < int(songs_.size())) {
            const Transition& t = e.transition;
            if (t.mode == TransitionMode::Crossfade) ImGui::TextDisabled("        mistura (crossfade) de %g s", t.crossfadeSeconds);
            else if (t.mode == TransitionMode::AutoAdvance) ImGui::TextDisabled("        segue sozinho, contagem de %g s", t.gapSeconds);
            else ImGui::TextDisabled("        para no fim");
        }
    }
    if (songs_.empty()) ImGui::TextColored(kMuted, "A setlist está vazia.");
    ImGui::Separator();
    ImGui::TextDisabled("Clique para editar à direita. Clique duplo: ir para a música.");
}

void TesterApp::drawSongDetails() {
    const float S = ui();
    if (selected_ < 0 || selected_ >= int(songs_.size())) {
        ImGui::TextColored(kMuted, "Selecione uma música na lista.");
        return;
    }
    Entry& e = songs_[size_t(selected_)];
    ImGui::PushFont(bigFont());
    ImGui::TextUnformatted(e.master->title.c_str());
    ImGui::PopFont();
    ImGui::TextColored(kMuted, "tom %s · %g BPM · %d/4 · %d faixas · %s", e.master->key >= 0 ? kKeys[e.master->key] : "?",
                       e.master->bpm, e.master->beatsPerBar, int(e.master->stems.size()),
                       fmtTime(double(e.master->lengthFrames) / e.master->sampleRate).c_str());
    ImGui::Dummy(ImVec2(0, 6 * S));

    bool changed = false;
    ImGui::TextColored(kMuted, "DEPOIS DESTA MÚSICA");
    int mode = int(e.transition.mode);
    ImGui::SetNextItemWidth(260 * S);
    const char* transLabels[] = {"Parar", "Seguir sozinho (com contagem)", "Misturar (crossfade)"};
    if (ImGui::Combo("##trans", &mode, transLabels, 3)) {
        e.transition.mode = TransitionMode(mode);
        changed = true;
    }
    if (e.transition.mode == TransitionMode::AutoAdvance) {
        ImGui::SetNextItemWidth(260 * S);
        float g = float(e.transition.gapSeconds);
        if (ImGui::SliderFloat("contagem (s)", &g, 0, 8, "%.1f")) e.transition.gapSeconds = g;
        if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;
    } else if (e.transition.mode == TransitionMode::Crossfade) {
        ImGui::SetNextItemWidth(260 * S);
        float x = float(e.transition.crossfadeSeconds);
        if (ImGui::SliderFloat("mistura (s)", &x, 0.5f, 12, "%.1f")) e.transition.crossfadeSeconds = x;
        if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;
    }
    ImGui::Dummy(ImVec2(0, 4 * S));
    if (ImGui::Button("Subir") && selected_ > 0) {
        std::swap(songs_[size_t(selected_)], songs_[size_t(selected_ - 1)]);
        --selected_;
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Descer") && selected_ + 1 < int(songs_.size())) {
        std::swap(songs_[size_t(selected_)], songs_[size_t(selected_ + 1)]);
        ++selected_;
        changed = true;
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.45f, 0.14f, 0.14f, 1));
    const bool remove = ImGui::Button("Tirar da setlist");
    ImGui::PopStyleColor();
    if (remove) {
        songs_.erase(songs_.begin() + selected_);
        selected_ = std::min(selected_, int(songs_.size()) - 1);
        pushSetlist();
        saveSettings();
        return;
    }
    if (changed) {
        pushSetlist();
        saveSettings();
    }
    ImGui::TextDisabled("Mudar a setlist para a música que estiver tocando.");

    if (e.source == "demo") return;
    ImGui::Dummy(ImVec2(0, 8 * S));
    ImGui::TextColored(kMuted, "O QUE O PALCO RECONHECEU");
    ImGui::Separator();
    ImGui::TextWrapped("Pasta: %s", e.report.folder.empty() ? e.source.c_str() : e.report.folder.c_str());
    if (e.report.fromPalcoFile) ImGui::TextUnformatted("Usando o arquivo .palco da pasta.");
    ImGui::Text("Tom: %s  (%s)", e.master->key >= 0 ? kKeys[e.master->key] : "?",
                e.report.keySource.empty() ? "-" : e.report.keySource.c_str());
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
    ImGui::Dummy(ImVec2(0, 6 * S));
    if (ImGui::BeginTable("stemroles", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Faixa", ImGuiTableColumnFlags_WidthStretch, 3);
        ImGui::TableSetupColumn("Tipo", ImGuiTableColumnFlags_WidthStretch, 2);
        ImGui::TableSetupColumn("Sai em", ImGuiTableColumnFlags_WidthStretch, 2);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < e.master->stems.size(); ++i) {
            const auto& st = e.master->stems[i];
            const std::string role = stemRole(*e.master, e.report, i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(stemLabel(st.name).c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(roleColor(role, st.bus), "%s", role.c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(kMuted, "%s", kBusNames[std::clamp(st.bus, 0, palco::kNumBuses - 1)]);
        }
        ImGui::EndTable();
    }
}

// ---------- Saídas, MIDI e Ajuda ----------

void TesterApp::drawOutputs() {
    ImGui::TextColored(kMuted, "PLACA DE SOM");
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

    ImGui::Dummy(ImVec2(0, 8));
    ImGui::TextColored(kMuted, "PARA ONDE VAI CADA PARTE (saídas começando em 1)");
    ImGui::Separator();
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
            ImGui::TextColored(busColor(b), "%s", kBusNames[b]);
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(120);
            changed |= ImGui::Combo("##mode", &r.mode, modes, 3);
            auto outCombo = [&](const char* id, int& v) {
                v = std::clamp(v, 0, outputs_ - 1);
                ImGui::SetNextItemWidth(120);
                if (ImGui::BeginCombo(id, outNames[size_t(v)].c_str())) {
                    for (int o = 0; o < outputs_; ++o)
                        if (ImGui::Selectable(outNames[size_t(o)].c_str(), o == v)) {
                            v = o;
                            changed = true;
                        }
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
    if (ImGui::Button("Voltar ao roteamento padrão")) {
        defaultRoutes();
        applyRoutes();
    }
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
    ImGui::TextColored(kMuted, "ENTRADA MIDI");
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

    ImGui::Dummy(ImVec2(0, 8));
    ImGui::TextColored(kMuted, "MENSAGENS RECEBIDAS");
    ImGui::BeginChild("log", ImVec2(0, 160), ImGuiChildFlags_Borders);
    {
        std::lock_guard<std::mutex> lock(midiMutex_);
        if (midiLog_.empty()) ImGui::TextDisabled("Nada ainda. Aperte um botão da pedaleira.");
        for (const auto& l : midiLog_) ImGui::TextUnformatted(l.c_str());
    }
    ImGui::EndChild();

    ImGui::Dummy(ImVec2(0, 8));
    ImGui::TextColored(kMuted, "MAPA MIDI (o que cada botão faz)");
    ImGui::InputTextMultiline("##map", mapText_, sizeof mapText_, ImVec2(-1, 260));
    if (ImGui::Button("Aplicar mapa")) {
        std::lock_guard<std::mutex> lock(midiMutex_);
        std::string err;
        mapStatus_ = midi_ && midi_->loadMap(mapText_, err) ? "Mapa aplicado." : "Erro: " + err;
    }
    ImGui::SameLine();
    if (ImGui::Button("Voltar ao mapa padrão")) std::snprintf(mapText_, sizeof mapText_, "%s", kDefaultMap);
    if (!mapStatus_.empty()) {
        ImGui::SameLine();
        ImGui::TextUnformatted(mapStatus_.c_str());
    }
}

void TesterApp::drawHelp() {
    ImGui::TextWrapped(
        "Como usar\n\n"
        "Barra de cima: andamento e compasso, tempo da música, PAD (pad contínuo no tom), anterior, TOCAR/PAUSAR "
        "(ou barra de espaço), parar, próxima, Repetir (repete a seção atual) e Parar no fim (para quando a seção "
        "acabar). À direita ficam as telas.\n\n"
        "Ao vivo: em cima, a setlist em cartões (clique duplo vai para a música; o canto do cartão mostra o que "
        "acontece depois dela). No meio, a linha do tempo: clique na etiqueta de uma seção para pular para ela, "
        "no momento escolhido em \"Ao pular de seção\", ou clique na forma de onda para ir direto ao ponto. "
        "Embaixo, o mixer: um fader por faixa com M (mudo) e S (solo), e à direita os volumes gerais (Banda, "
        "Click, Guia, Pad e Master). Clique duplo num fader volta para 0 dB.\n\n"
        "Setlist: cole o caminho da pasta do VS (um arquivo de áudio por instrumento, WAV, MP3 ou FLAC) e clique "
        "em Adicionar. O Palco reconhece click, guia, pad e instrumentos pelo nome dos arquivos, e o tom e o BPM "
        "pelo nome da pasta (por exemplo \"Minha Música [E] 72bpm\" ou \"Minha Música - E - 72bpm\") ou pelo click. "
        "Escolha o que acontece depois de cada música: parar, seguir sozinho com contagem, ou misturar.\n\n"
        "Seções: um VS novo vem como uma seção só. Clique em \"Gravar .palco na pasta\", abra o arquivo .palco no "
        "Bloco de Notas e acrescente linhas como \"section Refrão 9 8\" (nome, compasso inicial, número de "
        "compassos). Tire a música da setlist e adicione de novo para recarregar.\n\n"
        "Saídas: escolha a placa e o número de saídas. Nos alto-falantes do notebook use 2 saídas com \"Estéreo "
        "dividido\": click e guia no lado esquerdo, banda no direito. Com 4 ou mais saídas, a banda vai na 1-2, o "
        "click na 3 e a guia na 4.\n\n"
        "MIDI: escolha a porta da pedaleira. Por padrão, program change escolhe a música, a nota 36 toca e pausa, "
        "37 e 38 vão para a próxima e a anterior, e as notas 48 em diante pulam para as seções.\n\n"
        "A setlist e a placa escolhida ficam salvas para a próxima vez.");
}
