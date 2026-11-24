#pragma once
// Mantém no cache do sistema o trecho do disco que vai tocar em seguida.
//
// Os WAV são lidos direto do disco (memória mapeada). Se a thread de áudio
// tocar um pedaço que ainda não foi lido, ela teria de esperar o disco e o som
// falharia. Esta thread lê antes: os próximos segundos da música atual, o
// começo da próxima música e o começo de cada seção (para pulos sem falha).
#include <atomic>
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
    struct StemRef { std::shared_ptr<const StemAudio> audio; double rate; };
    struct SongRef { std::vector<StemRef> stems; std::vector<int64_t> sectionStarts; double sampleRate; };
    void run();
    static void touch(const StemAudio& a, int64_t fromFrame, int64_t toFrame);

    const Engine& engine_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::shared_ptr<const std::vector<SongRef>> songs_;
    bool stop_ = false;
    std::thread thread_;
};

}  // namespace palco
