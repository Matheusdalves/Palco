#include "palco/AudioFile.h"

#include <algorithm>
#include <cstring>
#include <filesystem>

#include "miniaudio.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace palco {

namespace {

fs::path pathFromUtf8(const std::string& s) {
#if defined(__cpp_char8_t)
    return fs::path(std::u8string(s.begin(), s.end()));
#else
    return fs::u8path(s);
#endif
}

// Arquivo mapeado somente leitura. Liberado quando o último shared_ptr some.
struct Mapping {
    const uint8_t* base = nullptr;
    uint64_t size = 0;
#ifdef _WIN32
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE map = nullptr;
#endif
    ~Mapping() {
#ifdef _WIN32
        if (base) UnmapViewOfFile(base);
        if (map) CloseHandle(map);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
#else
        if (base) munmap(const_cast<uint8_t*>(base), size_t(size));
#endif
    }
};

std::shared_ptr<Mapping> mapFile(const fs::path& path) {
    auto m = std::make_shared<Mapping>();
#ifdef _WIN32
    m->file = CreateFileW(path.wstring().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (m->file == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(m->file, &size) || size.QuadPart == 0) return nullptr;
    m->size = uint64_t(size.QuadPart);
    m->map = CreateFileMappingW(m->file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!m->map) return nullptr;
    m->base = static_cast<const uint8_t*>(MapViewOfFile(m->map, FILE_MAP_READ, 0, 0, 0));
#else
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return nullptr;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size == 0) { close(fd); return nullptr; }
    m->size = uint64_t(st.st_size);
    void* p = mmap(nullptr, size_t(m->size), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return nullptr;
    m->base = static_cast<const uint8_t*>(p);
#endif
    return m->base ? m : nullptr;
}

uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t rd32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

// Interpreta o cabeçalho WAV. Retorna false se não for um formato que dá para mapear.
bool parseWav(const std::shared_ptr<Mapping>& m, StemAudio& a) {
    const uint8_t* p = m->base;
    const uint64_t n = m->size;
    if (n < 12 || std::memcmp(p, "RIFF", 4) != 0 || std::memcmp(p + 8, "WAVE", 4) != 0) return false;
    uint16_t fmtTag = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    bool haveFmt = false, haveData = false;
    struct Cue { uint32_t id; uint32_t frame; };
    std::vector<Cue> cues;
    std::vector<std::pair<uint32_t, std::string>> labels;
    uint64_t pos = 12;
    while (pos + 8 <= n) {
        const uint8_t* c = p + pos;
        uint64_t size = rd32(c + 4);
        const uint64_t body = pos + 8;
        if (std::memcmp(c, "fmt ", 4) == 0 && size >= 16 && body + 16 <= n) {
            fmtTag = rd16(p + body);
            channels = rd16(p + body + 2);
            rate = rd32(p + body + 4);
            bits = rd16(p + body + 14);
            if (fmtTag == 0xFFFE && size >= 26 && body + 26 <= n) fmtTag = rd16(p + body + 24);  // WAVE_FORMAT_EXTENSIBLE
            haveFmt = true;
        } else if (std::memcmp(c, "data", 4) == 0 && haveFmt && !haveData) {
            const bool open = size == 0xFFFFFFFFu || body + size > n;  // gravado sem fechar o cabeçalho
            if (open) size = n - body;
            if (channels == 0 || rate == 0) return false;
            if (fmtTag == 1 && bits == 16) a.format = StemAudio::Format::Int16;
            else if (fmtTag == 1 && bits == 24) a.format = StemAudio::Format::Int24;
            else if (fmtTag == 1 && bits == 32) a.format = StemAudio::Format::Int32;
            else if (fmtTag == 3 && bits == 32) a.format = StemAudio::Format::Float32;
            else return false;
            a.channels = channels;
            a.sampleRate = rate;
            a.frames = int64_t(size / (uint64_t(channels) * uint64_t(bits / 8)));
            a.data = p + body;
            a.mapping = m;
            haveData = true;
            if (open) break;
        } else if (std::memcmp(c, "cue ", 4) == 0 && size >= 4 && body + size <= n) {
            // Pontos de 24 bytes: id, posição, "data", início do chunk, início do bloco, offset em amostras.
            const uint32_t count = rd32(p + body);
            for (uint32_t i = 0; i < count && 4 + uint64_t(i + 1) * 24 <= size; ++i) {
                const uint8_t* q = p + body + 4 + uint64_t(i) * 24;
                cues.push_back({rd32(q), rd32(q + 20)});
            }
        } else if (std::memcmp(c, "LIST", 4) == 0 && size >= 4 && body + size <= n && std::memcmp(p + body, "adtl", 4) == 0) {
            uint64_t q = body + 4;
            while (q + 8 <= body + size) {
                const uint32_t sub = rd32(p + q + 4);
                if (q + 8 + sub > body + size) break;
                if ((std::memcmp(p + q, "labl", 4) == 0 || std::memcmp(p + q, "note", 4) == 0) && sub >= 4) {
                    const char* txt = reinterpret_cast<const char*>(p + q + 12);
                    size_t len = sub - 4;
                    while (len > 0 && txt[len - 1] == 0) --len;
                    if (std::memcmp(p + q, "labl", 4) == 0) labels.push_back({rd32(p + q + 8), std::string(txt, len)});
                }
                q += 8 + sub + (sub & 1);
            }
        }
        pos = body + size + (size & 1);  // chunks têm tamanho par
    }
    if (!haveData) return false;
    std::sort(cues.begin(), cues.end(), [](const Cue& x, const Cue& y) { return x.frame < y.frame; });
    for (const Cue& cue : cues) {
        if (int64_t(cue.frame) >= a.frames) continue;
        std::string label;
        for (const auto& l : labels)
            if (l.first == cue.id) label = l.second;
        a.markers.push_back({int64_t(cue.frame), label});
    }
    return a.frames > 0;
}

}  // namespace

std::shared_ptr<const StemAudio> openAudioFile(const std::string& path, double decodeRate, std::string& error) {
    const fs::path file = pathFromUtf8(path);
    std::string ext = file.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });

    if (ext == ".wav") {
        if (auto m = mapFile(file)) {
            auto a = std::make_shared<StemAudio>();
            if (parseWav(m, *a)) return a;
        }
    }

    // MP3, FLAC e WAV incomuns: decodifica para float na taxa do Engine.
    auto a = std::make_shared<StemAudio>();
    auto open = [&](ma_decoder* dec, ma_uint32 channels) {
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, channels, ma_uint32(decodeRate));
#ifdef _WIN32
        return ma_decoder_init_file_w(file.wstring().c_str(), &cfg, dec) == MA_SUCCESS;
#else
        return ma_decoder_init_file(file.string().c_str(), &cfg, dec) == MA_SUCCESS;
#endif
    };
    ma_decoder dec;
    if (!open(&dec, 0)) {
        error = "não consegui abrir " + path;
        return nullptr;
    }
    if (dec.outputChannels > 2) {
        ma_decoder_uninit(&dec);
        if (!open(&dec, 2)) {
            error = "não consegui abrir " + path;
            return nullptr;
        }
    }
    a->channels = int(dec.outputChannels);
    a->sampleRate = decodeRate;
    a->format = StemAudio::Format::Float32;
    ma_uint64 total = 0;
    if (ma_decoder_get_length_in_pcm_frames(&dec, &total) == MA_SUCCESS && total > 0)
        a->owned.reserve(size_t(total) * size_t(a->channels));
    std::vector<float> chunk(4096 * size_t(a->channels));
    for (;;) {
        ma_uint64 read = 0;
        ma_decoder_read_pcm_frames(&dec, chunk.data(), 4096, &read);
        if (read == 0) break;
        a->owned.insert(a->owned.end(), chunk.begin(), chunk.begin() + std::ptrdiff_t(read * ma_uint64(a->channels)));
    }
    ma_decoder_uninit(&dec);
    a->frames = int64_t(a->owned.size()) / a->channels;
    a->data = reinterpret_cast<const uint8_t*>(a->owned.data());
    if (a->frames == 0) {
        error = "arquivo sem áudio: " + path;
        return nullptr;
    }
    return a;
}

std::vector<float> readFrames(const StemAudio& a, int64_t maxFrames) {
    const int64_t n = std::min(a.frames, maxFrames);
    std::vector<float> out(size_t(n) * size_t(a.channels));
    for (int64_t f = 0; f < n; ++f)
        for (int c = 0; c < a.channels; ++c) out[size_t(f) * size_t(a.channels) + size_t(c)] = a.sample(f, c);
    return out;
}

void releasePages(const StemAudio& a, int64_t fromFrame, int64_t toFrame) {
    if (!a.memoryMapped()) return;
    fromFrame = std::clamp<int64_t>(fromFrame, 0, a.frames);
    toFrame = std::clamp<int64_t>(toFrame, 0, a.frames);
    if (toFrame <= fromFrame) return;
    const size_t frameBytes = size_t(a.channels) * size_t(a.bytesPerSample());
    const uintptr_t page = 4096;
    // Só páginas inteiras dentro do trecho (arredonda o começo para cima e o fim para baixo).
    const uintptr_t begin = (reinterpret_cast<uintptr_t>(a.data) + size_t(fromFrame) * frameBytes + page - 1) & ~(page - 1);
    const uintptr_t end = (reinterpret_cast<uintptr_t>(a.data) + size_t(toFrame) * frameBytes) & ~(page - 1);
    if (end <= begin) return;
#ifdef _WIN32
    // Em páginas que não estão travadas, VirtualUnlock tira as páginas do
    // conjunto de trabalho do processo (o "erro" que ela devolve é esperado).
    VirtualUnlock(reinterpret_cast<void*>(begin), size_t(end - begin));
#else
    madvise(reinterpret_cast<void*>(begin), size_t(end - begin), MADV_DONTNEED);
#endif
}

}  // namespace palco
