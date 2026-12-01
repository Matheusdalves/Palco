#include "palco/Speech.h"
#include "palco/SongLoader.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

#ifdef PALCO_HAS_SPEECH
#include "whisper.h"
#endif

namespace palco {

#ifdef PALCO_HAS_SPEECH

namespace {
// Vocabulário das guias, em português e inglês: ajuda o modelo a acertar palavras curtas.
const char* kPrompt =
    "Chorus, Verse, Pre-Chorus, Refrain, Bridge, Interlude, Breakdown, Turnaround, A cappella, Intro, Tag, Outro, Ending. "
    "Refrão, Verso, Pré-refrão, Ponte, Instrumental, Interlúdio, Intro, A capela, Final.";

void quietLog(enum ggml_log_level, const char*, void*) {}
}  // namespace

struct SpeechRecognizer::Impl {
    whisper_context* ctx = nullptr;
    std::mutex mutex;
    ~Impl() {
        if (ctx) whisper_free(ctx);
    }
    std::string run(const std::vector<float>& pcm16k, const char* language) {
        whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
        p.n_threads = int(std::clamp(std::thread::hardware_concurrency(), 1u, 8u));
        // Falas curtas: poucas palavras, sem novas tentativas com temperatura maior
        // (cada tentativa repete a decodificação e era o que deixava tudo lento).
        p.max_tokens = 8;
        p.temperature = 0.0f;
        p.temperature_inc = 0.0f;
        p.greedy.best_of = 1;
        p.language = language;
        p.translate = false;
        p.no_context = true;
        p.no_timestamps = true;
        p.single_segment = true;
        p.print_progress = false;
        p.print_realtime = false;
        p.print_special = false;
        p.print_timestamps = false;
        p.suppress_blank = true;
        p.initial_prompt = kPrompt;
        p.abort_callback = [](void*) { return importCancelled(); };  // fechar o programa interrompe
        // Trechos curtos: contexto de áudio menor deixa o codificador muito mais rápido.
        const double seconds = double(pcm16k.size()) / 16000.0;
        p.audio_ctx = std::min(1500, int(std::ceil(seconds / 30.0 * 1500.0)) + 32);
        if (whisper_full(ctx, p, pcm16k.data(), int(pcm16k.size())) != 0) return "";
        std::string text;
        for (int i = 0; i < whisper_full_n_segments(ctx); ++i) text += whisper_full_get_segment_text(ctx, i);
        return text;
    }
};

std::unique_ptr<SpeechRecognizer> SpeechRecognizer::open(const std::string& modelPath, std::string& error) {
    whisper_log_set(quietLog, nullptr);
    whisper_context_params cp = whisper_context_default_params();
    cp.use_gpu = false;
    // Lê o arquivo nós mesmos: caminhos com acento funcionam no Windows.
    std::vector<char> bytes;
    {
#if defined(__cpp_char8_t)
        const std::filesystem::path file(std::u8string(modelPath.begin(), modelPath.end()));
#else
        const std::filesystem::path file = std::filesystem::u8path(modelPath);
#endif
        std::ifstream in(file, std::ios::binary);
        if (in) bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    whisper_context* ctx = bytes.empty() ? nullptr : whisper_init_from_buffer_with_params(bytes.data(), bytes.size(), cp);
    if (!ctx) {
        error = "não consegui abrir o modelo de voz " + modelPath;
        return nullptr;
    }
    std::unique_ptr<SpeechRecognizer> r(new SpeechRecognizer());
    r->impl_ = std::make_unique<Impl>();
    r->impl_->ctx = ctx;
    return r;
}

bool SpeechRecognizer::available() { return true; }

std::vector<std::string> SpeechRecognizer::transcribe(const StemAudio& a, const std::vector<GuideCue>& cues) {
    std::vector<std::string> out;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const int ch = std::min(a.channels, 2);
    for (const GuideCue& c : cues) {
        if (importCancelled()) break;
        // Um pouco de folga antes e depois, em 16 kHz mono (interpolação linear).
        const int64_t from = std::max<int64_t>(0, c.start - int64_t(a.sampleRate * 0.15));
        const int64_t to = std::min<int64_t>({a.frames, c.end + int64_t(a.sampleRate * 0.25),
                                              from + int64_t(a.sampleRate * 3.0)});
        std::vector<float> pcm;
        const double step = a.sampleRate / 16000.0;
        for (double pos = double(from); pos < double(to - 1); pos += step) {
            const int64_t i0 = int64_t(pos);
            const float fr = float(pos - double(i0));
            float v = 0.0f;
            for (int k = 0; k < ch; ++k) v += a.sample(i0, k) * (1.0f - fr) + a.sample(i0 + 1, k) * fr;
            pcm.push_back(v / float(ch));
        }
        // Normaliza o volume e completa até 1 s (o modelo não gosta de trechos muito curtos).
        float peak = 0.0f;
        for (float v : pcm) peak = std::max(peak, std::fabs(v));
        if (peak > 0.0f)
            for (float& v : pcm) v *= 0.7f / peak;
        if (pcm.size() < 16000) pcm.resize(16000, 0.0f);
        // Primeiro em português; se não virar nome de seção, tenta em inglês.
        std::string text = impl_->run(pcm, "pt");
        if (sectionNameFromText(text).empty()) {
            const std::string en = impl_->run(pcm, "en");
            if (!sectionNameFromText(en).empty()) text = en;
        }
        out.push_back(text);
    }
    return out;
}

#else  // sem reconhecimento de voz neste build

struct SpeechRecognizer::Impl {};
std::unique_ptr<SpeechRecognizer> SpeechRecognizer::open(const std::string&, std::string& error) {
    error = "este build não tem reconhecimento de voz";
    return nullptr;
}
bool SpeechRecognizer::available() { return false; }
std::vector<std::string> SpeechRecognizer::transcribe(const StemAudio&, const std::vector<GuideCue>& cues) {
    return std::vector<std::string>(cues.size());
}

#endif

SpeechRecognizer::~SpeechRecognizer() = default;

}  // namespace palco
