#include "palco/Prefetcher.h"

#include <algorithm>
#include <chrono>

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
        for (const auto& st : s->stems)
            if (st.audio && st.audio->memoryMapped()) r.stems.push_back({st.audio, st.rate});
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

void Prefetcher::run() {
    using namespace std::chrono;
    auto lastSections = steady_clock::now() - seconds(10);
    std::shared_ptr<const std::vector<SongRef>> songs;
    int lastSong = -2;
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait_for(lock, milliseconds(15));
            if (stop_) return;
            if (songs_ != songs) { songs = songs_; lastSong = -2; }
        }
        if (!songs || songs->empty()) continue;
        const int cur = engine_.currentSong();
        if (cur < 0 || cur >= int(songs->size())) continue;
        const SongRef& s = (*songs)[size_t(cur)];
        const int64_t pos = engine_.positionFrames();
        const int64_t back = int64_t(s.sampleRate * 0.25), ahead = int64_t(s.sampleRate * 4);

        // Trecho à frente da música atual.
        for (const auto& st : s.stems)
            touch(*st.audio, int64_t(double(pos - back) * st.rate), int64_t(double(pos + ahead) * st.rate));

        // A cada meio segundo (ou ao trocar de música): começo das seções e da próxima música.
        const auto now = steady_clock::now();
        if (cur != lastSong || now - lastSections > milliseconds(500)) {
            lastSong = cur;
            lastSections = now;
            const int64_t secLen = int64_t(s.sampleRate * 2);
            for (int64_t start : s.sectionStarts)
                for (const auto& st : s.stems)
                    touch(*st.audio, int64_t(double(start - back) * st.rate), int64_t(double(start + secLen) * st.rate));
            if (cur + 1 < int(songs->size())) {
                const SongRef& n = (*songs)[size_t(cur + 1)];
                for (const auto& st : n.stems) touch(*st.audio, 0, int64_t(n.sampleRate * 4 * st.rate));
            }
        }
    }
}

}  // namespace palco
