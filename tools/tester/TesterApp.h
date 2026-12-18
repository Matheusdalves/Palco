#pragma once
// Programa de teste com janela: monta a setlist com pastas de VS, toca,
// escolhe placa de som e saídas, e testa o MIDI. Não é a interface final.
#include <atomic>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct ImDrawList;
struct ImVec2;
#include "miniaudio.h"
#include "palco/AsioHost.h"
#include "palco/DeviceLink.h"
#include "palco/Engine.h"
#include "palco/InterfaceProfile.h"
#include "palco/Medley.h"
#include "palco/MidiControl.h"
#include "palco/Prefetcher.h"
#include "palco/SongLoader.h"
#include "RemoteServer.h"
#include "Account.h"
#include "Updater.h"

class RtMidiIn;

// Medidor de nível da interface: sobe na hora, desce suave e segura o pico ~1 s.
struct LevelMeter {
    float db = -90;      // nível mostrado (dBFS)
    float peakDb = -90;  // pico segurado
    double peakAt = 0;   // quando o pico foi segurado
    double clipAt = -10; // último instante em que passou de 0 dBFS
    void feed(float peak, double now, float dt);
};

class TesterApp {
public:
    // pickFolder abre o seletor de pasta do sistema e devolve o caminho em UTF-8 ("" se cancelar).
    // settingsPath: onde guardar a setlist entre uma execução e outra.
    TesterApp(std::function<std::string()> pickFolder, std::string settingsPath);
    ~TesterApp();
    void draw();  // chame a cada quadro, dentro de um frame do ImGui

    void onMidi(const unsigned char* data, size_t size);  // chamado pela thread do MIDI
    void renderAudio(float* out, int frames);             // chamado pela thread de áudio
    void renderAudio2(float* out, int frames);            // thread de áudio da 2ª interface
    // Fechar a janela (X, Alt+F4): false = há edição não salva; a pergunta aparece na tela.
    bool requestClose();
    bool closeApproved() const { return closeApproved_; }
    // Fotos das interfaces (Devices): escolher arquivo e carregar como textura do ImGui.
    // Janela de arquivo .setlist (save = exportar; senão importar). Devolve "" se cancelar.
    void setSetlistFileHook(std::function<std::string(bool save, const std::string& defName)> f) { pickSetlistFile_ = std::move(f); }
    void setLogo(void* tex) { logoTex_ = tex; }  // textura da logo (barra lateral); nula = desenho
    void setImageHooks(std::function<std::string()> pickImage, std::function<void*(const std::string&, int&, int&)> loadTexture) {
        pickImage_ = std::move(pickImage);
        loadTexture_ = std::move(loadTexture);
    }

private:
    // Teste de lado (bip numa saída só), gerado no callback de áudio, fora do motor.
    std::atomic<int> testSide_{-1};
    std::atomic<int> testSeq_{0};
    int testSeqSeen_ = 0;    // só a thread de áudio
    int testPos_ = 1 << 30;  // só a thread de áudio
    bool onlyCue_ = false;   // ouvir só click e guia (banda e pad zerados)
    bool exclusive_ = true;          // preferir WASAPI exclusivo (salvo no config)
    bool exclusiveActive_ = false;   // o que de fato abriu
    palco::asio::Host asio_;         // saída ASIO (quando a placa escolhida é um driver ASIO)
    bool asioActive_ = false;        // a principal está aberta pelo ASIO (device_ fica sem uso)
    bool asioResetPending_ = false;  // o driver pediu para reabrir (mudou buffer/taxa no painel dele)
    std::map<std::string, unsigned> asioChannels_;  // saídas de cada driver ASIO já aberto (para a lista)
    double periodNs_ = 1e7;          // período do buffer (escrito antes de iniciar a placa)
    int64_t lastCbNs_ = 0;           // só a thread de áudio
    std::atomic<int> lateCallbacks_{0};
    std::atomic<int64_t> maxGapNs_{0};
    std::atomic<int> cbFrames_{0};
    std::atomic<int64_t> totalFrames_{0};
    int64_t watchFrames_ = -1;
    double watchAt_ = 0;
    bool exclusiveStalled_ = false;  // o exclusivo travou: nesta execução usa o compartilhado
    bool monoWindows_ = false;
    double monoCheckedAt_ = -10;
    void checkWindowsMono();
    struct Entry {
        std::string source;  // pasta ou .palco; "demo" para música sintetizada
        double demoBpm = 90;
        int demoKey = 0;
        std::unique_ptr<palco::Song> master;
        palco::ImportReport report;
        palco::Transition transition;
        std::vector<float> stemDb;
        std::vector<bool> stemMute;
        std::vector<bool> stemSolo;
        std::vector<float> overview;  // forma de onda resumida (0..1), calculada ao carregar
        double slot = 0;              // posição na setlist (ordem estável enquanto outras ainda carregam)
        bool temp = false;            // aberta da Biblioteca só para ouvir/editar (fora da setlist, não vai para o config)
        // Música só de click (sem arquivos): fica no config. source = "click|compasso|compassos|contagem|nome",
        // BPM em demoBpm e tom do pad em demoKey (-1 = sem tom).
        bool isClick = false;
        std::string clickName;
        int clickMeter = 2, clickBars = 0;  // compasso 0 2/4 .. 3 6/8; compassos 0 = sem fim
        bool clickCount = true;
        bool isMedley = false;        // medley (Edit VS): não grava nada em .palco
    };
    // hwId: identificação do aparelho no Windows (ex.: "…usb#vid_0d8c&pid_0102…"), usada pelos perfis.
    struct Device {
        std::string name; ma_device_id id; unsigned maxChannels; bool isDefault; std::string hwId; std::string key;
        bool asio = false;      // driver ASIO (Windows): aberto pelo AsioHost, não pelo miniaudio
        std::string clsid;      // do driver ASIO
    };
    struct Route { int mode = 0; int a = 0; int b = 1; };  // mode: 0 estéreo, 1 mono, 2 desligado

    void refreshDevices();
    void openAudio();
    void closeAudio();
    void pushSetlist();
    void applyRoutes();
    void defaultRoutes();
    std::string channelWarning() const;
    void applyStemState(int songIndex);
    void applyStemMutes(int songIndex);  // mudo + solo -> mudo efetivo no motor
    void applyBusGains();                // barramentos x master
    bool addSource(const std::string& source, double bpm, int key, palco::Transition t, std::string& err);
    static std::unique_ptr<Entry> makeEntry(const std::string& source, double bpm, int key, palco::Transition t, std::string& err);
    enum LoadFlags { LoadTemp = 1, LoadWritePalco = 2, LoadGoTo = 4, LoadLowPrio = 8 };
    void startLoad(const std::string& source, double bpm, int key, palco::Transition t, int flags = 0, int insertAt = -1, double slot = -1);
    double nextSlot_ = 0;
    bool pushPending_ = false;
    bool curSlotKnown_ = false;
    double curSlot_ = 0;  // músicas novas prontas enquanto tocava: entram no motor ao parar
    void pushKeepingCurrent();
    void collectLoads();
    void setSections(Entry& e, const std::vector<palco::Section>& secs);
    bool saveSections(Entry& e, std::string& err);
    void drawShiftPanel(Entry& e, int si);
    void shiftSectionStart(Entry& e, int i, bool all, int d);
    bool saveTranspose(Entry& e, std::string& err);
    // Troca linhas do .palco (com cópia .antes-fix11): andamento ("tempo_pct") e mix ("mix").
    bool rewritePalcoLines(Entry& e, const std::vector<std::string>& prefixes, const std::vector<std::string>& lines, std::string& err);
    bool saveMix(Entry& e, bool reset, std::string& err);
    bool savePadKey(Entry& e, std::string& err);  // "pad_key" no .palco (com backup .palco.antes-v30)
    bool padHold_ = false;      // segurando o bloco PAD (abre a escolha do tom)
    // CLICK livre (metrônomo): andamento, compasso (0 2/4, 1 3/4, 2 4/4, 3 6/8) e acento, salvos no config
    double freeBpm_ = 120;
    int freeMeter_ = 2;
    bool freeAccent_ = true;
    bool clickHold_ = false, openClickPop_ = false;
    float clickAt_[4] = {};        // retângulo do bloco CLICK (onde a caixa abre)
    double clickWarnAt_ = -10;     // "Pare a música para usar o click livre"
    std::vector<double> taps_;     // Tap tempo
    char bpmBuf_[16] = {};
    void applyFreeClick(bool on);
    void drawClickPopup();
    // Contagem falada ("1, 2, 3, 4") nos tempos da contagem, junto com o click; config
    // "contagem_falada <0|1> <dB>". Vozes em <dados>/contagem (1.wav..12.wav): gravadas com a voz
    // do computador na 1ª vez (em outra thread) ou trocadas pela pessoa.
    bool countOn_ = false;
    float countDb_ = 0;
    std::shared_ptr<palco::CountVoice> countVoice_;  // reenviada ao motor quando a placa reabre
    std::string countVoiceName_, countErr_;
    struct CountGen {
        std::atomic<int> state{1};  // 1 gravando, 2 pronta, 3 falhou
        std::string name, err;
    };
    std::shared_ptr<CountGen> countGen_;
    bool countTried_ = false, countBoot_ = false;
    std::string countDir() const;
    void reloadCountVoice();
    void wantCountVoice();  // lê a pasta; sem vozes nela, grava com a voz do computador (uma vez por execução)
    void pollCountVoice();
    void applySpokenCount();
    bool openPadKey_ = false;   // abrir o popup de tom do pad neste quadro
    float padKeyAtX_ = 0, padKeyAtY_ = 0;  // onde o popup abre (embaixo do bloco PAD)
    bool groupCollapsed_[8] = {};  // grupos do mixer recolhidos (Ao vivo)
    float stripCourse_ = 0;        // curso do fader das faixas, em px (medido no último quadro)
    int stripsVisible_ = 0;        // faixas que cabem sem rolar (último quadro)
    std::string footerStatus_;     // "Fones (…) · modo exclusivo · 48 kHz · buffer 10 ms"
    std::string audioNote_;        // aviso do modo exclusivo (quando caiu para o compartilhado)
    // Captura de tela (PALCO_CAPTURA="música|seção|seção do pulo"): toca em silêncio e agenda o pulo.
    std::string captureSpec_;
    int captureStage_ = 0;
    double captureAt_ = 0;
    std::atomic<bool> silentOut_{false};
    void runCapture();
    // Arranjos: editor (no lugar do mixer), itens em edição, desfazer/refazer.
    bool editArr_ = false;
    int editSong_ = -1;
    std::string editName_;  // arranjo em edição ("" = Original, somente leitura)
    std::vector<palco::ArrangementItem> editItems_;
    std::vector<std::vector<palco::ArrangementItem>> undo_, redo_;
    bool editDirty_ = false;
    int editSel_ = -1;
    int dragItem_ = -1;
    bool viewOriginal_ = false;  // Ao vivo: ver o áudio original em vez do arranjo ativo
    char arrNameBuf_[96] = {};
    bool capAddSec_ = false;     // captura: abrir o popup "+ Seção"
    std::string unsavedNew_;     // cópia do Original criada agora e ainda não salva
    // Proteção contra perda: pergunta ao fechar/trocar de música e rascunho automático ao lado do .palco.
    std::string testAnswer_;     // PALCO_TESTE_RESPOSTA
    double testAnswerAt_ = -1;
    double testSwitchAt_ = -1;   // PALCO_TESTE_TROCA
    char takeTestAnswer();
    std::string testEdit_;       // PALCO_TESTE_EDICAO (teste da proteção)
    std::string crashNotice_;    // pasta do relatório, se a última execução fechou sozinha
    int askUnsaved_ = 0;         // 1 fechar o programa, 2 trocou de música, 3 fechar o editor
    bool closeApproved_ = false;
    bool saveFailed_ = false;
    double songMismatchAt_ = -1; // desde quando a música atual não é a do editor
    std::string draftPath_, lastDraft_;
    std::vector<std::string> recoverQueue_;  // músicas (source) com rascunho para recuperar
    std::string palcoPathFor(const Entry& e) const;
    std::string flagPath() const;
    void checkDraft(const Entry& e);
    void syncDraft();
    void drawGuards();
    bool saveEdit(Entry& e);
    void discardEdit(Entry& e);
    void requestCloseEditor(Entry& e);
    bool editingThis(const Entry& e) const;
    std::vector<int> timelineOrder(const Entry& e) const;
    void drawArrangedLane(Entry& e, const std::vector<int>& order);
    bool saveArrangements(Entry& e, std::string& err);
    void openArrangementEditor(Entry& e);
    void loadEditItems(const Entry& e);
    void beginEdit(Entry& e);
    void closeArrangementEditor(Entry& e);
    void drawArrangementEditor(Entry& e);
    int pendingSec_ = -1, pendingSong_ = -1;  // pulo de seção agendado (pisca até acontecer)
    double pendingAt_ = 0;
    int secMenu_ = -1;     // seção do menu/renomear
    char secName_[128] = {};
    // Acertar a grade (BPM, compasso, início) de uma música importada
    std::string gridSrc_;
    double gridBpm_ = 0, gridOffset_ = 0;
    int gridBeats_ = 4;
    void applyGrid(Entry& e, double bpm, int beats, double offsetSec);
    bool openRename_ = false;
    int dragBorder_ = -1;  // borda sendo arrastada
    bool sectionsDirty_ = false;
    bool speechModel_ = false;  // modelo de voz encontrado ao lado do programa
    void saveSettings();
    void loadSettings();
    void refreshMidiPorts();
    void connectMidi(int port);
    void disconnectMidi();

    // Interface: barra de cima fixa + uma tela por vez (Ao vivo, Setlist, Saídas, MIDI, Ajuda).
    void drawRail();
    void drawHeader();
    void drawFooter();
    // Aviso de atualização (GitHub Releases): consulta ao abrir, chip no rodapé, popup com "Atualizar agora".
    struct UpdShared {
        std::mutex m;
        updater::Info info;
        int phase = 0;          // 0 nada, 1 consultando, 2 resultado pronto, 3 baixando, 4 instalador aberto, 5 erro
        bool manual = false;    // consulta pedida pelo botão (mostra "já está na mais nova")
        double progress = 0;
        std::string error;
        std::atomic<bool> cancel{false};
    };
    std::shared_ptr<UpdShared> upd_ = std::make_shared<UpdShared>();
    bool openUpdate_ = false;
    void startUpdateCheck(bool manual);
    void startUpdateDownload();
    void drawUpdate();
    bool updateAvailable() const;
    // v38: modo Palco (tela Ao vivo grande, para ler de longe) x Completo (Preparar) e Aparência
    void drawSongBlocks(ImDrawList* dl, float rx, float by, float bw, float bh, float bgap);
    void drawStage();
    void drawStageSetlist(float h);
    void drawStageNow(Entry* e, ImVec2 a, ImVec2 b);
    void drawStageClock(Entry* e, ImVec2 a, ImVec2 b);
    void drawStageSections(Entry& e, ImVec2 a, ImVec2 b);
    void drawStageFooter(ImVec2 a, ImVec2 b);
    void drawAppearance();
    void drawAccount();                 // tela de entrar (bloqueia o app sem licença)
    void drawAccountPanel(float width);  // conta e computadores (também na aba Ajuda)
    void setLiveLayout(int l);
    void selectSong(int i);   // um clique numa música (tocando outra: fica pronta até o Play)
    void togglePlay();        // Play/Parar; com uma música pronta, troca com fade
    void playTooltip();
    // Música em foco (a da tela): a que toca, ou a aberta com um clique enquanto outra toca.
    int viewSong() const;
    bool viewLive() const;      // a da tela é a que está no motor
    bool viewPlaying() const;   // a da tela está tocando
    int64_t viewPos() const;
    int viewSection() const;
    int viewPending() const;
    int viewItem() const;
    int viewPendingItem() const;
    bool viewLoop() const;
    void viewSeek(int64_t frame);
    void viewSeekItem(int item, int64_t frame);
    void viewJump(int index, palco::Quantize q);
    void viewTranspose(int semitones);
    void livePill(const char* id, ImVec2 a, ImVec2 size);
    static constexpr double kSwitchFadeSeconds = 2.0;
    int liveLayout_ = 0;            // 0 Palco (padrão), 1 Completo (Preparar); salvo no config
    bool openAppearance_ = false;
    bool themeSaved_ = false;       // o config já tem um tema escolhido
    Account account_;                        // conta e licença deste computador (Account.h)
    std::atomic<bool> locked_{false};        // sem licença: nada de tocar (MIDI e celular também)
    char accEmail_[200] = {};
    char accCode_[16] = {};
    bool firstLook_ = false;        // primeira abertura: "Escolha o seu visual"
    bool appearanceShown_ = false;
    int stageScrollSong_ = -2;      // faixa da setlist: rola até a música atual quando ela muda
    float stageSetAt_[4] = {0, 0, 0, 0};  // onde fica a faixa da setlist (x0, y0, x1)
    bool stageMode() const { return view_ == 0 && liveLayout_ == 0; }
    void drawLive();
    void drawSongStrip();
    void drawTimeline(Entry& e);
    void drawMixer(Entry& e);
    void drawSetlistView();
    void drawSetlistList();
    void drawSongDetails();
    void drawOutputs();
    void drawMidi();
    void drawHelp();

    // Música só de click: criar/editar (caixa), menu (editar/duplicar/excluir), confirmação e linha de compassos.
    int cpEdit_ = -1;               // -1 = criando; senão índice em songs_
    bool openClickProj_ = false;
    float cpAt_[4] = {};
    char cpName_[64] = {}, cpBpmBuf_[16] = {};
    double cpBpm_ = 72;
    int cpMeter_ = 2, cpBars_ = 16, cpKey_ = -1;
    bool cpEndless_ = true, cpCount_ = true;
    int clickMenuIdx_ = -1, clickDeleteIdx_ = -1;
    bool openClickMenu_ = false;
    bool openCpAtStart_ = false;    // PALCO_ABRIR=soclick (capturas)
    int clickRebuildIdx_ = -1;      // mudanças feitas tocando: aplica quando parar
    static std::string clickSource(const std::string& name, int meter, int bars, bool count);
    void requestClickProject(int editIdx, float ax, float ay, float bx, float by);
    void drawClickProjectUi();
    void applyClickProject();
    void rebuildClickEntry(int idx);
    void removeSong(int idx);
    void drawClickTimeline(Entry& e);

    // Biblioteca de VS: uma pasta com um VS por subpasta (só leitura na varredura).
    std::string libraryDir_;          // escolhida pelo usuário (config "library"); "" = Documentos\Palco\VS
    bool libraryOverride_ = false;    // PALCO_BIBLIOTECA (testes): não grava no config
    std::string libraryConfig_;       // o que está no config (mantido mesmo com PALCO_BIBLIOTECA)
    static std::string defaultLibraryDir();
    char libPathBuf_[1024] = {};
    std::vector<palco::VsInfo> lib_;
    bool libLoaded_ = false, libMissing_ = false, libScanning_ = false;
    double libScanAt_ = -100, libCheckAt_ = -100;
    std::future<std::vector<palco::VsInfo>> libScan_;
    char libSearch_[128] = {};
    int libSort_ = 1;  // 1 nome, 2 artista, 3 tom, 4 BPM, 5 compasso, 6 duração, 7 stems, 8 estado
    bool libDesc_ = false, libOnlyNew_ = false;
    std::string libSel_;              // pasta selecionada na lista
    std::deque<std::string> prepQueue_;  // "Preparar": um VS por vez, em segundo plano
    std::string prepNow_;
    double prepAt_ = 0;
    std::future<std::string> prepJob_;
    bool prepActive_ = false;
    std::string libMessage_;
    std::string testLibAdd_;          // PALCO_TESTE_BIB (teste: adicionar da biblioteca)
    bool openPickerAtStart_ = false;  // PALCO_ABRIR=seletor (capturas)
    // Músicas da setlist que não estão disponíveis (biblioteca/SSD desconectado): voltam sozinhas.
    struct Missing { int pos; std::string stored; palco::Transition t; double demoBpm; int demoKey; };
    std::vector<Missing> missing_;
    double missingCheckAt_ = 0;
    std::string libraryRoot() const;
    void setLibraryDir(const std::string& p);
    void pollLibrary();
    void startPrepare(const std::string& folder);
    void drawLibrary();
    bool drawVsList(bool picker);  // true = adicionou algo (o seletor fecha)
    void drawLibraryPicker(float ax, float ay, float bx, float by);
    void addVs(const palco::VsInfo& v, bool temp);
    int entryFor(const std::string& folder) const;
    std::string vsState(const palco::VsInfo& v) const;

    std::function<std::string()> pickFolder_;
    // janela de escolher pasta numa thread própria (a interface e o áudio não travam)
    std::thread pickThread_;
    std::atomic<unsigned long> pickThreadId_{0};
    std::mutex pickMutex_;
    std::string pickResult_;
    bool pickDone_ = false, picking_ = false;
    int pickPurpose_ = 0;
    void startPick(int purpose);
    void pollPick();
    void drawPickVeil();
    std::string settingsPath_;

    // Pad: knobs (salvos no config) e preset escolhido (-1 = ajuste próprio)
    float padVals_[palco::kPadParamCount] = {0.45f, 0.45f, 0.35f, 0.6f, 0.5f, 0.2f, 0.35f, 2.5f, 0.0f};
    int padPreset_ = -1;
    void drawPad();

    // Áudio
    ma_context ctx_{};
    bool ctxOk_ = false;
    std::vector<Device> devices_;
    int deviceIdx_ = -1;
    int outputs_ = 2;
    int cbOutputs_ = 2;              // saídas do motor aberto (lido pela thread de áudio; só muda com a placa fechada)
    int devChannels_ = 0;            // canais que a placa realmente abriu (pode ser diferente de outputs_)
    std::vector<float> devScratch_;  // saídas do Palco antes de passar para os canais da placa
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
    std::atomic<int> cue_{-1};             // música escolhida com um clique enquanto outra toca (-1 nenhuma)
    std::atomic<bool> midiCuePlay_{false};
    int64_t focusPos_ = 0;  // música aberta: de onde ela começa no Play
    int focusItem_ = -1;    // e o item do arranjo (-1 = pelo ponto)  // Play do pedal com música pronta: a interface troca
    int lastSong_ = -1;
    std::string message_;
    char pathBuf_[1024] = {};
    struct LoadJob {
        std::string source;
        int flags = 0;      // LoadFlags
        int insertAt = -1;  // posição na setlist (-1 = no fim)
        double slot = 0;    // onde entra na setlist (comparado com Entry::slot)
        palco::Transition t;
        double bpm = 90;
        int key = 0;
        std::future<std::pair<std::unique_ptr<Entry>, std::string>> result;
    };
    std::deque<LoadJob> loads_;  // carregamentos em segundo plano, na ordem da setlist

    // Controles
    int view_ = 0;  // 0 Ao vivo, 1 Setlist, 2 Saídas, 3 MIDI, 4 Ajuda
    int quantize_ = 3;  // padrão: pula no fim da seção atual (salvo no config)
    float busDb_[palco::kNumBuses] = {0, 0, 0, -6};
    float masterDb_ = 0;
    std::vector<LevelMeter> stemMeters_, stemMetersR_;  // esquerdo / direito
    LevelMeter busMeters_[palco::kNumBuses], busMetersR_[palco::kNumBuses];
    LevelMeter masterMeter_, masterMeterR_;
    void updateMeters();
    Route routes_[palco::kNumBuses];
    // Roteamento escolhido na tela Saídas, salvo no config por nome do grupo
    // (vale para todas as músicas); só é usado com o mesmo número de saídas.
    bool routesSaved_ = false;
    int savedRoutesOutputs_ = 0;
    Route savedRoutes_[palco::kNumBuses];
    bool savedHas_[palco::kNumBuses] = {};

    // Setlists salvas (Documentos\Palco\Setlists\*.setlist): a aberta tem nome e é salva sozinha.
    std::string setlistName_;
    struct SavedSetlist { std::string name, date, path; int songs = 0; };
    std::vector<SavedSetlist> savedSetlists_;
    bool setlistsScanned_ = false, slDeleteAsk_ = false;
    int slNameMode_ = 0;  // 1 nova, 2 renomear, 3 duplicar/salvar como
    char slNameBuf_[128] = {};
    std::function<std::string(bool, const std::string&)> pickSetlistFile_;
    std::vector<std::string> setlistLines() const;
    bool parseSongLine(const std::string& line, int pos, Missing& m);
    void loadSongLines(const std::vector<Missing>& lines);
    std::string setlistsDir() const;
    std::string setlistPath(const std::string& name) const;
    bool writeSetlistFile(const std::string& path, const std::string& name);
    void refreshSetlists();
    bool openSetlistFile(const std::string& path, const std::string& name);
    void drawSetlistFiles();
    // Edit VS: medleys (<biblioteca>\Medleys\*.medley)
    struct MedleyInfo { std::string name, path; int segments = 0; };
    std::vector<MedleyInfo> listMedleys() const;
    std::string medleysDir() const;
    bool medOpen_ = false, medDirty_ = false;
    palco::Medley med_;                  // em edição (fontes com o caminho real da pasta)
    std::string medPath_;                // arquivo (vazio = novo)
    std::vector<std::vector<palco::MedleySegment>> medUndo_, medRedo_;
    std::map<std::string, std::shared_ptr<palco::Song>> medSongs_;  // VS abertos para o editor
    std::string medExpanded_;
    char medSearch_[96] = {}, medName_[96] = {}, medRenameBuf_[96] = {};
    int medSel_ = -1, medDeleteAsk_ = -1, medRename_ = -1;
    std::vector<MedleyInfo> medList_;
    double medListAt_ = -10;
    const palco::Song* medSong(const std::string& folder);
    std::string medTitleOf(const std::string& folder) const;
    void medPush();
    bool medRefOf(int i, const palco::Song*& so, int& pct);
    double medSegSeconds(int i);
    bool saveMedley();
    void previewMedley(int fromSeg);
    void drawEditVs();

    // Aprender: ações ligadas a teclas e a mensagens MIDI ("aprender <ação> <gatilho>" no config).
    std::vector<std::string> learnMap_;
    int learnAction_ = -1;               // ação esperando o gatilho (-1 = nenhuma)
    std::string learnCaptured_;          // gatilho capturado (MIDI: thread do MIDI, protegido por midiMutex_)
    std::vector<std::string> midiTriggers_;  // MIDI recebido, para os vínculos aprendidos (midiMutex_)
    std::set<std::string> learnedMidi_;  // gatilhos MIDI aprendidos (midiMutex_)
    void syncLearnedMidi();
    void runLearned(const std::string& action);

    // Controle pelo celular (aba MIDI): página na rede local para Play, seções, setlist e fade.
    // Config: "celular <0|1>", "celular_porta <n>", "celular_codigo <4 dígitos>".
    RemoteServer remote_;
    bool remoteOn_ = false;
    int remotePort_ = 8080;
    std::string remoteCode_;
    std::string remoteErr_;
    double remoteStateAt_ = -10;
    std::vector<std::string> remoteAddrs_;
    double remoteAddrsAt_ = -10;
    int remoteAddrSel_ = 0;
    std::string remoteQrText_;       // texto do QR em cache
    std::vector<unsigned char> remoteQr_;  // módulos (1 = escuro), remoteQrSize_ x remoteQrSize_
    int remoteQrSize_ = 0;
    void startRemote();
    void pollRemote();
    void runRemote(const std::string& action, int arg);
    std::string remoteState() const;
    void drawRemote();
    void pollLearned();
    bool keyIsLearned(int key) const;
    void drawLearn();

    // Perfis de interface (pasta "perfis" ao lado do config): portas físicas e rotas por interface.
    std::vector<palco::InterfaceProfile> profiles_;
    std::vector<std::string> profileFiles_;
    int activeProfile_ = -1;          // perfil da placa aberta (-1 = nenhum)
    std::string openKey_;             // chave do aparelho aberto
    std::string openName_;
    bool deviceLost_ = false;         // a placa aberta foi desconectada (o Palco não troca sozinho)
    double devPollAt_ = 0;
    std::vector<std::string> devPollKeys_;
    std::string pendingOpenKey_;      // interface com perfil conectada tocando: abre quando parar
    std::string profilesDir() const;
    void reloadProfiles();
    int profileForDevice(int idx) const;
    int openDeviceIndex() const;      // índice em devices_ da placa usada (a escolhida ou a padrão)
    void pollDevices(bool force = false);
    void openProfileDevice(int idx);  // seleciona a placa, aplica o perfil e abre
    void saveProfileRoutes();
    // Assistente "Para onde vai cada parte?" (rotas de um perfil novo)
    bool routeWizard_ = false, openRouteWizard_ = false;
    int wizSel_[4] = {};              // Banda, Click, Guia, Pad: índice em portChoices (+1; 0 = desligado)
    void startRouteWizard();
    void drawRouteWizard();
    // Assistente "Criar perfil desta interface": um bip por canal e a pergunta da porta/lado.
    bool mkProf_ = false, openMkProf_ = false;
    int mkStep_ = 0;                  // 0 aviso; 1..canais = canal (mkStep_-1); canais+1 = nome e salvar
    int mkChannels_ = 2, mkPorts_ = 4;
    std::vector<int> mkPort_, mkSide_;  // por canal: porta (0 = não saiu) e lado (1 Esq, 2 Dir, 3 os dois)
    char mkName_[96] = {};
    std::string mkError_;
    void startMakeProfile();
    void drawMakeProfile();
    void beep(int channel);
    // Tela Devices: sub-abas (0 Interfaces, 1 Endereçamento, 2 Teste), cartões e fotos.
    int devTab_ = 0;
    bool devAdvanced_ = false;
    int cardMenu_ = -1;               // perfil do menu "⋯" aberto
    int cardMenuDev_ = -1, cardMenuRole_ = 0;  // aparelho e papel (1 principal, 2 secundária) do cartão do menu
    int removeAsk_ = -1;              // perfil a remover (confirmação)
    int imageFor_ = -1;               // perfil que vai receber a foto escolhida
    std::function<std::string()> pickImage_;
    std::function<void*(const std::string&, int&, int&)> loadTexture_;
    void* logoTex_ = nullptr;
    struct Tex { void* id = nullptr; int w = 0, h = 0; };
    std::map<std::string, Tex> textures_;
    const Tex* textureFor(const palco::InterfaceProfile& p);
    void drawDevicesBanner();
    void drawInterfaces();
    void drawRouting();
    void drawTests();
    // Catálogo de interfaces e mesas (perfis\catalogo.txt) e a caixa "Saídas da …" (por saída física).
    std::vector<palco::CatalogEntry> catalog_;
    bool catOpen_ = false, catOther_ = false;
    char catSearch_[64] = {};
    void reloadCatalog();
    void drawCatalog();
    void chooseCatalog(int ci);
    int boxProf_ = -1;
    bool openBox_ = false, boxAskLeak_ = false;
    std::vector<uint32_t> boxAssign_;
    std::vector<bool> boxUsed_;
    void openOutputsBox(int pi);
    void drawOutputsBox();
    // Duas interfaces: principal (dá o relógio) + secundária pela ponte (DeviceLink).
    std::string dev2Key_, dev2Name_;  // secundária escolhida (config "device2")
    int dev2SavedCh_ = 2;             // canais dela (para manter as saídas mesmo desconectada)
    int ch1_ = 0, ch2_ = 0;           // canais de cada uma no motor (principal primeiro; ch2_ = 0: só uma)
    ma_device device2_{};
    bool device2Open_ = false, dev2Lost_ = false, dev2Exclusive_ = false;
    int dev2Channels_ = 0, period2_ = 0, periods2_ = 1;
    std::atomic<int> maxPull2_{0}, maxPush1_{0};
    int seenPush1_ = 0;  // maior bloco que a 2ª placa já pediu (thread dela)
    palco::DeviceLink link_;
    std::atomic<bool> linkOn_{false};
    std::atomic<int> linkBusy_{0};
    std::vector<float> dev2Scratch_;  // ponte -> canais da 2ª placa (só a thread dela)
    std::vector<float> primDelay_, primTmp_;  // linha de atraso da principal (alinhamento)
    int primDelayCap_ = 0;
    int64_t primDelayW_ = 0;          // só a thread da principal
    std::atomic<int> primDelayFrames_{0};
    float adj1Ms_ = 0, adj2Ms_ = 0;   // ajuste fino por interface (±20 ms)
    double bridgeMs_ = 0, delay1Ms_ = 0, estOffsetMs_ = 0;
    int activeProfile2_ = -1;
    palco::InterfaceProfile combo_;   // portas das duas, com o nome de cada uma
    std::string name1_, name2_;
    bool savedRoutesDual_ = false;    // as rotas salvas no config são das duas interfaces
    std::set<std::string> askedKeys_; // "Não, seguir com a …": não pergunta de novo até desconectar
    std::string askKey_;              // interface conectada esperando a pergunta
    bool newDevBadge_ = false;
    bool exclNoticeOff_ = false;      // aviso "o som do Windows está mudo" dispensado (config)
    std::string logPonte_;            // PALCO_LOG_PONTE: registra o nível do FIFO e a razão a cada 1 s
    double logPonteAt_ = 0;
    bool dual() const { return ch2_ > 0; }
    int secondaryIndex() const;
    void openSecondary();
    void closeSecondary();
    void updateAlignment();
    void rebuildCombo();
    void useAsSecondary(int devIdx);
    void useAsPrimary(int devIdx);
    void stopSecondary();
    void drawLinkAsk();
    void drawReviewAsk();    // 38.3.1: conferir andamento do click e seções incertas de um VS recém-preparado
    void drawReimportAsk();  // 38.3.1: "Reimportar do zero"
    std::string reimportFolder_;       // pasta do VS a reimportar (pergunta aberta)
    std::string reimportPalco_;
    bool reviewOpen_ = false;
    bool secAllShift_ = true;  // menu da seção: deslocar todas (caixinha) ou só a escolhida
    int shiftSec_ = -1, shiftSecFor_ = -2;  // seção escolhida no painel do começo da seção
    int secShiftBars_ = 1;     // quantos compassos
    std::set<std::string> reviewSkip_;  // "Depois": não pergunta de novo nesta execução
    void addDevice(int idx);
    void removeProfile(int pi);
    void setProfileImage(int pi, const std::string& file);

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
