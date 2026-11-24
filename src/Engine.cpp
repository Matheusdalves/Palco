#include "palco/Engine.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace palco {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr int64_t kNever = std::numeric_limits<int64_t>::max();
constexpr double kPadFadeSeconds = 1.5;
}  // namespace

Engine::Engine(const EngineConfig& config) : config_(config) {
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
    applyDefaultRouting();
}

Engine::~Engine() {
    Command c;
    while (commands_.pop(c))
        if (c.type == CmdType::SetSetlist) delete c.setlist;
    delete setlist_;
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
        stereo(BusBand, 0, 1);
        stereo(BusPad, 0, 1);
        mono(BusClick, 2);
        mono(BusGuide, 3);
    } else if (n >= 2 && config_.splitStereo) {
        mono(BusClick, 0);
        mono(BusGuide, 0);
        mono(BusBand, 1);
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
bool Engine::nextSong() { Command c; c.type = CmdType::StepSong; c.a = 1; return send(c); }
bool Engine::previousSong() { Command c; c.type = CmdType::StepSong; c.a = -1; return send(c); }
bool Engine::jumpToSection(int s, Quantize q) { Command c; c.type = CmdType::Jump; c.a = s; c.quantize = q; return send(c); }
bool Engine::setLoopSection(bool e) { Command c; c.type = CmdType::Loop; c.a = e; return send(c); }
bool Engine::setStopAtSectionEnd(bool e) { Command c; c.type = CmdType::StopAtEnd; c.a = e; return send(c); }
bool Engine::setPadEnabled(bool e) { Command c; c.type = CmdType::Pad; c.a = e; return send(c); }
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
}

// ---------------- Thread de áudio ----------------

void Engine::loadIntoMain(int index, int64_t startPos) {
    main_ = Deck{};
    main_.song = setlist_->songs[size_t(index)].get();
    main_.index = index;
    main_.pos = startPos;
    main_.active = true;
    loopSection_ = stopAtSectionEnd_ = jumpPending_ = false;

    // Pad acompanha o tom da nova música.
    const int key = main_.song->key >= 0 ? main_.song->key : 0;
    PadVoice& cur = padVoices_[padCurrent_];
    if (cur.key != key) {
        if (cur.gain == 0.0f && cur.target == 0.0f) {
            cur.key = key;
            cur.target = padEnabled_ ? 1.0f : 0.0f;
        } else {
            cur.target = 0.0f;
            padCurrent_ = 1 - padCurrent_;
            PadVoice& nv = padVoices_[padCurrent_];
            nv = PadVoice{};
            nv.key = key;
            nv.target = padEnabled_ ? 1.0f : 0.0f;
        }
    }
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
        case CmdType::Pause: playing_ = false; break;
        case CmdType::Seek:
            main_.pos = std::max<int64_t>(0, c.frame);
            jumpPending_ = false;
            break;
        case CmdType::GoToSong:
        case CmdType::StepSong: {
            const int target = c.type == CmdType::GoToSong ? c.a : main_.index + c.a;
            if (target < 0 || target >= numSongs) break;
            if (playing_) changeSong(target, true);
            else { out_.active = false; loadIntoMain(target, 0); }
            break;
        }
        case CmdType::Jump: {
            if (!song || c.a < 0 || c.a >= int(song->sections.size())) break;
            const int64_t pos = main_.pos;
            const int64_t target = song->sectionStart(c.a);
            int64_t at = pos;
            if (playing_ && pos >= 0) {
                const double fpb = song->framesPerBeat();
                switch (c.quantize) {
                    case Quantize::Immediate: break;
                    case Quantize::NextBeat: {
                        int64_t k = int64_t(std::floor(double(pos - song->gridOffset) / fpb)) + 1;
                        while (song->beatToFrame(k - 1) > pos) --k;
                        while (song->beatToFrame(k) <= pos) ++k;
                        at = song->beatToFrame(k);
                        break;
                    }
                    case Quantize::NextBar: {
                        const int bpb = song->beatsPerBar;
                        int64_t bar = int64_t(std::floor(double(pos - song->gridOffset) / (fpb * bpb))) + 1;
                        while (song->beatToFrame((bar - 1) * bpb) > pos) --bar;
                        while (song->beatToFrame(bar * bpb) <= pos) ++bar;
                        at = song->beatToFrame(bar * bpb);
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
                jumpPending_ = false;
            } else {
                jumpPending_ = true;
                jumpAt_ = at;
                jumpTarget_ = target;
            }
            break;
        }
        case CmdType::Loop: loopSection_ = c.a != 0; break;
        case CmdType::StopAtEnd: stopAtSectionEnd_ = c.a != 0; break;
        case CmdType::Pad: {
            padEnabled_ = c.a != 0;
            PadVoice& v = padVoices_[padCurrent_];
            if (v.key < 0) v.key = (song && song->key >= 0) ? song->key : 0;
            v.target = padEnabled_ ? 1.0f : 0.0f;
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
    const int next = main_.index + 1;
    const Transition t = setlist_->transitionAfter(main_.index);
    if (t.mode == TransitionMode::Crossfade && next < int(setlist_->songs.size()))
        consider(song->lengthFrames - std::llround(t.crossfadeSeconds * config_.sampleRate), Event::CrossfadeStart);
    consider(song->lengthFrames, Event::SongEnd);
    return best;
}

void Engine::handleEvent(Event e) {
    switch (e) {
        case Event::Jump:
            main_.pos = jumpTarget_;
            jumpPending_ = false;
            break;
        case Event::StopAtEnd:
            playing_ = false;
            stopAtSectionEnd_ = false;
            break;
        case Event::Loop: {
            const int s = main_.song->sectionAt(main_.pos - 1);
            if (s >= 0) main_.pos = main_.song->sectionStart(s);
            break;
        }
        case Event::CrossfadeStart:
            startCrossfade(main_.index + 1, setlist_->transitionAfter(main_.index).crossfadeSeconds);
            break;
        case Event::SongEnd: {
            const int next = main_.index + 1;
            if (next >= int(setlist_->songs.size())) {
                playing_ = false;  // fim da setlist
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

void Engine::renderDeck(Deck& d, int offset, int n) {
    const bool meter = &d == &main_;
    int index = -1;
    for (auto& stem : d.song->stems) {
        ++index;
        const float target = stem.muted ? 0.0f : stem.gain;
        const float start = stem.currentGain;
        stem.currentGain = target;
        if (start == 0.0f && target == 0.0f) continue;
        const int b = (stem.bus >= 0 && stem.bus < kNumBuses) ? stem.bus : BusBand;
        float* L = bus(b, 0) + offset;
        float* R = bus(b, 1) + offset;
        const int64_t len = stem.numFrames();
        const float step = (target - start) / float(n);
        if (stem.audio) {
            // Áudio do arquivo: lê na taxa do arquivo com interpolação linear.
            const StemAudio& a = *stem.audio;
            const bool stereo = a.channels >= 2;
            const int64_t last = a.frames - 1;
            float peak = 0.0f;
            for (int i = 0; i < n; ++i) {
                const int64_t f = d.pos + i;
                if (f < 0) continue;
                if (f >= len) break;
                const float fade = std::clamp(d.fade + d.fadeStep * float(i + 1), 0.0f, 1.0f);
                const float g = (start + step * float(i + 1)) * fade;
                const double p = double(f) * stem.rate;
                const int64_t i0 = int64_t(p);
                const float fr = float(p - double(i0));
                const int64_t i1 = std::min(i0 + 1, last);
                float l = a.sample(i0, 0);
                if (fr != 0.0f) l += (a.sample(i1, 0) - l) * fr;
                float r = l;
                if (stereo) {
                    r = a.sample(i0, 1);
                    if (fr != 0.0f) r += (a.sample(i1, 1) - r) * fr;
                }
                L[i] += l * g;
                R[i] += r * g;
                peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)) * g);
            }
            if (meter && index < kMaxMeteredStems) raisePeak(stemPeak_[index], peak);
            continue;
        }
        const float* data = stem.samples.data();
        float peak = 0.0f;
        for (int i = 0; i < n; ++i) {
            const int64_t f = d.pos + i;
            if (f < 0) continue;
            if (f >= len) break;
            const float fade = std::clamp(d.fade + d.fadeStep * float(i + 1), 0.0f, 1.0f);
            const float g = (start + step * float(i + 1)) * fade;
            if (stem.numChannels == 1) {
                const float v = data[f] * g;
                L[i] += v;
                R[i] += v;
                peak = std::max(peak, std::fabs(v));
            } else {
                L[i] += data[f * 2] * g;
                R[i] += data[f * 2 + 1] * g;
                peak = std::max(peak, std::max(std::fabs(data[f * 2]), std::fabs(data[f * 2 + 1])) * g);
            }
        }
        if (meter && index < kMaxMeteredStems) raisePeak(stemPeak_[index], peak);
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
        // VS com click próprio: o motor só gera a contagem antes da música.
        if (!song->generateClick && f >= 0) break;
        int64_t k = int64_t(std::floor(double(f - song->gridOffset) / fpb));
        while (song->beatToFrame(k) > f) --k;
        while (song->beatToFrame(k + 1) <= f) ++k;
        const int64_t d = f - song->beatToFrame(k);
        if (d >= clickLen) continue;
        const bool accent = (k % song->beatsPerBar) == 0;
        const double freq = accent ? 1600.0 : 1000.0;
        const double t = double(d) / sr;
        const float v = float(std::sin(2.0 * kPi * freq * t) * std::exp(-t / 0.01) * 0.6);
        L[i] += v;
        R[i] += v;
    }
}

// Pad contínuo: acorde aberto (tônica, quinta, oitavas) com leve desafinação
// entre L e R. Toca mesmo com o transporte parado, entre as músicas.
void Engine::renderPad(int n) {
    static const double ratio[6] = {1.0, 1.5, 2.0, 2.006, 3.0, 4.0};
    static const float amp[6] = {0.05f, 0.03f, 0.035f, 0.02f, 0.012f, 0.008f};
    const double sr = config_.sampleRate;
    const float rate = float(1.0 / (kPadFadeSeconds * sr));
    float* L = bus(BusPad, 0);
    float* R = bus(BusPad, 1);
    for (auto& v : padVoices_) {
        if (v.gain == 0.0f && v.target == 0.0f) continue;
        const double root = 65.406 * std::pow(2.0, v.key / 12.0);  // C2
        double inc[6];
        for (int p = 0; p < 6; ++p) inc[p] = 2.0 * kPi * root * ratio[p] / sr;
        for (int i = 0; i < n; ++i) {
            if (v.gain < v.target) v.gain = std::min(v.target, v.gain + rate);
            else if (v.gain > v.target) v.gain = std::max(v.target, v.gain - rate);
            float l = 0.0f, r = 0.0f;
            for (int p = 0; p < 6; ++p) {
                const float s = float(std::sin(v.phase[p])) * amp[p];
                v.phase[p] += inc[p];
                if (v.phase[p] > 2.0 * kPi) v.phase[p] -= 2.0 * kPi;
                if (p == 3) r += s; else if (p == 2) l += s; else { l += s; r += s; }
            }
            L[i] += l * v.gain;
            R[i] += r * v.gain;
        }
    }
}

void Engine::processBlock(float* const* outputs, int n) {
    Command c;
    while (commands_.pop(c)) applyCommand(c);

    std::fill(busBuffers_.begin(), busBuffers_.end(), 0.0f);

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
        advance(main_, seg);
        if (out_.active) advance(out_, seg);
        done += seg;
        if (main_.pos == b.frame) handleEvent(b.event);
    }
    renderPad(n);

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
            raisePeak(busPeak_[b], peak * std::max(g0, g1));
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
    songPub_.store(main_.index, std::memory_order_relaxed);
    loopPub_.store(loopSection_, std::memory_order_relaxed);
    padPub_.store(padEnabled_, std::memory_order_relaxed);
    xfadePub_.store(out_.active, std::memory_order_relaxed);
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
