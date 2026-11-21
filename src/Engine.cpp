#include "palco/Engine.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace palco {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr int64_t kNever = std::numeric_limits<int64_t>::max();
}  // namespace

Engine::Engine(const EngineConfig& config) : config_(config) {
    config_.numOutputs = std::clamp(config_.numOutputs, 1, 64);
    config_.maxBlockSize = std::max(16, config_.maxBlockSize);
    matrix_.assign(size_t(kNumBuses) * 2 * size_t(config_.numOutputs), 0.0f);
    busBuffers_.assign(size_t(kNumBuses) * 2 * size_t(config_.maxBlockSize), 0.0f);
    scratch_.assign(size_t(config_.numOutputs) * size_t(config_.maxBlockSize), 0.0f);
    scratchPtrs_.resize(size_t(config_.numOutputs));
    for (int o = 0; o < config_.numOutputs; ++o) scratchPtrs_[o] = scratch_.data() + size_t(o) * config_.maxBlockSize;
    for (int b = 0; b < kNumBuses; ++b) busGain_[b] = busGainCurrent_[b] = 1.0f;
    applyDefaultRouting();
}

Engine::~Engine() {
    Command c;
    while (commands_.pop(c))
        if (c.type == CmdType::SetSong) delete c.song;
    delete song_;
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
    auto mono = [&](int bus, int out) { route(bus, 0, out) = 0.5f; route(bus, 1, out) = 0.5f; };
    auto stereo = [&](int bus, int l, int r) { route(bus, 0, l) = 1.0f; route(bus, 1, r) = 1.0f; };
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

// ---------------- Thread de controle ----------------

bool Engine::setSong(std::unique_ptr<Song> song) {
    if (!song) return false;
    song->finalize();
    Command c;
    c.type = CmdType::SetSong;
    c.song = song.get();
    if (!send(c)) return false;
    song.release();
    return true;
}
bool Engine::play() { Command c; c.type = CmdType::Play; return send(c); }
bool Engine::pause() { Command c; c.type = CmdType::Pause; return send(c); }
bool Engine::seek(int64_t frame) { Command c; c.type = CmdType::Seek; c.frame = frame; return send(c); }
bool Engine::jumpToSection(int s, Quantize q) { Command c; c.type = CmdType::Jump; c.a = s; c.quantize = q; return send(c); }
bool Engine::setLoopSection(bool e) { Command c; c.type = CmdType::Loop; c.a = e; return send(c); }
bool Engine::setStopAtSectionEnd(bool e) { Command c; c.type = CmdType::StopAtEnd; c.a = e; return send(c); }
bool Engine::setStemGain(int s, float g) { Command c; c.type = CmdType::StemGain; c.a = s; c.value = g; return send(c); }
bool Engine::setStemMute(int s, bool m) { Command c; c.type = CmdType::StemMute; c.a = s; c.b = m; return send(c); }
bool Engine::setBusGain(int b, float g) { Command c; c.type = CmdType::BusGain; c.a = b; c.value = g; return send(c); }
bool Engine::setRoute(int bus, int ch, int out, float g) {
    Command c; c.type = CmdType::Route; c.a = bus; c.b = ch; c.c = out; c.value = g; return send(c);
}
bool Engine::clearRoutes(int bus) { Command c; c.type = CmdType::ClearRoutes; c.a = bus; return send(c); }
bool Engine::routeStereo(int bus, int l, int r) {
    return clearRoutes(bus) && setRoute(bus, 0, l, 1.0f) && setRoute(bus, 1, r, 1.0f);
}
bool Engine::routeMono(int bus, int out) {
    return clearRoutes(bus) && setRoute(bus, 0, out, 0.5f) && setRoute(bus, 1, out, 0.5f);
}

void Engine::collectGarbage() {
    Song* s = nullptr;
    while (retired_.pop(s)) delete s;
}

// ---------------- Thread de áudio ----------------

void Engine::applyCommand(const Command& c) {
    switch (c.type) {
        case CmdType::SetSong:
            if (song_ && !retired_.push(song_)) {
                // Fila de descarte cheia: melhor vazar do que alocar/liberar aqui.
            }
            song_ = c.song;
            pos_ = 0;
            playing_ = loopSection_ = stopAtSectionEnd_ = jumpPending_ = false;
            break;
        case CmdType::Play: playing_ = song_ != nullptr; break;
        case CmdType::Pause: playing_ = false; break;
        case CmdType::Seek:
            pos_ = std::max<int64_t>(0, c.frame);
            jumpPending_ = false;
            break;
        case CmdType::Jump: {
            if (!song_ || c.a < 0 || c.a >= int(song_->sections.size())) break;
            const int64_t target = song_->sectionStart(c.a);
            int64_t at = pos_;
            if (playing_) {
                const double fpb = song_->framesPerBeat();
                switch (c.quantize) {
                    case Quantize::Immediate: at = pos_; break;
                    case Quantize::NextBeat: {
                        int64_t k = int64_t(std::floor(double(pos_) / fpb)) + 1;
                        while (song_->beatToFrame(k - 1) > pos_) --k;
                        at = song_->beatToFrame(k);
                        break;
                    }
                    case Quantize::NextBar: {
                        const int bpb = song_->beatsPerBar;
                        int64_t bar = int64_t(std::floor(double(pos_) / (fpb * bpb))) + 1;
                        while (song_->beatToFrame((bar - 1) * bpb) > pos_) --bar;
                        at = song_->beatToFrame(bar * bpb);
                        break;
                    }
                    case Quantize::SectionEnd: {
                        const int s = song_->sectionAt(pos_);
                        at = s >= 0 ? song_->sectionEnd(s) : pos_;
                        break;
                    }
                }
            }
            if (!playing_ || at <= pos_) {
                pos_ = target;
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
        case CmdType::StemGain:
            if (song_ && c.a >= 0 && c.a < int(song_->stems.size())) song_->stems[c.a].gain = std::max(0.0f, c.value);
            break;
        case CmdType::StemMute:
            if (song_ && c.a >= 0 && c.a < int(song_->stems.size())) song_->stems[c.a].muted = c.b != 0;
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
    Boundary best{kNever, Event::None};
    auto consider = [&](int64_t f, Event e) {
        if (f < best.frame) best = {f, e};  // empate: vence quem foi considerado primeiro
    };
    if (jumpPending_) consider(jumpAt_, Event::Jump);
    const int s = song_->sectionAt(pos_);
    if (s >= 0) {
        if (stopAtSectionEnd_) consider(song_->sectionEnd(s), Event::StopAtEnd);
        if (loopSection_) consider(song_->sectionEnd(s), Event::Loop);
    }
    consider(song_->lengthFrames, Event::SongEnd);
    return best;
}

void Engine::handleEvent(Event e) {
    switch (e) {
        case Event::Jump:
            pos_ = jumpTarget_;
            jumpPending_ = false;
            break;
        case Event::StopAtEnd:
            playing_ = false;
            stopAtSectionEnd_ = false;
            break;
        case Event::Loop: {
            const int s = song_->sectionAt(pos_ - 1);
            if (s >= 0) pos_ = song_->sectionStart(s);
            break;
        }
        case Event::SongEnd: playing_ = false; break;
        case Event::None: break;
    }
}

void Engine::renderSegment(int offset, int n) {
    const int maxB = config_.maxBlockSize;
    auto busPtr = [&](int bus, int ch) { return busBuffers_.data() + (size_t(bus) * 2 + size_t(ch)) * maxB + offset; };

    // Stems
    for (auto& stem : song_->stems) {
        const float target = stem.muted ? 0.0f : stem.gain;
        const float start = stem.currentGain;
        stem.currentGain = target;
        if (start == 0.0f && target == 0.0f) continue;
        const int bus = (stem.bus >= 0 && stem.bus < kNumBuses) ? stem.bus : BusBand;
        float* L = busPtr(bus, 0);
        float* R = busPtr(bus, 1);
        const int64_t len = stem.numFrames();
        const float step = (target - start) / float(n);
        const float* data = stem.samples.data();
        for (int i = 0; i < n; ++i) {
            const int64_t f = pos_ + i;
            if (f >= len) break;
            const float g = start + step * float(i + 1);
            if (stem.numChannels == 1) {
                const float v = data[f] * g;
                L[i] += v;
                R[i] += v;
            } else {
                L[i] += data[f * 2] * g;
                R[i] += data[f * 2 + 1] * g;
            }
        }
    }

    // Click: senoide curta com decaimento; acento (tom mais agudo) no tempo 1.
    {
        float* L = busPtr(BusClick, 0);
        float* R = busPtr(BusClick, 1);
        const double fpb = song_->framesPerBeat();
        const double sr = song_->sampleRate;
        const int64_t clickLen = int64_t(sr * 0.04);
        for (int i = 0; i < n; ++i) {
            const int64_t f = pos_ + i;
            int64_t k = int64_t(std::floor(double(f) / fpb));
            while (song_->beatToFrame(k) > f) --k;
            while (song_->beatToFrame(k + 1) <= f) ++k;
            const int64_t d = f - song_->beatToFrame(k);
            if (d >= clickLen) continue;
            const bool accent = (k % song_->beatsPerBar) == 0;
            const double freq = accent ? 1600.0 : 1000.0;
            const double t = double(d) / sr;
            const float v = float(std::sin(2.0 * kPi * freq * t) * std::exp(-t / 0.01) * 0.6);
            L[i] += v;
            R[i] += v;
        }
    }
}

void Engine::processBlock(float* const* outputs, int n) {
    Command c;
    while (commands_.pop(c)) applyCommand(c);

    const int maxB = config_.maxBlockSize;
    std::fill(busBuffers_.begin(), busBuffers_.end(), 0.0f);

    int done = 0;
    int guard = 0;
    while (done < n && playing_ && song_) {
        const Boundary b = nextBoundary();
        if (b.frame <= pos_) {
            handleEvent(b.event);
            if (++guard > 64) break;  // proteção contra laço infinito
            continue;
        }
        const int seg = int(std::min<int64_t>(n - done, b.frame - pos_));
        renderSegment(done, seg);
        pos_ += seg;
        done += seg;
        if (pos_ == b.frame) handleEvent(b.event);
    }

    // Ganho dos barramentos com rampa (sem estalos) e mixagem pela matriz.
    for (int o = 0; o < config_.numOutputs; ++o) std::memset(outputs[o], 0, sizeof(float) * size_t(n));
    for (int bus = 0; bus < kNumBuses; ++bus) {
        const float g0 = busGainCurrent_[bus], g1 = busGain_[bus];
        busGainCurrent_[bus] = g1;
        if (g0 == 0.0f && g1 == 0.0f) continue;
        const float step = (g1 - g0) / float(n);
        for (int ch = 0; ch < 2; ++ch) {
            const float* src = busBuffers_.data() + (size_t(bus) * 2 + size_t(ch)) * maxB;
            for (int o = 0; o < config_.numOutputs; ++o) {
                const float r = route(bus, ch, o);
                if (r == 0.0f) continue;
                float* dst = outputs[o];
                for (int i = 0; i < n; ++i) dst[i] += src[i] * r * (g0 + step * float(i + 1));
            }
        }
    }

    position_.store(pos_, std::memory_order_relaxed);
    playingPub_.store(playing_, std::memory_order_relaxed);
    sectionPub_.store(song_ ? song_->sectionAt(pos_) : -1, std::memory_order_relaxed);
}

void Engine::process(float* const* outputs, int numFrames) {
    float* ptrs[64];
    const int nOut = std::min(config_.numOutputs, 64);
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
        float* dst = output + size_t(done) * nOut;
        for (int i = 0; i < n; ++i)
            for (int o = 0; o < nOut; ++o) dst[size_t(i) * nOut + o] = scratchPtrs_[o][i];
        done += n;
    }
}

}  // namespace palco
