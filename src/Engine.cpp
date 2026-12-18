#include "palco/Engine.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>

#include "signalsmith-stretch/signalsmith-stretch.h"

namespace palco {

// Um stretcher estéreo (L, R) por destino de música.
struct Engine::Stretcher {
    static constexpr int kChannels = 2;
    signalsmith::stretch::SignalsmithStretch<float> dsp{42};  // semente fixa: mesmo resultado sempre
    std::vector<float> in, out, prime;                          // [canal][quadro]
    float* inPtr[kChannels] = {};
    float* outPtr[kChannels] = {};
    float* primePtr[kChannels] = {};
    int block = 0, latency = 0;
    Stretcher(double sampleRate, int maxBlock) {
        dsp.presetDefault(kChannels, float(sampleRate));
        latency = dsp.inputLatency() + dsp.outputLatency();
        block = maxBlock;
        in.assign(size_t(kChannels) * size_t(maxBlock), 0.0f);
        out.assign(size_t(kChannels) * size_t(maxBlock), 0.0f);
        prime.assign(size_t(kChannels) * size_t(latency), 0.0f);
        for (int c = 0; c < kChannels; ++c) {
            inPtr[c] = in.data() + size_t(c) * size_t(maxBlock);
            outPtr[c] = out.data() + size_t(c) * size_t(maxBlock);
            primePtr[c] = prime.data() + size_t(c) * size_t(latency);
        }
    }
};

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr int64_t kNever = std::numeric_limits<int64_t>::max();
}  // namespace

Engine::Engine(const EngineConfig& config) : config_(config), pad_(config.sampleRate) {
    const PadParams defaults;
    for (int i = 0; i < kPadParamCount; ++i) padParams_[i].store(defaults[i]);
    config_.numOutputs = std::clamp(config_.numOutputs, 1, 64);
    config_.maxBlockSize = std::max(16, config_.maxBlockSize);
    matrix_.assign(size_t(kNumBuses) * 2 * size_t(config_.numOutputs), 0.0f);
    busBuffers_.assign(size_t(kNumBuses) * 2 * size_t(config_.maxBlockSize), 0.0f);
    outPeak_.reset(new std::atomic<float>[size_t(std::max(1, config_.numOutputs))]);
    for (int o = 0; o < std::max(1, config_.numOutputs); ++o) outPeak_[o].store(0.0f);
    scratch_.assign(size_t(config_.numOutputs) * size_t(config_.maxBlockSize), 0.0f);
    scratchPtrs_.resize(size_t(config_.numOutputs));
    for (int o = 0; o < config_.numOutputs; ++o) scratchPtrs_[size_t(o)] = scratch_.data() + size_t(o) * size_t(config_.maxBlockSize);
    for (int b = 0; b < kNumBuses; ++b) busGain_[b] = busGainCurrent_[b] = 1.0f;
    for (int d = 0; d < kMaxDest; ++d) stretch_.push_back(std::make_unique<Stretcher>(config_.sampleRate, config_.maxBlockSize));
    for (auto& c : cueStretch_) c = std::make_unique<Stretcher>(config_.sampleRate, config_.maxBlockSize);  // click e guia (andamento)
    stretchLatency_ = stretch_[0]->latency;  // a mesma em todos (mesma configuração)
    for (int b = 0; b < kNumBuses; ++b) destOf_[b] = -1;
    applyDefaultRouting();
    updateDestinations();
}

Engine::~Engine() {
    Command c;
    while (commands_.pop(c)) {
        if (c.type == CmdType::SetSetlist) delete c.setlist;
        if (c.type == CmdType::SetCountVoice) delete c.voice;
    }
    delete setlist_;
    delete voice_;
    collectGarbage();
}

// Roteamento padrão:
//  4+ saídas: banda e pad em 1/2 (PA), click na 3, guia na 4.
//  2 saídas com splitStereo: click+guia no L, banda+pad em mono no R.
//  2 saídas sem split: tudo em estéreo (ensaio com fone).
//  1 saída: tudo em mono.
void Engine::applyDefaultRouting() {
    std::fill(matrix_.begin(), matrix_.end(), 0.0f);
    const int n = config_.numOutputs;
    auto mono = [&](int b, int out) { route(b, 0, out) = 0.5f; route(b, 1, out) = 0.5f; };
    auto stereo = [&](int b, int l, int r) { route(b, 0, l) = 1.0f; route(b, 1, r) = 1.0f; };
    if (n >= 4) {
        for (int b = 0; b < kNumBuses; ++b)
            if (isMusicBus(b)) stereo(b, 0, 1);  // grupos saem por onde a Banda sai
        stereo(BusPad, 0, 1);
        mono(BusClick, 2);
        mono(BusGuide, 3);
    } else if (n >= 2 && config_.splitStereo) {
        mono(BusClick, 0);
        mono(BusGuide, 0);
        for (int b = 0; b < kNumBuses; ++b)
            if (isMusicBus(b)) mono(b, 1);
        mono(BusPad, 1);
    } else if (n >= 2) {
        for (int b = 0; b < kNumBuses; ++b) stereo(b, 0, 1);
    } else {
        for (int b = 0; b < kNumBuses; ++b) mono(b, 0);
    }
}

// ---------------- Controle ----------------

bool Engine::send(const Command& c) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    return commands_.push(c);
}

bool Engine::setSetlist(std::vector<std::unique_ptr<Song>> songs, std::vector<Transition> transitions) {
    auto list = std::make_unique<Setlist>();
    for (auto& s : songs)
        if (s) {
            s->finalize();
            list->songs.push_back(std::move(s));
        }
    list->transitions = std::move(transitions);
    Command c;
    c.type = CmdType::SetSetlist;
    c.setlist = list.get();
    if (!send(c)) return false;
    list.release();
    return true;
}

bool Engine::setSong(std::unique_ptr<Song> song) {
    if (!song) return false;
    std::vector<std::unique_ptr<Song>> v;
    v.push_back(std::move(song));
    return setSetlist(std::move(v));
}

bool Engine::play() { Command c; c.type = CmdType::Play; return send(c); }
bool Engine::pause() { Command c; c.type = CmdType::Pause; return send(c); }
bool Engine::seek(int64_t frame) { Command c; c.type = CmdType::Seek; c.frame = frame; return send(c); }
bool Engine::goToSong(int i) { Command c; c.type = CmdType::GoToSong; c.a = i; return send(c); }
bool Engine::playSong(int i, double sec) { Command c; c.type = CmdType::PlaySong; c.a = i; c.value = float(std::max(0.0, sec)); return send(c); }
bool Engine::nextSong() { Command c; c.type = CmdType::StepSong; c.a = 1; return send(c); }
bool Engine::previousSong() { Command c; c.type = CmdType::StepSong; c.a = -1; return send(c); }
bool Engine::seekItem(int item, int64_t frame) { Command c; c.type = CmdType::Seek; c.frame = frame; c.b = item; c.c = 1; return send(c); }
bool Engine::jumpToSection(int s, Quantize q) { Command c; c.type = CmdType::Jump; c.a = s; c.quantize = q; return send(c); }
bool Engine::cancelJump() { Command c; c.type = CmdType::Jump; c.a = -1; return send(c); }
bool Engine::setLoopSection(bool e) { Command c; c.type = CmdType::Loop; c.a = e; return send(c); }
bool Engine::setStopAtSectionEnd(bool e) { Command c; c.type = CmdType::StopAtEnd; c.a = e; return send(c); }
bool Engine::setPadEnabled(bool e) { Command c; c.type = CmdType::Pad; c.a = e; return send(c); }
bool Engine::setFreeClick(bool on, double bpm, int beatsPerBar, bool compound, bool accent) {
    Command c;
    c.type = CmdType::FreeClick;
    c.a = on;
    c.b = beatsPerBar;
    c.c = (compound ? 1 : 0) | (accent ? 2 : 0);
    c.value = float(bpm);
    return send(c);
}

bool Engine::setSpokenCount(bool on, float gain) {
    Command c;
    c.type = CmdType::SpokenCount;
    c.a = on;
    c.value = std::clamp(gain, 0.0f, 4.0f);
    return send(c);
}

bool Engine::setCountVoice(const CountVoice& voice) {
    auto v = std::make_unique<CountVoice>(voice);
    Command c;
    c.type = CmdType::SetCountVoice;
    c.voice = v.get();
    if (!send(c)) return false;
    v.release();
    return true;
}

bool Engine::setPadKey(int key) { Command c; c.type = CmdType::PadKey; c.a = key < 0 ? -1 : key % 12; return send(c); }
bool Engine::setSongTempo(double bpm) { Command c; c.type = CmdType::Tempo; c.value = float(bpm); return send(c); }
bool Engine::setTranspose(int st) { Command c; c.type = CmdType::Transpose; c.a = std::clamp(st, -12, 12); return send(c); }
bool Engine::fadeIn(double sec) { Command c; c.type = CmdType::Fade; c.a = 1; c.value = float(std::max(0.0, sec)); return send(c); }
bool Engine::fadeOut(double sec) { Command c; c.type = CmdType::Fade; c.a = -1; c.value = float(std::max(0.0, sec)); return send(c); }
bool Engine::setStemGain(int s, float g) { Command c; c.type = CmdType::StemGain; c.a = s; c.value = g; return send(c); }
bool Engine::setStemMute(int s, bool m) { Command c; c.type = CmdType::StemMute; c.a = s; c.b = m; return send(c); }
bool Engine::setBusGain(int b, float g) { Command c; c.type = CmdType::BusGain; c.a = b; c.value = g; return send(c); }
bool Engine::setRoute(int b, int ch, int out, float g) {
    Command c; c.type = CmdType::Route; c.a = b; c.b = ch; c.c = out; c.value = g; return send(c);
}
bool Engine::clearRoutes(int b) { Command c; c.type = CmdType::ClearRoutes; c.a = b; return send(c); }
bool Engine::routeStereo(int b, int l, int r) {
    return clearRoutes(b) && setRoute(b, 0, l, 1.0f) && setRoute(b, 1, r, 1.0f);
}
bool Engine::routeMono(int b, int out) {
    return clearRoutes(b) && setRoute(b, 0, out, 0.5f) && setRoute(b, 1, out, 0.5f);
}

void Engine::collectGarbage() {
    Setlist* s = nullptr;
    while (retired_.pop(s)) delete s;
    CountVoice* v = nullptr;
    while (retiredVoices_.pop(v)) delete v;
}

// ---------------- Thread de áudio ----------------

void Engine::loadIntoMain(int index, int64_t startPos) {
    main_ = Deck{};
    appliedPitch_ = nullptr;
    main_.song = setlist_->songs[size_t(index)].get();
    main_.index = index;
    main_.pos = startPos;
    main_.active = true;
    loopSection_ = stopAtSectionEnd_ = jumpPending_ = false;
    lastRedirect_ = GuideRedirect{};
    computePreEnd();
    item_ = findItem(startPos);

    // A música nova começa cheia (sem fade). Tom da nova música (e o pad acompanha).
    master_ = 1.0f;
    masterStep_ = 0.0f;
    appliedPitch_ = main_.song->pitchAt(std::max<int64_t>(0, startPos));
    applyTranspose(main_.song->transpose);
    stretchSeek_ = true;
}

// Contagem antes do 1º item do arranjo: o que vem antes da 1ª seção e, se a 1ª seção for a
// "Contagem" e o arranjo não começar por ela, a Contagem inteira (ela sempre toca primeiro).
void Engine::computePreEnd() {
    preEnd_ = 0;
    const Song* s = main_.song;
    if (!s || s->order.empty() || s->sections.empty()) return;
    preEnd_ = s->sectionStart(0);
    std::string n = s->sections[0].name;
    for (char& ch : n) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    if (n.rfind("contagem", 0) == 0 && s->order[0] != 0) preEnd_ = s->sectionEnd(0);
}

int64_t Engine::itemEnd() const {
    const Song* s = main_.song;
    if (item_ < 0 || item_ >= int(s->order.size())) return preEnd_;
    return s->sectionEnd(s->order[size_t(item_)]);
}

int Engine::findItem(int64_t pos) const {
    const Song* s = main_.song;
    if (!s || s->order.empty() || pos <= preEnd_) return -1;  // no começo (ou na contagem): antes do 1º item
    for (int k = 0; k < int(s->order.size()); ++k) {
        const int sec = s->order[size_t(k)];
        if (pos >= s->sectionStart(sec) && pos < s->sectionEnd(sec)) return k;
    }
    return -1;
}

int Engine::padKey() const {
    if (main_.song && main_.song->padKey >= 0) return main_.song->padKey % 12;  // escolhido à mão
    if (main_.song && appliedPitch_ && appliedPitch_->key >= 0) return ((appliedPitch_->key + transpose_) % 12 + 12) % 12;  // medley: tom do trecho
    const int key = main_.song && main_.song->key >= 0 ? main_.song->key : 0;
    return ((key + transpose_) % 12 + 12) % 12;
}

void Engine::applyTranspose(int semitones) {
    const bool was = stretching();
    transpose_ = semitones;
    if (!was && stretching()) stretchSeek_ = true;  // passa a ler adiantado: preparar
    // Andamento mudado: a música é lida mais rápida/devagar e o tom é corrigido aqui (pitchFix).
    // Medley: o trecho atual traz o próprio tom e a correção do andamento dele.
    const double fix = appliedPitch_ ? appliedPitch_->semis : main_.song ? main_.song->pitchFix : 0.0;
    // Limite de tonalidade em ~8 kHz: menos "metálico" nos agudos (sugestão do autor da biblioteca).
    for (auto& st : stretch_) st->dsp.setTransposeSemitones(float(double(semitones) + fix), float(8000.0 / config_.sampleRate));
    const double cueFix = appliedPitch_ ? appliedPitch_->cueFix : fix;
    for (auto& st : cueStretch_) st->dsp.setTransposeSemitones(float(cueFix), float(8000.0 / config_.sampleRate));
    if (main_.song) pad_.setKey(padKey());
}

void Engine::startCrossfade(int index, double seconds) {
    const float frames = float(std::max(1.0, seconds * config_.sampleRate));
    out_ = main_;
    out_.fadeStep = -out_.fade / frames;
    loadIntoMain(index, 0);
    main_.fade = 0.0f;
    main_.fadeStep = 1.0f / frames;
}

// Troca de música com o transporte rodando, respeitando a transição da atual.
void Engine::changeSong(int index, bool keepPlaying) {
    const Transition t = setlist_->transitionAfter(main_.index);
    if (keepPlaying && t.mode == TransitionMode::Crossfade && main_.song) {
        startCrossfade(index, t.crossfadeSeconds);
    } else if (keepPlaying && t.mode == TransitionMode::AutoAdvance) {
        out_.active = false;
        loadIntoMain(index, -std::llround(t.gapSeconds * config_.sampleRate));
    } else {
        out_.active = false;
        loadIntoMain(index, 0);
    }
}

void Engine::applyCommand(const Command& c) {
    const int numSongs = setlist_ ? int(setlist_->songs.size()) : 0;
    Song* song = main_.song;
    switch (c.type) {
        case CmdType::SetSetlist:
            if (setlist_ && !retired_.push(setlist_)) {
                // Fila de descarte cheia: melhor vazar do que liberar memória aqui.
            }
            setlist_ = c.setlist;
            main_ = Deck{};
            out_ = Deck{};
            playing_ = loopSection_ = stopAtSectionEnd_ = jumpPending_ = false;
            if (!setlist_->songs.empty()) loadIntoMain(0, 0);
            break;
        case CmdType::Play: playing_ = song != nullptr; break;
        case CmdType::Pause:  // parar: qualquer parada volta ao início da música
            playing_ = false;
            main_.pos = 0;
            item_ = arranged() ? findItem(0) : -1;
            jumpPending_ = false;
            out_.active = false;  // um crossfade em andamento acaba junto
            lastRedirect_ = GuideRedirect{};
            stretchSeek_ = true;
            break;
        case CmdType::Tempo: {
            if (!song || c.value < 20.0f) break;
            const double oldFpb = song->framesPerBeat();
            song->bpm = double(c.value);
            const double newFpb = song->framesPerBeat();
            // mesma posição em compassos/tempos: só a duração dos tempos muda
            if (main_.pos > song->gridOffset)
                main_.pos = song->gridOffset + int64_t(std::llround(double(main_.pos - song->gridOffset) * newFpb / oldFpb));
            song->finalize();
            break;
        }
        case CmdType::Transpose:
            if (!song) break;
            song->transpose = c.a;
            applyTranspose(c.a);
            break;
        case CmdType::Fade: {
            if (!song) break;
            const float frames = std::max(1.0f, c.value * float(config_.sampleRate));
            // Só a música (banda e pads do VS) entra e sai; click e guia seguem,
            // e o transporte continua andando. Tempo fixo do começo ao fim do fade.
            if (c.a > 0) {
                if (!playing_) {
                    playing_ = true;
                    master_ = 0.0f;
                }
                masterStep_ = 1.0f / frames;
            } else {
                masterStep_ = -1.0f / frames;
            }
            break;
        }
        case CmdType::Seek:
            main_.pos = std::max<int64_t>(0, c.frame);
            // seekItem diz o item; o seek comum procura o primeiro item com essa posição
            item_ = (c.c == 1 && arranged() && c.b >= -1 && c.b < int(main_.song->order.size())) ? c.b : findItem(main_.pos);
            jumpPending_ = false;
            stretchSeek_ = true;
            lastRedirect_ = GuideRedirect{};
            break;
        case CmdType::GoToSong:
        case CmdType::StepSong: {
            const int target = c.type == CmdType::GoToSong ? c.a : main_.index + c.a;
            if (target < 0 || target >= numSongs) break;
            if (playing_) changeSong(target, true);
            else { out_.active = false; loadIntoMain(target, 0); }
            break;
        }
        case CmdType::PlaySong: {
            if (c.a < 0 || c.a >= numSongs) break;
            if (playing_ && main_.song) {
                if (c.a == main_.index) break;  // a que já toca: nada muda
                // a atual sai com fade (já com o fade da música aplicado) e a nova começa cheia
                const float frames = std::max(1.0f, c.value * float(config_.sampleRate));
                out_ = main_;
                out_.fade *= master_;
                out_.fadeStep = -out_.fade / frames;
                if (out_.fade <= 0.0f) out_.active = false;
                loadIntoMain(c.a, 0);
            } else {
                out_.active = false;
                if (c.a != main_.index || !main_.song) loadIntoMain(c.a, 0);
                playing_ = main_.song != nullptr;
            }
            break;
        }
        case CmdType::Jump: {
            if (c.a == -1) {  // cancelar o pulo agendado: a música segue o caminho normal
                // com o tom mudado, o stretcher já pode ter lido além do ponto do pulo: preparar de novo
                if (jumpPending_ && stretching() && jumpAt_ - main_.pos <= stretchLatency_) stretchSeek_ = true;
                jumpPending_ = false;
                break;
            }
            // com arranjo, c.a é o item do arranjo; a seção de destino é a dele
            const bool arr = arranged();
            if (!song || c.a < 0 || c.a >= (arr ? int(song->order.size()) : int(song->sections.size()))) break;
            const int targetSec = arr ? song->order[size_t(c.a)] : c.a;
            const int64_t pos = main_.pos;
            const int64_t target = song->sectionStart(targetSec);
            int64_t at = pos;
            if (playing_ && pos >= 0) {
                const double fpb = song->framesPerBeat();
                switch (c.quantize) {
                    case Quantize::Immediate: break;
                    case Quantize::NextBeat: {
                        (void)fpb;
                        at = song->beatToFrame(song->beatAt(pos) + 1);
                        break;
                    }
                    case Quantize::NextBar: {
                        at = song->barToFrame(song->barAt(pos) + 1);
                        break;
                    }
                    case Quantize::SectionEnd: {
                        const int s = song->sectionAt(pos);
                        at = s >= 0 ? song->sectionEnd(s) : pos;
                        break;
                    }
                }
            }
            if (!playing_ || at <= pos) {
                main_.pos = target;
                if (arr) item_ = c.a;
                jumpPending_ = false;
                stretchSeek_ = true;
            } else {
                // trocar um pulo (ou agendar um) muito perto: o stretcher já leu adiante com o destino antigo
                if (stretching() && ((jumpPending_ && jumpAt_ - pos <= stretchLatency_) || at - pos <= stretchLatency_))
                    stretchSeek_ = true;
                jumpPending_ = true;
                jumpScheduledAt_ = pos;
                jumpAt_ = at;
                jumpTarget_ = target;
                jumpSection_ = targetSec;
                jumpItem_ = arr ? c.a : -1;
            }
            break;
        }
        case CmdType::Loop:
            if (c.a != 0 && !loopSection_) loopSetAt_ = main_.pos;
            loopSection_ = c.a != 0;
            break;
        case CmdType::StopAtEnd: stopAtSectionEnd_ = c.a != 0; break;
        case CmdType::PadKey:
            if (!song) break;
            song->padKey = c.a;
            pad_.setKey(padKey());
            break;
        case CmdType::SpokenCount:
            countOn_ = c.a != 0;
            countGain_ = c.value;
            countOnPub_.store(countOn_, std::memory_order_relaxed);
            break;
        case CmdType::SetCountVoice:
            voicePlay_[0] = voicePlay_[1] = VoicePlay{};  // nada mais aponta para a voz antiga
            if (voice_ && !retiredVoices_.push(voice_)) {
                // fila de descarte cheia: melhor vazar do que liberar memória aqui
            }
            voice_ = c.voice;
            break;
        case CmdType::FreeClick: {
            const double bpm = std::clamp(double(c.value), 40.0, 240.0);
            freeCompound_ = (c.c & 1) != 0;
            freeAccent_ = (c.c & 2) != 0;
            freeBeats_ = freeCompound_ ? 6 : std::clamp(c.b, 1, 12);
            if (c.a && !playing_) {
                if (!freeOn_) {  // começa já, no tempo 1
                    freeNext_ = 0.0;
                    freeBeatIdx_ = 0;
                } else if (bpm != freeBpm_) {
                    freeNext_ *= freeBpm_ / bpm;  // muda o andamento sem pular
                }
                freeOn_ = true;
            } else {
                freeOn_ = false;  // o click que está soando termina o decaimento (sem estalo)
            }
            freeBpm_ = bpm;
            break;
        }
        case CmdType::Pad: {
            padEnabled_ = c.a != 0;
            if (song) pad_.setKey(padKey());
            pad_.setEnabled(padEnabled_);
            break;
        }
        case CmdType::StemGain:
            if (song && c.a >= 0 && c.a < int(song->stems.size())) song->stems[size_t(c.a)].gain = std::max(0.0f, c.value);
            break;
        case CmdType::StemMute:
            if (song && c.a >= 0 && c.a < int(song->stems.size())) song->stems[size_t(c.a)].muted = c.b != 0;
            break;
        case CmdType::BusGain:
            if (c.a >= 0 && c.a < kNumBuses) busGain_[c.a] = std::max(0.0f, c.value);
            break;
        case CmdType::Route:
            if (c.a >= 0 && c.a < kNumBuses && (c.b == 0 || c.b == 1) && c.c >= 0 && c.c < config_.numOutputs)
                route(c.a, c.b, c.c) = c.value;
            break;
        case CmdType::ClearRoutes:
            if (c.a >= 0 && c.a < kNumBuses)
                for (int ch = 0; ch < 2; ++ch)
                    for (int o = 0; o < config_.numOutputs; ++o) route(c.a, ch, o) = 0.0f;
            break;
    }
}

Engine::Boundary Engine::nextBoundary() const {
    const Song* song = main_.song;
    const int64_t pos = main_.pos;
    Boundary best{kNever, Event::None};
    auto consider = [&](int64_t f, Event e) {
        if (f < best.frame) best = {f, e};  // empate: vence quem foi considerado primeiro
    };
    if (jumpPending_) consider(jumpAt_, Event::Jump);
    const int s = pos >= 0 ? song->sectionAt(pos) : -1;
    if (s >= 0) {
        if (stopAtSectionEnd_) consider(song->sectionEnd(s), Event::StopAtEnd);
        if (loopSection_) consider(song->sectionEnd(s), Event::Loop);
    }
    const bool arr = arranged();
    // arranjo: no fim do item vai para o próximo (um pulo manual ou o Repetir têm prioridade)
    if (arr && !jumpPending_ && !loopSection_ && pos >= 0) consider(itemEnd(), Event::ArrStep);
    const int next = main_.index + 1;
    const Transition t = setlist_->transitionAfter(main_.index);
    if (!arr && t.mode == TransitionMode::Crossfade && next < int(setlist_->songs.size()))
        consider(song->lengthFrames - std::llround(t.crossfadeSeconds * config_.sampleRate), Event::CrossfadeStart);
    consider(song->lengthFrames, Event::SongEnd);
    return best;
}

void Engine::handleEvent(Event e) {
    switch (e) {
        case Event::Jump:
            main_.pos = jumpTarget_;
            if (arranged()) item_ = jumpItem_ >= 0 ? jumpItem_ : findItem(main_.pos);
            jumpPending_ = false;
            lastRedirect_ = GuideRedirect{};  // o pulo aconteceu: a janela acabou do jeito normal
            break;
        case Event::StopAtEnd:  // "parar no fim da seção": para e volta ao início da música
            playing_ = false;
            stopAtSectionEnd_ = false;
            jumpPending_ = false;
            main_.pos = 0;
            item_ = findItem(0);
            break;
        case Event::Loop: {
            loopSetAt_ = INT64_MIN;
            const int s = main_.song->sectionAt(main_.pos - 1);
            if (s >= 0) main_.pos = main_.song->sectionStart(s);
            break;
        }
        case Event::CrossfadeStart:
            startCrossfade(main_.index + 1, setlist_->transitionAfter(main_.index).crossfadeSeconds);
            break;
        case Event::ArrStep: {
            const int k = item_ + 1;
            const Song* s = main_.song;
            if (k < int(s->order.size())) {  // próximo item (sem salto se for a continuação no áudio)
                main_.pos = s->sectionStart(s->order[size_t(k)]);
                item_ = k;
                lastRedirect_ = GuideRedirect{};
                break;
            }
            // fim do arranjo = fim da música: crossfade começa já; senão, como o fim do áudio
            const int next = main_.index + 1;
            const Transition t = setlist_->transitionAfter(main_.index);
            if (t.mode == TransitionMode::Crossfade && next < int(setlist_->songs.size()))
                startCrossfade(next, t.crossfadeSeconds);
            else
                handleEvent(Event::SongEnd);
            break;
        }
        case Event::SongEnd: {
            const int next = main_.index + 1;
            if (next >= int(setlist_->songs.size())) {
                playing_ = false;  // fim da setlist: volta ao início da música
                jumpPending_ = false;
                main_.pos = 0;
                item_ = findItem(0);
                break;
            }
            const Transition t = setlist_->transitionAfter(main_.index);
            if (t.mode == TransitionMode::Stop) {
                loadIntoMain(next, 0);
                playing_ = false;
            } else if (t.mode == TransitionMode::AutoAdvance) {
                loadIntoMain(next, -std::llround(t.gapSeconds * config_.sampleRate));
            } else {
                loadIntoMain(next, 0);  // crossfade que não chegou a começar
            }
            break;
        }
        case Event::None: break;
    }
}

bool Engine::upcomingJump(int64_t& at, int64_t& delta) const {
    const Song* song = main_.song;
    if (!song) return false;
    if (jumpPending_) {
        at = jumpAt_;
        delta = jumpTarget_ - jumpAt_;
        return true;
    }
    if (loopSection_ && main_.pos >= 0) {
        const int s = song->sectionAt(main_.pos);
        if (s < 0) return false;
        at = song->sectionEnd(s);
        delta = song->sectionStart(s) - at;
        return true;
    }
    if (arranged() && main_.pos >= 0) {  // próximo item do arranjo
        const int k = item_ + 1;
        if (k >= int(song->order.size())) return false;
        at = itemEnd();
        delta = song->sectionStart(song->order[size_t(k)]) - at;
        return true;
    }
    return false;
}

Engine::GuideRedirect Engine::guideRedirect() const {
    GuideRedirect r;
    const Song* song = main_.song;
    if (!song || !playing_ || main_.pos < 0) return r;
    int64_t at = 0, delta = 0;
    if (!upcomingJump(at, delta) || delta == 0) return r;  // destino = seção seguinte: a guia certa toca sozinha
    const int64_t since = jumpPending_ ? jumpScheduledAt_ : loopSection_ ? loopSetAt_ : INT64_MIN;  // arranjo: janela inteira
    // O aviso fica nos 2 compassos antes da seção; não volta além do começo da seção atual.
    int64_t winStart = song->tempoMap.empty() ? at - std::llround(2.0 * song->framesPerBar()) : song->barToFrame(song->barAt(at) - 2);
    const int cur = song->sectionAt(at - 1);
    if (cur >= 0) winStart = std::max(winStart, song->sectionStart(cur));
    r.on = true;
    r.entry = std::max(winStart, since);
    r.at = at;
    r.delta = delta;
    return r;
}

namespace {
// Lê o quadro f (em quadros do motor) de um stem; false fora do áudio (silêncio).
bool readStemFrame(const Stem& stem, int64_t f, float& l, float& r) {
    if (!stem.pieces.empty()) {  // medley: soma os pedaços que cobrem o frame (2 no crossfade)
        bool any = false;
        l = r = 0.0f;
        for (const auto& pc : stem.pieces) {
            if (f < pc.dst) break;  // em ordem de começo
            if (f >= pc.dst + pc.len) continue;
            const StemAudio* a = pc.audio.get();
            const double p = pc.src + double(f - pc.dst) * pc.rate;
            const int64_t i0 = int64_t(p);
            if (!a || i0 < 0 || i0 >= a->frames) continue;
            const float fr = float(p - double(i0));
            const int64_t i1 = std::min(i0 + 1, a->frames - 1);
            float pl = a->sample(i0, 0);
            if (fr != 0.0f) pl += (a->sample(i1, 0) - pl) * fr;
            float pr = pl;
            if (a->channels >= 2) {
                pr = a->sample(i0, 1);
                if (fr != 0.0f) pr += (a->sample(i1, 1) - pr) * fr;
            }
            float g = 1.0f;
            const int64_t in = f - pc.dst, out = pc.dst + pc.len - 1 - f;
            if (pc.fadeIn > 0 && in < pc.fadeIn) g = std::min(g, float(in + 1) / float(pc.fadeIn));
            if (pc.fadeOut > 0 && out < pc.fadeOut) g = std::min(g, float(out + 1) / float(pc.fadeOut));
            l += pl * g;
            r += pr * g;
            any = true;
        }
        return any;
    }
    if (f < 0 || f >= stem.numFrames()) return false;
    if (const StemAudio* a = stem.audio.get()) {
        const double p = double(f) * stem.rate;
        const int64_t i0 = int64_t(p);
        const float fr = float(p - double(i0));
        const int64_t i1 = std::min(i0 + 1, a->frames - 1);
        l = a->sample(i0, 0);
        if (fr != 0.0f) l += (a->sample(i1, 0) - l) * fr;
        r = l;
        if (a->channels >= 2) {
            r = a->sample(i0, 1);
            if (fr != 0.0f) r += (a->sample(i1, 1) - r) * fr;
        }
    } else if (stem.rate != 1.0) {  // amostras na memória com andamento mudado: interpola
        const int64_t n = int64_t(stem.samples.size()) / std::max(1, stem.numChannels);
        const double p = double(f) * stem.rate;
        const int64_t i0 = std::min<int64_t>(int64_t(p), n - 1), i1 = std::min<int64_t>(i0 + 1, n - 1);
        const float fr = float(p - double(i0));
        if (stem.numChannels == 1) {
            l = r = stem.samples[size_t(i0)] + (stem.samples[size_t(i1)] - stem.samples[size_t(i0)]) * fr;
        } else {
            l = stem.samples[size_t(i0) * 2] + (stem.samples[size_t(i1) * 2] - stem.samples[size_t(i0) * 2]) * fr;
            r = stem.samples[size_t(i0) * 2 + 1] + (stem.samples[size_t(i1) * 2 + 1] - stem.samples[size_t(i0) * 2 + 1]) * fr;
        }
    } else if (stem.numChannels == 1) {
        l = r = stem.samples[size_t(f)];
    } else {
        l = stem.samples[size_t(f) * 2];
        r = stem.samples[size_t(f) * 2 + 1];
    }
    return true;
}
}  // namespace

// Destinos da mudança de tom: barramentos de música com o mesmo roteamento e o mesmo
// volume viram um destino só (somam antes do stretcher). Com tudo saindo pela Banda
// (o padrão), é um destino só: o custo é o de um stretcher estéreo.
void Engine::updateDestinations() {
    const size_t row = 2 * size_t(config_.numOutputs);
    int dest[kNumBuses];
    int rep[kMaxDest];
    int n = 0;
    for (int b = 0; b < kNumBuses; ++b) {
        dest[b] = -1;
        if (!isMusicBus(b)) continue;
        int found = -1;
        for (int d = 0; d < n && found < 0; ++d) {
            const int o = rep[d];
            if (busGain_[o] != busGain_[b]) continue;
            if (std::equal(matrix_.begin() + long(size_t(b) * row), matrix_.begin() + long(size_t(b + 1) * row),
                           matrix_.begin() + long(size_t(o) * row)))
                found = d;
        }
        if (found < 0 && n < kMaxDest) {
            found = n;
            rep[n++] = b;
        }
        dest[b] = found < 0 ? 0 : found;
    }
    bool changed = n != nDest_;
    for (int b = 0; b < kNumBuses; ++b) {
        if (dest[b] != destOf_[b]) changed = true;
        destOf_[b] = dest[b];
    }
    for (int d = 0; d < n; ++d) destBus_[d] = rep[d];
    nDest_ = n;
    if (changed) stretchSeek_ = true;  // destinos mudaram: preparar os stretchers de novo
}

// Antes de tocar com o tom mudado (ou depois de um salto/mudança de destinos): cada
// stretcher recebe os próximos `latency` quadros a partir da posição atual, para a
// saída já sair alinhada com o click.
void Engine::primeStretcher() {
    int64_t at = 0, delta = 0;
    const bool jump = upcomingJump(at, delta);
    for (int d = 0; d < nDest_; ++d) std::fill(stretch_[size_t(d)]->prime.begin(), stretch_[size_t(d)]->prime.end(), 0.0f);
    for (const auto& stem : main_.song->stems) {
        const int b = stemOutBus(stem);
        if (!isMusicBus(b) || stem.muted || stem.gain == 0.0f) continue;
        Stretcher& st = *stretch_[size_t(std::max(0, destOf_[b]))];
        for (int i = 0; i < st.latency; ++i) {
            int64_t src = main_.pos + i;
            if (jump && src >= at) src += delta;
            float l, r;
            if (!readStemFrame(stem, src, l, r)) continue;
            st.primePtr[0][i] += l * stem.gain;
            st.primePtr[1][i] += r * stem.gain;
        }
    }
    for (int d = 0; d < nDest_; ++d) stretch_[size_t(d)]->dsp.outputSeek(stretch_[size_t(d)]->primePtr, stretch_[size_t(d)]->latency);
    if (cueStretching()) {  // click e guia do VS: os próximos `latency` quadros (com o pulo/aviso já aplicados)
        const GuideRedirect redirect = guideRedirect();
        for (auto& c : cueStretch_) std::fill(c->prime.begin(), c->prime.end(), 0.0f);
        for (const auto& stem : main_.song->stems) {
            if ((stem.bus != BusGuide && stem.bus != BusClick) || stem.muted || stem.gain == 0.0f) continue;
            Stretcher& st = *cueStretch_[stem.bus == BusGuide ? 0 : 1];
            for (int i = 0; i < st.latency; ++i) {
                int64_t src = main_.pos + i;
                if (stem.bus == BusGuide && redirect.on && src >= redirect.entry) src += redirect.delta;
                else if (jump && src >= at) src += delta;
                float l, r;
                if (!readStemFrame(stem, src, l, r)) continue;
                st.primePtr[0][i] += l * stem.gain;
                st.primePtr[1][i] += r * stem.gain;
            }
        }
        for (auto& c : cueStretch_) c->dsp.outputSeek(c->primePtr, c->latency);
    }
}

void Engine::renderDeck(Deck& d, int offset, int n) {
    const bool meter = &d == &main_;
    const GuideRedirect redirect = meter ? guideRedirect() : GuideRedirect{};
    const int64_t xfadeLen = std::max<int64_t>(1, int64_t(config_.sampleRate * 0.005));  // 5 ms
    if (meter) {
        // O aviso redirecionado parou no meio da janela (pulo cancelado ou trocado): a guia
        // sai dele com fade cruzado, a partir de agora.
        const bool wasInside = lastRedirect_.on && d.pos > lastRedirect_.entry && d.pos < lastRedirect_.at;
        if (wasInside && (!redirect.on || redirect.delta != lastRedirect_.delta)) {
            guideExitFrom_ = d.pos;
            guideExitDelta_ = lastRedirect_.delta;
        }
        lastRedirect_ = redirect;
    }
    // Tom mudado: banda/pad da música atual vão para o stretcher, lidos adiantados.
    const bool shifted = meter && stretching();
    int64_t jumpAt = 0, jumpDelta = 0;
    const bool jump = shifted && upcomingJump(jumpAt, jumpDelta);
    int64_t cJumpAt = 0, cJumpDelta = 0;
    const bool cueJump = meter && cueStretching() && upcomingJump(cJumpAt, cJumpDelta);
    int index = -1;
    for (auto& stem : d.song->stems) {
        ++index;
        const float target = stem.muted ? 0.0f : stem.gain;
        const float start = stem.currentGain;
        stem.currentGain = target;
        if (start == 0.0f && target == 0.0f) continue;
        const int b = std::clamp(stemOutBus(stem), 0, kNumBuses - 1);
        const bool cue = meter && cueStretching() && (stem.bus == BusGuide || stem.bus == BusClick);
        const bool toStretch = (shifted && isMusicBus(b)) || cue;
        Stretcher* st = cue ? cueStretch_[stem.bus == BusGuide ? 0 : 1].get() : toStretch ? stretch_[size_t(std::max(0, destOf_[b]))].get() : nullptr;
        float* L = toStretch ? st->inPtr[0] + offset : bus(b, 0) + offset;
        float* R = toStretch ? st->inPtr[1] + offset : bus(b, 1) + offset;
        const int64_t len = stem.numFrames();
        const float step = (target - start) / float(n);
        const bool redirected = redirect.on && stem.bus == BusGuide;
        float peak = 0.0f, peakR = 0.0f;
        for (int i = 0; i < n; ++i) {
            const int64_t f = d.pos + i;
            float l = 0.0f, r = 0.0f;
            if (toStretch) {
                int64_t src = f + stretchLatency_;
                if (cue && stem.bus == BusGuide && redirect.on && src >= redirect.entry) {
                    // guia adiantada: dentro da janela do aviso (e depois do pulo) lê o destino, com 5 ms de fade na entrada
                    const int64_t into = src - redirect.entry;
                    float rl = 0.0f, rr = 0.0f;
                    readStemFrame(stem, src + redirect.delta, rl, rr);
                    if (into < xfadeLen) {
                        const float x = float(into + 1) / float(xfadeLen);
                        float ol = 0.0f, orr = 0.0f;
                        readStemFrame(stem, src, ol, orr);
                        l = ol + (rl - ol) * x;
                        r = orr + (rr - orr) * x;
                    } else {
                        l = rl;
                        r = rr;
                    }
                } else {
                    if (cue ? (cueJump && src >= cJumpAt) : (jump && src >= jumpAt)) src += cue ? cJumpDelta : jumpDelta;
                    if (!readStemFrame(stem, src, l, r)) continue;
                }
            } else if (redirected && f >= redirect.entry && f < redirect.at) {
                // Dentro da janela: o aviso da seção de destino, com 5 ms de fade cruzado na entrada.
                float rl = 0.0f, rr = 0.0f;
                readStemFrame(stem, f + redirect.delta, rl, rr);
                const int64_t into = f - redirect.entry;
                if (into < xfadeLen) {
                    const float x = float(into + 1) / float(xfadeLen);
                    float ol = 0.0f, orr = 0.0f;
                    readStemFrame(stem, f, ol, orr);
                    l = ol + (rl - ol) * x;
                    r = orr + (rr - orr) * x;
                } else {
                    l = rl;
                    r = rr;
                }
            } else {
                if (f >= len) break;
                if (!readStemFrame(stem, f, l, r)) continue;
            }
            if (meter && stem.bus == BusGuide && f >= guideExitFrom_ && f < guideExitFrom_ + xfadeLen) {
                // saída do aviso redirecionado: do áudio antigo para o atual em 5 ms
                float ol = 0.0f, orr = 0.0f;
                readStemFrame(stem, f + guideExitDelta_, ol, orr);
                const float x = float(f - guideExitFrom_ + 1) / float(xfadeLen);
                l = ol + (l - ol) * x;
                r = orr + (r - orr) * x;
            }
            const float fade = std::clamp(d.fade + d.fadeStep * float(i + 1), 0.0f, 1.0f);
            const float g = (start + step * float(i + 1)) * fade;
            L[i] += l * g;
            R[i] += r * g;
            peak = std::max(peak, std::fabs(l) * g);
            peakR = std::max(peakR, std::fabs(r) * g);
        }
        if (meter && index < kMaxMeteredStems) {
            raisePeak(stemPeak_[index], peak);
            raisePeak(stemPeakR_[index], peakR);
        }
    }
}

// Click: senoide curta com decaimento; acento (tom mais agudo) no tempo 1.
// Também soa antes da música começar (posição negativa) como contagem.
void Engine::renderClick(int offset, int n) {
    const Song* song = main_.song;
    float* L = bus(BusClick, 0) + offset;
    float* R = bus(BusClick, 1) + offset;
    const double fpb = song->framesPerBeat();
    const double sr = song->sampleRate;
    const int64_t clickLen = int64_t(sr * 0.04);
    for (int i = 0; i < n; ++i) {
        const int64_t f = main_.pos + i;
        if (f >= song->lengthFrames) break;
        // VS com click próprio: o motor só gera a contagem antes da música (medley: trecho a trecho).
        if (!song->clickAt(f)) {
            if (song->tempoMap.empty()) break;
            continue;
        }
        int64_t k;
        if (song->tempoMap.empty()) {
            k = int64_t(std::floor(double(f - song->gridOffset) / fpb));
            while (song->beatToFrame(k) > f) --k;
            while (song->beatToFrame(k + 1) <= f) ++k;
        } else {
            k = song->beatAt(f);
        }
        const int64_t d = f - song->beatToFrame(k);
        if (d >= clickLen) continue;
        const bool accent = song->isDownbeat(k);
        const double freq = accent ? 1600.0 : 1000.0;
        const double t = double(d) / sr;
        const float v = float(std::sin(2.0 * kPi * freq * t) * std::exp(-t / 0.01) * 0.6);
        L[i] += v;
        R[i] += v;
    }
}

// Contagem falada: em cada tempo da contagem que começa neste trecho, a palavra do número
// (a anterior sai em 5 ms). As palavras continuam soando de um bloco para o outro.
void Engine::renderCount(int offset, int n) {
    const Song* song = main_.song;
    float* L = bus(BusClick, 0) + offset;
    float* R = bus(BusClick, 1) + offset;
    const bool any = countOn_ || !song->tempoMap.empty();
    int done = 0;
    if (voice_ && any) {
        const int64_t f0 = main_.pos, f1 = std::min<int64_t>(main_.pos + n, song->lengthFrames);
        int64_t k = song->beatAt(f0);
        if (song->beatToFrame(k) < f0) ++k;
        for (int guard = 0; guard < 64; ++k, ++guard) {
            const int64_t bf = song->beatToFrame(k);
            if (bf >= f1) break;
            if (!(song->forcedCountAt(bf) || (countOn_ && song->countAt(bf)))) continue;
            const int num = song->countNumber(k);
            if (num < 1 || num > CountVoice::kMaxNumber || voice_->number[num - 1].empty()) continue;
            const int at = int(bf - f0);
            mixVoice(L + done, R + done, at - done);
            done = at;
            if (voicePlay_[0].word) {
                voicePlay_[1] = voicePlay_[0];
                voicePlay_[1].fadeStep = -1.0f / float(config_.sampleRate * 0.005);
            }
            voicePlay_[0] = VoicePlay{};
            voicePlay_[0].word = &voice_->number[num - 1];
            countNumPub_.store(num, std::memory_order_relaxed);
        }
    }
    mixVoice(L + done, R + done, n - done);
}

void Engine::mixVoice(float* L, float* R, int n) {
    if (n <= 0 || !voice_) return;
    const double step = voice_->sampleRate / config_.sampleRate;
    const float g = countGain_;
    for (auto& vp : voicePlay_) {
        if (!vp.word) continue;
        const std::vector<float>& w = *vp.word;
        for (int i = 0; i < n; ++i) {
            const size_t j = size_t(vp.pos);
            if (j >= w.size()) {
                vp.word = nullptr;
                break;
            }
            const float t = float(vp.pos - double(j));
            const float v = (w[j] + (j + 1 < w.size() ? (w[j + 1] - w[j]) * t : -w[j] * t)) * g * vp.fade;
            L[i] += v;
            R[i] += v;
            vp.pos += step;
            if (vp.fadeStep != 0.0f) {
                vp.fade += vp.fadeStep;
                if (vp.fade <= 0.0f) {
                    vp.word = nullptr;
                    break;
                }
            }
        }
    }
}

// Click livre: mesmo som do click do Palco (40 ms, 1600 Hz no acento, 1000 Hz nos outros).
void Engine::renderFreeClick(int n) {
    if (!freeOn_ && freeAge_ >= (1 << 29)) return;
    const double sr = config_.sampleRate;
    const int64_t clickLen = int64_t(sr * 0.04);
    const double period = sr * 60.0 / freeBpm_;
    float* L = bus(BusClick, 0);
    float* R = bus(BusClick, 1);
    for (int i = 0; i < n; ++i) {
        if (freeOn_) {
            if (freeNext_ <= 0.0) {
                const int k = freeBeatIdx_ % freeBeats_;
                const bool strong = k == 0, medium = freeCompound_ && k == 3;
                freeFreq_ = !freeAccent_ ? 1000.0 : strong ? 1600.0 : medium ? 1300.0 : 1000.0;
                freeLast_ = k;
                freeAge_ = 0;
                ++freeBeatIdx_;
                freeNext_ += period;
            }
            freeNext_ -= 1.0;
        }
        if (freeAge_ < clickLen) {
            const double t = double(freeAge_) / sr;
            const float v = float(std::sin(2.0 * kPi * freeFreq_ * t) * std::exp(-t / 0.01) * 0.6);
            L[i] += v;
            R[i] += v;
            ++freeAge_;
        } else if (!freeOn_) {
            freeAge_ = 1 << 30;
            break;
        }
    }
}

void Engine::setPadParam(int param, float value) {
    if (param >= 0 && param < kPadParamCount) padParams_[param].store(PadParams::clampValue(param, value), std::memory_order_relaxed);
}

float Engine::padParam(int param) const {
    return param >= 0 && param < kPadParamCount ? padParams_[param].load(std::memory_order_relaxed) : 0.0f;
}

void Engine::processBlock(float* const* outputs, int n) {
    Command c;
    while (commands_.pop(c)) applyCommand(c);

    std::fill(busBuffers_.begin(), busBuffers_.end(), 0.0f);
    if (playing_ && freeOn_) freeOn_ = false;  // a música começou: o click livre para (o da música assume)
    if (!playing_) voicePlay_[0] = voicePlay_[1] = VoicePlay{};  // parou: a contagem falada cala junto
    updateDestinations();  // roteamento/volume podem ter mudado com os comandos acima
    if (main_.song && !main_.song->pitchMap.empty()) {  // medley: entrou em outro trecho -> tom dele
        const PitchSeg* ps = main_.song->pitchAt(std::max<int64_t>(0, main_.pos));
        if (ps != appliedPitch_) {
            appliedPitch_ = ps;
            applyTranspose(transpose_);
        }
    }
    const bool shifting = playing_ && main_.song && stretching();
    const bool cueShift = playing_ && cueStretching();
    if (cueShift)
        for (auto& cst : cueStretch_)
            for (int ch = 0; ch < Stretcher::kChannels; ++ch) std::fill(cst->inPtr[ch], cst->inPtr[ch] + n, 0.0f);
    if (shifting) {
        for (int d = 0; d < nDest_; ++d)
            for (int ch = 0; ch < Stretcher::kChannels; ++ch) std::fill(stretch_[size_t(d)]->inPtr[ch], stretch_[size_t(d)]->inPtr[ch] + n, 0.0f);
        if (stretchSeek_) primeStretcher();
        stretchSeek_ = false;
    } else if (!playing_) {
        stretchSeek_ = true;  // ao voltar a tocar, prepara de novo a partir da posição
    }

    auto advance = [](Deck& d, int seg) {
        d.pos += seg;
        if (d.fadeStep != 0.0f) {
            d.fade += d.fadeStep * float(seg);
            if (d.fade >= 1.0f) { d.fade = 1.0f; d.fadeStep = 0.0f; }
            if (d.fade <= 0.0f) { d.fade = 0.0f; d.fadeStep = 0.0f; d.active = false; }
        }
        if (d.song && d.pos >= d.song->lengthFrames && d.fadeStep < 0.0f) d.active = false;
    };

    int done = 0;
    int guard = 0;
    while (done < n && playing_ && main_.song) {
        const Boundary b = nextBoundary();
        if (b.frame <= main_.pos) {
            handleEvent(b.event);
            if (++guard > 64) break;  // proteção contra laço infinito
            continue;
        }
        const int seg = int(std::min<int64_t>(n - done, b.frame - main_.pos));
        renderDeck(main_, done, seg);
        if (out_.active) renderDeck(out_, done, seg);
        renderClick(done, seg);
        renderCount(done, seg);
        advance(main_, seg);
        if (out_.active) advance(out_, seg);
        done += seg;
        if (main_.pos == b.frame) handleEvent(b.event);
    }
    if (cueShift) {  // click e guia do VS no tom original, no andamento novo
        for (int k = 0; k < 2; ++k) {
            Stretcher& st = *cueStretch_[k];
            st.dsp.process(st.inPtr, n, st.outPtr, n);
            for (int ch = 0; ch < 2; ++ch) {
                float* dst = bus(k == 0 ? BusGuide : BusClick, ch);
                for (int i = 0; i < n; ++i) dst[i] += st.outPtr[ch][i];
            }
        }
    }
    if (shifting) {
        // A música no tom novo, destino por destino (o stretcher devolve alinhado com o click).
        for (int d = 0; d < nDest_; ++d) {
            Stretcher& st = *stretch_[size_t(d)];
            st.dsp.process(st.inPtr, n, st.outPtr, n);
            for (int ch = 0; ch < 2; ++ch) {
                float* dst = bus(destBus_[d], ch);
                for (int i = 0; i < n; ++i) dst[i] += st.outPtr[ch][i];
            }
        }
    }
    // Fade da música: todos os barramentos de música (antes do pad do Palco entrar).
    // Click e guia continuam, e a música segue andando por baixo, só sem som.
    if (masterStep_ != 0.0f || master_ != 1.0f) {
        float m = master_;
        for (int i = 0; i < n; ++i) {
            m = std::clamp(m + masterStep_, 0.0f, 1.0f);
            for (int b = 0; b < kNumBuses; ++b) {
                if (!isMusicBus(b)) continue;
                bus(b, 0)[i] *= m;
                bus(b, 1)[i] *= m;
            }
        }
        master_ = m;
        if ((masterStep_ > 0.0f && master_ >= 1.0f) || (masterStep_ < 0.0f && master_ <= 0.0f)) masterStep_ = 0.0f;
    }
    renderFreeClick(n);  // fora do fade da música
    {
        PadParams pp;
        for (int i = 0; i < kPadParamCount; ++i) pp.v[i] = padParams_[i].load(std::memory_order_relaxed);
        pad_.setParams(pp);
        pad_.render(bus(BusPad, 0), bus(BusPad, 1), n);
        const float target = appliedPitch_ && appliedPitch_->padOff && playing_ ? 0.0f : 1.0f;
        if (padGate_ != 1.0f || target != 1.0f) {  // medley: compassos vazios sem pad
            const float step = 1.0f / float(std::max(1.0, config_.sampleRate * 0.02));
            float* pl = bus(BusPad, 0);
            float* pr = bus(BusPad, 1);
            for (int i = 0; i < n; ++i) {
                padGate_ += std::clamp(target - padGate_, -step, step);
                pl[i] *= padGate_;
                pr[i] *= padGate_;
            }
        }
    }

    // Ganho dos barramentos com rampa (sem estalos) e mixagem pela matriz.
    for (int o = 0; o < config_.numOutputs; ++o) std::memset(outputs[o], 0, sizeof(float) * size_t(n));
    for (int b = 0; b < kNumBuses; ++b) {
        const float g0 = busGainCurrent_[b], g1 = busGain_[b];
        busGainCurrent_[b] = g1;
        if (g0 == 0.0f && g1 == 0.0f) continue;
        const float step = (g1 - g0) / float(n);
        for (int ch = 0; ch < 2; ++ch) {
            const float* src = bus(b, ch);
            float peak = 0.0f;
            for (int i = 0; i < n; ++i) peak = std::max(peak, std::fabs(src[i]));
            raisePeak(ch == 0 ? busPeak_[b] : busPeakR_[b], peak * std::max(g0, g1));
            for (int o = 0; o < config_.numOutputs; ++o) {
                const float r = route(b, ch, o);
                if (r == 0.0f) continue;
                float* dst = outputs[o];
                for (int i = 0; i < n; ++i) dst[i] += src[i] * r * (g0 + step * float(i + 1));
            }
        }
    }

    for (int o = 0; o < config_.numOutputs; ++o) {
        float peak = 0.0f;
        for (int i = 0; i < n; ++i) peak = std::max(peak, std::fabs(outputs[o][i]));
        raisePeak(outPeak_[o], peak);
    }

    position_.store(main_.pos, std::memory_order_relaxed);
    playingPub_.store(playing_, std::memory_order_relaxed);
    sectionPub_.store(main_.song && main_.pos >= 0 ? main_.song->sectionAt(main_.pos) : -1, std::memory_order_relaxed);
    itemPub_.store(arranged() ? item_ : -1, std::memory_order_relaxed);
    pendingItemPub_.store(arranged() && jumpPending_ ? jumpItem_ : -1, std::memory_order_relaxed);
    pendingPub_.store(jumpPending_ ? jumpSection_ : -1, std::memory_order_relaxed);
    songPub_.store(main_.index, std::memory_order_relaxed);
    loopPub_.store(loopSection_, std::memory_order_relaxed);
    stopAtEndPub_.store(stopAtSectionEnd_, std::memory_order_relaxed);
    padPub_.store(padEnabled_, std::memory_order_relaxed);
    freeOnPub_.store(freeOn_, std::memory_order_relaxed);
    freeBeatPub_.store(freeLast_, std::memory_order_relaxed);
    padKeyPub_.store(main_.song ? padKey() : 0, std::memory_order_relaxed);
    xfadePub_.store(out_.active, std::memory_order_relaxed);
    transposePub_.store(transpose_, std::memory_order_relaxed);
    fadePub_.store(masterStep_ > 0.0f ? 1 : masterStep_ < 0.0f ? -1 : 0, std::memory_order_relaxed);
    fadeLevelPub_.store(master_, std::memory_order_relaxed);
}

void Engine::process(float* const* outputs, int numFrames) {
    float* ptrs[64];
    const int nOut = config_.numOutputs;
    int done = 0;
    while (done < numFrames) {
        const int n = std::min(config_.maxBlockSize, numFrames - done);
        for (int o = 0; o < nOut; ++o) ptrs[o] = outputs[o] + done;
        processBlock(ptrs, n);
        done += n;
    }
}

void Engine::processInterleaved(float* output, int numFrames) {
    const int nOut = config_.numOutputs;
    int done = 0;
    while (done < numFrames) {
        const int n = std::min(config_.maxBlockSize, numFrames - done);
        processBlock(scratchPtrs_.data(), n);
        float* dst = output + size_t(done) * size_t(nOut);
        for (int i = 0; i < n; ++i)
            for (int o = 0; o < nOut; ++o) dst[size_t(i) * size_t(nOut) + size_t(o)] = scratchPtrs_[size_t(o)][i];
        done += n;
    }
}

}  // namespace palco
