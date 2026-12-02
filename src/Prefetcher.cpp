#include "palco/Prefetcher.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "palco/AudioFile.h"

namespace palco {

Prefetcher::Prefetcher(const Engine& engine) : engine_(engine), thread_([this] { run(); }) {}

Prefetcher::~Prefetcher() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
}

void Prefetcher::setSongs(const std::vector<const Song*>& songs) {
    auto list = std::make_shared<std::vector<SongRef>>();
    for (const Song* s : songs) {
        SongRef r;
        r.sampleRate = s->sampleRate;
        r.guideLead = std::llround(2.0 * s->framesPerBar());
        for (const auto& st : s->stems) {
            if (st.audio && st.audio->memoryMapped()) r.stems.push_back({st.audio, st.rate, st.bus == BusGuide});
            for (const auto& pc : st.pieces)  // medley: cada pedaço lê um trecho de um arquivo
                if (pc.audio && pc.audio->memoryMapped()) {
                    StemRef ref{pc.audio, pc.rate, st.bus == BusGuide};
                    ref.dst = pc.dst;
                    ref.len = pc.len;
                    ref.src = pc.src;
                    r.stems.push_back(ref);
                }
        }
        for (int i = 0; i < int(s->sections.size()); ++i) r.sectionStarts.push_back(s->sectionStart(i));
        list->push_back(std::move(r));
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        songs_ = std::move(list);
    }
    cv_.notify_all();
}

// Lê um byte por página (4 KB): o sistema carrega a página do disco e a mantém em cache.
void Prefetcher::touch(const StemAudio& a, int64_t from, int64_t to) {
    from = std::clamp<int64_t>(from, 0, a.frames);
    to = std::clamp<int64_t>(to, 0, a.frames);
    if (to <= from) return;
    const size_t frameBytes = size_t(a.channels) * size_t(a.bytesPerSample());
    const volatile uint8_t* p = a.data;
    const size_t begin = size_t(from) * frameBytes, end = size_t(to) * frameBytes;
    uint8_t sink = 0;
    for (size_t off = begin; off < end; off += 4096) sink ^= p[off];
    sink ^= p[end - 1];
    (void)sink;
}

void Prefetcher::release(const SongRef& s, int64_t from, int64_t to) {
    // Trechos protegidos: começo da música e de cada seção, que a leitura
    // antecipada mantém prontos para pulos (na guia, desde o aviso antes da seção).
    const int64_t back = int64_t(s.sampleRate * 0.25), secLen = int64_t(s.sampleRate * 2);
    for (const bool guide : {false, true}) {
        std::vector<std::pair<int64_t, int64_t>> keep{{0, int64_t(s.sampleRate * 4)}};
        for (int64_t st : s.sectionStarts) keep.push_back({st - back - (guide ? s.guideLead : 0), st + secLen});
        std::sort(keep.begin(), keep.end());
        auto drop = [&](int64_t a, int64_t b) {
            for (const auto& st : s.stems)
                if (int64_t fa = 0, fb = 0; st.guide == guide && st.map(a, b, fa, fb)) releasePages(*st.audio, fa, fb);
        };
        int64_t cur = from;
        for (const auto& k : keep) {
            if (k.second <= cur) continue;
            if (k.first >= to) break;
            if (k.first > cur) drop(cur, k.first);
            cur = std::max(cur, k.second);
        }
        if (cur < to) drop(cur, to);
    }
}

void Prefetcher::run() {
    using namespace std::chrono;
    auto lastSections = steady_clock::now() - seconds(10);
    std::shared_ptr<const std::vector<SongRef>> songs;
    int lastSong = -2;
    int64_t releasedUpTo = 0;  // na música atual, o que já foi devolvido
    int previous = -1;         // música anterior, a liberar depois da transição
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait_for(lock, milliseconds(15));
            if (stop_) return;
            if (songs_ != songs) { songs = songs_; lastSong = -2; previous = -1; releasedUpTo = 0; }
        }
        if (!songs || songs->empty()) continue;
        const int cur = engine_.currentSong();
        if (cur < 0 || cur >= int(songs->size())) continue;
        const SongRef& s = (*songs)[size_t(cur)];
        const int64_t pos = engine_.positionFrames();
        const int64_t back = int64_t(s.sampleRate * 0.25), ahead = int64_t(s.sampleRate * 4);

        // Trecho à frente da música atual.
        for (const auto& st : s.stems)
            if (int64_t fa = 0, fb = 0; st.map(pos - back, pos + ahead, fa, fb)) touch(*st.audio, fa, fb);

        // A cada meio segundo (ou ao trocar de música): começo das seções e da próxima música.
        const auto now = steady_clock::now();
        if (cur != lastSong || now - lastSections > milliseconds(500)) {
            if (cur != lastSong) {
                if (lastSong >= 0 && lastSong < int(songs->size())) previous = lastSong;
                releasedUpTo = 0;
            }
            lastSong = cur;

            // Devolve o que tocou há mais de 10 s, em blocos de pelo menos 5 s.
            const int64_t keepBehind = int64_t(s.sampleRate * 10), chunk = int64_t(s.sampleRate * 5);
            if (pos < releasedUpTo) releasedUpTo = std::max<int64_t>(0, pos - keepBehind);  // voltou atrás
            if (pos - keepBehind >= releasedUpTo + chunk) {
                release(s, releasedUpTo, pos - keepBehind);
                releasedUpTo = pos - keepBehind;
            }
            // A música anterior inteira, quando a transição acabou.
            if (previous >= 0 && previous != cur && !engine_.isCrossfading()) {
                const SongRef& p = (*songs)[size_t(previous)];
                int64_t len = 0;
                for (const auto& st : p.stems) len = std::max(len, std::min(st.dst + st.len, int64_t(double(st.audio->frames) / st.rate) + 1));
                release(p, 0, len);
                previous = -1;
            }
            lastSections = now;
            const int64_t secLen = int64_t(s.sampleRate * 2);
            for (int64_t start : s.sectionStarts)
                for (const auto& st : s.stems)
                    if (int64_t fa = 0, fb = 0; st.map(start - back - (st.guide ? s.guideLead : 0), start + secLen, fa, fb)) touch(*st.audio, fa, fb);
            if (cur + 1 < int(songs->size())) {
                const SongRef& n = (*songs)[size_t(cur + 1)];
                for (const auto& st : n.stems)
                    if (int64_t fa = 0, fb = 0; st.map(0, int64_t(n.sampleRate * 4), fa, fb)) touch(*st.audio, fa, fb);
            }
        }
    }
}

}  // namespace palco
