#pragma once
// Mantém no cache do sistema o trecho do disco que vai tocar em seguida.
//
// Os WAV são lidos direto do disco (memória mapeada). Se a thread de áudio
// tocar um pedaço que ainda não foi lido, ela teria de esperar o disco e o som
// falharia. Esta thread lê antes: os próximos segundos da música atual, o
// começo da próxima música e o começo de cada seção (para pulos sem falha);
// na guia, também os 2 compassos antes de cada seção (o aviso tocado antes do pulo).
// Também devolve ao sistema o que já tocou (mais de 10 s atrás) e a música
// anterior depois da transição, para a memória não crescer durante o culto.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "palco/Engine.h"

namespace palco {

class Prefetcher {
public:
    explicit Prefetcher(const Engine& engine);
    ~Prefetcher();
    // Chame sempre que mandar uma setlist nova ao Engine, com as mesmas músicas.
    void setSongs(const std::vector<const Song*>& songs);

private:
    // Trecho de um arquivo usado pela música: stem comum (o arquivo todo) ou pedaço de medley.
    struct StemRef {
        std::shared_ptr<const StemAudio> audio;
        double rate;
        bool guide;
        int64_t dst = 0, len = INT64_MAX / 4;  // frames do motor cobertos
        double src = 0;                         // frame do arquivo em dst
        // frames do arquivo para o intervalo [a, b) do motor (vazio se não cobre)
        bool map(int64_t a, int64_t b, int64_t& fa, int64_t& fb) const {
            a = std::max(a, dst);
            b = std::min(b, dst + len);
            if (b <= a) return false;
            fa = int64_t(src + double(a - dst) * rate);
            fb = int64_t(src + double(b - dst) * rate) + 1;
            return true;
        }
    };
    struct SongRef {
        std::vector<StemRef> stems;
        std::vector<int64_t> sectionStarts;
        double sampleRate;
        int64_t guideLead;  // guia: os 2 compassos antes de cada seção (o aviso, tocado antes de um pulo)
    };
    void run();
    static void touch(const StemAudio& a, int64_t fromFrame, int64_t toFrame);
    // Libera [from, to) em quadros do motor, sem mexer no começo das seções.
    static void release(const SongRef& s, int64_t from, int64_t to);

    const Engine& engine_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::shared_ptr<const std::vector<SongRef>> songs_;
    bool stop_ = false;
    std::thread thread_;
};

}  // namespace palco
