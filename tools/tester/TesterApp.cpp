#include "TesterApp.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <ctime>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>
#include <thread>

#include "RtMidi.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif
#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "imgui_internal.h"  // SetKeyOwner (Tab alterna o layout Ao vivo)
#include "palco/Import.h"
#include "palco/Medley.h"
#include "Platform.h"
#include "Theme.h"
#include "UiFonts.h"
#include "qrcodegen.hpp"

namespace fs = std::filesystem;
using palco::Quantize;
using palco::Transition;
using palco::TransitionMode;

namespace {

const char* kKeys[] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
const char* kBusNames[] = {"Banda (PA)", "Click", "Guia", "Pad", "Bateria", "Percussão", "Baixo", "Guitarras", "Teclas", "Vozes"};
// Chaves do config para o roteamento de cada barramento (por nome do grupo).
const char* kBusKeys[] = {"banda", "click", "guia", "pad", "bateria", "percussao", "baixo", "guitarras", "teclas", "vozes"};
static_assert(sizeof(kBusNames) / sizeof(kBusNames[0]) == palco::kNumBuses, "um nome por barramento");
const int kBuffers[] = {64, 128, 240, 480, 960};  // 240 = 5 ms e 480 = 10 ms a 48 kHz
const char* kBufferNames[] = {"64 (1,3 ms)", "128 (2,7 ms)", "240 (5 ms)", "480 (10 ms)", "960 (20 ms)"};
const char* kQuantNames[] = {"Agora", "Próximo tempo", "Próximo compasso", "Fim da seção"};
const char* kTransNames[] = {"Parar", "Automático", "Crossfade"};
const char* kMeterNames[] = {"2/4", "3/4", "4/4", "6/8"};  // compasso do click livre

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

float dbToGain(float db) { return db <= -59.95f ? 0.0f : std::pow(10.0f, db / 20.0f); }  // -60 = mudo (−∞ no fader)

[[maybe_unused]] ImVec4 sectionColorRaw(const std::string& name) {
    std::string n = name;
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (n.find("contagem") == 0 || n.find("pausa") == 0) return ImVec4(0.42f, 0.45f, 0.50f, 1);
    if (n.find("intro") == 0) return ImVec4(0.23f, 0.49f, 0.55f, 1);
    if (n.find("verso") == 0 || n.find("verse") == 0) return ImVec4(0.18f, 0.44f, 0.84f, 1);
    if (n.find("pr") == 0) return ImVec4(0.55f, 0.36f, 0.96f, 1);
    if (n.find("refr") == 0 || n.find("chorus") == 0 || n.find("coro") == 0) return ImVec4(0.90f, 0.28f, 0.30f, 1);
    if (n.find("ponte") == 0 || n.find("bridge") == 0) return ImVec4(0.85f, 0.51f, 0.17f, 1);
    if (n.find("final") == 0 || n.find("outro") == 0) return ImVec4(0.34f, 0.38f, 0.44f, 1);
    return ImVec4(0.18f, 0.44f, 0.84f, 1);
}
// Mesmas cores de sempre, só um pouco menos saturadas (tema).
ImVec4 sectionColor(const std::string& name) { return palco_theme::theme().sec[palco_theme::sectionKind(name.c_str())]; }  // v38: cores do tema

std::string fmtTime(double s) {
    if (s < 0) s = 0;
    char b[32];
    std::snprintf(b, sizeof b, "%d:%02d", int(s) / 60, int(s) % 60);
    return b;
}

void audioCallback(ma_device* d, void* out, const void*, ma_uint32 frames) {
    auto* app = static_cast<TesterApp*>(d->pUserData);
    if (app) app->renderAudio(static_cast<float*>(out), int(frames));
}

void asioRender(void* user, float* out, int frames, int) {  // thread do driver ASIO (canais = devChannels_)
    if (auto* app = static_cast<TesterApp*>(user)) app->renderAudio(out, frames);
}

void audioCallback2(ma_device* d, void* out, const void*, ma_uint32 frames) {  // 2ª interface
    auto* app = static_cast<TesterApp*>(d->pUserData);
    if (app) app->renderAudio2(static_cast<float*>(out), int(frames));
}

void midiCallback(double, std::vector<unsigned char>* msg, void* user) {
    if (msg && !msg->empty()) static_cast<TesterApp*>(user)->onMidi(msg->data(), msg->size());
}

}  // namespace

TesterApp::TesterApp(std::function<std::string()> pickFolder, std::string settingsPath)
    : pickFolder_(std::move(pickFolder)), settingsPath_(std::move(settingsPath)) {
    std::snprintf(mapText_, sizeof mapText_, "%s", kDefaultMap);
    // Modelo de voz (opcional) ao lado do programa: entende as falas da guia e nomeia as seções.
    {
        std::error_code ec;
        fs::path model = fs::u8path(settingsPath_).parent_path() / "modelos" / "ggml-base-q5_1.bin";
        if (!fs::exists(model, ec)) model = fs::u8path(platform::resourceDir()) / "modelos" / "ggml-base-q5_1.bin";  // instalado: junto do programa
        if (fs::exists(model, ec)) {
            const auto u = model.u8string();
            palco::setSpeechModel(std::string(u.begin(), u.end()));
            speechModel_ = true;
        }
    }
    if (const char* v = std::getenv("PALCO_TELA")) view_ = std::clamp(std::atoi(v), 0, 7);  // abrir direto numa tela (testes; 6 = Biblioteca)
    if (const char* v = std::getenv("PALCO_BIBLIOTECA")) {  // testes: outra pasta de biblioteca, sem gravar no config
        libraryDir_ = v;
        libraryOverride_ = true;
    }
    if (const char* v = std::getenv("PALCO_TESTE_BIB")) testLibAdd_ = v;
    if (const char* v = std::getenv("PALCO_ABRIR")) {
        openPickerAtStart_ = std::string(v) == "seletor";
        openClickPop_ = std::string(v) == "click";  // capturas: abrir a caixa do CLICK
        openCpAtStart_ = std::string(v) == "soclick";  // capturas: abrir a caixa "Só click"
    }
    if (const char* v = std::getenv("PALCO_CAPTURA")) {  // captura de tela: toca sem som e agenda um pulo
        captureSpec_ = v;
        silentOut_ = true;
    }
    if (const char* v = std::getenv("PALCO_TESTE_EDICAO")) testEdit_ = v;
    if (const char* v = std::getenv("PALCO_LOG_PONTE")) logPonte_ = v;
    if (const char* v = std::getenv("PALCO_TESTE_RESPOSTA")) testAnswer_ = v;  // teste: respostas às perguntas (s/n/c, r/d/a)  // teste: abre o editor e faz uma mudança
    ctxOk_ = ma_context_init(nullptr, 0, nullptr, &ctx_) == MA_SUCCESS;
    reloadProfiles();
    reloadCatalog();
    refreshDevices();
    loadSettings();
    account_.init();
    std::snprintf(accEmail_, sizeof accEmail_, "%s", account_.email().c_str());
    // v38: tema e layout pedidos só nesta execução (capturas): PALCO_TEMA=premium|dourado|calmo|aurora|preto, PALCO_LAYOUT=palco|completo
    if (const char* v = std::getenv("PALCO_TEMA")) {
        if (const int ti = palco_theme::themeFind(v); ti >= 0) palco_theme::setTheme(ti);
    }
    if (const char* v = std::getenv("PALCO_LAYOUT")) liveLayout_ = std::string(v) == "completo" ? 1 : 0;
    if (const char* v = std::getenv("PALCO_ABRIR"); v && std::string(v) == "aparencia") openAppearance_ = true;
    // Aviso de atualização: uma consulta ao abrir (em segundo plano). Não consulta em capturas/testes
    // (PALCO_CAPTURA, PALCO_BIBLIOTECA) nem com PALCO_SEM_ATUALIZACAO=1.
    if (!std::getenv("PALCO_CAPTURA") && !std::getenv("PALCO_BIBLIOTECA") && !std::getenv("PALCO_SEM_ATUALIZACAO")) startUpdateCheck(false);
    {  // primeira abertura (o config ainda não tem tema): mostra "Escolha o seu visual". Nunca em testes/capturas.
        bool testing = libraryOverride_;
        for (const char* k : {"PALCO_CAPTURA", "PALCO_TEMA", "PALCO_LAYOUT", "PALCO_ABRIR", "PALCO_TELA", "PALCO_TESTE_EDICAO", "PALCO_TESTE_RESPOSTA",
                              "PALCO_TESTE_TROCA", "PALCO_TESTE_PASTA", "PALCO_TESTE_SAIDAS", "PALCO_TESTE_FALHA", "PALCO_TESTE_BIB", "PALCO_TESTE_SOCLICK"})
            testing = testing || std::getenv(k) != nullptr;
        if (const char* v = std::getenv("PALCO_PRIMEIRA"); v && *v == '1') testing = false;  // capturas da tela de boas-vindas
        if (!themeSaved_ && !testing) {
            firstLook_ = true;
            openAppearance_ = true;
        }
    }
    syncLearnedMidi();
    if (remoteOn_ && !libraryOverride_) startRemote();  // controle pelo celular ligado na última vez
    std::snprintf(libPathBuf_, sizeof libPathBuf_, "%s", libraryRoot().c_str());
    {  // a última execução caiu? (o main grava Documentos\Palco\falhas\ultima-falha.txt)
        std::error_code ec;
        fs::path root = fs::u8path(settingsPath_).parent_path();  // mesma regra do main: a pasta acima de "Versões"
        if (root.parent_path().filename() == fs::u8path("Versões")) root = root.parent_path().parent_path();
        const fs::path dir = root / "falhas";
        const fs::path flag = dir / "ultima-falha.txt";
        if (captureSpec_.empty() && fs::exists(flag, ec)) {
            const auto u = dir.u8string();
            crashNotice_ = std::string(u.begin(), u.end());
            fs::rename(flag, dir / "ultima-falha-vista.txt", ec);
            if (ec) fs::remove(flag, ec);
        }
    }
    if (songs_.empty() && loads_.empty() && missing_.empty()) {
        std::string err;
        addSource("demo", 90, 4, Transition{TransitionMode::Crossfade, 0, 4}, err);
        addSource("demo", 120, 9, Transition{TransitionMode::AutoAdvance, 2, 0}, err);
    }
    openAudio();
    if (const char* v = std::getenv("PALCO_ABRIR")) {  // capturas: catálogo ou caixa de saídas da interface ativa
        if (std::string(v) == "catalogo") catOpen_ = true;
        if (std::string(v) == "saidas" && activeProfile_ >= 0) openOutputsBox(activeProfile_);
    }
    refreshMidiPorts();
}

TesterApp::~TesterApp() {
    remote_.stop();  // celulares: para de receber ações antes de desmontar o resto
    if (pickThread_.joinable()) pickThread_.join();  // janela de escolher pasta ainda aberta
    // Fechando: cancela importações em andamento (a guia com o modelo de voz é o que demora) e não
    // espera; as que não terminaram ficam no config e são abertas de novo na próxima vez.
    palco::setImportCancel(true);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    bool abandoned = false;
    for (auto& l : loads_)
        if (l.result.wait_until(deadline) != std::future_status::ready) abandoned = true;
    if (prepJob_.valid() && prepJob_.wait_until(deadline) != std::future_status::ready) abandoned = true;
    saveSettings();  // as que não terminaram continuam no config (são abertas de novo na próxima vez)
    if (abandoned) {
        // uma etapa que não dá para interromper (ex.: carregar o modelo de voz) ainda está rodando:
        // não espera por ela. O processo é encerrado no fim deste destrutor, sem gravar nada parcial.
        new std::deque<LoadJob>(std::move(loads_));
        new std::future<std::string>(std::move(prepJob_));
        if (libScan_.valid()) new std::future<std::vector<palco::VsInfo>>(std::move(libScan_));
    }
    disconnectMidi();
    closeAudio();
    prefetch_.reset();
    if (ctxOk_) ma_context_uninit(&ctx_);
#ifdef _WIN32
    if (abandoned) TerminateProcess(GetCurrentProcess(), 0);  // config já gravado; a placa já foi fechada
#endif
}

// ---------------- Áudio ----------------

namespace {
// Chave estável do aparelho (o ID do endpoint no WASAPI), para comparar listas.
std::string deviceKey(const ma_device_id& id, const char* name) {
#ifdef _WIN32
    const int n = WideCharToMultiByte(CP_UTF8, 0, id.wasapi, -1, nullptr, 0, nullptr, nullptr);
    if (n > 1) {
        std::string s(size_t(n - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, id.wasapi, -1, s.data(), n, nullptr, nullptr);
        return s;
    }
#endif
    return name ? name : "";
}
// ID do aparelho USB/PCI por trás do endpoint (ex.: "{2}.\\?\usb#vid_0d8c&pid_0102&mi_00#…"), lido do registro.
std::string endpointHwId(const ma_device_id& id) {
#ifdef _WIN32
    std::wstring ep(id.wasapi);
    const size_t dot = ep.find(L"}.{");
    if (dot == std::wstring::npos) return "";
    const std::wstring guid = ep.substr(dot + 2);
    const std::wstring key = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Render\\" + guid + L"\\Properties";
    wchar_t buf[1024] = {};
    DWORD size = sizeof buf;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"{233164c8-1b2c-4c7d-bc68-b671687a2567},1", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY,
                     nullptr, buf, &size) != ERROR_SUCCESS)
        return "";
    const int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string s(size_t(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, -1, s.data(), n, nullptr, nullptr);
    return s;
#else
    (void)id;
    return "";
#endif
}
}  // namespace

void TesterApp::refreshDevices() {
    // mantém a placa escolhida pelo aparelho (a lista pode mudar de ordem quando algo é conectado)
    const std::string selKey = deviceIdx_ >= 0 && deviceIdx_ < int(devices_.size()) ? devices_[size_t(deviceIdx_)].key : "";
    devices_.clear();
    if (!ctxOk_) return;
    ma_device_info* infos = nullptr;
    ma_uint32 count = 0;
    if (ma_context_get_devices(&ctx_, &infos, &count, nullptr, nullptr) != MA_SUCCESS) return;
    int keep = -1;
    for (ma_uint32 i = 0; i < count; ++i) {
        ma_device_info full{};
        unsigned maxCh = 2;
        if (ma_context_get_device_info(&ctx_, ma_device_type_playback, &infos[i].id, &full) == MA_SUCCESS) {
            maxCh = 0;
            for (ma_uint32 f = 0; f < full.nativeDataFormatCount; ++f) maxCh = std::max<unsigned>(maxCh, full.nativeDataFormats[f].channels);
            if (maxCh == 0) maxCh = 2;
        }
        devices_.push_back({infos[i].name, infos[i].id, maxCh, infos[i].isDefault != 0, endpointHwId(infos[i].id), deviceKey(infos[i].id, infos[i].name)});
        if (!selKey.empty() && devices_.back().key == selKey) keep = int(i);
        if (deviceIdx_ < 0 && selKey.empty() && infos[i].isDefault) deviceIdx_ = int(i);
    }
    // Drivers ASIO (Windows): entram depois das saídas do Windows; os canais aparecem depois de abrir uma vez.
    for (const auto& a : palco::asio::listDrivers()) {
        Device d{a.name + " (ASIO)", ma_device_id{}, 0u, false, "", "asio:" + a.clsid};
        d.asio = true;
        d.clsid = a.clsid;
        if (auto it = asioChannels_.find(d.key); it != asioChannels_.end()) d.maxChannels = it->second;
        devices_.push_back(d);
        if (!selKey.empty() && d.key == selKey) keep = int(devices_.size()) - 1;
    }
    if (!selKey.empty()) deviceIdx_ = keep;  // sumiu: volta para "Padrão do Windows" só na tela (a placa aberta não muda)
    if (deviceIdx_ >= int(devices_.size())) deviceIdx_ = devices_.empty() ? -1 : 0;
}

// ---------------- Perfis de interface ----------------

std::string TesterApp::profilesDir() const {
    const auto u = (fs::u8path(settingsPath_).parent_path() / "perfis").u8string();
    return std::string(u.begin(), u.end());
}

void TesterApp::reloadProfiles() {
    profiles_ = palco::loadProfiles(profilesDir(), &profileFiles_);
    activeProfile_ = -1;  // os índices mudam: procura de novo o perfil da placa aberta
    if (deviceOpen_)
        for (size_t i = 0; i < devices_.size(); ++i)
            if (devices_[i].key == openKey_) activeProfile_ = profileForDevice(int(i));
}

int TesterApp::profileForDevice(int idx) const {
    if (idx < 0 || idx >= int(devices_.size())) return -1;
    for (size_t i = 0; i < profiles_.size(); ++i)
        if (palco::profileMatches(profiles_[i], devices_[size_t(idx)].hwId, devices_[size_t(idx)].name)) return int(i);
    return -1;
}

int TesterApp::openDeviceIndex() const {
    if (deviceIdx_ >= 0 && deviceIdx_ < int(devices_.size())) return deviceIdx_;
    for (size_t i = 0; i < devices_.size(); ++i)
        if (devices_[i].isDefault) return int(i);
    return -1;
}

void TesterApp::saveProfileRoutes() {
    if (activeProfile_ < 0 || activeProfile_ >= int(profiles_.size())) return;
    auto& p = profiles_[size_t(activeProfile_)];
    p.routes.clear();
    for (int b = 0; b < palco::kNumBuses; ++b) p.routes.push_back({kBusKeys[b], routes_[b].mode, routes_[b].a, routes_[b].b});
    std::string err;
    if (!palco::saveProfile(profileFiles_[size_t(activeProfile_)], p, err)) message_ += "Perfil: " + err + "\n";
}

void TesterApp::openProfileDevice(int idx) {
    deviceIdx_ = idx;
    exclusiveStalled_ = false;
    deviceLost_ = false;
    openAudio();  // aplica o perfil (canais, modo e rotas)
    saveSettings();
}

// Observa a lista de placas (a cada 3 s): desconexão da placa aberta e interface com perfil conectada.
void TesterApp::pollDevices(bool force) {
    if (asioActive_ && asio_.takeResetRequest()) asioResetPending_ = true;  // o driver ASIO pediu para reabrir
    if (asioResetPending_ && asioActive_ && !(engine_ && engine_->isPlaying())) {  // só parado (reabrir interrompe o som)
        asioResetPending_ = false;
        openAudio();
    }
    if (!ctxOk_ || (!force && ImGui::GetTime() - devPollAt_ < 3.0)) return;
    devPollAt_ = ImGui::GetTime();
    ma_device_info* infos = nullptr;
    ma_uint32 count = 0;
    if (ma_context_get_devices(&ctx_, &infos, &count, nullptr, nullptr) != MA_SUCCESS) return;
    std::vector<std::string> keys;
    for (ma_uint32 i = 0; i < count; ++i) keys.push_back(deviceKey(infos[i].id, infos[i].name));
    for (const auto& a : palco::asio::listDrivers()) keys.push_back("asio:" + a.clsid);  // driver desinstalado = "desconectada"
    std::sort(keys.begin(), keys.end());
    const bool playing = engine_ && engine_->isPlaying();
    if (keys != devPollKeys_) {
        std::vector<std::string> added;
        for (const auto& k : keys)
            if (!std::binary_search(devPollKeys_.begin(), devPollKeys_.end(), k)) added.push_back(k);
        const bool first = devPollKeys_.empty();
        devPollKeys_ = keys;
        refreshDevices();
        if (!openKey_.empty()) {
            const bool present = std::binary_search(keys.begin(), keys.end(), openKey_);
            if (!present && !deviceLost_) deviceLost_ = true;  // aviso âmbar; o Palco não troca de saída sozinho
            if (present && deviceLost_) {
                for (size_t i = 0; i < devices_.size(); ++i)
                    if (devices_[i].key == openKey_) pendingOpenKey_ = openKey_;  // voltou: reabre (parado)
            }
        }
        // secundária: sumiu -> fecha (a principal continua); voltou -> reabre sem parar a música
        if (dual()) {
            const bool present2 = secondaryIndex() >= 0;
            if (!present2 && device2Open_) {
                closeSecondary();
                dev2Lost_ = true;
            } else if (present2 && !device2Open_ && deviceOpen_ && !deviceLost_) {
                openSecondary();
                rebuildCombo();
            }
        }
        for (auto it = askedKeys_.begin(); it != askedKeys_.end();)  // desconectou: esquece o "não"
            it = std::binary_search(keys.begin(), keys.end(), *it) ? std::next(it) : askedKeys_.erase(it);
        if (!askKey_.empty() && !std::binary_search(keys.begin(), keys.end(), askKey_)) {
            askKey_.clear();
            newDevBadge_ = false;
        }
        if (!first)
            for (const auto& k : added)
                for (size_t i = 0; i < devices_.size(); ++i) {
                    if (devices_[i].key != k || k == openKey_ || k == dev2Key_ || devices_[i].name == dev2Name_) continue;
                    bool useful = profileForDevice(int(i)) >= 0;  // só interfaces conhecidas (não a saída HDMI do monitor)
                    for (const auto& e : catalog_) useful |= palco::profileMatches(e.profile, devices_[i].hwId, devices_[i].name);
                    if (!useful) continue;
                    if (deviceOpen_ && !deviceLost_) {  // já tem uma ativa: pergunta se quer usar também
                        if (!askedKeys_.count(k) && !dual()) {
                            askKey_ = k;
                            newDevBadge_ = true;
                        }
                    } else if (profileForDevice(int(i)) >= 0) {
                        pendingOpenKey_ = k;
                    }
                }
    }
    if (!pendingOpenKey_.empty() && !playing) {
        const std::string k = pendingOpenKey_;
        pendingOpenKey_.clear();
        for (size_t i = 0; i < devices_.size(); ++i)
            if (devices_[i].key == k) {
                openProfileDevice(int(i));
                break;
            }
    }
}

void TesterApp::beep(int channel) {
    testSide_.store(channel, std::memory_order_relaxed);
    testSeq_.fetch_add(1, std::memory_order_release);
}

void TesterApp::closeAudio() {
    closeSecondary();
    if (deviceOpen_) {
        if (asioActive_) asio_.close();
        else ma_device_uninit(&device_);
        deviceOpen_ = false;
    }
    asioActive_ = false;
}

void TesterApp::openAudio() {
    // Perfil da interface: canais e modo vêm dele; as rotas também, se já foram escolhidas.
    const int devIdx = openDeviceIndex();
    activeProfile_ = profileForDevice(devIdx);
    if (activeProfile_ >= 0) {
        outputs_ = profiles_[size_t(activeProfile_)].channels;
        exclusive_ = profiles_[size_t(activeProfile_)].exclusive;
    }
    // 2ª interface: saídas do motor = principal + secundária (mesmo se a secundária estiver desconectada)
    ch1_ = 0;
    ch2_ = 0;
    if ((!dev2Key_.empty() || !dev2Name_.empty()) && devIdx >= 0 && (devices_[size_t(devIdx)].key == dev2Key_ || devices_[size_t(devIdx)].name == dev2Name_)) {  // a mesma nas duas: só uma
        dev2Key_.clear();
        dev2Name_.clear();
    }
    if ((!dev2Key_.empty() || !dev2Name_.empty()) && devIdx >= 0) {
        ch1_ = activeProfile_ >= 0 ? profiles_[size_t(activeProfile_)].channels : int(std::max(1u, devices_[size_t(devIdx)].maxChannels));
        const int i2 = secondaryIndex();
        const int p2 = i2 >= 0 ? profileForDevice(i2) : -1;
        const int c2 = p2 >= 0 ? profiles_[size_t(p2)].channels : i2 >= 0 ? int(std::max(1u, devices_[size_t(i2)].maxChannels)) : std::max(1, dev2SavedCh_);
        outputs_ = std::min(64, ch1_ + c2);
        ch2_ = std::max(0, outputs_ - ch1_);
        if (ch2_ > 0) dev2SavedCh_ = ch2_;
        else ch1_ = 0;
    }
    {
        std::lock_guard<std::mutex> lock(midiMutex_);
        closeAudio();
        midi_.reset();
        prefetch_.reset();
        engine_ = std::make_unique<palco::Engine>(palco::EngineConfig{48000, outputs_, 1024, split_});
        cbOutputs_ = engine_->config().numOutputs;  // a thread de áudio só usa este (não o outputs_ da tela, que muda a qualquer hora)
        prefetch_ = std::make_unique<palco::Prefetcher>(*engine_);
        midi_ = std::make_unique<palco::MidiController>(*engine_);
        {
            palco::Engine* eng = engine_.get();
            midi_->intercept = [this, eng](palco::MidiAction a) {
                using A = palco::MidiAction;
                if (locked_.load()) return true;  // sem licença: a pedaleira não toca
                if ((a == A::PlayPause || a == A::Play) && cue_.load() >= 0 && eng->isPlaying()) {
                    midiCuePlay_ = true;  // a interface faz a troca (fade da atual e começa a escolhida)
                    return true;
                }
                if (a == A::NextSong || a == A::PreviousSong || a == A::GoToSong) cue_ = -1;
                return false;
            };
        }
        std::string err;
        midi_->loadMap(mapText_, err);
    }
    defaultRoutes();
    bool usedSaved = false;
    if (routesSaved_ && savedRoutesOutputs_ == outputs_ && savedRoutesDual_ == dual()) {  // roteamento salvo (mesmo arranjo de saídas)
        for (int b = 0; b < palco::kNumBuses; ++b)
            if (savedHas_[b]) routes_[b] = savedRoutes_[b];
        usedSaved = true;
    }
    bool needWizard = false;
    if (activeProfile_ >= 0 && !(dual() && usedSaved)) {  // duas interfaces sem rotas salvas: começa pelas da principal
        const auto& p = profiles_[size_t(activeProfile_)];
        if (p.routes.empty() && !p.ports.empty() && !dual()) needWizard = true;  // interface nova: pergunta para onde vai cada parte
        for (const auto& pr : p.routes)
            for (int b = 0; b < palco::kNumBuses; ++b)
                if (pr.bus == kBusKeys[b]) routes_[b] = Route{std::clamp(pr.mode, 0, b >= palco::BusDrums ? 3 : 2), pr.a, pr.b};
    }
    // rota apontando para uma saída que não existe: desligada (com aviso)
    for (int b = 0; b < palco::kNumBuses; ++b) {
        Route& r = routes_[b];
        if (r.mode == 2 || r.mode == 3) continue;
        if (r.a < 0 || r.a >= outputs_ || (r.mode == 0 && (r.b < 0 || r.b >= outputs_))) {
            r = Route{2, 0, 1};
            message_ += std::string("Rota de ") + kBusNames[b] + " apontava para uma saída que não existe: ficou desligada.\n";
        }
    }
    applyBusGains();
    for (int i = 0; i < palco::kPadParamCount; ++i) engine_->setPadParam(i, padVals_[i]);
    applySpokenCount();
    pushSetlist();
    if (!ctxOk_) {
        audioStatus_ = "Não consegui iniciar o sistema de áudio.";
        return;
    }
    if (dual()) {  // linha de atraso da principal (alinhamento com a secundária), criada com a placa fechada
        primDelayCap_ = 24000;
        primDelay_.assign(size_t(primDelayCap_) * size_t(ch1_), 0.0f);
        primDelayW_ = 0;
        primDelayFrames_ = 0;
    }
    // Modo exclusivo (WASAPI): o Palco fala direto com a placa, sem passar pelo mixer do
    // Windows, onde ficam o "Áudio mono" e os efeitos do driver. Se a placa estiver ocupada
    // ou não aceitar, volta para o modo compartilhado.
    auto tryOpen = [&](bool exclusive) {
        ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
        cfg.playback.format = ma_format_f32;  // formato do Palco; o miniaudio converte para o da placa
        cfg.playback.channels = 0;  // canais nativos da placa: o miniaudio não mistura saídas (ver renderAudio)
        cfg.playback.shareMode = exclusive ? ma_share_mode_exclusive : ma_share_mode_shared;
        cfg.sampleRate = 48000;
        cfg.periodSizeInFrames = ma_uint32(kBuffers[bufferIdx_]);
        cfg.performanceProfile = ma_performance_profile_low_latency;
        cfg.dataCallback = audioCallback;
        cfg.pUserData = this;
        if (deviceIdx_ >= 0 && deviceIdx_ < int(devices_.size())) cfg.playback.pDeviceID = &devices_[size_t(deviceIdx_)].id;
        if (ma_device_init(&ctx_, &cfg, &device_) != MA_SUCCESS) return false;
        devChannels_ = int(std::max<ma_uint32>(1, device_.playback.channels));
        devScratch_.assign(size_t(std::max<ma_uint32>(4096, device_.playback.internalPeriodSizeInFrames * 4)) * size_t(cbOutputs_), 0.0f);
        primTmp_.assign(dual() ? (devScratch_.size() / size_t(std::max(1, cbOutputs_))) * size_t(ch1_) : 0, 0.0f);
        periodNs_ = 1e9 * double(std::max<ma_uint32>(1, device_.playback.internalPeriodSizeInFrames)) /
                    double(std::max<ma_uint32>(1, device_.playback.internalSampleRate));
        lastCbNs_ = 0;
        lateCallbacks_ = 0;
        maxGapNs_ = 0;
        if (ma_device_start(&device_) != MA_SUCCESS) {
            ma_device_uninit(&device_);
            return false;
        }
        return true;
    };
    exclusiveActive_ = false;
    asioActive_ = false;
    asioResetPending_ = false;
    if (devIdx >= 0 && devices_[size_t(devIdx)].asio) {
        // ASIO: o driver da interface recebe o áudio direto (sem WASAPI). Taxa de 48 kHz; buffer o mais
        // perto do escolhido que o driver aceitar; todas as saídas do driver (até 64).
        const Device& d = devices_[size_t(devIdx)];
        std::string err;
        if (!asio_.open(d.clsid, 48000.0, kBuffers[bufferIdx_], 64, asioRender, this, nullptr, err)) {
            audioStatus_ = "ASIO (" + d.name + "): " + err;
            footerStatus_ = d.name + "  ·  não abriu";
            audioNote_ = "O driver ASIO não abriu: " + err;
            return;
        }
        asioActive_ = true;
        asioChannels_[d.key] = unsigned(asio_.driverOutputs());
        devices_[size_t(devIdx)].maxChannels = unsigned(asio_.driverOutputs());
        devChannels_ = asio_.outputs();
        const int period = std::max(1, asio_.bufferFrames());
        devScratch_.assign(size_t(std::max(4096, period * 4)) * size_t(cbOutputs_), 0.0f);
        primTmp_.assign(dual() ? (devScratch_.size() / size_t(std::max(1, cbOutputs_))) * size_t(ch1_) : 0, 0.0f);
        periodNs_ = 1e9 * double(period) / std::max(1.0, asio_.sampleRate());
        lastCbNs_ = 0;
        lateCallbacks_ = 0;
        maxGapNs_ = 0;
        deviceOpen_ = true;
        openKey_ = d.key;
        openName_ = d.name;
        deviceLost_ = false;
        if (needWizard) startRouteWizard();
        if (dual()) {
            openSecondary();
            rebuildCombo();
        }
        const double sr = std::max(1.0, asio_.sampleRate());
        const double ms = 1000.0 * double(period) / sr;
        char b[320];
        std::snprintf(b, sizeof b, "ASIO · %s · %d de %d saídas · %.0f Hz %s · buffer %d (%.1f ms)", asio_.driverName().c_str(), asio_.outputs(),
                      asio_.driverOutputs(), sr, palco::asio::sampleTypeName(asio_.sampleType()), period, ms);
        audioStatus_ = b;
        char khz[16], bms[16];
        if (std::fmod(sr, 1000.0) == 0) std::snprintf(khz, sizeof khz, "%.0f kHz", sr / 1000.0);
        else std::snprintf(khz, sizeof khz, "%.1f kHz", sr / 1000.0);
        if (std::fabs(ms - std::round(ms)) < 0.05) std::snprintf(bms, sizeof bms, "%.0f ms", ms);
        else std::snprintf(bms, sizeof bms, "%.1f ms", ms);
        for (char* c : {khz, bms})
            for (char* q = c; *q; ++q)
                if (*q == '.') *q = ',';
        footerStatus_ = asio_.driverName() + "  ·  ASIO  ·  " + khz + "  ·  buffer " + bms;
        audioNote_.clear();
        return;
    }
    std::string fallbackNote = exclusiveStalled_ && exclusive_ ? "Modo exclusivo travou nesta placa; usando o compartilhado. " : "";
    if (exclusive_ && !exclusiveStalled_ && ctx_.backend == ma_backend_wasapi) {
        exclusiveActive_ = tryOpen(true);
        if (!exclusiveActive_) fallbackNote = "Modo exclusivo indisponível (placa ocupada ou formato não aceito). ";
    }
    if (!exclusiveActive_ && !tryOpen(false)) {
        audioStatus_ = "Não consegui abrir a saída com " + std::to_string(outputs_) + " canais. Tente menos saídas ou outra placa.";
        return;
    }
    deviceOpen_ = true;
    openKey_ = devIdx >= 0 ? devices_[size_t(devIdx)].key : "";
    openName_ = devIdx >= 0 ? devices_[size_t(devIdx)].name : "";
    deviceLost_ = false;
    if (needWizard) startRouteWizard();
    if (dual()) {
        openSecondary();
        rebuildCombo();
    }
    static const char* fmtNames[] = {"?", "8 bits", "16 bits", "24 bits", "32 bits", "float"};
    const int fi = int(device_.playback.internalFormat);
    char b[320];
    std::snprintf(b, sizeof b, "%s%s · %s · %u canais · %u Hz %s · buffer %u (%.1f ms)", fallbackNote.c_str(),
                  exclusiveActive_ ? "EXCLUSIVO" : "compartilhado", device_.playback.name, device_.playback.internalChannels,
                  device_.playback.internalSampleRate, fi >= 0 && fi <= 5 ? fmtNames[fi] : "?",
                  device_.playback.internalPeriodSizeInFrames,
                  1000.0 * device_.playback.internalPeriodSizeInFrames / std::max<ma_uint32>(1, device_.playback.internalSampleRate));
    audioStatus_ = b;
    // Rodapé: "Fones (…) · modo exclusivo · 48 kHz · buffer 10 ms"
    const double sr = double(std::max<ma_uint32>(1, device_.playback.internalSampleRate));
    const double ms = 1000.0 * double(device_.playback.internalPeriodSizeInFrames) / sr;
    char khz[16], bms[16];
    if (std::fmod(sr, 1000.0) == 0) std::snprintf(khz, sizeof khz, "%.0f kHz", sr / 1000.0);
    else std::snprintf(khz, sizeof khz, "%.1f kHz", sr / 1000.0);
    if (std::fabs(ms - std::round(ms)) < 0.05) std::snprintf(bms, sizeof bms, "%.0f ms", ms);
    else std::snprintf(bms, sizeof bms, "%.1f ms", ms);
    for (char* c : {khz, bms})
        for (char* q = c; *q; ++q)
            if (*q == '.') *q = ',';
    footerStatus_ = std::string(device_.playback.name) + "  ·  " + (exclusiveActive_ ? "modo exclusivo" : "modo compartilhado") + "  ·  " + khz +
                    "  ·  buffer " + bms;
    audioNote_ = fallbackNote;
    while (!audioNote_.empty() && audioNote_.back() == ' ') audioNote_.pop_back();
}

// Aviso quando a placa abriu com menos canais do que as saídas configuradas.
std::string TesterApp::channelWarning() const {
    char b[200];
    const int first = devChannels_ + 1, last = outputs_;
    if (first == last)
        std::snprintf(b, sizeof b, "A placa abriu com %d canais; a saída %d está sem som. Ajuste a placa ou reduza o número de saídas.",
                      devChannels_, first);
    else
        std::snprintf(b, sizeof b, "A placa abriu com %d canais; as saídas %d–%d estão sem som. Ajuste a placa ou reduza o número de saídas.",
                      devChannels_, first, last);
    return b;
}
void TesterApp::defaultRoutes() {
    const int n = outputs_;
    for (auto& r : routes_) r = Route{};
    // Os grupos da música (Bateria, Baixo…) saem "Igual à Banda" até alguém mudar.
    auto groupsFollowBand = [&] {
        for (int b = palco::BusDrums; b < palco::kNumBuses; ++b) routes_[b] = {3, 0, 1};
    };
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
    groupsFollowBand();
}

void TesterApp::applyRoutes() {
    if (!engine_) return;
    const int n = engine_->config().numOutputs;
    for (int b = 0; b < palco::kNumBuses; ++b) {
        Route r = routes_[b].mode == 3 ? routes_[palco::BusBand] : routes_[b];  // 3 = igual à Banda
        if (r.mode == 3) r.mode = 0;                                              // Banda nunca segue ela mesma
        if (r.a < 0 || r.a >= n || ((r.mode == 0) && (r.b < 0 || r.b >= n))) r.mode = 2;  // saída que não existe: desligado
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
    if (!engine_ || i < 0 || i >= int(songs_.size()) || i != engine_->currentSong()) return;  // outra música: fica guardado nela
    const Entry& e = songs_[size_t(i)];
    for (size_t s = 0; s < e.stemDb.size(); ++s) engine_->setStemGain(int(s), dbToGain(e.stemDb[s]));
    applyStemMutes(i);
}

void TesterApp::applyStemMutes(int i) {
    if (!engine_ || i < 0 || i >= int(songs_.size()) || i != engine_->currentSong()) return;
    const Entry& e = songs_[size_t(i)];
    const bool anySolo = std::find(e.stemSolo.begin(), e.stemSolo.end(), true) != e.stemSolo.end();
    for (size_t s = 0; s < e.stemMute.size(); ++s) engine_->setStemMute(int(s), e.stemMute[s] || (anySolo && !e.stemSolo[s]));
}

void TesterApp::applyBusGains() {
    if (!engine_) return;
    for (int b = 0; b < palco::kNumBuses; ++b) {
        const bool music = palco::isMusicBus(b);
        const bool cut = onlyCue_ && (music || b == palco::BusPad);
        // o fader "Banda" vale para todos os grupos da música
        const float db = music ? busDb_[palco::BusBand] : busDb_[b];
        engine_->setBusGain(b, cut ? 0.0f : dbToGain(db) * dbToGain(masterDb_));
    }
}

// Thread de áudio: o motor e, por cima, o bip do teste de lado (2 s, bipes de 0,25 s a 880 Hz).
void TesterApp::renderAudio(float* out, int frames) {
    // Conta callbacks atrasados (mais de 1,5 período desde o anterior): sinal de risco de estalo.
    const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (lastCbNs_ != 0) {
        const int64_t gap = nowNs - lastCbNs_;
        if (double(gap) > periodNs_ * 2.0) lateCallbacks_.fetch_add(1, std::memory_order_relaxed);  // perto de faltar áudio
        if (gap > maxGapNs_.load(std::memory_order_relaxed)) maxGapNs_.store(gap, std::memory_order_relaxed);
    }
    cbFrames_.store(frames, std::memory_order_relaxed);
    if (frames > maxPush1_.load(std::memory_order_relaxed)) maxPush1_.store(frames, std::memory_order_relaxed);  // bloco real da principal
    totalFrames_.fetch_add(frames, std::memory_order_relaxed);
    lastCbNs_ = nowNs;
    // A placa pode ter aberto com um número de canais diferente das saídas do Palco: o motor
    // gera as `outputs_` saídas num buffer próprio e só as que existem na placa passam
    // (as que faltam ficam mudas; nada é misturado nos canais que existem).
    // Tudo aqui usa cbOutputs_ (as saídas do motor que está tocando), nunca outputs_: na tela Saídas o
    // número de saídas muda na hora, antes de "Aplicar", e o motor/buffer ainda são os antigos.
    const int outs = cbOutputs_;
    const int devCh = std::max(1, devChannels_);
    const bool direct = devCh == outs && ch2_ == 0;
    float* buf = direct ? out : devScratch_.data();
    const int chunkMax = direct ? frames : int(devScratch_.size() / size_t(std::max(1, outs)));
    if (!direct && chunkMax <= 0) {
        std::fill(out, out + size_t(frames) * size_t(devCh), 0.0f);
        return;
    }
    if (silentOut_.load(std::memory_order_relaxed)) {  // modo de captura de tela: nada sai na placa
        for (int done = 0; done < frames;) {           // o motor anda, mas a placa recebe silêncio
            const int n = std::min(chunkMax, frames - done);
            engine_->processInterleaved(buf, n);
            done += n;
        }
        std::fill(out, out + size_t(frames) * size_t(devCh), 0.0f);
        return;
    }
    const int seq = testSeq_.load(std::memory_order_acquire);
    if (seq != testSeqSeen_) {
        testSeqSeen_ = seq;
        testPos_ = 0;
    }
    const int side = testSide_.load(std::memory_order_relaxed);
    const int ch = outs;
    const int total = 96000;
    for (int done = 0; done < frames;) {
        const int n = std::min(chunkMax, frames - done);
        engine_->processInterleaved(buf, n);
        if (side >= 0 && side < ch && testPos_ < total)
            for (int i = 0; i < n && testPos_ < total; ++i, ++testPos_) {
                const int inBeep = testPos_ % 24000;
                if (inBeep >= 12000) continue;
                const float env = std::min(1.0f, std::min(float(inBeep), float(12000 - inBeep)) / 240.0f);
                buf[size_t(i) * size_t(ch) + size_t(side)] += 0.25f * env * std::sin(2.0f * 3.14159265f * 880.0f * float(testPos_) / 48000.0f);
            }
        if (ch2_ > 0 && !primTmp_.empty() && !primDelay_.empty()) {
            // 2ª interface: os canais dela vão para a ponte; os da principal passam pela linha de atraso
            linkBusy_.store(1, std::memory_order_seq_cst);
            if (linkOn_.load(std::memory_order_seq_cst)) link_.push(buf, n, outs, ch1_);
            linkBusy_.store(0, std::memory_order_release);
            const int c1 = ch1_;
            const int64_t cap = primDelayCap_;
            const int64_t d = std::min<int64_t>(primDelayFrames_.load(std::memory_order_relaxed), cap - 1);
            for (int i = 0; i < n; ++i, ++primDelayW_) {
                float* slot = &primDelay_[size_t(primDelayW_ % cap) * size_t(c1)];
                const float* src = buf + size_t(i) * size_t(outs);
                for (int c = 0; c < c1; ++c) slot[c] = src[c];
                const float* rd = &primDelay_[size_t((((primDelayW_ - d) % cap) + cap) % cap) * size_t(c1)];
                for (int c = 0; c < c1; ++c) primTmp_[size_t(i) * size_t(c1) + size_t(c)] = rd[c];
            }
            palco::Engine::mapToDevice(primTmp_.data(), c1, out + size_t(done) * size_t(devCh), devCh, n);
        } else if (!direct) {
            palco::Engine::mapToDevice(buf, outs, out + size_t(done) * size_t(devCh), devCh, n);
        }
        done += n;
        if (direct) break;  // direto: o motor já escreveu tudo de uma vez
    }
}

void LevelMeter::feed(float peak, double now, float dt) {
    const float in = peak > 1e-5f ? 20.0f * std::log10(peak) : -90.0f;
    db = in > db ? in : std::max(in, db - 26.0f * dt);  // sobe na hora, desce ~26 dB/s
    if (in >= peakDb) {
        peakDb = in;
        peakAt = now;
    } else if (now - peakAt > 1.0) {
        peakDb = std::max(db, peakDb - 30.0f * dt);
    }
    if (peak >= 1.0f) clipAt = now;
}

void TesterApp::updateMeters() {
    if (!engine_) return;
    const double now = ImGui::GetTime();
    const float dt = ImGui::GetIO().DeltaTime;
    const int cur = engine_->currentSong();
    const size_t n = cur >= 0 && cur < int(songs_.size()) ? songs_[size_t(cur)].master->stems.size() : 0;
    if (stemMeters_.size() != n) stemMeters_.assign(n, LevelMeter{});
    if (stemMetersR_.size() != n) stemMetersR_.assign(n, LevelMeter{});
    float l = 0, r = 0;
    for (size_t i = 0; i < n; ++i) {
        engine_->takeStemPeaks(int(i), l, r);
        stemMeters_[i].feed(l, now, dt);
        stemMetersR_[i].feed(r, now, dt);
    }
    // Banda em Gerais mostra toda a música (Outros + grupos).
    float bl[palco::kNumBuses], br[palco::kNumBuses];
    for (int b = 0; b < palco::kNumBuses; ++b) engine_->takeBusPeaks(b, bl[b], br[b]);
    for (int b = 0; b < palco::kNumBuses; ++b)
        if (palco::isMusicBus(b) && b != palco::BusBand) {
            bl[palco::BusBand] = std::max(bl[palco::BusBand], bl[b]);
            br[palco::BusBand] = std::max(br[palco::BusBand], br[b]);
        }
    for (int b = 0; b < palco::kNumBuses; ++b) {
        busMeters_[b].feed(bl[b], now, dt);
        busMetersR_[b].feed(br[b], now, dt);
    }
    // Master: saídas ímpares (1, 3…) no lado esquerdo, pares no direito; com uma saída só, as duas barras iguais.
    float ml = 0, mr = 0;
    for (int o = 0; o < outputs_; ++o) {
        const float pk = engine_->takeOutputPeak(o);
        if (o % 2 == 0) ml = std::max(ml, pk);
        else mr = std::max(mr, pk);
    }
    if (outputs_ < 2) mr = ml;
    masterMeter_.feed(ml, now, dt);
    masterMeterR_.feed(mr, now, dt);
}

// Lê (sem mudar) se o "Áudio mono" de acessibilidade do Windows está ligado: ele soma
// esquerda e direita em todos os programas e desfaz o estéreo dividido.
void TesterApp::checkWindowsMono() {
#ifdef _WIN32
    DWORD v = 0, sz = sizeof v;
    monoWindows_ = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Multimedia\\Audio", L"AccessibilityMonoMixState",
                                RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS &&
                   v != 0;
#endif
}

namespace {

// Amostra de um stem num frame do Engine (canal esquerdo), nas duas formas de guardar áudio.
float stemSampleAt(const palco::Stem& st, int64_t frame) {
    for (const auto& pc : st.pieces)  // medley
        if (frame >= pc.dst && frame < pc.dst + pc.len && pc.audio) {
            const int64_t f = int64_t(pc.src + double(frame - pc.dst) * pc.rate);
            return f >= 0 && f < pc.audio->frames ? pc.audio->sample(f, 0) : 0.0f;
        }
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

// Junta acentos "soltos" (NFD, de zips do Mac/Telegram) com a letra, para a fonte
// conseguir desenhar ("c" + U+0327 -> "ç").
static std::string toNfc(const std::string& s) { return platform::toNfc(s); }
// Música só de click: "click|compasso|compassos|contagem|nome" (compassos 0 = sem fim).
static bool parseClickSource(const std::string& s, std::string& name, int& meter, int& bars, bool& count) {
    if (s.rfind("click|", 0) != 0) return false;
    std::vector<std::string> p;
    size_t at = 6;
    for (int k = 0; k < 3; ++k) {
        const size_t d = s.find('|', at);
        if (d == std::string::npos) return false;
        p.push_back(s.substr(at, d - at));
        at = d + 1;
    }
    meter = std::clamp(std::atoi(p[0].c_str()), 0, 3);
    bars = std::max(0, std::atoi(p[1].c_str()));
    count = p[2] != "0";
    name = s.substr(at);
    return true;
}
static bool isVirtualSource(const std::string& s) { return s == "demo" || s.rfind("click|", 0) == 0; }
static bool isMedleyPath(const std::string& s) { return s.size() > 7 && s.compare(s.size() - 7, 7, ".medley") == 0; }
// Pasta da biblioteca para resolver os trechos dos medleys ("lib:…"), lida pelas threads de carregamento.
static std::mutex g_medleyRootMutex;
static std::string g_medleyRoot;
static std::string medleyRoot() {
    std::lock_guard<std::mutex> lk(g_medleyRootMutex);
    return g_medleyRoot;
}
static std::unique_ptr<palco::Song> openMedley(const std::string& path, std::string& err) { return palco::openMedleyFile(path, medleyRoot(), err); }

std::string TesterApp::clickSource(const std::string& name, int meter, int bars, bool count) {
    std::string n = name;
    for (char& ch : n)
        if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
    return "click|" + std::to_string(std::clamp(meter, 0, 3)) + "|" + std::to_string(std::max(0, bars)) + "|" + (count ? "1" : "0") + "|" + n;
}

std::unique_ptr<TesterApp::Entry> TesterApp::makeEntry(const std::string& source, double bpm, int key, Transition t,
                                                      std::string& err) {
    auto e = std::make_unique<Entry>();
    e->source = source;
    e->transition = t;
    if (std::string cname; source.rfind("click|", 0) == 0 && parseClickSource(source, cname, e->clickMeter, e->clickBars, e->clickCount)) {
        static const int beatsOf[] = {2, 3, 4, 6};
        e->isClick = true;
        e->clickName = cname.empty() ? std::string("Click") : cname;
        e->demoBpm = std::clamp(bpm, 40.0, 240.0);
        e->demoKey = key;
        auto s = std::make_unique<palco::Song>();
        s->sampleRate = 48000;
        s->title = e->clickName;
        s->bpm = e->demoBpm;
        s->beatsPerBar = beatsOf[e->clickMeter];
        s->key = key >= 0 && key < 12 ? key : -1;
        s->generateClick = true;
        const int body = e->clickBars > 0 ? e->clickBars : 9999;  // sem fim: até apertar parar
        if (e->clickCount) s->sections = {{"Contagem", 1, 1}, {"Click", 2, body}};
        else s->sections = {{"Click", 1, body}};
        s->finalize();
        e->master = std::move(s);
    } else if (isMedleyPath(source)) {
        e->master = openMedley(source, err);
        if (!e->master) return nullptr;
        e->isMedley = true;
    } else if (source == "demo") {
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
    e->master->title = toNfc(e->master->title);
    for (auto& sec : e->master->sections) sec.name = toNfc(sec.name);
    e->stemSolo.assign(e->master->stems.size(), false);
    for (size_t i = 0; i < e->master->stems.size(); ++i) {  // mix salvo desta música (linhas "mix" do .palco)
        e->stemDb[i] = e->master->stems[i].mixDb;
        e->stemMute[i] = e->master->stems[i].mixMute;
        e->stemSolo[i] = e->master->stems[i].mixSolo;
    }
    e->overview = computeOverview(*e->master, 1200);
    return e;
}

bool TesterApp::addSource(const std::string& source, double bpm, int key, Transition t, std::string& err) {
    auto e = makeEntry(source, bpm, key, t, err);
    if (!e) return false;
    songs_.push_back(std::move(*e));
    checkDraft(songs_.back());
    return true;
}

// Carrega em outra thread para a janela não travar enquanto decodifica os stems.
// LoadLowPrio: importação de VS novo (guia, seções…) com prioridade baixa, para não atrapalhar o áudio.
// slot: lugar na setlist (as músicas entram na ordem certa mesmo terminando fora de ordem).
void TesterApp::startLoad(const std::string& source, double bpm, int key, Transition t, int flags, int insertAt, double slot) {
    {
        std::lock_guard<std::mutex> lk(g_medleyRootMutex);
        g_medleyRoot = libraryRoot();
    }
    LoadJob job;
    job.source = source;
    job.flags = flags;
    job.insertAt = insertAt;
    job.t = t;
    job.bpm = bpm;
    job.key = key;
    if (slot < 0) {
        if (insertAt >= 0 && !songs_.empty()) {
            const int at = std::clamp(insertAt, 0, int(songs_.size()));
            const double prev = at > 0 ? songs_[size_t(at - 1)].slot : songs_.front().slot - 1.0;
            const double next = at < int(songs_.size()) ? songs_[size_t(at)].slot : prev + 2.0;
            slot = (prev + next) / 2.0;
        } else {
            slot = nextSlot_;
        }
    }
    job.slot = slot;
    nextSlot_ = std::max(nextSlot_, std::floor(slot) + 1.0);
    const bool low = (flags & LoadLowPrio) != 0;
    job.result = std::async(std::launch::async, [source, bpm, key, t, low] {
#ifdef _WIN32
        if (low) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        std::string err;
        auto e = makeEntry(source, bpm, key, t, err);
#ifdef _WIN32
        if (low) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
#endif
        return std::make_pair(std::move(e), err);
    });
    loads_.push_back(std::move(job));
}

// Manda a setlist ao motor sem perder a música atual (as músicas novas podem ter entrado antes dela).
void TesterApp::pushKeepingCurrent() {
    pushPending_ = false;
    if (!engine_) return;
    pushSetlist();
    if (curSlotKnown_)
        for (int i = 0; i < int(songs_.size()); ++i)
            if (songs_[size_t(i)].slot == curSlot_) {
                engine_->goToSong(i);
                break;
            }
}

// Cada música entra na setlist (e no motor) assim que fica pronta, sem esperar as outras.
void TesterApp::collectLoads() {
    // música atual antes das mudanças (para continuar nela)
    {
        const int cur = engine_ ? engine_->currentSong() : -1;
        curSlotKnown_ = cur >= 0 && cur < int(songs_.size());
        if (curSlotKnown_) curSlot_ = songs_[size_t(cur)].slot;
    }
    bool added = false;
    std::string goTo;  // música aberta da Biblioteca para ouvir: vai para ela quando a setlist for atualizada
    for (auto it = loads_.begin(); it != loads_.end();) {
        if (it->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ++it;
            continue;
        }
        auto r = it->result.get();
        const LoadJob& job = *it;
        if (r.first) {
            Entry& ne = *r.first;
            ne.temp = (job.flags & LoadTemp) != 0;
            ne.slot = job.slot;
            // Pasta de VS importada (sem .palco): grava o .palco na primeira vez, para não importar
            // de novo a cada abertura (a importação com a guia é o que demora).
            if (!ne.report.fromPalcoFile && !isVirtualSource(ne.source) && !ne.report.folder.empty()) {
                const std::string out = palco::defaultPalcoPath(*ne.master, ne.report);
                std::error_code ec;
                std::string err;
                if (!fs::exists(fs::u8path(out), ec)) {
                    if (palco::writeSongFile(*ne.master, ne.report, out, err)) ne.report.fromPalcoFile = true;
                    else message_ += "Não consegui gravar o .palco de " + ne.master->title + ": " + err + "\n";
                }
                libScanAt_ = -100;  // relê a biblioteca
            }
            int at = 0;
            while (at < int(songs_.size()) && songs_[size_t(at)].slot <= job.slot) ++at;
            songs_.insert(songs_.begin() + at, std::move(ne));
            if (editSong_ >= at && at < int(songs_.size()) - 1) ++editSong_;
            checkDraft(songs_[size_t(at)]);
            selected_ = at;
            if (job.flags & LoadGoTo) goTo = job.source;
            added = true;
        } else {
            message_ += "Não consegui abrir " + it->source + ": " + r.second + "\n";
        }
        it = loads_.erase(it);
    }
    if (added) {
        // tocando: não reinicia o motor no meio da música; as novas entram quando parar
        if (engine_ && engine_->isPlaying()) pushPending_ = true;
        else pushKeepingCurrent();
        saveSettings();
    }
    if (pushPending_ && engine_ && !engine_->isPlaying() && !added) pushKeepingCurrent();
    if (!goTo.empty() && engine_ && !pushPending_) {
        for (int i = int(songs_.size()) - 1; i >= 0; --i)
            if (songs_[size_t(i)].source == goTo) {
                if (!engine_->isPlaying()) engine_->goToSong(i);
                selected_ = i;
                view_ = 0;
                break;
            }
    }
}
// ---------------- Configurações ----------------

void TesterApp::saveSettings() {
    if (libraryOverride_) return;  // PALCO_BIBLIOTECA (testes/capturas): nunca mexe no config de verdade
    std::ofstream f(fs::u8path(settingsPath_));
    if (!f) return;
    // a biblioteca vem antes das músicas (elas são guardadas relativas a ela)
    if (!libraryConfig_.empty()) f << "library " << libraryConfig_ << "\n";
    f << "outputs " << outputs_ << "\nsplit " << split_ << "\nbuffer " << bufferIdx_ << "\nexclusive " << exclusive_ << "\n";
    f << "padpreset " << padPreset_ << "\nquantize " << quantize_ << "\n";
    f << "freeclick " << freeBpm_ << " " << freeMeter_ << " " << (freeAccent_ ? 1 : 0) << "\n";
    f << "contagem_falada " << (countOn_ ? 1 : 0) << " " << countDb_ << "\n";
    if (routesSaved_) {
        savedRoutesDual_ = dual();
        f << "routes_outputs " << outputs_ << "\nroutes_dual " << (dual() ? 1 : 0) << "\n";
        for (int b = 0; b < palco::kNumBuses; ++b)
            f << "route " << kBusKeys[b] << " " << routes_[b].mode << " " << routes_[b].a << " " << routes_[b].b << "\n";
    }
    for (int i = 0; i < palco::kPadParamCount; ++i) f << "padparam " << i << " " << padVals_[i] << "\n";
    if (deviceIdx_ >= 0 && deviceIdx_ < int(devices_.size())) f << "device " << devices_[size_t(deviceIdx_)].name << "\n";
    if (!dev2Key_.empty() || !dev2Name_.empty()) f << "device2ch " << dev2SavedCh_ << "\ndevice2key " << dev2Key_ << "\ndevice2 " << dev2Name_ << "\n";
    if (adj1Ms_ != 0 || adj2Ms_ != 0) f << "adjust " << adj1Ms_ << " " << adj2Ms_ << "\n";
    if (exclNoticeOff_) f << "aviso_exclusivo 0\n";
    if (!setlistName_.empty()) f << "setlist_nome " << setlistName_ << "\n";
    f << "tema " << palco_theme::theme().key << "\nlayout_ao_vivo " << (liveLayout_ ? "completo" : "palco") << "\n";  // v38: Aparência
    if (learnMap_.size()) for (const auto& lb : learnMap_) f << "aprender " << lb << "\n";
    f << "celular " << (remoteOn_ ? 1 : 0) << "\ncelular_porta " << remotePort_ << "\n";
    if (!remoteCode_.empty()) f << "celular_codigo " << remoteCode_ << "\n";
    for (const auto& l : setlistLines()) f << l << "\n";
    if (!setlistName_.empty() && !libraryOverride_) writeSetlistFile(setlistPath(setlistName_), setlistName_);  // a setlist aberta fica salva
}

std::vector<std::string> TesterApp::setlistLines() const {
    // Setlist: músicas carregadas, as que ainda estão carregando e as indisponíveis (na posição em que estavam).
    const std::string root = libraryOverride_ ? (libraryConfig_.empty() ? defaultLibraryDir() : libraryConfig_) : libraryRoot();
    std::vector<std::pair<double, std::string>> lines;  // (lugar, linha): prontas, carregando e indisponíveis
    auto line = [&](const std::string& src, const Transition& t, double bpm, int key) {
        std::ostringstream o;
        o << "song\t" << (isVirtualSource(src) ? src : palco::toSetlistPath(src, root)) << "\t" << int(t.mode) << "\t" << t.gapSeconds << "\t" << t.crossfadeSeconds << "\t" << bpm
          << "\t" << key;
        return o.str();
    };
    for (const auto& e : songs_)
        if (!e.temp) lines.push_back({e.slot, line(e.source, e.transition, e.demoBpm, e.demoKey)});
    for (const auto& l : loads_)
        if (!(l.flags & LoadTemp)) lines.push_back({l.slot, line(l.source, l.t, l.bpm, l.key)});
    for (const auto& m : missing_) {
        std::ostringstream o;
        o << "song\t" << m.stored << "\t" << int(m.t.mode) << "\t" << m.t.gapSeconds << "\t" << m.t.crossfadeSeconds << "\t" << m.demoBpm << "\t"
          << m.demoKey;
        lines.push_back({double(m.pos), o.str()});
    }
    std::stable_sort(lines.begin(), lines.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<std::string> out;
    for (const auto& l : lines) out.push_back(l.second);
    return out;
}
void TesterApp::loadSettings() {
    std::ifstream f(fs::u8path(settingsPath_));
    std::string line;
    std::vector<Missing> songLines;  // músicas: abertas depois de ler a pasta da biblioteca
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("song\t", 0) == 0) {
            Missing m;
            if (parseSongLine(line, int(songLines.size()), m)) songLines.push_back(m);
            continue;
        }
        std::istringstream ss(line);
        std::string key;
        ss >> key;
        if (key == "library") {
            std::string p;
            std::getline(ss >> std::ws, p);
            libraryConfig_ = p;
            if (!libraryOverride_) libraryDir_ = p;
        }
        else if (key == "freeclick") {
            double b = 120;
            int m = 2, a = 1;
            if (ss >> b >> m >> a) {
                freeBpm_ = std::clamp(b, 40.0, 240.0);
                freeMeter_ = std::clamp(m, 0, 3);
                freeAccent_ = a != 0;
            }
        }
        else if (key == "contagem_falada") {
            int on = 0;
            float db = 0;
            ss >> on >> db;
            countOn_ = on != 0;
            countDb_ = std::isfinite(db) ? std::clamp(db, -12.0f, 6.0f) : 0.0f;
        }
        else if (key == "outputs") ss >> outputs_;
        else if (key == "split") ss >> split_;
        else if (key == "buffer") ss >> bufferIdx_;
        else if (key == "exclusive") ss >> exclusive_;
        else if (key == "padpreset") ss >> padPreset_;
        else if (key == "routes_outputs") ss >> savedRoutesOutputs_;
        else if (key == "setlist_nome") std::getline(ss >> std::ws, setlistName_);
        else if (key == "tema") {  // v38: Aparência
            std::string t;
            ss >> t;
            if (const int ti = palco_theme::themeFind(t.c_str()); ti >= 0) palco_theme::setTheme(ti);
            themeSaved_ = true;
        }
        else if (key == "layout_ao_vivo") {
            std::string t;
            ss >> t;
            liveLayout_ = t == "completo" ? 1 : 0;
        }
        else if (key == "celular") { int v = 0; ss >> v; remoteOn_ = v != 0; }
        else if (key == "celular_porta") { ss >> remotePort_; remotePort_ = std::clamp(remotePort_, 1024, 65000); }
        else if (key == "celular_codigo") {
            std::string c;
            ss >> c;
            if (c.size() == 4 && std::all_of(c.begin(), c.end(), [](char ch) { return ch >= '0' && ch <= '9'; })) remoteCode_ = c;
        }
        else if (key == "aprender") {
            std::string b;
            std::getline(ss >> std::ws, b);
            if (!b.empty()) learnMap_.push_back(b);
        }
        else if (key == "routes_dual") { int v = 0; ss >> v; savedRoutesDual_ = v != 0; }
        else if (key == "device2ch") ss >> dev2SavedCh_;
        else if (key == "device2key") std::getline(ss >> std::ws, dev2Key_);
        else if (key == "device2") std::getline(ss >> std::ws, dev2Name_);
        else if (key == "adjust") {
            ss >> adj1Ms_ >> adj2Ms_;
            adj1Ms_ = std::clamp(adj1Ms_, -20.0f, 20.0f);
            adj2Ms_ = std::clamp(adj2Ms_, -20.0f, 20.0f);
        }
        else if (key == "aviso_exclusivo") { int v = 1; ss >> v; exclNoticeOff_ = v == 0; }
        else if (key == "route") {
            std::string name;
            Route r;
            if (ss >> name >> r.mode >> r.a >> r.b)
                for (int b = 0; b < palco::kNumBuses; ++b)
                    if (name == kBusKeys[b]) {
                        r.mode = std::clamp(r.mode, 0, b >= palco::BusDrums ? 3 : 2);
                        savedRoutes_[b] = r;
                        savedHas_[b] = true;
                        routesSaved_ = true;
                    }
        }
        else if (key == "quantize") { ss >> quantize_; quantize_ = std::clamp(quantize_, 0, 3); }
        else if (key == "padparam") {
            int i = -1;
            float v = 0;
            if ((ss >> i >> v) && i >= 0 && i < palco::kPadParamCount) padVals_[i] = palco::PadParams::clampValue(i, v);
        }
        else if (key == "device") {
            std::string name;
            std::getline(ss >> std::ws, name);
            for (size_t i = 0; i < devices_.size(); ++i)
                if (devices_[i].name == name) deviceIdx_ = int(i);
        }
    }
    outputs_ = std::clamp(outputs_, 1, 64);
    bufferIdx_ = std::clamp(bufferIdx_, 0, 4);
    loadSongLines(songLines);
}

bool TesterApp::parseSongLine(const std::string& line, int pos, Missing& m) {
    std::vector<std::string> p;
    std::stringstream ss(line);
    std::string tok;
    while (std::getline(ss, tok, '\t')) p.push_back(tok);
    if (p.size() < 7) return false;  // song, origem, modo, pausa, crossfade, bpm e tom da demo
    Transition t{TransitionMode(std::clamp(std::atoi(p[2].c_str()), 0, 2)), std::atof(p[3].c_str()), std::atof(p[4].c_str())};
    m = Missing{pos, p[1], t, std::atof(p[5].c_str()), std::atoi(p[6].c_str())};
    return true;
}

void TesterApp::loadSongLines(const std::vector<Missing>& songLines) {
    // Cada música é procurada primeiro na biblioteca atual ("lib:…", ou pelo nome da pasta).
    // Se não estiver disponível (SSD desconectado), fica guardada e volta quando a pasta aparecer.
    const std::string root = libraryRoot();
    for (const auto& m : songLines) {
        const std::string real = isVirtualSource(m.stored) ? m.stored : palco::fromSetlistPath(m.stored, root);
        std::error_code ec;
        if (!isVirtualSource(real) && (real.rfind("lib:", 0) == 0 || !fs::exists(fs::u8path(real), ec)))
            missing_.push_back(m);
        else
            startLoad(real, m.demoBpm, m.demoKey, m.t, 0, -1, double(m.pos));
    }
    nextSlot_ = std::max(nextSlot_, double(songLines.size()));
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
    {  // Aprender: nota (com força), CC (valor > 0) ou program change
        const int st = data[0] & 0xF0, ch = (data[0] & 0x0F) + 1;
        std::string trig;
        if (st == 0x90 && size >= 3 && data[2] > 0) trig = "nota " + std::to_string(data[1]) + " ch " + std::to_string(ch);
        else if (st == 0xB0 && size >= 3 && data[2] > 0) trig = "cc " + std::to_string(data[1]) + " ch " + std::to_string(ch);
        else if (st == 0xC0 && size >= 2) trig = "pc " + std::to_string(data[1]) + " ch " + std::to_string(ch);
        if (!trig.empty()) {
            if (learnAction_ >= 0) {
                learnCaptured_ = trig;
                return;  // aprendendo: não aciona nada
            }
            if (learnedMidi_.count(trig)) {  // vínculo aprendido: só ele age (o mapa padrão não dispara junto)
                midiTriggers_.push_back(trig);
                midiLog_.push_front(trig + "  -> acionou (aprendido)");
                while (midiLog_.size() > 40) midiLog_.pop_back();
                return;
            }
        }
    }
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
// Layout: trilho de navegação à esquerda (Ao vivo, Setlist, Saídas, MIDI,
// Ajuda), barra de transporte em cima, a tela escolhida no meio e um rodapé
// com o estado da placa. Tudo desenhado com ImDrawList (gradientes, sombras,
// ícones do Windows), sem custo para a thread de áudio.

UiFonts& uiFonts() {
    static UiFonts f;
    return f;
}

namespace {

enum Icon { IconPlay, IconPause, IconStop, IconPrev, IconNext, IconLoop, IconStopEnd, IconWave, IconFadeIn, IconFadeOut, IconMinus, IconPlus };

// Paleta: fica em Theme.h (tema estilo Apple, modo escuro).
using namespace palco_theme;
const char* kBusShort[] = {"Banda", "Click", "Guia", "Pad"};

// Ícones Segoe Fluent / MDL2
const unsigned kIcoPlay = 0xE768, kIcoPause = 0xE769, kIcoStop = 0xE71A, kIcoPrev = 0xE892, kIcoNext = 0xE893,
               kIcoRepeat = 0xE8EE, kIcoAdd = 0xE710, kIcoFolder = 0xE838, kIcoList = 0xE8FD, kIcoSpeakers = 0xE7F5,
               kIcoHelp = 0xE897, kIcoMusic = 0xE8D6, kIcoMidi = 0xE765, kIcoPad = 0xE706, kIcoMinus = 0xE738, kIcoPlusS = 0xE710, kIcoLibrary = 0xE8F1, kIcoDevices = 0xE772, kIcoEdit = 0xE70F;

float ui() { return ImGui::GetFontSize() / 18.0f; }
ImFont* F(ImFont* f) { return f ? f : ImGui::GetFont(); }
float FS(ImFont* f) { return f ? f->FontSize : ImGui::GetFontSize(); }

ImVec4 mix(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
ImVec4 lighten(const ImVec4& c, float t) { return mix(c, ImVec4(1, 1, 1, c.w), t); }
ImVec4 darken(const ImVec4& c, float t) { return mix(c, ImVec4(0, 0, 0, c.w), t); }
ImVec4 alpha(const ImVec4& c, float a) { return ImVec4(c.x, c.y, c.z, a); }
ImU32 col(const ImVec4& c) { return ImGui::ColorConvertFloat4ToU32(c); }
ImU32 col(const ImVec4& c, float a) { return ImGui::ColorConvertFloat4ToU32(alpha(c, a)); }
ImU32 col(float r, float g, float b, float a = 1) { return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a)); }

std::string utf8(unsigned cp) {
    std::string s;
    if (cp < 0x80) s += char(cp);
    else if (cp < 0x800) { s += char(0xC0 | (cp >> 6)); s += char(0x80 | (cp & 0x3F)); }
    else { s += char(0xE0 | (cp >> 12)); s += char(0x80 | ((cp >> 6) & 0x3F)); s += char(0x80 | (cp & 0x3F)); }
    return s;
}

// Avança/volta um passo da UTF-8 (para nunca cortar no meio de uma letra).
size_t utf8Next(const std::string& s, size_t i) {
    ++i;
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) ++i;
    return i;
}
size_t utf8Prev(const std::string& s, size_t i) {
    if (i == 0) return 0;
    --i;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
    return i;
}

// Pinta os vértices acrescentados desde v0 com um gradiente de c0 para c1 ao longo de a->b.
void shade(ImDrawList* dl, int v0, ImVec2 a, ImVec2 b, const ImVec4& c0, const ImVec4& c1) {
    const ImVec2 d = b - a;
    const float dd = std::max(1e-3f, d.x * d.x + d.y * d.y);
    for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        const float t = std::clamp(((v.pos.x - a.x) * d.x + (v.pos.y - a.y) * d.y) / dd, 0.0f, 1.0f);
        ImVec4 c = mix(c0, c1, t);
        c.w *= float((v.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
        v.col = ImGui::ColorConvertFloat4ToU32(c);
    }
}

void gradRect(ImDrawList* dl, ImVec2 a, ImVec2 b, const ImVec4& top, const ImVec4& bottom, float r, ImDrawFlags fl = 0) {
    const int v0 = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32_WHITE, r, fl);
    shade(dl, v0, a, ImVec2(a.x, b.y), top, bottom);
}

void gradRectDiag(ImDrawList* dl, ImVec2 a, ImVec2 b, const ImVec4& c0, const ImVec4& c1, float r) {
    const int v0 = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32_WHITE, r);
    shade(dl, v0, a, b, c0, c1);
}

void gradCircle(ImDrawList* dl, ImVec2 c, float r, const ImVec4& top, const ImVec4& bottom) {
    const int v0 = dl->VtxBuffer.Size;
    dl->AddCircleFilled(c, r, IM_COL32_WHITE, 48);
    shade(dl, v0, ImVec2(c.x, c.y - r), ImVec2(c.x, c.y + r), top, bottom);
}

// v37: anel com degradê ciano -> violeta (pontos especiais: Play tocando).
void gradRing(ImDrawList* dl, ImVec2 c, float r, float th, const ImVec4& c0, const ImVec4& c1) {
    const int n = 64;
    for (int i = 0; i < n; ++i) {
        const float a0 = -1.5708f + 6.2832f * float(i) / n, a1 = -1.5708f + 6.2832f * float(i + 1) / n;
        const float u = 0.5f - 0.5f * std::cos(6.2832f * (float(i) + 0.5f) / n);
        dl->PathArcTo(c, r, a0, a1 + 0.02f, 3);
        dl->PathStroke(ImGui::ColorConvertFloat4ToU32(ImVec4(c0.x + (c1.x - c0.x) * u, c0.y + (c1.y - c0.y) * u, c0.z + (c1.z - c0.z) * u, 1)), 0, th);
    }
}

// ---------- v38: desenhos do tema (brilho, Play com o gradiente da logo, cartões) ----------

// Brilho radial: cor cheia no centro, some na borda (fundo da Aurora, brilho do Play).
void radialGlow(ImDrawList* dl, ImVec2 c, float r, const ImVec4& color) {
    const int n = 72;
    const ImVec2 uv = dl->_Data->TexUvWhitePixel;
    const ImU32 c0 = col(color), cm = col(color, color.w * 0.35f), c1 = col(color, 0.0f);
    const float rm = r * 0.45f;
    dl->PrimReserve(n * 9, n * 9);
    for (int i = 0; i < n; ++i) {
        const float a0 = 6.2831853f * float(i) / n, a1 = 6.2831853f * float(i + 1) / n;
        const ImVec2 d0(std::cos(a0), std::sin(a0)), d1(std::cos(a1), std::sin(a1));
        const ImVec2 m0 = c + d0 * rm, m1 = c + d1 * rm, o0 = c + d0 * r, o1 = c + d1 * r;
        dl->PrimVtx(c, uv, c0), dl->PrimVtx(m0, uv, cm), dl->PrimVtx(m1, uv, cm);
        dl->PrimVtx(m0, uv, cm), dl->PrimVtx(o0, uv, c1), dl->PrimVtx(o1, uv, c1);
        dl->PrimVtx(m0, uv, cm), dl->PrimVtx(o1, uv, c1), dl->PrimVtx(m1, uv, cm);
    }
}

// Cor do gradiente cônico da esfera da logo (azul claro -> violeta -> rosa -> pêssego -> azul), t em 0..1.
ImVec4 logoConic(float t) {
    static const ImVec4 st[] = {ImVec4(0.561f, 0.827f, 1.0f, 1), ImVec4(0.478f, 0.361f, 1.0f, 1), ImVec4(1.0f, 0.373f, 0.635f, 1),
                                ImVec4(1.0f, 0.722f, 0.420f, 1), ImVec4(0.561f, 0.827f, 1.0f, 1)};
    t = t - std::floor(t);
    const float x = t * 4.0f;
    const int i = std::min(3, int(x));
    return mix(st[i], st[i + 1], x - float(i));
}

// Disco com o gradiente cônico da logo ("from 200deg"), borda suavizada.
void logoDisc(ImDrawList* dl, ImVec2 c, float r) {
    const int n = 96;
    const ImVec2 uv = dl->_Data->TexUvWhitePixel;
    const float start = 200.0f / 360.0f;
    dl->PrimReserve(n * 3, n * 3);
    for (int i = 0; i < n; ++i) {
        const float t0 = float(i) / n, t1 = float(i + 1) / n;
        const float a0 = 6.2831853f * (start + t0), a1 = 6.2831853f * (start + t1);  // a partir do topo, sentido horário
        const ImVec2 p0(c.x + std::sin(a0) * r, c.y - std::cos(a0) * r), p1(c.x + std::sin(a1) * r, c.y - std::cos(a1) * r);
        const ImU32 k0 = col(logoConic(t0)), k1 = col(logoConic(t1));
        dl->PrimVtx(c, uv, col(logoConic((t0 + t1) / 2))), dl->PrimVtx(p0, uv, k0), dl->PrimVtx(p1, uv, k1);
    }
    for (int i = 0; i < n; ++i) {  // contorno fino na mesma cor (borda sem serrilhado)
        const float t0 = float(i) / n;
        const float a0 = 6.2831853f * (start + t0) - 1.5707963f, a1 = a0 + 6.2831853f / n;
        dl->PathArcTo(c, r - 0.5f, a0, a1 + 0.02f, 2);
        dl->PathStroke(col(logoConic(t0 + 0.5f / n)), 0, 1.2f);
    }
}

// Botão Play do tema: gradiente da logo (Premium/Aurora), dourado (Dourado) ou chapado (Calmo/Preto).
// Tocando: o triângulo cheio continua e a borda pisca (regra: botão único com a borda piscando).
void drawPlayDisc(ImDrawList* dl, ImVec2 c, float r, bool playing, float hover) {
    const float S = ui();
    const palco_theme::Tokens& t = palco_theme::theme();
    if (t.playGlow.w > 0) radialGlow(dl, c, r * (1.55f + 0.08f * hover), alpha(t.playGlow, t.playGlow.w * (0.8f + 0.4f * hover)));
    if (t.playStyle == palco_theme::PlayLogo) logoDisc(dl, c, r);
    else if (t.playStyle == palco_theme::PlayLinear) gradCircle(dl, c, r, t.play0, t.play1);
    else dl->AddCircleFilled(c, r, col(t.play0), 64);
    if (hover > 0.01f) dl->AddCircleFilled(c, r, col(1, 1, 1, 0.08f * hover), 64);
    if (playing) {
        const float blink = 0.55f + 0.45f * std::sin(float(ImGui::GetTime()) * 6.2831853f);
        dl->AddCircle(c, r + 4 * S, col(kGreen, blink), 64, 2.5f * S);
    }
    const float tr = r * 0.40f;
    const ImVec2 tc0 = c + ImVec2(tr * 0.18f, 0);
    dl->AddTriangleFilled(ImVec2(tc0.x - tr * 0.75f, tc0.y - tr), ImVec2(tc0.x - tr * 0.75f, tc0.y + tr), ImVec2(tc0.x + tr, tc0.y), col(t.playIcon));
}

// Cartão do tema: gradiente vertical, contorno fino e a linha de luz de 1 px no topo.
void stageCard(ImDrawList* dl, ImVec2 a, ImVec2 b, float r) {
    const palco_theme::Tokens& t = palco_theme::theme();
    gradRect(dl, a, b, t.cardTop, t.cardBot, r);
    if (t.cardBorder.w > 0) dl->AddRect(a, b, col(t.cardBorder), r, 0, 1.0f);
    if (t.cardLight.w > 0) dl->AddLine(ImVec2(a.x + r, a.y + 0.5f), ImVec2(b.x - r, a.y + 0.5f), col(t.cardLight), 1.0f);
}

// Cor de fundo opaca equivalente ao cartão (para misturar cores de seção "sobre o cartão").
ImVec4 cardFlat() {
    const palco_theme::Tokens& t = palco_theme::theme();
    return mix(t.bg, alpha(t.cardBot, 1), t.cardBot.w);
}

// Gradiente horizontal (barra de progresso, onda tocada).
void hGrad(ImDrawList* dl, ImVec2 a, ImVec2 b, const ImVec4& c0, const ImVec4& c1, float r) {
    const int v0 = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32_WHITE, r);
    shade(dl, v0, a, ImVec2(b.x, a.y), c0, c1);
}

// v37: linha de 1 px que separa áreas, no meio do espaço acima da janela atual.
void areaLineAbove(float x0, float x1) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float y = std::floor(ImGui::GetWindowPos().y - ImGui::GetStyle().ItemSpacing.y * 0.5f) + 0.5f;
    dl->PushClipRectFullScreen();
    dl->AddLine(ImVec2(x0, y), ImVec2(x1, y), ImGui::ColorConvertFloat4ToU32(palco_theme::kLine), 1.0f);
    dl->PopClipRect();
}

void softShadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, float strength = 1) {
    const float S = ui();
    for (int i = 1; i <= 4; ++i) {
        const float g = float(i) * 2.0f * S;
        dl->AddRectFilled(a - ImVec2(g, g) + ImVec2(0, 3 * S), b + ImVec2(g, g) + ImVec2(0, 3 * S),
                          col(0, 0, 0, 0.07f * strength * float(5 - i) / 4.0f), r + g);
    }
}

// Janela modal com sombra leve por fora (o fundo escurecido vem do tema).
bool beginModal(const char* id, bool* open = nullptr, ImGuiWindowFlags fl = 0) {
    if (!ImGui::BeginPopupModal(id, open, fl)) return false;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetWindowPos(), b = a + ImGui::GetWindowSize();
    dl->PushClipRectFullScreen();
    shadow(dl, a, b, ImGui::GetStyle().WindowRounding, ui(), 1.4f);
    dl->PopClipRect();
    return true;
}

// Valor animado (0..1) guardado por id: para transições suaves de hover.
float anim(ImGuiID id, bool on, float speed = 14) {
    float* v = ImGui::GetStateStorage()->GetFloatRef(id, 0.0f);
    *v += ((on ? 1.0f : 0.0f) - *v) * std::min(1.0f, ImGui::GetIO().DeltaTime * speed);
    return *v;
}

void text(ImDrawList* dl, ImFont* f, ImVec2 p, const ImVec4& c, const char* t) { dl->AddText(F(f), FS(f), p, col(c), t); }
ImVec2 textSize(ImFont* f, const char* t) { return F(f)->CalcTextSizeA(FS(f), FLT_MAX, 0, t); }
void textCentered(ImDrawList* dl, ImFont* f, ImVec2 c, const ImVec4& color, const char* t) {
    const ImVec2 s = textSize(f, t);
    text(dl, f, ImVec2(c.x - s.x / 2, c.y - s.y / 2), color, t);
}

// Quebra em até maxLines linhas centralizadas na largura w. Palavra maior que a linha é
// partida entre letras; o que sobrar depois da última linha vira "…" no fim dela.
void textWrapCentered(ImDrawList* dl, ImFont* f, float x, float w, float y, const ImVec4& c, const std::string& t, int maxLines,
                      bool center = true) {
    static const char* kEll = "\xE2\x80\xA6";
    auto fits = [&](const std::string& s) { return textSize(f, s.c_str()).x <= w; };
    // palavras, já partidas quando não cabem sozinhas numa linha
    std::vector<std::string> words;
    std::istringstream ss(t);
    std::string word;
    while (ss >> word) {
        while (!fits(word)) {
            size_t cut = 0;
            for (size_t i = utf8Next(word, 0); i <= word.size(); i = utf8Next(word, i)) {
                if (!fits(word.substr(0, i))) break;
                cut = i;
                if (i == word.size()) break;
            }
            if (cut == 0) cut = utf8Next(word, 0);
            if (cut >= word.size()) break;
            words.push_back(word.substr(0, cut) + "\x01");  // \x01: sem espaço até a próxima parte
            word = word.substr(cut);
        }
        words.push_back(word);
    }
    std::vector<std::string> lines;
    std::string cur;
    bool glue = false;
    for (std::string wd : words) {
        const bool nextGlue = !wd.empty() && wd.back() == '\x01';
        if (nextGlue) wd.pop_back();
        const std::string tryLine = cur.empty() ? wd : cur + (glue ? "" : " ") + wd;
        if (cur.empty() || fits(tryLine)) cur = tryLine;
        else {
            lines.push_back(cur);
            cur = wd;
        }
        glue = nextGlue;
    }
    if (!cur.empty()) lines.push_back(cur);
    if (int(lines.size()) > maxLines) {
        lines.resize(size_t(maxLines));
        std::string& last = lines.back();
        while (!last.empty() && !fits(last + kEll)) last.resize(utf8Prev(last, last.size()));
        while (!last.empty() && last.back() == ' ') last.pop_back();
        last += kEll;
    }
    const float lh = FS(f) * 1.15f;
    for (size_t i = 0; i < lines.size(); ++i) {
        const float lw = textSize(f, lines[i].c_str()).x;
        text(dl, f, ImVec2(center ? x + (w - lw) / 2 : x, y + float(i) * lh), c, lines[i].c_str());
    }
}

void drawShapeIcon(ImDrawList* dl, int icon, ImVec2 c, float r, ImU32 fg) {
    switch (icon) {
        case IconPlay: dl->AddTriangleFilled({c.x - r * 0.6f, c.y - r}, {c.x - r * 0.6f, c.y + r}, {c.x + r, c.y}, fg); break;
        case IconPause:
            dl->AddRectFilled({c.x - r * 0.75f, c.y - r}, {c.x - r * 0.2f, c.y + r}, fg, 2);
            dl->AddRectFilled({c.x + r * 0.2f, c.y - r}, {c.x + r * 0.75f, c.y + r}, fg, 2);
            break;
        case IconStop: dl->AddRectFilled({c.x - r * 0.75f, c.y - r * 0.75f}, {c.x + r * 0.75f, c.y + r * 0.75f}, fg, 3); break;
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
            dl->PathStroke(fg, 0, r * 0.25f);
            dl->AddTriangleFilled({c.x + r * 0.35f, c.y - r * 0.95f}, {c.x + r * 1.05f, c.y - r * 0.35f},
                                  {c.x + r * 0.35f, c.y - r * 0.05f}, fg);
            break;
        case IconStopEnd:
            dl->AddTriangleFilled({c.x - r, c.y - r * 0.8f}, {c.x - r, c.y + r * 0.8f}, {c.x + r * 0.35f, c.y}, fg);
            dl->AddRectFilled({c.x + r * 0.5f, c.y - r}, {c.x + r * 0.85f, c.y + r}, fg);
            break;
        case IconWave:  // onda (pad)
            for (int i = 0; i <= 16; ++i) {
                const float t = float(i) / 16.0f;
                dl->PathLineTo({c.x - r + 2 * r * t, c.y - std::sin(t * 6.2831853f) * r * 0.55f});
            }
            dl->PathStroke(fg, 0, 2.0f * ui());  // traço de 2 px, igual aos outros ícones
            break;
        case IconFadeIn:  // triângulo subindo
            dl->AddTriangleFilled({c.x - r, c.y + r * 0.75f}, {c.x + r, c.y + r * 0.75f}, {c.x + r, c.y - r * 0.75f}, fg);
            break;
        case IconFadeOut:  // triângulo descendo
            dl->AddTriangleFilled({c.x - r, c.y - r * 0.75f}, {c.x - r, c.y + r * 0.75f}, {c.x + r, c.y + r * 0.75f}, fg);
            break;
        case IconMinus: dl->AddRectFilled({c.x - r * 0.8f, c.y - r * 0.12f}, {c.x + r * 0.8f, c.y + r * 0.12f}, fg, 1); break;
        case IconPlus:
            dl->AddRectFilled({c.x - r * 0.8f, c.y - r * 0.12f}, {c.x + r * 0.8f, c.y + r * 0.12f}, fg, 1);
            dl->AddRectFilled({c.x - r * 0.12f, c.y - r * 0.8f}, {c.x + r * 0.12f, c.y + r * 0.8f}, fg, 1);
            break;
    }
}

// Ícone da fonte do Windows (cp = 0: só a forma desenhada); se não houver, desenha a forma equivalente.
// small = 14 px (pílulas), big = 26 px.
void icon(ImDrawList* dl, unsigned cp, int fallback, ImVec2 c, const ImVec4& color, bool big = false, bool sm = false, bool mid = false) {
    ImFont* f = big ? uiFonts().iconBig : sm ? uiFonts().iconSmall : mid ? uiFonts().iconMid : uiFonts().icon;
    if (cp && f && f->FindGlyphNoFallback(ImWchar(cp))) {
        const std::string s = utf8(cp);
        const ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, s.c_str());
        dl->AddText(f, f->FontSize, ImVec2(std::floor(c.x - ts.x / 2), std::floor(c.y - ts.y / 2)), col(color), s.c_str());
    } else if (fallback >= 0) {
        drawShapeIcon(dl, fallback, c, (big ? 11.0f : sm ? 5.5f : mid ? 9.5f : 7.0f) * ui(), col(color));
    }
}

// Contorno verde-água de 2 px no controle com o foco do teclado (Tab / setas).
void focusRing(ImVec2 a, ImVec2 b, float r) {
    if (!ImGui::IsItemFocused() || !ImGui::GetIO().NavVisible) return;
    const float S = ui();
    ImGui::GetWindowDrawList()->AddRect(a - ImVec2(3 * S, 3 * S), b + ImVec2(3 * S, 3 * S), col(kAccent), r + 3 * S, 0, 2 * S);
}

// Retângulo arredondado com contorno tracejado.
void dashedRect(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, ImU32 c, float th) {
    const float S = ui(), dash = 5 * S, gap = 4 * S;
    auto line = [&](ImVec2 p, ImVec2 q) {
        const ImVec2 d = q - p;
        const float L = std::sqrt(d.x * d.x + d.y * d.y);
        if (L <= 0) return;
        const ImVec2 u = d / L;
        for (float t = 0; t < L; t += dash + gap) dl->AddLine(p + u * t, p + u * std::min(L, t + dash), c, th);
    };
    line({a.x + r, a.y}, {b.x - r, a.y});
    line({b.x, a.y + r}, {b.x, b.y - r});
    line({b.x - r, b.y}, {a.x + r, b.y});
    line({a.x, b.y - r}, {a.x, a.y + r});
    const float pi = 3.14159265f;
    const ImVec2 cs[4] = {{a.x + r, a.y + r}, {b.x - r, a.y + r}, {b.x - r, b.y - r}, {a.x + r, b.y - r}};
    for (int i = 0; i < 4; ++i) {
        dl->PathArcTo(cs[i], r, pi + float(i) * 0.5f * pi, pi + float(i + 1) * 0.5f * pi, 8);
        dl->PathStroke(c, 0, th);
    }
}

void caps(const char* t) {
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "%s", t);
    ImGui::PopFont();
}

// Fundo de botão chapado, sem borda (#1B2129; hover #222A33). Ativo: a cor do controle a 12%
// com contorno interno de 2 px.
void surface(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, float hov, bool held, bool active, const ImVec4& ac) {
    const float S = ui();
    ImVec4 bg = mix(kBtn, kBtnHover, hov);
    if (held) bg = lighten(kBtnHover, 0.05f);
    if (active) bg = mix(bg, ac, 0.06f);
    dl->AddRectFilled(a, b, col(bg), r);
    dl->AddRect(a, b, col(active ? ac : kLine), r, 0, 1.0f * S);
}

// Ícones só de contorno (traço uniforme), para a barra do topo: play, pausa, anterior, próxima,
// parar e parar no fim. r = metade da altura do ícone.
void drawOutlineIcon(ImDrawList* dl, int ic, ImVec2 c, float r, ImU32 fg, float th) {
    switch (ic) {
        case IconPlay: dl->AddTriangle({c.x - r * 0.62f, c.y - r}, {c.x - r * 0.62f, c.y + r}, {c.x + r * 0.95f, c.y}, fg, th); break;
        case IconPause:
            dl->AddRect({c.x - r * 0.70f, c.y - r}, {c.x - r * 0.20f, c.y + r}, fg, 1.5f, 0, th);
            dl->AddRect({c.x + r * 0.20f, c.y - r}, {c.x + r * 0.70f, c.y + r}, fg, 1.5f, 0, th);
            break;
        case IconStop: dl->AddRect({c.x - r * 0.8f, c.y - r * 0.8f}, {c.x + r * 0.8f, c.y + r * 0.8f}, fg, 2, 0, th); break;
        case IconPrev:
            dl->AddLine({c.x - r * 0.85f, c.y - r}, {c.x - r * 0.85f, c.y + r}, fg, th);
            dl->AddTriangle({c.x + r * 0.85f, c.y - r}, {c.x + r * 0.85f, c.y + r}, {c.x - r * 0.45f, c.y}, fg, th);
            break;
        case IconNext:
            dl->AddLine({c.x + r * 0.85f, c.y - r}, {c.x + r * 0.85f, c.y + r}, fg, th);
            dl->AddTriangle({c.x - r * 0.85f, c.y - r}, {c.x - r * 0.85f, c.y + r}, {c.x + r * 0.45f, c.y}, fg, th);
            break;
        case IconStopEnd:
            dl->AddTriangle({c.x - r * 0.9f, c.y - r * 0.85f}, {c.x - r * 0.9f, c.y + r * 0.85f}, {c.x + r * 0.35f, c.y}, fg, th);
            dl->AddLine({c.x + r * 0.75f, c.y - r}, {c.x + r * 0.75f, c.y + r}, fg, th);
            break;
        default: drawShapeIcon(dl, ic, c, r, fg); break;
    }
}

bool roundButton(const char* id, ImVec2 c, float r, unsigned cp, int fb, bool active, const ImVec4& ac, const char* tip,
                 bool big = false, bool outline = false) {
    ImGui::SetCursorScreenPos(ImVec2(c.x - r, c.y - r));
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(r * 2, r * 2));
    const bool hovered = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    const float h = anim(ImGui::GetItemID(), hovered);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (h > 0.01f || held) dl->AddCircleFilled(c, r - 2 * ui(), col(1, 1, 1, held ? 0.10f : 0.06f * h), 48);
    const ImVec4 fg = active ? lighten(ac, 0.15f * h) : mix(lighten(kMuted, 0.4f), kText, h);
    if (outline) drawOutlineIcon(dl, fb, c, r * 0.36f, col(fg), 2 * ui());
    else icon(dl, cp, fb, c, fg, big);
    focusRing(c - ImVec2(r, r), c + ImVec2(r, r), r);
    if (tip && hovered) ImGui::SetTooltip("%s", tip);
    return pressed;
}

// Pílula com ícone de 14 px e texto (Pad, Repetir, Parar no fim, Fade in/out).
bool pillToggle(const char* id, ImVec2 p, ImVec2 size, unsigned cp, int fb, const char* label, bool on, const ImVec4& ac,
                const char* tip) {
    const float S = ui();
    ImGui::SetCursorScreenPos(p);
    const bool pressed = ImGui::InvisibleButton(id, size);
    const bool hovered = ImGui::IsItemHovered();
    const float h = anim(ImGui::GetItemID(), hovered);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    surface(dl, p, p + size, size.y / 2, h, ImGui::IsItemActive(), on, ac);
    focusRing(p, p + size, size.y / 2);
    const ImVec2 ls = textSize(uiFonts().label, label);
    const float iconW = cp || fb >= 0 ? 20 * S : 0;
    const float x = p.x + (size.x - (iconW + ls.x)) / 2;
    if (iconW > 0) icon(dl, cp, fb, ImVec2(x + 7 * S, p.y + size.y / 2), on ? lighten(ac, 0.2f) : mix(kMuted, kText, 0.6f + 0.4f * h), false, true);
    text(dl, uiFonts().label, ImVec2(x + iconW, p.y + (size.y - ls.y) / 2 - 1 * S), on ? lighten(ac, 0.2f) : mix(lighten(kMuted, 0.3f), kText, h), label);
    if (tip && hovered) ImGui::SetTooltip("%s", tip);
    return pressed;
}

void chip(ImDrawList* dl, ImVec2 p, const char* t, const ImVec4& bg, const ImVec4& fg, float* outW = nullptr) {
    const float S = ui();
    const ImVec2 ts = textSize(uiFonts().label, t);
    const ImVec2 sz(ts.x + 16 * S, 22 * S);
    dl->AddRectFilled(p, p + sz, col(bg), sz.y / 2);
    text(dl, uiFonts().label, ImVec2(p.x + 8 * S, p.y + (sz.y - ts.y) / 2), fg, t);
    if (outW) *outW = sz.x;
}

void inlineChip(const char* t, const ImVec4& c) {
    const float S = ui();
    const ImVec2 ts = textSize(uiFonts().label, t);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(ts.x + 16 * S, 22 * S));
    chip(ImGui::GetWindowDrawList(), p, t, alpha(c, 0.14f), lighten(c, 0.15f));
}

ImVec4 busColorRaw(int bus) {
    switch (bus) {
        case palco::BusClick: return {0.96f, 0.60f, 0.22f, 1};
        case palco::BusGuide: return {0.98f, 0.80f, 0.32f, 1};
        case palco::BusPad: return {0.36f, 0.80f, 0.56f, 1};
        case palco::BusDrums: return {0.93f, 0.36f, 0.38f, 1};  // mesmas cores dos grupos do mixer
        case palco::BusPerc: return {0.96f, 0.56f, 0.42f, 1};
        case palco::BusBass: return {0.62f, 0.45f, 0.98f, 1};
        case palco::BusGtr: return {0.98f, 0.52f, 0.28f, 1};
        case palco::BusKeys: return {0.30f, 0.62f, 0.98f, 1};
        case palco::BusVox: return {0.95f, 0.45f, 0.74f, 1};
        default: return kBlue;
    }
}

ImVec4 busColor(int bus) { return soften(busColorRaw(bus)); }

ImVec4 roleColorRaw(const std::string& role, int bus) {
    if (bus != palco::BusBand) return busColorRaw(bus);
    if (role == "Bateria") return {0.93f, 0.36f, 0.38f, 1};
    if (role == "Baixo") return {0.62f, 0.45f, 0.98f, 1};
    if (role == "Guitarras") return {0.98f, 0.52f, 0.28f, 1};
    if (role == "Teclas") return {0.30f, 0.62f, 0.98f, 1};
    if (role == "Vozes") return {0.95f, 0.45f, 0.74f, 1};
    if (role == "Cordas") return {0.24f, 0.78f, 0.84f, 1};
    if (role == "Metais") return {0.88f, 0.74f, 0.32f, 1};
    return {0.58f, 0.62f, 0.68f, 1};
}

ImVec4 roleColor(const std::string& role, int bus) { return soften(roleColorRaw(role, bus)); }

ImVec4 songColorRaw(const std::string& title) {
    static const ImVec4 pal[] = {{0.22f, 0.42f, 0.86f, 1}, {0.50f, 0.32f, 0.88f, 1}, {0.84f, 0.27f, 0.36f, 1},
                                 {0.88f, 0.50f, 0.18f, 1}, {0.10f, 0.58f, 0.52f, 1}, {0.76f, 0.28f, 0.62f, 1},
                                 {0.26f, 0.56f, 0.30f, 1}};
    unsigned h = 2166136261u;
    for (unsigned char c : title) h = (h ^ c) * 16777619u;
    return pal[h % (sizeof pal / sizeof pal[0])];
}
ImVec4 songColor(const std::string& title) { (void)title; return kLine; }  // v36: capas neutras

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

// Grupos do mixer (Ao vivo). A ordem aqui é a ordem na tela.
struct StemGroupInfo { const char* name; ImVec4 color; };
const StemGroupInfo kStemGroups[] = {
    {"Click e guia", {0.96f, 0.60f, 0.22f, 1}}, {"Bateria", {0.93f, 0.36f, 0.38f, 1}}, {"Percussão", {0.96f, 0.56f, 0.42f, 1}},
    {"Baixo", {0.62f, 0.45f, 0.98f, 1}},        {"Guitarras", {0.98f, 0.52f, 0.28f, 1}}, {"Teclas", {0.30f, 0.62f, 0.98f, 1}},
    {"Vozes", {0.95f, 0.45f, 0.74f, 1}},        {"Outros", {0.58f, 0.62f, 0.68f, 1}},
};
constexpr int kNumStemGroups = int(sizeof kStemGroups / sizeof kStemGroups[0]);

// Grupo do mixer (índice em kStemGroups) a partir do barramento em que o stem soa
// (o grupo é decidido no núcleo, em assignStemGroups, e vale também para o roteamento).
int stemGroup(const palco::Stem& st, const std::string&) {
    switch (palco::stemOutBus(st)) {
        case palco::BusClick:
        case palco::BusGuide: return 0;
        case palco::BusDrums: return 1;
        case palco::BusPerc: return 2;
        case palco::BusBass: return 3;
        case palco::BusGtr: return 4;
        case palco::BusKeys: return 5;
        case palco::BusVox: return 6;
        default: return 7;
    }
}
// Abreviação do nome da seção para chips estreitos (o número no fim é mantido).
std::string abbrevSection(const std::string& name) {
    std::string base = name, num;
    size_t k = base.size();
    while (k > 0 && std::isdigit(static_cast<unsigned char>(base[k - 1]))) --k;
    if (k < base.size() && k > 0 && base[k - 1] == ' ') {
        num = base.substr(k);
        base = base.substr(0, k - 1);
    }
    std::string low;
    for (char ch : base) {
        const unsigned char u = static_cast<unsigned char>(ch);
        low += u < 128 ? char(std::tolower(u)) : ch;
    }
    auto st = [&](const char* p) { return low.rfind(p, 0) == 0; };
    std::string ab;
    if (st("contagem")) ab = "Cont.";
    else if (st("pr") && low.find("refr") != std::string::npos) ab = "Pré";
    else if (st("turnaround")) ab = "Turn";
    else if (st("instrumental")) ab = "Instr";
    else if (st("a cap")) ab = "A cap.";
    else if (st("refr")) ab = "Ref";
    else if (st("verso")) ab = "V";
    else if (st("interl")) ab = "Inter.";
    else return name;
    return num.empty() ? ab : ab + " " + num;
}

// Sigla da seção para o selo redondo da faixa de onda (CT, I, V2, PR, R1, P, IN, T, AC, F).
std::string sectionCode(const std::string& name) {
    std::string base = name, num;
    size_t k = base.size();
    while (k > 0 && std::isdigit(static_cast<unsigned char>(base[k - 1]))) --k;
    if (k < base.size() && k > 0 && base[k - 1] == ' ') {
        num = base.substr(k);
        base = base.substr(0, k - 1);
    }
    std::string low;
    for (char ch : base) {
        const unsigned char u = static_cast<unsigned char>(ch);
        low += u < 128 ? char(std::tolower(u)) : ch;
    }
    auto st = [&](const char* p) { return low.rfind(p, 0) == 0; };
    std::string code;
    if (st("contagem")) code = "CT";
    else if (st("intro")) code = "I";
    else if (st("pr") && low.find("refr") != std::string::npos) code = "PR";
    else if (st("verso") || st("verse")) code = "V";
    else if (st("refr") || st("chorus") || st("coro")) code = "R";
    else if (st("ponte") || st("bridge")) code = "P";
    else if (st("instrumental")) code = "IN";
    else if (st("turnaround")) code = "T";
    else if (st("a cap")) code = "AC";
    else if (st("final") || st("outro")) code = "F";
    else if (st("interl")) code = "IL";
    else if (st("tag")) code = "TG";
    else {
        for (char ch : base)
            if (std::isalpha(static_cast<unsigned char>(ch))) {
                code = char(std::toupper(static_cast<unsigned char>(ch)));
                break;
            }
        if (code.empty()) code = "?";
    }
    return code + num;
}

// Texto numa linha que cabe em w: inteiro, ou cortado com "…" no fim (nunca no meio de uma letra).
std::string ellipsize(ImFont* f, const std::string& s, float w) {
    if (textSize(f, s.c_str()).x <= w) return s;
    static const char* kEll = "\xE2\x80\xA6";
    std::string t = s;
    while (!t.empty() && textSize(f, (t + kEll).c_str()).x > w) t.resize(utf8Prev(t, t.size()));
    while (!t.empty() && t.back() == ' ') t.pop_back();
    return t + kEll;
}

// O que cabe no chip: nome inteiro, a abreviação ou só as primeiras letras (nunca no meio de uma letra).
std::string fitSectionName(const std::string& name, float w, ImFont* f) {
    if (textSize(f, name.c_str()).x <= w) return name;
    const std::string ab = abbrevSection(name);
    if (textSize(f, ab.c_str()).x <= w) return ab;
    std::string out;
    for (size_t i = utf8Next(ab, 0); i <= ab.size(); i = utf8Next(ab, i)) {
        const std::string t = ab.substr(0, i);
        if (textSize(f, t.c_str()).x > w) break;
        out = t;
        if (i == ab.size()) break;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// Botão pequeno de texto (M, S, chips). Desligado: #1B2129 com texto cinza; ligado: a cor cheia
// com texto escuro (ou onText, ex.: branco no M vermelho).
bool chipButton(const char* id, ImVec2 p, ImVec2 size, const char* label, bool on, const ImVec4& onCol, const char* tip,
                const ImVec4* onText = nullptr) {
    ImGui::SetCursorScreenPos(p);
    const bool pressed = ImGui::InvisibleButton(id, size);
    const bool hovered = ImGui::IsItemHovered();
    const float h = anim(ImGui::GetItemID(), hovered);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (on) dl->AddRectFilled(p, p + size, col(lighten(onCol, 0.08f * h)), 6 * ui());
    else dl->AddRectFilled(p, p + size, col(mix(kBtn, kBtnHover, h)), 6 * ui());
    textCentered(dl, uiFonts().label, p + size * 0.5f, on ? (onText ? *onText : kDarkText) : mix(kMuted, kText, h), label);
    focusRing(p, p + size, 6 * ui());
    if (tip && hovered) ImGui::SetTooltip("%s", tip);
    return pressed;
}

// ---------- Widgets próprios (mesmo visual em todas as telas) ----------

void drawChevron(ImDrawList* dl, ImVec2 c, float r, const ImVec4& color, bool down = true) {
    const float S = ui();
    if (down) {
        dl->AddLine({c.x - r, c.y - r * 0.5f}, {c.x, c.y + r * 0.5f}, col(color), 1.6f * S);
        dl->AddLine({c.x, c.y + r * 0.5f}, {c.x + r, c.y - r * 0.5f}, col(color), 1.6f * S);
    } else {
        dl->AddLine({c.x - r * 0.5f, c.y - r}, {c.x + r * 0.5f, c.y}, col(color), 1.6f * S);
        dl->AddLine({c.x + r * 0.5f, c.y}, {c.x - r * 0.5f, c.y + r}, col(color), 1.6f * S);
    }
}

void drawCheck(ImDrawList* dl, ImVec2 c, float r, const ImVec4& color) {
    const float S = ui();
    dl->AddLine({c.x - r, c.y}, {c.x - r * 0.3f, c.y + r * 0.7f}, col(color), 2 * S);
    dl->AddLine({c.x - r * 0.3f, c.y + r * 0.7f}, {c.x + r, c.y - r * 0.6f}, col(color), 2 * S);
}

// Posição de um popup preso a um controle (a..b): embaixo se couber, senão do lado com mais espaço
// (em cima, perto da borda de baixo); sempre dentro da janela. A altura máxima é o espaço − 16 px
// (o resto rola dentro do popup). size = tamanho que o conteúdo quer.
void placePopup(ImVec2 a, ImVec2 b, ImVec2 size) {
    const float S = ui();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float top = vp->WorkPos.y, bottom = vp->WorkPos.y + vp->WorkSize.y;
    const float left = vp->WorkPos.x + 8 * S, right = vp->WorkPos.x + vp->WorkSize.x - 8 * S;
    const float gap = 4 * S;
    const float below = bottom - (b.y + gap) - 16 * S, above = (a.y - gap) - top - 16 * S;
    const bool down = size.y <= below || below >= above;
    const float maxH = std::max(80 * S, down ? below : above);
    const float h = std::min(size.y, maxH);
    const float w = size.x + (size.y > maxH ? ImGui::GetStyle().ScrollbarSize : 0);
    const float x = std::clamp(a.x, left, std::max(left, right - w));
    const float y = down ? b.y + gap : a.y - gap - h;
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(size.x, right - left), 0), ImVec2(std::max(w, right - left), maxH));
}

// Dropdown desenhado: caixa de 28 px (ou h), raio 9, fundo #12171D, borda #2B333E, chevron; lista no mesmo estilo.
bool dropdown(const char* id, float w, const std::vector<std::string>& items, int* cur, const char* tip = nullptr, float h = 0) {
    const float S = ui();
    if (h <= 0) h = 28 * S;
    ImGui::PushID(id);
    ImFont* f = h >= 36 * S ? ImGui::GetFont() : F(uiFonts().mid);
    const float fs = h >= 36 * S ? ImGui::GetFontSize() : FS(uiFonts().mid);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton("dd", ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    const bool open = ImGui::IsPopupOpen("list");
    const float hv = anim(ImGui::GetItemID(), hovered || open);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 6 * S;
    dl->AddRectFilled(p, p + ImVec2(w, h), col(mix(kBtn, kBtnHover, hv)), r);
    if (open) dl->AddRect(p, p + ImVec2(w, h), col(kAccent, 0.8f), r, 0, 1.5f * S);
    focusRing(p, p + ImVec2(w, h), r);
    const char* label = (*cur >= 0 && *cur < int(items.size())) ? items[size_t(*cur)].c_str() : "";
    dl->PushClipRect(p, ImVec2(p.x + w - 28 * S, p.y + h), true);
    dl->AddText(f, fs, ImVec2(p.x + 12 * S, p.y + (h - fs) / 2 - 1 * S), col(kText), label);
    dl->PopClipRect();
    drawChevron(dl, ImVec2(p.x + w - 15 * S, p.y + h / 2), 4.5f * S, mix(kMuted, kText, hv), true);
    if (pressed) ImGui::OpenPopup("list");
    if (tip && hovered && !open) ImGui::SetTooltip("%s", tip);
    bool changed = false;
    float iw = w - 12 * S;
    for (const auto& it : items) iw = std::max(iw, f->CalcTextSizeA(fs, FLT_MAX, 0, it.c_str()).x + 48 * S);
    const float rh = std::max(30 * S, fs + 14 * S);
    {
        const float n = float(items.size());
        const float wantH = std::min(n * rh + std::max(0.0f, n - 1) * 2 * S + 12 * S, 420 * S);
        placePopup(p, p + ImVec2(w, h), ImVec2(std::max(w, iw + 12 * S), wantH));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 10 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6 * S, 6 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 2 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    ImGui::PushStyleColor(ImGuiCol_Border, kFieldLine);
    if (ImGui::BeginPopup("list")) {
        for (int i = 0; i < int(items.size()); ++i) {
            ImGui::PushID(i);
            const ImVec2 q = ImGui::GetCursorScreenPos();
            const bool sel = ImGui::InvisibleButton("it", ImVec2(iw, rh));
            const bool ih = ImGui::IsItemHovered();
            const float a = anim(ImGui::GetItemID(), ih || (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible));
            ImDrawList* pl = ImGui::GetWindowDrawList();
            if (a > 0.01f) pl->AddRectFilled(q, q + ImVec2(iw, rh), col(1, 1, 1, 0.06f * a), 7 * S);
            const bool on = i == *cur;
            if (on) drawCheck(pl, ImVec2(q.x + 14 * S, q.y + rh / 2), 4.5f * S, kAccent);
            pl->AddText(f, fs, ImVec2(q.x + 28 * S, q.y + (rh - fs) / 2 - 1 * S), col(on ? kAccent : mix(lighten(kMuted, 0.3f), kText, a)),
                        items[size_t(i)].c_str());
            if (sel) {
                if (*cur != i) changed = true;
                *cur = i;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    ImGui::PopID();
    return changed;
}

// Interruptor 44×26 com o texto ao lado.
bool toggleSwitch(const char* id, const char* label, bool* v, const char* tip = nullptr) {
    const float S = ui();
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 sw(44 * S, 26 * S);
    const ImVec2 ls = label && *label ? ImGui::CalcTextSize(label) : ImVec2(0, 0);
    const bool pressed = ImGui::InvisibleButton("t", ImVec2(sw.x + (ls.x > 0 ? 12 * S + ls.x : 0), sw.y));
    const bool hovered = ImGui::IsItemHovered();
    if (pressed) *v = !*v;
    const float hv = anim(ImGui::GetItemID(), hovered);
    const float t = anim(ImGui::GetID("pos"), *v, 18);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, p + sw, col(mix(mix(kIdle, lighten(kIdle, 0.12f), hv), kAccent, t)), sw.y / 2);
    const ImVec2 kc(p.x + 13 * S + t * 18 * S, p.y + sw.y / 2);
    dl->AddCircleFilled(kc + ImVec2(0, 1.5f * S), 10 * S, col(0, 0, 0, 0.3f), 24);
    dl->AddCircleFilled(kc, 10 * S, col(mix(ImVec4(0.85f, 0.88f, 0.92f, 1), ImVec4(1, 1, 1, 1), hv)), 24);
    focusRing(p, p + sw, sw.y / 2);
    if (ls.x > 0) dl->AddText(ImVec2(p.x + sw.x + 12 * S, p.y + (sw.y - ls.y) / 2), col(mix(lighten(kMuted, 0.4f), kText, std::max(hv, t))), label);
    if (tip && hovered) ImGui::SetTooltip("%s", tip);
    ImGui::PopID();
    return pressed;
}

// Controle segmentado (uma opção entre poucas). h padrão 34 px.
bool segmented(const char* id, const char* const* items, int n, int* cur, float w, float h = 0) {
    const float S = ui();
    if (h <= 0) h = 34 * S;
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, p + ImVec2(w, h), col(kField), 10 * S);
    const float segW = (w - 6 * S) / float(n);
    bool changed = false;
    ImFont* f = F(uiFonts().mid);
    for (int i = 0; i < n; ++i) {
        const ImVec2 a(p.x + 3 * S + float(i) * segW, p.y + 3 * S), b(a.x + segW, p.y + h - 3 * S);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("s", b - a) && *cur != i) {
            *cur = i;
            changed = true;
        }
        const float hv = anim(ImGui::GetItemID(), ImGui::IsItemHovered());
        const bool on = *cur == i;
        if (on) {
            dl->AddRectFilled(a, b, col(kSegOn), 8 * S);
            dl->AddRect(a, b, col(1, 1, 1, 0.06f), 8 * S);
        } else if (hv > 0.01f) {
            dl->AddRectFilled(a, b, col(1, 1, 1, 0.035f * hv), 8 * S);
        }
        focusRing(a, b, 8 * S);
        const ImVec2 ts = f->CalcTextSizeA(FS(uiFonts().mid), FLT_MAX, 0, items[i]);
        dl->PushClipRect(a, b, true);
        dl->AddText(f, FS(uiFonts().mid), ImVec2(std::floor((a.x + b.x - ts.x) / 2), std::floor((a.y + b.y - ts.y) / 2) - 1 * S),
                    col(on ? kText : mix(kMuted, kText, hv)), items[i]);
        dl->PopClipRect();
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(w, h));
    ImGui::PopID();
    return changed;
}

// Slider: trilho de 4 px preenchido em verde-água, polegar branco de 18 px e o valor à direita.
// Arrastar, clicar no trilho, rodinha do mouse. O último item é o próprio slider (IsItemDeactivated funciona).
bool slider(const char* id, float* v, float mn, float mx, const char* fmt, float w, const char* tip = nullptr) {
    const float S = ui();
    ImGui::PushID(id);
    char val[32];
    std::snprintf(val, sizeof val, fmt, *v);
    ImFont* lf = uiFonts().mid;
    const float valW = std::max(52 * S, textSize(lf, val).x + 12 * S);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = 28 * S;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    text(dl, lf, ImVec2(p.x + w - valW + 10 * S, p.y + (h - FS(lf)) / 2 - 1 * S), kText, val);
    const float x0 = p.x + 9 * S, x1 = p.x + w - valW - 9 * S;
    ImGui::InvisibleButton("sl", ImVec2(w - valW, h));
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    const float hv = anim(ImGui::GetItemID(), hovered || active);
    bool changed = false;
    if (active) {
        const float t = std::clamp((ImGui::GetMousePos().x - x0) / std::max(1.0f, x1 - x0), 0.0f, 1.0f);
        const float nv = mn + t * (mx - mn);
        if (nv != *v) {
            *v = nv;
            changed = true;
        }
    }
    if (hovered && ImGui::GetIO().MouseWheel != 0) {
        *v = std::clamp(*v + ImGui::GetIO().MouseWheel * (mx - mn) / 40.0f, mn, mx);
        changed = true;
    }
    const float t = (mx > mn) ? std::clamp((*v - mn) / (mx - mn), 0.0f, 1.0f) : 0.0f;
    const float cy = p.y + h / 2, xt = x0 + t * (x1 - x0);
    dl->AddRectFilled(ImVec2(x0, cy - 2 * S), ImVec2(x1, cy + 2 * S), col(kIdle), 2 * S);
    dl->AddRectFilled(ImVec2(x0, cy - 2 * S), ImVec2(xt, cy + 2 * S), col(kAccent), 2 * S);
    if (hv > 0.01f) dl->AddCircleFilled(ImVec2(xt, cy), 14 * S, col(kAccent, 0.14f * hv), 32);
    dl->AddCircleFilled(ImVec2(xt, cy + 1.5f * S), 9 * S, col(0, 0, 0, 0.35f), 24);
    dl->AddCircleFilled(ImVec2(xt, cy), 9 * S, col(1, 1, 1, 1), 24);
    if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) dl->AddCircle(ImVec2(xt, cy), 12 * S, col(kAccent), 24, 2 * S);
    if (tip && hovered && !active) ImGui::SetTooltip("%s", tip);
    ImGui::PopID();
    return changed;
}

enum BtnKind { BtnPrimary, BtnSecondary, BtnDanger };

// Botão: primário verde-água (texto escuro), secundário #202630, perigo avermelhado. Altura padrão 34 px.
bool button(const char* label, BtnKind kind = BtnSecondary, ImVec2 size = ImVec2(0, 0), const char* tip = nullptr) {
    const float S = ui();
    ImFont* f = F(uiFonts().mid);
    const float fs = FS(uiFonts().mid);
    const char* labelEnd = std::strstr(label, "##");  // "-##id": só "-" aparece
    const ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0, label, labelEnd);
    if (size.y <= 0) size.y = 34 * S;
    if (size.x < 0) size.x = ImGui::GetContentRegionAvail().x;
    else if (size.x == 0) size.x = ts.x + 32 * S;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(label, size);
    const bool hovered = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    const float h = anim(ImGui::GetItemID(), hovered);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 8 * S;
    ImVec4 fg = kText;
    if (kind == BtnPrimary) {  // azul do sistema cheio, texto branco
        dl->AddRectFilled(p, p + size, col(held ? kAccentActive : mix(kAccentFill, kBtnHover, h)), r);
        dl->AddRect(p, p + size, col(kText, 0.55f + 0.3f * h), r, 0, 1.0f * S);
        fg = kInk;
    } else if (kind == BtnDanger) {
        dl->AddRectFilled(p, p + size, col(mix(ImVec4(0.26f, 0.10f, 0.11f, 1), ImVec4(0.38f, 0.13f, 0.14f, 1), h)), r);
        fg = lighten(kRed, 0.45f);
    } else {
        dl->AddRectFilled(p, p + size, col(held ? lighten(kBtnHover, 0.05f) : mix(kBtn, kBtnHover, h)), r);
    }
    focusRing(p, p + size, r);
    dl->AddText(f, fs, ImVec2(std::floor(p.x + (size.x - ts.x) / 2), std::floor(p.y + (size.y - ts.y) / 2) - 1 * S), col(fg), label, labelEnd);
    if (tip && hovered) ImGui::SetTooltip("%s", tip);
    return pressed;
}

// Estilo dos campos de texto (40 px de altura, raio 10, fundo #12171D, borda #2B333E).
void pushFieldStyle(float height = 40) {
    const float S = ui();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * S, std::max(4.0f, (height * S - ImGui::GetFontSize()) / 2)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, kField);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, lighten(kField, 0.04f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, lighten(kField, 0.06f));
    ImGui::PushStyleColor(ImGuiCol_Border, kFieldLine);
}
void popFieldStyle() {
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(3);
}
// Contorno verde-água no campo em edição.
void fieldActiveRing() {
    if (ImGui::IsItemActive())
        ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), col(kAccent, 0.8f), 10 * ui(), 0, 1.5f * ui());
}

bool textField(const char* id, const char* hint, char* buf, size_t n, float w, ImGuiInputTextFlags fl = 0) {
    pushFieldStyle();
    ImGui::SetNextItemWidth(w);
    const bool r = ImGui::InputTextWithHint(id, hint, buf, n, fl);
    fieldActiveRing();
    popFieldStyle();
    return r;
}

// Número com − e + (34 px de altura).
bool stepper(const char* id, int* v, int mn, int mx, const char* tip = nullptr) {
    const float S = ui();
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 sz(124 * S, 34 * S);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, p + sz, col(kField), 10 * S);
    bool changed = false;
    for (int k = 0; k < 2; ++k) {
        const ImVec2 a(k == 0 ? p.x + 3 * S : p.x + sz.x - 31 * S, p.y + 3 * S), b(a.x + 28 * S, p.y + sz.y - 3 * S);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton(k == 0 ? "m" : "p", b - a)) {
            const int nv = std::clamp(*v + (k == 0 ? -1 : 1), mn, mx);
            if (nv != *v) {
                *v = nv;
                changed = true;
            }
        }
        const float hv = anim(ImGui::GetItemID(), ImGui::IsItemHovered());
        if (hv > 0.01f) dl->AddRectFilled(a, b, col(1, 1, 1, 0.06f * hv), 7 * S);
        focusRing(a, b, 7 * S);
        icon(dl, k == 0 ? kIcoMinus : kIcoPlusS, k == 0 ? IconMinus : IconPlus, (a + b) * 0.5f, mix(kMuted, kText, hv), false, true);
    }
    char t[16];
    std::snprintf(t, sizeof t, "%d", *v);
    const ImVec2 ts = textSize(uiFonts().mid, t);
    text(dl, uiFonts().mid, ImVec2(p.x + (sz.x - ts.x) / 2, p.y + (sz.y - ts.y) / 2 - 1 * S), kText, t);
    if (tip && ImGui::IsMouseHoveringRect(p, p + sz)) ImGui::SetTooltip("%s", tip);
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(sz);
    ImGui::PopID();
    return changed;
}

// Título de bloco (rótulo semibold, em frase).
void sectionTitle(const char* t) {
    ImGui::PushFont(F(uiFonts().mid));
    ImGui::TextColored(lighten(kMuted, 0.25f), "%s", t);
    ImGui::PopFont();
}

// ---------- Mixer: medidor estéreo e tira de fader com cara de mesa de som ----------

// Escala do fader (não linear, como numa mesa): mais curso perto do 0 dB. -60 = −∞ (mudo).
constexpr float kFaderMin = -60.0f, kFaderMax = 6.0f;
const float kFaderDb[] = {-60, -40, -20, -10, 0, 6};
const float kFaderPos[] = {0.00f, 0.12f, 0.35f, 0.55f, 0.78f, 1.00f};
float faderPos(float db) {
    db = std::clamp(db, kFaderMin, kFaderMax);
    for (int i = 1; i < 6; ++i)
        if (db <= kFaderDb[i]) return kFaderPos[i - 1] + (db - kFaderDb[i - 1]) / (kFaderDb[i] - kFaderDb[i - 1]) * (kFaderPos[i] - kFaderPos[i - 1]);
    return 1.0f;
}
float faderDb(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    for (int i = 1; i < 6; ++i)
        if (t <= kFaderPos[i]) return kFaderDb[i - 1] + (t - kFaderPos[i - 1]) / (kFaderPos[i] - kFaderPos[i - 1]) * (kFaderDb[i] - kFaderDb[i - 1]);
    return kFaderMax;
}
bool faderIsOff(float db) { return db <= kFaderMin + 0.05f; }

// Uma barra do medidor em segmentos (LED): verde até -12 dBFS, âmbar até -3, vermelho acima; pico retido ~1 s.
void drawMeterBar(ImDrawList* dl, float x0, float x1, float y0, float y1, const LevelMeter& m) {
    const float S = ui();
    auto yOfDb = [&](float d) { return y1 - (std::clamp(d, -54.0f, 0.0f) + 54.0f) / 54.0f * (y1 - y0); };
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), col(0.035f, 0.035f, 0.04f), 1);
    const float seg = 2 * S, gapS = 1 * S;
    for (float y = y1; y - seg >= y0; y -= seg + gapS) {
        const float dMid = -54.0f + 54.0f * (y1 - (y - seg / 2)) / (y1 - y0);
        const ImVec4 c = dMid > -3 ? kRed : dMid > -12 ? kAmber : kGreen;
        dl->AddRectFilled(ImVec2(x0, y - seg), ImVec2(x1, y), dMid <= m.db ? col(c) : col(1, 1, 1, 0.05f));
    }
    if (m.peakDb > -54) {
        const float yp = yOfDb(m.peakDb);
        const ImVec4 c = m.peakDb > -3 ? kRed : m.peakDb > -12 ? kAmber : kGreen;
        dl->AddRectFilled(ImVec2(x0, yp - 1.5f * S), ImVec2(x1, yp), col(lighten(c, 0.35f)));
    }
}

// Medidor estéreo: 2 barras de 4 px com 1 px entre elas e a luz de clip em cima.
void drawMeterStereo(ImDrawList* dl, float x, float y0, float y1, const LevelMeter& l, const LevelMeter& r) {
    const float S = ui();
    drawMeterBar(dl, x, x + 4 * S, y0, y1, l);
    drawMeterBar(dl, x + 5 * S, x + 9 * S, y0, y1, r);
    const bool clip = ImGui::GetTime() - std::max(l.clipAt, r.clipAt) < 1.5;
    dl->AddRectFilled(ImVec2(x, y0 - 5 * S), ImVec2(x + 9 * S, y0 - 2 * S), clip ? col(kRed) : col(1, 1, 1, 0.06f), 1);
}

// Tira do mixer, de cima para baixo: M/S (18 px), fader + medidor (todo o resto), valor (14 px), nome (14 px).
// Fader: arrastar (Ctrl = fino), rodinha do mouse, clique duplo na capa ou no valor = 0 dB.
bool faderStrip(const char* id, const std::string& name, const ImVec4& c, float* db, bool* mute, bool* solo, float w, float h,
                bool dimmed, const LevelMeter* meterL = nullptr, const LevelMeter* meterR = nullptr) {
    const float S = ui();
    bool changed = false;
    ImGui::PushID(id);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    dl->AddLine(ImVec2(p0.x + w + 1.5f * S, p0.y + 24 * S), ImVec2(p0.x + w + 1.5f * S, p0.y + h - 30 * S), col(kLine), 1.0f);  // v37: linha entre canais

    float y = p0.y + 2 * S;
    if (mute || solo) {
        const float cw = std::min(24 * S, (w - 2 * S) / 2), ch = 22 * S, x0 = p0.x + (w - 2 * cw - 2 * S) / 2;
        if (mute && chipButton("m", ImVec2(x0, y), ImVec2(cw, ch), "M", *mute, kRed, "Mudo", &kWhiteText)) {
            *mute = !*mute;
            changed = true;
        }
        if (solo && chipButton("s", ImVec2(x0 + cw + 2 * S, y), ImVec2(cw, ch), "S", *solo, kYellow, "Solo: ouvir só as faixas em solo")) {
            *solo = !*solo;
            changed = true;
        }
    }
    y += 22 * S;

    // área do fader: margem de meia capa em cima e embaixo
    const float capH = 16 * S, capW = std::min(30 * S, w - 22 * S);
    const float fy0 = y + 6 * S + capH / 2, fy1 = std::max(fy0 + 30 * S, p0.y + h - 28 * S - capH / 2 - 2 * S);
    const bool hasMeter = meterL != nullptr;
    const float tx = std::floor(p0.x + (hasMeter ? (w - 11 * S) * 0.5f + 3 * S : w * 0.5f + 5 * S));  // trilho
    auto yOf = [&](float v) { return fy1 - faderPos(v) * (fy1 - fy0); };
    if (hasMeter) drawMeterStereo(dl, p0.x + w - 11 * S, fy0, fy1, *meterL, meterR ? *meterR : *meterL);

    // escala à esquerda (9 px) e trilho de 4 px
    ImFont* tf = uiFonts().tiny;
    struct Mark { float db; const char* t; };
    static const Mark marks[] = {{6, "+6"}, {0, "0"}, {-10, "\xE2\x88\x92" "10"}, {-20, "\xE2\x88\x92" "20"}, {-40, "\xE2\x88\x92" "40"}, {-60, "\xE2\x88\x9E"}};
    for (const Mark& mk : marks) {
        const float yy = std::floor(yOf(mk.db)) + 0.5f;
        const bool zero = mk.db == 0;
        dl->AddLine(ImVec2(tx - 7 * S, yy), ImVec2(tx - 3 * S, yy), col(zero ? lighten(kMuted, 0.5f) : kMuted, zero ? 0.95f : 0.45f), 1);
        if (tf) {
            const ImVec2 ts = textSize(tf, mk.t);
            text(dl, tf, ImVec2(tx - 8 * S - ts.x, yy - ts.y / 2), zero ? lighten(kMuted, 0.5f) : alpha(kMuted, 0.75f), mk.t);
        }
    }
    const palco_theme::Tokens& FT = palco_theme::theme();
    const float capY = yOf(*db);
    if (FT.faderLogo) {  // v38b (Aurora): trilho preenchido com degradê violeta -> rosa
        dl->AddRectFilled(ImVec2(tx - 4 * S, fy0), ImVec2(tx + 4 * S, fy1), col(0, 0, 0, 0.40f), 4 * S);
        if (!faderIsOff(*db))
            gradRect(dl, ImVec2(tx - 4 * S, capY), ImVec2(tx + 4 * S, fy1), alpha(FT.wave1, dimmed ? 0.4f : 1.0f),
                     alpha(ImVec4(0.608f, 0.420f, 1.0f, 1), dimmed ? 0.4f : 1.0f), 4 * S);
    } else if (FT.faderMetal) {  // v38b (Dourado): trilho fino e capa metálica
        dl->AddRectFilled(ImVec2(tx - 1.5f * S, fy0), ImVec2(tx + 1.5f * S, fy1), col(0, 0, 0, 0.55f), 1.5f * S);
        if (!faderIsOff(*db)) dl->AddRectFilled(ImVec2(tx - 1.5f * S, capY), ImVec2(tx + 1.5f * S, fy1), col(kAccent, dimmed ? 0.35f : 0.85f), 1.5f * S);
    } else {
        dl->AddRectFilled(ImVec2(tx - 3 * S, fy0), ImVec2(tx + 3 * S, fy1), col(0.035f, 0.035f, 0.04f), 3 * S);  // trilho, 6 px
        if (!faderIsOff(*db)) dl->AddRectFilled(ImVec2(tx - 1 * S, capY), ImVec2(tx + 1 * S, fy1), col(kMuted, dimmed ? 0.2f : 0.4f), 1 * S);
    }

    // interação (Ctrl = ajuste fino)
    ImGui::SetCursorScreenPos(ImVec2(p0.x, fy0 - capH / 2 - 2 * S));
    ImGui::InvisibleButton("fader", ImVec2(w, fy1 - fy0 + capH + 4 * S));
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
    const float hv = anim(ImGui::GetItemID(), hovered || active);
    float* tpos = ImGui::GetStateStorage()->GetFloatRef(ImGui::GetID("t"), 0.0f);
    bool* rst = ImGui::GetStateStorage()->GetBoolRef(ImGui::GetID("rst"), false);  // depois do clique duplo: ignora o arraste até soltar
    if (!active) *rst = false;
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 m = ImGui::GetMousePos();
    const bool onCap = std::fabs(m.y - capY) <= capH / 2 + 3 * S;
    if (ImGui::IsItemActivated()) *tpos = onCap ? faderPos(*db) : std::clamp((fy1 - m.y) / (fy1 - fy0), 0.0f, 1.0f);
    if (active && !*rst) {
        if (!ImGui::IsItemActivated()) *tpos = std::clamp(*tpos - io.MouseDelta.y / (fy1 - fy0) * (io.KeyCtrl ? 0.15f : 1.0f), 0.0f, 1.0f);
        const float v = faderDb(*tpos);
        if (std::fabs(v - *db) > 1e-4f) {
            *db = v;
            changed = true;
        }
    }
    if (hovered && io.MouseWheel != 0) {
        *db = std::clamp(*db + io.MouseWheel * (io.KeyCtrl ? 0.1f : 1.0f), kFaderMin, kFaderMax);
        changed = true;
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {  // capa ou trilho: 0 dB
        *db = 0;
        *tpos = faderPos(0);
        *rst = true;
        changed = true;
    }
    char val[24];
    if (faderIsOff(*db)) std::snprintf(val, sizeof val, "-\xE2\x88\x9E");
    else std::snprintf(val, sizeof val, "%+.1f", *db);
    if (std::fabs(*db) < 0.05f) std::snprintf(val, sizeof val, "0.0");
    if (hovered && !active) ImGui::SetTooltip("%s: %s dB\nArraste (Ctrl = fino), rodinha do mouse\nClique duplo: 0 dB", name.c_str(), val);

    // capa 30×16 clara (#E9EDF2 -> #9AA3AD) com sombra e um risco central na cor do canal
    const float cy = std::round(yOf(*db));
    const ImVec2 ca(tx - capW / 2, cy - capH / 2), cb(tx + capW / 2, cy + capH / 2);
    if (FT.faderLogo) {  // bolinha branca
        const ImVec2 bc(tx, cy);
        dl->AddCircleFilled(bc + ImVec2(0, 2 * S), 9 * S, col(0, 0, 0, 0.45f), 24);
        dl->AddCircleFilled(bc, 8.5f * S + 1 * S * hv, col(1, 1, 1, dimmed ? 0.7f : 1.0f), 24);
    } else {
        dl->AddRectFilled(ca + ImVec2(0, 2 * S), cb + ImVec2(0, 3 * S), col(0, 0, 0, 0.5f), 3 * S);
        gradRect(dl, ca, cb, lighten(ImVec4(0.914f, 0.929f, 0.949f, 1), 0.5f * hv), lighten(ImVec4(0.604f, 0.639f, 0.678f, 1), 0.15f * hv), 3 * S);
        for (int k = -1; k <= 1; ++k) {
            const float ly = cy + float(k) * 4 * S;
            if (k == 0) dl->AddRectFilled(ImVec2(ca.x + 3 * S, ly - 1 * S), ImVec2(cb.x - 3 * S, ly + 1 * S), col(0.25f, 0.25f, 0.27f, dimmed ? 0.5f : 1.0f));
            else dl->AddLine(ImVec2(ca.x + 6 * S, ly), ImVec2(cb.x - 6 * S, ly), col(0, 0, 0, 0.18f), 1);
        }
    }
    if (active) dl->AddRect(ca - ImVec2(2 * S, 2 * S), cb + ImVec2(2 * S, 2 * S), col(kText, 0.7f), 4 * S, 0, 1.5f * S);
    if (focused) dl->AddRect(ca - ImVec2(3 * S, 3 * S), cb + ImVec2(3 * S, 3 * S), col(kAccent), 5 * S, 0, 2 * S);

    // valor (14 px, sem pílula; clique duplo = 0 dB) e nome (14 px, 1 linha com reticências; nome inteiro na dica)
    ImFont* lf = uiFonts().label;
    const float vy = p0.y + h - 28 * S;
    ImGui::SetCursorScreenPos(ImVec2(p0.x, vy));
    ImGui::InvisibleButton("val", ImVec2(w, 28 * S));
    const bool valHov = ImGui::IsItemHovered();
    if (valHov && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        *db = 0;
        changed = true;
    }
    if (valHov) ImGui::SetTooltip("%s\n%s dB  ·  clique duplo: 0 dB", name.c_str(), val);
    const ImVec2 vs = textSize(lf, val);
    dl->AddRectFilled(ImVec2(p0.x + 4 * S, vy - 1 * S), ImVec2(p0.x + w - 4 * S, vy + 13 * S), col(kLcd), 3 * S);  // valor numa caixinha embutida
    text(dl, lf, ImVec2(std::floor(p0.x + (w - vs.x) / 2), vy + (14 * S - vs.y) / 2 - 1 * S), *db > 0.05f ? kAmber : valHov ? kText : kMuted, val);
    std::string nm = name;
    if (textSize(lf, nm.c_str()).x > w - 4 * S) {
        static const char* kEll = "\xE2\x80\xA6";
        while (!nm.empty() && textSize(lf, (nm + kEll).c_str()).x > w - 4 * S) nm.resize(utf8Prev(nm, nm.size()));
        while (!nm.empty() && nm.back() == ' ') nm.pop_back();
        nm += kEll;
    }
    const ImVec2 ns = textSize(lf, nm.c_str());
    // nome num chip cinza com uma faixa fina (2 px) embaixo na cor do grupo
    dl->AddRectFilled(ImVec2(p0.x + 1 * S, vy + 13 * S), ImVec2(p0.x + w - 1 * S, vy + 28 * S), col(kSurf), 4 * S);
    dl->AddRectFilled(ImVec2(p0.x + 1 * S, vy + 26 * S), ImVec2(p0.x + w - 1 * S, vy + 28 * S), col(c, dimmed ? 0.35f : 0.9f), 1 * S, ImDrawFlags_RoundCornersBottom);
    text(dl, lf, ImVec2(std::floor(p0.x + (w - ns.x) / 2), vy + 13 * S + (13 * S - ns.y) / 2 - 1 * S), dimmed ? kMuted : kText, nm.c_str());

    ImGui::SetCursorScreenPos(p0);
    ImGui::Dummy(ImVec2(w, h));
    ImGui::PopID();
    return changed;
}

}  // namespace

// Captura de tela: escolhe a música e a seção pelo começo do nome (sem acentos),
// toca em silêncio a partir dela e agenda o pulo, para mostrar o cartão "a seguir".
void TesterApp::runCapture() {
    if (captureStage_ >= 3 || !engine_ || !loads_.empty()) return;
    auto lower = [](std::string t) {
        for (char& c : t)
            if (static_cast<unsigned char>(c) < 128) c = char(std::tolower(static_cast<unsigned char>(c)));
        return t;
    };
    std::vector<std::string> part;
    {
        std::stringstream ss(captureSpec_);
        std::string tok;
        while (std::getline(ss, tok, '|')) part.push_back(lower(tok));
    }
    while (part.size() < 3) part.emplace_back();
    int song = -1;
    for (int i = 0; i < int(songs_.size()) && song < 0; ++i)
        if (!part[0].empty() && lower(songs_[size_t(i)].master->title).find(part[0]) != std::string::npos) song = i;
    if (song < 0) {
        captureStage_ = 3;
        return;
    }
    const palco::Song& s = *songs_[size_t(song)].master;
    auto findSec = [&](const std::string& key) {
        for (int i = 0; i < int(s.sections.size()); ++i)
            if (!key.empty() && lower(s.sections[size_t(i)].name).rfind(key, 0) == 0) return i;
        return -1;
    };
    const double now = ImGui::GetTime();
    // 4ª parte "arranjo" ou "editor": usa o arranjo de exemplo "Teste" (criado e gravado se não existir)
    const bool wantArr = part.size() > 3 && (part[3] == "arranjo" || part[3] == "editor" || part[3] == "secao");
    if (captureStage_ == 0) {
        if (wantArr) {
            Entry& ce = songs_[size_t(song)];
            palco::Song& cs = *ce.master;
            if (!cs.findArrangement("Teste")) {
                std::vector<palco::ArrangementItem> items;
                for (const char* key : {"intro", "verso 1", "verso 2", "pr", "refr", "refr", "ponte", "refr", "final"}) {
                    int found = -1;
                    for (int i = 0; i < int(cs.sections.size()); ++i)
                        if (lower(cs.sections[size_t(i)].name).rfind(key, 0) == 0) {
                            const bool used = std::any_of(items.begin(), items.end(), [&](const palco::ArrangementItem& it) { return it.section == i; });
                            if (found < 0) found = i;
                            if (!used) { found = i; break; }
                        }
                    if (found >= 0) items.push_back({found, ""});
                }
                cs.arrangements.push_back({"Teste", items, 0});
                // só em memória, para a captura: o .palco dele não é alterado
            }
            if (part[3] == "arranjo") {  // só nesta captura: toca o "Teste" (não grava como ativo)
                cs.activeArrangement = "Teste";
                cs.applyArrangement();
                pushSetlist();  // só em memória: nada disso é gravado no .palco
            } else {
                engine_->goToSong(song);
                openArrangementEditor(ce);
                editSong_ = song;
                editName_ = "Teste";
                loadEditItems(ce);
                editSel_ = 3;
                if (part[3] == "secao") {  // popup "+ Seção" aberto, com muitos itens (barra de rolagem)
                    const auto base = editItems_;
                    for (int k = 0; k < 2; ++k) editItems_.insert(editItems_.end(), base.begin(), base.end());
                    capAddSec_ = true;
                }
                captureStage_ = 3;
                return;
            }
        }
        engine_->goToSong(song);
        captureStage_ = 1;
        captureAt_ = now;
    } else if (captureStage_ == 1 && now - captureAt_ > 0.6) {
        const int sec = findSec(part[1]);
        if (wantArr) engine_->seekItem(4, s.sectionStart(s.findArrangement("Teste")->items[4].section) + int64_t(s.framesPerBar() * 1.5));
        else if (sec >= 0) engine_->seek(s.sectionStart(sec) + int64_t(s.framesPerBar() * 1.5));
        engine_->play();
        captureStage_ = 2;
        captureAt_ = now;
    } else if (captureStage_ == 2 && now - captureAt_ > 0.8) {
        const int target = wantArr ? 6 : findSec(part[2]);  // arranjo: pula para o 7º item
        if (target >= 0) {
            engine_->jumpToSection(target, Quantize(quantize_));
            pendingSec_ = target;
            pendingSong_ = song;
            pendingAt_ = now;
        }
        if (part.size() > 3 && part[3] == "fadeout") engine_->fadeOut(4.0);  // 4ª parte opcional: tirar a música
        if (part.size() > 3 && part[3] == "padkey") openPadKey_ = true;      // ou abrir a escolha do tom do pad
        captureStage_ = 3;
    }
}

void TesterApp::draw() {
    collectLoads();
    {  // teste de estresse (PALCO_TESTE_SAIDAS=segundos): muda saídas, rotas e reabre a placa sem parar
        static const double until = [] { const char* v = std::getenv("PALCO_TESTE_SAIDAS"); return v ? std::atof(v) : 0.0; }();
        static int step = 0;
        if (until > 0 && ImGui::GetTime() > 3.0 && ImGui::GetTime() < 3.0 + until && engine_) {
            static const int seq[] = {4, 2, 1, 8, 3, 16, 2, 4};
            outputs_ = seq[step % 8];
            Route& r = routes_[step % palco::kNumBuses];
            r = Route{step % 4, (step * 7) % 20, (step * 3) % 20};
            applyRoutes();
            if (step % 25 == 24) openAudio();
            ++step;
        }
    }
    account_.poll();
    // Sem licença o app não toca. Nunca tira o som de quem já está tocando (o culto não para).
    locked_ = account_.enforced() && !account_.unlocked() && !(engine_ && engine_->isPlaying());
    pollPick();
    if (std::getenv("PALCO_TESTE_FALHA") && ImGui::GetTime() > 2.0) {  // teste do relatório de falha
        volatile int* p = nullptr;
        *p = 1;
    }
    pollLibrary();
    if (!countBoot_) {  // 1º quadro: vozes da contagem que já estão na pasta (sem gravar nada)
        countBoot_ = true;
        if (countOn_) wantCountVoice();
        else reloadCountVoice();
    }
    pollCountVoice();
    if (!captureSpec_.empty()) runCapture();
    if (engine_) {
        engine_->collectGarbage();
        const int cur = engine_->currentSong();
        if (cur != lastSong_) {
            lastSong_ = cur;
            applyStemState(cur);
        }
    }
    updateMeters();
    // Vigia: se a placa parar de pedir áudio por 1,5 s no modo exclusivo, reabre no compartilhado.
    if (deviceOpen_) {
        const int64_t tf = totalFrames_.load(std::memory_order_relaxed);
        const double now = ImGui::GetTime();
        if (tf != watchFrames_) {
            watchFrames_ = tf;
            watchAt_ = now;
        } else if (exclusiveActive_ && !deviceLost_ && now - watchAt_ > 1.5) {
            pollDevices(true);  // a placa foi desconectada? então não é o exclusivo que travou
            if (!deviceLost_) {
                exclusiveStalled_ = true;
                openAudio();
            }
            watchAt_ = now;
        }
    }
    pollDevices();
    pollLearned();
    pollRemote();
    if (device2Open_ && (maxPull2_.load(std::memory_order_relaxed) > period2_ || maxPush1_.load(std::memory_order_relaxed) != seenPush1_)) {  // blocos reais maiores que os informados: ponte maior
        seenPush1_ = maxPush1_.load(std::memory_order_relaxed);
        period2_ = std::max(period2_, maxPull2_.load(std::memory_order_relaxed));
        updateAlignment();
    }
    if (!logPonte_.empty() && dual() && ImGui::GetTime() - logPonteAt_ >= 1.0) {  // PALCO_LOG_PONTE: nível do FIFO e razão
        logPonteAt_ = ImGui::GetTime();
        std::ofstream lg(fs::u8path(logPonte_), std::ios::app);
        lg << int(ImGui::GetTime()) << "s\tfifo " << int(link_.fillAverage()) << "\talvo " << link_.target() << "\trazao " << std::fixed
           << std::setprecision(6) << link_.ratio() << "\tfaltas " << link_.underruns() << "\tsobras " << link_.overruns() << "\taberta "
           << (device2Open_ ? 1 : 0) << "\tponte_ms " << std::setprecision(1) << bridgeMs_ << "\tatraso1_ms " << delay1Ms_ << "\tbloco1 " << maxPush1_.load() << "\tbloco2 " << maxPull2_.load() << "x" << periods2_ << "\n";
    }
    if (sectionsDirty_ && engine_ && !engine_->isPlaying()) {  // seções editadas enquanto tocava
        sectionsDirty_ = false;
        const int cur = engine_->currentSong();
        const int64_t pos = engine_->positionFrames();
        pushSetlist();
        if (cur >= 0) engine_->goToSong(cur);
        engine_->seek(std::max<int64_t>(0, pos));
    }
    if (ImGui::GetTime() - monoCheckedAt_ > 2.0) {
        monoCheckedAt_ = ImGui::GetTime();
        checkWindowsMono();
    }
    const float S = ui();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("Palco", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar();
    if (palco_theme::theme().bgGlow) {  // v38 Aurora: brilhos radiais no fundo (violeta em cima à direita, azul embaixo à esquerda)
        ImDrawList* bdl = ImGui::GetWindowDrawList();
        const ImVec2 wp0 = ImGui::GetWindowPos(), ws0 = ImGui::GetWindowSize();
        const float rr = std::max(ws0.x, ws0.y) * 0.62f;
        radialGlow(bdl, ImVec2(wp0.x + ws0.x * 0.92f, wp0.y + ws0.y * 0.05f), rr, ImVec4(0.227f, 0.114f, 0.369f, 0.85f));
        radialGlow(bdl, ImVec2(wp0.x + ws0.x * 0.10f, wp0.y + ws0.y * 0.98f), rr * 0.9f, ImVec4(0.043f, 0.227f, 0.369f, 0.75f));
    }

    drawRail();
    ImGui::SameLine(0, 0);

    // Coluna principal
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("main", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (!stageMode()) drawHeader();  // v37: barra de controle de ponta a ponta (v38: no modo Palco os controles ficam embaixo)
    const float footerH = 30 * S;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * S, 2 * S));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("view", ImVec2(0, -footerH), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    switch (view_) {
        case 0:
            if (stageMode()) drawStage();
            else drawLive();
            break;
        case 1: drawSetlistView(); break;
        case 2:
            ImGui::BeginChild("pad", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
            drawPad();
            ImGui::EndChild();
            break;
        case 3:
            ImGui::BeginChild("outs", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
            drawOutputs();
            ImGui::EndChild();
            break;
        case 6: drawLibrary(); break;
        case 7:
            ImGui::BeginChild("editvs", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
            drawEditVs();
            ImGui::EndChild();
            break;
        case 4:
            ImGui::BeginChild("midi", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
            drawMidi();
            ImGui::EndChild();
            break;
        default:
            ImGui::BeginChild("help", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
            drawHelp();
            ImGui::EndChild();
            break;
    }
    ImGui::EndChild();
    {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * S, 0));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, kRail);
        ImGui::BeginChild("foot", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        const ImVec2 fp = ImGui::GetWindowPos();
        ImGui::GetWindowDrawList()->AddLine(fp, fp + ImVec2(ImGui::GetWindowWidth(), 0), col(kLine), 1.0f);
        drawFooter();
        ImGui::EndChild();
    }
    ImGui::EndChild();
    drawGuards();
    // v38: Tab (ou o botão Preparar / Modo palco) alterna o layout da tela Ao vivo
    if (view_ == 0 && !ImGui::GetIO().WantTextInput && learnAction_ < 0 && !keyIsLearned(ImGuiKey_Tab) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        const ImGuiID tabOwner = ImGui::GetID("palco_tab_layout");
        ImGui::SetKeyOwner(ImGuiKey_Tab, tabOwner);  // o Tab não percorre os controles nesta tela
        if (ImGui::IsKeyPressed(ImGuiKey_Tab, false) && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyAlt) setLiveLayout(liveLayout_ == 0 ? 1 : 0);
    }
    if (openAppearance_) {
        openAppearance_ = false;
        ImGui::OpenPopup("aparencia");
    }
    drawAppearance();
    drawAccount();
    drawUpdate();
    ImGui::End();
    drawPickVeil();

    // Atalho: barra de espaço toca/pausa quando nenhum campo de texto está ativo.
    // (com o foco do teclado visível num controle, o espaço aciona o controle)
    if (engine_ && !ImGui::GetIO().WantTextInput && !ImGui::GetIO().NavVisible && learnAction_ < 0 && !keyIsLearned(ImGuiKey_Space) &&
        ImGui::IsKeyPressed(ImGuiKey_Space, false))
        togglePlay();
    // Música escolhida com um clique (tocando outra): fica "pronta" até o Play.
    if (engine_) {
        if (midiCuePlay_.exchange(false)) togglePlay();
        const int cq = cue_.load();
        if (cq >= 0) {
            if (cq >= int(songs_.size()) || cq == engine_->currentSong()) cue_ = -1;
            else if (!engine_->isPlaying()) {  // parou (Parar, fim da música): a aberta vira a atual
                engine_->goToSong(cq);
                if (focusItem_ >= 0) engine_->seekItem(focusItem_, focusPos_);
                else if (focusPos_ > 0) engine_->seek(focusPos_);
                cue_ = -1;
            }
        }
    }
}

// Dica do Play (com uma música aberta, diz que a que toca sai com fade).
void TesterApp::playTooltip() {
    const int cq = cue_.load();
    if (engine_ && engine_->isPlaying() && cq >= 0 && cq < int(songs_.size()))
        ImGui::SetTooltip("Tocar \"%s\": a atual sai com fade de %g s  ·  espaço", songs_[size_t(cq)].master->title.c_str(), kSwitchFadeSeconds);
    else
        ImGui::SetTooltip(engine_ && engine_->isPlaying() ? "Parar (volta ao início)  ·  espaço" : "Tocar  ·  espaço");
}

// Um clique numa música: parado, ela vira a atual; tocando outra, ela ABRE na tela (em foco)
// e a que toca continua por baixo. Clicar na que toca volta o foco para ela.
void TesterApp::selectSong(int i) {
    if (!engine_ || i < 0 || i >= int(songs_.size())) return;
    const int cur = engine_->currentSong();
    if (!engine_->isPlaying()) {
        cue_ = -1;
        if (i != cur) engine_->goToSong(i);
    } else if (i == cur) {
        cue_ = -1;
    } else if (i != cue_.load()) {
        cue_ = i;
        focusPos_ = 0;
        focusItem_ = -1;
    }
}

// ---- Música em foco: a que toca, ou a aberta com um clique enquanto outra toca ----
int TesterApp::viewSong() const {
    const int cq = cue_.load();
    if (cq >= 0 && cq < int(songs_.size())) return cq;
    return engine_ ? engine_->currentSong() : -1;
}
bool TesterApp::viewLive() const { return !engine_ || viewSong() == engine_->currentSong(); }
bool TesterApp::viewPlaying() const { return engine_ && engine_->isPlaying() && viewLive(); }
int64_t TesterApp::viewPos() const { return !engine_ ? 0 : viewLive() ? engine_->positionFrames() : focusPos_; }
int TesterApp::viewSection() const {
    if (!engine_) return -1;
    if (viewLive()) return engine_->currentSection();
    const int v = viewSong();
    if (v < 0) return -1;
    const palco::Song& s = *songs_[size_t(v)].master;
    if (focusItem_ >= 0 && focusItem_ < int(s.order.size())) return s.order[size_t(focusItem_)];
    for (int i = 0; i < int(s.sections.size()); ++i)
        if (focusPos_ >= s.sectionStart(i) && focusPos_ < s.sectionEnd(i)) return i;
    return -1;
}
int TesterApp::viewPending() const { return engine_ && viewLive() ? engine_->pendingSection() : -1; }
int TesterApp::viewItem() const { return !engine_ ? -1 : viewLive() ? engine_->currentItem() : focusItem_; }
int TesterApp::viewPendingItem() const { return engine_ && viewLive() ? engine_->pendingItem() : -1; }
bool TesterApp::viewLoop() const { return engine_ && viewLive() && engine_->isLoopEnabled(); }
// Na música aberta (não tocando), clicar numa seção/ponto marca de onde ela começa no Play.
void TesterApp::viewSeek(int64_t f) {
    if (!engine_) return;
    if (viewLive()) engine_->seek(f);
    else focusPos_ = std::max<int64_t>(0, f), focusItem_ = -1;
}
void TesterApp::viewSeekItem(int item, int64_t f) {
    if (!engine_) return;
    if (viewLive()) engine_->seekItem(item, f);
    else focusPos_ = std::max<int64_t>(0, f), focusItem_ = item;
}
void TesterApp::viewJump(int idx, palco::Quantize q) {
    if (!engine_) return;
    if (viewLive()) {
        engine_->jumpToSection(idx, q);
        return;
    }
    const int v = viewSong();
    if (v < 0) return;
    const palco::Song& s = *songs_[size_t(v)].master;
    const bool arr = !s.order.empty();
    const int sec = arr ? (idx >= 0 && idx < int(s.order.size()) ? s.order[size_t(idx)] : -1) : idx;
    if (sec < 0 || sec >= int(s.sections.size())) return;
    focusPos_ = s.sectionStart(sec);
    focusItem_ = arr ? idx : -1;
}
void TesterApp::viewTranspose(int semis) {
    if (engine_ && viewLive()) engine_->setTranspose(semis);  // aberta: vale quando ela começar
}

// Indicador da música que toca por baixo (quando outra está aberta). Clique: volta o foco.
void TesterApp::livePill(const char* id, ImVec2 a, ImVec2 size) {
    if (!engine_ || !engine_->isPlaying() || viewLive()) return;
    const int cur = engine_->currentSong();
    if (cur < 0 || cur >= int(songs_.size())) return;
    const float S = ui();
    const palco::Song& s = *songs_[size_t(cur)].master;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 b = a + size;
    ImGui::SetCursorScreenPos(a);
    const bool pressed = ImGui::InvisibleButton(id, size);
    const float hv = anim(ImGui::GetItemID(), ImGui::IsItemHovered());
    dl->AddRectFilled(a, b, col(mix(kBtn, kBtnHover, hv)), size.y / 2);
    dl->AddRect(a, b, col(kGreen, 0.55f + 0.3f * hv), size.y / 2, 0, 1.5f * S);
    const float pulse = 0.5f + 0.5f * std::sin(float(ImGui::GetTime()) * 4.0f);
    const ImVec2 dc(a.x + size.y / 2 + 2 * S, (a.y + b.y) / 2);
    dl->AddCircleFilled(dc, 4.5f * S + 1.5f * S * pulse, col(kGreen, 0.25f), 16);
    dl->AddCircleFilled(dc, 4 * S, col(kGreen), 16);
    const int sec = engine_->currentSection();
    const int64_t pos = std::max<int64_t>(0, engine_->positionFrames());
    std::string t = "Tocando: " + s.title;
    if (sec >= 0 && sec < int(s.sections.size())) t += "  \xC2\xB7  " + s.sections[size_t(sec)].name;
    t += "  \xC2\xB7  " + fmtTime(double(pos) / s.sampleRate);
    ImFont* f = uiFonts().label;
    const float tx = dc.x + 10 * S;
    text(dl, f, ImVec2(tx, (a.y + b.y) / 2 - textSize(f, "A").y / 2), kText, ellipsize(f, t, b.x - tx - 12 * S).c_str());
    if (s.lengthFrames > 0) {
        const float pr = float(std::clamp(double(pos) / double(s.lengthFrames), 0.0, 1.0));
        const float r = size.y / 2;
        hGrad(dl, ImVec2(a.x + r, b.y - 3 * S), ImVec2(a.x + r + std::max(2 * S, (size.x - 2 * r) * pr), b.y - 1.5f * S),
              palco_theme::theme().wave0, palco_theme::theme().wave1, 1 * S);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s está tocando por baixo\nClique: voltar para ela", s.title.c_str());
    if (pressed) cue_ = -1;
}

// Play/Parar. Com uma música pronta e outra tocando: a atual sai com fade e a pronta começa.
void TesterApp::togglePlay() {
    if (locked_.load()) return;
    if (!engine_) return;
    const int cq = cue_.exchange(-1);
    if (cq >= 0 && cq < int(songs_.size()) && cq != engine_->currentSong()) {
        // a aberta começa (do início ou da seção marcada); a que tocava sai com fade
        engine_->playSong(cq, kSwitchFadeSeconds);
        if (focusItem_ >= 0) engine_->seekItem(focusItem_, focusPos_);
        else if (focusPos_ > 0) engine_->seek(focusPos_);
        engine_->setTranspose(songs_[size_t(cq)].master->transpose);  // tom mudado enquanto estava aberta
    } else if (engine_->isPlaying()) {
        engine_->pause();
    } else {
        engine_->play();
    }
}

void TesterApp::drawRail() {
    const float S = ui();
    const float W = 78 * S;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kRail);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0);
    ImGui::BeginChild("rail", ImVec2(W, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    dl->AddLine(ImVec2(wp.x + W - 1, wp.y), ImVec2(wp.x + W - 1, wp.y + ws.y), col(kLine));

    // marca: só a esfera (40 px, cantos transparentes), centralizada na largura da barra
    {
        const float lg = 40 * S;
        const ImVec2 lp(std::floor(wp.x + (W - lg) / 2), std::floor(wp.y + 30 * S));
        if (logoTex_) {
            dl->AddImage(ImTextureID(logoTex_), lp, lp + ImVec2(lg, lg));
        } else {  // sem a imagem: círculo azul com ondas
            dl->AddCircleFilled(lp + ImVec2(lg / 2, lg / 2), lg / 2, col(kAccentSys), 48);
            for (int i = 0; i < 4; ++i) {
                const float hh = (i == 1 || i == 2 ? 10.0f : 6.0f) * S;
                const float x = lp.x + lg / 2 - 9.5f * S + float(i) * 6 * S;
                dl->AddRectFilled(ImVec2(x, lp.y + lg / 2 - hh), ImVec2(x + 3 * S, lp.y + lg / 2 + hh), col(1, 1, 1, 0.9f), 1.5f * S);
            }
        }
    }

    struct Item { const char* label; unsigned cp; int view; };
    const Item items[] = {{"Ao vivo", kIcoMusic, 0}, {"Setlist", kIcoList, 1},   {"Biblioteca", kIcoLibrary, 6}, {"Edit VS", kIcoEdit, 7},
                          {"Pad", kIcoPad, 2},       {"Devices", kIcoDevices, 3}, {"MIDI", kIcoMidi, 4},          {"Ajuda", kIcoHelp, 5}};
    float y = wp.y + 104 * S;
    for (int k = 0; k < 8; ++k) {
        const int i = items[k].view;
        const ImVec2 a(wp.x + 7 * S, y), b(wp.x + W - 7 * S, y + 62 * S);
        ImGui::SetCursorScreenPos(a);
        char id[16];
        std::snprintf(id, sizeof id, "nav%d", i);
        if (ImGui::InvisibleButton(id, b - a)) view_ = i;
        const bool hovered = ImGui::IsItemHovered();
        const float h = anim(ImGui::GetItemID(), hovered || view_ == i);
        // item ativo: fundo arredondado em azul translúcido (estilo barra lateral do macOS)
        if (view_ == i) dl->AddRectFilled(a, b, col(kSegOn), 8 * S);
        else if (h > 0.01f) dl->AddRectFilled(a, b, col(1, 1, 1, 0.04f * h), 10 * S);
        focusRing(a + ImVec2(3 * S, 3 * S), b - ImVec2(3 * S, 3 * S), 8 * S);
        const ImVec4 fc = view_ == i ? kText : mix(kMuted, kText, h);
        icon(dl, items[k].cp, -1, ImVec2((a.x + b.x) / 2, y + 22 * S), fc);
        textCentered(dl, uiFonts().label, ImVec2((a.x + b.x) / 2, y + 46 * S), view_ == i ? kText : fc, items[k].label);
        y += 68 * S;
    }
    ImGui::EndChild();
}

void TesterApp::drawHeader() {
    const float S = ui();
    // Largura disponível: a barra se adapta (sem "a seguir", seção menor, blocos menores, duas linhas)
    // em vez de um passar por cima do outro.
    const float availW = ImGui::GetContentRegionAvail().x;
    const float timeW = std::max(textSize(uiFonts().big, "contagem").x, textSize(uiFonts().label, "compasso 128.4  \xC2\xB7  de 12:34").x);
    const float rS = 26 * S, rP = 33 * S, gap = 12 * S;  // anterior/próxima com 52 px; tocar com 66
    const float groupW = rS * 2 * 2 + rP * 2 + gap * 2;  // anterior · tocar/parar · próxima
    const float bgap = 6 * S;
    bool showNext = true, twoRow = false;
    float secW = 240 * S, blockW = 50 * S;
    auto rightWOf = [&](float b) { return 5 * b + 4 * bgap; };
    const float left0 = 130 * S + timeW + 44 * S;
    auto secArea = [&]() { return secW + (showNext ? 18 * S + 180 * S : 0) + (secW > 0 || showNext ? 16 * S : 0); };
    auto needOne = [&]() { return left0 + secArea() + 14 * S + groupW + 24 * S + rightWOf(blockW) + 20 * S; };
    auto needTop = [&]() { return left0 + secArea() + 20 * S; };
    auto needBottom = [&]() { return 34 * S + groupW + 24 * S + rightWOf(blockW) + 20 * S; };
    if (needOne() > availW) showNext = false;
    if (needOne() > availW) secW = 170 * S;
    if (needOne() > availW) secW = 120 * S;
    if (needOne() > availW) blockW = 44 * S;
    if (needOne() > availW) {
        twoRow = true;
        secW = 240 * S;
        blockW = 50 * S;
    }
    if (twoRow && needTop() > availW) secW = 150 * S;
    if (twoRow && needTop() > availW) secW = 100 * S;
    if (twoRow && needTop() > availW) secW = 0;
    if (twoRow && needBottom() > availW) blockW = 42 * S;
    const float rowH = 80 * S;
    const float H = twoRow ? rowH * 2 : rowH;
    const int cur = engine_ ? viewSong() : -1;
    const palco::Song* s = cur >= 0 && cur < int(songs_.size()) ? songs_[size_t(cur)].master.get() : nullptr;
    const bool playing = engine_ && viewPlaying();

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("hdr", ImVec2(0, H), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    // v37: barra de controle com degradê vertical sutil, linha de luz no topo e linha fina embaixo
    // v38b: sem barra de ponta a ponta; o topo vira três cartões (visor, transporte e blocos)
    const float hdrR = palco_theme::theme().rCard * S;
    dl->ChannelsSplit(2);  // o display (atrás) é desenhado depois de medir o conteúdo
    dl->ChannelsSetCurrent(1);
    const float cy = twoRow ? wp.y + rowH / 2 : wp.y + ws.y / 2;       // linha do visor (BPM, tempo, seção)
    const float cyT = twoRow ? wp.y + rowH + rowH / 2 : cy;            // linha do transporte e dos blocos
    const float rowTop2 = twoRow ? rowH : 0;
    float x = wp.x + 22 * S;

    // BPM
    char big[48], sub[96];
    std::snprintf(big, sizeof big, "%s", s ? "" : "--");
    if (s) std::snprintf(big, sizeof big, "%g", s->bpm);
    const ImVec2 bs = textSize(uiFonts().big, big);
    text(dl, uiFonts().big, ImVec2(x, cy - bs.y / 2 - 9 * S), kLcdText, big);
    std::snprintf(sub, sizeof sub, "BPM  ·  %d/4", s ? s->beatsPerBar : 4);
    text(dl, uiFonts().label, ImVec2(x + 1 * S, cy + bs.y / 2 - 8 * S), kMuted, sub);
    x += 64 * S + 22 * S;  // largura fixa: o conteúdo nunca empurra o resto
    dl->AddLine(ImVec2(x, wp.y + 22 * S), ImVec2(x, wp.y + (twoRow ? rowH : ws.y) - 22 * S), col(1, 1, 1, 0.05f));  // divisor bem discreto
    x += 22 * S;

    // Tempo
    ImVec4 tc = kLcdText;
    if (s) {
        const double pos = double(viewPos());
        double bar = (pos - double(s->gridOffset)) / s->framesPerBar();
        int beat = int(std::floor((bar - std::floor(bar)) * s->beatsPerBar)) + 1;
        if (!s->tempoMap.empty() && pos >= double(s->gridOffset)) {  // andamento que muda: pela grade de verdade
            const int64_t f = int64_t(pos);
            const int b = s->barAt(f);
            bar = double(b - 1);
            beat = int(s->beatAt(f) - s->barToBeat(b)) + 1;
        }
        if (pos < 0) {
            std::snprintf(big, sizeof big, "contagem");
            tc = kAccent;
        } else {
            std::snprintf(big, sizeof big, "%s", fmtTime(pos / s->sampleRate).c_str());
        }
        const bool endless = !s->sections.empty() && s->sections.back().lengthBars >= 9000;  // só click sem fim
        std::snprintf(sub, sizeof sub, "compasso %d.%d  ·  %s%s", pos < 0 ? 0 : bar < 0 ? 1 : int(std::floor(bar)) + 1,
                      pos < 0 ? 0 : bar < 0 ? 1 : beat, endless ? "" : "de ", endless ? "sem fim" : fmtTime(double(s->lengthFrames) / s->sampleRate).c_str());
    } else {
        std::snprintf(big, sizeof big, "0:00");
        std::snprintf(sub, sizeof sub, "sem música");
    }
    // largura reservada para o pior caso (algarismos do Segoe UI já têm a mesma largura)
    const ImVec2 ts = textSize(uiFonts().big, big);
    text(dl, uiFonts().big, ImVec2(x, cy - ts.y / 2 - 9 * S), tc, big);
    text(dl, uiFonts().label, ImVec2(x + 1 * S, cy + ts.y / 2 - 8 * S), kMuted, sub);
    x += timeW + 22 * S;
    dl->AddLine(ImVec2(x, wp.y + 22 * S), ImVec2(x, wp.y + (twoRow ? rowH : ws.y) - 22 * S), col(1, 1, 1, 0.05f));  // divisor bem discreto
    x += 22 * S;

    const float rightW = rightWOf(blockW);  // largura da área dos blocos (o Play não anda em uma mesma largura de janela)

    // Seção atual: nome, um bloco por compasso e o cartão "a seguir"
    const float leftEnd = x + secArea();  // fixo para uma largura de janela: com ou sem música, o transporte não anda
    if (s && engine_ && (secW > 0 || showNext)) {
        const int ns = int(s->sections.size());
        const int curSec = viewSection();
        int pend = viewPending();
        if (pend < 0 && pendingSec_ >= 0 && pendingSong_ == cur) pend = pendingSec_;
        const double fpb = s->framesPerBar();
        const double posF = double(viewPos());
        // Larguras FIXAS (não dependem do nome da seção nem da música): seção atual 240 px,
        // "a seguir" 180 px. Assim o transporte e os botões da direita nunca mudam de lugar.
        const float cardW = 180 * S;
        const float blocksMax = secW;
        const bool hasSec = curSec >= 0 && curSec < ns;
        const palco::Section* sec = hasSec ? &s->sections[size_t(curSec)] : nullptr;
        const ImVec4 sc = sec ? sectionColor(sec->name) : kMuted;
        const char* nm = sec ? sec->name.c_str() : (posF < 0 ? "Contagem" : "Início");
        ImFont* sf = uiFonts().section;
        const float topY = cy - 22 * S;
        const float nameH = FS(sf);
        dl->AddRectFilled(ImVec2(x, topY + nameH / 2 - 4 * S), ImVec2(x + 10 * S, topY + nameH / 2 + 6 * S), col(sc), 2.5f * S);
        // nome numa linha, com "…" se não couber (o nome inteiro fica na dica)
        const std::string nmShown = ellipsize(sf, nm, blocksMax - 18 * S);
        text(dl, sf, ImVec2(x + 18 * S, topY), kLcdText, nmShown.c_str());
        const float usedW = blocksMax;
        const float by = cy + 10 * S;
        if (sec && fpb > 0) {
            const int len = std::max(1, sec->lengthBars);
            const int barNow = int(std::floor((posF - double(s->gridOffset)) / fpb)) + 1;
            const int idx = std::clamp(barNow - sec->startBar, 0, len - 1);
            // "3 de 8" alinhado à direita, numa largura reservada para "88 de 88"
            char bt[32];
            if (len >= 9000) std::snprintf(bt, sizeof bt, "compasso %d", idx + 1);  // só click sem fim
            else std::snprintf(bt, sizeof bt, "%d de %d", idx + 1, len);
            const float btW = textSize(uiFonts().label, "88 de 88").x + 8 * S;
            text(dl, uiFonts().label, ImVec2(x + blocksMax - textSize(uiFonts().label, bt).x, by - 5 * S), kMuted, bt);
            // faixa fixa das pílulas: largura = faixa / compassos (mínimo 4 px); senão, barra contínua
            const float band = blocksMax - btW, bg = 3 * S;
            const float bw = (band + bg) / float(len) - bg;
            if (bw >= 4 * S) {
                const float pw = std::min(18 * S, bw);
                for (int k = 0; k < len; ++k) {
                    const ImVec2 a(x + float(k) * (pw + bg), by), b(a.x + pw, by + 6 * S);
                    dl->AddRectFilled(a, b, col(k <= idx ? lighten(kMuted, 0.3f) : kIdle), 2 * S);
                    if (k == idx) dl->AddRect(a - ImVec2(1.5f * S, 1.5f * S), b + ImVec2(1.5f * S, 1.5f * S), col(1, 1, 1, 0.6f), 3 * S, 0, 1.2f * S);
                }
            } else {
                const float t = float(idx + 1) / float(len);
                dl->AddRectFilled(ImVec2(x, by), ImVec2(x + band - 8 * S, by + 6 * S), col(kIdle), 3 * S);
                dl->AddRectFilled(ImVec2(x, by), ImVec2(x + (band - 8 * S) * t, by + 6 * S), col(lighten(kMuted, 0.3f)), 3 * S);
            }
        }
        if (ImGui::IsMouseHoveringRect(ImVec2(x, topY), ImVec2(x + blocksMax, by + 8 * S))) {  // dica com a seção inteira
            if (sec) ImGui::SetTooltip("%s  ·  compassos %d a %d", sec->name.c_str(), sec->startBar, sec->startBar + sec->lengthBars - 1);
            else ImGui::SetTooltip("%s", nm);
        }
        // Cartão "a seguir": tracejado com a próxima seção; com pulo agendado, verde-água com o destino.
        if (showNext) {
        const float cx0 = x + usedW + 18 * S;
        const ImVec2 ca(cx0, cy - 24 * S), cb(cx0 + cardW, cy + 24 * S);
        int next = -1;
        std::string lab = "a seguir", nextName;
        if (pend >= 0 && pend < ns) {
            next = pend;
            const char* longL[] = {"agora", "a seguir, no próximo tempo", "a seguir, no próximo compasso", "a seguir, no fim da seção"};
            const char* midL[] = {"agora", "no próximo tempo", "no próximo compasso", "no fim da seção"};
            const char* shortL[] = {"agora", "próximo tempo", "próx. compasso", "fim da seção"};
            const int q = std::clamp(quantize_, 0, 3);
            const float room = cardW - 24 * S;
            lab = textSize(uiFonts().label, longL[q]).x <= room ? longL[q] : textSize(uiFonts().label, midL[q]).x <= room ? midL[q] : shortL[q];
        } else if (viewLoop() && hasSec) {
            next = curSec;
            lab = "repete";
        } else if (!s->order.empty()) {  // arranjo: o próximo item
            const int k = viewItem() + 1;
            if (k < int(s->order.size())) next = s->order[size_t(k)];
        } else if (hasSec && curSec + 1 < ns) {
            next = curSec + 1;
        } else if (!hasSec) {  // antes da primeira seção (ou num buraco): a próxima que começa depois do cursor
            for (int i = 0; i < ns && next < 0; ++i)
                if (double(s->sectionStart(i)) > posF) next = i;
        }
        if (next >= 0) {
            nextName = s->sections[size_t(next)].name;
        } else if (cur + 1 < int(songs_.size())) {
            lab = "próxima música";
            nextName = songs_[size_t(cur + 1)].master->title;
        } else {
            nextName = "fim da setlist";
        }
        if (pend >= 0) {
            dl->AddRectFilled(ca, cb, col(kAccent, 0.08f), 10 * S);
            dl->AddRect(ca, cb, col(kAccent), 10 * S, 0, 1.5f * S);
        } else {
            dashedRect(dl, ca, cb, 10 * S, col(kDash), 1.2f * S);
        }
        dl->PushClipRect(ca + ImVec2(1, 1), cb - ImVec2(1, 1), true);
        text(dl, uiFonts().label, ImVec2(ca.x + 12 * S, ca.y + 6 * S), pend >= 0 ? kAccent : kMuted,
             ellipsize(uiFonts().label, lab, cardW - 24 * S).c_str());
        float nx = ca.x + 12 * S;
        const float ny = ca.y + 23 * S;
        if (next >= 0) {
            const ImVec4 ncol = sectionColor(nextName);
            dl->AddRectFilled(ImVec2(nx, ny + 5 * S), ImVec2(nx + 8 * S, ny + 13 * S), col(ncol), 2 * S);
            nx += 14 * S;
        }
        text(dl, uiFonts().mid, ImVec2(nx, ny), next >= 0 || cur + 1 < int(songs_.size()) ? kText : kMuted,
             ellipsize(uiFonts().mid, nextName, cb.x - 10 * S - nx).c_str());
        dl->PopClipRect();
        if (ImGui::IsMouseHoveringRect(ca, cb))
            ImGui::SetTooltip(pend >= 0 ? "Pulo agendado para %s\nClique em outra seção na linha do tempo para trocar" : "Depois desta seção: %s",
                              nextName.c_str());
        }  // showNext
    }

    // Display LCD embutido atrás de BPM, tempo, seção e "a seguir"
    {
        dl->ChannelsSetCurrent(0);
        const ImVec2 la(wp.x + 10 * S, wp.y + 8 * S), lb(leftEnd - 4 * S, wp.y + (twoRow ? rowH : ws.y) - 8 * S);
        dl->AddRectFilled(la, lb, col(kLcd), hdrR);  // visor escuro
        gradRect(dl, la, ImVec2(lb.x, la.y + 14 * S), ImVec4(0, 0, 0, 0.30f), ImVec4(0, 0, 0, 0), hdrR, ImDrawFlags_RoundCornersTop);
        const ImVec4 vb = palco_theme::theme().cardBorder;
        dl->AddRect(la, lb, vb.w > 0 ? col(vb) : col(1, 1, 1, 0.08f), hdrR, 0, 1.0f);
        dl->ChannelsSetCurrent(1);
    }
    // Transporte (centralizado quando couber): grupo segmentado anterior · tocar · próxima
    float gx = std::max(leftEnd, wp.x + (ws.x - groupW) / 2);
    if (gx + groupW + 24 * S + rightW > wp.x + ws.x - 20 * S) gx = std::max(leftEnd, wp.x + ws.x - 20 * S - rightW - 24 * S - groupW);
    if (twoRow) gx = wp.x + 34 * S;  // segunda linha: transporte à esquerda, blocos à direita
    {
        const ImVec2 ga(twoRow ? gx - 14 * S : std::max(gx - 14 * S, std::min(gx - 4 * S, leftEnd + 4 * S)), wp.y + rowTop2 + 8 * S), gb(gx + groupW + 14 * S, wp.y + ws.y - 8 * S);
        stageCard(dl, ga, gb, hdrR);  // cartão do transporte, Play grande no meio
    }
    float cx = gx + rS;
    if (roundButton("prev", ImVec2(cx, cyT), rS, kIcoPrev, IconPrev, false, kAccent, "Música anterior", false, true) && engine_) engine_->previousSong();
    cx += rS + gap + rP;
    {
        // TOCAR (v36): círculo escuro igual aos outros, com o play verde em traço; tocando, play cheio + borda verde
        const ImVec2 c(cx, cyT);
        ImGui::SetCursorScreenPos(ImVec2(c.x - rP, c.y - rP));
        const bool pressed = ImGui::InvisibleButton("play", ImVec2(rP * 2, rP * 2));
        const bool hovered = ImGui::IsItemHovered();
        const float h = anim(ImGui::GetItemID(), hovered);
        const bool cueing = playing && cue_.load() >= 0;  // outra música pronta: o Play troca para ela
        drawPlayDisc(dl, c, rP, playing && !cueing, h);  // v38: Play do tema (gradiente da logo no Premium)
        focusRing(c - ImVec2(rP, rP), c + ImVec2(rP, rP), rP);
        if (hovered) playTooltip();
        if (pressed) togglePlay();
    }
    cx += rP + gap + rS;
    if (roundButton("next", ImVec2(cx, cyT), rS, kIcoNext, IconNext, false, kAccent, "Próxima música", false, true) && engine_) engine_->nextSong();

    // Controles da música: blocos de 64×52 (raio 10, 6 px entre eles) com ícone de 24 px,
    // alinhados à direita numa linha, no meio da altura do topo. O nome e o estado ficam na dica.
    const float bw = std::floor((rightW - 4 * bgap) / 5), bh = 52 * S;  // 5 blocos: PAD, CLICK, repetir, parar no fim, fade
    float rx = wp.x + ws.x - 20 * S - rightW;
    const float by = std::floor(cyT - bh / 2);
    dl->ChannelsSetCurrent(0);
    stageCard(dl, ImVec2(rx - 10 * S, wp.y + rowTop2 + 8 * S), ImVec2(rx + rightW + 10 * S, wp.y + ws.y - 8 * S), hdrR);  // cartão dos blocos
    dl->ChannelsSetCurrent(1);
    drawSongBlocks(dl, rx, by, bw, bh, bgap);
    dl->ChannelsMerge();
    ImGui::EndChild();
}

void TesterApp::drawSongBlocks(ImDrawList* dl, float rx, float by, float bw, float bh, float bgap) {
    // Blocos PAD, CLICK, Repetir, Parar no fim e Fade (topo no layout Completo; rodapé no modo Palco)
    const float S = ui();
    const int cur = engine_ ? engine_->currentSong() : -1;
    const palco::Song* s = cur >= 0 && cur < int(songs_.size()) ? songs_[size_t(cur)].master.get() : nullptr;
    const bool playing = engine_ && engine_->isPlaying();
    // fundo do bloco: #202630 -> #191E26 com borda #2B333E; ligado, mistura a cor do controle
    auto blockBg = [&](ImVec2 p, ImVec2 q, float h, bool held, bool on, const ImVec4& ac) {
        (void)ac;
        gradRect(dl, p, q, lighten(mix(kBtn, kBtnHover, h), held ? 0.0f : 0.04f), darken(mix(kBtn, kBtnHover, h), 0.04f), 8 * S);
        dl->AddRect(p, q, col(0, 0, 0, 0.45f), 8 * S, 0, 1.0f * S);
        dl->AddLine(ImVec2(p.x + 8 * S, p.y + 1.5f * S), ImVec2(q.x - 8 * S, p.y + 1.5f * S), col(1, 1, 1, 0.06f), 1.0f);
        if (on) dl->AddRect(p, q, col(kAccent, 0.9f), 8 * S, 0, 1.5f * S);  // v38b: ligado = contorno na cor do tema
        const ImVec2 led(q.x - 9 * S, p.y + 9 * S);  // LED: acende em azul quando ligado
        if (on) dl->AddCircleFilled(led, 5 * S, col(kAccent, 0.25f), 16);
        dl->AddCircleFilled(led, 2.5f * S, on ? col(kAccent) : col(1, 1, 1, 0.12f), 12);
    };
    auto iconBtn = [&](const char* id, unsigned cp, int fb, bool on, const ImVec4& ac, const char* tip, const char* sub = nullptr) {
        const ImVec2 p(rx, by), q(rx + bw, by + bh);
        ImGui::SetCursorScreenPos(p);
        bool pressed = ImGui::InvisibleButton(id, ImVec2(bw, bh));
        const bool hovered = ImGui::IsItemHovered();
        const float h = anim(ImGui::GetItemID(), hovered);
        blockBg(p, q, h, ImGui::IsItemActive(), on, ac);
        float holdT = 0;
        const bool isPad = std::strcmp(id, "pad") == 0, isClick = std::strcmp(id, "click") == 0;
        if (isPad || isClick) {
            // segurar ~0,5 s (ou botão direito) abre a caixa de opções; o clique rápido liga/desliga
            bool& hold = isPad ? padHold_ : clickHold_;
            bool& open = isPad ? openPadKey_ : openClickPop_;
            const bool act = ImGui::IsItemActive();
            if (act) holdT = std::min(1.0f, ImGui::GetIO().MouseDownDuration[0] / 0.5f);
            if (act && !hold && holdT >= 1.0f) {
                hold = true;
                open = true;
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) open = true;
            if (pressed && hold) pressed = false;  // soltar depois de segurar não liga/desliga
            if (!act) hold = false;
            if (isPad) {
                padKeyAtX_ = p.x;
                padKeyAtY_ = stageMode() ? p.y - 6 * S : q.y + 6 * S;  // modo Palco: o bloco fica embaixo, a caixa abre para cima
            } else {
                clickAt_[0] = p.x, clickAt_[1] = p.y, clickAt_[2] = q.x, clickAt_[3] = q.y;
            }
            if (holdT > 0.25f && !hold)  // barrinha mostrando o tempo de segurar
                dl->AddRectFilled(ImVec2(p.x + 6 * S, q.y - 4 * S), ImVec2(p.x + 6 * S + (bw - 12 * S) * holdT, q.y - 2 * S), col(kAccent), 1 * S);
        }
        focusRing(p, q, 6 * S);
        const ImVec4 ic = on ? kText : mix(lighten(kMuted, 0.35f), kText, h);
        if (isPad || isClick) {
            // PAD / CLICK em texto (semibold 13 px, letras um pouco espaçadas) e o tom/BPM pequeno embaixo
            ImFont* lf = uiFonts().label;
            const char* word = isPad ? "PAD" : "CLICK";
            const float sp = (isPad ? 1.5f : 0.8f) * S;
            float tw = 0;
            for (const char* k = word; *k; ++k) tw += textSize(lf, std::string(1, *k).c_str()).x + (k[1] ? sp : 0);
            float tx = std::floor((p.x + q.x - tw) / 2);
            const float ty = p.y + (sub ? 12 * S : (bh - FS(lf)) / 2 - 1 * S);
            const ImVec4 tc = on ? kText : mix(kMuted, kText, h);
            for (const char* k = word; *k; ++k) {
                const std::string ch(1, *k);
                text(dl, lf, ImVec2(tx, ty), tc, ch.c_str());
                tx += textSize(lf, ch.c_str()).x + sp;
            }
            if (sub) textCentered(dl, uiFonts().tinyBold ? uiFonts().tinyBold : lf, ImVec2((p.x + q.x) / 2, q.y - 12 * S), on ? lighten(kMuted, 0.3f) : kMuted, sub);
        } else if (cp == 0) {
            drawOutlineIcon(dl, fb, (p + q) * 0.5f, 10 * S, col(ic), 2 * S);
        } else {
            icon(dl, cp, fb, (p + q) * 0.5f, ic, false, false, true);
        }
        if (hovered) ImGui::SetTooltip("%s", tip);
        rx += bw + bgap;
        return pressed;
    };
    const bool pad = engine_ && engine_->isPadEnabled();
    char tip[128];
    const int padK = engine_ ? engine_->padKeyNow() : (s && s->key >= 0 ? ((s->key + s->transpose) % 12 + 12) % 12 : 0);
    const bool padManual = s && s->padKey >= 0;
    std::snprintf(tip, sizeof tip, "Pad em %s%s: %s\nSegure (ou botão direito) para escolher o tom", kKeys[padK],
                  padManual ? " (escolhido à mão)" : "", pad ? "ligado" : "desligado");
    const char* padKeyName = s ? kKeys[padK] : "Pad";
    if (iconBtn("pad", 0, IconWave, pad, kAccent, tip, padKeyName) && engine_) engine_->setPadEnabled(!pad);
    // Popup de tom do pad: "Seguir a música" + grade 4×3 com os 12 tons
    if (openPadKey_) {
        openPadKey_ = false;
        ImGui::OpenPopup("padkey");
    }
    ImGui::SetNextWindowPos(ImVec2(padKeyAtX_, padKeyAtY_), ImGuiCond_Always, ImVec2(0, stageMode() ? 1.0f : 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * S, 10 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kBtn);
    if (ImGui::BeginPopup("padkey") && s && cur >= 0 && cur < int(songs_.size())) {
        Entry& pe = songs_[size_t(cur)];
        ImDrawList* pl = ImGui::GetWindowDrawList();
        const float kw = 56 * S, kh = 44 * S, kg = 6 * S;
        const float gridW = 4 * kw + 3 * kg;
        const int songK = s->key >= 0 ? ((s->key + s->transpose) % 12 + 12) % 12 : -1;
        auto apply = [&](int k) {
            pe.master->padKey = k;
            if (engine_) engine_->setPadKey(k);
            std::string err;
            if (!savePadKey(pe, err)) message_ = "Não consegui gravar o tom do pad: " + err;
            ImGui::CloseCurrentPopup();
        };
        // Seguir a música
        {
            const ImVec2 a = ImGui::GetCursorScreenPos(), b = a + ImVec2(gridW, 36 * S);
            const bool follow = pe.master->padKey < 0;
            if (ImGui::InvisibleButton("follow", b - a)) apply(-1);
            const float hv = anim(ImGui::GetItemID(), ImGui::IsItemHovered());
            pl->AddRectFilled(a, b, col(follow ? mix(kBtnHover, kAccent, 0.14f) : mix(lighten(kBtn, 0.04f), kBtnHover, hv)), 6 * S);
            if (follow) pl->AddRect(a + ImVec2(1, 1), b - ImVec2(1, 1), col(kAccent), 5 * S, 0, 2 * S);
            char lab[64];
            std::snprintf(lab, sizeof lab, "Seguir a música%s%s", songK >= 0 ? "  ·  " : "", songK >= 0 ? kKeys[songK] : "");
            textCentered(pl, uiFonts().mid, (a + b) * 0.5f - ImVec2(0, 1 * S), follow ? kAccent : kText, lab);
            focusRing(a, b, 6 * S);
        }
        ImGui::Dummy(ImVec2(0, 2 * S));
        static const char* sharp[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        static const char* flat[12] = {"", "Db", "", "Eb", "", "", "Gb", "", "Ab", "", "Bb", ""};
        const ImVec2 g0 = ImGui::GetCursorScreenPos();
        for (int k = 0; k < 12; ++k) {
            const ImVec2 a(g0.x + float(k % 4) * (kw + kg), g0.y + float(k / 4) * (kh + kg)), b = a + ImVec2(kw, kh);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(k);
            if (ImGui::InvisibleButton("k", ImVec2(kw, kh))) apply(k);
            const float hv = anim(ImGui::GetItemID(), ImGui::IsItemHovered());
            const bool isCur = k == padK;
            pl->AddRectFilled(a, b, col(isCur ? mix(kBtnHover, kAccent, 0.16f) : mix(lighten(kBtn, 0.04f), kBtnHover, hv)), 6 * S);
            if (isCur) pl->AddRect(a + ImVec2(1, 1), b - ImVec2(1, 1), col(kAccent), 5 * S, 0, 2 * S);
            const ImVec4 tc = isCur ? kAccent : kText;
            if (flat[k][0]) {
                textCentered(pl, uiFonts().title, ImVec2((a.x + b.x) / 2, a.y + 16 * S), tc, sharp[k]);
                textCentered(pl, uiFonts().tinyBold ? uiFonts().tinyBold : uiFonts().label, ImVec2((a.x + b.x) / 2, b.y - 10 * S),
                             isCur ? alpha(kAccent, 0.8f) : kMuted, flat[k]);
            } else {
                textCentered(pl, uiFonts().title, (a + b) * 0.5f - ImVec2(0, 1 * S), tc, sharp[k]);
            }
            if (k == songK) pl->AddCircleFilled(ImVec2(b.x - 8 * S, a.y + 8 * S), 3 * S, col(isCur ? kAccent : lighten(kMuted, 0.4f)), 12);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Pad em %s%s", sharp[k], k == songK ? " (tom da música)" : "");
            focusRing(a, b, 6 * S);
            ImGui::PopID();
        }
        ImGui::SetCursorScreenPos(ImVec2(g0.x, g0.y + 3 * (kh + kg) - kg));
        ImGui::Dummy(ImVec2(gridW, 0));
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    // CLICK livre (metrônomo): toque liga/desliga; segurar (ou botão direito) abre o andamento
    {
        const bool fc = engine_ && engine_->isFreeClickOn();
        // música atual só de click: o bloco mostra e edita o BPM dela
        Entry* ce = cur >= 0 && cur < int(songs_.size()) && songs_[size_t(cur)].isClick ? &songs_[size_t(cur)] : nullptr;
        char bpmTxt[16];
        std::snprintf(bpmTxt, sizeof bpmTxt, "%g", std::round((ce ? ce->master->bpm : freeBpm_) * 10) / 10);
        if (ce) {
            std::snprintf(tip, sizeof tip, "%s: %s BPM\nToque ou segure para editar o click desta música", ce->clickName.c_str(), bpmTxt);
            const bool open0 = openClickPop_;
            if (iconBtn("click", 0, IconWave, playing, kAccent, tip, bpmTxt) || (openClickPop_ && !open0)) {
                openClickPop_ = false;
                requestClickProject(cur, clickAt_[0], clickAt_[1], clickAt_[2], clickAt_[3]);
            }
        } else {
        std::snprintf(tip, sizeof tip, "Click livre %s BPM %s: %s\nSegure (ou botão direito) para escolher o tempo", bpmTxt, kMeterNames[freeMeter_],
                      fc ? "ligado" : "desligado");
        const bool warn = ImGui::GetTime() - clickWarnAt_ < 2.5;
        if (iconBtn("click", 0, IconWave, fc, kAccent, warn ? "Pare a música para usar o click livre" : tip, bpmTxt) && engine_) {
            if (fc) applyFreeClick(false);
            else if (playing) clickWarnAt_ = ImGui::GetTime();
            else applyFreeClick(true);
        }
        if (warn && !ImGui::IsPopupOpen("clickpop"))
            ImGui::SetTooltip("Pare a música para usar o click livre");
        }
        drawClickPopup();
    }
    const bool loop = engine_ && engine_->isLoopEnabled();
    std::snprintf(tip, sizeof tip, "Repetir seção: %s", loop ? "ligado" : "desligado");
    if (iconBtn("loop", kIcoRepeat, IconLoop, loop, kAccent, tip) && engine_) engine_->setLoopSection(!loop);
    const bool stopEnd = engine_ && engine_->isStopAtSectionEnd();
    if (iconBtn("stopend", 0, IconStopEnd, stopEnd, kAccent,
                stopEnd ? "Parar no fim da seção: ligado (clique para cancelar)" : "Parar no fim da seção: desligado") &&
        engine_)
        engine_->setStopAtSectionEnd(!stopEnd);

    // Fade: um botão só. Música cheia: ícone de fade out (4 s). Música sem som: fade in (6 s),
    // com o botão âmbar cheio. Durante o fade pisca e o ícone enche conforme o volume.
    {
        const int fade = engine_ ? engine_->fadeState() : 0;
        const float level = engine_ ? engine_->fadeLevel() : 1.0f;
        const bool goingIn = fade > 0 || (fade == 0 && level < 0.5f);  // próximo clique/estado: fade in
        const bool silent = fade == 0 && level < 0.5f;
        const ImVec2 p(rx, by), q(rx + bw, by + bh);
        ImGui::SetCursorScreenPos(p);
        const bool pressed = ImGui::InvisibleButton("fade", ImVec2(bw, bh));
        const bool hovered = ImGui::IsItemHovered();
        const float h = anim(ImGui::GetItemID(), hovered);
        const float blink = fade != 0 ? 0.75f + 0.25f * std::sin(float(ImGui::GetTime()) * 2.0f * 3.14159265f * 2.0f) : 1.0f;
        if (silent) {
            blockBg(p, q, h, ImGui::IsItemActive(), true, kAccent);
        } else {
            blockBg(p, q, h, ImGui::IsItemActive(), fade != 0, kAccent);
        }
        focusRing(p, q, 6 * S);
        // triângulo de 24 px: fade out = canto alto à esquerda descendo até a direita; fade in = espelhado
        const float hw = 13 * S, hh = 11 * S;
        const ImVec2 ctr = (p + q) * 0.5f;
        const ImVec2 bl(ctr.x - hw, ctr.y + hh), br(ctr.x + hw, ctr.y + hh);
        const ImVec2 top = goingIn ? ImVec2(ctr.x + hw, ctr.y - hh) : ImVec2(ctr.x - hw, ctr.y - hh);
        const ImVec4 ink = alpha(silent || fade != 0 ? kAccent : mix(lighten(kMuted, 0.35f), kText, h), blink);
        if (fade != 0) {  // enche de baixo para cima conforme o volume da música
            const float fillY = bl.y - level * (bl.y - top.y);
            dl->PushClipRect(ImVec2(p.x, fillY), q, true);
            dl->AddTriangleFilled(top, bl, br, col(ink, 0.55f * blink));
            dl->PopClipRect();
        }
        if (silent) dl->AddTriangleFilled(top, bl, br, col(ink));
        else dl->AddTriangle(top, bl, br, col(ink), 2.0f * S);
        // clicar durante o fade inverte o sentido a partir do volume atual
        const bool clickIn = fade < 0 || silent;
        if (hovered)
            ImGui::SetTooltip("%s%s", fade > 0 ? "Fade in em andamento. " : fade < 0 ? "Fade out em andamento. " : "",
                              clickIn ? "Fade in (6 s): volta a música" : "Fade out (4 s): tira a música; click e guia continuam");
        if (pressed && engine_) {
            if (clickIn) engine_->fadeIn(6.0);
            else engine_->fadeOut(4.0);
        }
    }
}

void TesterApp::drawFooter() {
    const float S = ui();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos() + ImVec2(4 * S, 6 * S);
    const float h = ImGui::GetTextLineHeight();
    const ImVec4 dot = deviceLost_ ? kAmber : deviceOpen_ ? kGreen : kRed;
    dl->AddCircleFilled(ImVec2(p.x + 4 * S, p.y + h / 2), 6 * S, col(dot, 0.18f));
    dl->AddCircleFilled(ImVec2(p.x + 4 * S, p.y + h / 2), 3.5f * S, col(dot));
    ImGui::SetCursorScreenPos(ImVec2(p.x + 16 * S, p.y));
    ImGui::PushFont(F(uiFonts().label));
    const float right = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x;
    const float techW = textSize(uiFonts().label, "técnico").x + 30 * S;
    ImGui::PushClipRect(ImVec2(p.x, p.y - 4 * S), ImVec2(right - techW - 12 * S, p.y + h + 4 * S), true);
    if (deviceOpen_) {
        ImGui::TextColored(kMuted, "%s", footerStatus_.c_str());
        if (!dual() && devChannels_ < outputs_) {
            ImGui::SameLine(0, 18 * S);
            ImGui::TextColored(kAmber, "%s", channelWarning().c_str());
        }
        if (!audioNote_.empty()) {
            ImGui::SameLine(0, 18 * S);
            ImGui::TextColored(kAmber, "%s", audioNote_.c_str());
        }
    } else {
        ImGui::TextColored(kRed, "Sem saída de áudio: veja Saídas.  %s", audioStatus_.c_str());
    }
    if (deviceLost_) {
        ImGui::SameLine(0, 24 * S);
        ImGui::TextColored(kAmber, "%s desconectada: reconecte o cabo (o Palco não troca de saída sozinho)",
                           activeProfile_ >= 0 ? profiles_[size_t(activeProfile_)].name.c_str() : "Placa");
    }
    if (monoWindows_ && split_ && !exclusiveActive_ && !asioActive_) {
        ImGui::SameLine(0, 24 * S);
        ImGui::TextColored(kRed, "\"Áudio mono\" do Windows ligado: o estéreo dividido não funciona (veja Saídas)");
    }
    if (onlyCue_) {
        ImGui::SameLine(0, 24 * S);
        ImGui::TextColored(kAmber, "Teste: banda e pad em silêncio");
    }
    if (!loads_.empty()) {
        ImGui::SameLine(0, 24 * S);
        ImGui::TextColored(kBlue, "carregando %d música(s)…", int(loads_.size()));
    }
    if (updateAvailable()) {
        ImGui::SameLine(0, 24 * S);
        std::string v;
        { std::lock_guard<std::mutex> lk(upd_->m); v = upd_->info.version; }
        ImGui::TextColored(kBlue, "Versão %s disponível (esta é a %s): Atualizar", v.c_str(), updater::currentVersion().c_str());
        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("Há uma versão nova do Palco. Clique para ver e atualizar (suas músicas e setlists não mudam).");
        }
        if (ImGui::IsItemClicked()) openUpdate_ = true;
    }
    if (!message_.empty()) {
        ImGui::SameLine(0, 24 * S);
        const std::string first = message_.substr(0, message_.find('\n'));
        ImGui::TextColored(kAmber, "%s", first.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", message_.c_str());
    }
    ImGui::PopClipRect();

    // Botão "técnico" à direita: os números de diagnóstico ficam no popup (âmbar se houve atraso de buffer).
    {
        const int late = lateCallbacks_.load(std::memory_order_relaxed);
        const ImVec2 bp(right - techW, p.y - 3 * S), bs(techW, h + 6 * S);
        ImGui::SetCursorScreenPos(bp);
        if (ImGui::InvisibleButton("tech", bs)) ImGui::OpenPopup("techpop");
        const bool hv = ImGui::IsItemHovered();
        const float a = anim(ImGui::GetItemID(), hv);
        const ImVec4 tc = late > 0 ? kAmber : mix(kMuted, kText, a);
        dl->AddRectFilled(bp, bp + bs, col(late > 0 ? alpha(kAmber, 0.12f + 0.06f * a) : mix(kSurf2, kSurf, a)), bs.y / 2);
        dl->AddCircleFilled(ImVec2(bp.x + 11 * S, bp.y + bs.y / 2), 3 * S, col(late > 0 ? kAmber : kMuted));
        text(dl, uiFonts().label, ImVec2(bp.x + 19 * S, bp.y + (bs.y - FS(uiFonts().label)) / 2 - 1 * S), tc, "técnico");
        focusRing(bp, bp + bs, bs.y / 2);
        if (hv) ImGui::SetTooltip(late > 0 ? "Dados técnicos do áudio (houve %d atraso(s) de buffer)" : "Dados técnicos do áudio", late);
        ImGui::SetNextWindowPos(ImVec2(right, bp.y - 6 * S), ImGuiCond_Always, ImVec2(1, 1));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 10 * S);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * S, 12 * S));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
        ImGui::PushStyleColor(ImGuiCol_Border, kFieldLine);
        if (ImGui::BeginPopup("techpop")) {
            static double t0 = ImGui::GetTime();
            static int64_t f0 = totalFrames_.load();
            const double el = ImGui::GetTime() - t0;
            ImGui::PushFont(F(uiFonts().mid));
            ImGui::TextUnformatted("Dados técnicos do áudio");
            ImGui::PopFont();
            ImGui::TextColored(kMuted, "%s", audioStatus_.c_str());
            ImGui::Dummy(ImVec2(0, 4 * S));
            ImGui::TextColored(late > 0 ? kAmber : kText, "Atrasos de buffer: %d", late);
            ImGui::TextColored(kMuted, "Vezes em que o áudio demorou mais que 2 buffers (risco de estalo).\nSe crescer tocando, aumente o buffer em Saídas.");
            ImGui::Text("Maior intervalo entre buffers: %.1f ms", double(maxGapNs_.load(std::memory_order_relaxed)) / 1e6);
            ImGui::Text("Frames por chamada: %d", cbFrames_.load(std::memory_order_relaxed));
            ImGui::Text("Frames por segundo: %.0f", el > 0.5 ? double(totalFrames_.load() - f0) / el : 0.0);
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
    }
    ImGui::PopFont();
}

// ---------- Ao vivo ----------

void TesterApp::drawLive() {
    const float S = ui();
    struct ClearChildBg {  // v38b: áreas são cartões do tema (o fundo, e o brilho do Aurora, aparece entre eles)
        ClearChildBg() { ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0)); }
        ~ClearChildBg() { ImGui::PopStyleColor(); }
    } clearChildBg;
    drawSongStrip();
    const int cur = engine_ ? viewSong() : -1;
    if (cur < 0 || cur >= int(songs_.size())) {
        ImGui::Dummy(ImVec2(0, 30 * S));
        ImGui::TextColored(kMuted, "Nenhuma música na setlist.");
        if (button("Montar a setlist", BtnPrimary)) view_ = 1;
        return;
    }
    Entry& e = songs_[size_t(cur)];
    ImGui::BeginChild("timeline", ImVec2(0, 186 * S), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    stageCard(ImGui::GetWindowDrawList(), ImGui::GetWindowPos(), ImGui::GetWindowPos() + ImGui::GetWindowSize() - ImVec2(1, 1), palco_theme::theme().rCard * S);
    drawTimeline(e);
    ImGui::EndChild();
    if (editingThis(e)) drawArrangementEditor(e);  // editor de arranjo no lugar do mixer
    else drawMixer(e);
}

namespace {
void drawMetronome(ImDrawList* dl, ImVec2 c, float s, ImU32 color, float th);  // (definido mais abaixo)
}  // namespace

void TesterApp::drawSongStrip() {
    const float S = ui();
    const float cardW = 232 * S, cardH = 64 * S, conW = 40 * S;
    const float headH = FS(uiFonts().label) + 10 * S;
    const float contentW = float(songs_.size()) * (cardW + conW) + float(loads_.size() + missing_.size()) * (cardW + 16 * S) + 120 * S;
    const bool overflow = contentW > ImGui::GetContentRegionAvail().x - 2 * ImGui::GetStyle().WindowPadding.x;
    const float stripH = cardH + headH + 2 * ImGui::GetStyle().WindowPadding.y + 2 * S +
                         (overflow ? ImGui::GetStyle().ScrollbarSize + 4 * S : 0);
    ImGui::BeginChild("strip", ImVec2(0, stripH), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_HorizontalScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    stageCard(dl, ImGui::GetWindowPos(), ImGui::GetWindowPos() + ImGui::GetWindowSize() - ImVec2(1, 1), palco_theme::theme().rCard * S);
    const int cur = engine_ ? engine_->currentSong() : -1;
    const bool playing = engine_ && engine_->isPlaying();

    char head[64];
    std::snprintf(head, sizeof head, "Setlist  ·  %d música%s", int(songs_.size()), songs_.size() == 1 ? "" : "s");
    const ImVec2 headP = ImGui::GetCursorScreenPos();
    caps(head);
    {  // v38: voltar ao modo Palco (Tab) e Aparência, à direita do título
        const ImVec2 back = ImGui::GetCursorScreenPos();
        const float bwP = 150 * S, bwA = 104 * S, bhh = 22 * S;
        const float rx = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - bwP - bwA - 6 * S;
        if (chipButton("tostage", ImVec2(rx, headP.y - 3 * S), ImVec2(bwP, bhh), "Modo palco  \xC2\xB7  Tab", false, kAccent,
                       "Volta para a tela Ao vivo grande (para ler de longe)"))
            setLiveLayout(0);
        if (chipButton("toapar", ImVec2(rx + bwP + 6 * S, headP.y - 3 * S), ImVec2(bwA, bhh), "Aparência", false, kAccent, "Tema e layout da tela Ao vivo"))
            openAppearance_ = true;
        ImGui::SetCursorScreenPos(back);
    }

    for (int i = 0; i < int(songs_.size()); ++i) {
        const Entry& e = songs_[size_t(i)];
        const palco::Song& s = *e.master;
        ImGui::PushID(i);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("card", ImVec2(cardW, cardH))) {
            selected_ = i;
            selectSong(i);  // um clique: escolhe a música (tocando outra, ela fica pronta até o Play)
        }
        const bool hovered = ImGui::IsItemHovered();
        const bool cardFocus = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
        if (cardFocus && ImGui::IsKeyPressed(ImGuiKey_Enter, false)) selectSong(i);
        const float h = anim(ImGui::GetItemID(), hovered);
        if (e.isClick) {  // só click: clique duplo edita; botão direito abre o menu
            if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) requestClickProject(i, p.x, p.y, p.x + cardW, p.y + cardH);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                clickMenuIdx_ = i;
                openClickMenu_ = true;
            }
            if (hovered) ImGui::SetTooltip("%s (só click)\nClique: escolher  ·  clique duplo: editar  ·  botão direito: editar, duplicar, excluir", s.title.c_str());
        } else {
            if (hovered) ImGui::SetTooltip("%s\nClique: abrir esta música (a que toca continua; Play troca com fade)", s.title.c_str());
        }
        const ImVec2 q = p;
        const ImVec2 qb = q + ImVec2(cardW, cardH);
        const ImVec4 c = songColor(s.title);
        const bool done = cur >= 0 && i < cur;  // já tocada: apagada
        const float dim = done ? 0.45f : 1.0f;

        // cartão chapado (#1B2129, hover #222A33), sem borda; a atual com contorno verde-água
        // v37: atual/selecionada = fundo um pouco mais claro; tocando = barra verde de 3 px à esquerda
        const int foc = viewSong();
        const bool lit = i == foc || i == selected_;
        const float cr = palco_theme::theme().rSmall * S;
        const ImVec4 cbg = i == foc ? mix(kBtn, kAccent, 0.16f) : lit ? kBtnHover : kBtn;  // v38b: a da tela tingida com a cor do tema
        dl->AddRectFilled(q, qb, col(mix(cbg, lighten(kBtnHover, 0.04f), h * 0.6f)), cr);
        if (i == foc) dl->AddRect(q, qb, col(kAccent, 0.85f), cr, 0, 1.5f * S);
        if (i == cur && foc != cur && playing)  // a que toca, com outra aberta na tela: borda piscando suave (~1 s)
            dl->AddRect(q, qb, col(kGreen, 0.3f + 0.6f * (0.5f + 0.5f * std::sin(float(ImGui::GetTime()) * 6.2832f))), cr, 0, 2.0f * S);
        // "capa": quadradinho com degradê gerado pelo nome e as iniciais
        const float cs = cardH - 16 * S;
        const ImVec2 ca(q.x + 8 * S, q.y + 8 * S), cb(ca.x + cs, ca.y + cs);
        (void)c;
        dl->AddLine(ImVec2(cb.x + 4 * S, ca.y + 4 * S), ImVec2(cb.x + 4 * S, cb.y - 4 * S), col(kLine), 1.0f);
        if (e.isClick) {
            drawMetronome(dl, (ca + cb) * 0.5f, cs * 0.4f, col(kMuted, dim), 1.6f * S);
        } else {
            const std::string ini = std::to_string(i + 1);  // número da música na setlist
            textCentered(dl, uiFonts().num28 ? uiFonts().num28 : uiFonts().title, (ca + cb) * 0.5f, i == foc ? kAccent : alpha(kMuted, dim), ini.c_str());
        }

        // título numa linha e uma linha de chips, à direita da capa
        char tag[64];
        const float tx = cb.x + 10 * S, tw = qb.x - tx - 8 * S;
        textWrapCentered(dl, uiFonts().title, tx, tw, q.y + 7 * S, ImVec4(1, 1, 1, dim), s.title, 1, false);
        float cx = tx, w = 0;
        const float chy = qb.y - 28 * S;
        const ImVec4 chipBg(kLine), chipFg(kMuted.x, kMuted.y, kMuted.z, dim);
        std::snprintf(tag, sizeof tag, "%s", s.key >= 0 ? kKeys[s.key] : e.isClick ? "—" : "?");
        chip(dl, ImVec2(cx, chy), tag, chipBg, lighten(chipFg, 0.3f), &w);
        cx += w + 4 * S;
        std::snprintf(tag, sizeof tag, "%g BPM", s.bpm);
        chip(dl, ImVec2(cx, chy), tag, chipBg, lighten(chipFg, 0.3f), &w);
        cx += w + 4 * S;
        if (e.isClick && i != cur)
            chip(dl, ImVec2(cx, chy), e.clickBars > 0 ? "só click" : "só click · sem fim", chipBg, lighten(chipFg, 0.3f), &w);
        else if (e.temp)  // aberta da Biblioteca só para ouvir/editar
            chip(dl, ImVec2(cx, chy), "fora da setlist", alpha(kAmber, 0.16f), kAmber, &w);
        else if (i == cur)  // música atual: "tocando" (verde-água) ou "pronta" no lugar da duração
            chip(dl, ImVec2(cx, chy), playing ? "tocando" : "pronta", ImVec4(0, 0, 0, 0), kGreen, &w);
        else
            chip(dl, ImVec2(cx, chy), fmtTime(double(s.lengthFrames) / s.sampleRate).c_str(), chipBg, chipFg, &w);

        if (i == cur && s.lengthFrames > 0) {
            const float t = float(std::clamp(double(std::max<int64_t>(0, engine_->positionFrames())) / double(s.lengthFrames), 0.0, 1.0));
            dl->AddRectFilled(ImVec2(q.x + 8 * S, qb.y - 5 * S), ImVec2(qb.x - 8 * S, qb.y - 2 * S), col(0, 0, 0, 0.35f), 1.5f * S);
            if (t > 0) hGrad(dl, ImVec2(q.x + 8 * S, qb.y - 5 * S), ImVec2(q.x + 8 * S + std::max(3 * S, (cardW - 16 * S) * t), qb.y - 2 * S),
                             palco_theme::theme().wave0, palco_theme::theme().wave1, 1.5f * S);
        }
        if (cardFocus) dl->AddRect(q - ImVec2(3 * S, 3 * S), qb + ImVec2(3 * S, 3 * S), col(kAccent), 11 * S, 0, 2 * S);
        // conector com a transição para a próxima
        ImGui::SameLine(0, 0);
        if (i + 1 < int(songs_.size())) {
            const ImVec2 cp = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("trans", ImVec2(conW, cardH));
            const bool th = ImGui::IsItemHovered();
            const ImVec2 cc(cp.x + conW / 2, cp.y + cardH / 2);
            dl->AddLine(ImVec2(cp.x + 4 * S, cc.y), ImVec2(cp.x + conW - 4 * S, cc.y), col(kLine), 2 * S);
            dl->AddCircleFilled(cc, 13 * S, col(th ? kSurf : kPanel), 32);
            dl->AddCircle(cc, 13 * S, col(kLine), 32, 1.5f);
            const Transition& t = e.transition;
            const ImVec4 tcol = t.mode == TransitionMode::Stop ? kMuted : kAccent;
            if (t.mode == TransitionMode::Crossfade) {
                dl->AddCircle(cc - ImVec2(3 * S, 0), 5 * S, col(tcol), 16, 1.5f);
                dl->AddCircle(cc + ImVec2(3 * S, 0), 5 * S, col(tcol), 16, 1.5f);
            } else if (t.mode == TransitionMode::AutoAdvance) {
                drawShapeIcon(dl, IconPlay, cc + ImVec2(1 * S, 0), 5 * S, col(tcol));
            } else {
                dl->AddRectFilled(cc - ImVec2(4 * S, 4 * S), cc + ImVec2(4 * S, 4 * S), col(tcol), 1.5f * S);
            }
            if (th) {
                if (t.mode == TransitionMode::Crossfade) ImGui::SetTooltip("Mistura com a próxima (%g s)", t.crossfadeSeconds);
                else if (t.mode == TransitionMode::AutoAdvance) ImGui::SetTooltip("Segue sozinho, contagem de %g s", t.gapSeconds);
                else ImGui::SetTooltip("Para no fim desta música");
            }
            ImGui::SameLine(0, 0);
        } else {
            ImGui::Dummy(ImVec2(16 * S, cardH));
            ImGui::SameLine(0, 0);
        }
        ImGui::PopID();
    }
    // músicas carregando
    for (size_t k = 0; k < loads_.size(); ++k) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(cardW, cardH));
        dl->AddRectFilled(p, p + ImVec2(cardW, cardH), col(kBtn), 8 * S);
        const ImVec2 sc(p.x + 30 * S, p.y + cardH / 2);
        const float a0 = float(ImGui::GetTime()) * 5.0f;
        dl->PathArcTo(sc, 11 * S, a0, a0 + 4.2f, 24);
        dl->PathStroke(col(kAccent), 0, 2.5f * S);
        const auto u = fs::u8path(loads_[k].source).filename().u8string();
        std::string name = loads_[k].source == "demo" ? "demo" : std::string(u.begin(), u.end());
        if (std::string cn; loads_[k].source.rfind("click|", 0) == 0) {
            int m, b;
            bool cnt;
            if (parseClickSource(loads_[k].source, cn, m, b, cnt)) name = cn;
        }
        text(dl, uiFonts().label, ImVec2(p.x + 52 * S, sc.y - 18 * S), kMuted, "preparando…");
        dl->PushClipRect(p, p + ImVec2(cardW - 10 * S, cardH), true);
        text(dl, uiFonts().title, ImVec2(p.x + 52 * S, sc.y - 2 * S), kText, name.c_str());
        dl->PopClipRect();
        ImGui::SameLine(0, 16 * S);
    }
    // indisponíveis (biblioteca/SSD fora): ficam na setlist e voltam sozinhas
    for (size_t k = 0; k < missing_.size(); ++k) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::PushID(int(k) + 100000);
        ImGui::InvisibleButton("miss", ImVec2(cardW, cardH));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Indisponível: %s\nA biblioteca (%s) não está acessível. Conecte o disco ou escolha a pasta na Biblioteca.",
                              missing_[k].stored.c_str(), libraryRoot().c_str());
        ImGui::PopID();
        dl->AddRectFilled(p, p + ImVec2(cardW, cardH), col(kBtn, 0.6f), 8 * S);
        dl->AddRect(p, p + ImVec2(cardW, cardH), col(kAmber, 0.35f), 8 * S, 0, 1.2f * S);
        std::string name = missing_[k].stored;
        if (name.rfind("lib:", 0) == 0) name = name.substr(4);
        if (const size_t sl = name.find_last_of("/\\"); sl != std::string::npos) name = name.substr(sl + 1);
        text(dl, uiFonts().label, ImVec2(p.x + 14 * S, p.y + 12 * S), kAmber, "indisponível");
        text(dl, uiFonts().title, ImVec2(p.x + 14 * S, p.y + 30 * S), kMuted, ellipsize(uiFonts().title, toNfc(name), cardW - 28 * S).c_str());
        ImGui::SameLine(0, 16 * S);
    }
    // adicionar
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 sz(120 * S, cardH);
        const bool pressed = ImGui::InvisibleButton("add", sz);
        const bool hovered = ImGui::IsItemHovered();
        const float h = anim(ImGui::GetItemID(), hovered);
        dl->AddRectFilled(p, p + sz, col(mix(kBtn, kBtnHover, h)), 8 * S);
        const ImVec2 c(p.x + sz.x / 2, p.y + sz.y / 2 - 10 * S);
        dl->AddRect(p, p + sz, col(kLine), 8 * S, 0, 1.0f * S);
        icon(dl, kIcoAdd, IconPlus, c, mix(kMuted, kText, h));
        if (!uiFonts().icon) textCentered(dl, uiFonts().title, c, kText, "+");
        textCentered(dl, uiFonts().label, ImVec2(c.x, c.y + 32 * S), mix(kMuted, kText, h), "Adicionar");
        focusRing(p, p + sz, 8 * S);
        if (pressed || (openPickerAtStart_ && loads_.empty())) {
            openPickerAtStart_ = false;
            libScanAt_ = -100;
            ImGui::OpenPopup("libpicker");
        }
        if (hovered) ImGui::SetTooltip("Adicionar música da biblioteca");
        drawLibraryPicker(p.x, p.y, p.x + sz.x, p.y + sz.y);
    }
    ImGui::EndChild();
}

// v37: bloco da trilha de arranjo (retângulo arredondado cinza, filete de 2 px na cor da seção e o nome).
static void laneBlock(ImDrawList* dl, ImVec2 a, ImVec2 b, const ImVec4& c, const std::string& name, const std::string& code, bool on, bool sched,
                      bool done) {
    const float S = ui();
    const float pulse = 0.5f + 0.5f * std::sin(float(ImGui::GetTime()) * 9.0f);
    const palco_theme::Tokens& T = palco_theme::theme();
    ImVec4 bg = on ? c : mix(cardFlat(), c, T.secDim);  // v38b: blocos na cor da seção (a atual cheia)
    if (sched) bg = mix(bg, kAccent, 0.25f);
    dl->AddRectFilled(a, b, col(bg, done ? 0.6f : 1.0f), 4 * S);
    if (sched) dl->AddRect(a - ImVec2(1 * S, 1 * S), b + ImVec2(1 * S, 1 * S), col(kAccent, 0.4f + 0.6f * pulse), 5 * S, 0, 1.5f * S);
    else if (on) dl->AddRect(a - ImVec2(1 * S, 1 * S), b + ImVec2(1 * S, 1 * S), col(1, 1, 1, 0.85f), 5 * S, 0, 1.5f * S);
    ImFont* f = uiFonts().label;
    const float room = b.x - a.x - 10 * S;
    const char* t = textSize(f, name.c_str()).x <= room ? name.c_str() : textSize(f, code.c_str()).x <= room ? code.c_str() : nullptr;
    if (t) text(dl, f, ImVec2(a.x + 5 * S, (a.y + b.y) / 2 - textSize(f, t).y / 2 + 0.5f * S), on ? (T.secDarkText ? kDarkText : ImVec4(1, 1, 1, 1)) : sched ? kText : done ? kMuted : lighten(kMuted, 0.35f), t);
}

void TesterApp::drawTimeline(Entry& e) {
    if (e.isClick) {  // música só de click: linha de compassos no lugar da onda
        drawClickTimeline(e);
        return;
    }
    const float S = ui();
    const palco::Song& s = *e.master;
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Cabeçalho: título, chips e "ao pular de seção"
    ImGui::PushFont(F(uiFonts().title));
    ImGui::TextUnformatted(s.title.c_str());
    ImGui::PopFont();
    char tag[64];
    ImGui::SameLine(0, 14 * S);
    {
        // Tom: − / + em semitons (tom original -> tom tocado). Clique duplo volta ao original.
        const int t = e.master->transpose;
        const int k0 = s.key >= 0 ? s.key : -1;
        if (k0 >= 0 && t != 0)
            std::snprintf(tag, sizeof tag, "%s \xE2\x86\x92 %s  \xC2\xB7  %+d", kKeys[k0], kKeys[((k0 + t) % 12 + 12) % 12], t);
        else if (k0 >= 0)
            std::snprintf(tag, sizeof tag, "Tom %s", kKeys[k0]);
        else
            std::snprintf(tag, sizeof tag, t ? "Tom %+d" : "Tom ?", t);
        auto setT = [&](int nt) {
            nt = std::clamp(nt, -12, 12);
            if (nt == e.master->transpose) return;
            e.master->transpose = nt;
            if (engine_) viewTranspose(nt);
            std::string err;
            if (!saveTranspose(e, err)) message_ = "Não consegui gravar o tom: " + err;
        };
        // Pílula de 34 px: [−] texto [+], ícones de 14 px com alvos de 34×32.
        const ImVec4 tc = t != 0 ? kAmber : kText;
        ImFont* lf = uiFonts().label;
        const ImVec2 ts = textSize(lf, tag);
        const float bh = 34 * S, bw = 34 * S;  // pílula de 34 px; − e + com alvos de 34×32
        const ImVec2 p0 = ImGui::GetCursorScreenPos() - ImVec2(0, 2 * S);
        const float W = bw * 2 + ts.x + 12 * S;
        dl->AddRectFilled(p0, p0 + ImVec2(W, bh), col(kBtn), bh / 2);
        dl->AddRect(p0, p0 + ImVec2(W, bh), col(tc == kText ? kLine : alpha(tc, 0.6f)), bh / 2, 0, 1.0f * S);
        auto stepBtn = [&](const char* id, float x, unsigned cp, int fb, int delta, const char* tipT) {
            const ImVec2 a(x, p0.y + 1 * S), b(x + bw, p0.y + 1 * S + 32 * S);
            ImGui::SetCursorScreenPos(a);
            if (ImGui::InvisibleButton(id, b - a)) setT(t + delta);
            const bool hv = ImGui::IsItemHovered();
            const float h = anim(ImGui::GetItemID(), hv || ImGui::IsItemActive());
            if (h > 0.01f) dl->AddCircleFilled((a + b) * 0.5f, 14 * S, col(1, 1, 1, 0.08f * h), 24);
            focusRing(a, b, 16 * S);
            icon(dl, cp, fb, (a + b) * 0.5f, mix(lighten(tc, 0.1f), ImVec4(1, 1, 1, 1), h * 0.5f), false, true);
            if (hv) ImGui::SetTooltip("%s", tipT);
        };
        stepBtn("tdown", p0.x + 1 * S, kIcoMinus, IconMinus, -1, "Baixar meio tom");
        ImGui::SetCursorScreenPos(ImVec2(p0.x + bw, p0.y));
        ImGui::InvisibleButton("tval", ImVec2(ts.x + 12 * S, bh));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Tom da música%s\nClique duplo: volta ao tom original", t ? " (tocando em outro tom; click e guia não mudam)" : "");
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) setT(0);
        }
        text(dl, lf, ImVec2(p0.x + bw + 6 * S, p0.y + (bh - ts.y) / 2 - 1 * S), lighten(tc, 0.15f), tag);
        stepBtn("tup", p0.x + bw + ts.x + 12 * S - 1 * S, kIcoPlusS, IconPlus, +1, "Subir meio tom");
        ImGui::SetCursorScreenPos(ImVec2(p0.x + W, p0.y + 2 * S));
        ImGui::Dummy(ImVec2(0, 26 * S));
    }
    ImGui::SameLine(0, 8 * S);
    {
        // Andamento: −/+ 1% (−20%..+20%), mostrando o BPM resultante. Só parado (a música recarrega).
        const int pct = e.master->tempoPct;
        const bool playingNow = engine_ && engine_->isPlaying();
        if (pct) std::snprintf(tag, sizeof tag, "%.4g BPM  \xC2\xB7  %+d%%", s.bpm, pct);
        else std::snprintf(tag, sizeof tag, "%.4g BPM", s.bpm);
        auto setP = [&](int np) {
            np = std::clamp(np, -20, 20);
            if (np == e.master->tempoPct || playingNow || e.isClick || e.isMedley) return;
            e.master->setTempoPct(np);
            const int cur = engine_ ? viewSong() : -1;
            pushSetlist();
            if (engine_ && cur >= 0) engine_->goToSong(cur);
            std::string err;
            if (!rewritePalcoLines(e, {"tempo_pct "}, np ? std::vector<std::string>{"tempo_pct " + std::to_string(np) + "     # andamento ajustado (%)"}
                                                        : std::vector<std::string>{}, err))
                message_ = "Não consegui gravar o andamento: " + err;
        };
        const ImVec4 tc = pct != 0 ? kAmber : kText;
        ImFont* lf = uiFonts().label;
        const ImVec2 ts = textSize(lf, tag);
        const float bh = 34 * S, bw = 34 * S;
        const ImVec2 p0 = ImGui::GetCursorScreenPos() - ImVec2(0, 2 * S);
        const float W = bw * 2 + ts.x + 12 * S;
        dl->AddRectFilled(p0, p0 + ImVec2(W, bh), col(kBtn), bh / 2);
        dl->AddRect(p0, p0 + ImVec2(W, bh), col(tc == kText ? kLine : alpha(tc, 0.6f)), bh / 2, 0, 1.0f * S);
        const char* why = e.isMedley ? "Medley: o andamento é ajustado por trecho na aba Edit VS" : playingNow ? "Pare a música para mudar o andamento" : nullptr;
        auto stepBtn = [&](const char* id, float x, unsigned cp, int fb, int delta, const char* tipT) {
            const ImVec2 a(x, p0.y + 1 * S), b(x + bw, p0.y + 1 * S + 32 * S);
            ImGui::SetCursorScreenPos(a);
            if (ImGui::InvisibleButton(id, b - a)) setP(pct + delta);
            const bool hv = ImGui::IsItemHovered();
            const float h = anim(ImGui::GetItemID(), hv || ImGui::IsItemActive());
            if (h > 0.01f && !why) dl->AddCircleFilled((a + b) * 0.5f, 14 * S, col(1, 1, 1, 0.08f * h), 24);
            icon(dl, cp, fb, (a + b) * 0.5f, why ? kMuted : mix(lighten(tc, 0.1f), ImVec4(1, 1, 1, 1), h * 0.5f), false, true);
            if (hv) ImGui::SetTooltip("%s", why ? why : tipT);
        };
        stepBtn("pdown", p0.x + 1 * S, kIcoMinus, IconMinus, -1, "Mais devagar (−1%)");
        ImGui::SetCursorScreenPos(ImVec2(p0.x + bw, p0.y));
        ImGui::InvisibleButton("pval", ImVec2(ts.x + 12 * S, bh));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Andamento (−20%% a +20%%), sem mudar o tom%s\nClique duplo: volta ao original", why ? "\nPare a música para mudar" : "");
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) setP(0);
        }
        text(dl, lf, ImVec2(p0.x + bw + 6 * S, p0.y + (bh - ts.y) / 2 - 1 * S), lighten(tc, 0.15f), tag);
        stepBtn("pup", p0.x + bw + ts.x + 12 * S - 1 * S, kIcoPlusS, IconPlus, +1, "Mais rápido (+1%)");
        ImGui::SetCursorScreenPos(ImVec2(p0.x + W, p0.y + 2 * S));
        ImGui::Dummy(ImVec2(0, 26 * S));
    }
    ImGui::SameLine(0, 6 * S);
    std::snprintf(tag, sizeof tag, "%d/4", s.beatsPerBar);
    inlineChip(tag, kMuted);
    ImGui::SameLine(0, 6 * S);
    inlineChip(s.generateClick ? "Click do app" : "Click do VS", kMuted);
    if (!e.isClick) {  // mix por música: salvar no .palco ou voltar ao padrão (o Master e os Gerais continuam globais)
        ImGui::SameLine(0, 10 * S);
        const ImVec2 b1 = ImGui::GetCursorScreenPos();
        if (chipButton("mixsave", b1, ImVec2(96 * S, 22 * S), "Salvar mix", false, kAccent,
                       "Salvar mix desta música: ela abre sempre com estes volumes, mudos e solos")) {
            std::string err;
            message_ = saveMix(e, false, err) ? "Mix salvo nesta música." : "Não consegui salvar o mix: " + err;
        }
        if (chipButton("mixreset", b1 + ImVec2(102 * S, 0), ImVec2(100 * S, 22 * S), "Mix padrão", false, kMuted,
                       "Voltar ao mix padrão: tudo em 0 dB, sem mudo nem solo")) {
            std::fill(e.stemDb.begin(), e.stemDb.end(), 0.0f);
            std::fill(e.stemMute.begin(), e.stemMute.end(), false);
            std::fill(e.stemSolo.begin(), e.stemSolo.end(), false);
            if (engine_) applyStemState(viewSong());
            std::string err;
            if (!saveMix(e, true, err)) message_ = "Não consegui gravar: " + err;
        }
        ImGui::SetCursorScreenPos(b1 + ImVec2(208 * S, 0));
        ImGui::Dummy(ImVec2(0, 22 * S));
    }
    // Arranjo: "Editar" (só parado) e, com um arranjo em uso, o nome dele e "ver original"
    {
        const bool playingNow = engine_ && engine_->isPlaying();
        ImGui::SameLine(0, 14 * S);
        const ImVec2 bp = ImGui::GetCursorScreenPos() - ImVec2(0, 3 * S);
        ImGui::SetCursorScreenPos(bp);
        ImGui::BeginDisabled(playingNow && !editArr_);
        if (button(editArr_ ? "Fechar editor" : "Editar arranjo", editArr_ ? BtnPrimary : BtnSecondary, ImVec2(0, 28 * S),
                   playingNow ? "Pare a música para editar" : "Mudar a ordem das seções, duplicar, excluir… (o Original não muda)")) {
            if (editArr_) requestCloseEditor(e);
            else {
                openArrangementEditor(e);
                editSong_ = engine_ ? viewSong() : -1;
            }
        }
        ImGui::EndDisabled();
        if (!editArr_ && !s.activeArrangement.empty()) {
            ImGui::SameLine(0, 8 * S);
            ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, bp.y + 3 * S));
            std::snprintf(tag, sizeof tag, "Arranjo: %s", s.activeArrangement.c_str());
            inlineChip(tag, kAccent);
            ImGui::SameLine(0, 6 * S);
            ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, bp.y));
            if (button(viewOriginal_ ? "Ver arranjo" : "Ver original", BtnSecondary, ImVec2(0, 28 * S),
                       viewOriginal_ ? "Mostrar a ordem do arranjo" : "Mostrar o áudio na ordem original (só a visão; toca o arranjo)"))
                viewOriginal_ = !viewOriginal_;
        }
    }
    const float comboW = 180 * S;
    const float labelW = textSize(uiFonts().label, "Ao pular de seção").x;
    ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - comboW - labelW - 10 * S);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4 * S);
    caps("Ao pular de seção");
    ImGui::SameLine(0, 10 * S);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 7 * S);
    {
        static const std::vector<std::string> quantItems(kQuantNames, kQuantNames + 4);
        if (dropdown("quant", comboW, quantItems, &quantize_, "Quando o pulo acontece ao clicar numa seção")) saveSettings();
    }

    ImGui::Dummy(ImVec2(0, 2 * S));
    if (const std::vector<int> arrOrder = timelineOrder(e); !arrOrder.empty()) {  // arranjo: itens em sequência
        drawArrangedLane(e, arrOrder);
        return;
    }
    const float w = ImGui::GetContentRegionAvail().x;
    const float rulerH = 18 * S, laneH = 26 * S;  // v37: régua no topo, trilha de arranjo e a região da onda
    const float chipH = rulerH + laneH + 6 * S;
    const float h = std::max(70.0f * S, ImGui::GetContentRegionAvail().y - 2 * S);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("tl", ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const double len = double(std::max<int64_t>(1, s.lengthFrames));
    auto X = [&](double f) { return p.x + float(std::clamp(f / len, 0.0, 1.0)) * w; };
    const ImVec2 b0(p.x, p.y + chipH), b1(p.x + w, p.y + h);
    const float rulerY1 = p.y + rulerH - 2 * S, laneY0 = p.y + rulerH, laneY1 = laneY0 + laneH;
    dl->AddRectFilled(b0, b1, col(0, 0, 0, 0.30f), 8 * S);
    dl->AddRect(b0, b1, col(1, 1, 1, 0.06f), 8 * S, 0, 1.0f);

    // seções: já tocadas a 45%, a atual com contorno branco a 80%, a agendada com contorno verde-água piscando
    const int curSec = viewSection();
    const double pos = double(std::max<int64_t>(0, viewPos()));
    const float xp = X(pos);
    const int nSec = int(s.sections.size());
    std::vector<float> secX0(static_cast<size_t>(nSec)), secX1(static_cast<size_t>(nSec));
    std::vector<ImVec4> secCol(static_cast<size_t>(nSec));
    ImFont* lf = uiFonts().label;
    for (int i = 0; i < nSec; ++i) {
        const auto& sec = s.sections[size_t(i)];
        const float x0 = X(double(s.barToFrame(sec.startBar))), x1 = X(double(s.sectionEnd(i)));
        secX0[size_t(i)] = x0;
        secX1[size_t(i)] = x1;
        const ImVec4 c = sectionColor(sec.name);
        secCol[size_t(i)] = c;
        const bool on = i == curSec;
        const bool done = !on && x1 <= xp + 0.5f;
        const float fade = done ? 0.35f : 1.0f;
        // faixa de fundo da seção atrás da onda: cor da seção ~20% sobre o fundo escuro (a atual ~30%)
        {
            ImDrawFlags fl = ImDrawFlags_RoundCornersNone;
            if (i == 0) fl = ImDrawFlags_RoundCornersLeft;
            if (i == nSec - 1) fl = i == 0 ? ImDrawFlags_RoundCornersAll : ImDrawFlags_RoundCornersRight;
            if (on) dl->AddRectFilled(ImVec2(x0, b0.y), ImVec2(x1, b1.y), col(1, 1, 1, 0.035f), 6 * S, fl);  // v36: sem cor de fundo
            if (i > 0) dl->AddLine(ImVec2(x0, b0.y), ImVec2(x0, b1.y), col(kLine), 1.0f);  // separador fino
        }
    }

    // forma de onda espelhada em cinza-claro (#D9DEE4 a 85%), na altura toda; o trecho tocado a 55%
    const float mid = (b0.y + b1.y) / 2, amp = (b1.y - b0.y) * 0.47f;
    const ImVec4 waveCol = alpha(kMuted, 0.55f);  // v38b: cinza; o trecho tocado no degradê do tema
    const ImVec4 wv0 = palco_theme::theme().wave0, wv1 = palco_theme::theme().wave1;
    if (!e.overview.empty()) {
        const int n = int(e.overview.size());
        const float step = 2 * S, bw = 1.4f * S;
        for (float x = p.x + 1 * S; x < p.x + w - 1 * S; x += step) {
            const int k = std::clamp(int((x - p.x) / w * float(n)), 0, n - 1);
            const float a = std::max(0.75f * S, e.overview[size_t(k)] * amp);
            const bool played = x <= xp;
            dl->AddRectFilled(ImVec2(x, mid - a), ImVec2(x + bw, mid + a), col(played ? mix(wv0, wv1, (x - p.x) / w) : waveCol));
        }
    }
    // v37: trilha de arranjo acima da onda: um bloco por seção com o nome (clique pula como antes)
    int badgeHover = -1;
    {
        const int pend = viewPending();
        const ImVec2 m = ImGui::GetMousePos();
        for (int i = 0; i < nSec; ++i) {
            const float x0 = secX0[size_t(i)], x1 = secX1[size_t(i)];
            const bool sched = i == pendingSec_ || i == pend;
            const bool on = i == curSec;
            const ImVec2 ba(x0 + 1 * S, laneY0), bb(std::max(x0 + 2 * S, x1 - 1 * S), laneY1);
            laneBlock(dl, ba, bb, secCol[size_t(i)], s.sections[size_t(i)].name, sectionCode(s.sections[size_t(i)].name), on, sched,
                      !on && x1 <= xp + 0.5f);
            if (m.x >= x0 && m.x < x1 && m.y >= laneY0 && m.y <= laneY1) badgeHover = i;
            if (on && viewLoop() && bb.x - ba.x > 60 * S)
                icon(dl, kIcoRepeat, IconLoop, ImVec2(bb.x - 11 * S, (laneY0 + laneY1) / 2 + 1 * S), kAccent, false, true);
        }
    }

    // régua de compassos
    const double fpb = s.framesPerBar();
    if (fpb > 0) {
        const float ppb = float(double(w) * fpb / len);
        int stepBars = 1;
        while (ppb * float(stepBars) < 8 * S && stepBars < 4096) stepBars *= 2;
        int labelEvery = stepBars * 4;
        while (ppb * float(labelEvery) < 56 * S && labelEvery < 65536) labelEvery *= 2;
        const int totalBars = int(std::ceil((len - double(s.gridOffset)) / fpb));
        for (int bar = 1; bar <= totalBars; bar += stepBars) {
            const float x = X(double(s.barToFrame(bar)));
            const bool major = (bar - 1) % labelEvery == 0;
            dl->AddLine(ImVec2(x, rulerY1 - (major ? 7 : 4) * S), ImVec2(x, rulerY1), col(1, 1, 1, major ? 0.35f : 0.12f), 1);
            if (major && bar > 1) {
                std::snprintf(tag, sizeof tag, "%d", bar);
                text(dl, uiFonts().label, ImVec2(x + 3 * S, rulerY1 - 16 * S), alpha(kMuted, 0.8f), tag);
            }
        }
    }

    // agulha branca com um leve brilho (linhas laterais de alfa baixo)
    dl->AddLine(ImVec2(xp, laneY0), ImVec2(xp, b1.y), col(kRedSys), 1.5f * S);  // agulha vermelha fina com triângulo no topo
    dl->AddTriangleFilled(ImVec2(xp - 5 * S, laneY0 - 6 * S), ImVec2(xp + 5 * S, laneY0 - 6 * S), ImVec2(xp, laneY0 + 1 * S), col(kRedSys));
    const std::string now = fmtTime(pos / s.sampleRate);
    const ImVec2 ns = textSize(uiFonts().label, now.c_str());
    const float nx = std::clamp(xp + 10 * S, b0.x + 4 * S, b1.x - ns.x - 18 * S);
    // tempo do cursor e duração embaixo da faixa (o topo fica para os selos)
    const float ty = b1.y - ns.y - 9 * S;
    dl->AddRectFilled(ImVec2(nx, ty - 3 * S), ImVec2(nx + ns.x + 12 * S, ty + ns.y + 3 * S), col(0, 0, 0, 0.55f), 6 * S);
    text(dl, uiFonts().label, ImVec2(nx + 6 * S, ty), kText, now.c_str());
    const std::string total = fmtTime(len / s.sampleRate);
    const ImVec2 tsz = textSize(uiFonts().label, total.c_str());
    text(dl, uiFonts().label, ImVec2(b1.x - tsz.x - 8 * S, ty), kMuted, total.c_str());

    // Interação:
    //  - clique na etiqueta: pula para a seção (no momento escolhido) e ela pisca até o pulo acontecer;
    //  - clique na forma de onda: vai direto para o ponto;
    //  - clique duplo na etiqueta: renomear; botão direito: dividir, juntar, apagar;
    //  - arrastar a borda entre duas seções: move de compasso em compasso (com a música parada).
    const ImVec2 m = ImGui::GetMousePos();
    const double fAt = std::clamp(double(m.x - p.x) / double(w), 0.0, 1.0) * len;
    const bool playing = viewPlaying();
    int secAt = -1;
    for (int i = 0; i < int(s.sections.size()); ++i)
        if (fAt >= double(s.barToFrame(s.sections[size_t(i)].startBar)) && fAt < double(s.sectionEnd(i))) secAt = i;
    int border = -1;  // índice da seção cuja borda esquerda está sob o mouse
    for (int i = 1; i < int(s.sections.size()); ++i)
        if (std::fabs(m.x - X(double(s.barToFrame(s.sections[size_t(i)].startBar)))) < 5 * S) border = i;
    const bool inChips = m.y < b0.y;  // régua e trilha de arranjo, acima da onda
    const int cur = viewSong();
    const int cursorBar = fpb > 0 ? int(std::floor((pos - double(s.gridOffset)) / fpb)) + 1 : 1;

    if (ImGui::IsItemActivated() && border >= 0 && !playing) dragBorder_ = border;
    if (dragBorder_ >= 0) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        auto secs = s.sections;
        const int i = dragBorder_;
        if (i < int(secs.size()) && i > 0) {
            const int lo = secs[size_t(i - 1)].startBar + 1, hi = secs[size_t(i)].startBar + secs[size_t(i)].lengthBars - 1;
            const int bar = std::clamp(int(std::lround((fAt - double(s.gridOffset)) / fpb)) + 1, lo, std::max(lo, hi));
            if (bar != secs[size_t(i)].startBar) {
                const int end = secs[size_t(i)].startBar + secs[size_t(i)].lengthBars;
                secs[size_t(i - 1)].lengthBars = bar - secs[size_t(i - 1)].startBar;
                secs[size_t(i)].startBar = bar;
                secs[size_t(i)].lengthBars = end - bar;
                e.master->sections = secs;  // só a cópia da interface; grava ao soltar
            }
            ImGui::SetTooltip("%s começa no compasso %d", secs[size_t(i)].name.c_str(), secs[size_t(i)].startBar);
        }
        if (!ImGui::IsItemActive()) {
            const int i2 = dragBorder_;
            dragBorder_ = -1;
            (void)i2;
            setSections(e, e.master->sections);
        }
    } else if (hov) {
        dl->AddLine(ImVec2(m.x, b0.y), ImVec2(m.x, b1.y), col(1, 1, 1, 0.25f), 1);
        if (border >= 0 && !playing) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            ImGui::SetTooltip("Arraste para mover o início de %s", s.sections[size_t(border)].name.c_str());
        } else if ((inChips || badgeHover >= 0) && secAt >= 0) {
            const auto& hs = s.sections[size_t(badgeHover >= 0 ? badgeHover : secAt)];
            ImGui::SetTooltip("%s  ·  compassos %d a %d (%d)\nClique: pular (%s)\nClique duplo: renomear  ·  botão direito: dividir, juntar, apagar",
                              hs.name.c_str(), hs.startBar, hs.startBar + hs.lengthBars - 1, hs.lengthBars, kQuantNames[quantize_]);
        } else {
            if (playing) ImGui::SetTooltip("Pare para mover\nTocando, só os selos das seções pulam");
            else ImGui::SetTooltip("Ir para %s", fmtTime(fAt / s.sampleRate).c_str());
        }
    }
    // Tocando: só os selos pulam (no modo escolhido); clicar ou arrastar na onda não move nada.
    // Parado ou pausado: o selo posiciona no início da seção e a onda posiciona em qualquer ponto.
    const bool onBadge = playing ? badgeHover >= 0 : (inChips || badgeHover >= 0);
    const int curSecNow = viewSection();
    if (clicked && playing && badgeHover >= 0 && secAt == curSecNow && viewLoop() && dragBorder_ < 0) {
        engine_->setLoopSection(false);  // Repetir ligado na seção atual: clicar no selo dela desliga
    } else if (clicked && dragBorder_ < 0 && !(border >= 0 && !playing) && (onBadge || !playing)) {
        const int pendNow = viewPending() >= 0 ? viewPending() : (pendingSong_ == cur ? pendingSec_ : -1);
        if (onBadge && secAt >= 0 && playing && secAt == pendNow) {  // clicar de novo no selo agendado cancela o pulo
            engine_->cancelJump();
            pendingSec_ = -1;
        } else if (onBadge && secAt >= 0) {  // selo: pula para a seção
            viewJump(secAt, Quantize(quantize_));
            if (playing && quantize_ != 0) {
                pendingSec_ = secAt;
                pendingSong_ = cur;
                pendingAt_ = ImGui::GetTime();
            }
        } else {
            viewSeek(int64_t(fAt));
        }
    }
    if (hov && (inChips || badgeHover >= 0) && secAt >= 0 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        secMenu_ = secAt;
        std::snprintf(secName_, sizeof secName_, "%s", s.sections[size_t(secAt)].name.c_str());
        ImGui::OpenPopup("rename");
    }
    if (hov && secAt >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        secMenu_ = secAt;
        ImGui::OpenPopup("secmenu");
    }
    // o pulo agendado some quando acontece (cursor no 1º compasso da seção), se a música parar ou mudar
    if (pendingSec_ >= 0) {
        const bool landed = pendingSec_ < int(s.sections.size()) && viewSection() == pendingSec_ &&
                            pos >= double(s.barToFrame(s.sections[size_t(pendingSec_)].startBar)) &&
                            pos < double(s.barToFrame(s.sections[size_t(pendingSec_)].startBar)) + fpb;
        if (landed || !playing || cur != pendingSong_ || ImGui::GetTime() - pendingAt_ > 120) pendingSec_ = -1;
    }

    // Menu da seção
    if (ImGui::BeginPopup("secmenu")) {
        const int i = secMenu_;
        if (i >= 0 && i < int(s.sections.size())) {
            const auto& sec = s.sections[size_t(i)];
            ImGui::PushFont(F(uiFonts().title));
            ImGui::TextUnformatted(sec.name.c_str());
            ImGui::PopFont();
            ImGui::TextColored(kMuted, "compasso %d  ·  %d compassos", sec.startBar, sec.lengthBars);
            if (i > 0 && !playing) {  // início exato da seção, compasso a compasso
                const int lo = s.sections[size_t(i - 1)].startBar + 1, hi = sec.startBar + sec.lengthBars - 1;
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted("Começa no compasso");
                ImGui::SameLine(0, 8 * S);
                int nb = sec.startBar;
                if (button("-##sb", BtnSecondary, ImVec2(30 * S, 0), "Um compasso antes") && nb > lo) --nb;
                ImGui::SameLine(0, 4 * S);
                ImGui::Text("%d", sec.startBar);
                ImGui::SameLine(0, 4 * S);
                if (button("+##sb", BtnSecondary, ImVec2(30 * S, 0), "Um compasso depois") && nb < hi) ++nb;
                if (nb != sec.startBar) {
                    auto secs = s.sections;
                    const int end = secs[size_t(i)].startBar + secs[size_t(i)].lengthBars;
                    secs[size_t(i)].startBar = nb;
                    secs[size_t(i)].lengthBars = end - nb;
                    secs[size_t(i - 1)].lengthBars = nb - secs[size_t(i - 1)].startBar;
                    setSections(e, secs);
                }
            }
            // Deslocar o começo: todas as seções ou só esta, em 1, 2... compassos.
            if (!playing && s.sections.size() > 1) {
                ImGui::Separator();
                drawShiftPanel(e, i);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Renomear...")) {
                std::snprintf(secName_, sizeof secName_, "%s", sec.name.c_str());
                openRename_ = true;
            }
            const bool canSplit = cursorBar > sec.startBar && cursorBar < sec.startBar + sec.lengthBars;
            char lab[96];
            std::snprintf(lab, sizeof lab, "Dividir no compasso do cursor (%d)", cursorBar);
            if (ImGui::MenuItem(lab, nullptr, false, canSplit && !playing)) {
                auto secs = s.sections;
                palco::Section b = secs[size_t(i)];
                b.startBar = cursorBar;
                b.lengthBars = sec.startBar + sec.lengthBars - cursorBar;
                b.name = sec.name + " (2)";
                secs[size_t(i)].lengthBars = cursorBar - sec.startBar;
                secs.insert(secs.begin() + i + 1, b);
                setSections(e, secs);
            }
            if (ImGui::MenuItem("Juntar com a seguinte", nullptr, false, i + 1 < int(s.sections.size()) && !playing)) {
                auto secs = s.sections;
                const auto& nx = secs[size_t(i + 1)];
                secs[size_t(i)].lengthBars = nx.startBar + nx.lengthBars - secs[size_t(i)].startBar;
                secs.erase(secs.begin() + i + 1);
                setSections(e, secs);
            }
            if (ImGui::MenuItem("Apagar (junta com a anterior)", nullptr, false, s.sections.size() > 1 && !playing)) {
                auto secs = s.sections;
                if (i > 0) {
                    secs[size_t(i - 1)].lengthBars = secs[size_t(i)].startBar + secs[size_t(i)].lengthBars - secs[size_t(i - 1)].startBar;
                } else {
                    secs[1].lengthBars = secs[1].startBar + secs[1].lengthBars - secs[0].startBar;
                    secs[1].startBar = secs[0].startBar;
                }
                secs.erase(secs.begin() + i);
                setSections(e, secs);
            }
            if (playing) {
                ImGui::Separator();
                ImGui::TextColored(kMuted, "Pare a música para dividir, juntar, apagar ou mover.");
            }
            if (!canSplit && !playing) ImGui::TextColored(kMuted, "Para dividir, pare o cursor dentro desta seção.");
        }
        ImGui::EndPopup();
    }
    if (openRename_) {
        openRename_ = false;
        ImGui::OpenPopup("rename");
    }
    // Renomear, com sugestões
    if (ImGui::BeginPopup("rename")) {
        sectionTitle("Nome da seção");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = textField("##secname", "Nome", secName_, sizeof secName_, 4 * 120 * S + 3 * 8 * S, ImGuiInputTextFlags_EnterReturnsTrue);
        static const char* sugg[] = {"Intro", "Verso", "Pré-refrão", "Refrão", "Ponte", "Instrumental", "Tag", "Final"};
        for (int k = 0; k < 8; ++k) {
            if (k % 4) ImGui::SameLine(0, 8 * S);
            if (button(sugg[k], BtnSecondary, ImVec2(120 * S, 30 * S))) std::snprintf(secName_, sizeof secName_, "%s", sugg[k]);
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kMuted, "Número:");
        for (int k = 1; k <= 4; ++k) {
            ImGui::SameLine(0, 8 * S);
            char nb[8];
            std::snprintf(nb, sizeof nb, "%d", k);
            if (button(nb, BtnSecondary, ImVec2(36 * S, 30 * S))) {
                std::string base = secName_;
                while (!base.empty() && (std::isdigit((unsigned char)base.back()) || base.back() == ' ')) base.pop_back();
                std::snprintf(secName_, sizeof secName_, "%s %d", base.c_str(), k);
            }
        }
        ImGui::Dummy(ImVec2(0, 4 * S));
        const bool ok = button("Salvar", BtnPrimary, ImVec2(120 * S, 0)) || enter;
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(120 * S, 0))) ImGui::CloseCurrentPopup();
        if (ok && secName_[0] && secMenu_ >= 0 && secMenu_ < int(s.sections.size())) {
            auto secs = s.sections;
            secs[size_t(secMenu_)].name = secName_;
            setSections(e, secs);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

// Nova grade (BPM, tempos por compasso, início do compasso 1): cada seção continua
// começando no mesmo ponto da música, agora contado na grade nova.
void TesterApp::applyGrid(Entry& e, double bpm, int beats, double offsetSec) {
    if (!e.master || e.master->tempoPct != 0 || (engine_ && engine_->isPlaying())) return;
    palco::Song& s = *e.master;
    std::vector<std::pair<int64_t, std::string>> starts;
    for (int i = 0; i < int(s.sections.size()); ++i) starts.push_back({s.sectionStart(i), s.sections[size_t(i)].name});
    const int64_t endFrame = s.sections.empty() ? 0 : s.sectionEnd(int(s.sections.size()) - 1);
    s.bpm = bpm;
    s.beatsPerBar = beats;
    s.gridOffset = int64_t(std::llround(offsetSec * s.sampleRate));
    if (s.baseBpm > 0) {
        s.baseBpm = s.bpm;
        s.baseOffset = s.gridOffset;
    }
    const double fpb = s.framesPerBar();
    const int totalBars = std::max(1, int(std::ceil((double(endFrame - s.gridOffset)) / fpb - 1e-6)));
    std::vector<palco::Section> secs;
    for (const auto& st : starts) {
        int bar = int(std::lround(double(st.first - s.gridOffset) / fpb)) + 1;
        bar = std::clamp(bar, 1, totalBars);
        if (!secs.empty() && bar <= secs.back().startBar) continue;
        secs.push_back({st.second, bar, 1});
    }
    if (secs.empty()) secs.push_back({"Música", 1, totalBars});
    secs.front().startBar = 1;
    for (size_t i = 0; i < secs.size(); ++i) secs[i].lengthBars = (i + 1 < secs.size() ? secs[i + 1].startBar : totalBars + 1) - secs[i].startBar;
    char bl[64], ol[80];
    std::snprintf(bl, sizeof bl, "bpm %.6g        # acertado à mão", bpm);
    std::snprintf(ol, sizeof ol, "offset %.6f  # silêncio antes do tempo 1 (s)", offsetSec);
    std::vector<std::string> lines = {bl, "beats " + std::to_string(beats)};
    if (s.gridOffset) lines.push_back(ol);
    std::string err;
    if (!rewritePalcoLines(e, {"bpm ", "beats ", "offset "}, lines, err)) {
        message_ = "Não consegui gravar a grade: " + err;
        return;
    }
    e.report.bpmSource = "acertado à mão";
    setSections(e, secs);
    if (message_.empty()) message_ = "Grade acertada e gravada no .palco.";
}

// Painel "Começo da seção": escolhe entre todas as seções ou só a escolhida e quantos compassos mover.
void TesterApp::drawShiftPanel(Entry& e, int si0) {
    const float S = ui();
    const int nsec = int(e.master->sections.size());
    // A seção vem do item selecionado (ou da seção clicada na onda), mas dá para trocar aqui mesmo,
    // sem fechar o painel (um clique fora fecharia o painel sem selecionar nada).
    if (ImGui::IsWindowAppearing() || shiftSecFor_ != si0) {
        shiftSec_ = si0;
        shiftSecFor_ = si0;
    }
    int si = shiftSec_;
    if (si >= nsec) si = shiftSec_ = nsec - 1;
    const bool one = si >= 0 && si < nsec;
    if (!one) secAllShift_ = true;
    ImGui::PushFont(F(uiFonts().title));
    ImGui::TextUnformatted("Começo da seção");
    ImGui::PopFont();
    ImGui::TextColored(kMuted, "Mova quando a guia avisa antes de a banda entrar.");
    ImGui::Dummy(ImVec2(0, 6 * S));
    const float w = 300 * S;
    const char* items[2] = {"Todas as seções", "Só uma seção"};
    int cur = secAllShift_ ? 0 : 1;
    if (segmented("shiftscope", items, 2, &cur, w)) secAllShift_ = cur == 0 || !one;
    if (!secAllShift_ && one) {
        ImGui::Dummy(ImVec2(0, 8 * S));
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Seção");
        ImGui::SameLine(0, 12 * S);
        pushFieldStyle(36);
        ImGui::SetNextItemWidth(w - 64 * S);
        if (ImGui::BeginCombo("##shiftsec", e.master->sections[size_t(si)].name.c_str())) {
            for (int k = 0; k < nsec; ++k)
                if (ImGui::Selectable((e.master->sections[size_t(k)].name + "##s" + std::to_string(k)).c_str(), k == si)) shiftSec_ = k;
            ImGui::EndCombo();
        }
        popFieldStyle();
        si = shiftSec_;
    }
    ImGui::Dummy(ImVec2(0, 8 * S));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Mover");
    ImGui::SameLine(0, 12 * S);
    stepper("shiftbars", &secShiftBars_, 1, 8, "Quantos compassos");
    ImGui::SameLine(0, 12 * S);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(secShiftBars_ == 1 ? "compasso" : "compassos");
    ImGui::Dummy(ImVec2(0, 8 * S));
    const float bw = (w - 8 * S) / 2;
    if (button("Começar antes", BtnSecondary, ImVec2(bw, 36 * S), "Puxa o começo para trás")) shiftSectionStart(e, si, secAllShift_, -secShiftBars_);
    ImGui::SameLine(0, 8 * S);
    if (button("Começar depois", BtnPrimary, ImVec2(bw, 36 * S), "Empurra o começo para a frente")) shiftSectionStart(e, si, secAllShift_, +secShiftBars_);
    ImGui::Dummy(ImVec2(0, 4 * S));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
    ImGui::TextColored(kMuted, secAllShift_ ? "A primeira seção fica onde está. Vale para o áudio da música (todos os arranjos)."
                                            : "Vale para o áudio da música (todos os arranjos).");
    ImGui::PopTextWrapPos();
}

// Desloca o começo de uma seção (ou de todas, menos a primeira) em d compassos; não mexe se não couber.
void TesterApp::shiftSectionStart(Entry& e, int i, bool all, int d) {
    auto secs = e.master->sections;
    if (secs.size() < 2 || i < 0 || i >= int(secs.size())) return;
    if (all) {
        const int end = secs.back().startBar + secs.back().lengthBars;
        for (size_t k = 1; k < secs.size(); ++k) secs[k].startBar += d;
        for (size_t k = 0; k + 1 < secs.size(); ++k) secs[k].lengthBars = secs[k + 1].startBar - secs[k].startBar;
        secs.back().lengthBars = end - secs.back().startBar;
    } else {
        if (i == 0) return;
        const int end = secs[size_t(i)].startBar + secs[size_t(i)].lengthBars;
        secs[size_t(i)].startBar += d;
        secs[size_t(i)].lengthBars = end - secs[size_t(i)].startBar;
        secs[size_t(i - 1)].lengthBars = secs[size_t(i)].startBar - secs[size_t(i - 1)].startBar;
    }
    for (const auto& x : secs)
        if (x.lengthBars < 1 || x.startBar < 1) return;
    setSections(e, secs);
}

// Aplica as seções editadas: na música da interface, no arquivo .palco e (parado) no motor.
void TesterApp::setSections(Entry& e, const std::vector<palco::Section>& secs) {
    e.master->sections = secs;
    e.master->finalize();
    std::string err;
    if (saveSections(e, err)) message_.clear();
    else message_ = "Não consegui gravar as seções: " + err;
    if (engine_ && !engine_->isPlaying()) {
        const int cur = engine_->currentSong();
        const int64_t pos = engine_->positionFrames();
        pushSetlist();
        if (cur >= 0) engine_->goToSong(cur);
        engine_->seek(std::max<int64_t>(0, pos));
    } else {
        sectionsDirty_ = true;  // vai para o motor quando a música parar
    }
}

// Grava o tom (transpose) no .palco: troca/acrescenta só a linha "transpose" e
// mantém o resto. Sem .palco, cria o arquivo completo (o writeSongFile já inclui o tom).
bool TesterApp::saveTranspose(Entry& e, std::string& err) {
    if (e.isMedley) return true;  // medley: só na aba Edit VS (os VS originais não mudam)
    if (isVirtualSource(e.source)) return true;  // demo / só click: nada em arquivo
    const fs::path src = fs::u8path(palco::resolvePath(e.source));
    std::error_code ec;
    fs::path palcoFile;
    if (src.extension() == ".palco") palcoFile = src;
    const fs::path folder = e.report.folder.empty() ? src : fs::u8path(e.report.folder);
    if (palcoFile.empty() && fs::is_directory(folder, ec))
        for (const auto& it : fs::directory_iterator(folder, ec))
            if (it.is_regular_file() && it.path().extension() == ".palco") {
                palcoFile = it.path();
                break;
            }
    if (palcoFile.empty()) {
        const fs::path out = folder / fs::u8path(e.master->title + ".palco");
        const auto u = out.u8string();
        if (!palco::writeSongFile(*e.master, e.report, std::string(u.begin(), u.end()), err)) return false;
        e.report.fromPalcoFile = true;
        return true;
    }
    std::ifstream in(palcoFile);
    if (!in) {
        err = "não consegui ler o .palco";
        return false;
    }
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t k = line.find_first_not_of(" \t");
        if (k != std::string::npos && line.compare(k, 10, "transpose ") == 0) continue;  // a antiga sai
        lines.push_back(line);
    }
    in.close();
    if (e.master->transpose != 0) {
        const std::string t = "transpose " + std::to_string(e.master->transpose) + "     # semitons (tocar em outro tom)";
        size_t at = lines.size();
        for (size_t i = 0; i < lines.size(); ++i)
            if (lines[i].rfind("key ", 0) == 0) { at = i + 1; break; }
        if (at == lines.size())
            for (size_t i = 0; i < lines.size(); ++i)
                if (lines[i].rfind("section ", 0) == 0) { at = i; break; }
        lines.insert(lines.begin() + long(at), t);
    }
    std::ofstream out(palcoFile, std::ios::trunc);
    if (!out) {
        err = "não consegui gravar o .palco";
        return false;
    }
    for (const auto& l : lines) out << l << "\n";
    return bool(out);
}
// Troca no .palco as linhas que começam com `prefixes` por `lines` (antes das seções). Antes da
// primeira mudança guarda uma cópia ".palco.antes-fix11". Sem .palco, cria o arquivo completo.
bool TesterApp::rewritePalcoLines(Entry& e, const std::vector<std::string>& prefixes, const std::vector<std::string>& newLines, std::string& err) {
    if (e.isMedley) return true;  // medley: só na aba Edit VS (os VS originais não mudam)
    if (isVirtualSource(e.source)) return true;  // demo / só click: nada em arquivo
    const fs::path src = fs::u8path(palco::resolvePath(e.source));
    std::error_code ec;
    fs::path palcoFile;
    if (src.extension() == ".palco") palcoFile = src;
    const fs::path folder = e.report.folder.empty() ? src : fs::u8path(e.report.folder);
    if (palcoFile.empty() && fs::is_directory(folder, ec))
        for (const auto& it : fs::directory_iterator(folder, ec))
            if (it.is_regular_file() && it.path().extension() == ".palco") {
                palcoFile = it.path();
                break;
            }
    if (palcoFile.empty()) {
        const fs::path out = folder / fs::u8path(e.master->title + ".palco");
        const auto u = out.u8string();
        if (!palco::writeSongFile(*e.master, e.report, std::string(u.begin(), u.end()), err)) return false;
        e.report.fromPalcoFile = true;
        palcoFile = out;
    }
    const fs::path backup = fs::path(palcoFile).concat(".antes-fix11");
    if (!fs::exists(backup, ec)) fs::copy_file(palcoFile, backup, ec);
    std::ifstream in(palcoFile);
    if (!in) {
        err = "não consegui ler o .palco";
        return false;
    }
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t k = line.find_first_not_of(" \t");
        bool drop = false;
        for (const auto& pf : prefixes) drop |= k != std::string::npos && line.compare(k, pf.size(), pf) == 0;
        if (!drop) lines.push_back(line);
    }
    in.close();
    size_t at = lines.size();
    for (size_t i = 0; i < lines.size(); ++i)
        if (lines[i].rfind("section ", 0) == 0) {
            at = i;
            break;
        }
    lines.insert(lines.begin() + long(at), newLines.begin(), newLines.end());
    std::ofstream out(palcoFile, std::ios::trunc);
    if (!out) {
        err = "não consegui gravar o .palco";
        return false;
    }
    for (const auto& l : lines) out << l << "\n";
    return bool(out);
}

bool TesterApp::saveMix(Entry& e, bool reset, std::string& err) {
    std::vector<std::string> lines;
    for (size_t i = 0; i < e.master->stems.size() && !reset; ++i) {
        auto& st = e.master->stems[i];
        st.mixDb = e.stemDb[i];
        st.mixMute = e.stemMute[i];
        st.mixSolo = e.stemSolo[i];
        if (st.mixDb == 0.0f && !st.mixMute && !st.mixSolo) continue;
        char b[64];
        std::snprintf(b, sizeof b, "mix %.1f %d %d ", st.mixDb, st.mixMute ? 1 : 0, st.mixSolo ? 1 : 0);
        lines.push_back(b + st.name);
    }
    if (reset)
        for (auto& st : e.master->stems) {
            st.mixDb = 0.0f;
            st.mixMute = st.mixSolo = false;
        }
    return rewritePalcoLines(e, {"mix "}, lines, err);
}

// Grava o tom do pad escolhido à mão ("pad_key D") no .palco; "seguir a música" tira a linha.
// Antes da primeira mudança guarda uma cópia do .palco como ".palco.antes-v30" (não sobrescreve
// uma cópia que já exista). Sem .palco, cria o arquivo completo (o writeSongFile já inclui o pad_key).
bool TesterApp::savePadKey(Entry& e, std::string& err) {
    if (e.isMedley) return true;  // medley: só na aba Edit VS (os VS originais não mudam)
    if (isVirtualSource(e.source)) return true;  // demo / só click: nada em arquivo
    const fs::path src = fs::u8path(palco::resolvePath(e.source));
    std::error_code ec;
    fs::path palcoFile;
    if (src.extension() == ".palco") palcoFile = src;
    const fs::path folder = e.report.folder.empty() ? src : fs::u8path(e.report.folder);
    if (palcoFile.empty() && fs::is_directory(folder, ec))
        for (const auto& it : fs::directory_iterator(folder, ec))
            if (it.is_regular_file() && it.path().extension() == ".palco") {
                palcoFile = it.path();
                break;
            }
    if (palcoFile.empty()) {
        const fs::path out = folder / fs::u8path(e.master->title + ".palco");
        const auto u = out.u8string();
        if (!palco::writeSongFile(*e.master, e.report, std::string(u.begin(), u.end()), err)) return false;
        e.report.fromPalcoFile = true;
        return true;
    }
    fs::path backup = palcoFile;
    backup += ".antes-v30";
    if (!fs::exists(backup, ec)) fs::copy_file(palcoFile, backup, ec);  // cópia de segurança, só uma vez
    std::ifstream in(palcoFile);
    if (!in) {
        err = "não consegui ler o .palco";
        return false;
    }
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t k = line.find_first_not_of(" \t");
        if (k != std::string::npos && line.compare(k, 8, "pad_key ") == 0) continue;  // a antiga sai
        lines.push_back(line);
    }
    in.close();
    if (e.master->padKey >= 0) {
        const std::string t = std::string("pad_key ") + kKeys[e.master->padKey % 12] + "       # tom do pad escolhido à mão";
        size_t at = lines.size();
        for (size_t i = 0; i < lines.size(); ++i)
            if (lines[i].rfind("transpose ", 0) == 0 || lines[i].rfind("key ", 0) == 0) at = i + 1;
        if (at == lines.size())
            for (size_t i = 0; i < lines.size(); ++i)
                if (lines[i].rfind("section ", 0) == 0) { at = i; break; }
        lines.insert(lines.begin() + long(at), t);
    }
    std::ofstream out(palcoFile, std::ios::trunc);
    if (!out) {
        err = "não consegui gravar o .palco";
        return false;
    }
    for (const auto& l : lines) out << l << "\n";
    return bool(out);
}
// Grava as seções no .palco. Se o .palco já existe, troca só as linhas "section" (mantém o
// resto como está); senão cria o arquivo completo com writeSongFile.
bool TesterApp::saveSections(Entry& e, std::string& err) {
    if (e.isMedley) return true;  // medley: só na aba Edit VS (os VS originais não mudam)
    if (isVirtualSource(e.source)) return true;  // demo / só click: nada em arquivo
    const fs::path src = fs::u8path(e.source);
    fs::path palcoFile;
    std::error_code ec;
    if (src.extension() == ".palco") palcoFile = src;
    const fs::path folder = e.report.folder.empty() ? src : fs::u8path(e.report.folder);
    if (palcoFile.empty() && fs::is_directory(folder, ec))
        for (const auto& it : fs::directory_iterator(folder, ec))
            if (it.is_regular_file() && it.path().extension() == ".palco") {
                palcoFile = it.path();
                break;
            }
    auto quote = [](const std::string& n) { return n.find(' ') != std::string::npos ? "\"" + n + "\"" : n; };
    if (palcoFile.empty()) {
        const fs::path out = folder / fs::u8path(e.master->title + ".palco");
        const auto u = out.u8string();
        if (!palco::writeSongFile(*e.master, e.report, std::string(u.begin(), u.end()), err)) return false;
        e.report.fromPalcoFile = true;
        return true;
    }
    std::ifstream in(palcoFile);
    if (!in) {
        err = "não consegui ler o .palco";
        return false;
    }
    std::ostringstream outText;
    std::string line;
    bool written = false;
    auto writeSecs = [&] {
        for (const auto& sc : e.master->sections) outText << "section " << quote(sc.name) << " " << sc.startBar << " " << sc.lengthBars << "\n";
        written = true;
    };
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t k = line.find_first_not_of(" \t");
        if (k != std::string::npos && line.compare(k, 8, "section ") == 0) {
            if (!written) writeSecs();
            continue;
        }
        outText << line << "\n";
    }
    in.close();
    if (!written) writeSecs();
    std::ofstream out(palcoFile, std::ios::trunc);
    if (!out) {
        err = "não consegui gravar o .palco";
        return false;
    }
    out << outText.str();
    return bool(out);
}

void TesterApp::drawMixer(Entry& e) {
    const float S = ui();
    const palco::Song& s = *e.master;
    const float gap = 10 * S, sg = 4 * S;
    const float busStrip = 52 * S, masterStrip = 64 * S;
    const float pad = ImGui::GetStyle().WindowPadding.x;
    const float busW = 4 * busStrip + masterStrip + 4 * sg + pad * 2;
    const float h = std::max(200.0f * S, ImGui::GetContentRegionAvail().y);
    const int cur = viewSong();
    const int n = int(s.stems.size());

    ImGui::BeginChild("stems", ImVec2(-busW - gap, h), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_HorizontalScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    stageCard(dl, ImGui::GetWindowPos(), ImGui::GetWindowPos() + ImGui::GetWindowSize() - ImVec2(1, 1), palco_theme::theme().rCard * S);
    const bool anySolo = std::find(e.stemSolo.begin(), e.stemSolo.end(), true) != e.stemSolo.end();
    char head[64];
    std::snprintf(head, sizeof head, "Faixas  ·  %d", n);
    if (anySolo) {  // a linha de título só aparece com solo ligado (sobra altura para os faders)
        caps(head);
        ImGui::SameLine(0, 16 * S);
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kBlue, "solo ligado");
        ImGui::PopFont();
        ImGui::SameLine(0, 8 * S);
        const ImVec2 bp = ImGui::GetCursorScreenPos() - ImVec2(0, 2 * S);
        if (chipButton("unsolo", bp, ImVec2(86 * S, 18 * S), "tirar solos", false, kBlue, "Desliga todos os solos")) {
            std::fill(e.stemSolo.begin(), e.stemSolo.end(), false);
            applyStemMutes(cur);
        }
        ImGui::SetCursorScreenPos(bp + ImVec2(0, 20 * S));
        ImGui::Dummy(ImVec2(0, 0));
    }
    // Faixas agrupadas; clique no título recolhe o grupo.
    std::vector<int> members[kNumStemGroups];
    for (int i = 0; i < n; ++i) members[stemGroup(s.stems[size_t(i)], stemRole(s, e.report, size_t(i)))].push_back(i);
    const float titleH = 18 * S, lineH = 2 * S;
    ImFont* lf = uiFonts().label;
    // Largura da tira entre 48 e 56 px: a maior que deixa caber o máximo de faixas sem rolar.
    float fixedW = 0, collapsedW = 0;
    int visibleStrips = 0, groups = 0;
    for (int g = 0; g < kNumStemGroups; ++g) {
        if (members[g].empty()) continue;
        ++groups;
        if (groupCollapsed_[g]) collapsedW += std::max(64 * S, textSize(lf, kStemGroups[g].name).x + 40 * S);
        else {
            visibleStrips += int(members[g].size());
            fixedW += float(members[g].size() - 1) * sg;
        }
    }
    const float availW = ImGui::GetContentRegionAvail().x;
    const float spare = availW - fixedW - collapsedW - float(std::max(0, groups - 1)) * gap;
    const float stripW = visibleStrips > 0 ? std::floor(std::clamp(spare / float(visibleStrips), 48 * S, 56 * S)) : 52 * S;
    std::vector<float> cardW(kNumStemGroups, 0.0f);
    float totalW = 0;
    for (int g = 0; g < kNumStemGroups; ++g) {
        if (members[g].empty()) continue;
        const float titleW = textSize(lf, kStemGroups[g].name).x + 40 * S;
        const float m = float(members[g].size());
        cardW[size_t(g)] = groupCollapsed_[g] ? std::max(64 * S, titleW) : std::max(titleW, m * stripW + (m - 1) * sg);
        totalW += cardW[size_t(g)] + (totalW > 0 ? gap : 0);
    }
    const bool fits = totalW <= availW + 1;
    const float cardH = ImGui::GetContentRegionAvail().y - (fits ? 0 : 2 * S);  // a barra de rolagem já sai da área disponível
    stripCourse_ = 0;
    stripsVisible_ = 0;
    bool first = true;
    float xEnd = ImGui::GetCursorScreenPos().x;
    const float viewR = ImGui::GetWindowPos().x + ImGui::GetWindowWidth();
    for (int g = 0; g < kNumStemGroups; ++g) {
        if (members[g].empty()) continue;
        if (!first) ImGui::SameLine(0, gap);
        first = false;
        const StemGroupInfo& gi = kStemGroups[g];
        const bool coll = groupCollapsed_[g];
        const float cw = cardW[size_t(g)];
        const ImVec2 cp = ImGui::GetCursorScreenPos();
        ImGui::PushID(g);
        // título numa linha de 18 px com fundo #12171D; clique recolhe/mostra
        ImGui::SetCursorScreenPos(cp);
        if (ImGui::InvisibleButton("gh", ImVec2(cw, titleH))) groupCollapsed_[g] = !coll;
        const bool hv = ImGui::IsItemHovered();
        const float ha = anim(ImGui::GetItemID(), hv);
        if (ha > 0.01f) dl->AddRectFilled(cp, cp + ImVec2(cw, titleH), col(1, 1, 1, 0.05f * ha), 4 * S);
        dl->AddLine(ImVec2(cp.x, cp.y + titleH + 1.5f * S), ImVec2(cp.x + cw, cp.y + titleH + 1.5f * S), col(kLine), 1.0f);
        focusRing(cp, cp + ImVec2(cw, titleH), 5 * S);
        if (hv) ImGui::SetTooltip(coll ? "%s: mostrar as %d faixas" : "%s: recolher o grupo (%d faixas)", gi.name, int(members[g].size()));
        dl->AddCircleFilled(cp + ImVec2(11 * S, titleH / 2), 3.5f * S, col(gi.color), 12);
        text(dl, lf, cp + ImVec2(20 * S, (titleH - FS(lf)) / 2 - 1 * S), mix(lighten(kMuted, 0.35f), kText, ha), gi.name);
        drawChevron(dl, ImVec2(cp.x + cw - 10 * S, cp.y + titleH / 2), 3.0f * S, mix(kMuted, kText, ha), !coll);
        const float sy = cp.y + titleH + 4 * S, sh = cardH - titleH - 4 * S - lineH - 3 * S;
        if (coll) {
            // resumo: medidor estéreo do grupo (o maior nível entre as faixas) e a contagem
            LevelMeter aggL, aggR;
            bool anyMute = false;
            for (int i : members[g]) {
                auto addTo = [](LevelMeter& a, const LevelMeter& b) {
                    a.db = std::max(a.db, b.db);
                    a.peakDb = std::max(a.peakDb, b.peakDb);
                    a.clipAt = std::max(a.clipAt, b.clipAt);
                };
                if (viewLive() && size_t(i) < stemMeters_.size()) addTo(aggL, stemMeters_[size_t(i)]);
                if (viewLive() && size_t(i) < stemMetersR_.size()) addTo(aggR, stemMetersR_[size_t(i)]);
                anyMute = anyMute || e.stemMute[size_t(i)];
            }
            const float mx = cp.x + cw / 2;
            drawMeterStereo(dl, mx - 4.5f * S, sy + 10 * S, sy + sh - 34 * S, aggL, aggR);
            char cnt[32];
            std::snprintf(cnt, sizeof cnt, "%d faixas", int(members[g].size()));
            textCentered(dl, lf, ImVec2(mx, sy + sh - 22 * S), kMuted, cnt);
            if (anyMute) textCentered(dl, lf, ImVec2(mx, sy + sh - 8 * S), kAmber, "com mudo");
        } else {
            for (size_t k = 0; k < members[g].size(); ++k) {
                const int i = members[g][k];
                bool mu = e.stemMute[size_t(i)], so = e.stemSolo[size_t(i)];
                const bool silent = mu || (anySolo && !so);
                const float x = cp.x + float(k) * (stripW + sg);
                ImGui::SetCursorScreenPos(ImVec2(x, sy));
                const bool hasM = viewLive() && size_t(i) < stemMeters_.size() && size_t(i) < stemMetersR_.size();  // aberta (não tocando): sem medidor
                if (faderStrip(std::to_string(i).c_str(), stemLabel(s.stems[size_t(i)].name), gi.color, &e.stemDb[size_t(i)], &mu, &so, stripW, sh,
                               silent, hasM ? &stemMeters_[size_t(i)] : nullptr, hasM ? &stemMetersR_[size_t(i)] : nullptr)) {
                    if (viewLive()) engine_->setStemGain(i, dbToGain(e.stemDb[size_t(i)]));  // aberta: fica guardado nela
                    if (mu != bool(e.stemMute[size_t(i)]) || so != bool(e.stemSolo[size_t(i)])) {
                        e.stemMute[size_t(i)] = mu;
                        e.stemSolo[size_t(i)] = so;
                        applyStemMutes(cur);
                    }
                }
                if (x + stripW <= viewR + 0.5f) ++stripsVisible_;
            }
            // curso do fader (para o relatório): o mesmo cálculo da tira
            stripCourse_ = std::max(stripCourse_, sh - 76 * S);
        }
        ImGui::PopID();
        ImGui::SetCursorScreenPos(cp);
        ImGui::Dummy(ImVec2(cw, cardH));
        xEnd = cp.x + cw;
    }
    (void)xEnd;
    ImGui::EndChild();
    ImGui::SameLine(0, gap);

    ImGui::BeginChild("buses", ImVec2(0, h), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    stageCard(ImGui::GetWindowDrawList(), ImGui::GetWindowPos(), ImGui::GetWindowPos() + ImGui::GetWindowSize() - ImVec2(1, 1), palco_theme::theme().rCard * S);
    {
        // Gerais/Master separados por uma linha vertical
        const ImVec2 bwp = ImGui::GetWindowPos();
        ImDrawList* bl = ImGui::GetWindowDrawList();
        bl->PushClipRectFullScreen();
        bl->AddLine(ImVec2(bwp.x - gap / 2, bwp.y + 6 * S), ImVec2(bwp.x - gap / 2, bwp.y + ImGui::GetWindowHeight() - 6 * S), col(kLine), 1.0f);
        bl->PopClipRect();
    }
    {
        // título "Gerais" no mesmo estilo dos grupos, para as tiras ficarem alinhadas com as faixas
        const ImVec2 tp = ImGui::GetCursorScreenPos();
        const float tw = 4 * busStrip + masterStrip + 4 * sg;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(tp.x, tp.y + titleH + 1.5f * S), ImVec2(tp.x + tw, tp.y + titleH + 1.5f * S), col(kLine), 1.0f);
        ImGui::GetWindowDrawList()->AddCircleFilled(tp + ImVec2(11 * S, titleH / 2), 3.5f * S, col(kMuted), 12);
        text(ImGui::GetWindowDrawList(), lf, tp + ImVec2(20 * S, (titleH - FS(lf)) / 2 - 1 * S), lighten(kMuted, 0.35f), "Gerais");
        ImGui::SetCursorScreenPos(tp + ImVec2(0, titleH + 4 * S));
    }
    const float bh = ImGui::GetContentRegionAvail().y - lineH - 3 * S;
    const ImVec2 b0 = ImGui::GetCursorScreenPos();
    for (int b = 0; b < 4; ++b) {  // Banda, Click, Guia, Pad (os grupos seguem o fader Banda)
        if (b) ImGui::SameLine(0, sg);
        const bool cut = onlyCue_ && (b == palco::BusBand || b == palco::BusPad);
        if (faderStrip(kBusShort[b], kBusShort[b], busColor(b), &busDb_[b], nullptr, nullptr, busStrip, bh, faderIsOff(busDb_[b]) || cut,
                       &busMeters_[b], &busMetersR_[b]))
            applyBusGains();
    }
    ImGui::SameLine(0, sg);
    if (faderStrip("master", "Master", kAccent, &masterDb_, nullptr, nullptr, masterStrip, bh, faderIsOff(masterDb_), &masterMeter_, &masterMeterR_))
        applyBusGains();
    ImGui::EndChild();
}

// ---------- Arranjos ----------

// Ordem mostrada na linha do tempo: a do editor (prévia), a do arranjo ativo, ou vazia
// (Original/"ver original": a linha do tempo linear de sempre).
std::vector<int> TesterApp::timelineOrder(const Entry& e) const {
    std::vector<int> o;
    if (editingThis(e)) {
        for (const auto& it : editItems_) o.push_back(it.section);
        if (editName_.empty() && !editDirty_) o.clear();  // Original sem mudanças: linear
        return o;
    }
    if (viewOriginal_) return o;
    return e.master->order;
}

namespace {
struct ArrSeg {
    int item;        // índice no arranjo (-1 = contagem antes do 1º item)
    int section;     // seção do original (-1 = trecho antes da 1ª seção)
    int64_t a, b;    // trecho do áudio
    int64_t v;       // início na linha do tempo do arranjo
};
// Segmentos do arranjo na ordem em que tocam (mesma regra da contagem do motor).
std::vector<ArrSeg> arrangementSegs(const palco::Song& s, const std::vector<int>& order, int64_t& total) {
    std::vector<ArrSeg> segs;
    total = 0;
    if (order.empty() || s.sections.empty()) return segs;
    int64_t pre = s.sectionStart(0);
    int preSec = -1;
    std::string n0 = s.sections[0].name;
    for (char& ch : n0) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    if (n0.rfind("contagem", 0) == 0 && order[0] != 0) {
        pre = s.sectionEnd(0);
        preSec = 0;
    }
    if (pre > 0) {
        segs.push_back({-1, preSec, 0, pre, 0});
        total = pre;
    }
    for (int k = 0; k < int(order.size()); ++k) {
        const int sec = order[size_t(k)];
        if (sec < 0 || sec >= int(s.sections.size())) continue;
        segs.push_back({k, sec, s.sectionStart(sec), s.sectionEnd(sec), total});
        total += s.sectionEnd(sec) - s.sectionStart(sec);
    }
    return segs;
}
}  // namespace

// Linha do tempo de um arranjo: os itens em sequência (posição virtual), cada um com a
// cor da sua seção e um selo. Tocando, só os selos pulam (para aquele item); parado, a onda
// posiciona. No editor, clicar seleciona o item.
void TesterApp::drawArrangedLane(Entry& e, const std::vector<int>& order) {
    const float S = ui();
    const palco::Song& s = *e.master;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x;
    const float rulerH = 18 * S, laneH = 26 * S;
    const float h = std::max(70.0f * S, ImGui::GetContentRegionAvail().y - 2 * S);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("tlarr", ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    int64_t total = 0;
    const std::vector<ArrSeg> segs = arrangementSegs(s, order, total);
    if (total <= 0) return;
    auto X = [&](double v) { return p.x + float(std::clamp(v / double(total), 0.0, 1.0)) * w; };
    const ImVec2 b0(p.x, p.y + rulerH + laneH + 6 * S), b1(p.x + w, p.y + h);
    const float rulerY1 = p.y + rulerH - 2 * S, laneY0 = p.y + rulerH, laneY1 = laneY0 + laneH;
    dl->AddRectFilled(b0, b1, col(0, 0, 0, 0.30f), 8 * S);
    dl->AddRect(b0, b1, col(1, 1, 1, 0.06f), 8 * S, 0, 1.0f);
    const bool playing = viewPlaying();
    const bool live = !editingThis(e);  // no editor, a faixa é só a prévia do que está sendo editado
    // posição do cursor no arranjo
    const int64_t pos = std::max<int64_t>(0, viewPos());
    const int itemNow = live ? viewItem() : -2;
    double vpos = 0;
    int curSeg = -1;
    for (size_t i = 0; i < segs.size(); ++i)
        if (segs[i].item == itemNow) {
            curSeg = int(i);
            vpos = double(segs[i].v) + double(std::clamp(pos, segs[i].a, segs[i].b) - segs[i].a);
        }
    if (curSeg < 0 && live && !segs.empty() && pos < segs[0].b) vpos = double(pos);  // contagem
    const float xp = X(vpos);
    const int pendItem = live ? viewPendingItem() : -1;
    // fundos, separadores e onda
    for (size_t i = 0; i < segs.size(); ++i) {
        const ArrSeg& g = segs[i];
        const float x0 = X(double(g.v)), x1 = X(double(g.v + (g.b - g.a)));
        const ImVec4 c = g.section >= 0 ? sectionColor(s.sections[size_t(g.section)].name) : kMuted;
        const bool on = int(i) == curSeg || (!live && g.item == editSel_);
        (void)c;
        if (on) dl->AddRectFilled(ImVec2(x0, b0.y), ImVec2(x1, b1.y), col(1, 1, 1, 0.035f), 0);
        if (i > 0) dl->AddLine(ImVec2(x0, b0.y), ImVec2(x0, b1.y), col(kLine), 1.0f);
    }
    const float mid = (b0.y + b1.y) / 2, amp = (b1.y - b0.y) * 0.47f;
    const ImVec4 waveCol = alpha(kMuted, 0.55f);  // v38b: cinza; o trecho tocado no degradê do tema
    const ImVec4 wv0 = palco_theme::theme().wave0, wv1 = palco_theme::theme().wave1;
    if (!e.overview.empty() && s.lengthFrames > 0) {
        const int n = int(e.overview.size());
        size_t si = 0;
        for (float x = p.x + 1 * S; x < p.x + w - 1 * S; x += 2 * S) {
            const double v = double(x - p.x) / w * double(total);
            while (si + 1 < segs.size() && double(segs[si].v + (segs[si].b - segs[si].a)) <= v) ++si;
            const int64_t real = segs[si].a + int64_t(v - double(segs[si].v));
            const int k = std::clamp(int(double(real) / double(s.lengthFrames) * n), 0, n - 1);
            const float a = std::max(0.75f * S, e.overview[size_t(k)] * amp);
            dl->AddRectFilled(ImVec2(x, mid - a), ImVec2(x + 1.4f * S, mid + a), col(x <= xp && live ? mix(wv0, wv1, (x - p.x) / w) : waveCol));
        }
    }
    // v37: trilha de arranjo: um bloco por item, com o nome
    int badgeHover = -1;
    {
        const ImVec2 m = ImGui::GetMousePos();
        for (size_t i = 0; i < segs.size(); ++i) {
            const ArrSeg& g = segs[i];
            if (g.item < 0) continue;
            const float x0 = X(double(g.v)), x1 = X(double(g.v + (g.b - g.a)));
            const auto& sec = s.sections[size_t(g.section)];
            const bool sched = g.item == pendItem;
            const bool on = int(i) == curSeg || (!live && g.item == editSel_);
            laneBlock(dl, ImVec2(x0 + 1 * S, laneY0), ImVec2(std::max(x0 + 2 * S, x1 - 1 * S), laneY1), sectionColor(sec.name), sec.name,
                      sectionCode(sec.name), on, sched, live && !on && x1 <= xp + 0.5f);
            if (m.x >= x0 && m.x < x1 && m.y >= laneY0 && m.y <= laneY1) badgeHover = int(i);
        }
    }
    // régua: um traço por compasso do arranjo, número a cada 8
    const double fpb = s.framesPerBar();
    if (fpb > 0) {
        const float ppb = float(double(w) * fpb / double(total));
        int every = 8;
        while (ppb * float(every) < 40 * S && every < 1024) every *= 2;
        int barN = 1;
        for (const ArrSeg& g : segs) {
            if (g.item < 0) continue;
            const int nb = int(std::lround(double(g.b - g.a) / fpb));
            for (int k = 0; k < nb; ++k, ++barN) {
                const float x = X(double(g.v) + double(k) * fpb);
                const bool major = (barN - 1) % every == 0;
                if (ppb >= 4 * S || major)
                    dl->AddLine(ImVec2(x, rulerY1 - (major ? 7 : 4) * S), ImVec2(x, rulerY1), col(1, 1, 1, major ? 0.35f : 0.12f), 1);
                if (major && barN > 1) {
                    char t[16];
                    std::snprintf(t, sizeof t, "%d", barN);
                    text(dl, uiFonts().label, ImVec2(x + 3 * S, rulerY1 - 16 * S), alpha(kMuted, 0.8f), t);
                }
            }
        }
    }
    // agulha
    if (live) {
        dl->AddLine(ImVec2(xp, laneY0), ImVec2(xp, b1.y), col(kRedSys), 1.5f * S);
        dl->AddTriangleFilled(ImVec2(xp - 5 * S, laneY0 - 6 * S), ImVec2(xp + 5 * S, laneY0 - 6 * S), ImVec2(xp, laneY0 + 1 * S), col(kRedSys));
        const std::string now = fmtTime(vpos / s.sampleRate);
        const ImVec2 ns = textSize(uiFonts().label, now.c_str());
        const float nx = std::clamp(xp + 10 * S, b0.x + 4 * S, b1.x - ns.x - 18 * S);
        const float ty = b1.y - ns.y - 9 * S;
        dl->AddRectFilled(ImVec2(nx, ty - 3 * S), ImVec2(nx + ns.x + 12 * S, ty + ns.y + 3 * S), col(0, 0, 0, 0.55f), 6 * S);
        text(dl, uiFonts().label, ImVec2(nx + 6 * S, ty), kText, now.c_str());
    }
    {
        const std::string tot = fmtTime(double(total) / s.sampleRate);
        const ImVec2 tsz = textSize(uiFonts().label, tot.c_str());
        text(dl, uiFonts().label, ImVec2(b1.x - tsz.x - 8 * S, b1.y - tsz.y - 9 * S), kMuted, tot.c_str());
    }
    // interação
    const ImVec2 m = ImGui::GetMousePos();
    const double vAt = std::clamp(double(m.x - p.x) / double(w), 0.0, 1.0) * double(total);
    int segAt = -1;
    for (size_t i = 0; i < segs.size(); ++i)
        if (vAt >= double(segs[i].v) && vAt < double(segs[i].v + (segs[i].b - segs[i].a))) segAt = int(i);
    const bool inBand = m.y < b0.y;
    if (hov && segAt >= 0) {
        const ArrSeg& g = segs[size_t(segAt)];
        if (g.item < 0) ImGui::SetTooltip("Contagem (toca antes do 1º item do arranjo)");
        else {
            const auto& sec = s.sections[size_t(g.section)];
            const std::string& lab = !live ? editItems_[size_t(g.item)].label
                                              : (s.findArrangement(s.activeArrangement) ? s.findArrangement(s.activeArrangement)->items[size_t(g.item)].label : std::string());
            const char* act = !live ? "Clique: selecionar no editor"
                              : playing ? (badgeHover >= 0 ? "Clique no selo: pular para este item" : "Pare para mover; tocando, só os selos pulam")
                                        : "Clique: tocar daqui";
            ImGui::SetTooltip("%d. %s%s%s  ·  %d compassos\n%s", g.item + 1, lab.empty() ? sec.name.c_str() : lab.c_str(),
                              lab.empty() ? "" : "  (", lab.empty() ? "" : (sec.name + ")").c_str(), sec.lengthBars, act);
        }
    }
    if (clicked && segAt >= 0) {
        const ArrSeg& g = segs[size_t(segAt)];
        if (!live) {
            if (g.item >= 0) editSel_ = g.item;
        } else if (playing) {
            if (badgeHover >= 0 && g.item >= 0) {
                if (g.item == pendItem) engine_->cancelJump();
                else viewJump(g.item, Quantize(quantize_));
            }
        } else {
            const bool onBadge = badgeHover >= 0 || inBand;
            const int64_t real = onBadge ? g.a : g.a + int64_t(vAt - double(g.v));
            viewSeekItem(g.item, real);
        }
    }
}

// ---------- v38: modo Palco (tela Ao vivo para ler de longe) ----------

void TesterApp::setLiveLayout(int l) {
    liveLayout_ = std::clamp(l, 0, 1);
    saveSettings();
}

void TesterApp::drawStage() {
    const float S = ui();
    const palco_theme::Tokens& T = palco_theme::theme();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 av = ImGui::GetContentRegionAvail();
    const float gap = 12 * S;
    const float setH = 66 * S, secH = 44 * S + 8 * S + 40 * S + 22 * S + 22 * S, footH = 96 * S;
    float y = p0.y + 6 * S;
    stageSetAt_[0] = p0.x, stageSetAt_[1] = y, stageSetAt_[2] = p0.x + av.x;
    drawStageSetlist(setH);
    y += setH + gap;
    const float midH = std::max(220 * S, p0.y + av.y - y - secH - footH - 2 * gap - 4 * S);
    const int cur = engine_ ? viewSong() : -1;
    Entry* e = cur >= 0 && cur < int(songs_.size()) ? &songs_[size_t(cur)] : nullptr;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = T.rCard * S;
    {
        const float leftW = std::floor((av.x - gap) * 0.55f);
        const ImVec2 la(p0.x, y), lb(p0.x + leftW, y + midH), ra(lb.x + gap, y), rb(p0.x + av.x, y + midH);
        stageCard(dl, la, lb, r);
        stageCard(dl, ra, rb, r);
        drawStageNow(e, la, lb);
        drawStageClock(e, ra, rb);
    }
    y += midH + gap;
    {
        const ImVec2 a(p0.x, y), b(p0.x + av.x, y + secH);
        stageCard(dl, a, b, r);
        if (e) drawStageSections(*e, a + ImVec2(16 * S, 20 * S), b - ImVec2(16 * S, 10 * S));
        else textCentered(dl, uiFonts().title, (a + b) * 0.5f, kMuted, "Nenhuma música na setlist  ·  monte a setlist na aba Setlist");
    }
    y += secH + gap;
    {
        const ImVec2 a(p0.x, y), b(p0.x + av.x, std::max(y + footH, p0.y + av.y - 2 * S));
        stageCard(dl, a, b, r);
        drawStageFooter(a, b);
    }
    ImGui::SetCursorScreenPos(p0);
    ImGui::Dummy(ImVec2(av.x, std::max(1.0f, av.y - 2 * S)));
}

// Faixa da setlist: cartões lado a lado (número, nome, tom · BPM); a atual com borda azul e progresso.
void TesterApp::drawStageSetlist(float h) {
    const float S = ui();
    const palco_theme::Tokens& T = palco_theme::theme();
    const ImVec2 p0(stageSetAt_[0], stageSetAt_[1]);
    const float fullW = stageSetAt_[2] - stageSetAt_[0];
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // canto direito: Preparar (Tab) e Aparência
    const float bH = 40 * S, prepW = 136 * S, apW = 44 * S;
    const float btnY = p0.y + (h - bH) / 2;
    const float rightW = prepW + apW + 8 * S;
    {
        const ImVec2 a(p0.x + fullW - rightW, btnY), b(a.x + prepW, btnY + bH);
        ImGui::SetCursorScreenPos(a);
        const bool pr = ImGui::InvisibleButton("prep", b - a);
        const float hv = anim(ImGui::GetItemID(), ImGui::IsItemHovered());
        dl->AddRectFilled(a, b, col(mix(kBtn, kBtnHover, hv)), bH / 2);
        dl->AddRect(a, b, col(kLine), bH / 2, 0, 1.0f);
        text(dl, uiFonts().mid, ImVec2(a.x + 18 * S, (a.y + b.y - FS(uiFonts().mid)) / 2 - 1 * S), mix(lighten(kMuted, 0.3f), kText, hv), "Preparar");
        const ImVec2 kp(b.x - 48 * S, a.y + 10 * S), kq(b.x - 14 * S, b.y - 10 * S);
        dl->AddRect(kp, kq, col(kMuted, 0.7f), 4 * S, 0, 1.0f * S);
        textCentered(dl, uiFonts().tinyBold ? uiFonts().tinyBold : uiFonts().label, (kp + kq) * 0.5f, kMuted, "Tab");
        focusRing(a, b, bH / 2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Preparar: tela completa com o mixer de todas as faixas, editar arranjo, tom e andamento  ·  Tab");
        if (pr) setLiveLayout(1);
    }
    {
        const ImVec2 a(p0.x + fullW - apW, btnY), b(a.x + apW, btnY + bH);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton("apar", b - a)) openAppearance_ = true;
        const float hv = anim(ImGui::GetItemID(), ImGui::IsItemHovered());
        dl->AddRectFilled(a, b, col(mix(kBtn, kBtnHover, hv)), bH / 2);
        dl->AddRect(a, b, col(kLine), bH / 2, 0, 1.0f);
        const ImVec2 c = (a + b) * 0.5f;  // paleta: quatro bolinhas com as cores do tema
        const ImVec4 dots[] = {T.accent, T.sec[palco_theme::SecChorus], T.sec[palco_theme::SecVerse], T.sec[palco_theme::SecBridge]};
        for (int k = 0; k < 4; ++k) dl->AddCircleFilled(c + ImVec2((k % 2 ? 5.0f : -5.0f) * S, (k / 2 ? 5.0f : -5.0f) * S), 3.8f * S, col(dots[k]), 16);
        focusRing(a, b, bH / 2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Aparência: tema e layout da tela Ao vivo");
    }

    const float viewW = fullW - rightW - 14 * S;
    const int n = int(songs_.size());
    const int extra = int(loads_.size() + missing_.size());
    const float cg = 8 * S;
    const float cw = std::floor(std::clamp((viewW - cg * float(std::max(0, n + extra - 1))) / float(std::max(1, n + extra)), 176 * S, 250 * S));
    ImGui::SetCursorScreenPos(p0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("stageset", ImVec2(viewW, h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImDrawList* cl = ImGui::GetWindowDrawList();
    const int cur = engine_ ? engine_->currentSong() : -1;
    const bool playing = engine_ && engine_->isPlaying();
    const int foc = viewSong();
    if (foc != stageScrollSong_ && foc >= 0) {  // a música da tela sempre à vista
        stageScrollSong_ = foc;
        ImGui::SetScrollX(std::max(0.0f, float(foc) * (cw + cg) - (viewW - cw) / 2));
    }
    if (ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel != 0)
        ImGui::SetScrollX(std::max(0.0f, ImGui::GetScrollX() - ImGui::GetIO().MouseWheel * (cw + cg)));
    const float ch = h - 4 * S;
    const float rr = T.rSmall * S + 2 * S;
    const ImVec2 o = ImGui::GetCursorScreenPos() + ImVec2(0, 2 * S);
    for (int i = 0; i < n; ++i) {
        const Entry& e = songs_[size_t(i)];
        const palco::Song& s = *e.master;
        ImGui::PushID(i);
        const ImVec2 a(o.x + float(i) * (cw + cg), o.y), b(a.x + cw, a.y + ch);
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton("sc", b - a)) {
            selected_ = i;
            selectSong(i);  // um clique: escolhe (tocando outra, fica pronta até o Play)
        }
        const bool hv = ImGui::IsItemHovered();
        const float hh = anim(ImGui::GetItemID(), hv);
        if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible && ImGui::IsKeyPressed(ImGuiKey_Enter, false)) selectSong(i);
        if (hv) ImGui::SetTooltip("%s\nClique: abrir esta música (a que toca continua; Play troca com fade)", s.title.c_str());
        const bool isCur = i == foc;  // a da tela
        const bool isLive = i == cur;  // a que toca
        const bool done = cur >= 0 && i < cur;
        const float dim = done ? 0.55f : 1.0f;
        cl->AddRectFilled(a, b, col(mix(isCur ? T.surf2 : T.surf, lighten(T.surf2, 0.04f), hh)), rr);
        if (isCur) cl->AddRect(a, b, col(kAccent), rr, 0, 2.0f * S);
        else if (isLive && playing) cl->AddRect(a, b, col(kGreen, 0.3f + 0.6f * (0.5f + 0.5f * std::sin(float(ImGui::GetTime()) * 6.2832f))), rr, 0, 2.0f * S);  // a que toca, com outra aberta: borda piscando (~1 s)
        else if (i == selected_) cl->AddRect(a, b, col(kMuted, 0.5f), rr, 0, 1.0f * S);
        char num[8];
        std::snprintf(num, sizeof num, "%d", i + 1);
        ImFont* nf = uiFonts().num28 ? uiFonts().num28 : uiFonts().title;
        const float nw = 30 * S;
        textCentered(cl, nf, ImVec2(a.x + 8 * S + nw / 2, (a.y + b.y) / 2), isCur ? kAccent : alpha(kMuted, dim), num);
        const float tx = a.x + 12 * S + nw, tw = b.x - tx - 10 * S;
        text(cl, uiFonts().title, ImVec2(tx, a.y + 8 * S), alpha(kText, dim), ellipsize(uiFonts().title, s.title, tw).c_str());
        char sub[64];
        const int kk = s.key >= 0 ? ((s.key + s.transpose) % 12 + 12) % 12 : -1;
        std::snprintf(sub, sizeof sub, "%s  \xC2\xB7  %g BPM%s", kk >= 0 ? kKeys[kk] : (e.isClick ? "click" : "?"), s.bpm,
                      isLive && playing ? "  \xC2\xB7  tocando" : "");
        text(cl, uiFonts().mid, ImVec2(tx, b.y - 27 * S), isLive && playing ? kGreen : alpha(lighten(kMuted, 0.1f), dim),
             ellipsize(uiFonts().mid, sub, tw).c_str());
        if (isLive && s.lengthFrames > 0 && engine_) {  // progresso fino com o gradiente da logo (a que toca)
            const float t = float(std::clamp(double(std::max<int64_t>(0, engine_->positionFrames())) / double(s.lengthFrames), 0.0, 1.0));
            const ImVec2 pa(a.x + rr, b.y - 5 * S), pb(b.x - rr, b.y - 2.5f * S);
            cl->AddRectFilled(pa, pb, col(1, 1, 1, 0.08f), 2 * S);
            if (t > 0.002f) hGrad(cl, pa, ImVec2(pa.x + (pb.x - pa.x) * t, pb.y), T.wave0, mix(T.wave0, T.wave1, t), 2 * S);
        }
        focusRing(a, b, rr);
        ImGui::PopID();
    }
    float x = o.x + float(n) * (cw + cg);
    for (size_t k = 0; k < loads_.size(); ++k, x += cw + cg) {  // preparando
        const ImVec2 a(x, o.y), b(x + cw, o.y + ch);
        cl->AddRectFilled(a, b, col(T.surf, 0.7f), rr);
        const ImVec2 sc(a.x + 24 * S, (a.y + b.y) / 2);
        const float a0 = float(ImGui::GetTime()) * 5.0f;
        cl->PathArcTo(sc, 10 * S, a0, a0 + 4.2f, 24);
        cl->PathStroke(col(kAccent), 0, 2.5f * S);
        std::string name = loads_[k].source;
        if (const size_t sl = name.find_last_of("/\\"); sl != std::string::npos) name = name.substr(sl + 1);
        if (std::string cn; loads_[k].source.rfind("click|", 0) == 0) {
            int m, bb;
            bool cnt;
            if (parseClickSource(loads_[k].source, cn, m, bb, cnt)) name = cn;
        }
        text(cl, uiFonts().label, ImVec2(a.x + 44 * S, a.y + 10 * S), kMuted, "preparando…");
        text(cl, uiFonts().title, ImVec2(a.x + 44 * S, a.y + 28 * S), kText, ellipsize(uiFonts().title, toNfc(name), cw - 54 * S).c_str());
    }
    for (size_t k = 0; k < missing_.size(); ++k, x += cw + cg) {  // indisponíveis
        const ImVec2 a(x, o.y), b(x + cw, o.y + ch);
        cl->AddRectFilled(a, b, col(T.surf, 0.6f), rr);
        cl->AddRect(a, b, col(kAmber, 0.35f), rr, 0, 1.2f * S);
        std::string name = missing_[k].stored;
        if (name.rfind("lib:", 0) == 0) name = name.substr(4);
        if (const size_t sl = name.find_last_of("/\\"); sl != std::string::npos) name = name.substr(sl + 1);
        text(cl, uiFonts().label, ImVec2(a.x + 14 * S, a.y + 10 * S), kAmber, "indisponível");
        text(cl, uiFonts().title, ImVec2(a.x + 14 * S, a.y + 28 * S), kMuted, ellipsize(uiFonts().title, toNfc(name), cw - 28 * S).c_str());
    }
    ImGui::SetCursorScreenPos(o);
    ImGui::Dummy(ImVec2(std::max(1.0f, x - o.x - cg), ch));
    ImGui::EndChild();
    if (n == 0 && loads_.empty() && missing_.empty())
        text(dl, uiFonts().title, ImVec2(p0.x + 4 * S, p0.y + h / 2 - 12 * S), kMuted, "Setlist vazia: monte a setlist na aba Setlist");
}

// Próxima seção a partir do estado atual. label: "a seguir", "repete", "pulo agendado · ..."
// Estado da música em foco (a que toca, ou a aberta com um clique enquanto outra toca).
struct ViewState {
    int sec, pend, item;
    bool loop;
    int64_t pos;
    int currentSection() const { return sec; }
    int pendingSection() const { return pend; }
    int currentItem() const { return item; }
    bool isLoopEnabled() const { return loop; }
    int64_t positionFrames() const { return pos; }
};

static int stageNextSection(const palco::Song& s, const ViewState& eng, int pendSec, int quant, std::string& label, bool& scheduled) {
    const int ns = int(s.sections.size());
    const int curSec = eng.currentSection();
    const bool hasSec = curSec >= 0 && curSec < ns;
    int pend = eng.pendingSection();
    if (pend < 0) pend = pendSec;
    scheduled = false;
    label = "a seguir";
    if (pend >= 0 && pend < ns) {
        static const char* q[] = {"pulo agendado  \xC2\xB7  agora", "pulo agendado  \xC2\xB7  no próximo tempo", "pulo agendado  \xC2\xB7  no próximo compasso",
                                  "pulo agendado  \xC2\xB7  no fim da seção"};
        label = q[std::clamp(quant, 0, 3)];
        scheduled = true;
        return pend;
    }
    if (eng.isLoopEnabled() && hasSec) {
        label = "repete";
        return curSec;
    }
    if (!s.order.empty()) {
        const int k = eng.currentItem() + 1;
        return k < int(s.order.size()) ? s.order[size_t(k)] : -1;
    }
    if (hasSec) return curSec + 1 < ns ? curSec + 1 : -1;
    const double posF = double(eng.positionFrames());
    for (int i = 0; i < ns; ++i)
        if (double(s.sectionStart(i)) > posF) return i;
    return -1;
}

void TesterApp::drawStageNow(Entry* e, ImVec2 a, ImVec2 b) {
    const float S = ui();
    const palco_theme::Tokens& T = palco_theme::theme();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad = 24 * S;
    const float x0 = a.x + pad, x1 = b.x - pad;
    float y = a.y + 16 * S;
    const palco::Song* s = e ? e->master.get() : nullptr;
    {
        const std::string head = s ? "Agora  ·  " + s->title : std::string("Agora");
        text(dl, uiFonts().mid, ImVec2(x0, y), kMuted, ellipsize(uiFonts().mid, head, x1 - x0).c_str());
    }
    y += 22 * S;
    if (!s || !engine_) {
        text(dl, uiFonts().stageNext, ImVec2(x0, y + 10 * S), kMuted, "Sem música");
        return;
    }
    const int ns = int(s->sections.size());
    const int curSec = viewSection();
    const palco::Section* sec = curSec >= 0 && curSec < ns ? &s->sections[size_t(curSec)] : nullptr;
    const double posF = double(viewPos());
    const char* nm = sec ? sec->name.c_str() : (posF < 0 ? "Contagem" : "Início");
    const ImVec4 sc = sectionColor(sec ? sec->name : std::string(nm));
    // "a seguir" embaixo, com altura fixa; a seção atual ocupa o que sobra em cima
    const float nextH = std::clamp((b.y - a.y) * 0.30f, 84 * S, 112 * S);
    const ImVec2 na(x0, b.y - pad + 4 * S - nextH), nb(x1, b.y - pad + 4 * S);
    {  // nome da seção: enorme; se não couber, encolhe
        ImFont* f = F(uiFonts().stageName);
        float fs = FS(uiFonts().stageName);
        const float maxH = na.y - y - 76 * S;  // espaço para os blocos e o texto do compasso
        fs = std::min(fs, std::max(36 * S, maxH));
        const float barW = 10 * S;
        const float room = x1 - x0 - barW - 14 * S;
        const float w = f->CalcTextSizeA(fs, FLT_MAX, 0, nm).x;
        if (w > room) fs = std::max(30 * S, fs * room / w);
        const float ty = y + 2 * S;
        dl->AddRectFilled(ImVec2(x0, ty + fs * 0.26f), ImVec2(x0 + barW, ty + fs * 0.88f), col(sc), 3 * S);
        std::string shown = nm;
        if (f->CalcTextSizeA(fs, FLT_MAX, 0, nm).x > room) {  // ainda grande: corta com "…"
            while (shown.size() > 1 && f->CalcTextSizeA(fs, FLT_MAX, 0, (shown + "…").c_str()).x > room) shown.erase(utf8Prev(shown, shown.size()));
            shown += "…";
        }
        dl->AddText(f, fs, ImVec2(x0 + barW + 14 * S, ty - fs * 0.04f), col(kText), shown.c_str());
        y = ty + fs * 1.08f + 6 * S;
        if (ImGui::IsMouseHoveringRect(ImVec2(x0, ty), ImVec2(x1, y)) && sec)
            ImGui::SetTooltip("%s  ·  compassos %d a %d", sec->name.c_str(), sec->startBar, sec->startBar + sec->lengthBars - 1);
    }
    // blocos de compassos da seção (cheios até o atual, na cor da seção) e "compasso 8 de 16 · faltam 8"
    if (sec && s->framesPerBar() > 0) {
        const int len = std::max(1, sec->lengthBars);
        const bool endless = len >= 9000;
        const int barNow = posF >= 0 ? s->barAt(int64_t(posF)) : sec->startBar;
        const int idx = std::clamp(barNow - sec->startBar, 0, len - 1);
        const float bh = 16 * S, bg = 5 * S;
        if (!endless) {
            const float bw = (x1 - x0 + bg) / float(len) - bg;
            if (bw >= 6 * S) {
                const float w = std::min(bw, 46 * S);
                for (int k = 0; k < len; ++k) {
                    const ImVec2 p(x0 + float(k) * (w + bg), y), q(p.x + w, y + bh);
                    dl->AddRectFilled(p, q, col(k <= idx ? sc : T.surf2), 3 * S);
                    if (k == idx) dl->AddRect(p - ImVec2(2 * S, 2 * S), q + ImVec2(2 * S, 2 * S), col(kText, 0.85f), 4 * S, 0, 1.5f * S);
                }
            } else {
                const float t = float(idx + 1) / float(len);
                dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + bh), col(T.surf2), 4 * S);
                dl->AddRectFilled(ImVec2(x0, y), ImVec2(x0 + (x1 - x0) * t, y + bh), col(sc), 4 * S);
            }
        }
        y += bh + 10 * S;
        char bt[96];
        if (endless) std::snprintf(bt, sizeof bt, "compasso %d", idx + 1);
        else std::snprintf(bt, sizeof bt, "compasso %d de %d  \xC2\xB7  faltam %d", idx + 1, len, len - idx - 1);
        text(dl, uiFonts().num28 ? uiFonts().num28 : uiFonts().title, ImVec2(x0, y), lighten(kMuted, 0.1f), bt);
    }
    // a seguir
    std::string lab, nextName;
    bool sched = false;
    const int cur = viewSong();
    const int next = stageNextSection(*s, ViewState{viewSection(), viewPending(), viewItem(), viewLoop(), viewPos()}, pendingSong_ == cur ? pendingSec_ : -1, quantize_, lab, sched);
    if (next >= 0) nextName = s->sections[size_t(next)].name;
    else if (cur + 1 < int(songs_.size())) {
        lab = "próxima música";
        nextName = songs_[size_t(cur + 1)].master->title;
    } else nextName = "fim da setlist";
    const float rr = T.rSmall * S + 2 * S;
    dl->AddRectFilled(na, nb, col(sched ? mix(T.surf, T.accent, 0.10f) : T.surf), rr);
    if (sched) {
        const float pulse = 0.55f + 0.45f * std::sin(float(ImGui::GetTime()) * 9.0f);
        dl->AddRect(na, nb, col(kAccent, pulse), rr, 0, 2.0f * S);
    }
    text(dl, uiFonts().mid, ImVec2(na.x + 16 * S, na.y + 12 * S), sched ? kAccent : kMuted, lab.c_str());
    {
        const ImVec4 ncol = next >= 0 ? sectionColor(nextName) : kText;
        ImFont* f = F(uiFonts().stageNext);
        float fs = std::min(FS(uiFonts().stageNext), nextH - 44 * S);
        const float room = nb.x - na.x - 32 * S;
        const float w = f->CalcTextSizeA(fs, FLT_MAX, 0, nextName.c_str()).x;
        if (w > room) fs = std::max(20 * S, fs * room / w);
        std::string shown = nextName;
        while (shown.size() > 1 && f->CalcTextSizeA(fs, FLT_MAX, 0, shown.c_str()).x > room) shown.erase(utf8Prev(shown, shown.size()));
        const ImVec4 tc = next >= 0 ? (T.secDarkText ? ncol : lighten(ncol, 0.18f)) : (cur + 1 < int(songs_.size()) ? kText : kMuted);
        dl->AddText(f, fs, ImVec2(na.x + 16 * S, nb.y - 12 * S - fs), col(tc), shown.c_str());
    }
}

void TesterApp::drawStageClock(Entry* e, ImVec2 a, ImVec2 b) {
    const float S = ui();
    const palco_theme::Tokens& T = palco_theme::theme();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad = 24 * S;
    const float x0 = a.x + pad, x1 = b.x - pad;
    text(dl, uiFonts().mid, ImVec2(x0, a.y + 16 * S), kMuted, "Tempo da música");
    const palco::Song* s = e ? e->master.get() : nullptr;
    const double pos = s && engine_ ? double(viewPos()) : 0;
    const std::string now = s ? fmtTime(std::max(0.0, pos) / s->sampleRate) : "0:00";
    const bool endless = s && !s->sections.empty() && s->sections.back().lengthBars >= 9000;
    char of[64];
    if (!s) std::snprintf(of, sizeof of, "sem música");
    else if (endless) std::snprintf(of, sizeof of, "sem fim");
    else std::snprintf(of, sizeof of, "de %s", fmtTime(double(s->lengthFrames) / s->sampleRate).c_str());
    const float boxH = std::clamp((b.y - a.y) * 0.30f, 84 * S, 112 * S);
    const float boxY = b.y - pad + 4 * S - boxH;
    {  // tempo enorme (dígitos tabulares), centralizado entre o rótulo e as caixinhas
        ImFont* f = F(uiFonts().numHuge);
        ImFont* f2 = uiFonts().num28 ? uiFonts().num28 : uiFonts().title;
        float fs = FS(uiFonts().numHuge);
        const float top = a.y + 40 * S;
        const float room = boxY - top - FS(f2) - 14 * S;
        fs = std::min(fs, std::max(40 * S, room));
        const float tw = f->CalcTextSizeA(fs, FLT_MAX, 0, "88:88").x;
        if (tw > x1 - x0) fs *= (x1 - x0) / tw;
        const float blockH = fs + FS(f2) + 2 * S;
        const float ty = top + std::max(0.0f, (boxY - top - 8 * S - blockH) / 2);
        dl->AddText(f, fs, ImVec2(x0 - fs * 0.03f, ty), col(pos < 0 ? kAccent : kText), pos < 0 ? "0:00" : now.c_str());
        text(dl, f2, ImVec2(x0, ty + fs + 2 * S), pos < 0 ? kAccent : kMuted, pos < 0 ? "contagem" : of);
    }
    if (!s || !engine_) return;
    // caixinhas: BPM · tom (pad) · compasso/click
    const float g = 10 * S;
    const float bw = (x1 - x0 - 2 * g) / 3;
    const float rr = T.rSmall * S + 2 * S;
    auto box = [&](int k, const char* val, const char* cap, const ImVec4& vc) {
        const ImVec2 p(x0 + float(k) * (bw + g), boxY), q(p.x + bw, b.y - pad + 4 * S);
        dl->AddRectFilled(p, q, col(T.surf), rr);
        ImFont* big = F(uiFonts().num48);
        float fs = std::min(FS(uiFonts().num48), q.y - p.y - 40 * S);
        const float w = big->CalcTextSizeA(fs, FLT_MAX, 0, val).x;
        if (w > bw - 24 * S) fs *= (bw - 24 * S) / w;
        dl->AddText(big, fs, ImVec2(p.x + 14 * S, p.y + 8 * S), col(vc), val);
        text(dl, uiFonts().mid, ImVec2(p.x + 14 * S, q.y - 26 * S), kMuted, ellipsize(uiFonts().mid, cap, bw - 24 * S).c_str());
        return q;
    };
    char v[32], c[64];
    std::snprintf(v, sizeof v, "%g", std::round(s->bpm * 10) / 10);
    box(0, v, s->tempoPct ? "BPM (ajustado)" : "BPM", s->tempoPct ? kAmber : kText);
    const int songK = s->key >= 0 ? ((s->key + s->transpose) % 12 + 12) % 12 : -1;
    const int padK = std::clamp(engine_->padKeyNow(), 0, 11);
    std::snprintf(v, sizeof v, "%s", songK >= 0 ? kKeys[songK] : "?");
    std::snprintf(c, sizeof c, "tom  \xC2\xB7  pad %s%s", kKeys[padK], engine_->isPadEnabled() ? " ligado" : "");
    box(1, v, c, s->transpose ? kAmber : kText);
    std::snprintf(v, sizeof v, "%d/4", s->beatsPerBar);
    std::snprintf(c, sizeof c, "%s", s->generateClick ? "click do app" : "click do VS");
    const ImVec2 q3 = box(2, v, c, kText);
    // tempos do compasso: bolinhas acendendo no tempo atual
    if (pos >= 0 && s->framesPerBar() > 0) {
        const int64_t f = int64_t(pos);
        const int bar = s->barAt(f);
        const int beat = int(s->beatAt(f) - s->barToBeat(bar));
        const int n = std::clamp(s->beatsPerBar, 1, 12);
        const float rr2 = 5 * S, sp = 14 * S;
        const float cx = q3.x - 14 * S - rr2 - float(n - 1) * sp;
        const float cy = boxY + 24 * S;
        for (int k = 0; k < n; ++k)
            dl->AddCircleFilled(ImVec2(cx + float(k) * sp, cy), rr2,
                                col(k == beat && viewPlaying() ? (k == 0 ? kAccent : kText) : alpha(kMuted, 0.35f)), 16);
    }
}

// Faixa de seções (blocos altos, largura proporcional) + onda baixa com o trecho tocado no gradiente da logo.
void TesterApp::drawStageSections(Entry& e, ImVec2 a, ImVec2 b) {
    const float S = ui();
    const palco_theme::Tokens& T = palco_theme::theme();
    const palco::Song& s = *e.master;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!engine_) return;
    struct Blk { int item, sec; int64_t fa, fb, v; };
    std::vector<Blk> blks;
    int64_t total = 0;
    const std::vector<int> order = viewOriginal_ ? std::vector<int>() : s.order;
    const bool arr = !order.empty();
    if (arr) {
        for (const ArrSeg& g : arrangementSegs(s, order, total)) blks.push_back({g.item, g.section, g.a, g.b, g.v});
    } else {
        total = std::max<int64_t>(1, s.lengthFrames);
        for (int i = 0; i < int(s.sections.size()); ++i) blks.push_back({i, i, s.sectionStart(i), s.sectionEnd(i), s.sectionStart(i)});
    }
    if (total <= 0) return;
    const float w = b.x - a.x;
    auto X = [&](double v) { return a.x + float(std::clamp(v / double(total), 0.0, 1.0)) * w; };
    const bool playing = viewPlaying();
    const int64_t pos = std::max<int64_t>(0, viewPos());
    const int curSec = viewSection();
    const int curItem = viewItem();
    double vpos = double(pos);
    int curBlk = -1;
    for (size_t i = 0; i < blks.size(); ++i) {
        const bool on = arr ? blks[i].item == curItem : blks[i].sec == curSec;
        if (on) {
            curBlk = int(i);
            if (arr) vpos = double(blks[i].v) + double(std::clamp(pos, blks[i].fa, blks[i].fb) - blks[i].fa);
        }
    }
    const float xp = X(vpos);
    const int cur = viewSong();
    const int pend = arr ? viewPendingItem()
                         : (viewPending() >= 0 ? viewPending() : (pendingSong_ == cur ? pendingSec_ : -1));
    const float blkH = 44 * S;
    const ImVec2 ba(a.x, a.y), bb(b.x, a.y + blkH);
    const float waveY0 = bb.y + 8 * S, waveY1 = std::min(b.y - 22 * S, waveY0 + 40 * S);
    ImGui::SetCursorScreenPos(a);
    ImGui::InvisibleButton("stagesec", ImVec2(w, waveY1 - a.y));
    const bool hov = ImGui::IsItemHovered();
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const ImVec2 m = ImGui::GetMousePos();
    const ImVec4 cardC = cardFlat();
    const float rr = std::min(T.rSmall * S, 8 * S);
    const float pulse = 0.5f + 0.5f * std::sin(float(ImGui::GetTime()) * 9.0f);
    int hoverBlk = -1;
    for (size_t i = 0; i < blks.size(); ++i) {
        const Blk& g = blks[i];
        const float x0 = X(double(g.v)), x1 = X(double(g.v + (g.fb - g.fa)));
        const bool isPre = g.item < 0;
        const std::string name = g.sec >= 0 ? s.sections[size_t(g.sec)].name : std::string("Contagem");
        const ImVec4 c = sectionColor(name);
        const bool on = int(i) == curBlk;
        const bool done = !on && x1 <= xp + 0.5f;
        const bool sched = !isPre && (arr ? g.item == pend : g.sec == pend);
        const ImVec2 p(x0 + 1.5f * S, ba.y), q(std::max(x0 + 3 * S, x1 - 1.5f * S), bb.y);
        const ImVec4 fill = on ? c : mix(cardC, c, done ? T.secDim * 0.7f : T.secDim);
        dl->AddRectFilled(p, q, col(fill), rr);
        if (on) dl->AddRect(p - ImVec2(1 * S, 1 * S), q + ImVec2(1 * S, 1 * S), col(1, 1, 1, 0.95f), rr + 1 * S, 0, 2.0f * S);
        else if (sched) dl->AddRect(p - ImVec2(1 * S, 1 * S), q + ImVec2(1 * S, 1 * S), col(kAccent, 0.4f + 0.6f * pulse), rr + 1 * S, 0, 2.0f * S);
        const bool loopIcon = on && viewLoop() && q.x - p.x > 70 * S;
        if (loopIcon) icon(dl, kIcoRepeat, IconLoop, ImVec2(q.x - 14 * S, (p.y + q.y) / 2), T.secDarkText ? kDarkText : kText, false, true);
        const float room = q.x - p.x - 14 * S - (loopIcon ? 22 * S : 0);
        ImFont* f = uiFonts().title;
        std::string t = name;
        if (textSize(f, t.c_str()).x > room) t = abbrevSection(name);
        if (textSize(f, t.c_str()).x > room) {
            f = uiFonts().mid;
            t = sectionCode(name);
        }
        if (textSize(f, t.c_str()).x <= room) {
            const ImVec4 tc = on ? (T.secDarkText ? kDarkText : ImVec4(1, 1, 1, 1)) : done ? kMuted : lighten(kMuted, 0.35f);
            text(dl, f, ImVec2(p.x + 8 * S, (p.y + q.y - FS(f)) / 2 - 1 * S), tc, t.c_str());
        }
        if (m.x >= x0 && m.x < x1 && m.y >= ba.y && m.y <= bb.y) hoverBlk = int(i);
    }
    // onda baixa: tocado com o gradiente da logo, o resto em cinza
    const float mid = (waveY0 + waveY1) / 2, amp = (waveY1 - waveY0) * 0.48f;
    dl->AddRectFilled(ImVec2(a.x, waveY0), ImVec2(b.x, waveY1), col(0, 0, 0, 0.18f), rr);
    if (!e.overview.empty() && s.lengthFrames > 0) {
        const int n = int(e.overview.size());
        const float step = (T.waveThin ? 3.0f : 2.0f) * S, bw = (T.waveThin ? 1.0f : 1.4f) * S;
        size_t si = 0;
        for (float x = a.x + 1 * S; x < b.x - 1 * S; x += step) {
            double real = double(x - a.x) / w * double(total);
            if (arr && !blks.empty()) {
                const double v = real;
                while (si + 1 < blks.size() && double(blks[si].v + (blks[si].fb - blks[si].fa)) <= v) ++si;
                real = double(blks[si].fa) + (v - double(blks[si].v));
            }
            const int k = std::clamp(int(real / double(s.lengthFrames) * n), 0, n - 1);
            const float h = std::max(0.75f * S, e.overview[size_t(k)] * amp);
            const bool played = x <= xp;
            const ImVec4 c = played ? mix(T.wave0, T.wave1, xp > a.x ? (x - a.x) / (xp - a.x) : 0.0f) : alpha(kMuted, 0.45f);
            dl->AddRectFilled(ImVec2(x, mid - h), ImVec2(x + bw, mid + h), col(c));
        }
    } else if (s.framesPerBar() > 0) {  // só click: um traço por compasso
        const double fpb = s.framesPerBar();
        const float ppb = float(double(w) * fpb / double(total));
        int every = 1;
        while (ppb * float(every) < 6 * S && every < 4096) every *= 2;
        for (double f = double(s.gridOffset); f < double(total); f += fpb * every) {
            const float x = X(f);
            dl->AddLine(ImVec2(x, mid - amp * 0.6f), ImVec2(x, mid + amp * 0.6f), col(x <= xp ? T.wave0 : alpha(kMuted, 0.45f)), 1.5f * S);
        }
    }
    // cabeça de leitura vermelha
    dl->AddLine(ImVec2(xp, ba.y - 4 * S), ImVec2(xp, waveY1 + 2 * S), col(kRedSys), 2.0f * S);
    dl->AddTriangleFilled(ImVec2(xp - 6 * S, ba.y - 10 * S), ImVec2(xp + 6 * S, ba.y - 10 * S), ImVec2(xp, ba.y - 2 * S), col(kRedSys));
    {
        const std::string tot = fmtTime(double(total) / s.sampleRate);
        const std::string nw = fmtTime(vpos / s.sampleRate);
        const float ly = waveY1 + 4 * S;
        text(dl, uiFonts().label, ImVec2(a.x, ly), kMuted, nw.c_str());
        text(dl, uiFonts().label, ImVec2(b.x - textSize(uiFonts().label, tot.c_str()).x, ly), kMuted, tot.c_str());
        const char* hint = playing ? "toque numa seção para pular  ·  toque de novo para cancelar" : "toque numa seção ou na onda para posicionar";
        textCentered(dl, uiFonts().label, ImVec2((a.x + b.x) / 2, ly + FS(uiFonts().label) / 2), kMuted, hint);
    }
    // interação (mesmas regras do layout Completo): tocando, só os blocos pulam (clicar de novo cancela);
    // parado, o bloco posiciona no início da seção e a onda em qualquer ponto.
    const double vAt = std::clamp(double(m.x - a.x) / double(w), 0.0, 1.0) * double(total);
    int at = -1;
    for (size_t i = 0; i < blks.size(); ++i)
        if (vAt >= double(blks[i].v) && vAt < double(blks[i].v + (blks[i].fb - blks[i].fa))) at = int(i);
    if (hov && at >= 0) {
        const Blk& g = blks[size_t(at)];
        if (g.item < 0) ImGui::SetTooltip("Contagem");
        else {
            const auto& sec = s.sections[size_t(g.sec)];
            const char* act = playing ? (hoverBlk >= 0 ? (g.item == pend || (!arr && g.sec == pend) ? "Clique: cancelar o pulo" : "Clique: pular para esta seção")
                                                       : "Tocando, só os blocos das seções pulam")
                                      : (hoverBlk >= 0 ? "Clique: ir para o início desta seção" : "Clique: ir para este ponto");
            ImGui::SetTooltip("%s  ·  %d compassos\n%s", sec.name.c_str(), sec.lengthBars, act);
        }
    }
    if (clicked && at >= 0) {
        const Blk& g = blks[size_t(at)];
        if (playing) {
            if (hoverBlk >= 0 && g.item >= 0) {
                const bool isPend = arr ? g.item == pend : g.sec == pend;
                if (!arr && g.sec == curSec && viewLoop()) {
                    engine_->setLoopSection(false);  // repetir ligado: clicar na atual desliga
                } else if (isPend) {
                    engine_->cancelJump();
                    pendingSec_ = -1;
                } else {
                    viewJump(g.item, Quantize(quantize_));
                    if (!arr && quantize_ != 0) {
                        pendingSec_ = g.sec;
                        pendingSong_ = cur;
                        pendingAt_ = ImGui::GetTime();
                    }
                }
            }
        } else if (arr) {
            if (g.item >= 0) viewSeekItem(g.item, hoverBlk >= 0 ? g.fa : g.fa + int64_t(vAt - double(g.v)));
        } else if (hoverBlk >= 0) {
            viewJump(g.sec, Quantize(quantize_));
        } else {
            viewSeek(int64_t(vAt));
        }
    }
    // o pulo agendado some quando acontece, se a música parar ou mudar
    if (pendingSec_ >= 0 && !arr) {
        const double fpb = s.framesPerBar();
        const bool landed = pendingSec_ < int(s.sections.size()) && curSec == pendingSec_ && double(pos) >= double(s.sectionStart(pendingSec_)) &&
                            double(pos) < double(s.sectionStart(pendingSec_)) + fpb;
        if (landed || !playing || cur != pendingSong_ || ImGui::GetTime() - pendingAt_ > 120) pendingSec_ = -1;
    }
}

// Rodapé do modo Palco: transporte (anterior, PLAY grande, próxima), blocos PAD/CLICK/Repetir/Parar no fim/Fade
// e o mixer de grupos em barras horizontais (Click, Guia, Banda, Pad, Master).
void TesterApp::drawStageFooter(ImVec2 a, ImVec2 b) {
    const float S = ui();
    const palco_theme::Tokens& T = palco_theme::theme();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cy = (a.y + b.y) / 2;
    const bool playing = engine_ && engine_->isPlaying();
    float x = a.x + 20 * S;
    const float rS = 26 * S, rP = std::min(38 * S, (b.y - a.y) / 2 - 8 * S);
    if (roundButton("sprev", ImVec2(x + rS, cy), rS, kIcoPrev, IconPrev, false, kAccent, "Música anterior", false, true) && engine_) engine_->previousSong();
    x += rS * 2 + 16 * S;
    {
        const ImVec2 c(x + rP, cy);
        ImGui::SetCursorScreenPos(c - ImVec2(rP, rP));
        const bool pressed = ImGui::InvisibleButton("splay", ImVec2(rP * 2, rP * 2));
        const bool hovered = ImGui::IsItemHovered();
        const bool cueing = playing && cue_.load() >= 0;
        drawPlayDisc(dl, c, rP, playing && !cueing, anim(ImGui::GetItemID(), hovered));
        focusRing(c - ImVec2(rP, rP), c + ImVec2(rP, rP), rP);
        if (hovered) playTooltip();
        if (pressed) togglePlay();
    }
    x += rP * 2 + 16 * S;
    if (roundButton("snext", ImVec2(x + rS, cy), rS, kIcoNext, IconNext, false, kAccent, "Próxima música", false, true) && engine_) engine_->nextSong();
    x += rS * 2 + 20 * S;
    dl->AddLine(ImVec2(x, a.y + 18 * S), ImVec2(x, b.y - 18 * S), col(kLine), 1.0f);
    x += 18 * S;
    // blocos (os mesmos do topo do layout Completo, com as caixas do tom do pad e do click)
    const float bgap = 6 * S, bw = 60 * S, bh = std::min(58 * S, b.y - a.y - 24 * S);
    drawSongBlocks(dl, x, std::floor(cy - bh / 2), bw, bh, bgap);
    x += 5 * bw + 4 * bgap + 18 * S;
    dl->AddLine(ImVec2(x, a.y + 18 * S), ImVec2(x, b.y - 18 * S), col(kLine), 1.0f);
    x += 20 * S;
    // mixer de grupos
    struct G { const char* name; float* db; ImVec4 c; const LevelMeter* m; };
    const G gs[] = {{"Click", &busDb_[palco::BusClick], busColor(palco::BusClick), &busMeters_[palco::BusClick]},
                    {"Guia", &busDb_[palco::BusGuide], busColor(palco::BusGuide), &busMeters_[palco::BusGuide]},
                    {"Banda", &busDb_[palco::BusBand], busColor(palco::BusBand), &busMeters_[palco::BusBand]},
                    {"Pad", &busDb_[palco::BusPad], busColor(palco::BusPad), &busMeters_[palco::BusPad]},
                    {"Master", &masterDb_, kAccent, &masterMeter_}};
    const float right = b.x - 22 * S;
    const float mg = 18 * S;
    const float colW = (right - x - 4 * mg) / 5;
    if (colW < 60 * S) return;
    for (int k = 0; k < 5; ++k) {
        const G& g = gs[k];
        const float gx = x + float(k) * (colW + mg);
        const float ty = cy - 22 * S;
        ImGui::PushID(k + 900);
        ImGui::SetCursorScreenPos(ImVec2(gx - 4 * S, ty - 6 * S));
        ImGui::InvisibleButton("gf", ImVec2(colW + 8 * S, 54 * S));
        const bool hv = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
        const float tx0 = gx, tx1 = gx + colW;
        const float trackY = cy + 6 * S, trackH = 10 * S;
        bool changed = false;
        bool* rst = ImGui::GetStateStorage()->GetBoolRef(ImGui::GetID("rst"), false);  // depois do clique duplo: ignora o arraste até soltar
        if (!act) *rst = false;
        if (act && !*rst && !ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            const float nd = faderDb((ImGui::GetMousePos().x - tx0) / (tx1 - tx0));
            const float sn = std::fabs(nd) < 0.6f ? 0.0f : nd;  // encaixa no 0 dB
            if (sn != *g.db) {
                *g.db = sn;
                changed = true;
            }
        }
        if (hv && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            *g.db = 0;
            *rst = true;
            changed = true;
        }
        if (hv && ImGui::GetIO().MouseWheel != 0) {
            *g.db = std::clamp(*g.db + ImGui::GetIO().MouseWheel * (ImGui::GetIO().KeyCtrl ? 0.1f : 1.0f), kFaderMin, kFaderMax);
            changed = true;
        }
        if (changed) applyBusGains();
        if (hv && !act) ImGui::SetTooltip("%s\nArraste ou use a rodinha do mouse\nClique duplo: 0 dB", g.name);
        const bool off = faderIsOff(*g.db);
        dl->AddCircleFilled(ImVec2(gx + 5 * S, ty + FS(uiFonts().mid) / 2 + 1 * S), 4.5f * S, col(off ? alpha(g.c, 0.35f) : g.c), 16);
        text(dl, uiFonts().mid, ImVec2(gx + 16 * S, ty), off ? kMuted : kText, g.name);
        char val[24];
        if (off) std::snprintf(val, sizeof val, "-\xE2\x88\x9E");
        else if (std::fabs(*g.db) < 0.05f) std::snprintf(val, sizeof val, "0 dB");
        else std::snprintf(val, sizeof val, "%+.1f dB", double(*g.db));
        text(dl, uiFonts().mid, ImVec2(tx1 - textSize(uiFonts().mid, val).x, ty), off ? kAmber : lighten(kMuted, 0.25f), val);
        // trilho + preenchimento até o valor + capa
        const float t = faderPos(*g.db);
        const ImVec2 ta(tx0, trackY), tb(tx1, trackY + trackH);
        dl->AddRectFilled(ta, tb, col(T.surf2), trackH / 2);
        const float fx = tx0 + (tx1 - tx0) * t;
        if (t > 0.005f) {
            if (T.faderLogo) hGrad(dl, ta, ImVec2(fx, tb.y), T.wave0, mix(T.wave0, T.wave1, t), trackH / 2);
            else dl->AddRectFilled(ta, ImVec2(fx, tb.y), col(off ? alpha(g.c, 0.3f) : g.c), trackH / 2);
        }
        const float x0db = tx0 + (tx1 - tx0) * faderPos(0);
        dl->AddLine(ImVec2(x0db, tb.y + 3 * S), ImVec2(x0db, tb.y + 7 * S), col(kMuted, 0.7f), 1.0f);
        const float kr = (hv || act ? 9.0f : 8.0f) * S;
        const ImVec2 kc(fx, (ta.y + tb.y) / 2);
        if (T.faderMetal) {  // capa metálica
            gradCircle(dl, kc, kr, ImVec4(0.93f, 0.92f, 0.90f, 1), ImVec4(0.55f, 0.53f, 0.50f, 1));
            dl->AddCircle(kc, kr, col(0, 0, 0, 0.5f), 24, 1.0f);
            dl->AddLine(ImVec2(kc.x, kc.y - kr * 0.55f), ImVec2(kc.x, kc.y + kr * 0.55f), col(0, 0, 0, 0.45f), 1.5f * S);
        } else {
            dl->AddCircleFilled(kc, kr, col(T.text), 24);
            dl->AddCircle(kc, kr, col(0, 0, 0, 0.35f), 24, 1.0f);
        }
        if (g.m) {  // nível: linha fina embaixo do trilho
            const float lv = std::clamp((g.m->db + 54.0f) / 54.0f, 0.0f, 1.0f);
            if (lv > 0.01f)
                dl->AddRectFilled(ImVec2(tx0, tb.y + 9 * S), ImVec2(tx0 + (tx1 - tx0) * lv, tb.y + 11 * S),
                                  col(g.m->db > -3 ? kRed : g.m->db > -12 ? kAmber : kGreen, 0.8f), 1 * S);
        }
        if (hv) ImGui::SetTooltip("%s: %s\nArraste para ajustar  ·  rodinha: ±1 dB  ·  clique duplo: 0 dB", g.name, val);
        ImGui::PopID();
    }
}

// ---- Aviso de atualização ----
bool TesterApp::updateAvailable() const {
    std::lock_guard<std::mutex> lk(upd_->m);
    return (upd_->phase == 2 || upd_->phase == 3 || upd_->phase == 5) && upd_->info.ok && upd_->info.newer;
}

void TesterApp::startUpdateCheck(bool manual) {
    {
        std::lock_guard<std::mutex> lk(upd_->m);
        if (upd_->phase == 1 || upd_->phase == 3) return;
        upd_->phase = 1;
        upd_->manual = manual;
        upd_->error.clear();
    }
    auto sh = upd_;
    std::thread([sh]() {
        updater::Info r = updater::check();
        std::lock_guard<std::mutex> lk(sh->m);
        sh->info = r;
        sh->phase = 2;
        if (!r.ok) sh->error = r.error;
    }).detach();
}

void TesterApp::startUpdateDownload() {
    updater::Info info;
    {
        std::lock_guard<std::mutex> lk(upd_->m);
        if (upd_->phase == 3) return;
        info = upd_->info;
        upd_->phase = 3;
        upd_->progress = 0;
        upd_->error.clear();
        upd_->cancel = false;
    }
    auto sh = upd_;
    std::thread([sh, info]() {
        std::string file, err;
        bool ok = updater::download(info, file, [sh](double p) {
            std::lock_guard<std::mutex> lk(sh->m);
            sh->progress = p;
            return !sh->cancel.load();
        }, err);
        if (ok) ok = updater::launchInstaller(file, err);
        std::lock_guard<std::mutex> lk(sh->m);
        sh->phase = ok ? 4 : 5;
        if (!ok) sh->error = sh->cancel.load() ? "" : err;
    }).detach();
}

// Popup "Nova versão": o que muda e o botão Atualizar agora. Nunca abre sozinho (o show não é interrompido).
void TesterApp::drawUpdate() {
    const float S = ui();
    int phase;
    bool manual;
    {
        std::lock_guard<std::mutex> lk(upd_->m);
        phase = upd_->phase;
        manual = upd_->manual;
        if (phase == 2 && manual) {  // consulta pedida no botão: mostra o resultado
            upd_->manual = false;
            openUpdate_ = true;
        }
    }
    if (openUpdate_) {
        openUpdate_ = false;
        ImGui::OpenPopup("atualizacao");
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos + vp->WorkSize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(520 * S, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22 * S, 20 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    if (!ImGui::BeginPopup("atualizacao")) {
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        return;
    }
    updater::Info info;
    double progress;
    std::string error;
    {
        std::lock_guard<std::mutex> lk(upd_->m);
        info = upd_->info;
        phase = upd_->phase;
        progress = upd_->progress;
        error = upd_->error;
    }
    const bool playing = engine_ && engine_->isPlaying();
    std::error_code ec;
    const bool unsaved = fs::exists(fs::u8path(flagPath()), ec);
    ImGui::PushFont(F(uiFonts().title));
    ImGui::TextUnformatted(info.ok && info.newer ? "Nova versão do Palco" : "Atualizações");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4 * S));
    if (phase == 1) {
        ImGui::TextColored(kMuted, "Procurando…");
    } else if (!info.ok) {
        ImGui::TextColored(kAmber, "Não consegui consultar agora (%s). Confira a internet e tente de novo.", error.c_str());
    } else if (!info.newer) {
        ImGui::TextColored(kGreen, "Você já está na versão mais nova (%s).", updater::currentVersion().c_str());
    } else {
        ImGui::Text("Versão %s disponível (você usa a %s).", info.version.c_str(), updater::currentVersion().c_str());
        if (!info.notes.empty()) {
            ImGui::Dummy(ImVec2(0, 4 * S));
            ImGui::BeginChild("updnotes", ImVec2(0, 110 * S), ImGuiChildFlags_Borders);
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(kMuted, "%s", info.notes.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndChild();
        }
        ImGui::Dummy(ImVec2(0, 4 * S));
        ImGui::PushTextWrapPos(0);
#ifdef _WIN32
        ImGui::TextColored(kMuted, "O Palco baixa o instalador, fecha, atualiza e abre de novo. Suas músicas, setlists e configurações ficam como estão.");
#else
        ImGui::TextColored(kMuted, "O Palco baixa o instalador e o abre: arraste o Palco para Aplicativos (substituir). Suas músicas, setlists e configurações ficam como estão.");
#endif
        ImGui::PopTextWrapPos();
        if (phase == 3) {
            ImGui::Dummy(ImVec2(0, 6 * S));
            ImGui::ProgressBar(float(progress), ImVec2(-1, 0), "Baixando…");
        } else if (phase == 4) {
            ImGui::Dummy(ImVec2(0, 6 * S));
            ImGui::TextColored(kGreen, "Instalador aberto. O Palco vai fechar e abrir de novo na versão nova.");
        } else if (!error.empty()) {
            ImGui::Dummy(ImVec2(0, 6 * S));
            ImGui::TextColored(kAmber, "Não deu certo: %s", error.c_str());
        }
        if (playing) {
            ImGui::Dummy(ImVec2(0, 4 * S));
            ImGui::TextColored(kAmber, "Pare a música antes de atualizar.");
        } else if (unsaved) {
            ImGui::Dummy(ImVec2(0, 4 * S));
            ImGui::TextColored(kAmber, "Há um arranjo não salvo: salve ou descarte antes de atualizar.");
        }
    }
    ImGui::Dummy(ImVec2(0, 10 * S));
    if (info.ok && info.newer && phase != 4) {
        const bool canGo = phase != 3 && !playing && !unsaved;
        ImGui::BeginDisabled(!canGo);
        const char* label = info.assetUrl.empty() ? "Abrir página da versão" : "Atualizar agora";
        if (button(label, BtnPrimary, ImVec2(180 * S, 0), "Baixa e instala a versão nova")) {
            if (info.assetUrl.empty()) platform::openPath(info.pageUrl);
            else startUpdateDownload();
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0, 10 * S);
    }
    if (button(phase == 3 ? "Cancelar" : "Fechar", BtnSecondary, ImVec2(120 * S, 0), nullptr)) {
        if (phase == 3) upd_->cancel = true;
        else ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

// Aparência: tema (cores e acabamento) e layout da tela Ao vivo. Aplica na hora e salva no config.
// ---------------- Conta e licença (modelo "tipo Waves") ----------------

void TesterApp::drawAccountPanel(float width) {
    const float S = ui();
    const auto& inf = account_.info();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
    if (!account_.configured()) {
        ImGui::TextColored(kMuted, "Esta versão do Palco abre sem conta.");
        ImGui::PopTextWrapPos();
        return;
    }
    if (account_.loggedIn()) {
        ImGui::TextColored(kText, "Conta: %s", account_.email().c_str());
        if (inf.ok && inf.pro) {
            const int64_t left = (inf.expires - int64_t(std::time(nullptr))) / 86400;
            ImGui::TextColored(kGreen, "Este computador está ativado (%s).", inf.plan == "cortesia" ? "acesso de teste" : "Palco Pro");
            ImGui::TextColored(kMuted, "Funciona sem internet por mais %lld dia(s); o Palco renova sozinho quando houver internet.", (long long)std::max<int64_t>(0, left));
        } else {
            ImGui::TextColored(kAmber, "%s", inf.why.empty() ? "Este computador ainda não está ativado." : inf.why.c_str());
        }
        ImGui::Dummy(ImVec2(0, 4 * S));
        const bool busy = account_.busy();
        if (button("Renovar agora", BtnSecondary, ImVec2(150 * S, 0), "Pede uma licença nova à nuvem") && !busy) account_.refresh();
        ImGui::SameLine(0, 10 * S);
        if (button("Meus computadores", BtnSecondary, ImVec2(180 * S, 0), "Abre o site para ver e remover computadores")) platform::openPath(account_.devicesUrl());
        ImGui::SameLine(0, 10 * S);
        if (button("Desativar este computador", BtnDanger, ImVec2(230 * S, 0), "Libera a vaga na conta para usar em outro computador") && !busy)
            account_.deactivate();
    } else {
        ImGui::TextColored(kMuted, "Entre com o e-mail da sua conta. Mandamos um código de 6 números.");
        ImGui::Dummy(ImVec2(0, 4 * S));
        const bool busy = account_.busy();
        if (!account_.codeSent()) {
            textField("##accemail", "seu@email.com", accEmail_, sizeof accEmail_, std::min(width, 360 * S));
            ImGui::SameLine(0, 10 * S);
            if (button("Enviar código", BtnPrimary, ImVec2(150 * S, 0)) && !busy) account_.requestCode(accEmail_);
        } else {
            ImGui::TextColored(kMuted, "%s", account_.email().c_str());
            textField("##acccode", "código de 6 números", accCode_, sizeof accCode_, 220 * S);
            ImGui::SameLine(0, 10 * S);
            if (button("Entrar", BtnPrimary, ImVec2(120 * S, 0)) && !busy) account_.verifyCode(accCode_);
            ImGui::SameLine(0, 10 * S);
            if (button("Trocar e-mail", BtnSecondary, ImVec2(150 * S, 0)) && !busy) {
                account_.resetCode();
                accCode_[0] = 0;
            }
        }
    }
    if (!account_.message().empty()) {
        ImGui::Dummy(ImVec2(0, 6 * S));
        ImGui::TextColored(account_.messageIsError() ? kAmber : kMuted, "%s", account_.message().c_str());
    }
    ImGui::PopTextWrapPos();
}

void TesterApp::drawAccount() {
    const float S = ui();
    if (locked_.load() && !ImGui::IsPopupOpen("conta")) ImGui::OpenPopup("conta");
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos + vp->WorkSize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(560 * S, vp->WorkSize.x - 40 * S), 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(26 * S, 24 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    if (ImGui::BeginPopupModal("conta", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize)) {
        if (!locked_.load()) {
            ImGui::CloseCurrentPopup();
        } else {
            ImGui::PushFont(F(uiFonts().title));
            ImGui::TextUnformatted("Entrar no Palco");
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(0, 6 * S));
            drawAccountPanel(508 * S);
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

void TesterApp::drawAppearance() {
    const float S = ui();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos + vp->WorkSize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22 * S, 20 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    if (!ImGui::BeginPopup("aparencia")) {
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        if (firstLook_ && appearanceShown_) {  // fechou a escolha da primeira abertura: grava (não pergunta de novo)
            firstLook_ = false;
            saveSettings();
        }
        return;
    }
    appearanceShown_ = true;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushFont(F(uiFonts().title));
    ImGui::TextUnformatted(firstLook_ ? "Escolha o seu visual" : "Aparência");
    ImGui::PopFont();
    if (firstLook_) ImGui::TextColored(kMuted, "Clique num tema para ver na hora. Dá para trocar depois no botão das 4 bolinhas (tela Ao vivo) ou na aba Ajuda.");
    else ImGui::TextColored(kMuted, "Muda na hora e fica salva. Nada muda no som.");
    ImGui::Dummy(ImVec2(0, 4 * S));
    if (!firstLook_) {  // v38b: modos prontos: um clique aplica tema + layout juntos
        caps("Modos prontos");
        struct Mode { const char* name; const char* key; int layout; const char* tip; };
        static const Mode modes[] = {
            {"Palco", "premium", 0, "Premium grafite + Palco (letras grandes)  \xC2\xB7  o padrão"},
            {"Estúdio", "dourado", 1, "Estúdio dourado + Completo"},
            {"Aurora", "aurora", 1, "Aurora + Completo"},
            {"Calmo", "calmo", 1, "Calmo + Completo"},
            {"Palco preto", "preto", 0, "Palco preto + Palco (letras grandes)"},
        };
        const ImVec2 mo = ImGui::GetCursorScreenPos();
        const float mw = 156 * S, mh = 40 * S, mg = 10 * S;
        const ImVec4 ink = palco_theme::theme().secDarkText || palco_theme::themeIndex() == 1 || palco_theme::themeIndex() == 3 ? kDarkText : ImVec4(1, 1, 1, 1);
        for (int k = 0; k < 5; ++k) {
            const int ti = palco_theme::themeFind(modes[k].key);
            const bool on = ti == palco_theme::themeIndex() && liveLayout_ == modes[k].layout;
            char id[16];
            std::snprintf(id, sizeof id, "modo%d", k);
            if (chipButton(id, ImVec2(mo.x + float(k) * (mw + mg), mo.y), ImVec2(mw, mh), modes[k].name, on, kAccent, modes[k].tip, &ink) && ti >= 0) {
                palco_theme::setTheme(ti);
                setLiveLayout(modes[k].layout);  // grava as duas escolhas
            }
        }
        ImGui::SetCursorScreenPos(mo + ImVec2(0, mh + 14 * S));
        ImGui::TextColored(kMuted, "Ou escolha tema e tela separados:");
        ImGui::Dummy(ImVec2(0, 2 * S));
    }
    caps("Tema");
    const float cw = 156 * S, chh = 108 * S, g = 10 * S;
    const ImVec2 o = ImGui::GetCursorScreenPos();
    for (int i = 0; i < palco_theme::themeCount(); ++i) {
        const palco_theme::Tokens& t = palco_theme::themeAt(i);
        const ImVec2 a(o.x + float(i) * (cw + g), o.y), b(a.x + cw, a.y + chh);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("tema", b - a) && i != palco_theme::themeIndex()) {
            palco_theme::setTheme(i);
            saveSettings();
        }
        const float hv = anim(ImGui::GetItemID(), ImGui::IsItemHovered());
        const bool on = i == palco_theme::themeIndex();
        // miniatura: fundo, cartão, seções e o Play do tema
        dl->AddRectFilled(a, b, ImGui::ColorConvertFloat4ToU32(t.bg), 10 * S);
        const ImVec2 ca(a.x + 8 * S, a.y + 8 * S), cb(b.x - 8 * S, a.y + 62 * S);
        gradRect(dl, ca, cb, mix(t.bg, alpha(t.cardTop, 1), t.cardTop.w), mix(t.bg, alpha(t.cardBot, 1), t.cardBot.w), t.rSmall * S * 0.6f);
        const int ks[] = {palco_theme::SecIntro, palco_theme::SecVerse, palco_theme::SecPre, palco_theme::SecChorus, palco_theme::SecBridge, palco_theme::SecEnd};
        const float sw = (cb.x - ca.x - 12 * S - 5 * 2 * S) / 6;
        for (int k = 0; k < 6; ++k) {
            const float sx = ca.x + 6 * S + float(k) * (sw + 2 * S);
            dl->AddRectFilled(ImVec2(sx, cb.y - 16 * S), ImVec2(sx + sw, cb.y - 6 * S),
                              ImGui::ColorConvertFloat4ToU32(k == 3 ? t.sec[ks[k]] : mix(t.bg, t.sec[ks[k]], t.secDim)), 2 * S);
        }
        text(dl, uiFonts().title, ImVec2(ca.x + 8 * S, ca.y + 4 * S), t.text, "Refrão");
        {
            const ImVec2 pc(cb.x - 18 * S, ca.y + 16 * S);
            if (t.playStyle == palco_theme::PlayLogo) logoDisc(dl, pc, 10 * S);
            else if (t.playStyle == palco_theme::PlayLinear) gradCircle(dl, pc, 10 * S, t.play0, t.play1);
            else dl->AddCircleFilled(pc, 10 * S, ImGui::ColorConvertFloat4ToU32(t.play0), 24);
            dl->AddTriangleFilled(pc + ImVec2(-3 * S, -5 * S), pc + ImVec2(-3 * S, 5 * S), pc + ImVec2(5 * S, 0), ImGui::ColorConvertFloat4ToU32(t.playIcon));
        }
        text(dl, uiFonts().mid, ImVec2(a.x + 10 * S, b.y - 30 * S), t.text, t.name);
        dl->AddCircleFilled(ImVec2(b.x - 14 * S, b.y - 21 * S), 4 * S, ImGui::ColorConvertFloat4ToU32(t.accent), 12);
        if (on) dl->AddRect(a - ImVec2(2 * S, 2 * S), b + ImVec2(2 * S, 2 * S), col(kAccent), 12 * S, 0, 2.5f * S);
        else dl->AddRect(a, b, col(1, 1, 1, 0.10f + 0.15f * hv), 10 * S, 0, 1.0f);
        focusRing(a, b, 10 * S);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Tema %s", t.name);
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + chh + 16 * S));
    caps("Tela Ao vivo");
    {
        const ImVec2 lo = ImGui::GetCursorScreenPos();
        const char* names[] = {"Palco  (letras grandes)", "Completo  (mixer de todas as faixas)"};
        const char* tips[] = {"Seção atual e próxima enormes, tempo, seções e o mixer de grupos: para ler de longe",
                              "O layout de antes: topo com display, linha do tempo e o mixer de todas as faixas"};
        const ImVec4 ink = palco_theme::theme().secDarkText || palco_theme::themeIndex() == 1 || palco_theme::themeIndex() == 3 ? kDarkText : ImVec4(1, 1, 1, 1);
        for (int k = 0; k < 2; ++k) {
            const ImVec2 a(lo.x + float(k) * (310 * S + g), lo.y), sz(310 * S, 40 * S);
            if (chipButton(k ? "lay1" : "lay0", a, sz, names[k], liveLayout_ == k, kAccent, tips[k], &ink)) setLiveLayout(k);
        }
        ImGui::SetCursorScreenPos(lo + ImVec2(0, 50 * S));
        ImGui::TextColored(kMuted, "Na tela Ao vivo, a tecla Tab alterna entre Palco e Completo.");
    }
    ImGui::Dummy(ImVec2(float(palco_theme::themeCount()) * (cw + g) - g, 4 * S));
    if (button(firstLook_ ? "Pronto" : "Fechar", firstLook_ ? BtnPrimary : BtnSecondary, ImVec2(120 * S, 0))) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

// Arquivo: troca só as linhas dos arranjos no .palco (guarda uma cópia .palco.antes-v32 antes
// da primeira mudança). Sem .palco, grava o arquivo completo.
bool TesterApp::saveArrangements(Entry& e, std::string& err) {
    if (e.isMedley) return true;  // medley: só na aba Edit VS (os VS originais não mudam)
    if (isVirtualSource(e.source)) return true;  // demo / só click: nada em arquivo
    const fs::path src = fs::u8path(palco::resolvePath(e.source));
    std::error_code ec;
    fs::path palcoFile;
    if (src.extension() == ".palco") palcoFile = src;
    const fs::path folder = e.report.folder.empty() ? src : fs::u8path(e.report.folder);
    if (palcoFile.empty() && fs::is_directory(folder, ec))
        for (const auto& it : fs::directory_iterator(folder, ec))
            if (it.is_regular_file() && it.path().extension() == ".palco") {
                palcoFile = it.path();
                break;
            }
    if (palcoFile.empty()) {
        const fs::path out = folder / fs::u8path(e.master->title + ".palco");
        const auto u = out.u8string();
        if (!palco::writeSongFile(*e.master, e.report, std::string(u.begin(), u.end()), err)) return false;
        e.report.fromPalcoFile = true;
        return true;
    }
    fs::path backup = palcoFile;
    backup += ".antes-v32";
    if (!fs::exists(backup, ec)) fs::copy_file(palcoFile, backup, ec);
    std::ifstream in(palcoFile);
    if (!in) {
        err = "não consegui ler o .palco";
        return false;
    }
    std::string out, line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t k = line.find_first_not_of(" \t");
        const std::string t = k == std::string::npos ? std::string() : line.substr(k);
        if (t.rfind("arrangement ", 0) == 0 || t.rfind("item ", 0) == 0 || t.rfind("active_arrangement ", 0) == 0 ||
            t.rfind("# Arranjos:", 0) == 0 || t.rfind("#   item ", 0) == 0)
            continue;
        out += line + "\n";
    }
    in.close();
    while (out.size() >= 2 && out[out.size() - 1] == '\n' && out[out.size() - 2] == '\n') out.pop_back();
    const std::string arr = palco::arrangementLines(*e.master);
    if (!arr.empty()) out += "\n" + arr;
    std::ofstream o(palcoFile, std::ios::trunc);
    if (!o) {
        err = "não consegui gravar o .palco";
        return false;
    }
    o << out;
    return bool(o);
}

// Editor de arranjos: abre no lugar do mixer (só com a música parada).
void TesterApp::openArrangementEditor(Entry& e) {
    editArr_ = true;
    editName_ = e.master->activeArrangement;
    loadEditItems(e);
    editSel_ = editItems_.empty() ? -1 : 0;
    undo_.clear();
    redo_.clear();
    editDirty_ = false;
}

void TesterApp::loadEditItems(const Entry& e) {
    editItems_.clear();
    if (const palco::Arrangement* a = e.master->findArrangement(editName_)) editItems_ = a->items;
    else
        for (int i = 0; i < int(e.master->sections.size()); ++i) editItems_.push_back({i, ""});
}

// Antes de cada mudança: guarda para o Desfazer e, se for o Original, cria a cópia.
void TesterApp::beginEdit(Entry& e) {
    undo_.push_back(editItems_);
    if (undo_.size() > 100) undo_.erase(undo_.begin());
    redo_.clear();
    if (editName_.empty()) {  // o Original nunca muda: vira "Original (editado)"
        std::string n = "Original (editado)";
        for (int k = 2; e.master->findArrangement(n); ++k) n = "Original (editado " + std::to_string(k) + ")";
        e.master->arrangements.push_back({n, editItems_, 0});
        editName_ = n;
        unsavedNew_ = n;  // só fica se for salva
    }
    editDirty_ = true;
}

void TesterApp::closeArrangementEditor(Entry& e) {
    editArr_ = false;
    // volta o motor para o arranjo ativo (a prévia pode ter trocado a ordem)
    e.master->applyArrangement();
    if (engine_ && !engine_->isPlaying()) {
        const int cur = engine_->currentSong();
        pushSetlist();
        if (cur >= 0) engine_->goToSong(cur);
    }
}

// ---------- Proteção contra perda de edição ----------

namespace {
std::string u8of(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}
std::string draftQuote(const std::string& s) {
    std::string r = s;
    for (char& ch : r)
        if (ch == '"' || ch == '\n' || ch == '\r') ch = '\'';
    return r;
}
// Lê o texto entre a primeira e a última aspa da linha.
std::string draftUnquote(const std::string& line) {
    const size_t a = line.find('"'), b = line.rfind('"');
    return (a == std::string::npos || b <= a) ? std::string() : line.substr(a + 1, b - a - 1);
}
struct Draft {
    std::string name;
    bool isNew = false;
    std::vector<palco::ArrangementItem> items;
};
// Rascunho: "draft_name", "draft_new" e "item índice compasso "rótulo"" (itens achados pelo compasso).
bool readDraft(const std::string& path, const palco::Song& s, Draft& d) {
    std::ifstream in(fs::u8path(path));
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("draft_name ", 0) == 0) d.name = draftUnquote(line);
        else if (line.rfind("draft_new ", 0) == 0) d.isNew = line.size() > 10 && line[10] == '1';
        else if (line.rfind("item ", 0) == 0) {
            int idx = -1, bar = 0;
            if (std::sscanf(line.c_str() + 5, "%d %d", &idx, &bar) < 1) continue;
            int sec = -1;
            for (int i = 0; i < int(s.sections.size()) && bar > 0; ++i)
                if (s.sections[size_t(i)].startBar == bar) {
                    sec = i;
                    break;
                }
            if (sec < 0 && bar <= 0 && idx >= 0 && idx < int(s.sections.size())) sec = idx;
            if (sec >= 0) d.items.push_back({sec, draftUnquote(line)});
        }
    }
    return !d.name.empty() && !d.items.empty();
}
}  // namespace

// O .palco da música (o que existe, ou o que seria criado ao salvar). "" = música de demonstração.
std::string TesterApp::palcoPathFor(const Entry& e) const {
    if (isVirtualSource(e.source) || !e.master) return {};
    const fs::path src = fs::u8path(palco::resolvePath(e.source));
    std::error_code ec;
    if (src.extension() == ".palco") return u8of(src);
    const fs::path folder = e.report.folder.empty() ? src : fs::u8path(e.report.folder);
    if (fs::is_directory(folder, ec))
        for (const auto& it : fs::directory_iterator(folder, ec))
            if (it.is_regular_file() && it.path().extension() == ".palco") return u8of(it.path());
    return u8of(folder / fs::u8path(e.master->title + ".palco"));
}

// Arquivo de estado ao lado do config: existe enquanto há edição de arranjo não salva.
std::string TesterApp::flagPath() const {
    const fs::path p = fs::u8path(settingsPath_);
    return u8of(p.parent_path() / "edicao-nao-salva.txt");
}

bool TesterApp::editingThis(const Entry& e) const {
    return editArr_ && editSong_ >= 0 && editSong_ < int(songs_.size()) && &songs_[size_t(editSong_)] == &e;
}

// Ao abrir a música: rascunho mais novo que o .palco entra na fila para perguntar.
void TesterApp::checkDraft(const Entry& e) {
    if (!captureSpec_.empty()) return;
    const std::string p = palcoPathFor(e);
    if (p.empty()) return;
    std::error_code ec;
    const fs::path d = fs::u8path(p + ".rascunho");
    if (!fs::exists(d, ec)) return;
    if (fs::exists(fs::u8path(p), ec) && fs::last_write_time(d, ec) < fs::last_write_time(fs::u8path(p), ec)) return;
    recoverQueue_.push_back(e.source);
}

// A cada quadro: com edição pendente, grava o rascunho quando muda; ao salvar/descartar, apaga.
void TesterApp::syncDraft() {
    if (!captureSpec_.empty()) return;
    const bool pending = editArr_ && editDirty_ && editSong_ >= 0 && editSong_ < int(songs_.size());
    std::error_code ec;
    if (pending) {
        const Entry& e = songs_[size_t(editSong_)];
        const palco::Song& s = *e.master;
        std::string body = "# Rascunho do Palco: edição de arranjo ainda não salva (o Palco apaga ao salvar ou descartar)\n";
        body += "draft_name \"" + draftQuote(editName_) + "\"\n";
        body += std::string("draft_new ") + (!unsavedNew_.empty() && unsavedNew_ == editName_ ? "1" : "0") + "\n";
        for (const auto& it : editItems_) {
            const int bar = it.section >= 0 && it.section < int(s.sections.size()) ? s.sections[size_t(it.section)].startBar : 0;
            body += "item " + std::to_string(it.section) + " " + std::to_string(bar) + " \"" + draftQuote(it.label) + "\"\n";
        }
        if (body == lastDraft_) return;
        const std::string p = palcoPathFor(e);
        if (!p.empty()) {
            draftPath_ = p + ".rascunho";
            std::ofstream o(fs::u8path(draftPath_), std::ios::trunc);
            o << body;
        }
        std::ofstream f(fs::u8path(flagPath()), std::ios::trunc);
        f << "Edição de arranjo não salva\nmúsica: " << s.title << "\narranjo: " << editName_ << "\nrascunho: " << draftPath_ << "\n";
        lastDraft_ = body;
    } else if (!lastDraft_.empty() && !saveFailed_) {
        if (!draftPath_.empty()) fs::remove(fs::u8path(draftPath_), ec);
        fs::remove(fs::u8path(flagPath()), ec);
        lastDraft_.clear();
        draftPath_.clear();
    }
}

bool TesterApp::saveEdit(Entry& e) {
    palco::Song& s = *e.master;
    for (auto& a : s.arrangements)
        if (a.name == editName_) a.items = editItems_;
    std::string err;
    saveFailed_ = !saveArrangements(e, err);
    if (saveFailed_) {
        message_ = "Não consegui gravar o arranjo: " + err;
        return false;
    }
    unsavedNew_.clear();
    editDirty_ = false;
    return true;
}

void TesterApp::discardEdit(Entry& e) {
    palco::Song& s = *e.master;
    if (!unsavedNew_.empty())  // a cópia do Original criada agora (nunca salva) sai da música
        for (size_t i = 0; i < s.arrangements.size(); ++i)
            if (s.arrangements[i].name == unsavedNew_) {
                s.arrangements.erase(s.arrangements.begin() + long(i));
                if (editName_ == unsavedNew_) editName_.clear();
                break;
            }
    unsavedNew_.clear();
    loadEditItems(e);
    undo_.clear();
    redo_.clear();
    editDirty_ = false;
    saveFailed_ = false;  // descartar apaga o rascunho mesmo se o último salvar falhou
}

void TesterApp::requestCloseEditor(Entry& e) {
    if (editDirty_) askUnsaved_ = 3;
    else closeArrangementEditor(e);
}

bool TesterApp::requestClose() {
    if (closeApproved_ || !captureSpec_.empty() || !(editArr_ && editDirty_)) return true;
    askUnsaved_ = 1;
    return false;
}

// Teste: a próxima resposta automática (1 s depois de a pergunta aparecer), ou 0.
char TesterApp::takeTestAnswer() {
    if (testAnswer_.empty()) return 0;
    if (testAnswerAt_ < 0) testAnswerAt_ = ImGui::GetTime();
    if (ImGui::GetTime() - testAnswerAt_ < 1.0) return 0;
    testAnswerAt_ = -1;
    const char a = testAnswer_[0];
    testAnswer_.erase(0, 1);
    return a;
}

// Perguntas que valem em qualquer tela: edição não salva (fechar / trocar de música / fechar o
// editor) e recuperar um rascunho encontrado ao abrir a música.
void TesterApp::drawGuards() {
    const float S = ui();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const double now = ImGui::GetTime();
    const bool editValid = editSong_ >= 0 && editSong_ < int(songs_.size());
    static bool flagChecked = false;  // sobra de uma execução que caiu: o rascunho continua, o aviso não
    if (!flagChecked && captureSpec_.empty()) {
        flagChecked = true;
        std::error_code ec;
        fs::remove(fs::u8path(flagPath()), ec);
    }
    // trocou de música com o editor aberto (o motor troca alguns ms depois: espera 0,3 s firme)
    if (engine_ && editArr_ && !askUnsaved_) {
        if (engine_->currentSong() != editSong_) {
            if (songMismatchAt_ < 0) songMismatchAt_ = now;
            if (now - songMismatchAt_ > 0.3) {
                songMismatchAt_ = -1;
                if (editDirty_ && editValid) askUnsaved_ = 2;
                else if (editValid) closeArrangementEditor(songs_[size_t(editSong_)]);
                else editArr_ = false;
            }
        } else {
            songMismatchAt_ = -1;
        }
    }
    // teste automático (PALCO_TESTE_EDICAO="início do nome da música"): editor aberto com 1 item duplicado
    auto lowerAscii = [](std::string t) {
        for (char& c : t)
            if (static_cast<unsigned char>(c) < 128) c = char(std::tolower(static_cast<unsigned char>(c)));
        return t;
    };
    if (!testEdit_.empty() && engine_ && loads_.empty() && recoverQueue_.empty())
        for (int i = 0; i < int(songs_.size()); ++i)
            if (lowerAscii(songs_[size_t(i)].master->title).rfind(lowerAscii(testEdit_), 0) == 0) {
                testEdit_.clear();
                Entry& te = songs_[size_t(i)];
                engine_->goToSong(i);
                view_ = 0;
                editSong_ = i;
                openArrangementEditor(te);
                beginEdit(te);
                editItems_.insert(editItems_.begin() + 1, editItems_[1]);
                editSel_ = 2;
                if (const char* tr = std::getenv("PALCO_TESTE_TROCA"); tr && int(songs_.size()) > 1) testSwitchAt_ = ImGui::GetTime() + 1.5;
                break;
            }
    if (testSwitchAt_ > 0 && now > testSwitchAt_ && engine_) {  // teste: troca de música com edição pendente
        testSwitchAt_ = -1;
        engine_->goToSong(editSong_ == 0 ? 1 : 0);
    }
    syncDraft();
    if (openCpAtStart_ && loads_.empty()) {
        openCpAtStart_ = false;
        const ImVec2 cc = vp->GetCenter();
        requestClickProject(-1, cc.x - 190 * S, cc.y - 300 * S, cc.x + 190 * S, cc.y - 260 * S);
    }
    {  // teste (PALCO_TESTE_SOCLICK=criar|excluir): cria ou apaga o item "Teste 100" pelo mesmo caminho da caixa
        static std::string mode = [] { const char* v = std::getenv("PALCO_TESTE_SOCLICK"); return std::string(v ? v : ""); }();
        if (!mode.empty() && loads_.empty() && ImGui::GetTime() > 2.0) {
            if (mode == "criar") {
                requestClickProject(-1, 0, 0, 10, 10);
                openClickProj_ = false;
                cpBpm_ = 100;
                std::snprintf(cpName_, sizeof cpName_, "Teste 100");
                cpEndless_ = false;
                cpBars_ = 8;
                cpKey_ = 7;
                applyClickProject();
            } else {
                for (int i = 0; i < int(songs_.size()); ++i)
                    if (songs_[size_t(i)].isClick && songs_[size_t(i)].clickName == "Teste 100") {
                        removeSong(i);
                        break;
                    }
            }
            mode.clear();
        }
    }
    drawClickProjectUi();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22 * S, 18 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * S, 10 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0.55f));
    const ImGuiWindowFlags mf = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove;

    if (askUnsaved_ && !ImGui::IsPopupOpen("##naosalvo")) ImGui::OpenPopup("##naosalvo");
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (beginModal("##naosalvo", nullptr, mf)) {
        Entry* ee = editValid ? &songs_[size_t(editSong_)] : nullptr;
        ImGui::PushFont(F(uiFonts().title));
        ImGui::TextUnformatted("Salvar o arranjo antes?");
        ImGui::PopFont();
        ImGui::Text("Há mudanças não salvas no arranjo \"%s\"%s%s.", editName_.c_str(), ee ? " da música " : "", ee ? ee->master->title.c_str() : "");
        ImGui::TextColored(kMuted, "%s", askUnsaved_ == 1   ? "O Palco vai fechar."
                                         : askUnsaved_ == 2 ? "Você trocou de música. \"Cancelar\" volta para ela."
                                                            : "O editor vai fechar.");
        if (saveFailed_ && !message_.empty()) ImGui::TextColored(kAmber, "%s", message_.c_str());
        ImGui::Dummy(ImVec2(0, 2 * S));
        int done = 0;  // 1 seguir, 2 cancelar
        const char ta = takeTestAnswer();
        if ((button("Salvar", BtnPrimary, ImVec2(130 * S, 34 * S)) || ta == 's') && ee && saveEdit(*ee)) done = 1;
        ImGui::SameLine(0, 8 * S);
        if (button("Não salvar", BtnDanger, ImVec2(130 * S, 34 * S)) || ta == 'n') {
            if (ee) discardEdit(*ee);
            else editDirty_ = false;
            done = 1;
        }
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(130 * S, 34 * S)) || ImGui::IsKeyPressed(ImGuiKey_Escape) || ta == 'c') done = 2;
        if (done) {
            const int why = askUnsaved_;
            askUnsaved_ = 0;
            ImGui::CloseCurrentPopup();
            if (done == 1) {
                if (ee) closeArrangementEditor(*ee);
                else editArr_ = false;
                syncDraft();  // apaga o rascunho já (ao fechar o programa não há próximo quadro)
                if (why == 1) closeApproved_ = true;
            } else if (why == 2 && engine_ && editValid) {
                engine_->goToSong(editSong_);  // cancelar: volta para a música em edição
            }
        }
        ImGui::EndPopup();
    }

    // Aviso: a última execução fechou sozinha
    if (!crashNotice_.empty() && !askUnsaved_ && !ImGui::IsPopupOpen("##falha")) ImGui::OpenPopup("##falha");
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (beginModal("##falha", nullptr, mf)) {
        ImGui::PushFont(F(uiFonts().title));
        ImGui::TextUnformatted("O Palco fechou inesperadamente");
        ImGui::PopFont();
        ImGui::TextUnformatted("Um relatório foi salvo para encontrarmos a causa:");
        ImGui::TextColored(kMuted, "%s", crashNotice_.c_str());
        ImGui::Dummy(ImVec2(0, 2 * S));
        if (button("OK", BtnPrimary, ImVec2(130 * S, 34 * S))) {
            crashNotice_.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // Recuperar rascunho (só parado e sem outra edição pendente)
    const bool canAsk = !askUnsaved_ && !(editArr_ && editDirty_) && !(engine_ && engine_->isPlaying());
    if (canAsk && !recoverQueue_.empty() && !ImGui::IsPopupOpen("##recuperar")) ImGui::OpenPopup("##recuperar");
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (beginModal("##recuperar", nullptr, mf)) {
        int idx = -1;
        if (!recoverQueue_.empty())
            for (int i = 0; i < int(songs_.size()); ++i)
                if (songs_[size_t(i)].source == recoverQueue_.front()) idx = i;
        Draft d;
        const std::string dp = idx >= 0 ? palcoPathFor(songs_[size_t(idx)]) + ".rascunho" : std::string();
        if (idx < 0 || !readDraft(dp, *songs_[size_t(idx)].master, d)) {
            if (!recoverQueue_.empty()) recoverQueue_.erase(recoverQueue_.begin());
            ImGui::CloseCurrentPopup();
        } else {
            Entry& re = songs_[size_t(idx)];
            ImGui::PushFont(F(uiFonts().title));
            ImGui::TextUnformatted("Recuperar edição não salva?");
            ImGui::PopFont();
            ImGui::Text("%s: arranjo \"%s\" com %d itens, que não chegou a ser salvo.", re.master->title.c_str(), d.name.c_str(), int(d.items.size()));
            ImGui::TextColored(kMuted, "O Original e os arranjos salvos não mudam até você clicar em Salvar.");
            ImGui::Dummy(ImVec2(0, 2 * S));
            int done = 0;
            const char ta = takeTestAnswer();
            if (button("Recuperar", BtnPrimary, ImVec2(130 * S, 34 * S)) || ta == 'r') {
                if (engine_) engine_->goToSong(idx);
                view_ = 0;
                editSong_ = idx;
                openArrangementEditor(re);
                if (!re.master->findArrangement(d.name)) {  // cópia nunca salva: volta a existir só na memória
                    re.master->arrangements.push_back({d.name, d.items, 0});
                    unsavedNew_ = d.name;
                }
                editName_ = d.name;
                editItems_ = d.items;
                editSel_ = 0;
                editDirty_ = true;
                draftPath_ = dp;
                lastDraft_.clear();
                songMismatchAt_ = -1;
                done = 1;
            }
            ImGui::SameLine(0, 8 * S);
            if (button("Descartar", BtnDanger, ImVec2(130 * S, 34 * S)) || ta == 'd') {
                std::error_code ec;
                fs::remove(fs::u8path(dp), ec);
                done = 1;
            }
            ImGui::SameLine(0, 8 * S);
            if (button("Agora não", BtnSecondary, ImVec2(130 * S, 34 * S)) || ta == 'a') done = 1;
            if (done) {
                recoverQueue_.erase(recoverQueue_.begin());
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    drawRouteWizard();
    drawMakeProfile();
    drawLinkAsk();
    drawReviewAsk();
    drawReimportAsk();
    drawCatalog();
    drawOutputsBox();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

void TesterApp::drawArrangementEditor(Entry& e) {
    const float S = ui();
    palco::Song& s = *e.master;
    const int cur = engine_->currentSong();
    ImGui::BeginChild("arred", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool playing = engine_->isPlaying();
    std::string err;
    auto saveFile = [&] {
        saveFailed_ = !saveArrangements(e, err);
        if (saveFailed_) message_ = "Não consegui gravar o arranjo: " + err;
        unsavedNew_.clear();
    };
    auto commitToSong = [&] {  // grava os itens editados no arranjo da música (memória)
        for (auto& a : s.arrangements)
            if (a.name == editName_) a.items = editItems_;
    };
    // Linha 1: seletor + ações do arranjo
    {
        std::vector<std::string> names = {"Original (somente leitura)"};
        for (const auto& a : s.arrangements) names.push_back(a.name + (a.name == s.activeArrangement ? "  · em uso" : ""));
        names.push_back("+ Novo arranjo");
        int sel = 0;
        for (int i = 0; i < int(s.arrangements.size()); ++i)
            if (s.arrangements[size_t(i)].name == editName_) sel = i + 1;
        ImGui::AlignTextToFramePadding();
        sectionTitle("Arranjo");
        ImGui::SameLine(0, 10 * S);
        if (dropdown("arrsel", 260 * S, names, &sel, "Escolha o arranjo para editar") && !playing) {
            if (editDirty_) {
                commitToSong();
                saveFile();
            }
            if (sel == int(names.size()) - 1) {  // novo: começa como cópia do Original
                std::string n = "Novo arranjo";
                for (int k = 2; s.findArrangement(n); ++k) n = "Novo arranjo " + std::to_string(k);
                std::vector<palco::ArrangementItem> items;
                for (int i = 0; i < int(s.sections.size()); ++i) items.push_back({i, ""});
                s.arrangements.push_back({n, items, 0});
                editName_ = n;
                saveFile();
            } else {
                editName_ = sel == 0 ? std::string() : s.arrangements[size_t(sel - 1)].name;
            }
            loadEditItems(e);
            editSel_ = editItems_.empty() ? -1 : 0;
            undo_.clear();
            redo_.clear();
            editDirty_ = false;
        }
        ImGui::SameLine(0, 12 * S);
        if (button("Desfazer", BtnSecondary, ImVec2(0, 30 * S), "Ctrl+Z") && !undo_.empty()) {
            redo_.push_back(editItems_);
            editItems_ = undo_.back();
            undo_.pop_back();
            editDirty_ = true;
        }
        ImGui::SameLine(0, 6 * S);
        if (button("Refazer", BtnSecondary, ImVec2(0, 30 * S), "Ctrl+Y") && !redo_.empty()) {
            undo_.push_back(editItems_);
            editItems_ = redo_.back();
            redo_.pop_back();
            editDirty_ = true;
        }
        ImGui::SameLine(0, 18 * S);
        if (!editName_.empty()) {
            if (button(editDirty_ ? "Salvar *" : "Salvar", editDirty_ ? BtnPrimary : BtnSecondary, ImVec2(0, 30 * S), "Grava o arranjo no arquivo da música")) {
                commitToSong();
                saveFile();
                editDirty_ = false;
            }
            ImGui::SameLine(0, 6 * S);
        }
        if (button("Salvar como…", BtnSecondary, ImVec2(0, 30 * S), "Grava como um arranjo novo")) {
            std::snprintf(arrNameBuf_, sizeof arrNameBuf_, "%s", editName_.empty() ? "Meu arranjo" : (editName_ + " (cópia)").c_str());
            ImGui::OpenPopup("arrsaveas");
        }
        if (!editName_.empty()) {
            ImGui::SameLine(0, 6 * S);
            if (button("Excluir arranjo", BtnDanger, ImVec2(0, 30 * S))) ImGui::OpenPopup("arrdel");
            ImGui::SameLine(0, 18 * S);
            const bool inUse = s.activeArrangement == editName_;
            if (button(inUse ? "Em uso nesta música" : "Usar este arranjo", inUse ? BtnSecondary : BtnPrimary, ImVec2(0, 30 * S),
                       "A música passa a tocar este arranjo") && !inUse) {
                commitToSong();
                s.activeArrangement = editName_;
                saveFile();
                editDirty_ = false;
            }
        } else {
            ImGui::SameLine(0, 18 * S);
            const bool inUse = s.activeArrangement.empty();
            if (button(inUse ? "Original em uso" : "Usar o Original", inUse ? BtnSecondary : BtnPrimary, ImVec2(0, 30 * S)) && !inUse) {
                s.activeArrangement.clear();
                saveFile();
            }
        }
        // fechar, à direita
        ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - 90 * S);
        if (button("Fechar", BtnSecondary, ImVec2(90 * S, 30 * S))) {
            requestCloseEditor(e);
        }
        // popups
        if (ImGui::BeginPopup("arrsaveas")) {
            sectionTitle("Nome do arranjo");
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            const bool enter = textField("##arrname", "Nome", arrNameBuf_, sizeof arrNameBuf_, 300 * S, ImGuiInputTextFlags_EnterReturnsTrue);
            const bool ok = button("Salvar", BtnPrimary, ImVec2(120 * S, 0)) || enter;
            ImGui::SameLine(0, 8 * S);
            if (button("Cancelar", BtnSecondary, ImVec2(120 * S, 0))) ImGui::CloseCurrentPopup();
            std::string n = arrNameBuf_;
            while (!n.empty() && n.back() == ' ') n.pop_back();
            if (ok && !n.empty()) {
                if (palco::Arrangement* a = [&]() -> palco::Arrangement* {
                        for (auto& x : s.arrangements)
                            if (x.name == n) return &x;
                        return nullptr;
                    }())
                    a->items = editItems_;  // mesmo nome: substitui
                else
                    s.arrangements.push_back({n, editItems_, 0});
                editName_ = n;
                saveFile();
                editDirty_ = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("arrdel")) {
            ImGui::Text("Excluir o arranjo \"%s\"?", editName_.c_str());
            ImGui::TextColored(kMuted, "O áudio e o Original não mudam. Esta ação não tem desfazer.");
            if (button("Excluir", BtnDanger, ImVec2(120 * S, 0))) {
                for (size_t i = 0; i < s.arrangements.size(); ++i)
                    if (s.arrangements[i].name == editName_) {
                        s.arrangements.erase(s.arrangements.begin() + long(i));
                        break;
                    }
                if (s.activeArrangement == editName_) s.activeArrangement.clear();
                editName_.clear();
                loadEditItems(e);
                editSel_ = 0;
                undo_.clear();
                redo_.clear();
                editDirty_ = false;
                saveFile();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine(0, 8 * S);
            if (button("Cancelar", BtnSecondary, ImVec2(120 * S, 0))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
    // Atalhos Ctrl+Z / Ctrl+Y
    if (!ImGui::GetIO().WantTextInput && ImGui::GetIO().KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false) && !undo_.empty()) {
            redo_.push_back(editItems_);
            editItems_ = undo_.back();
            undo_.pop_back();
            editDirty_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Y, false) && !redo_.empty()) {
            undo_.push_back(editItems_);
            editItems_ = redo_.back();
            redo_.pop_back();
            editDirty_ = true;
        }
    }
    // Linha 2: resumo
    int64_t total = 0;
    for (const auto& it : editItems_)
        if (it.section >= 0 && it.section < int(s.sections.size())) total += s.sectionEnd(it.section) - s.sectionStart(it.section);
    {
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "%s  ·  %d itens  ·  duração %s%s", editName_.empty() ? "Original (somente leitura: mudar cria uma cópia)" : editName_.c_str(),
                           int(editItems_.size()), fmtTime(double(total) / s.sampleRate).c_str(),
                           playing ? "  ·  pare a música para editar" : "");
        if (const palco::Arrangement* a = s.findArrangement(editName_); a && a->missing > 0) {
            ImGui::SameLine(0, 12 * S);
            ImGui::TextColored(kAmber, "%d seção(ões) deste arranjo não existem mais e ficaram de fora", a->missing);
        }
        ImGui::PopFont();
    }
    // Linha 3: blocos (arrastar para reordenar)
    const float blockH = 74 * S, gap = 6 * S;
    std::vector<float> bw(editItems_.size());
    float rowW = 0;
    for (size_t i = 0; i < editItems_.size(); ++i) {
        const auto& sec = s.sections[size_t(std::clamp(editItems_[i].section, 0, int(s.sections.size()) - 1))];
        bw[i] = std::clamp(float(sec.lengthBars) * 11 * S, 96 * S, 200 * S);
        rowW += bw[i] + gap;
    }
    // barra de rolagem dos blocos mais grossa (fácil de pegar com muitos itens)
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 10 * S);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, kSurf2);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, lighten(kBtnHover, 0.15f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, lighten(kBtnHover, 0.3f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, kAccent);
    ImGui::BeginChild("arrblocks", ImVec2(0, blockH + 26 * S), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    {
        ImDrawList* bl = ImGui::GetWindowDrawList();
        const ImVec2 o = ImGui::GetCursorScreenPos();
        float x = o.x;
        int dropAt = -1;
        const ImVec2 m = ImGui::GetMousePos();
        for (size_t i = 0; i < editItems_.size(); ++i) {
            const auto& it = editItems_[i];
            const auto& sec = s.sections[size_t(std::clamp(it.section, 0, int(s.sections.size()) - 1))];
            const ImVec2 a(x, o.y), b(x + bw[i], o.y + blockH);
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(int(i));
            ImGui::InvisibleButton("blk", b - a);
            const bool hv = ImGui::IsItemHovered();
            if (ImGui::IsItemActivated()) {
                editSel_ = int(i);
                dragItem_ = -1;
            }
            if (ImGui::IsItemActive() && !playing && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 6 * S)) dragItem_ = int(i);
            const float hA = anim(ImGui::GetItemID(), hv);
            const ImVec4 c = sectionColor(sec.name);
            const bool selb = int(i) == editSel_;
            const bool dragging = dragItem_ == int(i);
            bl->AddRectFilled(a, b, col(mix(mix(kBtn, kBtnHover, hA), c, 0.16f), dragging ? 0.5f : 1.0f), 8 * S);
            bl->AddRectFilled(a, ImVec2(b.x, a.y + 5 * S), col(c), 8 * S, ImDrawFlags_RoundCornersTop);
            if (selb) bl->AddRect(a + ImVec2(1, 1), b - ImVec2(1, 1), col(kAccent), 7 * S, 0, 2 * S);
            focusRing(a, b, 8 * S);
            char num[8];
            std::snprintf(num, sizeof num, "%d", int(i) + 1);
            text(bl, uiFonts().label, ImVec2(a.x + 10 * S, a.y + 12 * S), kMuted, num);
            const std::string nm = it.label.empty() ? sec.name : it.label;
            text(bl, uiFonts().mid, ImVec2(a.x + 10 * S, a.y + 28 * S), kText, ellipsize(uiFonts().mid, nm, bw[i] - 20 * S).c_str());
            char info[64];
            std::snprintf(info, sizeof info, "%d comp. · %s", sec.lengthBars,
                          fmtTime(double(s.sectionEnd(it.section) - s.sectionStart(it.section)) / s.sampleRate).c_str());
            text(bl, uiFonts().label, ImVec2(a.x + 10 * S, a.y + 50 * S), kMuted, ellipsize(uiFonts().label, info, bw[i] - 20 * S).c_str());
            if (hv && dragItem_ < 0)
                ImGui::SetTooltip("%s%s\nArraste para mudar a posição", nm.c_str(), it.label.empty() ? "" : ("  (" + sec.name + ")").c_str());
            if (dragItem_ >= 0 && m.x >= a.x && m.x < b.x) dropAt = m.x < (a.x + b.x) / 2 ? int(i) : int(i) + 1;
            ImGui::PopID();
            x += bw[i] + gap;
        }
        if (dragItem_ >= 0) {
            if (dropAt < 0) dropAt = m.x >= x ? int(editItems_.size()) : 0;
            float lx = o.x;
            for (int i = 0; i < dropAt && i < int(bw.size()); ++i) lx += bw[size_t(i)] + gap;
            bl->AddRectFilled(ImVec2(lx - gap / 2 - 1.5f * S, o.y - 2 * S), ImVec2(lx - gap / 2 + 1.5f * S, o.y + blockH + 2 * S), col(kAccent), 2 * S);
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {  // soltou: move
                const int from = dragItem_;
                int to = dropAt > from ? dropAt - 1 : dropAt;
                if (to != from && from >= 0 && from < int(editItems_.size())) {
                    beginEdit(e);
                    const auto moved = editItems_[size_t(from)];
                    editItems_.erase(editItems_.begin() + from);
                    to = std::clamp(to, 0, int(editItems_.size()));
                    editItems_.insert(editItems_.begin() + to, moved);
                    editSel_ = to;
                }
                dragItem_ = -1;
            }
        }
        ImGui::SetCursorScreenPos(o);
        ImGui::Dummy(ImVec2(rowW, blockH));
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    // Linha 4: ações no item selecionado
    const bool hasSel = editSel_ >= 0 && editSel_ < int(editItems_.size());
    ImGui::BeginDisabled(playing);
    if (button("Duplicar", BtnSecondary, ImVec2(0, 32 * S), "Repete o item logo depois dele") && hasSel) {
        beginEdit(e);
        editItems_.insert(editItems_.begin() + editSel_ + 1, editItems_[size_t(editSel_)]);
        ++editSel_;
    }
    ImGui::SameLine(0, 6 * S);
    if (button("Excluir", BtnDanger, ImVec2(0, 32 * S), "Tira o item do arranjo (o áudio não muda)") && hasSel && editItems_.size() > 1) {
        beginEdit(e);
        editItems_.erase(editItems_.begin() + editSel_);
        editSel_ = std::min(editSel_, int(editItems_.size()) - 1);
    }
    ImGui::SameLine(0, 6 * S);
    if (button("Renomear", BtnSecondary, ImVec2(0, 32 * S), "Nome só neste arranjo") && hasSel) {
        std::snprintf(arrNameBuf_, sizeof arrNameBuf_, "%s", editItems_[size_t(editSel_)].label.c_str());
        ImGui::OpenPopup("arritemname");
    }
    ImGui::SameLine(0, 6 * S);
    if (button("Para trás", BtnSecondary, ImVec2(0, 32 * S)) && hasSel && editSel_ > 0) {
        beginEdit(e);
        std::swap(editItems_[size_t(editSel_)], editItems_[size_t(editSel_ - 1)]);
        --editSel_;
    }
    ImGui::SameLine(0, 6 * S);
    if (button("Para frente", BtnSecondary, ImVec2(0, 32 * S)) && hasSel && editSel_ + 1 < int(editItems_.size())) {
        beginEdit(e);
        std::swap(editItems_[size_t(editSel_)], editItems_[size_t(editSel_ + 1)]);
        ++editSel_;
    }
    ImGui::SameLine(0, 6 * S);
    if (button("Começo (compassos)", BtnSecondary, ImVec2(0, 32 * S), "Mover o começo da seção selecionada (ou de todas) 1 ou 2 compassos") && hasSel) ImGui::OpenPopup("arrshift");
    if (ImGui::BeginPopup("arrshift")) {
        drawShiftPanel(e, hasSel ? editItems_[size_t(editSel_)].section : -1);
        ImGui::EndPopup();
    }
    ImGui::SameLine(0, 18 * S);
    const bool addSec = button("+ Seção", BtnSecondary, ImVec2(0, 32 * S), "Escolha uma seção do original para inserir depois do item selecionado");
    const ImVec2 addA = ImGui::GetItemRectMin(), addB = ImGui::GetItemRectMax();
    if (addSec || capAddSec_) ImGui::OpenPopup("addsec");
    capAddSec_ = false;
    ImGui::EndDisabled();
    // Popup "+ Seção": seções do Original em grade, como os blocos do editor; um clique insere.
    {
        const int n = int(s.sections.size());
        const float cw = 160 * S, ch = 62 * S, cg = 6 * S, pad = 10 * S, headH = 28 * S;
        const int cols = std::clamp(n, 1, 5);
        const int rows = (n + cols - 1) / std::max(1, cols);
        placePopup(addA, addB, ImVec2(cols * cw + (cols - 1) * cg + 2 * pad, headH + rows * ch + std::max(0, rows - 1) * cg + 2 * pad));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 10 * S);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
        ImGui::PushStyleColor(ImGuiCol_Border, kFieldLine);
        if (ImGui::BeginPopup("addsec")) {
            ImGui::PushFont(F(uiFonts().label));
            if (hasSel)
                ImGui::TextColored(kMuted, "Inserir depois do item %d", editSel_ + 1);
            else
                ImGui::TextColored(kMuted, "Inserir no fim do arranjo");
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(1, headH - ImGui::GetItemRectSize().y - ImGui::GetStyle().ItemSpacing.y));
            const ImVec2 o = ImGui::GetCursorScreenPos();
            ImDrawList* pl = ImGui::GetWindowDrawList();
            int pick = -1;
            for (int i = 0; i < n; ++i) {
                const auto& sec = s.sections[size_t(i)];
                const ImVec2 a(o.x + float(i % cols) * (cw + cg), o.y + float(i / cols) * (ch + cg)), b = a + ImVec2(cw, ch);
                ImGui::SetCursorScreenPos(a);
                ImGui::PushID(i);
                if (ImGui::InvisibleButton("sec", ImVec2(cw, ch))) pick = i;
                const float hA = anim(ImGui::GetItemID(), ImGui::IsItemHovered());
                const ImVec4 c = sectionColor(sec.name);
                pl->AddRectFilled(a, b, col(mix(mix(kBtn, kBtnHover, hA), c, 0.16f + 0.08f * hA)), 8 * S);
                pl->AddRectFilled(a, ImVec2(b.x, a.y + 5 * S), col(c), 8 * S, ImDrawFlags_RoundCornersTop);
                if (hA > 0.01f) pl->AddRect(a + ImVec2(1, 1), b - ImVec2(1, 1), col(kAccent, hA), 7 * S, 0, 1.5f * S);
                focusRing(a, b, 8 * S);
                text(pl, uiFonts().mid, ImVec2(a.x + 10 * S, a.y + 14 * S), kText, ellipsize(uiFonts().mid, sec.name, cw - 20 * S).c_str());
                char info[64];
                std::snprintf(info, sizeof info, "compasso %d · %d comp.", sec.startBar, sec.lengthBars);
                text(pl, uiFonts().label, ImVec2(a.x + 10 * S, a.y + 38 * S), kMuted, ellipsize(uiFonts().label, info, cw - 20 * S).c_str());
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", sec.name.c_str(), info);
                ImGui::PopID();
            }
            ImGui::SetCursorScreenPos(o);
            ImGui::Dummy(ImVec2(cols * cw + (cols - 1) * cg, rows * ch + std::max(0, rows - 1) * cg));
            if (pick >= 0 && !playing) {
                beginEdit(e);
                const int at = hasSel ? editSel_ + 1 : int(editItems_.size());
                editItems_.insert(editItems_.begin() + at, palco::ArrangementItem{pick, ""});
                editSel_ = at;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
    }
    ImGui::SameLine(0, 18 * S);
    if (!playing) {
        if (button("Prévia daqui", BtnPrimary, ImVec2(0, 32 * S), "Toca o arranjo editado a partir do item selecionado") && hasSel) {
            s.order.clear();
            for (const auto& it : editItems_) s.order.push_back(it.section);
            pushSetlist();
            if (cur >= 0) engine_->goToSong(cur);
            engine_->seekItem(editSel_, s.sectionStart(editItems_[size_t(editSel_)].section));
            engine_->play();
        }
    } else if (button("Parar prévia", BtnSecondary, ImVec2(0, 32 * S))) {
        engine_->pause();
    }
    if (ImGui::BeginPopup("arritemname")) {
        sectionTitle("Nome do item neste arranjo");
        ImGui::TextColored(kMuted, "Vazio = o nome da seção");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = textField("##itemname", "Nome", arrNameBuf_, sizeof arrNameBuf_, 300 * S, ImGuiInputTextFlags_EnterReturnsTrue);
        if ((button("Salvar", BtnPrimary, ImVec2(120 * S, 0)) || enter) && hasSel) {
            beginEdit(e);
            editItems_[size_t(editSel_)].label = arrNameBuf_;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(120 * S, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    (void)dl;
    ImGui::EndChild();
}

// ---------- Escolher pasta (sem travar a janela) ----------

// A janela do Windows de escolher pasta abre numa thread própria (COM em STA), com o Palco como
// dono (abre na frente). A interface continua desenhando e o áudio não é afetado; o resultado
// chega pela fila (pollPick). purpose: 1 = abrir VS na setlist, 2 = pasta da biblioteca.
void TesterApp::startPick(int purpose) {
    std::function<std::string()> fn = purpose == 3 ? pickImage_ : pickFolder_;  // 3 = foto de uma interface
    if (purpose == 4 || purpose == 5) {  // importar / exportar .setlist
        if (!pickSetlistFile_) return;
        const auto pf = pickSetlistFile_;
        const std::string def = setlistName_.empty() ? std::string("Setlist") : setlistName_;
        const bool save = purpose == 5;
        fn = [pf, save, def] { return pf(save, def); };
    }
    if (picking_ || !fn) return;
    if (pickThread_.joinable()) pickThread_.join();
    picking_ = true;
    pickPurpose_ = purpose;
    pickResult_.clear();
    pickDone_ = false;
    pickThread_ = std::thread([this, fn] {
#ifdef _WIN32
        pickThreadId_ = GetCurrentThreadId();
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
#endif
        std::string r = fn();
#ifdef _WIN32
        if (SUCCEEDED(hr)) CoUninitialize();
#endif
        {
            std::lock_guard<std::mutex> lk(pickMutex_);
            pickResult_ = r;
            pickDone_ = true;
        }
    });
}

void TesterApp::pollPick() {
    static int testLeft = [] { const char* v = std::getenv("PALCO_TESTE_PASTA"); return v ? std::atoi(v) : 0; }();
    static double testAt = 0;
    if (testLeft > 0 && !picking_ && ImGui::GetTime() > testAt) {  // teste: abre a janela N vezes
        --testLeft;
        testAt = ImGui::GetTime() + 4.0;
        startPick(1);
    }
    if (!picking_) return;
    std::string r;
    {
        std::lock_guard<std::mutex> lk(pickMutex_);
        if (!pickDone_) return;
        r = pickResult_;
    }
    if (pickThread_.joinable()) pickThread_.join();
    picking_ = false;
    pickThreadId_ = 0;
    if (r.empty()) return;  // cancelou
    if (pickPurpose_ == 5) {  // exportar
        std::string out = r;
        if (fs::u8path(out).extension() != ".setlist") out += ".setlist";
        message_ = writeSetlistFile(out, setlistName_.empty() ? "Setlist" : setlistName_) ? "Setlist exportada." : "Não consegui exportar a setlist.";
    } else if (pickPurpose_ == 4) {  // importar: copia para a pasta Setlists e abre
        std::string name;
        {
            std::ifstream in(fs::u8path(r));
            std::string line;
            while (std::getline(in, line))
                if (line.rfind("nome ", 0) == 0) {
                    name = line.substr(5);
                    if (!name.empty() && name.back() == '\r') name.pop_back();
                    break;
                }
        }
        if (name.empty()) {
            const auto st = fs::u8path(r).stem().u8string();
            name = std::string(st.begin(), st.end());
        }
        std::error_code ec;
        std::string base = name;
        for (int n = 2; fs::exists(fs::u8path(setlistPath(name)), ec); ++n) name = base + " (" + std::to_string(n) + ")";
        fs::create_directories(fs::u8path(setlistsDir()), ec);
        fs::copy_file(fs::u8path(r), fs::u8path(setlistPath(name)), fs::copy_options::overwrite_existing, ec);
        openSetlistFile(setlistPath(name), name);
        refreshSetlists();
    } else if (pickPurpose_ == 3) {
        setProfileImage(imageFor_, r);
    } else if (pickPurpose_ == 2) {
        setLibraryDir(r);
    } else {
        message_.clear();
        startLoad(r, 0, 0, Transition{});
    }
}

#ifdef _WIN32
namespace {
BOOL CALLBACK raisePickWindow(HWND h, LPARAM) {
    if (IsWindowVisible(h)) {
        SetForegroundWindow(h);
        return FALSE;
    }
    return TRUE;
}
}  // namespace
#endif

// Véu enquanto a janela de escolher está aberta: o Palco não recebe cliques; clicar traz a janela para a frente.
void TesterApp::drawPickVeil() {
    if (!picking_) return;
    const float S = ui();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0.45f));
    ImGui::Begin("##pickveil", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (ImGui::InvisibleButton("veil", vp->Size)) {
#ifdef _WIN32
        if (const DWORD tid = pickThreadId_.load()) EnumThreadWindows(tid, raisePickWindow, 0);
#endif
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c = vp->Pos + vp->Size * 0.5f;
    const char* msg = "Escolha a pasta na janela que abriu…";
    const ImVec2 ts = textSize(uiFonts().title, msg);
    const ImVec2 a = c - ImVec2(ts.x / 2 + 24 * S, ts.y / 2 + 16 * S), b = c + ImVec2(ts.x / 2 + 24 * S, ts.y / 2 + 16 * S);
    dl->AddRectFilled(a, b, col(kField), 12 * S);
    dl->AddRect(a, b, col(kFieldLine), 12 * S);
    textCentered(dl, uiFonts().title, c, kText, msg);
    ImGui::End();
}

// ---------- Música só de click ----------

namespace {
// Ícone de metrônomo (contorno de trapézio, base e o braço inclinado).
void drawMetronome(ImDrawList* dl, ImVec2 c, float s, ImU32 color, float th) {
    const ImVec2 tl(c.x - s * 0.28f, c.y - s * 0.5f), tr(c.x + s * 0.28f, c.y - s * 0.5f);
    const ImVec2 br(c.x + s * 0.5f, c.y + s * 0.5f), bl(c.x - s * 0.5f, c.y + s * 0.5f);
    const ImVec2 pts[] = {tl, tr, br, bl};
    dl->AddPolyline(pts, 4, color, ImDrawFlags_Closed, th);
    dl->AddLine(ImVec2(c.x - s * 0.38f, c.y + s * 0.18f), ImVec2(c.x + s * 0.38f, c.y + s * 0.18f), color, th);
    dl->AddLine(ImVec2(c.x, c.y + s * 0.18f), ImVec2(c.x + s * 0.34f, c.y - s * 0.62f), color, th);
    dl->AddCircleFilled(ImVec2(c.x + s * 0.2f, c.y - s * 0.28f), th * 1.6f, color, 12);
}
}  // namespace

void TesterApp::requestClickProject(int editIdx, float ax, float ay, float bx, float by) {
    cpEdit_ = editIdx;
    cpAt_[0] = ax, cpAt_[1] = ay, cpAt_[2] = bx, cpAt_[3] = by;
    if (editIdx >= 0 && editIdx < int(songs_.size()) && songs_[size_t(editIdx)].isClick) {
        const Entry& e = songs_[size_t(editIdx)];
        std::snprintf(cpName_, sizeof cpName_, "%s", e.clickName.c_str());
        cpBpm_ = e.master->bpm;
        cpMeter_ = e.clickMeter;
        cpEndless_ = e.clickBars <= 0;
        cpBars_ = e.clickBars > 0 ? e.clickBars : 16;
        cpCount_ = e.clickCount;
        cpKey_ = e.master->key;
    } else {
        cpEdit_ = -1;
        cpBpm_ = 72;
        std::snprintf(cpName_, sizeof cpName_, "Click 72");
        cpMeter_ = 2;
        cpEndless_ = true;
        cpBars_ = 16;
        cpCount_ = true;
        cpKey_ = -1;
    }
    std::snprintf(cpBpmBuf_, sizeof cpBpmBuf_, "%g", std::round(cpBpm_ * 10) / 10);
    openClickProj_ = true;
}

// Recria a música só de click a partir do que está guardado (parado: o motor recebe a setlist de novo).
void TesterApp::rebuildClickEntry(int idx) {
    if (idx < 0 || idx >= int(songs_.size()) || !songs_[size_t(idx)].isClick) return;
    Entry& old = songs_[size_t(idx)];
    std::string err;
    auto ne = makeEntry(old.source, old.demoBpm, old.demoKey, old.transition, err);
    if (!ne) return;
    old = std::move(*ne);
    const int cur = engine_ ? engine_->currentSong() : -1;
    pushSetlist();
    if (engine_ && cur >= 0) engine_->goToSong(cur);
}

void TesterApp::applyClickProject() {
    std::string name = cpName_;
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (name.empty()) name = "Click " + std::to_string(int(std::lround(cpBpm_)));
    const int bars = cpEndless_ ? 0 : std::clamp(cpBars_, 1, 999);
    const std::string src = clickSource(name, cpMeter_, bars, cpCount_);
    if (cpEdit_ < 0) {  // novo: entra no fim da setlist
        startLoad(src, cpBpm_, cpKey_, Transition{});
        libMessage_ = name + " entrou na setlist.";
        return;
    }
    if (cpEdit_ >= int(songs_.size())) return;
    Entry& e = songs_[size_t(cpEdit_)];
    const bool playingThis = engine_ && engine_->isPlaying() && engine_->currentSong() == cpEdit_;
    const bool onlyTempo = src == e.source && cpKey_ == e.demoKey;
    e.source = src;
    e.demoBpm = cpBpm_;
    e.demoKey = cpKey_;
    if (playingThis) {
        engine_->setSongTempo(cpBpm_);  // o andamento muda na hora; o resto vale quando parar
        e.master->bpm = cpBpm_;
        e.master->finalize();
        if (!onlyTempo) clickRebuildIdx_ = cpEdit_;
    } else {
        rebuildClickEntry(cpEdit_);
    }
    saveSettings();
}

void TesterApp::removeSong(int idx) {
    if (idx < 0 || idx >= int(songs_.size())) return;
    songs_.erase(songs_.begin() + idx);
    if (editSong_ == idx) editArr_ = false;
    if (editSong_ > idx) --editSong_;
    selected_ = std::min(selected_, int(songs_.size()) - 1);
    pushSetlist();
    saveSettings();
}

// Caixa de criar/editar, menu do item e confirmação de excluir (desenhados por cima de tudo).
void TesterApp::drawClickProjectUi() {
    const float S = ui();
    // mudanças feitas enquanto tocava: aplica ao parar
    if (clickRebuildIdx_ >= 0 && engine_ && !engine_->isPlaying()) {
        rebuildClickEntry(clickRebuildIdx_);
        clickRebuildIdx_ = -1;
    }
    if (openClickProj_) {
        openClickProj_ = false;
        ImGui::OpenPopup("clickproj");
    }
    const float w = 380 * S;
    placePopup(ImVec2(cpAt_[0], cpAt_[1]), ImVec2(cpAt_[2], cpAt_[3]), ImVec2(w, 520 * S));
    ImGui::SetNextWindowSize(ImVec2(w, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 10 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * S, 14 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    ImGui::PushStyleColor(ImGuiCol_Border, kFieldLine);
    if (ImGui::BeginPopup("clickproj")) {
        ImGui::PushFont(F(uiFonts().title));
        ImGui::TextUnformatted(cpEdit_ < 0 ? "Novo: só click" : "Editar click");
        ImGui::PopFont();
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "Entra na setlist como uma música, sem arquivos de áudio.");
        ImGui::PopFont();
        textField("##cpname", "Nome", cpName_, sizeof cpName_, ImGui::GetContentRegionAvail().x);
        // BPM
        ImGui::PushFont(F(uiFonts().heavy));
        ImGui::SetNextItemWidth(150 * S);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, kBtn);
        ImGui::InputText("##cpbpm", cpBpmBuf_, sizeof cpBpmBuf_, ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_AutoSelectAll);
        ImGui::PopStyleColor();
        ImGui::PopFont();
        auto setBpm = [&](double b) {
            const bool autoName = std::string(cpName_) == "Click " + std::to_string(int(std::lround(cpBpm_)));
            cpBpm_ = std::clamp(std::round(b * 10) / 10, 40.0, 240.0);
            std::snprintf(cpBpmBuf_, sizeof cpBpmBuf_, "%g", cpBpm_);
            if (autoName) std::snprintf(cpName_, sizeof cpName_, "Click %d", int(std::lround(cpBpm_)));
        };
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            std::string t = cpBpmBuf_;
            std::replace(t.begin(), t.end(), ',', '.');
            if (std::atof(t.c_str()) > 0) setBpm(std::atof(t.c_str()));
            else std::snprintf(cpBpmBuf_, sizeof cpBpmBuf_, "%g", cpBpm_);
        }
        ImGui::SameLine(0, 10 * S);
        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(0, 8 * S));
        ImGui::PushFont(F(uiFonts().mid));
        ImGui::TextColored(kMuted, "BPM");
        ImGui::PopFont();
        ImGui::EndGroup();
        {
            const float bw2 = (ImGui::GetContentRegionAvail().x - 3 * 6 * S) / 4;
            const char* lab[] = {"−5", "−1", "+1", "+5"};
            const double d[] = {-5, -1, 1, 5};
            for (int k = 0; k < 4; ++k) {
                if (k) ImGui::SameLine(0, 6 * S);
                ImGui::PushID(k);
                if (button(lab[k], BtnSecondary, ImVec2(bw2, 32 * S))) setBpm(cpBpm_ + d[k]);
                ImGui::PopID();
            }
        }
        // compasso
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "COMPASSO");
        ImGui::PopFont();
        {
            const float bw2 = (ImGui::GetContentRegionAvail().x - 3 * 6 * S) / 4;
            for (int m = 0; m < 4; ++m) {
                if (m) ImGui::SameLine(0, 6 * S);
                ImGui::PushID(m + 10);
                if (button(kMeterNames[m], m == cpMeter_ ? BtnPrimary : BtnSecondary, ImVec2(bw2, 32 * S))) cpMeter_ = m;
                ImGui::PopID();
            }
        }
        // duração
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "DURAÇÃO");
        ImGui::PopFont();
        toggleSwitch("cpendless", "Sem fim (até apertar parar)", &cpEndless_);
        if (!cpEndless_) {
            ImGui::PushFont(F(uiFonts().mid));
            ImGui::TextUnformatted("Compassos:");
            ImGui::PopFont();
            ImGui::SameLine(0, 10 * S);
            stepper("cpbars", &cpBars_, 1, 999, "Quantos compassos o click toca (depois segue a transição da setlist)");
        }
        toggleSwitch("cpcount", "Contagem de 1 compasso antes", &cpCount_);
        // tom do pad
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "TOM DO PAD");
        ImGui::PopFont();
        {
            std::vector<std::string> keys = {"Sem tom"};
            for (int k = 0; k < 12; ++k) keys.push_back(kKeys[k]);
            int sel = cpKey_ + 1;
            if (dropdown("cpkey", 160 * S, keys, &sel, "Se escolher um tom, o PAD acompanha este click")) cpKey_ = sel - 1;
        }
        ImGui::Dummy(ImVec2(0, 4 * S));
        if (button(cpEdit_ < 0 ? "Criar" : "Salvar", BtnPrimary, ImVec2(140 * S, 38 * S))) {
            applyClickProject();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(120 * S, 38 * S))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    // menu do item (botão direito)
    if (openClickMenu_) {
        openClickMenu_ = false;
        ImGui::OpenPopup("clickmenu");
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8 * S, 8 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    if (ImGui::BeginPopup("clickmenu")) {
        const int i = clickMenuIdx_;
        const bool ok = i >= 0 && i < int(songs_.size()) && songs_[size_t(i)].isClick;
        if (!ok) ImGui::CloseCurrentPopup();
        else {
            const ImVec2 mp = ImGui::GetWindowPos();
            if (button("Editar click", BtnSecondary, ImVec2(180 * S, 34 * S))) {
                requestClickProject(i, mp.x, mp.y, mp.x + 180 * S, mp.y + 34 * S);
                ImGui::CloseCurrentPopup();
            }
            if (button("Duplicar", BtnSecondary, ImVec2(180 * S, 34 * S))) {
                const Entry& e = songs_[size_t(i)];
                startLoad(clickSource(e.clickName + " (cópia)", e.clickMeter, e.clickBars, e.clickCount), e.demoBpm, e.demoKey, e.transition, 0, i + 1);
                ImGui::CloseCurrentPopup();
            }
            if (button("Excluir", BtnDanger, ImVec2(180 * S, 34 * S))) {
                clickDeleteIdx_ = i;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    // confirmar exclusão
    if (clickDeleteIdx_ >= 0 && !ImGui::IsPopupOpen("##clickdel")) ImGui::OpenPopup("##clickdel");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22 * S, 18 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    if (beginModal("##clickdel", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) {
        const int i = clickDeleteIdx_;
        const bool ok = i >= 0 && i < int(songs_.size()) && songs_[size_t(i)].isClick;
        ImGui::PushFont(F(uiFonts().title));
        ImGui::TextUnformatted("Excluir este click?");
        ImGui::PopFont();
        if (ok) ImGui::Text("\"%s\" sai da setlist e é apagado (não fica guardado em lugar nenhum).", songs_[size_t(i)].clickName.c_str());
        const bool playingThis = ok && engine_ && engine_->isPlaying() && engine_->currentSong() == i;
        if (playingThis) ImGui::TextColored(kAmber, "Pare a música antes de excluir.");
        ImGui::Dummy(ImVec2(0, 2 * S));
        ImGui::BeginDisabled(!ok || playingThis);
        if (button("Excluir", BtnDanger, ImVec2(130 * S, 34 * S))) {
            removeSong(i);
            clickDeleteIdx_ = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(130 * S, 34 * S)) || !ok) {
            clickDeleteIdx_ = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
}

// Ao vivo, música só de click: cabeçalho e uma linha de compassos (sem onda) com a agulha andando.
void TesterApp::drawClickTimeline(Entry& e) {
    const float S = ui();
    const palco::Song& s = *e.master;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const int myIdx = int(&e - songs_.data());
    ImGui::PushFont(F(uiFonts().title));
    ImGui::TextUnformatted(s.title.c_str());
    ImGui::PopFont();
    char tag[64];
    ImGui::SameLine(0, 14 * S);
    inlineChip("Só click", busColor(palco::BusClick));
    ImGui::SameLine(0, 6 * S);
    std::snprintf(tag, sizeof tag, "%g BPM", std::round(s.bpm * 10) / 10);
    inlineChip(tag, kBlue);
    ImGui::SameLine(0, 6 * S);
    inlineChip(kMeterNames[std::clamp(e.clickMeter, 0, 3)], kMuted);
    ImGui::SameLine(0, 6 * S);
    if (e.clickBars > 0) std::snprintf(tag, sizeof tag, "%d compassos", e.clickBars);
    else std::snprintf(tag, sizeof tag, "sem fim");
    inlineChip(tag, kMuted);
    if (s.key >= 0) {
        ImGui::SameLine(0, 6 * S);
        std::snprintf(tag, sizeof tag, "Pad em %s", kKeys[s.key]);
        inlineChip(tag, kAccent);
    }
    ImGui::SameLine(0, 14 * S);
    {
        const ImVec2 bp = ImGui::GetCursorScreenPos() - ImVec2(0, 3 * S);
        ImGui::SetCursorScreenPos(bp);
        if (button("Editar click", BtnSecondary, ImVec2(0, 28 * S), "Nome, BPM, compasso, duração e tom do pad"))
            requestClickProject(myIdx, ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y, ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
    }
    ImGui::Dummy(ImVec2(0, 2 * S));
    // linha de compassos: janela de até 16 compassos que acompanha a música
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = std::max(70.0f * S, ImGui::GetContentRegionAvail().y - 2 * S);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("cl", ImVec2(w, h));
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const bool hov = ImGui::IsItemHovered();
    const ImVec2 b0 = p, b1(p.x + w, p.y + h - 16 * S);
    dl->AddRectFilled(b0, b1, col(kBg), 8 * S);
    const double fpbar = s.framesPerBar();
    const int64_t pos = engine_ && engine_->currentSong() == myIdx ? std::max<int64_t>(0, engine_->positionFrames()) : 0;
    const int totalBars = s.sections.empty() ? 1 : s.sections.back().startBar + s.sections.back().lengthBars - 1;
    const int barNow = int(std::floor(double(pos - s.gridOffset) / fpbar)) + 1;  // compasso atual (1…)
    const int win = std::max(1, std::min(16, totalBars));
    const int first = std::clamp(((barNow - 1) / win) * win + 1, 1, std::max(1, totalBars - win + 1));
    const float bwid = w / float(win);
    const int beats = std::max(1, s.beatsPerBar);
    for (int k = 0; k < win; ++k) {
        const int bar = first + k;
        const float x0 = p.x + float(k) * bwid;
        const bool isCount = e.clickCount && bar == 1;
        const bool past = bar < barNow, now = bar == barNow;
        const ImVec4 base = isCount ? kMuted : busColor(palco::BusClick);
        dl->AddRectFilled(ImVec2(x0 + 1 * S, b0.y + 1 * S), ImVec2(x0 + bwid - 1 * S, b1.y - 1 * S), col(base, now ? 0.22f : past ? 0.10f : 0.05f), 6 * S);
        for (int bt = 0; bt < beats; ++bt) {
            const float bx = x0 + bwid * (float(bt) + 0.5f) / float(beats);
            const bool acc = bt == 0 || (e.clickMeter == 3 && bt == 3);
            const float th = (acc ? 26.0f : 14.0f) * S;
            dl->AddLine(ImVec2(bx, (b0.y + b1.y) / 2 - th), ImVec2(bx, (b0.y + b1.y) / 2 + th), col(base, acc ? 0.9f : 0.5f), (acc ? 3.0f : 2.0f) * S);
        }
        char num[16];
        if (isCount) std::snprintf(num, sizeof num, "contagem");
        else std::snprintf(num, sizeof num, "%d", e.clickCount ? bar - 1 : bar);
        text(dl, uiFonts().label, ImVec2(x0 + 6 * S, b1.y + 1 * S), kMuted, num);
        if (clicked && engine_ && !engine_->isPlaying() && ImGui::GetIO().MousePos.x >= x0 && ImGui::GetIO().MousePos.x < x0 + bwid)
            engine_->seek(s.barToFrame(bar));  // parado: escolhe de onde começar
    }
    // agulha
    if (barNow >= first && barNow < first + win) {
        const double inBar = (double(pos - s.gridOffset) / fpbar) - double(barNow - 1);
        const float nx = p.x + (float(barNow - first) + float(std::clamp(inBar, 0.0, 1.0))) * bwid;
        dl->AddLine(ImVec2(nx, b0.y), ImVec2(nx, b1.y), col(1, 1, 1, 0.9f), 2 * S);
        dl->AddCircleFilled(ImVec2(nx, b0.y + 4 * S), 4 * S, col(1, 1, 1, 0.95f), 12);
    }
    if (hov) ImGui::SetTooltip("Parado: clique num compasso para começar dali");
}

// ---------- Click livre ----------

void TesterApp::applyFreeClick(bool on) {
    if (!engine_) return;
    static const int beats[] = {2, 3, 4, 6};
    engine_->setFreeClick(on, freeBpm_, beats[std::clamp(freeMeter_, 0, 3)], freeMeter_ == 3, freeAccent_);
}

// ---------- Contagem falada ----------

std::string TesterApp::countDir() const { return u8of(fs::u8path(platform::dataDir()) / "contagem"); }

void TesterApp::reloadCountVoice() {
    auto v = std::make_shared<palco::CountVoice>();
    std::string err;
    if (palco::loadCountVoice(countDir(), *v, err)) {
        countVoice_ = v;
        countErr_.clear();
        std::ifstream f(fs::u8path(countDir()) / "voz.txt");
        std::string n;
        std::getline(f, n);
        countVoiceName_ = n.empty() ? "gravações da pasta" : n;
        if (engine_) engine_->setCountVoice(*v);
    } else {
        countVoice_.reset();
        countErr_ = err;
    }
}

void TesterApp::wantCountVoice() {
    if (countVoice_ || (countGen_ && countGen_->state.load() == 1)) return;
    reloadCountVoice();
    std::error_code ec;
    // Grava com a voz do computador só se a pasta não tiver o 1.wav (nunca por cima das gravações da pessoa).
    if (countVoice_ || countTried_ || fs::exists(fs::u8path(countDir()) / "1.wav", ec)) return;
    countTried_ = true;
    auto g = std::make_shared<CountGen>();
    countGen_ = g;
    const std::string dir = countDir();
    std::thread([g, dir] {
        std::string name, err;
        const bool ok = platform::synthesizeCountVoice(dir, name, err);
        g->name = name;
        g->err = err;
        g->state.store(ok ? 2 : 3);
    }).detach();
}

void TesterApp::pollCountVoice() {
    if (!countGen_) return;
    const int st = countGen_->state.load();
    if (st == 1) return;
    if (st == 2) reloadCountVoice();
    else countErr_ = countGen_->err.empty() ? "a voz do computador não respondeu" : countGen_->err;
    countGen_.reset();
}

void TesterApp::applySpokenCount() {
    if (!engine_) return;
    if (countVoice_) engine_->setCountVoice(*countVoice_);
    engine_->setSpokenCount(countOn_, std::pow(10.0f, countDb_ / 20.0f));
}

// Caixa do CLICK: BPM (digitar, ±1, ±5, Tap), compasso, acento e "Usar BPM da música".
void TesterApp::drawClickPopup() {
    const float S = ui();
    if (openClickPop_) {
        openClickPop_ = false;
        std::snprintf(bpmBuf_, sizeof bpmBuf_, "%g", std::round(freeBpm_ * 10) / 10);
        taps_.clear();
        ImGui::OpenPopup("clickpop");
    }
    const float w = 340 * S;
    placePopup(ImVec2(clickAt_[0], clickAt_[1]), ImVec2(clickAt_[2], clickAt_[3]), ImVec2(w, 540 * S));
    ImGui::SetNextWindowSize(ImVec2(w, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 10 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * S, 12 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    ImGui::PushStyleColor(ImGuiCol_Border, kFieldLine);
    if (ImGui::BeginPopup("clickpop")) {
        const bool fc = engine_ && engine_->isFreeClickOn();
        const bool playing = engine_ && engine_->isPlaying();
        bool changed = false;
        auto setBpm = [&](double b) {
            freeBpm_ = std::clamp(std::round(b * 10) / 10, 40.0, 240.0);
            std::snprintf(bpmBuf_, sizeof bpmBuf_, "%g", freeBpm_);
            changed = true;
        };
        // título + ligar/desligar
        ImGui::PushFont(F(uiFonts().title));
        ImGui::TextUnformatted("Click livre");
        ImGui::PopFont();
        ImGui::SameLine(ImGui::GetContentRegionMax().x - 110 * S);
        ImGui::BeginDisabled(playing && !fc);
        if (button(fc ? "Desligar" : "Ligar", fc ? BtnSecondary : BtnPrimary, ImVec2(110 * S, 32 * S),
                   playing ? "Pare a música para usar o click livre" : nullptr))
            applyFreeClick(!fc);
        ImGui::EndDisabled();
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, playing ? "Pare a música para usar o click livre" : "Sai pela saída e pelo fader do Click");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, 2 * S));
        // BPM grande, digitável
        {
            ImGui::PushFont(F(uiFonts().heavy));
            ImGui::SetNextItemWidth(150 * S);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, kBtn);
            ImGui::InputText("##bpm", bpmBuf_, sizeof bpmBuf_, ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_AutoSelectAll);
            ImGui::PopStyleColor();
            ImGui::PopFont();
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                std::string t = bpmBuf_;
                std::replace(t.begin(), t.end(), ',', '.');
                const double v = std::atof(t.c_str());
                if (v > 0) setBpm(v);
                else std::snprintf(bpmBuf_, sizeof bpmBuf_, "%g", freeBpm_);
            }
            ImGui::SameLine(0, 10 * S);
            ImGui::BeginGroup();
            ImGui::Dummy(ImVec2(0, 6 * S));
            ImGui::PushFont(F(uiFonts().mid));
            ImGui::TextColored(kMuted, "BPM");
            ImGui::PopFont();
            // tempo do compasso piscando
            static const int beatsOf[] = {2, 3, 4, 6};
            const int nb = beatsOf[std::clamp(freeMeter_, 0, 3)];
            const int cb = fc && engine_ ? engine_->freeClickBeat() : -1;
            ImDrawList* pl = ImGui::GetWindowDrawList();
            const ImVec2 d0 = ImGui::GetCursorScreenPos() + ImVec2(5 * S, 8 * S);
            for (int k = 0; k < nb; ++k) {
                const bool acc = freeAccent_ && (k == 0 || (freeMeter_ == 3 && k == 3));
                pl->AddCircleFilled(d0 + ImVec2(float(k) * 14 * S, 0), (acc ? 5.0f : 4.0f) * S, col(k == cb ? kAccent : ImVec4(1, 1, 1, 0.12f)), 16);
            }
            ImGui::Dummy(ImVec2(float(nb) * 14 * S, 16 * S));
            ImGui::EndGroup();
        }
        // −5 −1 +1 +5
        {
            const float bw2 = (ImGui::GetContentRegionAvail().x - 3 * 6 * S) / 4;
            if (button("−5", BtnSecondary, ImVec2(bw2, 34 * S))) setBpm(freeBpm_ - 5);
            ImGui::SameLine(0, 6 * S);
            if (button("−1", BtnSecondary, ImVec2(bw2, 34 * S))) setBpm(freeBpm_ - 1);
            ImGui::SameLine(0, 6 * S);
            if (button("+1", BtnSecondary, ImVec2(bw2, 34 * S))) setBpm(freeBpm_ + 1);
            ImGui::SameLine(0, 6 * S);
            if (button("+5", BtnSecondary, ImVec2(bw2, 34 * S))) setBpm(freeBpm_ + 5);
        }
        // Tap: média dos últimos 4 intervalos
        if (button("Tap", BtnSecondary, ImVec2(-1, 40 * S), "Toque no ritmo; o BPM é a média dos últimos toques")) {
            const double now = ImGui::GetTime();
            if (!taps_.empty() && now - taps_.back() > 2.0) taps_.clear();
            taps_.push_back(now);
            if (taps_.size() > 5) taps_.erase(taps_.begin());
            if (taps_.size() >= 2) setBpm(60.0 * double(taps_.size() - 1) / (taps_.back() - taps_.front()));
        }
        ImGui::Dummy(ImVec2(0, 2 * S));
        // compasso
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "COMPASSO");
        ImGui::PopFont();
        {
            const float bw2 = (ImGui::GetContentRegionAvail().x - 3 * 6 * S) / 4;
            for (int m = 0; m < 4; ++m) {
                if (m) ImGui::SameLine(0, 6 * S);
                ImGui::PushID(m);
                if (button(kMeterNames[m], m == freeMeter_ ? BtnPrimary : BtnSecondary, ImVec2(bw2, 34 * S),
                           m == 3 ? "6 colcheias por compasso, acento a cada 3" : nullptr)) {
                    freeMeter_ = m;
                    changed = true;
                }
                ImGui::PopID();
            }
        }
        if (toggleSwitch("accent", "Acento no tempo 1", &freeAccent_)) changed = true;
        // usar o andamento da música atual
        {
            const int cur = engine_ ? engine_->currentSong() : -1;
            const palco::Song* s = cur >= 0 && cur < int(songs_.size()) ? songs_[size_t(cur)].master.get() : nullptr;
            char lab[64];
            if (s) std::snprintf(lab, sizeof lab, "Usar BPM da música (%g, %d/4)", std::round(s->bpm * 10) / 10, s->beatsPerBar);
            else std::snprintf(lab, sizeof lab, "Usar BPM da música");
            ImGui::BeginDisabled(!s);
            if (button(lab, BtnSecondary, ImVec2(-1, 36 * S)) && s) {
                setBpm(s->bpm);
                freeMeter_ = s->beatsPerBar == 2 ? 0 : s->beatsPerBar == 3 ? 1 : s->beatsPerBar == 6 ? 3 : 2;
            }
            ImGui::EndDisabled();
        }
        // contagem falada: vale para as músicas (não para o click livre)
        ImGui::Dummy(ImVec2(0, 4 * S));
        {
            const ImVec2 a = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddLine(a, a + ImVec2(ImGui::GetContentRegionAvail().x, 0), col(kFieldLine), 1 * S);
        }
        ImGui::Dummy(ImVec2(0, 4 * S));
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "CONTAGEM FALADA");
        ImGui::PopFont();
        if (toggleSwitch("spoken", "Falar \"1, 2, 3, 4\"", &countOn_,
                         "Antes da música (e nas seções \"Contagem\"), uma voz fala o número de cada tempo junto com o click. "
                         "Sai pela saída e pelo fader do Click.")) {
            if (countOn_) wantCountVoice();
            applySpokenCount();
            saveSettings();
        }
        const bool generating = countGen_ && countGen_->state.load() == 1;
        if (countOn_ || generating) {
            if (slider("spokenvol", &countDb_, -12, 6, "%+.0f dB", ImGui::GetContentRegionAvail().x, "Volume da voz em relação ao click")) {
                applySpokenCount();
                saveSettings();
            }
            ImGui::PushFont(F(uiFonts().label));
            if (generating) ImGui::TextColored(kMuted, "Preparando a voz do computador...");
            else if (countVoice_) ImGui::TextColored(kMuted, "Voz: %s", countVoiceName_.c_str());
            else if (!countErr_.empty()) ImGui::TextColored(kAmber, "Sem voz: %s", countErr_.c_str());
            ImGui::PopFont();
            const float bw2 = (ImGui::GetContentRegionAvail().x - 6 * S) / 2;
            if (button("Abrir pasta", BtnSecondary, ImVec2(bw2, 32 * S),
                       "Para usar a sua voz: grave 1.wav, 2.wav, 3.wav, 4.wav... (uma palavra por arquivo), troque os desta pasta e clique em Recarregar")) {
                std::error_code ec;
                fs::create_directories(fs::u8path(countDir()), ec);
                platform::openPath(countDir());
            }
            ImGui::SameLine(0, 6 * S);
            ImGui::BeginDisabled(generating);
            if (button("Recarregar", BtnSecondary, ImVec2(bw2, 32 * S), "Lê de novo as vozes da pasta")) {
                countVoice_.reset();
                countTried_ = false;
                wantCountVoice();
            }
            ImGui::EndDisabled();
        }
        if (changed) {
            if (fc) applyFreeClick(true);  // tocando: muda na hora, sem reiniciar
            saveSettings();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

// ---------- Biblioteca ----------

std::string TesterApp::defaultLibraryDir() {
    const fs::path p = fs::u8path(platform::documentsDir()) / "Palco" / "VS";
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::string TesterApp::libraryRoot() const { return libraryDir_.empty() ? defaultLibraryDir() : libraryDir_; }

void TesterApp::setLibraryDir(const std::string& p0) {
    std::string p = p0;
    p.erase(std::remove(p.begin(), p.end(), '"'), p.end());
    while (!p.empty() && (p.back() == ' ' || p.back() == '\\' || p.back() == '/')) p.pop_back();
    while (!p.empty() && p.front() == ' ') p.erase(p.begin());
    if (p.empty()) return;
    if (p.size() == 2 && p[1] == ':') p += "\\";  // "E:" -> raiz do disco
    libraryDir_ = p;
    if (!libraryOverride_) libraryConfig_ = p;
    std::snprintf(libPathBuf_, sizeof libPathBuf_, "%s", p.c_str());
    lib_.clear();
    libLoaded_ = false;
    libScanAt_ = -100;
    libCheckAt_ = -100;
    missingCheckAt_ = 0;
    saveSettings();
}

// Música da setlist que vem desta pasta de VS (-1 = nenhuma).
int TesterApp::entryFor(const std::string& folder) const {
    const std::string want = palco::foldForCompare(folder);
    for (int i = 0; i < int(songs_.size()); ++i) {
        const Entry& e = songs_[size_t(i)];
        if (palco::foldForCompare(e.report.folder) == want || palco::foldForCompare(e.source) == want) return i;
    }
    return -1;
}

// "Pronto", "Novo", "Preparando…", "Na fila" ou "Verificar".
std::string TesterApp::vsState(const palco::VsInfo& v) const {
    const std::string k = palco::foldForCompare(v.folder);
    if (prepActive_ && palco::foldForCompare(prepNow_) == k) return "Preparando…";
    for (const auto& l : loads_)
        if ((l.flags & LoadWritePalco) && palco::foldForCompare(l.source) == k) return "Preparando…";
    for (const auto& q : prepQueue_)
        if (palco::foldForCompare(q) == k) return "Na fila";
    if (v.ready) return "Pronto";
    if (!v.palcoFile.empty()) return "Verificar";
    return "Novo";
}

void TesterApp::startPrepare(const std::string& folder) {
    if (palco::foldForCompare(prepNow_) == palco::foldForCompare(folder) && prepActive_) return;
    for (const auto& q : prepQueue_)
        if (palco::foldForCompare(q) == palco::foldForCompare(folder)) return;
    prepQueue_.push_back(folder);
}

// Uma vez por quadro: biblioteca (varredura em segundo plano), preparação e músicas indisponíveis.
void TesterApp::pollLibrary() {
    const double now = ImGui::GetTime();
    const std::string root = libraryRoot();
    std::error_code ec;
    if (now - libCheckAt_ > 3.0) {
        libCheckAt_ = now;
        const bool was = libMissing_;
        libMissing_ = !fs::is_directory(fs::u8path(palco::resolvePath(root)), ec);
        if (was && !libMissing_) libScanAt_ = -100, missingCheckAt_ = 0;  // a pasta voltou (SSD reconectado)
    }
    // varredura: com a Biblioteca ou o seletor na tela, a cada 10 s (ou quando pedirem)
    if (libScanning_ && libScan_.valid() && libScan_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        lib_ = libScan_.get();
        libScanning_ = false;
        libLoaded_ = true;
        lib_.erase(std::remove_if(lib_.begin(), lib_.end(), [](const palco::VsInfo& v) { return fs::u8path(v.folder).filename() == fs::u8path("Medleys"); }),
                   lib_.end());
        for (const auto& md : listMedleys()) {
            palco::VsInfo v;
            v.folder = md.path;
            v.title = md.name;
            v.artist = "Medley";
            v.stems = md.segments;
            v.ready = true;
            lib_.push_back(v);
        }
    }
    const bool wantLib = view_ == 6 || ImGui::IsPopupOpen("libpicker", ImGuiPopupFlags_AnyPopupId) || !libLoaded_;
    if (!libScanning_ && wantLib && now - libScanAt_ > 10.0) {
        libScanAt_ = now;
        if (libMissing_) {
            lib_.clear();
            libLoaded_ = true;
        } else {
            libScanning_ = true;
            libScan_ = std::async(std::launch::async, [root] {
#ifdef _WIN32
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
                auto r = palco::scanLibrary(root);
#ifdef _WIN32
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
#endif
                return r;
            });
        }
    }
    // "Preparar": um VS por vez, em segundo plano e com prioridade baixa
    if (prepActive_ && prepJob_.valid() && prepJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const std::string err = prepJob_.get();
        prepActive_ = false;
        if (!err.empty()) {
            const auto u = fs::u8path(prepNow_).filename().u8string();
            libMessage_ = "Não consegui preparar " + std::string(u.begin(), u.end()) + ": " + err;
        }
        prepNow_.clear();
        libScanAt_ = -100;
    }
    if (!prepActive_ && !prepQueue_.empty()) {
        prepNow_ = prepQueue_.front();
        prepQueue_.pop_front();
        prepActive_ = true;
        prepAt_ = now;
        const std::string folder = prepNow_;
        prepJob_ = std::async(std::launch::async, [folder] {
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#endif
            std::string palcoPath, err;
            const bool ok = palco::prepareVs(folder, 48000, palcoPath, err);
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
#endif
            return ok ? std::string() : (err.empty() ? std::string("erro desconhecido") : err);
        });
    }
    // teste automático (PALCO_TESTE_BIB="início do nome"): adiciona esse VS à setlist quando a lista estiver lida
    if (!testLibAdd_.empty() && libLoaded_ && !libScanning_ && loads_.empty())
        for (const auto& v : lib_)
            if (palco::foldForCompare(v.title).rfind(palco::foldForCompare(testLibAdd_), 0) == 0) {
                testLibAdd_.clear();
                addVs(v, false);
                break;
            }
    // músicas indisponíveis: voltam sozinhas quando a pasta aparecer (só com a música parada)
    if (!missing_.empty() && now - missingCheckAt_ > 3.0 && !(engine_ && engine_->isPlaying())) {
        missingCheckAt_ = now;
        for (size_t i = 0; i < missing_.size();) {
            const std::string real = palco::fromSetlistPath(missing_[i].stored, root);
            if (real.rfind("lib:", 0) != 0 && fs::exists(fs::u8path(real), ec)) {
                startLoad(real, missing_[i].demoBpm, missing_[i].demoKey, missing_[i].t, 0, -1, double(missing_[i].pos));
                missing_.erase(missing_.begin() + long(i));
            } else {
                ++i;
            }
        }
    }
}

// Adiciona à setlist (ou abre só para ouvir/editar, temp). VS novo é importado em segundo plano e
// ganha o .palco na pasta.
void TesterApp::addVs(const palco::VsInfo& v, bool temp) {
    const int have = entryFor(v.folder);
    if (have >= 0 && songs_[size_t(have)].temp && !temp) {  // estava só ouvindo: passa a fazer parte da setlist
        songs_[size_t(have)].temp = false;
        saveSettings();
        libMessage_ = v.title + " entrou na setlist.";
        return;
    }
    if (temp && have >= 0) {  // já está aberta: só vai até ela
        if (engine_ && !engine_->isPlaying()) engine_->goToSong(have);
        selected_ = have;
        view_ = 0;
        return;
    }
    if (temp && !(engine_ && engine_->isPlaying())) {  // só uma música "ouvindo" por vez
        for (int i = int(songs_.size()) - 1; i >= 0; --i)
            if (songs_[size_t(i)].temp && !editingThis(songs_[size_t(i)])) {
                songs_.erase(songs_.begin() + i);
                if (editSong_ > i) --editSong_;
            }
        pushSetlist();
    }
    int flags = (temp ? (LoadTemp | LoadGoTo) : 0);
    if (!v.ready) flags |= LoadWritePalco | LoadLowPrio;
    startLoad(v.folder, 0, 0, Transition{}, flags);
    libMessage_ = temp ? "Abrindo " + v.title + "…" : v.title + (v.ready ? " entrou na setlist." : " entrou na setlist (preparando…).");
}

namespace {
struct LibCol { const char* name; float w; int sort; };
}  // namespace

// Lista dos VS (Biblioteca e seletor do "+ música"). picker: versão compacta, um clique adiciona.
bool TesterApp::drawVsList(bool picker) {
    const float S = ui();
    bool added = false;
    // filtro e ordem
    const std::string q = palco::foldForCompare(libSearch_);
    std::vector<int> idx;
    for (int i = 0; i < int(lib_.size()); ++i) {
        const auto& v = lib_[size_t(i)];
        if (libOnlyNew_ && !picker && v.ready) continue;
        if (!q.empty() && palco::foldForCompare(v.title + " " + v.artist).find(q) == std::string::npos) continue;
        idx.push_back(i);
    }
    auto stateRank = [&](const palco::VsInfo& v) { return v.ready ? 1 : 0; };
    std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) {
        const auto& x = lib_[size_t(a)];
        const auto& y = lib_[size_t(b)];
        int c = 0;
        switch (libSort_) {
            case 2: c = palco::foldForCompare(x.artist).compare(palco::foldForCompare(y.artist)); break;
            case 3: c = (x.key > y.key) - (x.key < y.key); break;
            case 4: c = (x.bpm > y.bpm) - (x.bpm < y.bpm); break;
            case 5: c = (x.beatsPerBar > y.beatsPerBar) - (x.beatsPerBar < y.beatsPerBar); break;
            case 6: c = (x.seconds > y.seconds) - (x.seconds < y.seconds); break;
            case 7: c = (x.stems > y.stems) - (x.stems < y.stems); break;
            case 8: c = stateRank(x) - stateRank(y); break;
            default: c = palco::foldForCompare(x.title).compare(palco::foldForCompare(y.title)); break;
        }
        if (c == 0) c = palco::foldForCompare(x.title).compare(palco::foldForCompare(y.title));
        return libDesc_ ? c > 0 : c < 0;
    });

    // colunas
    std::vector<LibCol> cols;
    if (picker)
        cols = {{"", 52, 0}, {"Nome", -1, 1}, {"Tom", 56, 3}, {"BPM", 64, 4}, {"Duração", 72, 6}, {"Estado", 112, 8}, {"", 100, 0}};
    else
        cols = {{"", 56, 0},       {"Nome", -1, 1},       {"Artista", 170, 2}, {"Tom", 56, 3},  {"BPM", 64, 4},
                {"Compasso", 84, 5}, {"Duração", 76, 6}, {"Stems", 62, 7},   {"Estado", 118, 8}, {"", 200, 0}};
    const float fullW = ImGui::GetContentRegionAvail().x;
    float fixedW = 0;
    for (const auto& c : cols)
        if (c.w > 0) fixedW += c.w * S;
    std::vector<float> cx(cols.size() + 1);
    {
        float x = 0;
        for (size_t i = 0; i < cols.size(); ++i) {
            cx[i] = x;
            x += cols[i].w > 0 ? cols[i].w * S : std::max(160 * S, fullW - fixedW - 14 * S);
        }
        cx[cols.size()] = x;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // cabeçalho (clique ordena)
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float hh = 28 * S;
        for (size_t i = 0; i < cols.size(); ++i) {
            if (!cols[i].name[0]) continue;
            ImGui::SetCursorScreenPos(ImVec2(p.x + cx[i], p.y));
            ImGui::PushID(int(i));
            if (ImGui::InvisibleButton("h", ImVec2(cx[i + 1] - cx[i], hh)) && cols[i].sort) {
                if (libSort_ == cols[i].sort) libDesc_ = !libDesc_;
                else libSort_ = cols[i].sort, libDesc_ = false;
            }
            const bool hv = ImGui::IsItemHovered();
            ImGui::PopID();
            const bool on = libSort_ == cols[i].sort;
            std::string label = cols[i].name;
            if (on) label += libDesc_ ? "  \xE2\x86\x93" : "  \xE2\x86\x91";
            text(dl, uiFonts().label, ImVec2(p.x + cx[i] + 6 * S, p.y + 7 * S), on ? kText : hv ? lighten(kMuted, 0.3f) : kMuted, label.c_str());
        }
        dl->AddLine(ImVec2(p.x, p.y + hh), ImVec2(p.x + fullW, p.y + hh), col(kLine));
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + hh + 4 * S));
    }
    ImGui::BeginChild(picker ? "pickrows" : "librows", ImVec2(0, 0), ImGuiChildFlags_None);
    ImDrawList* rl = ImGui::GetWindowDrawList();
    const float rowH = (picker ? 50 : 56) * S;
    ImGuiListClipper clip;
    clip.Begin(int(idx.size()), rowH + 2 * S);
    while (clip.Step()) {
        for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
            const palco::VsInfo& v = lib_[size_t(idx[size_t(r)])];
            ImGui::PushID(v.folder.c_str());
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x;
            const float actX = p.x + cx[cols.size() - 1];
            ImGui::InvisibleButton("row", ImVec2(cx[cols.size() - 1], rowH));
            const bool hovered = ImGui::IsItemHovered();
            const bool sel = palco::foldForCompare(libSel_) == palco::foldForCompare(v.folder);
            if (ImGui::IsItemClicked()) libSel_ = v.folder;
            if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                if (picker) {
                    addVs(v, false);
                    added = true;
                } else {
                    addVs(v, true);  // abre para ouvir/editar, sem entrar na setlist
                }
            }
            if (hovered)
                ImGui::SetTooltip(picker ? "%s\nClique duplo ou \"+ Setlist\": adiciona"
                                         : "%s\nClique duplo: abre para ouvir/editar (sem entrar na setlist)",
                                  v.folder.c_str());
            const float h = anim(ImGui::GetItemID(), hovered);
            rl->AddRectFilled(p, p + ImVec2(w, rowH), col(sel ? alpha(kAccent, 0.09f) : ImVec4(1, 1, 1, 0.025f + 0.03f * h)), 8 * S);
            if (sel) rl->AddRect(p, p + ImVec2(w, rowH), col(kAccent, 0.4f), 8 * S);
            const float cyMid = p.y + rowH / 2;
            // capa pelas iniciais
            {
                const ImVec4 c = songColor(v.title);
                const float cs = rowH - 14 * S;
                const ImVec2 ca(p.x + 8 * S, p.y + 7 * S);
                gradRectDiag(rl, ca, ca + ImVec2(cs, cs), lighten(c, 0.12f), darken(c, 0.42f), 7 * S);
                textCentered(rl, uiFonts().mid, ca + ImVec2(cs / 2, cs / 2), ImVec4(1, 1, 1, 0.95f), initials(v.title).c_str());
            }
            const int inSet = entryFor(v.folder);
            auto cell = [&](size_t ci, const std::string& t, const ImVec4& c) {
                const float cw = cx[ci + 1] - cx[ci] - 10 * S;
                text(rl, uiFonts().mid, ImVec2(p.x + cx[ci] + 6 * S, cyMid - FS(uiFonts().mid) / 2 - 1 * S), c, ellipsize(uiFonts().mid, t, cw).c_str());
            };
            // nome (e artista embaixo, no seletor)
            {
                const float nx = p.x + cx[1] + 6 * S, nw = cx[2] - cx[1] - 12 * S;
                const bool sub = picker && !v.artist.empty();
                const float ty = sub ? p.y + 7 * S : cyMid - FS(uiFonts().title) / 2 - 1 * S;
                const float chipW = inSet >= 0 ? 92 * S : 0;
                const std::string nm = ellipsize(uiFonts().title, v.title, nw - chipW);
                text(rl, uiFonts().title, ImVec2(nx, ty), kText, nm.c_str());
                if (sub) text(rl, uiFonts().label, ImVec2(nx, p.y + 29 * S), kMuted, ellipsize(uiFonts().label, v.artist, nw).c_str());
                if (inSet >= 0)
                    chip(rl, ImVec2(nx + textSize(uiFonts().title, nm.c_str()).x + 10 * S, ty + 1 * S), songs_[size_t(inSet)].temp ? "ouvindo" : "na setlist",
                         alpha(kAccent, 0.14f), lighten(kAccent, 0.1f));
            }
            char b[48];
            size_t ci = 2;
            if (!picker) {
                cell(ci, v.artist.empty() ? "—" : v.artist, v.artist.empty() ? kMuted : lighten(kMuted, 0.25f));
                ++ci;
            }
            cell(ci, v.key >= 0 ? kKeys[v.key] : "—", v.key >= 0 ? kText : kMuted);
            ++ci;
            std::snprintf(b, sizeof b, "%g", std::round(v.bpm * 10) / 10);
            cell(ci, v.bpm > 0 ? b : "—", v.bpm > 0 ? kText : kMuted);
            ++ci;
            if (!picker) {
                std::snprintf(b, sizeof b, "%d/4", v.beatsPerBar);
                cell(ci, b, lighten(kMuted, 0.25f));
                ++ci;
            }
            cell(ci, v.seconds > 0 ? fmtTime(v.seconds) : "—", v.seconds > 0 ? kText : kMuted);
            ++ci;
            if (!picker) {
                std::snprintf(b, sizeof b, "%d", v.stems);
                cell(ci, b, lighten(kMuted, 0.25f));
                ++ci;
            }
            // estado
            const std::string st = vsState(v);
            {
                const float sx = p.x + cx[ci] + 6 * S, sy = cyMid - 11 * S;
                if (st == "Preparando…") {
                    const ImVec2 sc(sx + 8 * S, cyMid);
                    const float a0 = float(ImGui::GetTime()) * 5.0f;
                    rl->PathArcTo(sc, 7 * S, a0, a0 + 4.2f, 20);
                    rl->PathStroke(col(kAccent), 0, 2 * S);
                    std::string t = "Preparando";
                    if (prepActive_ && palco::foldForCompare(prepNow_) == palco::foldForCompare(v.folder)) t += " " + fmtTime(ImGui::GetTime() - prepAt_);
                    text(rl, uiFonts().label, ImVec2(sx + 20 * S, cyMid - FS(uiFonts().label) / 2 - 1 * S), kAccent, t.c_str());
                } else if (st == "Pronto") {
                    chip(rl, ImVec2(sx, sy), "Pronto", alpha(kAccent, 0.16f), lighten(kAccent, 0.1f));
                } else if (st == "Verificar") {
                    chip(rl, ImVec2(sx, sy), "Verificar", alpha(kAmber, 0.16f), kAmber);
                    if (ImGui::IsMouseHoveringRect(ImVec2(sx, sy), ImVec2(sx + 90 * S, sy + 22 * S))) ImGui::SetTooltip("%s", v.problem.c_str());
                } else if (st == "Na fila") {
                    chip(rl, ImVec2(sx, sy), "Na fila", ImVec4(1, 1, 1, 0.06f), kMuted);
                } else {
                    chip(rl, ImVec2(sx, sy), "Novo", alpha(kBlue, 0.16f), lighten(kBlue, 0.15f));
                }
            }
            // ações
            {
                const float bh = 32 * S;
                float bx = actX + 4 * S;
                if (!picker) {
                    if (st == "Novo") {
                        ImGui::SetCursorScreenPos(ImVec2(bx, cyMid - bh / 2));
                        if (button("Preparar", BtnSecondary, ImVec2(92 * S, bh), "Importa agora (seções, guia…) e grava o .palco na pasta, em segundo plano"))
                            startPrepare(v.folder);
                    }
                    if (st == "Pronto" && !v.palcoFile.empty()) {
                        ImGui::SetCursorScreenPos(ImVec2(bx, cyMid - bh / 2));
                        if (button("Reimportar", BtnSecondary, ImVec2(92 * S, bh), "Reimportar do zero: guarda o .palco atual como cópia e importa de novo (os áudios não mudam)")) {
                            reimportFolder_ = v.folder;
                            reimportPalco_ = v.palcoFile;
                        }
                    }
                    bx += 98 * S;
                }
                ImGui::SetCursorScreenPos(ImVec2(bx, cyMid - bh / 2));
                const bool onlyListening = inSet >= 0 && songs_[size_t(inSet)].temp;
                if (button(onlyListening ? "Manter" : "+ Setlist", BtnPrimary, ImVec2(94 * S, bh),
                           onlyListening ? "Esta música está aberta só para ouvir: coloca na setlist"
                                         : "Coloca no fim da setlist (a mesma música pode entrar mais de uma vez)")) {
                    addVs(v, false);
                    added = true;
                }
            }
            ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rowH + 2 * S));
            ImGui::Dummy(ImVec2(0, 0));
            ImGui::PopID();
        }
    }
    clip.End();
    if (idx.empty()) {
        ImGui::Dummy(ImVec2(0, 10 * S));
        ImGui::PushFont(F(uiFonts().mid));
        if (libMissing_)
            ImGui::TextColored(kMuted, "Sem biblioteca no momento.");
        else if (!libLoaded_ || libScanning_)
            ImGui::TextColored(kMuted, "Lendo a pasta…");
        else if (lib_.empty())
            ImGui::TextColored(kMuted, "Nenhum VS nesta pasta. Coloque cada VS numa subpasta (o nome da pasta vira o nome da música).");
        else
            ImGui::TextColored(kMuted, "Nada encontrado com esse filtro.");
        ImGui::PopFont();
    }
    ImGui::EndChild();
    return added;
}

void TesterApp::drawLibrary() {
    const float S = ui();
    ImGui::BeginChild("library", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
    int nNew = 0, nReady = 0;
    for (const auto& v : lib_) {
        nReady += v.ready ? 1 : 0;
        nNew += vsState(v) == "Novo" ? 1 : 0;
    }
    // título
    {
        ImGui::PushFont(F(uiFonts().section));
        ImGui::TextUnformatted("Biblioteca");
        ImGui::PopFont();
        ImGui::SameLine(0, 14 * S);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 8 * S);
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "%d VS  ·  %d pronto(s)  ·  %d novo(s)", int(lib_.size()), nReady, int(lib_.size()) - nReady);
        ImGui::PopFont();
    }
    ImGui::Dummy(ImVec2(0, 2 * S));
    // pasta da biblioteca (colar/digitar ou escolher)
    {
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "PASTA DA BIBLIOTECA  ·  um VS por subpasta; pode ser um SSD externo");
        ImGui::PopFont();
        const float bw = 120 * S;
        const bool enter = textField("##libpath", "Cole ou digite o caminho (ex.: E:\\VS)", libPathBuf_, sizeof libPathBuf_,
                                     ImGui::GetContentRegionAvail().x - 2 * bw - 16 * S, ImGuiInputTextFlags_EnterReturnsTrue);
        const bool leftField = ImGui::IsItemDeactivatedAfterEdit();
        ImGui::SameLine(0, 8 * S);
        if (button("Escolher…", BtnSecondary, ImVec2(bw, 40 * S), "Escolher a pasta onde ficam todos os VS (um por subpasta)")) {
            startPick(2);  // a janela de escolher abre numa thread própria; o Palco continua desenhando
        }
        ImGui::SameLine(0, 8 * S);
        if (button("Atualizar", BtnSecondary, ImVec2(bw, 40 * S), "Ler a pasta de novo agora")) libScanAt_ = -100, libCheckAt_ = -100;
        if ((enter || leftField) && std::string(libPathBuf_) != libraryRoot()) setLibraryDir(libPathBuf_);
        if (libMissing_) {
            ImGui::PushFont(F(uiFonts().mid));
            ImGui::TextColored(kAmber, "Biblioteca não encontrada: %s. Conecte o disco ou escolha a pasta.", libraryRoot().c_str());
            ImGui::PopFont();
        }
        if (!missing_.empty()) {
            ImGui::PushFont(F(uiFonts().label));
            ImGui::TextColored(kAmber, "%d música(s) da setlist indisponível(is): voltam sozinhas quando a pasta aparecer.", int(missing_.size()));
            ImGui::PopFont();
        }
    }
    ImGui::Dummy(ImVec2(0, 4 * S));
    // busca, filtro e "Preparar todos"
    {
        textField("##libsearch", "Buscar por nome ou artista", libSearch_, sizeof libSearch_, 360 * S);
        ImGui::SameLine(0, 16 * S);
        const float y0 = ImGui::GetCursorPosY();
        ImGui::SetCursorPosY(y0 + 7 * S);
        toggleSwitch("onlynew", "Só novos", &libOnlyNew_, "Mostrar só os VS que ainda não foram preparados");
        const bool busy = prepActive_ || !prepQueue_.empty();
        ImGui::SameLine(0, 18 * S);
        ImGui::SetCursorPosY(y0);
        if (busy) {
            char t[64];
            std::snprintf(t, sizeof t, "Cancelar preparação (%d na fila)", int(prepQueue_.size()));
            if (button(t, BtnSecondary, ImVec2(0, 40 * S), "Esvazia a fila; o VS que está sendo preparado agora termina")) prepQueue_.clear();
        } else {
            char t[64];
            std::snprintf(t, sizeof t, "Preparar todos os novos (%d)", nNew);
            ImGui::BeginDisabled(nNew == 0);
            if (button(t, BtnSecondary, ImVec2(0, 40 * S), "Um por vez, em segundo plano, sem atrapalhar o áudio"))
                for (const auto& v : lib_)
                    if (vsState(v) == "Novo") startPrepare(v.folder);
            ImGui::EndDisabled();
        }
        ImGui::SameLine(0, 8 * S);
        ImGui::SetCursorPosY(y0);
        if (button("+ Só click", BtnSecondary, ImVec2(0, 40 * S), "Uma música só de click (sem arquivos), direto na setlist"))
            requestClickProject(-1, ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y, ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
        if (!libMessage_.empty()) {
            ImGui::SameLine(0, 16 * S);
            ImGui::SetCursorPosY(y0 + 11 * S);
            ImGui::PushFont(F(uiFonts().label));
            ImGui::TextColored(kMuted, "%s", libMessage_.c_str());
            ImGui::PopFont();
        }
    }
    ImGui::Dummy(ImVec2(0, 6 * S));
    drawVsList(false);
    ImGui::EndChild();
}

// Seletor do "+ música": a mesma lista, com busca; sempre dentro da janela.
void TesterApp::drawLibraryPicker(float ax, float ay, float bx, float by) {
    const float S = ui();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float w = std::min(780 * S, vp->WorkSize.x - 32 * S);
    const float h = std::min(560 * S, vp->WorkSize.y - 48 * S);
    placePopup(ImVec2(ax, ay), ImVec2(bx, by), ImVec2(w, h));
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 12 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * S, 14 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    ImGui::PushStyleColor(ImGuiCol_Border, kFieldLine);
    if (ImGui::BeginPopup("libpicker", ImGuiWindowFlags_NoScrollbar)) {
        const float innerH = ImGui::GetContentRegionAvail().y;
        ImGui::PushFont(F(uiFonts().title));
        ImGui::TextUnformatted("Adicionar música");
        ImGui::PopFont();
        ImGui::SameLine(0, 10 * S);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3 * S);
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "%s", ellipsize(uiFonts().label, "Biblioteca: " + libraryRoot(), w - 260 * S).c_str());
        ImGui::PopFont();
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        textField("##picksearch", "Buscar por nome ou artista", libSearch_, sizeof libSearch_, ImGui::GetContentRegionAvail().x);
        if (libMissing_) {
            ImGui::PushFont(F(uiFonts().label));
            ImGui::TextColored(kAmber, "Biblioteca não encontrada: %s. Conecte o disco ou escolha a pasta.", libraryRoot().c_str());
            ImGui::PopFont();
        }
        const float footH = 50 * S;
        const float bodyH = std::max(120 * S, innerH - (ImGui::GetCursorPosY() - ImGui::GetStyle().WindowPadding.y) - footH);
        ImGui::BeginChild("pickbody", ImVec2(0, bodyH), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
        const bool added = drawVsList(true);
        ImGui::EndChild();
        ImGui::Dummy(ImVec2(0, 2 * S));
        if (button("Abrir pasta…", BtnSecondary, ImVec2(0, 36 * S), "VS fora da biblioteca")) {
            ImGui::CloseCurrentPopup();
            startPick(1);
        }
        ImGui::SameLine(0, 8 * S);
        if (button("Só click", BtnSecondary, ImVec2(0, 36 * S), "Uma música só de click (sem arquivos)")) {
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImGui::CloseCurrentPopup();
            requestClickProject(-1, a.x, a.y, b.x, b.y);
        }
        ImGui::SameLine(0, 8 * S);
        if (button("Ver biblioteca", BtnSecondary, ImVec2(0, 36 * S))) {
            view_ = 6;
            ImGui::CloseCurrentPopup();
        }
        if (!libMessage_.empty()) {
            ImGui::SameLine(0, 14 * S);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 8 * S);
            ImGui::PushFont(F(uiFonts().label));
            ImGui::TextColored(kMuted, "%s", libMessage_.c_str());
            ImGui::PopFont();
        }
        if (added) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

// ---------- Setlist ----------

void TesterApp::drawSetlistView() {
    const float S = ui();
    const float leftW = std::max(420.0f * S, ImGui::GetContentRegionAvail().x * 0.5f);
    ImGui::BeginChild("sl_list", ImVec2(leftW, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    drawSetlistList();
    ImGui::EndChild();
    ImGui::SameLine(0, 8 * S);
    ImGui::BeginChild("sl_song", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    drawSongDetails();
    ImGui::EndChild();
}

// ---------- Setlists salvas (Documentos\Palco\Setlists\*.setlist) ----------

std::string TesterApp::setlistsDir() const {
    fs::path root = fs::u8path(settingsPath_).parent_path();  // mesma regra das falhas: a pasta acima de "Versões"
    if (root.parent_path().filename() == fs::u8path("Versões")) root = root.parent_path().parent_path();
    const auto u = (root / "Setlists").u8string();
    return std::string(u.begin(), u.end());
}

std::string TesterApp::setlistPath(const std::string& name) const {
    std::string f = palco::profileFileName(name);  // nome seguro para arquivo
    f = f.substr(0, f.size() - 4) + ".setlist";
    const auto u = (fs::u8path(setlistsDir()) / fs::u8path(f)).u8string();
    return std::string(u.begin(), u.end());
}

bool TesterApp::writeSetlistFile(const std::string& path, const std::string& name) {
    std::error_code ec;
    fs::create_directories(fs::u8path(path).parent_path(), ec);
    std::ofstream o(fs::u8path(path), std::ios::binary | std::ios::trunc);
    if (!o) return false;
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char d[16];
    std::strftime(d, sizeof d, "%Y-%m-%d", &tm);
    o << "# Setlist do Palco (caminhos relativos à biblioteca: lib:)\nnome " << name << "\ndata " << d << "\n";
    for (const auto& l : setlistLines()) o << l << "\n";
    return bool(o);
}

void TesterApp::refreshSetlists() {
    savedSetlists_.clear();
    std::error_code ec;
    for (const auto& it : fs::directory_iterator(fs::u8path(setlistsDir()), ec)) {
        if (!it.is_regular_file(ec) || it.path().extension() != ".setlist") continue;
        SavedSetlist s;
        const auto u = it.path().u8string();
        s.path = std::string(u.begin(), u.end());
        std::ifstream in(it.path());
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("nome ", 0) == 0) s.name = line.substr(5);
            else if (line.rfind("data ", 0) == 0) s.date = line.substr(5);
            else if (line.rfind("song\t", 0) == 0) ++s.songs;
        }
        if (s.name.empty()) {
            const auto st = it.path().stem().u8string();
            s.name = std::string(st.begin(), st.end());
        }
        savedSetlists_.push_back(s);
    }
    std::sort(savedSetlists_.begin(), savedSetlists_.end(), [](const SavedSetlist& a, const SavedSetlist& b) { return a.date > b.date || (a.date == b.date && a.name < b.name); });
    setlistsScanned_ = true;
}

// Troca a setlist atual pela do arquivo (a atual, se tiver nome, já está salva).
bool TesterApp::openSetlistFile(const std::string& path, const std::string& name) {
    if (!loads_.empty() || (engine_ && engine_->isPlaying())) {
        message_ = "Pare a música e espere terminar de carregar para trocar de setlist.\n";
        return false;
    }
    std::ifstream in(fs::u8path(path));
    if (!in) return false;
    if (!setlistName_.empty()) writeSetlistFile(setlistPath(setlistName_), setlistName_);
    std::vector<Missing> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        Missing m;
        if (line.rfind("song\t", 0) == 0 && parseSongLine(line, int(lines.size()), m)) lines.push_back(m);
    }
    songs_.erase(std::remove_if(songs_.begin(), songs_.end(), [](const Entry& e) { return !e.temp; }), songs_.end());
    missing_.clear();
    selected_ = -1;
    nextSlot_ = 0;
    setlistName_ = name;
    pushSetlist();
    loadSongLines(lines);
    saveSettings();
    return true;
}

void TesterApp::drawSetlistFiles() {
    const float S = ui();
    if (!setlistsScanned_) refreshSetlists();
    sectionTitle("Setlist");
    ImGui::PushFont(F(uiFonts().mid));
    ImGui::TextUnformatted(setlistName_.empty() ? "Sem nome (não salva)" : setlistName_.c_str());
    ImGui::PopFont();
    ImGui::SameLine(0, 12 * S);
    const bool busy = !loads_.empty() || (engine_ && engine_->isPlaying());
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6 * S);
    if (button("Abrir…", BtnSecondary, ImVec2(0, 30 * S), "Abrir uma setlist salva")) {
        refreshSetlists();
        ImGui::OpenPopup("##slabrir");
    }
    const ImVec2 oa = ImGui::GetItemRectMin(), ob = ImGui::GetItemRectMax();
    auto ask = [&](int mode, const std::string& init) {
        slNameMode_ = mode;
        std::snprintf(slNameBuf_, sizeof slNameBuf_, "%s", init.c_str());
    };
    ImGui::SameLine(0, 6 * S);
    if (button("Nova", BtnSecondary, ImVec2(0, 30 * S), "Começar uma setlist vazia (a atual fica salva)")) ask(1, "");
    ImGui::SameLine(0, 6 * S);
    ImGui::BeginDisabled(setlistName_.empty());
    if (button("Renomear", BtnSecondary, ImVec2(0, 30 * S))) ask(2, setlistName_);
    ImGui::EndDisabled();
    ImGui::SameLine(0, 6 * S);
    if (button(setlistName_.empty() ? "Salvar como…" : "Duplicar", BtnSecondary, ImVec2(0, 30 * S),
               setlistName_.empty() ? "Dar um nome e salvar esta setlist" : "Salvar uma cópia com outro nome"))
        ask(3, setlistName_.empty() ? "" : setlistName_ + " (cópia)");
    ImGui::SameLine(0, 6 * S);
    ImGui::BeginDisabled(setlistName_.empty());
    if (button("Excluir", BtnSecondary, ImVec2(0, 30 * S))) slDeleteAsk_ = true;
    ImGui::EndDisabled();
    ImGui::SameLine(0, 6 * S);
    if (button("Exportar…", BtnSecondary, ImVec2(0, 30 * S), "Gravar um arquivo .setlist para levar a outro computador")) startPick(5);
    ImGui::SameLine(0, 6 * S);
    ImGui::BeginDisabled(busy);
    if (button("Importar…", BtnSecondary, ImVec2(0, 30 * S), busy ? "Pare a música e espere terminar de carregar" : "Abrir um arquivo .setlist")) startPick(4);
    ImGui::EndDisabled();
    // lista das salvas
    placePopup(oa, ob, ImVec2(460 * S, 60 * S + 34 * S * float(savedSetlists_.size())));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    if (ImGui::BeginPopup("##slabrir")) {
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, busy ? "Pare a música e espere terminar de carregar para trocar" : "Setlists salvas");
        ImGui::PopFont();
        for (size_t i = 0; i < savedSetlists_.size(); ++i) {
            const auto& s = savedSetlists_[i];
            char lab[300];
            std::snprintf(lab, sizeof lab, "%s   ·   %s   ·   %d música(s)%s##sl%d", s.name.c_str(), s.date.c_str(), s.songs, s.name == setlistName_ ? "   ·   aberta" : "", int(i));
            if (ImGui::Selectable(lab, s.name == setlistName_, busy ? ImGuiSelectableFlags_Disabled : 0, ImVec2(0, 28 * S))) {
                openSetlistFile(s.path, s.name);
                ImGui::CloseCurrentPopup();
            }
        }
        if (savedSetlists_.empty()) ImGui::TextColored(kMuted, "Nenhuma setlist salva ainda.");
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    // nome (nova / renomear / duplicar)
    if (slNameMode_ && !ImGui::IsPopupOpen("##slnome")) ImGui::OpenPopup("##slnome");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    if (beginModal("##slnome", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) {
        ImGui::PushFont(F(uiFonts().title));
        ImGui::TextUnformatted(slNameMode_ == 1 ? "Nova setlist" : slNameMode_ == 2 ? "Renomear setlist" : "Salvar setlist como");
        ImGui::PopFont();
        if (slNameMode_ == 1) ImGui::TextColored(kMuted, "A setlist atual continua salva; a nova começa vazia.");
        const bool enter = textField("##slnomecampo", "Nome (ex.: Culto domingo 07/12)", slNameBuf_, sizeof slNameBuf_, 380 * S, ImGuiInputTextFlags_EnterReturnsTrue);
        std::string nm = slNameBuf_;
        while (!nm.empty() && nm.back() == ' ') nm.pop_back();
        std::error_code ec;
        const bool exists = !nm.empty() && nm != setlistName_ && fs::exists(fs::u8path(setlistPath(nm)), ec);
        if (exists) ImGui::TextColored(kAmber, "Já existe uma setlist com esse nome.");
        ImGui::BeginDisabled(nm.empty() || exists || (slNameMode_ == 1 && busy));
        const bool ok = button("OK", BtnPrimary, ImVec2(120 * S, 34 * S)) || (enter && !nm.empty() && !exists);
        ImGui::EndDisabled();
        if (ok) {
            if (slNameMode_ == 1) {  // nova: salva a atual e começa vazia
                if (!setlistName_.empty()) writeSetlistFile(setlistPath(setlistName_), setlistName_);
                songs_.erase(std::remove_if(songs_.begin(), songs_.end(), [](const Entry& e) { return !e.temp; }), songs_.end());
                missing_.clear();
                selected_ = -1;
                nextSlot_ = 0;
                setlistName_ = nm;
                pushSetlist();
            } else if (slNameMode_ == 2) {  // renomear: o arquivo antigo vira o novo
                fs::rename(fs::u8path(setlistPath(setlistName_)), fs::u8path(setlistPath(nm)), ec);
                setlistName_ = nm;
            } else {  // duplicar / salvar como
                setlistName_ = nm;
            }
            saveSettings();
            refreshSetlists();
            slNameMode_ = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(120 * S, 34 * S))) {
            slNameMode_ = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    // excluir (com confirmação; o arquivo vira ".removido")
    if (slDeleteAsk_ && !ImGui::IsPopupOpen("##slexcluir")) ImGui::OpenPopup("##slexcluir");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (beginModal("##slexcluir", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) {
        ImGui::PushFont(F(uiFonts().title));
        ImGui::Text("Excluir a setlist \"%s\"?", setlistName_.c_str());
        ImGui::PopFont();
        ImGui::TextColored(kMuted, "As músicas continuam abertas, sem nome. O arquivo fica como \".removido\" na pasta Setlists.");
        if (button("Excluir", BtnDanger, ImVec2(120 * S, 34 * S))) {
            std::error_code ec;
            const fs::path f = fs::u8path(setlistPath(setlistName_));
            fs::path to = fs::path(f).concat(".removido");
            for (int n = 2; fs::exists(to, ec); ++n) to = fs::path(f).concat(".removido" + std::to_string(n));
            fs::rename(f, to, ec);
            setlistName_.clear();
            saveSettings();
            refreshSetlists();
            slDeleteAsk_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(120 * S, 34 * S))) {
            slDeleteAsk_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, 8 * S));
}

void TesterApp::drawSetlistList() {
    const float S = ui();
    drawSetlistFiles();
    sectionTitle("Adicionar música");
    const bool enter = textField("##path", "Cole aqui o caminho da pasta do VS", pathBuf_, sizeof pathBuf_,
                                 ImGui::GetContentRegionAvail().x - 128 * S, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine(0, 8 * S);
    const bool add = button("Adicionar", BtnPrimary, ImVec2(-1, 40 * S));
    if ((add || enter) && pathBuf_[0]) {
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
    ImGui::Dummy(ImVec2(0, 2 * S));
    if (button("Procurar pasta…", BtnSecondary)) {
        startPick(1);
    }
    ImGui::SameLine(0, 8 * S);
    {
        if (button("Da biblioteca…", BtnPrimary, ImVec2(0, 0), "Escolher na lista de todos os VS")) {
            libScanAt_ = -100;
            ImGui::OpenPopup("libpicker");
        }
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        drawLibraryPicker(a.x, a.y, b.x, b.y);
    }
    ImGui::SameLine(0, 8 * S);
    if (button("+ Só click", BtnSecondary, ImVec2(0, 0), "Uma música só de click (sem arquivos), que fica na setlist até você excluir"))
        requestClickProject(-1, ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y, ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
    ImGui::SameLine(0, 8 * S);
    if (button("+ Música demo", BtnSecondary)) {
        std::string err;
        static int k = 0;
        k = (k + 5) % 12;
        addSource("demo", 80 + 10 * (k % 5), k, Transition{}, err);
        pushSetlist();
        saveSettings();
    }
    if (!loads_.empty()) {
        const auto u = fs::u8path(loads_.front().source).filename().u8string();
        ImGui::TextColored(kBlue, "Carregando %s%s...", loads_.front().source == "demo" ? "demo" : std::string(u.begin(), u.end()).c_str(),
                           loads_.size() > 1 ? (" (+" + std::to_string(loads_.size() - 1) + ")").c_str() : "");
    }
    if (!message_.empty()) ImGui::TextColored(kAmber, "%s", message_.c_str());
    ImGui::Dummy(ImVec2(0, 10 * S));
    sectionTitle("Ordem das músicas");
    ImGui::Dummy(ImVec2(0, 2 * S));

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const int cur = engine_ ? engine_->currentSong() : -1;
    const float rowH = 58 * S;
    for (int i = 0; i < int(songs_.size()); ++i) {
        const Entry& e = songs_[size_t(i)];
        ImGui::PushID(i);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        if (ImGui::InvisibleButton("row", ImVec2(w, rowH))) {
            selected_ = i;
            selectSong(i);  // um clique: escolhe (tocando outra, fica pronta até o Play)
        }
        const bool hovered = ImGui::IsItemHovered();
        if (e.isClick && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            clickMenuIdx_ = i;
            openClickMenu_ = true;
        }
        if (hovered && e.isClick && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) requestClickProject(i, p.x, p.y, p.x + w, p.y + rowH);
        const float h = anim(ImGui::GetItemID(), hovered);
        const bool sel = selected_ == i;
        dl->AddRectFilled(p, p + ImVec2(w, rowH), col(sel ? alpha(kAccent, 0.10f) : ImVec4(1, 1, 1, 0.03f * h)), 10 * S);
        if (sel) dl->AddRect(p, p + ImVec2(w, rowH), col(kAccent, 0.45f), 10 * S);
        focusRing(p, p + ImVec2(w, rowH), 10 * S);
        const ImVec4 c = songColor(e.master->title);
        gradRectDiag(dl, p + ImVec2(10 * S, 9 * S), p + ImVec2(50 * S, 49 * S), lighten(c, 0.1f), darken(c, 0.4f), 9 * S);
        if (e.isClick) {
            drawMetronome(dl, p + ImVec2(30 * S, 29 * S), 20 * S, col(1, 1, 1, 0.95f), 2.0f * S);
        } else {
            const std::string ini = initials(e.master->title);
            textCentered(dl, uiFonts().title, p + ImVec2(30 * S, 29 * S), ImVec4(1, 1, 1, 0.95f), ini.c_str());
        }
        dl->PushClipRect(p, p + ImVec2(w - 150 * S, rowH), true);
        text(dl, uiFonts().title, p + ImVec2(62 * S, 9 * S), i == cur ? kAccent : kText, e.master->title.c_str());
        dl->PopClipRect();
        std::string sub;
        if (i + 1 < int(songs_.size())) {
            const Transition& t = e.transition;
            char b[64];
            if (t.mode == TransitionMode::Crossfade) std::snprintf(b, sizeof b, "depois: mistura de %g s", t.crossfadeSeconds);
            else if (t.mode == TransitionMode::AutoAdvance) std::snprintf(b, sizeof b, "depois: segue sozinho, contagem de %g s", t.gapSeconds);
            else std::snprintf(b, sizeof b, "depois: para");
            sub = b;
        } else {
            sub = "última música";
        }
        text(dl, uiFonts().label, p + ImVec2(62 * S, 33 * S), kMuted, sub.c_str());
        char tag[48];
        float cw = 0;
        std::snprintf(tag, sizeof tag, "%g BPM", e.master->bpm);
        const float rx = p.x + w - 12 * S;
        const ImVec2 t1 = textSize(uiFonts().label, tag);
        chip(dl, ImVec2(rx - t1.x - 16 * S, p.y + (rowH - 22 * S) / 2), tag, alpha(kBlue, 0.14f), lighten(kBlue, 0.15f), &cw);
        std::snprintf(tag, sizeof tag, "%s", e.master->key >= 0 ? kKeys[e.master->key] : "?");
        const ImVec2 t2 = textSize(uiFonts().label, tag);
        chip(dl, ImVec2(rx - cw - 8 * S - t2.x - 16 * S, p.y + (rowH - 22 * S) / 2), tag, alpha(kAccent, 0.14f), lighten(kAccent, 0.15f));
        ImGui::PopID();
        ImGui::Dummy(ImVec2(0, 2 * S));
    }
    if (songs_.empty()) ImGui::TextColored(kMuted, "A setlist está vazia.");
    ImGui::Dummy(ImVec2(0, 6 * S));
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "Clique para editar à direita  ·  clique duplo para ir até a música");
    ImGui::PopFont();
}

void TesterApp::drawSongDetails() {
    const float S = ui();
    if (selected_ < 0 || selected_ >= int(songs_.size())) {
        ImGui::TextColored(kMuted, "Selecione uma música na lista.");
        return;
    }
    Entry& e = songs_[size_t(selected_)];
    ImDrawList* dl = ImGui::GetWindowDrawList();
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const ImVec4 c = songColor(e.master->title);
        gradRectDiag(dl, p, p + ImVec2(w, 96 * S), lighten(c, 0.08f), darken(c, 0.6f), 12 * S);
        textWrapCentered(dl, uiFonts().title, p.x + 18 * S, w - 36 * S, p.y + 16 * S, ImVec4(1, 1, 1, 1), e.master->title, 2, false);
        char tag[64];
        float cx = p.x + 18 * S, cw = 0;
        const float cy = p.y + 96 * S - 34 * S;
        std::snprintf(tag, sizeof tag, "Tom %s", e.master->key >= 0 ? kKeys[e.master->key] : "?");
        chip(dl, ImVec2(cx, cy), tag, ImVec4(0, 0, 0, 0.3f), ImVec4(1, 1, 1, 1), &cw);
        cx += cw + 6 * S;
        std::snprintf(tag, sizeof tag, "%g BPM", e.master->bpm);
        chip(dl, ImVec2(cx, cy), tag, ImVec4(0, 0, 0, 0.3f), ImVec4(1, 1, 1, 1), &cw);
        cx += cw + 6 * S;
        std::snprintf(tag, sizeof tag, "%d/4", e.master->beatsPerBar);
        chip(dl, ImVec2(cx, cy), tag, ImVec4(0, 0, 0, 0.3f), ImVec4(1, 1, 1, 1), &cw);
        cx += cw + 6 * S;
        std::snprintf(tag, sizeof tag, "%d faixas", int(e.master->stems.size()));
        chip(dl, ImVec2(cx, cy), tag, ImVec4(0, 0, 0, 0.3f), ImVec4(1, 1, 1, 1), &cw);
        cx += cw + 6 * S;
        chip(dl, ImVec2(cx, cy), fmtTime(double(e.master->lengthFrames) / e.master->sampleRate).c_str(), ImVec4(0, 0, 0, 0.3f),
             ImVec4(1, 1, 1, 1), &cw);
        ImGui::Dummy(ImVec2(w, 96 * S));
    }
    ImGui::Dummy(ImVec2(0, 8 * S));

    bool changed = false;
    sectionTitle("Depois desta música");
    int mode = int(e.transition.mode);
    static const char* transLabels[] = {"Parar", "Seguir sozinho", "Misturar"};
    if (segmented("trans", transLabels, 3, &mode, 360 * S)) {
        e.transition.mode = TransitionMode(mode);
        changed = true;
    }
    if (e.transition.mode == TransitionMode::AutoAdvance) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kMuted, "Contagem antes da próxima");
        float g = float(e.transition.gapSeconds);
        if (slider("gap", &g, 0, 8, "%.1f s", 360 * S, "Segundos de contagem antes da próxima música")) e.transition.gapSeconds = g;
        if (ImGui::IsItemDeactivated() || (ImGui::IsItemHovered() && ImGui::GetIO().MouseWheel != 0)) changed = true;
    } else if (e.transition.mode == TransitionMode::Crossfade) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kMuted, "Tempo da mistura");
        float x = float(e.transition.crossfadeSeconds);
        if (slider("xf", &x, 0.5f, 12, "%.1f s", 360 * S, "Segundos de mistura com a próxima música")) e.transition.crossfadeSeconds = x;
        if (ImGui::IsItemDeactivated() || (ImGui::IsItemHovered() && ImGui::GetIO().MouseWheel != 0)) changed = true;
    }
    ImGui::Dummy(ImVec2(0, 6 * S));
    if (button("Subir", BtnSecondary) && selected_ > 0) {
        std::swap(songs_[size_t(selected_)], songs_[size_t(selected_ - 1)]);
        std::swap(songs_[size_t(selected_)].slot, songs_[size_t(selected_ - 1)].slot);
        --selected_;
        changed = true;
    }
    ImGui::SameLine(0, 8 * S);
    if (button("Descer", BtnSecondary) && selected_ + 1 < int(songs_.size())) {
        std::swap(songs_[size_t(selected_)], songs_[size_t(selected_ + 1)]);
        std::swap(songs_[size_t(selected_)].slot, songs_[size_t(selected_ + 1)].slot);
        ++selected_;
        changed = true;
    }
    ImGui::SameLine(0, 8 * S);
    const bool remove = button("Tirar da setlist", BtnDanger, ImVec2(0, 0), e.isClick ? "Um item só de click é apagado ao sair da setlist" : nullptr);
    if (remove && e.isClick) {
        clickDeleteIdx_ = selected_;  // confirma: o click não fica guardado em outro lugar
    } else if (remove) {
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
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "Mudar a setlist para a música que estiver tocando.");
    ImGui::PopFont();

    if (isVirtualSource(e.source)) return;
    ImGui::Dummy(ImVec2(0, 10 * S));
    sectionTitle("O que o Palco reconheceu");
    ImGui::Dummy(ImVec2(0, 2 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * S, 10 * S));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, mix(kBg, kSurf, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_Border, kLine);
    if (ImGui::BeginChild("reconhecido", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollbar)) {
        const float rw = ImGui::GetContentRegionAvail().x;
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "%s", ellipsize(uiFonts().label, toNfc(e.report.folder.empty() ? e.source : e.report.folder), rw).c_str());
        ImGui::PopFont();
        auto row = [&](const char* lab, const std::string& val, const std::string& src, bool last) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(kMuted, "%s", lab);
            ImGui::SameLine(110 * S);
            ImGui::TextUnformatted(val.c_str());
            if (!src.empty()) {
                const float cw = textSize(uiFonts().label, src.c_str()).x + 16 * S;
                ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 8 * S, rw - cw));
                inlineChip(src.c_str(), kMuted);
            }
            if (!last) {
                const ImVec2 q = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddLine(ImVec2(q.x, q.y + 1 * S), ImVec2(q.x + rw, q.y + 1 * S), col(kLine, 0.7f));
                ImGui::Dummy(ImVec2(0, 3 * S));
            }
        };
        char tb[96];
        if (e.report.fromPalcoFile) {
            ImGui::TextUnformatted("Usando o arquivo .palco da pasta.");
        }
        row("Tom", e.master->key >= 0 ? kKeys[e.master->key] : "?", e.report.keySource.empty() ? "" : e.report.keySource, false);
        std::snprintf(tb, sizeof tb, "%g", e.master->bpm);
        row("BPM", tb, e.report.bpmSource.empty() ? "" : e.report.bpmSource, false);
        std::snprintf(tb, sizeof tb, "%d/4  ·  início em %.2f s", e.master->beatsPerBar, double(e.master->gridOffset) / e.master->sampleRate);
        row("Compasso", tb, e.master->generateClick ? "click gerado pelo app" : "click do VS", false);
        std::snprintf(tb, sizeof tb, "%d", int(e.master->sections.size()));
        row("Seções", tb,
            e.report.fromPalcoFile ? "arquivo .palco" : e.report.sectionSource.empty() ? "" : e.report.sectionSource, true);
        ImGui::Dummy(ImVec2(0, 2 * S));
        if (!e.report.fromPalcoFile && !speechModel_)
            ImGui::TextColored(kMuted, "Sem o modelo de voz: as seções vêm só das pausas da guia, com nomes provisórios.");
        for (const auto& w : e.report.warnings) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + rw);
            ImGui::TextColored(kAmber, "Aviso: %s", w.c_str());
            ImGui::PopTextWrapPos();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    if (!e.isClick && !e.isMedley && e.master) {
        // Acertar a grade: quando o BPM ou o início do compasso 1 vieram errados (ex.: click
        // em colcheias lido como o dobro), as seções caem no meio do compasso.
        if (gridSrc_ != e.source || ImGui::IsWindowAppearing()) {
            gridSrc_ = e.source;
            gridBpm_ = e.master->tempoPct ? e.master->baseBpm : e.master->bpm;
            gridBeats_ = e.master->beatsPerBar;
            gridOffset_ = double(e.master->tempoPct ? e.master->baseOffset : e.master->gridOffset) / e.master->sampleRate;
        }
        ImGui::Dummy(ImVec2(0, 12 * S));
        sectionTitle("Acertar a grade");
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "Use se as seções caem fora do compasso.");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, 2 * S));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12 * S);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * S, 14 * S));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, mix(kBg, kSurf, 0.45f));
        ImGui::PushStyleColor(ImGuiCol_Border, kLine);
        ImGui::BeginChild("gradecard", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollbar);
        pushFieldStyle(36);
        const bool playingNow = engine_ && engine_->isPlaying();
        ImGui::BeginDisabled(playingNow || e.master->tempoPct != 0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("BPM");
        ImGui::SameLine(0, 6 * S);
        ImGui::SetNextItemWidth(90 * S);
        ImGui::InputDouble("##gbpm", &gridBpm_, 0, 0, "%.2f");
        ImGui::SameLine(0, 6 * S);
        if (button("\xC3\xB7" "2",BtnSecondary, ImVec2(40 * S, 0), "Metade (o click bate em colcheias)")) gridBpm_ /= 2;
        ImGui::SameLine(0, 4 * S);
        if (button("\xC3\x97" "2",BtnSecondary, ImVec2(40 * S, 0), "Dobro")) gridBpm_ *= 2;
        ImGui::SameLine(0, 14 * S);
        ImGui::TextUnformatted("Tempos");
        ImGui::SameLine(0, 6 * S);
        ImGui::SetNextItemWidth(90 * S);
        ImGui::InputInt("##gbeats", &gridBeats_, 1, 1);
        gridBeats_ = std::clamp(gridBeats_, 1, 12);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Compasso 1 começa em");
        ImGui::SameLine(0, 6 * S);
        ImGui::SetNextItemWidth(130 * S);
        ImGui::InputDouble("##goff", &gridOffset_, 0.01, 0.1, "%.3f s");
        gridOffset_ = std::max(0.0, gridOffset_);
        ImGui::SameLine(0, 8 * S);
        if (button("Usar o cursor", BtnSecondary, ImVec2(0, 0), "O compasso 1 começa onde o cursor está (pare no tempo 1)") && engine_)
            gridOffset_ = double(engine_->positionFrames()) / e.master->sampleRate;
        gridBpm_ = std::clamp(gridBpm_, 20.0, 400.0);
        const bool changedGrid = std::fabs(gridBpm_ - (e.master->tempoPct ? e.master->baseBpm : e.master->bpm)) > 1e-6 ||
                                 gridBeats_ != e.master->beatsPerBar ||
                                 std::fabs(gridOffset_ * e.master->sampleRate -
                                           double(e.master->tempoPct ? e.master->baseOffset : e.master->gridOffset)) > 1.0;
        ImGui::SameLine(0, 8 * S);
        ImGui::BeginDisabled(!changedGrid);
        if (button("Aplicar", BtnPrimary, ImVec2(100 * S, 0), "Grava no .palco; as seções ficam no mesmo ponto da música")) applyGrid(e, gridBpm_, gridBeats_, gridOffset_);
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        popFieldStyle();
        ImGui::Dummy(ImVec2(0, 4 * S));
        ImGui::PushFont(F(uiFonts().label));
        if (e.master->tempoPct != 0) ImGui::TextColored(kMuted, "Volte o andamento para 0%% para acertar a grade.");
        else if (playingNow) ImGui::TextColored(kMuted, "Pare a música para acertar a grade.");
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kMuted, "Início de cada seção: arraste a borda dela na faixa da música, ou botão direito na seção.");
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        ImGui::EndChild();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
    }
    if (!e.report.fromPalcoFile && !e.report.stems.empty() && button("Gravar .palco na pasta (para marcar seções)", BtnSecondary)) {
        std::string err;
        const auto out = fs::u8path(e.report.folder) / fs::u8path(e.master->title + ".palco");
        const auto u = out.u8string();
        message_ = palco::writeSongFile(*e.master, e.report, std::string(u.begin(), u.end()), err)
                       ? "Gravado: " + std::string(u.begin(), u.end())
                       : err;
    }
    ImGui::Dummy(ImVec2(0, 12 * S));
    sectionTitle("Faixas");
    ImGui::Dummy(ImVec2(0, 2 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(14 * S, 9 * S));
    if (ImGui::BeginTable("stemroles", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Faixa", ImGuiTableColumnFlags_WidthStretch, 3);
        ImGui::TableSetupColumn("Tipo", ImGuiTableColumnFlags_WidthStretch, 2);
        ImGui::TableSetupColumn("Sai em", ImGuiTableColumnFlags_WidthStretch, 2);
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TableHeadersRow();
        ImGui::PopFont();
        for (size_t i = 0; i < e.master->stems.size(); ++i) {
            const auto& st = e.master->stems[i];
            const std::string role = stemRole(*e.master, e.report, i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(stemLabel(st.name).c_str());
            ImGui::TableNextColumn();
            const ImVec4 rc = roleColor(role, st.bus);
            const ImVec2 cp = ImGui::GetCursorScreenPos();
            dl->AddCircleFilled(ImVec2(cp.x + 5 * S, cp.y + ImGui::GetTextLineHeight() / 2), 4 * S, col(rc));
            ImGui::SetCursorScreenPos(ImVec2(cp.x + 16 * S, cp.y));
            ImGui::TextUnformatted(role.c_str());
            ImGui::TableNextColumn();
            ImGui::TextColored(kMuted, "%s", kBusNames[std::clamp(palco::stemOutBus(st), 0, palco::kNumBuses - 1)]);
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
}

// ---------- Saídas, MIDI e Ajuda ----------

// ---------- Pad ----------

namespace {

// Knob desenhado: arrastar na vertical (Shift = fino), rodinha do mouse, clique duplo volta ao padrão.
bool knob(const char* id, const char* label, float* v, float mn, float mx, float def, bool stepped, const ImVec4& c,
          const char* valueText, float diameter) {
    const float S = ui();
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float lh = FS(uiFonts().label) + 6 * S;
    ImGui::InvisibleButton("k", ImVec2(diameter, diameter + lh * 2));
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    const float h = anim(ImGui::GetItemID(), hovered || active);
    bool changed = false;
    ImGuiIO& io = ImGui::GetIO();
    float* acc = ImGui::GetStateStorage()->GetFloatRef(ImGui::GetID("acc"), 0.0f);
    if (ImGui::IsItemActivated()) *acc = *v;
    if (active && io.MouseDelta.y != 0) {
        *acc = std::clamp(*acc - io.MouseDelta.y * (mx - mn) / (io.KeyShift ? 800.0f : 180.0f), mn, mx);
        const float nv = stepped ? std::round(*acc) : *acc;
        if (nv != *v) {
            *v = nv;
            changed = true;
        }
    }
    if (hovered && io.MouseWheel != 0) {
        *v = std::clamp(*v + io.MouseWheel * (stepped ? 1.0f : (mx - mn) / 50.0f), mn, mx);
        changed = true;
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        *v = def;
        *acc = def;
        changed = true;
    }
    if (hovered && !active) ImGui::SetTooltip("%s: %s\nArraste para cima/baixo (Shift = fino), rodinha do mouse\nClique duplo: volta ao padrão", label, valueText);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = diameter * 0.5f;
    const ImVec2 ctr(p.x + r, p.y + r);
    const float a0 = 0.75f * 3.14159265f, a1 = 2.25f * 3.14159265f;
    const float t = (mx > mn) ? (*v - mn) / (mx - mn) : 0.0f;
    // corpo
    dl->AddCircleFilled(ctr + ImVec2(0, 3 * S), r * 0.72f, col(0, 0, 0, 0.45f), 48);
    gradCircle(dl, ctr, r * 0.72f, mix(ImVec4(0.20f, 0.23f, 0.28f, 1), ImVec4(0.26f, 0.30f, 0.36f, 1), h), ImVec4(0.09f, 0.11f, 0.14f, 1));
    dl->AddCircle(ctr, r * 0.72f, col(1, 1, 1, 0.08f), 48, 1.0f);
    // trilho e valor
    dl->PathArcTo(ctr, r * 0.92f, a0, a1, 48);
    dl->PathStroke(col(0.03f, 0.04f, 0.05f), 0, 5 * S);
    if (stepped && mn < 0 && mx > 0) {  // registro: acende a partir do centro
        const float tc = (0 - mn) / (mx - mn);
        const float aa = a0 + (a1 - a0) * std::min(tc, t), ab = a0 + (a1 - a0) * std::max(tc, t);
        if (ab - aa > 0.01f) {
            dl->PathArcTo(ctr, r * 0.92f, aa, ab, 32);
            dl->PathStroke(col(c), 0, 5 * S);
        }
    } else if (t > 0.002f) {
        dl->PathArcTo(ctr, r * 0.92f, a0, a0 + (a1 - a0) * t, 48);
        dl->PathStroke(col(c), 0, 5 * S);
    }
    // ponteiro
    const float ang = a0 + (a1 - a0) * t;
    const ImVec2 dir(std::cos(ang), std::sin(ang));
    dl->AddLine(ctr + dir * (r * 0.25f), ctr + dir * (r * 0.62f), col(active ? c : kText), 3 * S);
    dl->AddCircleFilled(ctr + dir * (r * 0.62f), 2.5f * S, col(active ? c : kText));
    // valor e nome
    textCentered(dl, uiFonts().label, ImVec2(ctr.x, p.y + diameter + lh * 0.5f - 2 * S), mix(kText, c, h * 0.6f), valueText);
    textCentered(dl, uiFonts().label, ImVec2(ctr.x, p.y + diameter + lh * 1.5f - 2 * S), kMuted, label);
    ImGui::PopID();
    return changed;
}

}  // namespace

void TesterApp::drawPad() {
    const float S = ui();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const int cur = engine_ ? engine_->currentSong() : -1;
    const int key0 = cur >= 0 && cur < int(songs_.size()) ? songs_[size_t(cur)].master->key : -1;
    const int key = key0 >= 0 ? ((key0 + songs_[size_t(cur)].master->transpose) % 12 + 12) % 12 : -1;  // o pad segue o tom mudado
    const bool on = engine_ && engine_->isPadEnabled();
    const ImVec4 pc = busColor(palco::BusPad);

    // Cabeçalho: liga/desliga, tom, presets
    ImGui::PushFont(F(uiFonts().title));
    ImGui::TextUnformatted("Pad contínuo");
    ImGui::PopFont();
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "Acorde aberto no tom da música, sintetizado pelo Palco. Toca entre as músicas e acompanha a troca de tom.");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 6 * S));
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        if (pillToggle("padon", p, ImVec2(160 * S, 44 * S), 0, -1, on ? "Pad ligado" : "Pad desligado", on, pc, "Liga ou desliga o pad") && engine_)
            engine_->setPadEnabled(!on);
        const ImVec2 kp(p.x + 176 * S, p.y);
        dl->AddRectFilled(kp, kp + ImVec2(120 * S, 44 * S), col(kSurf2), 10 * S);
        text(dl, uiFonts().label, kp + ImVec2(14 * S, 6 * S), kMuted, "Tom atual");
        text(dl, uiFonts().title, kp + ImVec2(14 * S, 20 * S), key >= 0 ? kText : kMuted, key >= 0 ? kKeys[key] : "C (sem tom)");
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + 44 * S));
        ImGui::Dummy(ImVec2(0, 0));
    }
    ImGui::Dummy(ImVec2(0, 10 * S));

    struct Preset { const char* name; float v[palco::kPadParamCount]; };
    static const Preset presets[] = {
        {"Suave", {0.35f, 0.25f, 0.30f, 0.55f, 0.55f, 0.10f, 0.35f, 3.0f, 0.0f}},
        {"Brilhante", {0.80f, 0.60f, 0.40f, 0.80f, 0.45f, 0.45f, 0.20f, 1.5f, 0.0f}},
        {"Etéreo", {0.60f, 0.40f, 0.70f, 1.00f, 0.90f, 0.80f, 0.10f, 6.0f, 1.0f}},
        {"Escuro", {0.15f, 0.30f, 0.20f, 0.50f, 0.40f, 0.00f, 0.65f, 4.0f, -1.0f}},
    };
    sectionTitle("Presets");
    for (int i = 0; i < 4; ++i) {
        if (i) ImGui::SameLine(0, 8 * S);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        char id[16];
        std::snprintf(id, sizeof id, "pre%d", i);
        if (pillToggle(id, p, ImVec2(120 * S, 36 * S), 0, -1, presets[i].name, padPreset_ == i, pc, nullptr)) {
            padPreset_ = i;
            for (int k = 0; k < palco::kPadParamCount; ++k) {
                padVals_[k] = presets[i].v[k];
                if (engine_) engine_->setPadParam(k, padVals_[k]);
            }
            saveSettings();
        }
        ImGui::SetCursorScreenPos(p + ImVec2(120 * S, 0));
        ImGui::Dummy(ImVec2(0, 36 * S));
    }
    ImGui::SameLine(0, 16 * S);
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        if (pillToggle("pdef", p, ImVec2(120 * S, 36 * S), 0, -1, "Padrão", false, pc, "Volta todos os knobs ao padrão")) {
            const palco::PadParams d;
            for (int k = 0; k < palco::kPadParamCount; ++k) {
                padVals_[k] = d[k];
                if (engine_) engine_->setPadParam(k, padVals_[k]);
            }
            padPreset_ = -1;
            saveSettings();
        }
        ImGui::SetCursorScreenPos(p + ImVec2(0, 36 * S));
        ImGui::Dummy(ImVec2(0, 0));
    }
    ImGui::Dummy(ImVec2(0, 12 * S));

    // Knobs em três grupos
    struct K { int param; const char* name; float mn, mx; bool stepped; };
    const K groups[3][3] = {
        {{palco::PadBrightness, "Brilho", 0, 1, false}, {palco::PadTimbre, "Timbre", 0, 1, false}, {palco::PadMotion, "Movimento", 0, 1, false}},
        {{palco::PadWidth, "Largura", 0, 1, false}, {palco::PadAmbience, "Ambiente", 0, 1, false}, {palco::PadShimmer, "Shimmer", 0, 1, false}},
        {{palco::PadSub, "Grave", 0, 1, false}, {palco::PadAttack, "Entrada", 0.2f, 12, false}, {palco::PadOctave, "Registro", -1, 1, true}},
    };
    const char* groupNames[3] = {"Som", "Espaço", "Corpo"};
    const ImVec4 groupCol[3] = {pc, kBlue, kAmber};
    const palco::PadParams defs;
    const float kd = 74 * S;
    const float cardW = 3 * kd + 4 * 22 * S, cardH = kd + 2 * (FS(uiFonts().label) + 6 * S) + 46 * S;
    bool changed = false;
    for (int g = 0; g < 3; ++g) {
        if (g) ImGui::SameLine(0, 12 * S);
        const ImVec2 cp = ImGui::GetCursorScreenPos();
        gradRect(dl, cp, cp + ImVec2(cardW, cardH), ImVec4(0.11f, 0.13f, 0.16f, 1), ImVec4(0.08f, 0.095f, 0.12f, 1), 12 * S);
        dl->AddRect(cp, cp + ImVec2(cardW, cardH), col(kLine), 12 * S);
        dl->AddRectFilled(cp + ImVec2(16 * S, 0), cp + ImVec2(cardW - 16 * S, 3 * S), col(groupCol[g]), 2 * S);
        text(dl, uiFonts().label, cp + ImVec2(16 * S, 12 * S), kMuted, groupNames[g]);
        for (int k = 0; k < 3; ++k) {
            const K& kk = groups[g][k];
            float& v = padVals_[kk.param];
            char vt[32];
            if (kk.param == palco::PadAttack) std::snprintf(vt, sizeof vt, "%.1f s", v);
            else if (kk.param == palco::PadOctave) std::snprintf(vt, sizeof vt, "%s", v < -0.5f ? "-1 oitava" : v > 0.5f ? "+1 oitava" : "normal");
            else std::snprintf(vt, sizeof vt, "%d%%", int(std::lround(v * 100)));
            ImGui::SetCursorScreenPos(cp + ImVec2(22 * S + float(k) * (kd + 22 * S), 36 * S));
            char id[16];
            std::snprintf(id, sizeof id, "kn%d", kk.param);
            if (knob(id, kk.name, &v, kk.mn, kk.mx, defs[kk.param], kk.stepped, groupCol[g], vt, kd)) {
                v = palco::PadParams::clampValue(kk.param, v);
                if (engine_) engine_->setPadParam(kk.param, v);
                changed = true;
            }
        }
        ImGui::SetCursorScreenPos(cp);
        ImGui::Dummy(ImVec2(cardW, cardH));
    }
    if (changed) padPreset_ = -1;
    if (changed && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) saveSettings();  // rodinha / clique duplo
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) && padPreset_ == -1) saveSettings();
    ImGui::Dummy(ImVec2(0, 10 * S));
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "Volume do pad: fader \"Pad\" no mixer da tela Ao vivo. Os knobs ficam salvos para a próxima vez.");
    ImGui::PopFont();
}

namespace {
// Ilustração vetorial genérica por formato (sem foto nem logo de fabricante):
// interface de mesa, interface de rack 1U, mesa digital (faders e tela) e mesa analógica com USB.
void drawDeviceArt(ImDrawList* dl, ImVec2 ia, ImVec2 ib, const std::string& kind, int nPorts, int channels, ImU32 led, float dim) {
    const float S = ui();
    const ImVec2 c = (ia + ib) * 0.5f;
    const float W = ib.x - ia.x, H = ib.y - ia.y;
    auto jack = [&](ImVec2 p, float r) {
        dl->AddCircleFilled(p, r, col(darken(kBg, 0.2f), dim));
        dl->AddCircle(p, r, col(lighten(kMuted, 0.1f), 0.8f * dim), 0, 1.3f * S);
        dl->AddCircleFilled(p, r * 0.34f, col(kMuted, dim));
    };
    if (kind == "rack") {  // 1U: caixa larga e baixa, com orelhas de rack
        const float bw = std::min(W - 16 * S, 172 * S), bh = 26 * S;
        const ImVec2 ba = c - ImVec2(bw / 2, bh / 2), bb = c + ImVec2(bw / 2, bh / 2);
        dl->AddRectFilled(ImVec2(ba.x - 7 * S, ba.y), ImVec2(ba.x, bb.y), col(kFieldLine, dim), 2 * S);
        dl->AddRectFilled(ImVec2(bb.x, ba.y), ImVec2(bb.x + 7 * S, bb.y), col(kFieldLine, dim), 2 * S);
        gradRect(dl, ba, bb, alpha(lighten(kSurf, 0.10f), dim), alpha(kSurf2, dim), 3 * S);
        dl->AddRect(ba, bb, col(kFieldLine, dim), 3 * S);
        dl->AddCircleFilled(ImVec2(ba.x + 9 * S, c.y), 3 * S, led);
        const int shown = std::min(nPorts * 2, 12);
        const float step = (bw - 30 * S) / float(std::max(1, shown));
        for (int q = 0; q < shown; ++q) jack(ImVec2(ba.x + 22 * S + step * (float(q) + 0.5f), c.y), std::min(5.0f * S, step * 0.38f));
        return;
    }
    if (kind == "mesa" || kind == "mesa_analogica") {
        const bool digital = kind == "mesa";
        const float bw = std::min(W, 160 * S), bh = std::min(H, 56 * S);
        const ImVec2 ba = c - ImVec2(bw / 2, bh / 2), bb = c + ImVec2(bw / 2, bh / 2);
        gradRect(dl, ba, bb, alpha(lighten(kSurf, 0.10f), dim), alpha(kSurf2, dim), 6 * S);
        dl->AddRect(ba, bb, col(kFieldLine, dim), 6 * S);
        const float faderArea = digital ? bw * 0.62f : bw - 16 * S;
        const int nf = digital ? 6 : 8;
        const float fs = (faderArea - 12 * S) / float(nf);
        const float top = digital ? ba.y + 10 * S : ba.y + 22 * S, bot = bb.y - 8 * S;
        for (int q = 0; q < nf; ++q) {
            const float x = ba.x + 10 * S + fs * (float(q) + 0.5f);
            if (!digital) {  // botões (knobs) em cima dos faders
                dl->AddCircleFilled(ImVec2(x, ba.y + 11 * S), 3.4f * S, col(darken(kBg, 0.1f), dim));
                dl->AddCircle(ImVec2(x, ba.y + 11 * S), 3.4f * S, col(kMuted, 0.7f * dim), 0, 1.1f * S);
            }
            dl->AddLine(ImVec2(x, top), ImVec2(x, bot), col(darken(kBg, 0.2f), dim), 2.2f * S);
            const float cy = top + (bot - top) * (0.25f + 0.5f * float((q * 37) % 7) / 7.0f);
            dl->AddRectFilled(ImVec2(x - 4 * S, cy - 2.5f * S), ImVec2(x + 4 * S, cy + 2.5f * S), col(lighten(kMuted, 0.3f), dim), 1.2f * S);
        }
        if (digital) {  // tela
            const ImVec2 sa(ba.x + faderArea + 2 * S, ba.y + 9 * S), sb(bb.x - 9 * S, ba.y + bh * 0.55f);
            dl->AddRectFilled(sa, sb, col(darken(kBg, 0.3f), dim), 3 * S);
            dl->AddRect(sa, sb, col(alpha(kAccent, 0.35f), dim), 3 * S);
            for (int q = 0; q < 3; ++q)
                dl->AddLine(ImVec2(sa.x + 4 * S, sa.y + (5.0f + 5.0f * float(q)) * S), ImVec2(sb.x - (6.0f + 6.0f * float(q)) * S, sa.y + (5.0f + 5.0f * float(q)) * S),
                            col(kAccent, 0.45f * dim), 1.4f * S);
        }
        dl->AddCircleFilled(ImVec2(bb.x - 10 * S, bb.y - 9 * S), 3 * S, led);
        char usb[24];
        std::snprintf(usb, sizeof usb, "USB %d", channels);
        ImGui::PushFont(F(uiFonts().label));
        const ImVec2 ts = ImGui::CalcTextSize(usb);
        if (digital) dl->AddText(ImVec2(bb.x - 9 * S - ts.x - 10 * S, bb.y - 9 * S - ts.y / 2), col(kMuted, dim), usb);
        ImGui::PopFont();
        return;
    }
    // interface de mesa (pequena): caixa com as portas na frente
    const int shown = std::min(nPorts, 7);
    const float bw = std::min(150 * S, 34 * S + float(shown) * 18 * S), bh = 38 * S;
    const ImVec2 ba = c - ImVec2(bw / 2, bh / 2), bb = c + ImVec2(bw / 2, bh / 2);
    gradRect(dl, ba, bb, alpha(lighten(kSurf, 0.10f), dim), alpha(kSurf2, dim), 6 * S);
    dl->AddRect(ba, bb, col(kFieldLine, dim), 6 * S);
    dl->AddCircleFilled(ImVec2(ba.x + 12 * S, c.y), 3.5f * S, led);
    for (int q = 0; q < shown; ++q) jack(ImVec2(ba.x + 30 * S + float(q) * 18 * S, c.y), 6.5f * S);
}
}  // namespace

void TesterApp::reloadCatalog() {
    // perfis\catalogo.txt: fácil de ampliar; criado com o catálogo padrão se não existir
    std::error_code ec;
    const fs::path f = fs::u8path(profilesDir()) / "catalogo.txt";
    if (!fs::exists(f, ec)) {
        fs::create_directories(f.parent_path(), ec);
        std::ofstream o(f, std::ios::binary);
        o << palco::defaultCatalogText();
    }
    std::ifstream in(f, std::ios::binary);
    std::stringstream buf;
    buf << in.rdbuf();
    catalog_ = palco::parseCatalog(buf.str());
    if (catalog_.empty()) catalog_ = palco::parseCatalog(palco::defaultCatalogText());
}

void TesterApp::chooseCatalog(int ci) {
    if (ci < 0 || ci >= int(catalog_.size())) return;
    const palco::CatalogEntry& e = catalog_[size_t(ci)];
    int dev = -1;
    for (int k = 0; k < int(devices_.size()) && dev < 0; ++k)
        if (palco::profileMatches(e.profile, devices_[size_t(k)].hwId, devices_[size_t(k)].name)) dev = k;
    // já existe? (mesmo nome, ou o perfil que já reconhece essa interface conectada)
    std::string name;
    for (const auto& p : profiles_)
        if (p.name == e.profile.name) name = p.name;
    if (name.empty() && dev >= 0) {
        const int pi = profileForDevice(dev);
        if (pi >= 0) name = profiles_[size_t(pi)].name;
    }
    if (name.empty()) {
        palco::InterfaceProfile p = e.profile;
        std::string err;
        const auto file = (fs::u8path(profilesDir()) / fs::u8path(palco::profileFileName(p.name))).u8string();
        if (!palco::saveProfile(std::string(file.begin(), file.end()), p, err)) {
            message_ += "Perfil: " + err + "\n";
            return;
        }
        reloadProfiles();
        name = p.name;
    }
    if (dev >= 0) {
        const int pi = profileForDevice(dev);
        if (pi < 0 || profiles_[size_t(pi)].name != name || !deviceOpen_ || deviceLost_ || openKey_ != devices_[size_t(dev)].key) openProfileDevice(dev);
    }
    for (int q = 0; q < int(profiles_.size()); ++q)
        if (profiles_[size_t(q)].name == name) openOutputsBox(q);
}

void TesterApp::drawCatalog() {
    if (!catOpen_) return;
    const float S = ui();
    if (!ImGui::IsPopupOpen("##catalogo")) ImGui::OpenPopup("##catalogo");
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(vp->WorkSize.x - 80 * S, 1000 * S), std::min(vp->WorkSize.y - 80 * S, 660 * S)));
    if (!beginModal("##catalogo", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize)) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushFont(F(uiFonts().title));
    ImGui::TextUnformatted(catOther_ ? "Outro dispositivo" : "Adicionar interface ou mesa");
    ImGui::PopFont();
    ImGui::SameLine(0, 0);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - 120 * S);
    if (button("Fechar", BtnSecondary, ImVec2(120 * S, 32 * S))) {
        catOpen_ = false;
        ImGui::CloseCurrentPopup();
    }
    if (catOther_) {  // lista crua do Windows + "Criar perfil"
        ImGui::TextColored(kMuted, "Dispositivos de áudio que o Windows mostra agora. Ao escolher, o Palco cria o perfil com um bip por canal.");
        ImGui::Dummy(ImVec2(0, 4 * S));
        for (int k = 0; k < int(devices_.size()); ++k) {
            const Device& d = devices_[size_t(k)];
            const bool has = profileForDevice(k) >= 0;
            char lab[360];
            std::snprintf(lab, sizeof lab, "%s  ·  %u canais%s##d%d", d.name.c_str(), d.maxChannels, has ? "  ·  já na lista" : "", k);
            if (ImGui::Selectable(lab, false, 0, ImVec2(0, 32 * S))) {
                catOpen_ = false;
                ImGui::CloseCurrentPopup();
                addDevice(k);
            }
        }
        if (devices_.empty()) ImGui::TextColored(kMuted, "Nenhum dispositivo encontrado.");
        ImGui::Dummy(ImVec2(0, 6 * S));
        if (button("Voltar ao catálogo", BtnSecondary, ImVec2(0, 34 * S))) catOther_ = false;
        ImGui::EndPopup();
        return;
    }
    textField("##catbusca", "Buscar (ex.: Scarlett, X32, Yamaha)", catSearch_, sizeof catSearch_, 360 * S);
    ImGui::Dummy(ImVec2(0, 4 * S));
    // conectados agora primeiro
    std::string q = catSearch_;
    for (char& ch : q) ch = char(std::tolower((unsigned char)ch));
    std::vector<std::pair<int, int>> order;  // (conectada, índice)
    for (int i = 0; i < int(catalog_.size()); ++i) {
        std::string nm = catalog_[size_t(i)].profile.name;
        for (char& ch : nm) ch = char(std::tolower((unsigned char)ch));
        if (!q.empty() && nm.find(q) == std::string::npos) continue;
        int dev = -1;
        for (int k = 0; k < int(devices_.size()) && dev < 0; ++k)
            if (palco::profileMatches(catalog_[size_t(i)].profile, devices_[size_t(k)].hwId, devices_[size_t(k)].name)) dev = k;
        order.push_back({dev, i});
    }
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return (a.first >= 0) > (b.first >= 0); });
    ImGui::BeginChild("catgrid", ImVec2(0, 0), ImGuiChildFlags_None);
    dl = ImGui::GetWindowDrawList();
    const ImVec2 cs(180 * S, 150 * S);
    const float gap = 14 * S;
    const int perRow = std::max(1, int((ImGui::GetContentRegionAvail().x + gap) / (cs.x + gap)));
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const int n = int(order.size()) + 1;
    int pick = -1;
    for (int s = 0; s < n; ++s) {
        const ImVec2 p0 = origin + ImVec2(float(s % perRow) * (cs.x + gap), float(s / perRow) * (cs.y + gap));
        const ImVec2 p1 = p0 + cs;
        ImGui::SetCursorScreenPos(p0);
        ImGui::PushID(s);
        const bool clicked = ImGui::InvisibleButton("c", cs);
        const bool hov = ImGui::IsItemHovered();
        const float a = anim(ImGui::GetItemID(), hov);
        if (s == n - 1) {  // "Outro dispositivo…"
            dl->AddRectFilled(p0, p1, col(mix(kSurf2, kSurf, a)), 10 * S);
            dashedRect(dl, p0, p1, 10 * S, col(mix(kDash, kFieldLine, a)), 1.2f * S);
            textCentered(dl, uiFonts().mid, ImVec2((p0.x + p1.x) / 2, (p0.y + p1.y) / 2 - 8 * S), mix(kMuted, kText, a), "Outro dispositivo…");
            textCentered(dl, uiFonts().label, ImVec2((p0.x + p1.x) / 2, (p0.y + p1.y) / 2 + 14 * S), kMuted, "lista do Windows");
            if (clicked) catOther_ = true;
            ImGui::PopID();
            continue;
        }
        const auto& e = catalog_[size_t(order[size_t(s)].second)];
        const bool conn = order[size_t(s)].first >= 0;
        dl->AddRectFilled(p0, p1, col(mix(kPanelV29, kSurf, 0.35f + 0.4f * a)), 10 * S);
        dl->AddRect(p0, p1, col(conn ? alpha(kAccent, 0.7f) : mix(kLine, kFieldLine, a)), 10 * S, 0, conn ? 1.6f * S : 1.0f * S);
        drawDeviceArt(dl, p0 + ImVec2(10 * S, 10 * S), ImVec2(p1.x - 10 * S, p0.y + 76 * S), e.profile.kind, int(e.profile.ports.size()),
                      e.profile.channels, col(conn ? kAccent : kMuted), 1.0f);
        ImGui::PushFont(F(uiFonts().mid));
        const std::string nm = ellipsize(uiFonts().mid, e.profile.name, cs.x - 20 * S);
        dl->AddText(ImVec2(p0.x + 10 * S, p0.y + 84 * S), col(kText), nm.c_str());
        ImGui::PopFont();
        ImGui::PushFont(F(uiFonts().label));
        char info[64];
        if (e.mixer()) std::snprintf(info, sizeof info, "Mesa · %d canais USB", e.profile.channels);
        else std::snprintf(info, sizeof info, "Interface · %d saídas", e.profile.channels);
        dl->AddText(ImVec2(p0.x + 10 * S, p0.y + 106 * S), col(lighten(kMuted, 0.1f)), info);
        if (conn) {
            dl->AddCircleFilled(ImVec2(p0.x + 14 * S, p0.y + 132 * S), 3.5f * S, col(kGreen));
            dl->AddText(ImVec2(p0.x + 22 * S, p0.y + 125 * S), col(kGreen), "conectada");
        } else if (e.verified) {
            dl->AddText(ImVec2(p0.x + 10 * S, p0.y + 125 * S), col(kMuted), "mapa medido");
        }
        ImGui::PopFont();
        if (hov) ImGui::SetTooltip("%s\n%s", e.profile.name.c_str(), e.note.empty() ? "" : e.note.c_str());
        if (clicked) pick = order[size_t(s)].second;
        ImGui::PopID();
    }
    const int rows = (n + perRow - 1) / perRow;
    ImGui::SetCursorScreenPos(origin + ImVec2(0, float(rows) * (cs.y + gap)));
    ImGui::Dummy(ImVec2(0, 0));
    ImGui::EndChild();
    if (pick >= 0) {
        catOpen_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    if (pick >= 0) chooseCatalog(pick);
}

void TesterApp::openOutputsBox(int pi) {
    if (pi == -2 && !dual()) return;
    if (pi != -2 && (pi < 0 || pi >= int(profiles_.size()))) return;
    const auto& p = pi == -2 ? combo_ : profiles_[size_t(pi)];
    const auto outs = palco::physicalOutputs(p);
    std::vector<palco::BusRoute> r(static_cast<size_t>(palco::kNumBuses));
    for (int b = 0; b < palco::kNumBuses; ++b) r[size_t(b)] = {b >= palco::BusDrums ? 3 : 2, 0, 1};
    if (pi == -2 || (pi == activeProfile_ && !dual())) {
        for (int b = 0; b < palco::kNumBuses; ++b) r[size_t(b)] = {routes_[b].mode, routes_[b].a, routes_[b].b};
    } else {
        for (const auto& pr : p.routes)
            for (int b = 0; b < palco::kNumBuses; ++b)
                if (pr.bus == kBusKeys[b]) r[size_t(b)] = {pr.mode, pr.a, pr.b};
    }
    boxAssign_ = palco::assignFromRoutes(outs, r);
    boxUsed_.assign(outs.size(), true);
    for (size_t i = 0; i < outs.size(); ++i) boxUsed_[i] = !p.isUnused(outs[i].channel);
    boxProf_ = pi;
    boxAskLeak_ = false;
    openBox_ = true;
    routeWizard_ = false;  // a caixa substitui o assistente de rotas
}

void TesterApp::drawOutputsBox() {
    if (boxProf_ == -1) return;
    if (boxProf_ >= int(profiles_.size()) || boxProf_ < -2 || (boxProf_ == -2 && !dual())) {
        boxProf_ = -1;
        return;
    }
    const float S = ui();
    if (openBox_ && !ImGui::IsPopupOpen("##saidasbox")) ImGui::OpenPopup("##saidasbox");
    openBox_ = false;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(760 * S, 0));
    if (!beginModal("##saidasbox", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize)) return;
    palco::InterfaceProfile& p = boxProf_ == -2 ? combo_ : profiles_[size_t(boxProf_)];
    const auto outs = palco::physicalOutputs(p);
    if (boxAssign_.size() != outs.size()) boxAssign_.resize(outs.size(), 0);
    if (boxUsed_.size() != outs.size()) boxUsed_.resize(outs.size(), true);
    auto close = [&] {
        boxProf_ = -1;
        ImGui::CloseCurrentPopup();
    };
    ImGui::PushFont(F(uiFonts().title));
    ImGui::Text("Saídas da %s", p.name.c_str());
    ImGui::PopFont();
    ImGui::TextColored(kMuted, "Marque as saídas que você vai usar e escolha o que vai em cada uma. Confira depois com os bips (Teste).");
    for (int k = 0; k < int(devices_.size()); ++k)
        if (!devices_[size_t(k)].asio && palco::profileMatches(p, devices_[size_t(k)].hwId, devices_[size_t(k)].name) && int(devices_[size_t(k)].maxChannels) < p.channels)
            ImGui::TextColored(kAmber, "O Windows só mostra %u canais; para usar todos, escolha o driver ASIO dela (Interfaces > Avançado).", devices_[size_t(k)].maxChannels);
    ImGui::Dummy(ImVec2(0, 4 * S));
    static const char* kShort[] = {"Banda", "Click", "Guia", "Pad", "Bateria", "Percussão", "Baixo", "Guitarras", "Teclas", "Vozes"};
    const float rowH = 40 * S;
    ImGui::BeginChild("rows", ImVec2(0, std::min(float(outs.size()) * rowH + 8 * S, 440 * S)), ImGuiChildFlags_None);
    for (size_t i = 0; i < outs.size(); ++i) {
        ImGui::PushID(int(i));
        if (boxProf_ == -2 && (i == 0 || ((outs[i].channel >= ch1_) != (outs[i - 1].channel >= ch1_)))) {  // seção de cada interface
            ImGui::PushFont(F(uiFonts().mid));
            ImGui::TextColored(kAccent, "%s", outs[i].channel >= ch1_ ? name2_.c_str() : (name1_ + " (principal)").c_str());
            ImGui::PopFont();
        }
        const ImVec2 rp = ImGui::GetCursorScreenPos();
        bool used = boxUsed_[i];
        ImGui::SetCursorScreenPos(rp + ImVec2(0, 8 * S));
        if (ImGui::Checkbox("##usar", &used)) {
            boxUsed_[i] = used;
            if (!used) boxAssign_[i] = 0;  // desmarcada: sem sinal
            boxAskLeak_ = false;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Usar esta saída");
        ImGui::SetCursorScreenPos(rp + ImVec2(34 * S, 10 * S));
        ImGui::TextColored(used ? kText : kMuted, "%s", outs[i].label.c_str());
        ImGui::SetCursorScreenPos(rp + ImVec2(200 * S, 12 * S));
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(lighten(kMuted, 0.15f), "canal %d", boxProf_ == -2 && outs[i].channel >= ch1_ ? outs[i].channel - ch1_ + 1 : outs[i].channel + 1);
        ImGui::PopFont();
        // "o que vai aqui"
        std::string what;
        for (int b = 0; b < palco::kNumBuses; ++b)
            if (boxAssign_[i] & (1u << b)) what += (what.empty() ? "" : " + ") + std::string(kShort[b]);
        if (what.empty()) what = used ? "nada" : "sem uso";
        ImGui::SetCursorScreenPos(rp + ImVec2(270 * S, 3 * S));
        ImGui::BeginDisabled(!used);
        if (button(what.c_str(), BtnSecondary, ImVec2(260 * S, 32 * S), "O que vai aqui (pode marcar mais de uma parte)")) ImGui::OpenPopup("##oque");
        ImGui::EndDisabled();
        ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
        if (ImGui::BeginPopup("##oque")) {
            if (ImGui::Selectable("nada", boxAssign_[i] == 0)) {
                boxAssign_[i] = 0;
                boxAskLeak_ = false;
            }
            ImGui::Separator();
            for (int b = 0; b < palco::kNumBuses; ++b) {
                if (b == palco::BusDrums) ImGui::Separator();
                const bool on = (boxAssign_[i] & (1u << b)) != 0;
                if (ImGui::Selectable(kShort[b], on, ImGuiSelectableFlags_DontClosePopups)) {
                    boxAssign_[i] ^= 1u << b;
                    boxAskLeak_ = false;
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor();
        // atalho "par estéreo": a próxima saída recebe o mesmo (esta = Esq, a próxima = Dir)
        bool paired = false;  // alguma parte desta saída já está em outra (já é estéreo)
        for (size_t k = 0; k < outs.size(); ++k)
            if (k != i && (boxAssign_[k] & boxAssign_[i])) paired = true;
        if (i + 1 < outs.size() && used && boxAssign_[i] != 0 && boxAssign_[i + 1] == 0 && !paired) {
            ImGui::SetCursorScreenPos(rp + ImVec2(542 * S, 3 * S));
            if (button("par estéreo", BtnSecondary, ImVec2(130 * S, 32 * S), "Faz desta saída e da próxima um par estéreo (esta = esquerda)")) {
                boxAssign_[i + 1] = boxAssign_[i];
                boxUsed_[i + 1] = true;
                boxAskLeak_ = false;
            }
        }
        ImGui::SetCursorScreenPos(rp + ImVec2(0, rowH));
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::PopID();
    }
    ImGui::EndChild();
    // validação
    std::vector<uint32_t> eff = boxAssign_;
    for (size_t i = 0; i < eff.size(); ++i)
        if (!boxUsed_[i]) eff[i] = 0;
    std::vector<palco::BusRoute> r;
    std::string err;
    const bool ok = palco::routesFromAssign(outs, eff, palco::kNumBuses, palco::BusDrums, r, err, kShort);
    ImGui::Dummy(ImVec2(0, 4 * S));
    ImGui::TextColored(kMuted, "Os grupos (Bateria, Baixo…) seguem a Banda, a não ser que você escolha uma saída para eles.");
    bool leak = false;
    if (!ok) {
        ImGui::TextColored(kRed, "%s", err.c_str());
    } else {
        std::string missing;
        for (int b : {int(palco::BusBand), int(palco::BusClick), int(palco::BusGuide), int(palco::BusPad)})
            if (r[size_t(b)].mode == 2) missing += (missing.empty() ? "" : ", ") + std::string(kShort[b]);
        if (!missing.empty()) ImGui::TextColored(kAmber, "Sem saída: %s.", missing.c_str());
        const uint32_t cue = (1u << palco::BusClick) | (1u << palco::BusGuide);
        uint32_t music = 0;
        for (int b = 0; b < palco::kNumBuses; ++b)
            if (palco::isMusicBus(b)) music |= 1u << b;
        for (uint32_t m : eff) leak |= (m & cue) && (m & music);
        if (leak) ImGui::TextColored(kRed, boxAskLeak_ ? "Click ou guia na mesma saída da Banda: vai para o PA. Clique em Salvar de novo para confirmar."
                                                       : "Atenção: click ou guia na mesma saída da Banda (vai para o PA).");
    }
    ImGui::Dummy(ImVec2(0, 4 * S));
    ImGui::BeginDisabled(!ok);
    if (button(leak && boxAskLeak_ ? "Salvar mesmo assim" : "Salvar", leak && boxAskLeak_ ? BtnDanger : BtnPrimary, ImVec2(180 * S, 36 * S))) {
        if (leak && !boxAskLeak_) {
            boxAskLeak_ = true;
        } else {
            p.unused.clear();
            for (size_t i = 0; i < outs.size(); ++i)
                if (!boxUsed_[i]) p.unused.push_back(outs[i].channel);
            if (boxProf_ >= 0) {  // uma interface: as rotas ficam no perfil dela (com duas: no config)
                p.routes.clear();
                for (int b = 0; b < palco::kNumBuses; ++b) p.routes.push_back({kBusKeys[b], r[size_t(b)].mode, r[size_t(b)].a, r[size_t(b)].b});
                std::string serr;
                if (!palco::saveProfile(profileFiles_[size_t(boxProf_)], p, serr)) message_ += "Perfil: " + serr + "\n";
            }
            if (boxProf_ == -2 || (boxProf_ == activeProfile_ && !dual())) {  // a interface em uso: vale na hora (as mesmas rotas do Endereçamento)
                for (int b = 0; b < palco::kNumBuses; ++b) routes_[b] = Route{r[size_t(b)].mode, r[size_t(b)].a, r[size_t(b)].b};
                applyRoutes();
                routesSaved_ = true;
                savedRoutesOutputs_ = outputs_;
                for (int b = 0; b < palco::kNumBuses; ++b) {
                    savedRoutes_[b] = routes_[b];
                    savedHas_[b] = true;
                }
                saveSettings();
            }
            close();
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine(0, 8 * S);
    if (button("Cancelar", BtnSecondary, ImVec2(130 * S, 36 * S))) close();
    ImGui::EndPopup();
}

// ---------- Devices: interfaces de áudio (cartões), endereçamento e teste ----------
// Estrutura pronta para outras seções no futuro (letra, iluminação, outros computadores).

void TesterApp::drawOutputs() {
    const float S = ui();
    static const char* tabs[] = {"Interfaces", "Endereçamento", "Teste"};
    segmented("devtab", tabs, 3, &devTab_, 440 * S, 36 * S);
    ImGui::Dummy(ImVec2(0, 8 * S));
    drawDevicesBanner();
    if (devTab_ == 0) drawInterfaces();
    else if (devTab_ == 1) drawRouting();
    else drawTests();
}

// Avisos (placa desconectada, canais faltando…): faixa âmbar no topo, em qualquer sub-aba.
void TesterApp::drawDevicesBanner() {
    const float S = ui();
    std::vector<std::pair<std::string, ImVec4>> msgs;
    if (deviceLost_)
        msgs.push_back({(activeProfile_ >= 0 && activeProfile_ < int(profiles_.size()) ? profiles_[size_t(activeProfile_)].name : openName_) +
                            " desconectada: reconecte o cabo. O Palco não troca de saída sozinho.",
                        kAmber});
    else if (!deviceOpen_)
        msgs.push_back({"Sem saída de áudio: " + audioStatus_, kRed});
    if (deviceOpen_ && !deviceLost_ && !dual() && devChannels_ < outputs_) msgs.push_back({channelWarning(), kAmber});
    if (dual() && dev2Lost_)
        msgs.push_back({name2_ + " (secundária) desconectada: as saídas dela estão mudas. Reconecte o cabo; ela volta sozinha.", kAmber});
    if (newDevBadge_ && !askKey_.empty()) msgs.push_back({"Nova interface conectada: pergunto se quer usar quando a música parar.", kBlue});
    if (!audioNote_.empty()) msgs.push_back({audioNote_, kAmber});
    if (monoWindows_ && !exclusiveActive_ && !asioActive_)
        msgs.push_back({"O \"Áudio mono\" do Windows está ligado: ligue o Modo exclusivo (Interfaces > Avançado) para o click e a guia saírem separados.", kRed});
    {  // informativo (cor neutra): o som do Windows fica mudo nesta interface enquanto o Palco a usa sozinho
        const int di = openDeviceIndex();
        if (exclusiveActive_ && !exclNoticeOff_ && deviceOpen_ && di >= 0 && devices_[size_t(di)].isDefault) {
            ImDrawList* dl0 = ImGui::GetWindowDrawList();
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x;
            const float h = 46 * S;
            dl0->AddRectFilled(p0, p0 + ImVec2(w, h), col(kSurf), 8 * S);
            dl0->AddRectFilled(p0, p0 + ImVec2(4 * S, h), col(kMuted), 2 * S);
            ImGui::PushFont(F(uiFonts().mid));
            dl0->AddText(ImVec2(p0.x + 16 * S, p0.y + (h - ImGui::GetTextLineHeight()) / 2), col(kText),
                         "O som do Windows (YouTube, etc.) está mudo porque o Palco está usando esta interface sozinho. Para ouvir no PC, escolha outra saída padrão no Windows.");
            ImGui::PopFont();
            ImGui::SetCursorScreenPos(ImVec2(p0.x + w - 290 * S, p0.y + 7 * S));
            if (button("Abrir configurações de som", BtnSecondary, ImVec2(240 * S, 32 * S))) {
                platform::openSoundSettings();
            }
            ImGui::SetCursorScreenPos(ImVec2(p0.x + w - 42 * S, p0.y + 7 * S));
            if (button("x", BtnSecondary, ImVec2(32 * S, 32 * S), "Não mostrar mais")) {
                exclNoticeOff_ = true;
                saveSettings();
            }
            ImGui::SetCursorScreenPos(p0 + ImVec2(0, h + 4 * S));
            ImGui::Dummy(ImVec2(0, 4 * S));
        }
    }
    if (msgs.empty()) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushFont(F(uiFonts().mid));
    for (const auto& [m, c] : msgs) {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        const float h = ImGui::GetTextLineHeight() + 16 * S;
        dl->AddRectFilled(p0, p0 + ImVec2(w, h), col(alpha(c, 0.13f)), 8 * S);
        dl->AddRectFilled(p0, p0 + ImVec2(4 * S, h), col(c), 2 * S);
        dl->AddText(ImVec2(p0.x + 16 * S, p0.y + 8 * S), col(lighten(c, 0.2f)), m.c_str());
        ImGui::Dummy(ImVec2(w, h));
        ImGui::Dummy(ImVec2(0, 2 * S));
    }
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 6 * S));
}

const TesterApp::Tex* TesterApp::textureFor(const palco::InterfaceProfile& p) {
    if (p.image.empty() || !loadTexture_) return nullptr;
    const auto u = (fs::u8path(profilesDir()) / fs::u8path(p.image)).u8string();
    const std::string path(u.begin(), u.end());
    auto it = textures_.find(path);
    if (it == textures_.end()) {
        Tex t;
        t.id = loadTexture_(path, t.w, t.h);  // falhou: fica sem foto (não tenta de novo a cada quadro)
        it = textures_.emplace(path, t).first;
    }
    return it->second.id ? &it->second : nullptr;
}

void TesterApp::setProfileImage(int pi, const std::string& file) {
    if (pi < 0 || pi >= int(profiles_.size())) return;
    std::error_code ec;
    std::string ext = fs::u8path(file).extension().u8string();
    for (char& c : ext) c = char(std::tolower((unsigned char)c));
    if (ext != ".png" && ext != ".jpg" && ext != ".jpeg") {
        message_ += "Escolha uma imagem PNG ou JPG.\n";
        return;
    }
    const fs::path prof = fs::u8path(profileFiles_[size_t(pi)]);
    const fs::path dest = prof.parent_path() / fs::path(prof.stem()).concat(ext);
    if (fs::u8path(file) != dest) fs::copy_file(fs::u8path(file), dest, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        message_ += "Não consegui copiar a imagem para a pasta perfis.\n";
        return;
    }
    const auto du = dest.u8string();
    textures_.erase(std::string(du.begin(), du.end()));  // recarrega a nova foto
    const auto nu = dest.filename().u8string();
    profiles_[size_t(pi)].image = std::string(nu.begin(), nu.end());
    std::string err;
    if (!palco::saveProfile(profileFiles_[size_t(pi)], profiles_[size_t(pi)], err)) message_ += "Perfil: " + err + "\n";
}

void TesterApp::removeProfile(int pi) {
    if (pi < 0 || pi >= int(profileFiles_.size())) return;
    // não apaga: renomeia para ".removido" (dá para recuperar tirando a extensão)
    std::error_code ec;
    const fs::path f = fs::u8path(profileFiles_[size_t(pi)]);
    fs::path to = fs::path(f).concat(".removido");
    for (int n = 2; fs::exists(to, ec); ++n) to = fs::path(f).concat(".removido" + std::to_string(n));
    fs::rename(f, to, ec);
    if (ec) message_ += "Não consegui remover o perfil.\n";
    reloadProfiles();
}

void TesterApp::addDevice(int idx) {
    if (idx < 0 || idx >= int(devices_.size())) return;
    if (profileForDevice(idx) >= 0) {  // já tem perfil: só torna ativa
        openProfileDevice(idx);
        return;
    }
    // Perfil básico (sem portas) para a interface aparecer na lista; o assistente de bips completa.
    const Device& d = devices_[size_t(idx)];
    palco::InterfaceProfile p;
    p.name = d.name;
    while (!p.name.empty() && p.name.back() == ' ') p.name.pop_back();
    {
        std::string low = d.hwId;
        for (char& c : low) c = char(std::tolower((unsigned char)c));
        const size_t v = low.find("vid_");
        if (v != std::string::npos && v + 17 <= low.size() && low.compare(v + 8, 5, "&pid_") == 0) {
            std::string s = d.hwId.substr(v, 17);
            for (char& c : s) c = char(std::toupper((unsigned char)c));
            p.match.push_back(s);
        } else {
            p.matchName.push_back(p.name);
        }
    }
    p.channels = int(std::max(1u, d.maxChannels));
    p.exclusive = exclusive_;
    std::string err;
    const auto file = (fs::u8path(profilesDir()) / fs::u8path(palco::profileFileName(p.name))).u8string();
    if (!palco::saveProfile(std::string(file.begin(), file.end()), p, err)) {
        message_ += "Perfil: " + err + "\n";
        return;
    }
    reloadProfiles();
    openProfileDevice(idx);
    startMakeProfile();  // oferece "Criar perfil" (bip por canal); "Cancelar" deixa só o cartão
}

void TesterApp::drawInterfaces() {
    const float S = ui();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    sectionTitle("INTERFACES DE ÁUDIO");
    ImGui::Dummy(ImVec2(0, 2 * S));

    // Cartões: cada perfil salvo e, se a placa aberta não tiver perfil, ela também.
    struct Card { int prof; int dev; int role; };  // role: 0 nenhuma, 1 principal, 2 secundária
    std::vector<Card> cards;
    for (int i = 0; i < int(profiles_.size()); ++i) {
        int dev = -1;
        for (int k = 0; k < int(devices_.size()); ++k)
            if (palco::profileMatches(profiles_[size_t(i)], devices_[size_t(k)].hwId, devices_[size_t(k)].name)) {
                dev = k;
                break;
            }
        const int role = deviceOpen_ && i == activeProfile_ ? 1 : dual() && i == activeProfile2_ ? 2 : 0;
        if (role == 2 && secondaryIndex() >= 0) dev = secondaryIndex();
        cards.push_back({i, dev, role});
    }
    if (activeProfile_ < 0 && deviceOpen_) {
        int dev = -1;
        for (int k = 0; k < int(devices_.size()); ++k)
            if (devices_[size_t(k)].key == openKey_) dev = k;
        cards.push_back({-1, dev, 1});
    }
    if (dual() && activeProfile2_ < 0) cards.push_back({-1, secondaryIndex(), 2});
    const ImVec2 cs(200 * S, 130 * S);
    const float gap = 16 * S;
    const float avail = ImGui::GetContentRegionAvail().x;
    const int perRow = std::max(1, int((avail + gap) / (cs.x + gap)));
    const int slots = std::max(int(cards.size()) + 1, 5);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    int menuFor = -2;  // -2 = nenhum; senão índice em cards
    for (int s = 0; s < slots; ++s) {
        const ImVec2 p0 = origin + ImVec2(float(s % perRow) * (cs.x + gap), float(s / perRow) * (cs.y + gap));
        const ImVec2 p1 = p0 + cs;
        ImGui::SetCursorScreenPos(p0);
        ImGui::PushID(s);
        const bool clicked = ImGui::InvisibleButton("card", cs);
        const bool hov = ImGui::IsItemHovered();
        const bool right = ImGui::IsItemClicked(ImGuiMouseButton_Right);
        const float a = anim(ImGui::GetItemID(), hov);
        if (s >= int(cards.size())) {  // slot vazio: "+"
            dl->AddRectFilled(p0, p1, col(mix(kSurf2, kSurf, a)), 10 * S);
            dashedRect(dl, p0, p1, 10 * S, col(mix(kDash, kFieldLine, a)), 1.2f * S);
            const ImVec2 c = (p0 + p1) * 0.5f;
            const ImU32 pc = col(mix(kMuted, kText, a), 0.8f);
            dl->AddLine(c - ImVec2(14 * S, 0), c + ImVec2(14 * S, 0), pc, 2.5f * S);
            dl->AddLine(c - ImVec2(0, 14 * S), c + ImVec2(0, 14 * S), pc, 2.5f * S);
            if (hov) ImGui::SetTooltip("Adicionar interface");
            if (clicked) {
                catOpen_ = true;
                catOther_ = false;
                catSearch_[0] = 0;
            }
            ImGui::PopID();
            continue;
        }
        const Card& cd = cards[size_t(s)];
        const palco::InterfaceProfile* pr = cd.prof >= 0 ? &profiles_[size_t(cd.prof)] : nullptr;
        const bool connected = cd.dev >= 0;
        const bool active = cd.role == 1 ? deviceOpen_ && !deviceLost_ : cd.role == 2 ? device2Open_ : false;
        // fundo
        dl->AddRectFilled(p0, p1, col(mix(kPanelV29, kSurf, 0.35f + 0.4f * a)), 10 * S);
        dl->AddRect(p0, p1, col(active ? alpha(kAccent, 0.8f) : mix(kLine, kFieldLine, a)), 10 * S, 0, active ? 1.8f * S : 1.0f * S);
        // ilustração: foto do usuário ou desenho genérico (caixa com as portas)
        const ImVec2 ia = p0 + ImVec2(12 * S, 12 * S), ib = ImVec2(p1.x - 12 * S, p0.y + 72 * S);
        const Tex* tex = pr ? textureFor(*pr) : nullptr;
        const int nPorts = pr && !pr->ports.empty() ? int(pr->ports.size()) : std::max(1, ((pr ? pr->channels : devChannels_) + 1) / 2);
        if (tex) {
            const float k = std::min((ib.x - ia.x) / float(tex->w), (ib.y - ia.y) / float(tex->h));
            const ImVec2 sz(float(tex->w) * k, float(tex->h) * k);
            const ImVec2 c = (ia + ib) * 0.5f;
            dl->AddImageRounded((ImTextureID)(intptr_t)tex->id, c - sz * 0.5f, c + sz * 0.5f, ImVec2(0, 0), ImVec2(1, 1), col(ImVec4(1, 1, 1, connected ? 1.0f : 0.45f)), 6 * S);
        } else {
            drawDeviceArt(dl, ia, ib, pr ? pr->kind : "interface", nPorts, pr ? pr->channels : devChannels_,
                          col(active ? kAccent : connected ? kMuted : kIdle), connected ? 1.0f : 0.5f);
        }
        // o Windows mostra menos canais do que a interface tem: aviso no canto
        if (pr && connected && !devices_[size_t(cd.dev)].asio && int(devices_[size_t(cd.dev)].maxChannels) < pr->channels) {
            const ImVec2 wc(p0.x + 20 * S, p0.y + 20 * S);
            dl->AddCircleFilled(wc, 9 * S, col(kAmber, 0.9f));
            textCentered(dl, uiFonts().label, wc, kDarkText, "!");
            if (hov && ImGui::IsMouseHoveringRect(wc - ImVec2(10 * S, 10 * S), wc + ImVec2(10 * S, 10 * S)))
                ImGui::SetTooltip("O Windows só mostra %u canais; para usar todos, escolha o driver ASIO dela (Interfaces > Avançado).", devices_[size_t(cd.dev)].maxChannels);
        }
        // nome, estado e canais
        ImGui::PushFont(F(uiFonts().mid));
        std::string name = pr ? pr->name : cd.role == 2 ? dev2Name_ : openName_;
        while (!name.empty() && name.back() == ' ') name.pop_back();
        name = ellipsize(uiFonts().mid, name, cs.x - 24 * S);
        dl->AddText(ImVec2(p0.x + 12 * S, p0.y + 74 * S), col(connected ? kText : kMuted), name.c_str());
        ImGui::PopFont();
        ImGui::PushFont(F(uiFonts().label));
        const ImVec4 sc = active ? kAccent : kMuted;
        const char* st = cd.role == 1 ? (active ? (dual() ? "conectada · principal" : "conectada · ativa") : "desconectada")
                         : cd.role == 2 ? (active ? "conectada · secundária" : "desconectada · secundária")
                         : connected    ? "conectada"
                                        : "desconectada";
        dl->AddCircleFilled(ImVec2(p0.x + 16 * S, p0.y + 101 * S), 3.5f * S, col(sc, connected ? 1.0f : 0.5f));
        dl->AddText(ImVec2(p0.x + 24 * S, p0.y + 94 * S), col(sc), st);
        char info[64];
        const int ch = pr ? pr->channels : cd.role == 2 ? ch2_ : devChannels_;
        if (pr && !pr->ports.empty()) std::snprintf(info, sizeof info, "%d saídas · %d portas", ch, int(pr->ports.size()));
        else std::snprintf(info, sizeof info, "%d saídas · sem perfil", ch);
        dl->AddText(ImVec2(p0.x + 12 * S, p0.y + 111 * S), col(lighten(kMuted, 0.1f)), info);
        // "⋯" no canto
        const ImVec2 ma(p1.x - 34 * S, p0.y + 8 * S), mb(p1.x - 8 * S, p0.y + 30 * S);
        const bool overMenu = hov && ImGui::IsMouseHoveringRect(ma, mb);
        if (hov) dl->AddRectFilled(ma, mb, col(overMenu ? kBtnHover : kBtn), 6 * S);
        for (int q = -1; q <= 1; ++q) dl->AddCircleFilled(ImVec2((ma.x + mb.x) / 2 + float(q) * 6 * S, (ma.y + mb.y) / 2), 1.8f * S, col(hov ? kText : kMuted));
        ImGui::PopFont();
        if (hov && !overMenu)
            ImGui::SetTooltip(active ? "Clique para escolher o que vai em cada saída" : connected ? "Clique para usar esta interface e escolher as saídas"
                                                                                    : "Desconectada: clique para preparar as saídas");
        if (right || (clicked && overMenu)) menuFor = s;
        else if (clicked && dual() && cd.role != 0) {
            openOutputsBox(-2);  // as duas interfaces na mesma caixa
        } else if (clicked) {
            if (connected && !active) {
                if (pr) openProfileDevice(cd.dev);
                else {
                    deviceIdx_ = cd.dev;
                    openAudio();
                    saveSettings();
                }
            }
            if (pr) {  // os índices dos perfis não mudam ao abrir a placa
                for (int q = 0; q < int(profiles_.size()); ++q)
                    if (profiles_[size_t(q)].name == pr->name) openOutputsBox(q);
            }
        }
        ImGui::PopID();
    }
    const int rows = (slots + perRow - 1) / perRow;
    ImGui::SetCursorScreenPos(origin + ImVec2(0, float(rows) * (cs.y + gap)));
    ImGui::Dummy(ImVec2(0, 0));

    // Menu do cartão
    if (menuFor >= 0) {
        cardMenu_ = cards[size_t(menuFor)].prof;
        cardMenuDev_ = cards[size_t(menuFor)].dev;
        cardMenuRole_ = cards[size_t(menuFor)].role;
        ImGui::OpenPopup("##cardmenu");
    }
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 10 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10 * S, 8 * S));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    ImGui::PushStyleColor(ImGuiCol_Border, kFieldLine);
    if (ImGui::BeginPopup("##cardmenu")) {
        const int pi = cardMenu_;
        int dev = -1;
        if (pi >= 0)
            for (int k = 0; k < int(devices_.size()); ++k)
                if (palco::profileMatches(profiles_[size_t(pi)], devices_[size_t(k)].hwId, devices_[size_t(k)].name)) dev = k;
        const bool isActive = pi >= 0 ? pi == activeProfile_ && deviceOpen_ && !deviceLost_ : deviceOpen_;
        auto makeActive = [&] {
            if (!isActive && dev >= 0) openProfileDevice(dev);
        };
        const ImVec2 is(250 * S, 30 * S);
        if (pi < 0) dev = cardMenuDev_;
        // principal / secundária
        if (cardMenuRole_ != 1 && dev >= 0 && ImGui::Selectable("Usar como principal", false, 0, is)) useAsPrimary(dev);
        if (cardMenuRole_ == 0 && dev >= 0 && deviceOpen_ && !dual() && ImGui::Selectable("Usar também (secundária)", false, 0, is)) {
            useAsSecondary(dev);
            if (dual()) openOutputsBox(-2);
        }
        if (cardMenuRole_ == 2 && ImGui::Selectable("Parar de usar", false, 0, is)) stopSecondary();
        ImGui::Separator();
        if (pi < 0) {
            if (ImGui::Selectable("Criar perfil desta interface", false, 0, is)) startMakeProfile();
        } else {
            const bool canUse = isActive || dev >= 0;
            if (ImGui::Selectable("Saídas físicas…", false, 0, is)) openOutputsBox(pi);
            if (ImGui::Selectable("Refazer perfil", false, canUse ? 0 : ImGuiSelectableFlags_Disabled, is)) {
                makeActive();
                startMakeProfile();
            }
            const bool hasPorts = !profiles_[size_t(pi)].ports.empty();
            if (ImGui::Selectable("Escolher rotas de novo", false, canUse && hasPorts ? 0 : ImGuiSelectableFlags_Disabled, is)) {
                makeActive();
                startRouteWizard();
            }
            if (ImGui::Selectable("Trocar imagem…", false, pickImage_ ? 0 : ImGuiSelectableFlags_Disabled, is)) {
                imageFor_ = pi;
                startPick(3);
            }
            ImGui::Separator();
            if (ImGui::Selectable("Remover da lista", false, 0, is)) removeAsk_ = pi;
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);

    // Confirmação de remover
    if (removeAsk_ >= 0 && !ImGui::IsPopupOpen("##removerperfil")) ImGui::OpenPopup("##removerperfil");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22 * S, 18 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 12 * S);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    if (beginModal("##removerperfil", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) {
        const bool valid = removeAsk_ >= 0 && removeAsk_ < int(profiles_.size());
        ImGui::PushFont(F(uiFonts().title));
        ImGui::TextUnformatted("Remover da lista?");
        ImGui::PopFont();
        if (valid) ImGui::Text("A interface \"%s\" sai da lista, com as portas e rotas dela.", profiles_[size_t(removeAsk_)].name.c_str());
        ImGui::TextColored(kMuted, "O arquivo do perfil não é apagado: fica como \".removido\" na pasta perfis.");
        ImGui::Dummy(ImVec2(0, 4 * S));
        if (button("Remover", BtnDanger, ImVec2(130 * S, 34 * S))) {
            if (valid) removeProfile(removeAsk_);
            removeAsk_ = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(130 * S, 34 * S))) {
            removeAsk_ = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    if (dual()) {  // duas interfaces: alinhamento e ajuste fino
        ImGui::Dummy(ImVec2(0, 4 * S));
        ImGui::PushFont(F(uiFonts().mid));
        ImGui::Text("Duas interfaces: %s (principal) + %s", name1_.c_str(), name2_.c_str());
        ImGui::PopFont();
        ImGui::SameLine(0, 10 * S);
        ImGui::TextColored(kMuted, "(?)");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Quando possível, deixe o Click e a Banda na mesma interface.\n"
                              "As duas são alinhadas pelo Palco, mas cada placa tem o seu relógio:\n"
                              "entre elas pode sobrar um desvio de até ±%.1f ms.", estOffsetMs_);
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "Alinhamento: ponte %.1f ms · principal atrasada %.1f ms · desvio estimado até ±%.1f ms · FIFO %d (alvo %d) · razão %.5f",
                           bridgeMs_, delay1Ms_, estOffsetMs_, int(link_.fillAverage()), link_.target(), link_.ratio());
        ImGui::PopFont();
        bool ch = false;
        for (int k = 0; k < 2; ++k) {  // ajuste fino de cada interface (±20 ms)
            ImGui::PushID(k);
            const ImVec2 lp = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(lp + ImVec2(0, 5 * S));
            ImGui::TextUnformatted(("Ajuste fino " + (k ? name2_ : name1_)).c_str());
            ImGui::SetCursorScreenPos(lp + ImVec2(220 * S, 0));
            ch |= slider("adj", k ? &adj2Ms_ : &adj1Ms_, -20, 20, "%+.1f ms", 320 * S, "Atrasa (+) ou adianta (−) esta interface");
            ImGui::PopID();
        }
        if (ch) {
            updateAlignment();
            saveSettings();
        }
    }
    // Avançado (fechado por padrão): placa, número de saídas, buffer, modos e "Aplicar".
    ImGui::Dummy(ImVec2(0, 10 * S));
    {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const ImVec2 sz(160 * S, 30 * S);
        if (ImGui::InvisibleButton("adv", sz)) devAdvanced_ = !devAdvanced_;
        const float a = anim(ImGui::GetItemID(), ImGui::IsItemHovered());
        const ImVec4 c = mix(kMuted, kText, a);
        drawChevron(dl, ImVec2(p0.x + 8 * S, p0.y + sz.y / 2), 4.5f * S, c, devAdvanced_);
        ImGui::PushFont(F(uiFonts().mid));
        dl->AddText(ImVec2(p0.x + 22 * S, p0.y + (sz.y - ImGui::GetTextLineHeight()) / 2), col(c), "Avançado");
        ImGui::PopFont();
    }
    if (!devAdvanced_) return;
    ImGui::Dummy(ImVec2(0, 4 * S));
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(deviceOpen_ ? kGreen : kRed, "%s", audioStatus_.c_str());
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4 * S));
    {
        std::vector<std::string> names;
        names.reserve(devices_.size() + 1);
        names.push_back("Padrão do Windows");
        for (const auto& d : devices_) {
            char label[320];
            if (d.asio && d.maxChannels == 0) std::snprintf(label, sizeof label, "%s", d.name.c_str());  // canais: só depois de abrir
            else std::snprintf(label, sizeof label, "%s  (até %u canais)%s", d.name.c_str(), d.maxChannels, d.isDefault ? "  · padrão" : "");
            names.push_back(label);
        }
        int sel = deviceIdx_ + 1;
        if (dropdown("dev", 460 * S, names, &sel, "Placa de som (aplica ao clicar em \"Aplicar e abrir a placa\")", 40 * S)) deviceIdx_ = sel - 1;
    }
    ImGui::SameLine(0, 8 * S);
    if (button("Atualizar lista", BtnSecondary, ImVec2(0, 40 * S))) {
        reloadProfiles();
        refreshDevices();
    }
    ImGui::Dummy(ImVec2(0, 6 * S));
    // número de saídas e buffer
    const ImVec2 row = ImGui::GetCursorScreenPos();
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "Número de saídas");
    ImGui::PopFont();
    stepper("outs", &outputs_, 1, 64, "Quantas saídas da placa o Palco usa");
    ImGui::SetCursorScreenPos(ImVec2(row.x + 160 * S, row.y));
    ImGui::BeginGroup();
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "Buffer");
    ImGui::PopFont();
    {
        static const std::vector<std::string> bufNames(kBufferNames, kBufferNames + 5);
        dropdown("buf", 160 * S, bufNames, &bufferIdx_, "Menor = menos atraso; maior = mais seguro contra estalos", 34 * S);
    }
    ImGui::EndGroup();
    ImGui::Dummy(ImVec2(0, 6 * S));
    toggleSwitch("split", "Estéreo dividido (com 2 saídas: click e guia no esquerdo, banda no direito)", &split_);
    ImGui::Dummy(ImVec2(0, 2 * S));
    if (deviceIdx_ >= 0 && deviceIdx_ < int(devices_.size()) && devices_[size_t(deviceIdx_)].asio) {
        // ASIO: o driver do fabricante recebe o áudio direto; o modo exclusivo e o mixer do Windows não se aplicam
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "ASIO: o Palco fala direto com o driver da interface (menor atraso, todas as saídas). O Windows e outros apps não tocam nela.");
        ImGui::TextColored(kMuted, "O buffer fica o mais perto do escolhido que o driver aceitar; a taxa precisa ser 48 kHz.");
        ImGui::PopFont();
        if (asioActive_ && openKey_ == devices_[size_t(deviceIdx_)].key) {
            if (button("Painel do driver ASIO", BtnSecondary, ImVec2(0, 34 * S))) asio_.controlPanel();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Abre o painel do fabricante (buffer, taxa). Se mudar algo lá, o Palco reabre a placa quando a música parar.");
        }
        ImGui::Dummy(ImVec2(0, 2 * S));
    }
    toggleSwitch("excl", "Modo exclusivo (recomendado): o Palco usa a placa sozinho, sem o mixer do Windows", &exclusive_,
                 "Assim o \"Áudio mono\" e os efeitos do Windows não juntam os lados nem mudam o som.\n"
                 "Enquanto o Palco estiver aberto, outros programas não tocam nessa saída.");
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "Ligado: só o Palco usa a interface (recomendado no culto: sons do Windows não vão para o PA). O YouTube e outros apps não tocam nela.");
    ImGui::TextColored(kMuted, "Desligado: o Palco divide a interface com o Windows; outros apps tocam junto, mas sons do Windows também podem sair no PA e o atraso aumenta.");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 6 * S));
    if (button("Aplicar e abrir a placa", BtnPrimary, ImVec2(260 * S, 40 * S))) {
        exclusiveStalled_ = false;  // tenta o exclusivo de novo
        openAudio();
        saveSettings();
    }
    ImGui::SameLine(0, 12 * S);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 11 * S);
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "Aplicar recarrega a setlist e para a música.");
    ImGui::PopFont();

}

void TesterApp::drawRouting() {
    const float S = ui();
    const palco::InterfaceProfile* prof = dual() ? &combo_
                                          : activeProfile_ >= 0 && activeProfile_ < int(profiles_.size()) && !profiles_[size_t(activeProfile_)].ports.empty()
                                              ? &profiles_[size_t(activeProfile_)]
                                              : nullptr;
    {  // "Interface ativa: C-Media 7.1 USB ●"  (?)
        ImDrawList* dl = ImGui::GetWindowDrawList();
        std::string name = dual() ? name1_ + " (principal) + " + name2_
                                  : activeProfile_ >= 0 && activeProfile_ < int(profiles_.size()) ? profiles_[size_t(activeProfile_)].name : openName_;
        while (!name.empty() && name.back() == ' ') name.pop_back();
        ImGui::PushFont(F(uiFonts().mid));
        ImGui::TextColored(kMuted, "Interface ativa:");
        ImGui::SameLine(0, 6 * S);
        ImGui::TextUnformatted(name.empty() ? "nenhuma" : name.c_str());
        ImGui::SameLine(0, 10 * S);
        const ImVec2 dp = ImGui::GetCursorScreenPos();
        const float h = ImGui::GetTextLineHeight();
        dl->AddCircleFilled(ImVec2(dp.x + 5 * S, dp.y + h / 2), 4.5f * S, col(deviceLost_ ? kAmber : deviceOpen_ ? kGreen : kRed));
        ImGui::Dummy(ImVec2(16 * S, h));
        ImGui::SameLine(0, 14 * S);
        const ImVec2 qp = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("ajuda", ImVec2(h, h));
        const bool qh = ImGui::IsItemHovered();
        dl->AddCircle(ImVec2(qp.x + h / 2, qp.y + h / 2), h / 2 - 1 * S, col(qh ? kText : kMuted), 0, 1.3f * S);
        textCentered(dl, uiFonts().label, ImVec2(qp.x + h / 2, qp.y + h / 2), qh ? kText : kMuted, "?");
        if (qh)
            ImGui::SetTooltip("%s", prof ? "Estéreo usa os dois lados da porta (Esq e Dir); Esq ou Dir sozinho = mono.\n"
                                           "Os grupos vêm do mixer; \"Igual à Banda\" é o padrão."
                                         : "Uma saída = mono; com a 2ª saída, estéreo (1ª esquerda, 2ª direita).\n"
                                           "Os grupos vêm do mixer; \"Igual à Banda\" é o padrão.");
        ImGui::PopFont();
    }
    ImGui::Dummy(ImVec2(0, 6 * S));
    // Linhas: Banda (saída geral da música), Click, Guia, cada grupo da música e o Pad.
    // Colunas "Saída" e "2ª saída": uma saída = mono (soma L+R); duas = estéreo (1ª = esquerda, 2ª = direita).
    static const int order[] = {palco::BusBand, palco::BusClick, palco::BusGuide, palco::BusDrums, palco::BusPerc,
                                palco::BusBass, palco::BusGtr, palco::BusKeys, palco::BusVox, palco::BusPad};
    std::vector<std::string> outNames;
    for (int o = 0; o < outputs_; ++o)
        outNames.push_back("Saída " + std::to_string(o + 1) + (deviceOpen_ && o >= devChannels_ ? " (sem som)" : ""));
    const std::vector<palco::PortChoice> ports = prof ? palco::portChoices(*prof) : std::vector<palco::PortChoice>{};
    auto describe = [&](const Route& r) -> std::string {
        if (r.mode == 2) return "desligado";
        if (prof) {
            const int k = palco::findPortChoice(ports, r.mode == 0 ? 0 : 1, r.a, r.b);
            if (k >= 0) return ports[size_t(k)].label;
        }
        if (r.mode == 1) return r.a >= 0 && r.a < int(outNames.size()) ? outNames[size_t(r.a)] : "?";
        return "Saídas " + std::to_string(r.a + 1) + " e " + std::to_string(r.b + 1);
    };
    bool changed = false;
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(10 * S, 6 * S));
    if (ImGui::BeginTable("routes", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn("Parte");
        ImGui::TableSetupColumn(prof ? "Porta" : "Saída");
        ImGui::TableSetupColumn(prof ? "Na placa" : "2ª saída");
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TableHeadersRow();
        ImGui::PopFont();
        for (int b : order) {
            Route& r = routes_[b];
            const bool group = b >= palco::BusDrums;
            if (!group && r.mode == 3) r.mode = 0;
            r.a = std::clamp(r.a, 0, outputs_ - 1);
            r.b = std::clamp(r.b, 0, outputs_ - 1);
            ImGui::PushID(b);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5 * S);
            {
                const ImVec2 cp = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(cp + ImVec2(0, 5 * S), cp + ImVec2(8 * S, 13 * S), col(busColor(b)), 2 * S);
                ImGui::SetCursorScreenPos(cp + ImVec2(14 * S, 0));
            }
            if (group) ImGui::TextColored(lighten(kMuted, 0.4f), "%s", kBusNames[b]);
            else ImGui::TextUnformatted(kBusNames[b]);
            if (prof) {
                // Com perfil: uma escolha só, na ordem física (Porta 1 (estéreo), Porta 1 Esq, Porta 1 Dir…).
                // O motor continua recebendo os canais da placa; aqui só traduz.
                ImGui::TableNextColumn();
                std::vector<std::string> items;
                if (group) items.push_back("Igual à Banda");
                items.push_back("Desligado");
                const int base = int(items.size());
                for (const auto& pc : ports) items.push_back(pc.label);
                int sel = -1;
                if (r.mode == 3) sel = 0;
                else if (r.mode == 2) sel = base - 1;
                else {
                    const int k = palco::findPortChoice(ports, r.mode, r.a, r.b);
                    if (k >= 0) sel = base + k;
                    else {
                        items.push_back("Outro: " + describe(r));  // rota antiga que não é uma porta do perfil
                        sel = int(items.size()) - 1;
                    }
                }
                const int before = sel;
                if (dropdown("port", 230 * S, items, &sel) && sel != before) {
                    changed = true;
                    if (group && sel == 0) r.mode = 3;
                    else if (sel == base - 1) r.mode = 2;
                    else if (sel >= base && sel < base + int(ports.size())) {
                        const auto& pc = ports[size_t(sel - base)];
                        r = Route{pc.mode, pc.a, pc.mode == 0 ? pc.b : pc.a};
                    }
                }
                ImGui::TableNextColumn();
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 8 * S);
                ImGui::PushFont(F(uiFonts().label));
                const ImVec4 soft = lighten(kMuted, 0.2f);
                if (r.mode == 3) ImGui::TextColored(soft, "como a Banda: %s", describe(routes_[palco::BusBand]).c_str());
                else if (r.mode == 2) ImGui::TextColored(soft, "—");
                else if (r.mode == 0) ImGui::TextColored(soft, "canais %d e %d da placa", r.a + 1, r.b + 1);
                else ImGui::TextColored(soft, "canal %d da placa", r.a + 1);
                ImGui::PopFont();
                ImGui::PopID();
                continue;
            }
            // "Saída": [Igual à Banda] · Desligado · Saída 1..N
            ImGui::TableNextColumn();
            std::vector<std::string> first;
            if (group) first.push_back("Igual à Banda");
            first.push_back("Desligado");
            for (const auto& n : outNames) first.push_back(n);
            const int base = group ? 2 : 1;  // índice da "Saída 1" na lista
            int sel = r.mode == 3 ? 0 : r.mode == 2 ? base - 1 : base + r.a;
            if (dropdown("out1", 170 * S, first, &sel)) {
                changed = true;
                if (group && sel == 0) r.mode = 3;
                else if (sel == base - 1) r.mode = 2;
                else {
                    const bool wasOn = r.mode == 0 || r.mode == 1;
                    r.a = sel - base;
                    if (!wasOn) r.mode = 1;  // ligando agora: começa mono (escolha a 2ª saída para estéreo)
                }
            }
            // "2ª saída": nenhuma (mono) · Saída 1..N (estéreo)
            ImGui::TableNextColumn();
            if (r.mode == 3) {
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5 * S);
                ImGui::TextColored(kMuted, "como a Banda: %s", describe(routes_[palco::BusBand]).c_str());
            } else if (r.mode == 2) {
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5 * S);
                ImGui::TextColored(kMuted, "—");
            } else {
                std::vector<std::string> second;
                second.push_back("nenhuma (mono)");
                for (const auto& n : outNames) second.push_back(n);
                int sel2 = r.mode == 0 ? r.b + 1 : 0;
                if (dropdown("out2", 170 * S, second, &sel2)) {
                    changed = true;
                    if (sel2 == 0) r.mode = 1;
                    else {
                        r.mode = 0;
                        r.b = sel2 - 1;
                    }
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }    ImGui::PopStyleVar();
    if (changed) {
        applyRoutes();
        routesSaved_ = true;
        savedRoutesOutputs_ = outputs_;
        for (int b = 0; b < palco::kNumBuses; ++b) {
            savedRoutes_[b] = routes_[b];
            savedHas_[b] = true;
        }
        saveSettings();
        if (prof && !dual()) saveProfileRoutes();  // as rotas ficam guardadas no perfil desta interface (com duas: no config)
    }
    ImGui::Dummy(ImVec2(0, 4 * S));
    if (!prof && button("Voltar ao roteamento padrão", BtnSecondary)) {
        defaultRoutes();
        applyRoutes();
        routesSaved_ = false;
        for (bool& h : savedHas_) h = false;
        saveSettings();
    }
    const bool leak = [&] {
        // click ou guia na mesma saída que alguma parte da música (Banda ou grupo)
        for (int m = 0; m < palco::kNumBuses; ++m) {
            if (!palco::isMusicBus(m)) continue;
            const Route& band = routes_[m].mode == 3 ? routes_[palco::BusBand] : routes_[m];
            if (band.mode == 2) continue;
            for (int b : {int(palco::BusClick), int(palco::BusGuide)}) {
                const Route& r = routes_[b];
                if (r.mode == 2) continue;
                for (int o : {r.a, r.mode == 0 ? r.b : r.a})
                    if (o == band.a || (band.mode == 0 && o == band.b)) return true;
            }
        }
        return false;
    }();
    if (leak) ImGui::TextColored(kRed, "Atenção: click ou guia está saindo junto com a banda (PA).");
}

void TesterApp::drawTests() {
    const float S = ui();
    const palco::InterfaceProfile* prof = dual() ? &combo_
                                          : activeProfile_ >= 0 && activeProfile_ < int(profiles_.size()) && !profiles_[size_t(activeProfile_)].ports.empty()
                                              ? &profiles_[size_t(activeProfile_)]
                                              : nullptr;
    sectionTitle("Teste de saída");
    ImGui::PushFont(F(uiFonts().mid));
    ImGui::TextColored(kAmber, "Tire o fone antes: cada botão toca 4 bipes curtos numa saída só, no volume normal.");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 6 * S));
    if (prof) {  // grade por porta: Porta 1: Esq | Dir
        int n = 0;
        for (const auto& pt : prof->ports) {
            ImGui::PushID(n++);
            const ImVec2 rp = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(rp + ImVec2(0, 8 * S));
            ImGui::TextUnformatted(pt.label.c_str());
            ImGui::SetCursorScreenPos(rp + ImVec2(110 * S, 0));
            if (pt.stereo()) {
                if (button("Esq", BtnSecondary, ImVec2(90 * S, 34 * S))) beep(pt.left);
                ImGui::SameLine(0, 8 * S);
                if (button("Dir", BtnSecondary, ImVec2(90 * S, 34 * S))) beep(pt.right);
            } else if (button("Bip", BtnSecondary, ImVec2(90 * S, 34 * S))) {
                beep(pt.left);
            }
            ImGui::PopID();
        }
    } else {
        for (int o = 0; o < std::min(outputs_, 32); ++o) {
            if (o % 4) ImGui::SameLine(0, 8 * S);
            char lab[48];
            std::snprintf(lab, sizeof lab, outputs_ == 2 ? (o == 0 ? "Saída 1 (esquerda)" : "Saída 2 (direita)") : "Saída %d", o + 1);
            if (button(lab, BtnSecondary, ImVec2(170 * S, 34 * S))) beep(o);
        }
    }
    ImGui::Dummy(ImVec2(0, 14 * S));
    if (toggleSwitch("cue", "Ouvir só o click e a guia (banda e pad ficam em silêncio)", &onlyCue_)) applyBusGains();
    ImGui::PushFont(F(uiFonts().label));
    if (split_ && outputs_ == 2)
        ImGui::TextColored(kMuted, "Com \"Estéreo dividido\", aperte Tocar: o click e a guia devem sair só no lado esquerdo e a banda só no direito.");
    else
        ImGui::TextColored(kMuted, "Aperte Tocar: o click e a guia devem sair só nas portas indicadas em Endereçamento.");
    ImGui::PopFont();
}

namespace {
struct LearnActionInfo { const char* key; const char* name; };
const LearnActionInfo kLearnActions[] = {
    {"tocar", "Tocar / Parar"},          {"proxima", "Próxima música"},   {"anterior", "Música anterior"},
    {"secao+", "Próxima seção"},         {"secao-", "Seção anterior"},    {"fade", "Fade"},
    {"repetir", "Repetir seção"},        {"clicklivre", "Click livre"},
};
constexpr int kNumLearn = int(sizeof(kLearnActions) / sizeof(kLearnActions[0]));
// Nome do gatilho para a tela: "tecla PageDown" -> "Tecla Page Down"; "nota 36 ch 1" -> "MIDI nota 36 (canal 1)"
std::string triggerLabel(const std::string& trig) {
    std::istringstream ss(trig);
    std::string kind, a, chw, ch;
    ss >> kind >> a >> chw >> ch;
    if (kind == "tecla") {
        const ImGuiKey k = ImGuiKey(std::atoi(a.c_str()));
        const char* n = ImGui::GetKeyName(k);
        return std::string("Tecla ") + (n && *n ? n : a.c_str());
    }
    const std::string c = ch.empty() ? "" : " (canal " + ch + ")";
    if (kind == "nota") return "MIDI nota " + a + c;
    if (kind == "cc") return "MIDI CC " + a + c;
    if (kind == "pc") return "MIDI program " + a + c;
    return trig;
}
}  // namespace

void TesterApp::runLearned(const std::string& action) {
    if (!engine_) return;
    const bool playing = engine_->isPlaying();
    if (action == "tocar") {
        (void)playing;
        togglePlay();
    } else if (action == "proxima") {
        engine_->nextSong();
    } else if (action == "anterior") {
        engine_->previousSong();
    } else if (action == "secao+" || action == "secao-") {
        const int cur = engine_->currentSong();
        if (cur < 0 || cur >= int(songs_.size())) return;
        const palco::Song& s = *songs_[size_t(cur)].master;
        const bool arranged = !s.order.empty();
        const int n = arranged ? int(s.order.size()) : int(s.sections.size());
        if (n <= 0) return;
        int at = arranged ? engine_->currentItem() : engine_->currentSection();
        const int pend = arranged ? engine_->pendingItem() : engine_->pendingSection();
        if (pend >= 0) at = pend;  // apertou de novo: anda a partir do pulo já agendado
        const int target = std::clamp(at + (action == "secao+" ? 1 : -1), 0, n - 1);
        if (playing) engine_->jumpToSection(target, Quantize(quantize_));
        else if (arranged) engine_->seekItem(target, s.sectionStart(s.order[size_t(target)]));
        else engine_->seek(s.sectionStart(target));
    } else if (action == "fade") {
        const int fade = engine_->fadeState();
        const bool silent = fade == 0 && engine_->fadeLevel() < 0.5f;
        if (fade < 0 || silent) engine_->fadeIn(6.0);
        else engine_->fadeOut(4.0);
    } else if (action == "repetir") {
        engine_->setLoopSection(!engine_->isLoopEnabled());
    } else if (action == "clicklivre") {
        applyFreeClick(!engine_->isFreeClickOn());
    }
}

void TesterApp::pollLearned() {
    // MIDI recebido (thread do MIDI) e vínculos aprendidos
    std::vector<std::string> trig;
    std::string captured;
    {
        std::lock_guard<std::mutex> lock(midiMutex_);
        trig.swap(midiTriggers_);
        captured.swap(learnCaptured_);
    }
    // teclado: só com a janela em foco e sem campo de texto ativo
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput && !askUnsaved_) {
        for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
            const ImGuiKey key = ImGuiKey(k);
            if ((k >= ImGuiKey_MouseLeft && k <= ImGuiKey_MouseWheelY) || (k >= ImGuiKey_ReservedForModCtrl && k <= ImGuiKey_ReservedForModSuper) ||
                (k >= ImGuiKey_LeftCtrl && k <= ImGuiKey_RightSuper) || (k >= ImGuiKey_GamepadStart && k <= ImGuiKey_GamepadRStickDown))
                continue;
            if (!ImGui::IsKeyPressed(key, false)) continue;
            if (learnAction_ >= 0) {
                if (key == ImGuiKey_Escape) learnAction_ = -1;  // cancela
                else captured = "tecla " + std::to_string(k);
                break;
            }
            trig.push_back("tecla " + std::to_string(k));
        }
    }
    if (learnAction_ >= 0 && !captured.empty()) {  // vincula: o mesmo gatilho sai de outra ação
        const std::string act = kLearnActions[learnAction_].key;
        learnMap_.erase(std::remove_if(learnMap_.begin(), learnMap_.end(),
                                       [&](const std::string& b) { return b.substr(b.find(' ') + 1) == captured; }),
                        learnMap_.end());
        learnMap_.push_back(act + " " + captured);
        learnAction_ = -1;
        syncLearnedMidi();
        saveSettings();
        return;
    }
    for (const auto& tg : trig)
        for (const auto& b : learnMap_) {
            const size_t sp = b.find(' ');
            if (sp != std::string::npos && b.substr(sp + 1) == tg) runLearned(b.substr(0, sp));
        }
}

// ---------- Controle pelo celular ----------

namespace {
std::string jsonStr(const std::string& s) {
    std::string o = "\"";
    for (const unsigned char c : s) {
        if (c == '"' || c == '\\') o += '\\', o += char(c);
        else if (c < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            o += b;
        } else o += char(c);
    }
    return o + "\"";
}
std::string hexColor(const ImVec4& c) {
    char b[8];
    std::snprintf(b, sizeof b, "#%02x%02x%02x", int(std::clamp(c.x, 0.0f, 1.0f) * 255 + 0.5f), int(std::clamp(c.y, 0.0f, 1.0f) * 255 + 0.5f),
                  int(std::clamp(c.z, 0.0f, 1.0f) * 255 + 0.5f));
    return b;
}
std::string newRemoteCode() {
    std::random_device rd;
    char b[8];
    std::snprintf(b, sizeof b, "%04u", unsigned(rd() % 10000u));
    return b;
}
}  // namespace

void TesterApp::startRemote() {
    remoteErr_.clear();
    if (remoteCode_.size() != 4) remoteCode_ = newRemoteCode();
    std::string err;
    for (int k = 0; k < 10; ++k)  // porta ocupada por outro programa: tenta as seguintes
        if (remote_.start(remotePort_ + k, remoteCode_, err)) {
            remoteStateAt_ = -10;
            remoteAddrsAt_ = -10;
            return;
        }
    remoteErr_ = err;
}

// Ações que chegam do celular: as mesmas dos botões da tela (rodam aqui, na thread da interface).
void TesterApp::runRemote(const std::string& action, int arg) {
    if (!engine_) return;
    if (action == "tocar" || action == "fade" || action == "repetir" || action == "clicklivre") {
        runLearned(action);
    } else if (action == "proxima" || action == "anterior") {
        cue_ = -1;
        runLearned(action);
    } else if (action == "pad") {
        engine_->setPadEnabled(!engine_->isPadEnabled());
    } else if (action.rfind("vol_", 0) == 0) {
        // Faders: arg = dB + 60 (0..66); 0 = mudo. Mesma faixa do mixer do Palco (−60..+6).
        const float db = float(std::clamp(arg, 0, 66)) - 60.0f;
        float* target = nullptr;
        if (action == "vol_banda") target = &busDb_[palco::BusBand];
        else if (action == "vol_click") target = &busDb_[palco::BusClick];
        else if (action == "vol_guia") target = &busDb_[palco::BusGuide];
        else if (action == "vol_pad") target = &busDb_[palco::BusPad];
        else if (action == "vol_master") target = &masterDb_;
        if (!target) return;
        *target = db;
        applyBusGains();
    } else if (action == "tom_mais" || action == "tom_menos" || action == "tom_zero") {
        const int v = viewSong();
        if (v < 0 || v >= int(songs_.size())) return;
        Entry& e = songs_[size_t(v)];
        const int nt = action == "tom_zero" ? 0 : std::clamp(e.master->transpose + (action == "tom_mais" ? 1 : -1), -12, 12);
        if (nt == e.master->transpose) return;
        e.master->transpose = nt;
        viewTranspose(nt);
        std::string err;
        if (!saveTranspose(e, err)) message_ = "Não consegui gravar o tom: " + err;
    } else if (action == "andam_mais" || action == "andam_menos" || action == "andam_zero") {
        // Como no Palco: só parado (a música recarrega), e não vale para só click nem medley.
        if (engine_->isPlaying()) return;
        const int v = viewSong();
        if (v < 0 || v >= int(songs_.size())) return;
        Entry& e = songs_[size_t(v)];
        const int np = action == "andam_zero" ? 0 : std::clamp(e.master->tempoPct + (action == "andam_mais" ? 1 : -1), -20, 20);
        if (np == e.master->tempoPct || e.isClick || e.isMedley) return;
        e.master->setTempoPct(np);
        pushSetlist();
        engine_->goToSong(v);
        std::string err;
        if (!rewritePalcoLines(e, {"tempo_pct "}, np ? std::vector<std::string>{"tempo_pct " + std::to_string(np) + "     # andamento ajustado (%)"}
                                                    : std::vector<std::string>{}, err))
            message_ = "Não consegui gravar o andamento: " + err;
    } else if (action == "arranjo") {
        // arg 0 = Original; i+1 = i-ésimo arranjo da música. Só parado (o motor recarrega a ordem).
        if (engine_->isPlaying()) return;
        const int v = viewSong();
        if (v < 0 || v >= int(songs_.size())) return;
        Entry& e = songs_[size_t(v)];
        palco::Song& s = *e.master;
        if (arg < 0 || arg > int(s.arrangements.size())) return;
        const std::string nome = arg == 0 ? std::string() : s.arrangements[size_t(arg - 1)].name;
        if (nome == s.activeArrangement) return;
        s.activeArrangement = nome;
        s.applyArrangement();
        std::string err;
        saveFailed_ = !saveArrangements(e, err);
        if (saveFailed_) message_ = "Não consegui gravar o arranjo: " + err;
        pushSetlist();
        engine_->goToSong(v);
    } else if (action == "musica") {
        selectSong(arg);  // parado: vira a atual; tocando outra: fica pronta até o Play
    } else if (action == "secao") {
        // Sempre a música que está no motor (a que toca). Tocando: agenda o pulo (de novo = cancela);
        // parado: vai para o início da seção.
        const int cur = engine_->currentSong();
        if (cur < 0 || cur >= int(songs_.size())) return;
        const palco::Song& s = *songs_[size_t(cur)].master;
        const bool arr = !s.order.empty();
        const int n = arr ? int(s.order.size()) : int(s.sections.size());
        if (arg < 0 || arg >= n) return;
        if (engine_->isPlaying()) {
            const int pend = arr ? engine_->pendingItem() : engine_->pendingSection();
            if (!arr && arg == engine_->currentSection() && engine_->isLoopEnabled()) {
                engine_->setLoopSection(false);  // repetir ligado: tocar na atual desliga
            } else if (arg == pend) {
                engine_->cancelJump();
                pendingSec_ = -1;
            } else {
                engine_->jumpToSection(arg, Quantize(quantize_));
                if (!arr && quantize_ != 0) {
                    pendingSec_ = arg;
                    pendingSong_ = cur;
                    pendingAt_ = ImGui::GetTime();
                }
            }
        } else if (arr) {
            engine_->seekItem(arg, s.sectionStart(s.order[size_t(arg)]));
        } else {
            engine_->seek(s.sectionStart(arg));
        }
    }
}

// Estado para a página do celular (JSON pequeno; o celular pede ~3 vezes por segundo).
std::string TesterApp::remoteState() const {
    std::ostringstream o;
    o.imbue(std::locale::classic());
    const auto& th = palco_theme::theme();
    o << "{\"tema\":{\"bg\":\"" << hexColor(th.bg) << "\",\"surf\":\"" << hexColor(th.surf) << "\",\"surf2\":\"" << hexColor(th.surf2)
      << "\",\"text\":\"" << hexColor(th.text) << "\",\"muted\":\"" << hexColor(th.muted) << "\",\"accent\":\"" << hexColor(th.accent)
      << "\",\"secEscuro\":" << (th.secDarkText ? "true" : "false") << "}";
    if (!engine_) return o.str() + ",\"musica\":-1,\"setlist\":[]}";
    const int cur = engine_->currentSong();
    const palco::Song* s = cur >= 0 && cur < int(songs_.size()) ? songs_[size_t(cur)].master.get() : nullptr;
    const bool playing = engine_->isPlaying();
    const int cq = cue_.load();
    o << ",\"tocando\":" << (playing ? "true" : "false") << ",\"musica\":" << (s ? cur : -1)
      << ",\"pronta\":" << (cq >= 0 && cq < int(songs_.size()) && cq != cur ? cq : -1);
    o << std::fixed << std::setprecision(2);
    if (s) {
        const bool arr = !s->order.empty();
        o << ",\"titulo\":" << jsonStr(s->title) << ",\"bpm\":" << s->bpm << ",\"transpose\":" << engine_->transpose();
        if (s->key >= 0) o << ",\"tom\":\"" << kKeys[((s->key + engine_->transpose()) % 12 + 12) % 12] << "\"";
        // tempo: sem arranjo, a posição no áudio; com arranjo, a soma dos itens já tocados
        const double sr = s->sampleRate > 0 ? s->sampleRate : 48000.0;
        const int64_t pos = std::max<int64_t>(0, engine_->positionFrames());
        double p = 0, d = 0;
        if (!arr) {
            p = double(pos) / sr;
            d = double(s->lengthFrames) / sr;
        } else {
            const int item = engine_->currentItem();
            for (int i = 0; i < int(s->order.size()); ++i) {
                const int sec = s->order[size_t(i)];
                if (sec < 0 || sec >= int(s->sections.size())) continue;
                const double len = double(s->sectionEnd(sec) - s->sectionStart(sec)) / sr;
                if (i < item) p += len;
                else if (i == item) p += std::clamp(double(pos - s->sectionStart(sec)) / sr, 0.0, len);
                d += len;
            }
        }
        o << ",\"pos\":" << std::min(p, d) << ",\"dur\":" << d;
        o << ",\"secao\":" << (arr ? engine_->currentItem() : engine_->currentSection())
          << ",\"pendente\":" << (arr ? engine_->pendingItem() : engine_->pendingSection()) << ",\"secoes\":[";
        const palco::Arrangement* a = arr ? s->findArrangement(s->activeArrangement) : nullptr;
        const int n = arr ? int(s->order.size()) : int(s->sections.size());
        for (int i = 0; i < n; ++i) {
            const int sec = arr ? s->order[size_t(i)] : i;
            if (sec < 0 || sec >= int(s->sections.size())) {
                o << (i ? "," : "") << "{\"n\":\"?\",\"cor\":\"#808080\",\"c\":0}";
                continue;
            }
            const auto& se = s->sections[size_t(sec)];
            std::string name = se.name;
            if (a && i < int(a->items.size()) && !a->items[size_t(i)].label.empty()) name = a->items[size_t(i)].label;
            o << (i ? "," : "") << "{\"n\":" << jsonStr(name) << ",\"cor\":\"" << hexColor(sectionColor(se.name)) << "\",\"c\":" << se.lengthBars << "}";
        }
        o << "]";
    } else {
        o << ",\"secoes\":[]";
    }
    // Mixer geral (dB), andamento e arranjos para a página do celular.
    o << ",\"vol\":[" << busDb_[palco::BusBand] << "," << busDb_[palco::BusClick] << "," << busDb_[palco::BusGuide] << "," << busDb_[palco::BusPad]
      << "," << masterDb_ << "]";
    {
        const int v = viewSong();
        if (v >= 0 && v < int(songs_.size())) {
            const Entry& e = songs_[size_t(v)];
            o << ",\"tomVista\":" << e.master->transpose << ",\"andamento\":" << e.master->tempoPct
              << ",\"andamOk\":" << ((e.isClick || e.isMedley || engine_->isPlaying()) ? "false" : "true") << ",\"arranjos\":[";
            for (size_t i = 0; i < e.master->arrangements.size(); ++i) o << (i ? "," : "") << jsonStr(e.master->arrangements[i].name);
            o << "],\"arranjoAtivo\":" << jsonStr(e.master->activeArrangement);
        }
    }
    o << ",\"repetir\":" << (engine_->isLoopEnabled() ? "true" : "false") << ",\"fade\":" << engine_->fadeState()
      << ",\"fadeNivel\":" << engine_->fadeLevel() << ",\"pad\":" << (engine_->isPadEnabled() ? "true" : "false") << ",\"padTom\":\""
      << kKeys[((engine_->padKeyNow() % 12) + 12) % 12] << "\",\"clickLivre\":" << (engine_->isFreeClickOn() ? "true" : "false")
      << ",\"clickBpm\":" << freeBpm_ << ",\"quantizacao\":" << jsonStr(kQuantNames[std::clamp(quantize_, 0, 3)]) << ",\"setlist\":[";
    for (size_t i = 0; i < songs_.size(); ++i) {
        const auto& e = songs_[i];
        const int k = e.master->key;
        o << (i ? "," : "") << "{\"t\":" << jsonStr(e.master->title) << ",\"tom\":\""
          << (k >= 0 ? kKeys[((k + e.master->transpose) % 12 + 12) % 12] : "") << "\"" << (e.temp ? ",\"fora\":true" : "") << "}";
    }
    o << "]}";
    return o.str();
}

void TesterApp::pollRemote() {
    if (!remote_.running()) return;
    const auto acts = remote_.takeActions();
    for (const auto& a : acts)
        if (!locked_.load()) runRemote(a.name, a.arg);  // sem licença o celular não manda
    const double now = ImGui::GetTime();
    // Depois de uma ação, o motor leva um bloco de áudio para aplicar: o próximo estado já mostra.
    if (!acts.empty() || now - remoteStateAt_ >= 0.1) {
        remoteStateAt_ = now;
        remote_.setState(remoteState());
    }
}

void TesterApp::drawRemote() {
    const float S = ui();
    sectionTitle("Controle pelo celular  ·  Play, seções e setlist na mão");
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "O celular precisa estar no mesmo Wi-Fi que este computador. Não instala nada: é só apontar a câmera para o código.");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4 * S));
    bool on = remote_.running();
    if (toggleSwitch("remote", "Ligar o controle pelo celular", &on, "Abre uma página do Palco na rede local para o celular controlar o show")) {
        if (on) startRemote();
        else remote_.stop();
        remoteOn_ = remote_.running();
        saveSettings();
    }
    if (!remoteErr_.empty()) {
        ImGui::Dummy(ImVec2(0, 2 * S));
        ImGui::TextColored(kRed, "%s", remoteErr_.c_str());
    }
    if (!remote_.running()) {
        ImGui::Dummy(ImVec2(0, 12 * S));
        return;
    }
    const double now = ImGui::GetTime();
    if (now - remoteAddrsAt_ > 5.0) {  // Wi-Fi trocou, cabo conectado...
        remoteAddrsAt_ = now;
        remoteAddrs_ = RemoteServer::localAddresses();
    }
    if (remoteAddrSel_ >= int(remoteAddrs_.size())) remoteAddrSel_ = 0;
    ImGui::Dummy(ImVec2(0, 8 * S));
    if (remoteAddrs_.empty()) {
        ImGui::TextColored(kAmber, "Este computador não está em nenhuma rede. Conecte no Wi-Fi (ou no roteador do palco) para usar o celular.");
        ImGui::Dummy(ImVec2(0, 12 * S));
        return;
    }
    const std::string base = "http://" + remoteAddrs_[size_t(remoteAddrSel_)] + ":" + std::to_string(remote_.port());
    const std::string url = base + "/?c=" + remoteCode_;
    if (url != remoteQrText_) {
        remoteQrText_ = url;
        const auto qr = qrcodegen::QrCode::encodeText(url.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
        remoteQrSize_ = qr.getSize();
        remoteQr_.assign(size_t(remoteQrSize_) * size_t(remoteQrSize_), 0);
        for (int y = 0; y < remoteQrSize_; ++y)
            for (int x = 0; x < remoteQrSize_; ++x) remoteQr_[size_t(y) * size_t(remoteQrSize_) + size_t(x)] = qr.getModule(x, y) ? 1 : 0;
    }
    // QR em fundo branco (com a margem que os leitores pedem)
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float box = 184 * S;
    const int quiet = 3;
    const float mod = std::floor(box / float(remoteQrSize_ + 2 * quiet));
    const float side = mod * float(remoteQrSize_ + 2 * quiet);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, p + ImVec2(side, side), col(1, 1, 1, 1), 10 * S);
    for (int y = 0; y < remoteQrSize_; ++y)
        for (int x = 0; x < remoteQrSize_; ++x)
            if (remoteQr_[size_t(y) * size_t(remoteQrSize_) + size_t(x)]) {
                const ImVec2 a = p + ImVec2(mod * float(x + quiet), mod * float(y + quiet));
                dl->AddRectFilled(a, a + ImVec2(mod, mod), col(0, 0, 0, 1));
            }
    // ao lado: endereço, código e quem está conectado
    const float tx = p.x + side + 24 * S;
    ImGui::SetCursorScreenPos(ImVec2(tx, p.y));
    ImGui::BeginGroup();
    ImGui::TextColored(kMuted, "Aponte a câmera do celular para o código ou abra no navegador:");
    ImGui::PushFont(F(uiFonts().section));
    ImGui::TextUnformatted(base.c_str());
    ImGui::PopFont();
    if (remoteAddrs_.size() > 1) {  // Wi-Fi e cabo: escolher a rede em que o celular está
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "Outra rede deste computador:");
        ImGui::PopFont();
        ImGui::SameLine(0, 8 * S);
        for (int i = 0; i < int(remoteAddrs_.size()); ++i) {
            if (i == remoteAddrSel_) continue;
            ImGui::PushID(i);
            if (button(remoteAddrs_[size_t(i)].c_str(), BtnSecondary, ImVec2(0, 26 * S), "Usar este endereço no código QR")) remoteAddrSel_ = i;
            ImGui::PopID();
            ImGui::SameLine(0, 6 * S);
        }
        ImGui::NewLine();
    }
    ImGui::Dummy(ImVec2(0, 6 * S));
    ImGui::TextColored(kMuted, "Código:");
    ImGui::SameLine(0, 8 * S);
    ImGui::PushFont(F(uiFonts().num28));
    ImGui::TextUnformatted(remoteCode_.c_str());
    ImGui::PopFont();
    ImGui::SameLine(0, 16 * S);
    if (button("Novo código", BtnSecondary, ImVec2(0, 30 * S), "Troca o código: quem já estava conectado precisa ler o QR de novo")) {
        remoteCode_ = newRemoteCode();
        remote_.setCode(remoteCode_);
        saveSettings();
    }
    ImGui::Dummy(ImVec2(0, 6 * S));
    const int n = remote_.clients();
    if (n > 0) ImGui::TextColored(kAccent, n == 1 ? "1 celular conectado agora" : "%d celulares conectados agora", n);
    else ImGui::TextColored(kMuted, "Nenhum celular conectado agora");
    ImGui::PushFont(F(uiFonts().label));
    ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - 8 * S);
    ImGui::TextColored(kMuted,
                       "No celular: Tocar é um toque; para parar, segure o botão. Tocar numa seção agenda o pulo (%s); de novo, cancela. "
                       "Tocar numa música com outra tocando deixa ela pronta para o próximo Tocar.",
                       kQuantNames[std::clamp(quantize_, 0, 3)]);
#ifdef _WIN32
    ImGui::TextColored(kMuted, "Se o celular não abrir a página: na primeira vez o Windows pergunta se o Palco pode usar a rede; escolha Permitir (rede privada).");
#endif
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::EndGroup();
    ImGui::SetCursorScreenPos(ImVec2(p.x, std::max(p.y + side, ImGui::GetItemRectMax().y) + 16 * S));
    ImGui::Dummy(ImVec2(0, 0));
}

// Teclas com vínculo aprendido não fazem a ação padrão do Palco (ex.: espaço).
void TesterApp::syncLearnedMidi() {
    std::lock_guard<std::mutex> lock(midiMutex_);
    learnedMidi_.clear();
    for (const auto& b : learnMap_) {
        const size_t sp = b.find(' ');
        if (sp != std::string::npos && b.compare(sp + 1, 6, "tecla ") != 0) learnedMidi_.insert(b.substr(sp + 1));
    }
}

bool TesterApp::keyIsLearned(int key) const {
    const std::string tg = "tecla " + std::to_string(key);
    for (const auto& b : learnMap_)
        if (b.size() > tg.size() && b.compare(b.size() - tg.size(), tg.size(), tg) == 0) return true;
    return false;
}

void TesterApp::drawLearn() {
    const float S = ui();
    sectionTitle("Aprender  ·  pedal, teclado ou passador de slides");
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "Clique em \"Aprender\" numa ação e aperte o botão do pedal (MIDI), uma tecla ou o passador Bluetooth. Esc cancela.");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4 * S));
    for (int i = 0; i < kNumLearn; ++i) {
        ImGui::PushID(i);
        const ImVec2 rp = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(rp + ImVec2(0, 8 * S));
        ImGui::TextUnformatted(kLearnActions[i].name);
        ImGui::SetCursorScreenPos(rp + ImVec2(190 * S, 0));
        const bool waiting = learnAction_ == i;
        if (button(waiting ? "Aperte agora…" : "Aprender", waiting ? BtnPrimary : BtnSecondary, ImVec2(140 * S, 32 * S),
                   waiting ? "Aperte o pedal ou a tecla (Esc cancela)" : "Ligar esta ação a um pedal ou tecla"))
            learnAction_ = waiting ? -1 : i;
        float x = rp.x + 340 * S;
        int shown = 0;
        for (size_t k = 0; k < learnMap_.size(); ++k) {
            const std::string& b = learnMap_[k];
            const size_t sp = b.find(' ');
            if (sp == std::string::npos || b.substr(0, sp) != kLearnActions[i].key) continue;
            const std::string lab = triggerLabel(b.substr(sp + 1)) + "   \xC3\x97";
            const float w = textSize(uiFonts().label, lab.c_str()).x + 24 * S;
            ImGui::PushID(int(k));
            if (chipButton("rm", ImVec2(x, rp.y + 6 * S), ImVec2(w, 22 * S), lab.c_str(), true, kBlue, "Clique para remover este vínculo")) {
                learnMap_.erase(learnMap_.begin() + long(k));
                syncLearnedMidi();
                saveSettings();
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
            x += w + 6 * S;
            ++shown;
        }
        if (!shown) {
            ImGui::SetCursorScreenPos(ImVec2(x, rp.y + 8 * S));
            ImGui::TextColored(kMuted, "sem vínculo");
        }
        ImGui::SetCursorScreenPos(rp + ImVec2(0, 38 * S));
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0, 12 * S));
}

void TesterApp::drawMidi() {
    const float S = ui();
    drawLearn();
    sectionTitle("Entrada MIDI");
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "Escolha a porta da pedaleira ou do teclado. \"acionou\" indica que uma regra do mapa foi usada.");
    ImGui::PopFont();
    {
        std::vector<std::string> names;
        names.push_back("(nenhuma)");
        for (const auto& pn : midiPorts_) names.push_back(pn);
        int sel = midiPort_ + 1;
        if (dropdown("midiport", 360 * S, names, &sel, nullptr, 40 * S)) {
            if (sel == 0) disconnectMidi();
            else connectMidi(sel - 1);
        }
    }
    ImGui::SameLine(0, 8 * S);
    if (button("Atualizar portas", BtnSecondary, ImVec2(0, 40 * S))) refreshMidiPorts();

    ImGui::Dummy(ImVec2(0, 12 * S));
    sectionTitle("Mensagens recebidas");
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kField);
    ImGui::PushStyleColor(ImGuiCol_Border, kFieldLine);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10 * S);
    ImGui::BeginChild("log", ImVec2(0, 170 * S), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    {
        std::lock_guard<std::mutex> lock(midiMutex_);
        if (midiLog_.empty()) ImGui::TextColored(kMuted, "Nada ainda. Aperte um botão da pedaleira.");
        for (const auto& l : midiLog_) ImGui::TextColored(l.find("acionou") != std::string::npos ? kAccent : kText, "%s", l.c_str());
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);

    ImGui::Dummy(ImVec2(0, 12 * S));
    sectionTitle("Mapa MIDI  ·  o que cada botão faz");
    pushFieldStyle(40);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * S, 10 * S));
    ImGui::InputTextMultiline("##map", mapText_, sizeof mapText_, ImVec2(-1, 260 * S));
    fieldActiveRing();
    ImGui::PopStyleVar();
    popFieldStyle();
    ImGui::Dummy(ImVec2(0, 2 * S));
    if (button("Aplicar mapa", BtnPrimary)) {
        std::lock_guard<std::mutex> lock(midiMutex_);
        std::string err;
        mapStatus_ = midi_ && midi_->loadMap(mapText_, err) ? "Mapa aplicado." : "Erro: " + err;
    }
    ImGui::SameLine(0, 8 * S);
    if (button("Voltar ao mapa padrão", BtnSecondary)) std::snprintf(mapText_, sizeof mapText_, "%s", kDefaultMap);
    if (!mapStatus_.empty()) {
        ImGui::SameLine(0, 12 * S);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 8 * S);
        ImGui::TextColored(mapStatus_.rfind("Erro", 0) == 0 ? kRed : kAccent, "%s", mapStatus_.c_str());
    }
    ImGui::Dummy(ImVec2(0, 20 * S));
    drawRemote();
}

void TesterApp::drawHelp() {
    const float S = ui();
    {  // v38: Aparência (tema e layout da tela Ao vivo)
        if (button("Aparência…", BtnPrimary, ImVec2(160 * S, 0), "Tema (cores e acabamento) e layout da tela Ao vivo (Palco ou Completo)")) openAppearance_ = true;
        ImGui::SameLine(0, 12 * S);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kMuted, "Tema: %s  ·  Ao vivo: %s", palco_theme::theme().name, liveLayout_ ? "Completo" : "Palco");
        ImGui::Dummy(ImVec2(0, 4 * S));
    }
    if (account_.configured()) {
        sectionTitle("Conta e licença");
        drawAccountPanel(std::min(ImGui::GetContentRegionAvail().x, 900 * S));
        ImGui::Dummy(ImVec2(0, 14 * S));
    }
    {  // Atualizações: procura versão nova no GitHub
        bool busy;
        { std::lock_guard<std::mutex> lk(upd_->m); busy = upd_->phase == 1 || upd_->phase == 3; }
        ImGui::BeginDisabled(busy);
        if (button("Procurar atualizações", BtnPrimary, ImVec2(200 * S, 0), "Vê se há uma versão nova do Palco e atualiza com um clique")) startUpdateCheck(true);
        ImGui::EndDisabled();
        ImGui::SameLine(0, 12 * S);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kMuted, "Versão %s", updater::currentVersion().c_str());
        ImGui::Dummy(ImVec2(0, 4 * S));
    }
    struct Topic { const char* title; const char* body; };
    const Topic topics[] = {
        {"Barra de cima",
         "Andamento e compasso, tempo da música e a seção atual (cada bloco é um compasso), com o cartão do que vem a "
         "seguir: tracejado é a próxima seção normal; verde-água é um pulo agendado. No meio: anterior, tocar/pausar (ou "
         "barra de espaço), parar e próxima. À direita, botões de ícone (passe o mouse para ver o nome): Pad (pad "
         "contínuo no tom), Repetir (repete a seção atual), Parar no fim e Fade. O Fade tira só a música em 4 s (click e "
         "guia continuam e a música segue andando); com a música fora, o botão fica âmbar e outro clique a traz de volta "
         "em 6 s."},
        {"Ao vivo",
         "Em cima, a setlist em cartões: clique duplo vai para a música, e o círculo entre os cartões mostra o que acontece "
         "depois de cada uma (quadrado = para, seta = segue sozinho, dois círculos = mistura). No meio, a linha do tempo: "
         "clique numa seção para pular para ela no momento escolhido em \"Ao pular de seção\", ou na forma de onda para ir "
         "direto ao ponto. Embaixo, o mixer: arraste o fader, use a rodinha do mouse ou dê clique duplo para voltar a 0 dB. "
         "M deixa a faixa muda e S toca só as faixas em solo. As faixas ficam em grupos (Bateria, Baixo, Vozes...): clique no "
         "título do grupo para recolher. Ao lado do nome da música, − e + mudam o tom em meio tom (clique duplo volta ao "
         "original). À direita ficam Banda, Click, Guia, Pad e Master. Tab percorre os controles pelo teclado. No rodapé, "
         "\"técnico\" mostra os dados do áudio."},
        {"Setlist",
         "Cole o caminho da pasta do VS (um arquivo de áudio por instrumento, WAV, MP3 ou FLAC) e clique em Adicionar. O "
         "Palco reconhece click, guia, pad e instrumentos pelo nome dos arquivos, e o tom e o BPM pelo nome da pasta (por "
         "exemplo \"Minha Música [E] 72bpm\" ou \"Minha Música - E - 72bpm\") ou pelo próprio click. Escolha o que acontece "
         "depois de cada música: parar, seguir sozinho com contagem, ou misturar."},
        {"Contagem falada",
         "Segure o bloco CLICK (ou clique com o botão direito) e ligue \"Falar 1, 2, 3, 4\": antes da música, nas seções "
         "\"Contagem\" e na contagem entre músicas, uma voz fala o número de cada tempo junto com o click, pela saída do Click. "
         "Na primeira vez o Palco grava a voz com a voz do computador. Para usar a sua voz, clique em \"Abrir pasta\", troque "
         "1.wav, 2.wav, 3.wav, 4.wav... pelas suas gravações (uma palavra por arquivo) e clique em Recarregar."},
        {"Seções",
         "Um VS novo vem como uma seção só. Clique em \"Gravar .palco na pasta\", abra o arquivo .palco no Bloco de Notas e "
         "acrescente linhas como \"section Refrão 9 8\" (nome, compasso inicial, número de compassos). Tire a música da "
         "setlist e adicione de novo para recarregar."},
        {"Devices",
         "Interfaces: cada interface de áudio é um cartão (clique para usar; \"⋯\" para refazer o perfil, as rotas ou a foto). "
         "Endereçamento: para onde vai cada parte. Teste: um bip por porta. Nos alto-falantes do notebook use 2 saídas com \"Estéreo dividido\": click "
         "e guia no lado esquerdo, banda no direito. Com 4 ou mais saídas, a banda vai na 1-2, o click na 3 e a guia na 4."},
        {"MIDI",
         "Escolha a porta da pedaleira. Por padrão, program change escolhe a música, a nota 36 toca e pausa, 37 e 38 vão "
         "para a próxima e a anterior, e as notas 48 em diante pulam para as seções."},
    };
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::min(ImGui::GetContentRegionAvail().x, 900 * S));
    for (const auto& t : topics) {
        sectionTitle(t.title);
        ImGui::TextWrapped("%s", t.body);
        ImGui::Dummy(ImVec2(0, 10 * S));
    }
    ImGui::PushFont(F(uiFonts().label));
    ImGui::TextColored(kMuted, "A setlist e a placa escolhida ficam salvas para a próxima vez.");
    ImGui::PopFont();
    ImGui::PopTextWrapPos();
}

// ---------------- Assistentes de perfil de interface ----------------

namespace {
const int kWizBuses[4] = {palco::BusBand, palco::BusClick, palco::BusGuide, palco::BusPad};
const char* kWizNames[4] = {"Banda (PA)", "Click", "Guia", "Pad"};
// "vid_0d8c&pid_0102" do ID do aparelho, em maiúsculas ("" se não for USB)
std::string vidPid(const std::string& hwId) {
    std::string low = hwId;
    for (char& c : low) c = char(std::tolower((unsigned char)c));
    const size_t v = low.find("vid_");
    if (v == std::string::npos || low.compare(v + 8, 5, "&pid_") != 0 || v + 17 > low.size()) return "";
    std::string s = hwId.substr(v, 17);
    for (char& c : s) c = char(std::toupper((unsigned char)c));
    return s;
}
}  // namespace

void TesterApp::startRouteWizard() {
    if (activeProfile_ < 0 || activeProfile_ >= int(profiles_.size())) return;
    const auto ports = palco::portChoices(profiles_[size_t(activeProfile_)]);
    for (int i = 0; i < 4; ++i) {
        const Route& r = routes_[kWizBuses[i]];
        const int k = r.mode == 2 ? -1 : palco::findPortChoice(ports, r.mode == 0 ? 0 : 1, r.a, r.b);
        wizSel_[i] = k + 1;  // 0 = desligado
    }
    if (wizSel_[0] == 0 && !ports.empty()) wizSel_[0] = 1;  // Banda: primeira porta
    routeWizard_ = true;
    openRouteWizard_ = true;
}

void TesterApp::drawRouteWizard() {
    if (!routeWizard_ || activeProfile_ < 0 || activeProfile_ >= int(profiles_.size()) || profiles_[size_t(activeProfile_)].ports.empty()) {
        routeWizard_ = false;
        return;
    }
    const float S = ui();
    const auto& prof = profiles_[size_t(activeProfile_)];
    const auto ports = palco::portChoices(prof);
    if (openRouteWizard_ && !ImGui::IsPopupOpen("##rotasperfil")) ImGui::OpenPopup("##rotasperfil");
    openRouteWizard_ = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!beginModal("##rotasperfil", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) return;
    ImGui::PushFont(F(uiFonts().title));
    ImGui::TextUnformatted("Para onde vai cada parte?");
    ImGui::PopFont();
    ImGui::TextColored(kMuted, "%s · os grupos da música (Bateria, Baixo…) ficam \"Igual à Banda\".", prof.name.c_str());
    std::vector<std::string> items{"Desligado"};
    for (const auto& pc : ports) items.push_back(pc.label);
    for (int i = 0; i < 4; ++i) {
        ImGui::PushID(i);
        const ImVec2 cp = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(cp + ImVec2(0, 13 * S), cp + ImVec2(8 * S, 21 * S), col(busColor(kWizBuses[i])), 2 * S);
        ImGui::SetCursorScreenPos(cp + ImVec2(14 * S, 0));
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 9 * S);
        ImGui::TextUnformatted(kWizNames[i]);
        ImGui::SameLine(150 * S);
        ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, cp.y));
        dropdown("w", 260 * S, items, &wizSel_[i], nullptr, 34 * S);
        ImGui::PopID();
    }
    // click/guia no mesmo canal que a banda ou o pad: aviso vermelho
    auto chans = [&](int sel) {
        std::vector<int> c;
        if (sel > 0 && sel <= int(ports.size())) {
            c.push_back(ports[size_t(sel - 1)].a);
            if (ports[size_t(sel - 1)].mode == 0) c.push_back(ports[size_t(sel - 1)].b);
        }
        return c;
    };
    bool leak = false;
    for (int m : {0, 3})
        for (int q : {1, 2})
            for (int a : chans(wizSel_[m]))
                for (int b : chans(wizSel_[q])) leak |= a == b;
    if (leak) ImGui::TextColored(kRed, "Atenção: click ou guia na mesma porta que a banda (PA).");
    ImGui::Dummy(ImVec2(0, 4 * S));
    if (button("Salvar", BtnPrimary, ImVec2(130 * S, 34 * S))) {
        for (int i = 0; i < 4; ++i) {
            const int s = wizSel_[i];
            Route& r = routes_[kWizBuses[i]];
            if (s <= 0 || s > int(ports.size())) r = Route{2, 0, 1};
            else {
                const auto& pc = ports[size_t(s - 1)];
                r = Route{pc.mode, pc.a, pc.mode == 0 ? pc.b : pc.a};
            }
        }
        for (int b = palco::BusDrums; b < palco::kNumBuses; ++b) routes_[b] = Route{3, 0, 1};
        applyRoutes();
        routesSaved_ = true;
        savedRoutesOutputs_ = outputs_;
        for (int b = 0; b < palco::kNumBuses; ++b) {
            savedRoutes_[b] = routes_[b];
            savedHas_[b] = true;
        }
        saveSettings();
        saveProfileRoutes();
        routeWizard_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine(0, 8 * S);
    if (button("Agora não", BtnSecondary, ImVec2(130 * S, 34 * S))) {
        routeWizard_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void TesterApp::startMakeProfile() {
    const int di = openDeviceIndex();
    if (di < 0 || !deviceOpen_) return;
    // todos os canais que a placa abriu precisam existir no motor para o bip chegar neles
    if (cbOutputs_ < devChannels_) {
        outputs_ = devChannels_;
        openAudio();
    }
    mkChannels_ = std::clamp(devChannels_, 1, 32);
    const int pi = profileForDevice(di);
    mkPorts_ = pi >= 0 && !profiles_[size_t(pi)].ports.empty() ? int(profiles_[size_t(pi)].ports.size()) : std::max(1, (mkChannels_ + 1) / 2);
    mkPort_.assign(size_t(mkChannels_), 0);
    mkSide_.assign(size_t(mkChannels_), 0);
    std::snprintf(mkName_, sizeof mkName_, "%s", pi >= 0 ? profiles_[size_t(pi)].name.c_str() : devices_[size_t(di)].name.c_str());
    mkError_.clear();
    mkStep_ = 0;
    mkProf_ = true;
    openMkProf_ = true;
}

void TesterApp::drawMakeProfile() {
    if (!mkProf_) return;
    const float S = ui();
    const int di = openDeviceIndex();
    if (openMkProf_ && !ImGui::IsPopupOpen("##criarperfil")) ImGui::OpenPopup("##criarperfil");
    openMkProf_ = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!beginModal("##criarperfil", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) return;
    auto close = [&] {
        mkProf_ = false;
        ImGui::CloseCurrentPopup();
    };
    ImGui::PushFont(F(uiFonts().title));
    ImGui::TextUnformatted("Criar perfil desta interface");
    ImGui::PopFont();
    if (di < 0) {
        ImGui::TextColored(kRed, "A placa não está mais na lista.");
        if (button("Fechar", BtnSecondary, ImVec2(130 * S, 34 * S))) close();
        ImGui::EndPopup();
        return;
    }
    static int lastBeep = -1;
    if (mkStep_ == 0) {
        lastBeep = -1;
        ImGui::Text("%s · %d canais", devices_[size_t(di)].name.c_str(), mkChannels_);
        ImGui::TextColored(kAmber, "Tire o fone antes: vou tocar 4 bipes curtos em cada canal, no volume normal.");
        ImGui::TextColored(kMuted, "Para cada bip, você diz em qual porta (conector) e de que lado ele saiu.");
        if (devices_[size_t(di)].maxChannels > unsigned(mkChannels_))
            ImGui::TextColored(kAmber, "A placa abriu com %d canais, mas aceita até %u: ajuste os alto-falantes no Windows antes.", mkChannels_,
                               devices_[size_t(di)].maxChannels);
        ImGui::Dummy(ImVec2(0, 2 * S));
        ImGui::TextUnformatted("Quantas portas (conectores) a interface tem?");
        stepper("mkports", &mkPorts_, 1, 16, "Conectores físicos de saída");
        ImGui::Dummy(ImVec2(0, 4 * S));
        if (button("Começar", BtnPrimary, ImVec2(130 * S, 34 * S))) {
            if (engine_ && engine_->isPlaying()) engine_->pause();
            mkStep_ = 1;
        }
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(130 * S, 34 * S))) close();
    } else if (mkStep_ <= mkChannels_) {
        const int ch = mkStep_ - 1;
        if (lastBeep != ch) {
            lastBeep = ch;
            beep(ch);
        }
        ImGui::Text("Canal %d de %d: em qual porta e lado saiu o bip?", ch + 1, mkChannels_);
        if (button("Tocar de novo", BtnSecondary, ImVec2(0, 30 * S))) beep(ch);
        ImGui::Dummy(ImVec2(0, 2 * S));
        for (int p = 1; p <= mkPorts_; ++p) {
            if (p > 1 && (p - 1) % 8) ImGui::SameLine(0, 6 * S);
            ImGui::PushID(p);
            if (button(("Porta " + std::to_string(p)).c_str(), mkPort_[size_t(ch)] == p ? BtnPrimary : BtnSecondary, ImVec2(96 * S, 34 * S)))
                mkPort_[size_t(ch)] = p;
            ImGui::PopID();
        }
        static const char* sides[] = {"Esq", "Dir", "Os dois"};
        for (int s = 1; s <= 3; ++s) {
            if (s > 1) ImGui::SameLine(0, 6 * S);
            if (button(sides[s - 1], mkSide_[size_t(ch)] == s ? BtnPrimary : BtnSecondary, ImVec2(96 * S, 34 * S))) mkSide_[size_t(ch)] = s;
        }
        ImGui::SameLine(0, 18 * S);
        bool next = false;
        if (button("Não saiu", BtnSecondary, ImVec2(110 * S, 34 * S))) {
            mkPort_[size_t(ch)] = 0;
            mkSide_[size_t(ch)] = 0;
            next = true;
        }
        ImGui::Dummy(ImVec2(0, 4 * S));
        if (button("Voltar", BtnSecondary, ImVec2(110 * S, 34 * S))) --mkStep_;
        ImGui::SameLine(0, 8 * S);
        const bool ok = mkPort_[size_t(ch)] > 0 && mkSide_[size_t(ch)] > 0;
        ImGui::BeginDisabled(!ok);
        if (button("Próximo", BtnPrimary, ImVec2(110 * S, 34 * S))) next = true;
        ImGui::EndDisabled();
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(110 * S, 34 * S))) close();
        if (next) ++mkStep_;
    } else {
        // Resumo e nome
        palco::InterfaceProfile p;
        mkError_.clear();
        for (int port = 1; port <= mkPorts_; ++port) {
            int l = -1, r = -1, both = -1;
            for (int c = 0; c < mkChannels_; ++c) {
                if (mkPort_[size_t(c)] != port) continue;
                int& slot = mkSide_[size_t(c)] == 1 ? l : mkSide_[size_t(c)] == 2 ? r : both;
                if (slot >= 0) mkError_ = "A Porta " + std::to_string(port) + " recebeu dois canais no mesmo lado: refaça o teste.";
                slot = c;
            }
            palco::ProfilePort pt;
            pt.label = "Porta " + std::to_string(port);
            if (l >= 0 && r >= 0) { pt.left = l; pt.right = r; }
            else if (both >= 0) pt.left = both;
            else if (l >= 0) pt.left = l;
            else if (r >= 0) pt.left = r;
            else continue;
            p.ports.push_back(pt);
        }
        ImGui::TextUnformatted("Resultado:");
        for (const auto& pt : p.ports) {
            if (pt.stereo()) ImGui::TextColored(kMuted, "%s: Esq = canal %d, Dir = canal %d", pt.label.c_str(), pt.left + 1, pt.right + 1);
            else ImGui::TextColored(kMuted, "%s: canal %d (mono)", pt.label.c_str(), pt.left + 1);
        }
        if (p.ports.empty()) mkError_ = "Nenhum bip saiu: confira o volume e os cabos e tente de novo.";
        ImGui::Dummy(ImVec2(0, 2 * S));
        ImGui::TextUnformatted("Nome do perfil");
        textField("##mkname", "Ex.: Minha interface", mkName_, sizeof mkName_, 320 * S);
        if (!mkError_.empty()) ImGui::TextColored(kRed, "%s", mkError_.c_str());
        ImGui::Dummy(ImVec2(0, 4 * S));
        if (button("Voltar", BtnSecondary, ImVec2(110 * S, 34 * S))) --mkStep_;
        ImGui::SameLine(0, 8 * S);
        ImGui::BeginDisabled(!mkError_.empty() || mkName_[0] == 0);
        if (button("Salvar perfil", BtnPrimary, ImVec2(150 * S, 34 * S))) {
            const Device& d = devices_[size_t(di)];
            p.name = mkName_;
            const std::string vp = vidPid(d.hwId);
            if (!vp.empty()) p.match.push_back(vp);
            else p.matchName.push_back(d.name);
            p.channels = mkChannels_;
            p.exclusive = exclusive_;
            p.sampleRate = 48000;
            std::string file = profilesDir() + "\\" + palco::profileFileName(p.name);
            const int pi = profileForDevice(di);
            if (pi >= 0) {  // refazendo: mesmo arquivo; as rotas (em canais) continuam valendo
                file = profileFiles_[size_t(pi)];
                p.routes = profiles_[size_t(pi)].routes;
            }
            std::string err;
            if (palco::saveProfile(file, p, err)) {
                reloadProfiles();
                close();
                openAudio();  // aplica o perfil; sem rotas salvas, abre "Para onde vai cada parte?"
                saveSettings();
            } else {
                mkError_ = err;
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(110 * S, 34 * S))) close();
    }
    ImGui::EndPopup();
}

// ---------------- Duas interfaces (dispositivo agregado) ----------------
// A principal dá o relógio: o callback dela roda o motor com as saídas das duas (principal primeiro).
// Os canais da secundária passam pela ponte (DeviceLink: FIFO + reamostrador com PI) e saem no
// relógio dela. A principal é atrasada para as duas saírem alinhadas.

void TesterApp::closeSecondary() {
    linkOn_.store(false, std::memory_order_release);
    while (linkBusy_.load(std::memory_order_acquire)) std::this_thread::yield();  // a principal terminou de escrever
    if (device2Open_) {
        ma_device_uninit(&device2_);
        device2Open_ = false;
    }
}

int TesterApp::secondaryIndex() const {
    if (dev2Key_.empty() && dev2Name_.empty()) return -1;
    for (size_t i = 0; i < devices_.size(); ++i)
        if (devices_[i].key == dev2Key_) return int(i);
    for (size_t i = 0; i < devices_.size(); ++i)  // a chave pode mudar (outra porta USB): procura pelo nome
        if (devices_[i].name == dev2Name_) return int(i);
    return -1;
}

void TesterApp::openSecondary() {
    closeSecondary();
    if (ch2_ <= 0 || !deviceOpen_ || !ctxOk_) return;
    const int idx = secondaryIndex();
    if (idx < 0) {
        dev2Lost_ = true;  // as saídas dela ficam mudas; volta sozinha quando for conectada
        return;
    }
    dev2Key_ = devices_[size_t(idx)].key;
    if (devices_[size_t(idx)].asio) {  // um driver ASIO por vez, e ele só serve de principal
        dev2Lost_ = true;
        message_ += "A 2ª interface não pode ser ASIO: use a versão do Windows dela (" + dev2Name_ + ").\n";
        return;
    }
    auto tryOpen = [&](bool exclusive) {
        ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
        cfg.playback.format = ma_format_f32;
        cfg.playback.channels = 0;  // canais nativos
        cfg.playback.shareMode = exclusive ? ma_share_mode_exclusive : ma_share_mode_shared;
        cfg.sampleRate = 48000;
        cfg.periodSizeInFrames = ma_uint32(kBuffers[bufferIdx_]);
        cfg.performanceProfile = ma_performance_profile_low_latency;
        cfg.dataCallback = audioCallback2;
        cfg.pUserData = this;
        cfg.playback.pDeviceID = &devices_[size_t(idx)].id;
        return ma_device_init(&ctx_, &cfg, &device2_) == MA_SUCCESS;
    };
    dev2Exclusive_ = exclusive_ && ctx_.backend == ma_backend_wasapi && tryOpen(true);
    if (!dev2Exclusive_ && !tryOpen(false)) {
        dev2Lost_ = true;
        message_ += "Não consegui abrir a 2ª interface (" + dev2Name_ + ").\n";
        return;
    }
    dev2Channels_ = int(std::max<ma_uint32>(1, device2_.playback.channels));
    period2_ = int(std::max<ma_uint32>(1, device2_.playback.internalPeriodSizeInFrames));
    periods2_ = int(std::max<ma_uint32>(1, device2_.playback.internalPeriods));
    // tudo criado aqui, com a 2ª placa parada: o callback não aloca nada
    dev2Scratch_.assign(size_t(8192) * size_t(ch2_), 0.0f);
    link_.init(ch2_, 1024, 48000 / 2);
    maxPull2_ = 0;
    device2Open_ = true;  // para o alinhamento contar com ela
    updateAlignment();
    linkOn_.store(true, std::memory_order_release);
    if (ma_device_start(&device2_) != MA_SUCCESS) {
        device2Open_ = false;
        linkOn_.store(false, std::memory_order_release);
        while (linkBusy_.load(std::memory_order_acquire)) std::this_thread::yield();
        ma_device_uninit(&device2_);
        dev2Lost_ = true;
        return;
    }
    device2Open_ = true;
    dev2Lost_ = false;
}

// Atrasos para as duas saírem juntas: ponte (FIFO) da secundária e linha de atraso da principal.
void TesterApp::updateAlignment() {
    if (!deviceOpen_) return;
    const int period1 = asioActive_ ? std::max(1, asio_.bufferFrames()) : int(std::max<ma_uint32>(1, device_.playback.internalPeriodSizeInFrames));
    const int p1 = std::max(period1, maxPush1_.load(std::memory_order_relaxed));
    const int n1 = asioActive_ ? 2 : int(std::max<ma_uint32>(1, device_.playback.internalPeriods));  // ASIO: buffer duplo
    const int lat1 = p1 * n1;
    const int lat2 = device2Open_ ? period2_ * periods2_ : 0;
    const int bridgeMin = p1 + (device2Open_ ? period2_ * periods2_ : 512) + 256;  // folga: a 2ª placa pode pedir o buffer inteiro de uma vez
    const int rel = int(std::lround(double(adj2Ms_ - adj1Ms_) * 48.0));  // + = atrasa mais a secundária
    int bridge = bridgeMin + std::max(0, rel);
    int delay1 = bridge + lat2 + p1 / 2 - lat1 + std::max(0, -rel);  // p1/2: a ponte recebe em blocos da principal
    if (delay1 < 0) {  // a secundária já é mais rápida: aumenta a ponte em vez de atrasar a principal
        bridge += -delay1;
        delay1 = 0;
    }
    delay1 = std::min(delay1, std::max(0, primDelayCap_ - 1));
    if (device2Open_) link_.setTarget(bridge);
    primDelayFrames_.store(delay1, std::memory_order_relaxed);
    bridgeMs_ = double(bridge) / 48.0;
    delay1Ms_ = double(delay1) / 48.0;
    estOffsetMs_ = double(p1 + (device2Open_ ? period2_ : 0)) / 2.0 / 48.0;  // incerteza: meio bloco de cada placa
}

void TesterApp::renderAudio2(float* out, int frames) {
    if (frames > maxPull2_.load(std::memory_order_relaxed)) maxPull2_.store(frames, std::memory_order_relaxed);  // bloco real da placa
    const int ch2 = link_.channels();
    const int dch = std::max(1, dev2Channels_);
    if (!linkOn_.load(std::memory_order_acquire) || ch2 <= 0 || dev2Scratch_.empty()) {
        std::fill(out, out + size_t(frames) * size_t(dch), 0.0f);
        return;
    }
    const int chunk = int(dev2Scratch_.size() / size_t(ch2));
    for (int done = 0; done < frames;) {
        const int n = std::min(chunk, frames - done);
        link_.pull(dev2Scratch_.data(), n);
        palco::Engine::mapToDevice(dev2Scratch_.data(), ch2, out + size_t(done) * size_t(dch), dch, n);
        done += n;
    }
}

void TesterApp::rebuildCombo() {
    if (ch2_ <= 0) return;
    const int p1 = openDeviceIndex();
    const int p2 = secondaryIndex();
    const palco::InterfaceProfile* a = activeProfile_ >= 0 && activeProfile_ < int(profiles_.size()) ? &profiles_[size_t(activeProfile_)] : nullptr;
    activeProfile2_ = p2 >= 0 ? profileForDevice(p2) : -1;
    if (activeProfile2_ < 0)  // desconectada: procura o perfil pelo nome guardado
        for (int i = 0; i < int(profiles_.size()); ++i)
            if (palco::profileMatches(profiles_[size_t(i)], "", dev2Name_)) activeProfile2_ = i;
    const palco::InterfaceProfile* b = activeProfile2_ >= 0 ? &profiles_[size_t(activeProfile2_)] : nullptr;
    const std::string n1 = palco::shortDeviceName(a ? a->name : (p1 >= 0 ? devices_[size_t(p1)].name : openName_));
    std::string n2 = palco::shortDeviceName(b ? b->name : dev2Name_);
    if (n2 == n1) n2 += " 2";
    combo_ = palco::combineProfiles(a, ch1_, n1, b, ch2_, n2);
    name1_ = n1;
    name2_ = n2;
}

void TesterApp::useAsSecondary(int devIdx) {
    if (devIdx < 0 || devIdx >= int(devices_.size()) || devices_[size_t(devIdx)].key == openKey_) return;
    dev2Key_ = devices_[size_t(devIdx)].key;
    dev2Name_ = devices_[size_t(devIdx)].name;
    const int pi = profileForDevice(devIdx);
    dev2SavedCh_ = pi >= 0 ? profiles_[size_t(pi)].channels : int(devices_[size_t(devIdx)].maxChannels);
    askedKeys_.erase(dev2Key_);
    openAudio();  // novo arranjo de saídas: a música para
    saveSettings();
}

void TesterApp::stopSecondary() {
    dev2Key_.clear();
    dev2Name_.clear();
    openAudio();
    saveSettings();
}

void TesterApp::useAsPrimary(int devIdx) {
    if (devIdx < 0 || devIdx >= int(devices_.size())) return;
    if (devices_[size_t(devIdx)].key == dev2Key_) {  // a secundária vira a principal: troca as duas
        const int old = openDeviceIndex();
        dev2Key_ = old >= 0 ? devices_[size_t(old)].key : "";
        dev2Name_ = old >= 0 ? devices_[size_t(old)].name : "";
        if (old >= 0) {
            const int pi = profileForDevice(old);
            dev2SavedCh_ = pi >= 0 ? profiles_[size_t(pi)].channels : int(devices_[size_t(old)].maxChannels);
        }
    }
    openProfileDevice(devIdx);
}

// "<nome> foi conectada. Quer usar também e vincular as saídas?"
void TesterApp::drawLinkAsk() {
    const bool playing = engine_ && engine_->isPlaying();
    if (askKey_.empty() || playing) return;
    int idx = -1;
    for (size_t i = 0; i < devices_.size(); ++i)
        if (devices_[i].key == askKey_) idx = int(i);
    if (idx < 0 || !deviceOpen_ || deviceLost_) {
        askKey_.clear();
        return;
    }
    const float S = ui();
    if (!ImGui::IsPopupOpen("##vincular")) ImGui::OpenPopup("##vincular");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!beginModal("##vincular", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) return;
    const int pi = profileForDevice(idx);
    std::string nm = pi >= 0 ? profiles_[size_t(pi)].name : devices_[size_t(idx)].name;
    while (!nm.empty() && nm.back() == ' ') nm.pop_back();
    std::string cur = activeProfile_ >= 0 && activeProfile_ < int(profiles_.size()) ? profiles_[size_t(activeProfile_)].name : openName_;
    while (!cur.empty() && cur.back() == ' ') cur.pop_back();
    ImGui::PushFont(F(uiFonts().title));
    ImGui::Text("%s foi conectada", nm.c_str());
    ImGui::PopFont();
    ImGui::TextUnformatted("Quer usar também e vincular as saídas?");
    ImGui::TextColored(kMuted, "As duas tocam juntas; você escolhe o que vai em cada saída de cada uma.");
    ImGui::Dummy(ImVec2(0, 4 * S));
    if (button("Sim, vincular", BtnPrimary, ImVec2(180 * S, 36 * S))) {
        const std::string k = askKey_;
        askKey_.clear();
        newDevBadge_ = false;
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        for (size_t i = 0; i < devices_.size(); ++i)
            if (devices_[i].key == k) useAsSecondary(int(i));
        if (ch2_ > 0) openOutputsBox(-2);  // caixa com as duas interfaces
        return;
    }
    ImGui::SameLine(0, 8 * S);
    if (button(("Não, seguir com a " + cur).c_str(), BtnSecondary, ImVec2(0, 36 * S))) {
        askedKeys_.insert(askKey_);  // não pergunta de novo até desconectar
        askKey_.clear();
        newDevBadge_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// ---------------- 38.3.1: conferência depois de preparar um VS ----------------
// Se o click muda de andamento: seguir o click (mapa de tempo) ou tempo fixo. Se alguma seção ficou
// em dúvida (a fala da guia é só pista; a banda muda uns compassos depois): ajustar ±1 compasso.
void TesterApp::drawReviewAsk() {
    const bool playing = engine_ && engine_->isPlaying();
    if (!reviewOpen_) {
        if (playing || !reimportFolder_.empty()) return;
        bool any = false;
        for (const auto& e : songs_)
            if (!e.isMedley && e.master && (e.master->tempoReviewBpm > 0 || !e.master->reviewSections.empty()) && !reviewSkip_.count(e.source)) any = true;
        if (!any) return;
        reviewOpen_ = true;
    }
    int idx = -1;
    for (size_t i = 0; i < songs_.size(); ++i) {
        const auto& e = songs_[i];
        if (!e.isMedley && e.master && (e.master->tempoReviewBpm > 0 || !e.master->reviewSections.empty()) && !reviewSkip_.count(e.source)) {
            idx = int(i);
            break;
        }
    }
    if (idx < 0) {
        reviewOpen_ = false;
        return;
    }
    const float S = ui();
    Entry& e = songs_[size_t(idx)];
    palco::Song& s = *e.master;
    if (!ImGui::IsPopupOpen("##conferir")) ImGui::OpenPopup("##conferir");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!beginModal("##conferir", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) return;
    ImGui::PushFont(F(uiFonts().title));
    ImGui::Text("Conferir \"%s\"", s.title.c_str());
    ImGui::PopFont();
    std::string err;
    // reaplica no motor (parado) mantendo a música atual
    auto reapply = [&] {
        if (!engine_ || engine_->isPlaying()) return;
        const int cur = engine_->currentSong();
        pushSetlist();
        if (cur >= 0) engine_->goToSong(cur);
    };
    if (s.tempoReviewBpm > 0) {
        ImGui::TextUnformatted("O click deste VS muda de andamento no meio da música.");
        ImGui::TextColored(kMuted, "Seguir o click acompanha as mudanças; tempo fixo usa um BPM só.");
        ImGui::Dummy(ImVec2(0, 4 * S));
        if (button("Seguir o click", BtnPrimary, ImVec2(180 * S, 36 * S), "A grade (compassos, seções, click gerado) acompanha o andamento real do click")) {
            s.tempoReviewBpm = 0;
            if (!rewritePalcoLines(e, {"#@revisar_andamento"}, {}, err)) message_ = "Não consegui gravar o .palco: " + err;
        }
        ImGui::SameLine(0, 8 * S);
        char lb[64];
        std::snprintf(lb, sizeof lb, "Tempo fixo (%.1f BPM)", s.tempoReviewBpm);
        if (button(lb, BtnSecondary, ImVec2(0, 36 * S), "Um andamento só para a música inteira")) {
            const double fixed = s.tempoReviewBpm;
            s.barTempos.clear();
            s.tempoMap.clear();
            s.bpm = fixed;
            s.tempoReviewBpm = 0;
            s.finalize();
            char bl[64];
            std::snprintf(bl, sizeof bl, "bpm %.6g        # tempo fixo (escolhido ao conferir)", fixed);
            if (!rewritePalcoLines(e, {"bpm ", "tempo_bar ", "#@revisar_andamento"}, {bl}, err)) message_ = "Não consegui gravar o .palco: " + err;
            reapply();
        } 
        ImGui::SameLine(0, 8 * S);
        if (button("Depois", BtnSecondary, ImVec2(0, 36 * S))) {
            reviewSkip_.insert(e.source);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
        return;
    }
    // seções em dúvida
    ImGui::TextUnformatted("A guia avisa antes da mudança; confira onde a banda entra de verdade.");
    ImGui::TextColored(kMuted, "Use − e + para mover o começo da seção 1 compasso. \"Ouvir\" toca a partir de 1 compasso antes.");
    ImGui::Dummy(ImVec2(0, 4 * S));
    auto shiftSection = [&](int si, int d) {
        auto secs = s.sections;
        if (si < 0 || si >= int(secs.size())) return;
        auto& cur = secs[size_t(si)];
        const int prevLen = si > 0 ? secs[size_t(si - 1)].lengthBars + d : 1;
        if (cur.startBar + d < 1 || cur.lengthBars - d < 1 || prevLen < 1) return;
        cur.startBar += d;
        cur.lengthBars -= d;
        if (si > 0) secs[size_t(si - 1)].lengthBars = prevLen;
        setSections(e, secs);
    };
    for (int si : std::vector<int>(s.reviewSections)) {
        if (si < 0 || si >= int(s.sections.size())) continue;
        ImGui::PushID(si);
        const auto& sec = s.sections[size_t(si)];
        ImGui::Text("%s", sec.name.c_str());
        ImGui::SameLine(190 * S);
        ImGui::Text("compasso %d", sec.startBar);
        ImGui::SameLine(320 * S);
        if (button("−", BtnSecondary, ImVec2(34 * S, 30 * S), "Começa 1 compasso antes")) shiftSection(si, -1);
        ImGui::SameLine(0, 4 * S);
        if (button("+", BtnSecondary, ImVec2(34 * S, 30 * S), "Começa 1 compasso depois")) shiftSection(si, +1);
        ImGui::SameLine(0, 8 * S);
        if (button("Ouvir", BtnSecondary, ImVec2(70 * S, 30 * S), "Toca a partir de 1 compasso antes do começo")) {
            if (engine_ && !engine_->isPlaying()) {
                if (engine_->currentSong() != idx) engine_->goToSong(idx);
                engine_->seek(std::max<int64_t>(0, s.sectionStart(si) - int64_t(s.framesPerBar())));
                engine_->play();
            }
        }
        ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0, 4 * S));
    if (playing) {
        if (button("Parar", BtnSecondary, ImVec2(90 * S, 34 * S))) engine_->pause();
        ImGui::SameLine(0, 8 * S);
    }
    if (button("Está certo", BtnPrimary, ImVec2(150 * S, 34 * S))) {
        if (playing) engine_->pause();
        s.reviewSections.clear();
        if (!rewritePalcoLines(e, {"#@revisar_secoes"}, {}, err)) message_ = "Não consegui gravar o .palco: " + err;
    }
    ImGui::SameLine(0, 8 * S);
    if (button("Depois", BtnSecondary, ImVec2(0, 34 * S))) {
        if (playing) engine_->pause();
        reviewSkip_.insert(e.source);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// "Reimportar do zero": o .palco atual vira cópia (.palco.anterior-AAAAMMDD-HHMMSS, nada é apagado) e o VS
// volta a "Novo" na Biblioteca; os áudios não são tocados. Em seguida o Palco prepara de novo.
void TesterApp::drawReimportAsk() {
    if (reimportFolder_.empty()) return;
    const float S = ui();
    if (!ImGui::IsPopupOpen("##reimportar")) ImGui::OpenPopup("##reimportar");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!beginModal("##reimportar", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) return;
    ImGui::PushFont(F(uiFonts().title));
    ImGui::TextUnformatted("Reimportar do zero?");
    ImGui::PopFont();
    ImGui::TextUnformatted("O Palco guarda o .palco atual como cópia e analisa o VS de novo");
    ImGui::TextUnformatted("(grade, andamento, seções). Seus áudios não mudam.");
    ImGui::TextColored(kMuted, "Seções, arranjos e mixagem editados à mão voltam ao que o Palco detectar.");
    ImGui::Dummy(ImVec2(0, 4 * S));
    if (button("Reimportar", BtnDanger, ImVec2(150 * S, 36 * S))) {
        std::error_code ec;
        const fs::path pf = fs::u8path(reimportPalco_);
        if (fs::exists(pf, ec)) {
            const std::time_t t = std::time(nullptr);
            char stamp[32];
            std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", std::localtime(&t));
            fs::path bak = fs::path(pf).concat(std::string(".anterior-") + stamp);
            fs::rename(pf, bak, ec);
            if (ec) libMessage_ = "Não consegui guardar o .palco antigo: " + ec.message();
            else {
                startPrepare(reimportFolder_);
                libScanAt_ = -100;
                libMessage_ = "Reimportando… Se esta música está na setlist, tire e coloque de novo quando terminar.";
            }
        }
        reimportFolder_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine(0, 8 * S);
    if (button("Cancelar", BtnSecondary, ImVec2(0, 36 * S))) {
        reimportFolder_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// ---------------- Edit VS: medleys ----------------
// Junta trechos (seções) de VS diferentes numa sequência nova, salva em <biblioteca>\Medleys\*.medley.
// Os VS originais nunca são alterados: o medley só aponta para eles.

std::string TesterApp::medleysDir() const {
    const auto u = (fs::u8path(palco::resolvePath(libraryRoot())) / "Medleys").u8string();
    return std::string(u.begin(), u.end());
}

std::vector<TesterApp::MedleyInfo> TesterApp::listMedleys() const {
    std::vector<MedleyInfo> out;
    std::error_code ec;
    for (const auto& it : fs::directory_iterator(fs::u8path(medleysDir()), ec)) {
        if (!it.is_regular_file(ec) || it.path().extension() != ".medley") continue;
        std::ifstream in(it.path(), std::ios::binary);
        std::stringstream buf;
        buf << in.rdbuf();
        palco::Medley m;
        std::string err;
        if (!palco::medleyFromText(buf.str(), m, err)) continue;
        const auto u = it.path().u8string();
        out.push_back({m.name, std::string(u.begin(), u.end()), int(m.segments.size())});
    }
    std::sort(out.begin(), out.end(), [](const MedleyInfo& a, const MedleyInfo& b) { return a.name < b.name; });
    return out;
}

// VS aberto para o editor (seções, andamento e áudio), um por pasta.
const palco::Song* TesterApp::medSong(const std::string& folder) {
    auto it = medSongs_.find(folder);
    if (it != medSongs_.end()) return it->second.get();
    std::string open = folder;
    for (const auto& v : lib_)
        if (v.folder == folder && !v.palcoFile.empty()) open = v.palcoFile;
    std::string err;
    std::shared_ptr<palco::Song> s(palco::openSong(open, 48000, err, nullptr).release());
    medSongs_[folder] = s;
    if (!s) message_ = "Não consegui abrir " + folder + ": " + err + "\n";
    return s.get();
}

// VS de referência (andamento e compasso) de um item: o próprio trecho, ou, nos compassos vazios,
// o trecho seguinte/anterior.
bool TesterApp::medRefOf(int i, const palco::Song*& so, int& pct) {
    so = nullptr;
    pct = 0;
    if (i < 0 || i >= int(med_.segments.size())) return false;
    const auto& sg = med_.segments[size_t(i)];
    if (!sg.rest) {
        so = medSong(sg.source);
        pct = sg.tempoPct;
        return so != nullptr;
    }
    for (int d = 0; d < 2; ++d) {
        const bool next = (sg.restRef == 0) == (d == 0);
        for (int j = i + (next ? 1 : -1); j >= 0 && j < int(med_.segments.size()); j += next ? 1 : -1)
            if (!med_.segments[size_t(j)].rest) return medRefOf(j, so, pct);
    }
    return false;
}

// Duração (s) de um item, com a pausa "antes da próxima" dele.
double TesterApp::medSegSeconds(int i) {
    const palco::Song* so = nullptr;
    int pct = 0;
    if (!medRefOf(i, so, pct)) return 0;
    const auto& sg = med_.segments[size_t(i)];
    const double spb = 60.0 / (so->bpm * (1.0 + pct / 100.0));
    if (sg.rest) return double(sg.restBars * so->beatsPerBar) * spb;
    double d = sg.section < int(so->sections.size()) ? double(so->sections[size_t(sg.section)].lengthBars * so->beatsPerBar) * spb : 0;
    const bool other = i > 0 && (med_.segments[size_t(i - 1)].rest || sg.source != med_.segments[size_t(i - 1)].source);
    if (other && sg.gapBars > 0) d += double(sg.gapBars * so->beatsPerBar) * spb;
    if (other && sg.gapBars == -1) d += double(std::max(1, so->beatsPerBar / 2)) * spb;
    return d;
}

void TesterApp::medPush() {
    medUndo_.push_back(med_.segments);
    if (medUndo_.size() > 100) medUndo_.erase(medUndo_.begin());
    medRedo_.clear();
    medDirty_ = true;
}

std::string TesterApp::medTitleOf(const std::string& folder) const {
    for (const auto& v : lib_)
        if (v.folder == folder) return v.title;
    const auto u = fs::u8path(folder).filename().u8string();
    return std::string(u.begin(), u.end());
}

bool TesterApp::saveMedley() {
    std::string nm = medName_;
    while (!nm.empty() && nm.back() == ' ') nm.pop_back();
    if (nm.empty()) nm = "Medley";
    palco::Medley m = med_;
    m.name = nm;
    const std::string root = libraryRoot();
    for (auto& s : m.segments)
        if (!s.rest) s.source = palco::toSetlistPath(s.source, root);  // relativo à biblioteca
    std::error_code ec;
    fs::create_directories(fs::u8path(medleysDir()), ec);
    std::string file = palco::profileFileName(nm);
    file = file.substr(0, file.size() - 4) + ".medley";
    const auto target = (fs::u8path(medleysDir()) / fs::u8path(file)).u8string();
    const std::string path(target.begin(), target.end());
    if (!medPath_.empty() && medPath_ != path && fs::exists(fs::u8path(medPath_), ec)) fs::rename(fs::u8path(medPath_), fs::u8path(path), ec);  // renomeado
    std::ofstream o(fs::u8path(path), std::ios::binary | std::ios::trunc);
    if (!o) {
        message_ = "Não consegui salvar o medley.\n";
        return false;
    }
    o << palco::medleyToText(m);
    o.close();
    medPath_ = path;
    med_.name = nm;
    medDirty_ = false;
    libScanAt_ = -100;  // aparece na Biblioteca
    medList_ = listMedleys();
    // o medley já está na setlist: recarrega quando a música parar
    for (int i = 0; i < int(songs_.size()); ++i)
        if (songs_[size_t(i)].source == path && !songs_[size_t(i)].temp) message_ = "Medley salvo. Na setlist, a versão nova entra ao abrir de novo o Palco.\n";
    return true;
}

// Prévia: monta o medley com os VS abertos e toca a partir do trecho escolhido (fora da setlist).
void TesterApp::previewMedley(int fromSeg) {
    if (med_.segments.empty() || !engine_) return;
    std::vector<const palco::Song*> src;
    for (const auto& s : med_.segments) {
        if (s.rest) {  // compassos vazios: sem VS
            src.push_back(nullptr);
            continue;
        }
        const palco::Song* so = medSong(s.source);
        if (!so) return;
        src.push_back(so);
    }
    std::string err;
    auto song = palco::buildMedleySong(med_, src, err);
    if (!song) {
        message_ = "Prévia: " + err + "\n";
        return;
    }
    song->title = std::string(medName_[0] ? medName_ : "Medley") + " (prévia)";
    if (engine_->isPlaying()) engine_->pause();
    for (int i = int(songs_.size()) - 1; i >= 0; --i)  // a prévia anterior sai
        if (songs_[size_t(i)].temp && songs_[size_t(i)].source == "medley-previa") songs_.erase(songs_.begin() + i);
    Entry e;
    e.source = "medley-previa";
    e.temp = true;
    e.isMedley = true;
    e.slot = nextSlot_ + 1000;
    e.stemDb.assign(song->stems.size(), 0.0f);
    e.stemMute.assign(song->stems.size(), false);
    e.stemSolo.assign(song->stems.size(), false);
    e.overview = computeOverview(*song, 1200);
    // seção do trecho (as pausas viram seções "Contagem")
    int secIdx = 0;
    for (int i = 0; i < fromSeg && i < int(med_.segments.size()); ++i) {
        ++secIdx;
        if (i + 1 < int(med_.segments.size()) && !med_.segments[size_t(i + 1)].rest && med_.segments[size_t(i + 1)].gapBars != 0 &&
            (med_.segments[size_t(i)].rest || med_.segments[size_t(i + 1)].source != med_.segments[size_t(i)].source))
            ++secIdx;
    }
    const int64_t at = secIdx < int(song->sections.size()) ? song->sectionStart(secIdx) : 0;
    e.master = std::move(song);
    songs_.push_back(std::move(e));
    const int idx = int(songs_.size()) - 1;
    pushSetlist();
    engine_->goToSong(idx);
    engine_->seek(at);
    engine_->play();
}

void TesterApp::drawEditVs() {
    const float S = ui();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!libLoaded_) libScanAt_ = -100;  // a biblioteca é a fonte dos trechos
    if (!medOpen_) {
        if (ImGui::GetTime() - medListAt_ > 3.0) {
            medList_ = listMedleys();
            medListAt_ = ImGui::GetTime();
        }
        sectionTitle("Edit VS  ·  Medleys");
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "Junte trechos de músicas diferentes numa sequência nova. Os VS originais nunca mudam: para desfazer, é só editar ou excluir o medley.");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, 6 * S));
        static bool openAtStart = [] { const char* v = std::getenv("PALCO_ABRIR"); return v && std::string(v) == "medley"; }();  // capturas
        if (openAtStart && !medList_.empty()) {
            openAtStart = false;
            std::ifstream in(fs::u8path(medList_[0].path), std::ios::binary);
            std::stringstream buf;
            buf << in.rdbuf();
            std::string err;
            if (palco::medleyFromText(buf.str(), med_, err)) {
                for (auto& s : med_.segments) s.source = palco::fromSetlistPath(s.source, libraryRoot());
                std::snprintf(medName_, sizeof medName_, "%s", med_.name.c_str());
                medPath_ = medList_[0].path;
                medOpen_ = true;
                medSel_ = 1;
                if (!med_.segments.empty()) medExpanded_ = med_.segments[0].source;
                return;
            }
        }
        if (button("Novo medley", BtnPrimary, ImVec2(180 * S, 38 * S))) {
            med_ = palco::Medley{};
            std::snprintf(medName_, sizeof medName_, "Novo medley");
            medPath_.clear();
            medUndo_.clear();
            medRedo_.clear();
            medDirty_ = false;
            medSel_ = -1;
            medOpen_ = true;
        }
        ImGui::Dummy(ImVec2(0, 8 * S));
        for (int i = 0; i < int(medList_.size()); ++i) {
            const auto& md = medList_[size_t(i)];
            ImGui::PushID(i);
            const ImVec2 rp = ImGui::GetCursorScreenPos();
            const float w = std::min(ImGui::GetContentRegionAvail().x, 900 * S);
            dl->AddRectFilled(rp, rp + ImVec2(w, 48 * S), col(kPanelV29), 8 * S);
            ImGui::SetCursorScreenPos(rp + ImVec2(14 * S, 8 * S));
            ImGui::PushFont(F(uiFonts().mid));
            ImGui::TextUnformatted(md.name.c_str());
            ImGui::PopFont();
            ImGui::SetCursorScreenPos(rp + ImVec2(14 * S, 28 * S));
            ImGui::PushFont(F(uiFonts().label));
            ImGui::TextColored(kMuted, "%d trecho(s)", md.segments);
            ImGui::PopFont();
            ImGui::SetCursorScreenPos(rp + ImVec2(w - 380 * S, 8 * S));
            if (button("Editar", BtnSecondary, ImVec2(110 * S, 32 * S))) {
                std::ifstream in(fs::u8path(md.path), std::ios::binary);
                std::stringstream buf;
                buf << in.rdbuf();
                std::string err;
                if (palco::medleyFromText(buf.str(), med_, err)) {
                    const std::string root = libraryRoot();
                    for (auto& s : med_.segments) s.source = palco::fromSetlistPath(s.source, root);
                    std::snprintf(medName_, sizeof medName_, "%s", med_.name.c_str());
                    medPath_ = md.path;
                    medUndo_.clear();
                    medRedo_.clear();
                    medDirty_ = false;
                    medSel_ = -1;
                    medOpen_ = true;
                }
            }
            ImGui::SameLine(0, 8 * S);
            if (button("+ Setlist", BtnSecondary, ImVec2(110 * S, 32 * S), "Colocar este medley no fim da setlist")) {
                palco::VsInfo v;
                v.folder = md.path;
                v.title = md.name;
                v.ready = true;
                addVs(v, false);
            }
            ImGui::SameLine(0, 8 * S);
            if (button("Excluir", BtnSecondary, ImVec2(110 * S, 32 * S))) medDeleteAsk_ = i;
            ImGui::SetCursorScreenPos(rp + ImVec2(0, 56 * S));
            ImGui::Dummy(ImVec2(0, 0));
            ImGui::PopID();
        }
        if (medList_.empty()) ImGui::TextColored(kMuted, "Nenhum medley ainda.");
        if (medDeleteAsk_ >= 0 && !ImGui::IsPopupOpen("##medexcluir")) ImGui::OpenPopup("##medexcluir");
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
        if (beginModal("##medexcluir", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) {
            const bool ok = medDeleteAsk_ >= 0 && medDeleteAsk_ < int(medList_.size());
            ImGui::PushFont(F(uiFonts().title));
            ImGui::Text("Excluir o medley \"%s\"?", ok ? medList_[size_t(medDeleteAsk_)].name.c_str() : "");
            ImGui::PopFont();
            ImGui::TextColored(kMuted, "As músicas originais não mudam. O arquivo fica como \".removido\" na pasta Medleys.");
            if (button("Excluir", BtnDanger, ImVec2(120 * S, 34 * S))) {
                if (ok) {
                    std::error_code ec;
                    const fs::path f = fs::u8path(medList_[size_t(medDeleteAsk_)].path);
                    fs::path to = fs::path(f).concat(".removido");
                    for (int n = 2; fs::exists(to, ec); ++n) to = fs::path(f).concat(".removido" + std::to_string(n));
                    fs::rename(f, to, ec);
                    medList_ = listMedleys();
                    libScanAt_ = -100;
                }
                medDeleteAsk_ = -1;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine(0, 8 * S);
            if (button("Cancelar", BtnSecondary, ImVec2(120 * S, 34 * S))) {
                medDeleteAsk_ = -1;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor();
        return;
    }

    // ---- editor ----
    {
        ImGui::PushFont(F(uiFonts().label));
        ImGui::TextColored(kMuted, "Nome do medley");
        ImGui::PopFont();
        if (textField("##medname", "Nome do medley", medName_, sizeof medName_, 360 * S)) medDirty_ = true;
        ImGui::SameLine(0, 10 * S);
        if (button("Salvar", BtnPrimary, ImVec2(110 * S, 40 * S))) saveMedley();
        ImGui::SameLine(0, 6 * S);
        ImGui::BeginDisabled(medUndo_.empty());
        if (button("Desfazer", BtnSecondary, ImVec2(0, 40 * S))) {
            medRedo_.push_back(med_.segments);
            med_.segments = medUndo_.back();
            medUndo_.pop_back();
            medDirty_ = true;
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0, 6 * S);
        ImGui::BeginDisabled(medRedo_.empty());
        if (button("Refazer", BtnSecondary, ImVec2(0, 40 * S))) {
            medUndo_.push_back(med_.segments);
            med_.segments = medRedo_.back();
            medRedo_.pop_back();
            medDirty_ = true;
        }
        ImGui::EndDisabled();
        ImGui::SameLine(0, 6 * S);
        ImGui::BeginDisabled(med_.segments.empty());
        if (button("Prévia", BtnSecondary, ImVec2(0, 40 * S), "Tocar o medley do trecho selecionado (ou do começo)")) previewMedley(std::max(0, medSel_));
        ImGui::EndDisabled();
        ImGui::SameLine(0, 6 * S);
        if (button(medDirty_ ? "Fechar sem salvar" : "Fechar", BtnSecondary, ImVec2(0, 40 * S))) {
            if (engine_ && engine_->isPlaying()) engine_->pause();
            medOpen_ = false;
            medListAt_ = -10;
        }
        // duração total
        double total = 0;
        for (size_t i = 0; i < med_.segments.size(); ++i) total += medSegSeconds(int(i));
        ImGui::SameLine(0, 16 * S);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10 * S);
        ImGui::TextColored(kMuted, "%d trecho(s)  ·  %s", int(med_.segments.size()), fmtTime(total).c_str());
    }
    ImGui::Dummy(ImVec2(0, 6 * S));
    const float h = ImGui::GetContentRegionAvail().y;
    // Esquerda: Biblioteca (abrir uma música mostra as seções; arraste ou clique para pôr no medley)
    ImGui::BeginChild("medlib", ImVec2(400 * S, h), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    sectionTitle("Biblioteca");
    textField("##medbusca", "Buscar música", medSearch_, sizeof medSearch_, ImGui::GetContentRegionAvail().x);
    std::string q = medSearch_;
    for (char& c : q) c = char(std::tolower((unsigned char)c));
    for (int li = 0; li < int(lib_.size()); ++li) {
        const auto& v = lib_[size_t(li)];
        if (v.artist == "Medley" && isMedleyPath(v.folder)) continue;
        std::string nm = v.title;
        for (char& c : nm) c = char(std::tolower((unsigned char)c));
        if (!q.empty() && nm.find(q) == std::string::npos) continue;
        ImGui::PushID(li);
        const bool open = medExpanded_ == v.folder;
        char lab[300];
        std::snprintf(lab, sizeof lab, "%s %s%s", open ? "\xE2\x88\x92" : "+", v.title.c_str(), v.ready ? "" : "   (preparar na Biblioteca)");
        if (ImGui::Selectable(lab, open, v.ready ? 0 : ImGuiSelectableFlags_Disabled, ImVec2(0, 28 * S))) medExpanded_ = open ? "" : v.folder;
        if (open) {
            const palco::Song* so = medSong(v.folder);
            if (so) {
                float x = ImGui::GetCursorScreenPos().x + 14 * S;
                const float x0 = x, right = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - 14 * S;
                float y = ImGui::GetCursorScreenPos().y + 2 * S;
                for (int si = 0; si < int(so->sections.size()); ++si) {
                    const auto& sec = so->sections[size_t(si)];
                    const float bw = std::max(70.0f * S, textSize(uiFonts().label, sec.name.c_str()).x + 22 * S);
                    if (x + bw > right && x > x0) {
                        x = x0;
                        y += 34 * S;
                    }
                    ImGui::SetCursorScreenPos(ImVec2(x, y));
                    ImGui::PushID(si);
                    const bool clicked = ImGui::InvisibleButton("sec", ImVec2(bw, 28 * S));
                    const bool hv = ImGui::IsItemHovered();
                    const ImVec4 c = sectionColor(sec.name);
                    dl = ImGui::GetWindowDrawList();
                    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + bw, y + 28 * S), col(alpha(c, hv ? 0.85f : 0.6f)), 6 * S);
                    textCentered(dl, uiFonts().label, ImVec2(x + bw / 2, y + 14 * S), kWhiteText, sec.name.c_str());
                    if (hv) ImGui::SetTooltip("%s · %d compassos\nClique ou arraste para pôr no medley", sec.name.c_str(), sec.lengthBars);
                    if (ImGui::BeginDragDropSource()) {
                        const int payload[2] = {li, si};
                        ImGui::SetDragDropPayload("MEDSEC", payload, sizeof payload);
                        ImGui::Text("%s · %s", v.title.c_str(), sec.name.c_str());
                        ImGui::EndDragDropSource();
                    }
                    if (clicked) {
                        medPush();
                        palco::MedleySegment s;
                        s.source = v.folder;
                        s.section = si;
                        med_.segments.push_back(s);
                        medSel_ = int(med_.segments.size()) - 1;
                    }
                    ImGui::PopID();
                    x += bw + 6 * S;
                }
                ImGui::SetCursorScreenPos(ImVec2(x0 - 14 * S, y + 36 * S));
                ImGui::Dummy(ImVec2(0, 0));
            }
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::SameLine(0, 10 * S);

    // Direita: a linha do medley (blocos na ordem) e os ajustes de cada trecho
    ImGui::BeginChild("medline", ImVec2(0, h), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    dl = ImGui::GetWindowDrawList();
    sectionTitle("Medley  ·  arraste seções para cá");
    auto acceptDrop = [&](int insertAt) {
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("MEDSEC")) {
                const int* d = static_cast<const int*>(pl->Data);
                if (d[0] >= 0 && d[0] < int(lib_.size())) {
                    medPush();
                    palco::MedleySegment s;
                    s.source = lib_[size_t(d[0])].folder;
                    s.section = d[1];
                    insertAt = std::clamp(insertAt, 0, int(med_.segments.size()));
                    med_.segments.insert(med_.segments.begin() + insertAt, s);
                    medSel_ = insertAt;
                }
            }
            ImGui::EndDragDropTarget();
        }
    };
    // faixa com os blocos (largura pela duração)
    {
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float W = ImGui::GetContentRegionAvail().x, H = 46 * S;
        std::vector<double> dur;
        double sum = 0;
        for (size_t i = 0; i < med_.segments.size(); ++i) {
            const double d = std::max(0.2, medSegSeconds(int(i)));
            dur.push_back(d);
            sum += d;
        }
        ImGui::InvisibleButton("strip", ImVec2(W, H));
        acceptDrop(int(med_.segments.size()));
        dl->AddRectFilled(p0, p0 + ImVec2(W, H), col(kField), 8 * S);
        if (med_.segments.empty()) textCentered(dl, uiFonts().mid, p0 + ImVec2(W / 2, H / 2), kMuted, "Arraste seções da Biblioteca para cá (ou clique nelas)");
        float x = p0.x;
        for (size_t i = 0; i < med_.segments.size(); ++i) {
            const float bw = float(dur[i] / std::max(1e-9, sum)) * W;
            const bool rs = med_.segments[i].rest;
            const palco::Song* so = rs ? nullptr : medSong(med_.segments[i].source);
            const std::string sname = rs ? "Pausa " + std::to_string(med_.segments[i].restBars)
                                         : so && med_.segments[i].section < int(so->sections.size()) ? so->sections[size_t(med_.segments[i].section)].name : "?";
            const ImVec4 c = sectionColor(sname);
            dl->AddRectFilled(ImVec2(x + 1, p0.y + 3 * S), ImVec2(x + bw - 1, p0.y + H - 3 * S), col(alpha(c, int(i) == medSel_ ? 0.95f : 0.65f)), 5 * S);
            if (bw > 40 * S) {
                const std::string lab = ellipsize(uiFonts().label, med_.segments[i].label.empty() ? sname : med_.segments[i].label, bw - 8 * S);
                textCentered(dl, uiFonts().label, ImVec2(x + bw / 2, p0.y + H / 2), kWhiteText, lab.c_str());
            }
            x += bw;
        }
    }
    ImGui::Dummy(ImVec2(0, 8 * S));
    // linhas com os ajustes
    int action = 0, actionAt = -1;  // 1 subir, 2 descer, 3 duplicar, 4 excluir
    static const std::vector<std::string> joinNames = {"Corte no compasso", "Crossfade 1 compasso", "Crossfade 2 compassos", "Crossfade 3 compassos",
                                                       "Crossfade 4 compassos"};
    int insertRest = -1;  // "+ Compassos": onde inserir
    for (int i = 0; i < int(med_.segments.size()); ++i) {
        auto& sg = med_.segments[size_t(i)];
        if (sg.rest) {  // compassos vazios: bloco cinza "Pausa N"
            ImGui::PushID(i);
            const ImVec2 rp = ImGui::GetCursorScreenPos();
            const float W = ImGui::GetContentRegionAvail().x;
            const float rowH = 84 * S;
            ImGui::InvisibleButton("row", ImVec2(W, rowH));
            if (ImGui::IsItemClicked()) medSel_ = i;
            acceptDrop(i);
            dl->AddRectFilled(rp, rp + ImVec2(W, rowH - 4 * S), col(i == medSel_ ? kSurf : kPanelV29), 8 * S);
            dl->AddRectFilled(rp, rp + ImVec2(6 * S, rowH - 4 * S), col(sectionColor("Pausa")), 3 * S);
            char head[160];
            std::snprintf(head, sizeof head, "%d. %s", i + 1, sg.label.empty() ? ("Pausa " + std::to_string(sg.restBars)).c_str() : sg.label.c_str());
            text(dl, uiFonts().mid, rp + ImVec2(16 * S, 6 * S), kText, head);
            const palco::Song* rso = nullptr;
            int rpct = 0;
            medRefOf(i, rso, rpct);
            char sub[200];
            std::snprintf(sub, sizeof sub, "Compassos vazios (a banda fica em silêncio)  ·  andamento do trecho %s%s", sg.restRef == 0 ? "seguinte" : "anterior",
                          rso ? ("  ·  " + std::to_string(int(std::lround(rso->bpm * (1.0 + rpct / 100.0)))) + " BPM").c_str() : "");
            text(dl, uiFonts().label, rp + ImVec2(16 * S, 26 * S), kMuted, sub);
            float x = rp.x + 16 * S;
            const float y = rp.y + 48 * S;
            ImGui::PushID("n");
            if (chipButton("m", ImVec2(x, y), ImVec2(24 * S, 24 * S), "\xE2\x88\x92", false, kMuted, "Menos compassos") && sg.restBars > 1) {
                medPush();
                --sg.restBars;
            }
            char nl[32];
            std::snprintf(nl, sizeof nl, "%d compasso(s)", sg.restBars);
            text(dl, uiFonts().label, ImVec2(x + 30 * S, y + 4 * S), kText, nl);
            const float nw = textSize(uiFonts().label, nl).x;
            if (chipButton("p", ImVec2(x + 36 * S + nw, y), ImVec2(24 * S, 24 * S), "+", false, kMuted, "Mais compassos (até 16)") && sg.restBars < 16) {
                medPush();
                ++sg.restBars;
            }
            ImGui::PopID();
            x += 76 * S + nw;
            auto toggle = [&](const char* id, const char* lab, bool on, const char* tip) {
                const float w = textSize(uiFonts().label, lab).x + 22 * S;
                const bool r = chipButton(id, ImVec2(x, y), ImVec2(w, 24 * S), lab, on, kAccent, tip);
                x += w + 8 * S;
                return r;
            };
            if (toggle("ref", sg.restRef == 0 ? "Andamento: seguinte" : "Andamento: anterior", true, "Andamento e compasso iguais aos do trecho seguinte ou do anterior")) {
                medPush();
                sg.restRef = 1 - sg.restRef;
            }
            if (toggle("ck", "Click", sg.restClick, "Click nos compassos vazios")) {
                medPush();
                sg.restClick = !sg.restClick;
            }
            if (toggle("pad", "Pad sustentando", sg.restPad, "O pad do Palco continua soando na pausa")) {
                medPush();
                sg.restPad = !sg.restPad;
            }
            if (toggle("cnt", "Contagem falada", sg.restCount, "Uma voz fala \"1, 2, 3, 4\" nos compassos vazios")) {
                medPush();
                sg.restCount = !sg.restCount;
                if (sg.restCount) wantCountVoice();
            }
            float bx = std::max(rp.x + 300 * S, rp.x + W - 380 * S);
            auto smallBtn = [&](const char* id, const char* lab, const char* tip) {
                const bool r = chipButton(id, ImVec2(bx, rp.y + 8 * S), ImVec2(textSize(uiFonts().label, lab).x + 18 * S, 24 * S), lab, false, kMuted, tip);
                bx += textSize(uiFonts().label, lab).x + 24 * S;
                return r;
            };
            if (smallBtn("up", "Subir", "Subir") && i > 0) action = 1, actionAt = i;
            if (smallBtn("dn", "Descer", "Descer") && i + 1 < int(med_.segments.size())) action = 2, actionAt = i;
            if (smallBtn("dup", "Duplicar", "Duplicar")) action = 3, actionAt = i;
            if (smallBtn("ins", "+ Compassos", "Inserir compassos vazios antes desta pausa")) insertRest = i;
            if (smallBtn("del", "\xC3\x97", "Excluir")) action = 4, actionAt = i;
            ImGui::SetCursorScreenPos(rp + ImVec2(0, rowH));
            ImGui::Dummy(ImVec2(0, 0));
            ImGui::PopID();
            continue;
        }
        const palco::Song* so = medSong(sg.source);
        const std::string sname = so && sg.section < int(so->sections.size()) ? so->sections[size_t(sg.section)].name : "?";
        const bool other = i > 0 && (med_.segments[size_t(i - 1)].rest || sg.source != med_.segments[size_t(i - 1)].source);
        ImGui::PushID(i);
        const ImVec2 rp = ImGui::GetCursorScreenPos();
        const float W = ImGui::GetContentRegionAvail().x;
        const float rowH = other ? 112 * S : 80 * S;
        ImGui::InvisibleButton("row", ImVec2(W, rowH));
        if (ImGui::IsItemClicked()) medSel_ = i;
        acceptDrop(i);
        dl->AddRectFilled(rp, rp + ImVec2(W, rowH - 4 * S), col(i == medSel_ ? kSurf : kPanelV29), 8 * S);
        dl->AddRectFilled(rp, rp + ImVec2(6 * S, rowH - 4 * S), col(sectionColor(sname)), 3 * S);
        char head[300];
        std::snprintf(head, sizeof head, "%d. %s", i + 1, sg.label.empty() ? sname.c_str() : sg.label.c_str());
        text(dl, uiFonts().mid, rp + ImVec2(16 * S, 6 * S), kText, head);
        char sub[300];
        const double bpm = so ? so->bpm * (1.0 + sg.tempoPct / 100.0) : 0;
        std::snprintf(sub, sizeof sub, "%s  ·  %s  ·  %.4g BPM", medTitleOf(sg.source).c_str(), sname.c_str(), bpm);
        text(dl, uiFonts().label, rp + ImVec2(16 * S, 26 * S), kMuted, sub);
        // tom e andamento do trecho
        float x = rp.x + 16 * S;
        const float cy = rp.y + 46 * S;
        auto chipStep = [&](const char* id, float& xx, const char* lab, int* v, int lo, int hi, const char* tip) {
            ImGui::PushID(id);
            if (chipButton("m", ImVec2(xx, cy), ImVec2(24 * S, 24 * S), "\xE2\x88\x92", false, kMuted, tip) && *v > lo) {
                medPush();
                --*v;
            }
            const float tw = textSize(uiFonts().label, lab).x + 14 * S;
            text(dl, uiFonts().label, ImVec2(xx + 30 * S, cy + 4 * S), *v ? kAmber : kText, lab);
            if (chipButton("p", ImVec2(xx + 30 * S + tw, cy), ImVec2(24 * S, 24 * S), "+", false, kMuted, tip) && *v < hi) {
                medPush();
                ++*v;
            }
            xx += 30 * S + tw + 34 * S;
            ImGui::PopID();
        };
        char tl[32], al[32];
        std::snprintf(tl, sizeof tl, sg.transpose ? "Tom %+d" : "Tom original", sg.transpose);
        std::snprintf(al, sizeof al, sg.tempoPct ? "Andamento %+d%%" : "Andamento original", sg.tempoPct);
        chipStep("t", x, tl, &sg.transpose, -12, 12, "Transpor este trecho (semitons)");
        chipStep("a", x, al, &sg.tempoPct, -20, 20, "Andamento deste trecho (%), sem mudar o tom");
        // mover, duplicar, renomear, excluir, tocar daqui
        float bx = std::max(rp.x + 300 * S, rp.x + W - 470 * S);
        auto smallBtn = [&](const char* id, const char* lab, const char* tip) {
            const bool r = chipButton(id, ImVec2(bx, rp.y + 8 * S), ImVec2(textSize(uiFonts().label, lab).x + 18 * S, 24 * S), lab, false, kMuted, tip);
            bx += textSize(uiFonts().label, lab).x + 24 * S;
            return r;
        };
        if (smallBtn("up", "Subir", "Subir este trecho") && i > 0) action = 1, actionAt = i;
        if (smallBtn("dn", "Descer", "Descer este trecho") && i + 1 < int(med_.segments.size())) action = 2, actionAt = i;
        if (smallBtn("dup", "Duplicar", "Duplicar este trecho")) action = 3, actionAt = i;
        if (smallBtn("ins", "+ Compassos", "Inserir compassos vazios antes deste trecho")) insertRest = i;
        if (smallBtn("ren", "Nome", "Renomear este trecho")) {
            medRename_ = i;
            std::snprintf(medRenameBuf_, sizeof medRenameBuf_, "%s", sg.label.empty() ? sname.c_str() : sg.label.c_str());
        }
        if (smallBtn("del", "\xC3\x97", "Excluir este trecho")) action = 4, actionAt = i;
        if (smallBtn("play", "Tocar", "Tocar o medley a partir daqui")) {
            medSel_ = i;
            previewMedley(i);
        }
        // junção com a música anterior: corte ou crossfade, e pausa/contagem
        if (other) {
            ImGui::SetCursorScreenPos(rp + ImVec2(16 * S, 80 * S));
            int js = sg.join == 0 ? 0 : sg.xfadeBars;
            ImGui::PushFont(F(uiFonts().label));
            ImGui::TextColored(kMuted, "Entrada:");
            ImGui::PopFont();
            ImGui::SameLine(0, 8 * S);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6 * S);
            if (dropdown("join", 220 * S, joinNames, &js, "Como este trecho entra depois da música anterior", 28 * S)) {
                medPush();
                sg.join = js == 0 ? 0 : 1;
                sg.xfadeBars = std::max(1, js);
                if (sg.join == 1) sg.gapBars = 0;
            }
            ImGui::SameLine(0, 16 * S);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 6 * S);
            ImGui::PushFont(F(uiFonts().label));
            ImGui::TextColored(kMuted, "Antes da próxima:");
            ImGui::PopFont();
            ImGui::SameLine(0, 8 * S);
            float gx = ImGui::GetCursorScreenPos().x;
            const float gy0 = rp.y + 80 * S;
            ImGui::PushID("gap");
            static const int gapVals[] = {0, -1, 1, 2};
            static const char* gapLabs[] = {"0", "\xC2\xBD", "1", "2"};
            for (int gvi = 0; gvi < 4; ++gvi) {
                ImGui::PushID(gvi);
                const bool on = sg.gapBars == gapVals[gvi];
                if (chipButton("g", ImVec2(gx, gy0), ImVec2(34 * S, 24 * S), gapLabs[gvi], on, kAccent,
                               gvi == 1 ? "Meio compasso: os tempos finais (3, 4 num 4/4) com click; a seção entra no tempo 1"
                                        : "Compassos com click antes da seção que entra (a banda fica em silêncio)") &&
                    !on) {
                    medPush();
                    sg.gapBars = gapVals[gvi];
                    if (sg.gapBars != 0) sg.join = 0;
                }
                gx += 40 * S;
                ImGui::PopID();
            }
            text(dl, uiFonts().label, ImVec2(gx + 4 * S, gy0 + 4 * S), kMuted, "compassos");
            ImGui::PopID();
        }
        ImGui::SetCursorScreenPos(rp + ImVec2(0, rowH));
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::PopID();
    }
    {  // compassos vazios no fim (ou num medley vazio)
        if (chipButton("insend", ImGui::GetCursorScreenPos(), ImVec2(150 * S, 26 * S), "+ Compassos vazios", false, kMuted,
                       "Inserir compassos vazios no fim (para pôr em outro lugar, use \"+ Compassos\" no trecho)"))
            insertRest = int(med_.segments.size());
        ImGui::Dummy(ImVec2(0, 30 * S));
    }
    if (insertRest >= 0) {
        medPush();
        palco::MedleySegment r;
        r.rest = true;
        r.restBars = 1;
        r.restRef = insertRest < int(med_.segments.size()) ? 0 : 1;
        med_.segments.insert(med_.segments.begin() + std::clamp(insertRest, 0, int(med_.segments.size())), r);
        medSel_ = insertRest;
    }
    {  // soltar depois do último
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("dropend", ImVec2(ImGui::GetContentRegionAvail().x, 40 * S));
        acceptDrop(int(med_.segments.size()));
        if (!med_.segments.empty()) dashedRect(dl, p0, p0 + ImVec2(ImGui::GetItemRectSize().x, 36 * S), 8 * S, col(kDash), 1.2f * S);
    }
    if (action && actionAt >= 0) {
        medPush();
        auto& v = med_.segments;
        if (action == 1) std::swap(v[size_t(actionAt)], v[size_t(actionAt - 1)]), medSel_ = actionAt - 1;
        else if (action == 2) std::swap(v[size_t(actionAt)], v[size_t(actionAt + 1)]), medSel_ = actionAt + 1;
        else if (action == 3) v.insert(v.begin() + actionAt + 1, v[size_t(actionAt)]), medSel_ = actionAt + 1;
        else if (action == 4) {
            v.erase(v.begin() + actionAt);
            medSel_ = std::min(medSel_, int(v.size()) - 1);
        }
    }
    // renomear trecho
    if (medRename_ >= 0 && !ImGui::IsPopupOpen("##medren")) ImGui::OpenPopup("##medren");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, kField);
    if (beginModal("##medren", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) {
        ImGui::TextUnformatted("Nome deste trecho no medley");
        const bool enter = textField("##medrencampo", "Nome", medRenameBuf_, sizeof medRenameBuf_, 320 * S, ImGuiInputTextFlags_EnterReturnsTrue);
        if (button("OK", BtnPrimary, ImVec2(110 * S, 34 * S)) || enter) {
            if (medRename_ >= 0 && medRename_ < int(med_.segments.size())) {
                medPush();
                med_.segments[size_t(medRename_)].label = medRenameBuf_;
            }
            medRename_ = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine(0, 8 * S);
        if (button("Cancelar", BtnSecondary, ImVec2(110 * S, 34 * S))) {
            medRename_ = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::EndChild();
}
