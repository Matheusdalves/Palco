#include "palco/SongLoader.h"
#include "palco/AbletonSet.h"
#include "palco/Medley.h"
#include <map>
#include <sstream>

#include <atomic>
#include <mutex>
#include <thread>

#include "palco/Speech.h"

#include <algorithm>
#include <set>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

#include "miniaudio.h"
#include "palco/AudioFile.h"
#include "palco/Import.h"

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

std::string utf8(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

// Lê um token, aceitando "texto com espaços" entre aspas.
bool readToken(std::istream& in, std::string& out) {
    out.clear();
    in >> std::ws;
    if (in.peek() == '"') {
        in.get();
        std::getline(in, out, '"');
        return true;
    }
    return bool(in >> out);
}

std::string quoteIfNeeded(const std::string& s) {
    return s.find(' ') == std::string::npos ? s : "\"" + s + "\"";
}

int parseBus(const std::string& s) {
    if (s == "click") return BusClick;
    if (s == "guide" || s == "guia") return BusGuide;
    if (s == "pad") return BusPad;
    return BusBand;
}

const char* busName(int b) {
    switch (b) {
        case BusClick: return "click";
        case BusGuide: return "guide";
        case BusPad: return "pad";
        default: return "band";
    }
}

bool isAudioFile(const fs::path& p) {
    std::string ext = utf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return ext == ".wav" || ext == ".mp3" || ext == ".flac";
}

bool decodeFile(const fs::path& path, double sampleRate, Stem& stem, std::string& error) {
    auto audio = openAudioFile(utf8(path), sampleRate, error);
    if (!audio) return false;
    stem.audio = audio;
    stem.numChannels = std::min(2, audio->channels);
    stem.rate = audio->sampleRate / sampleRate;
    stem.samples.clear();
    return true;
}

// "Luz da Manhã [E] - 72bpm" -> "Luz da Manhã"
std::string cleanTitle(const std::string& name) {
    static const std::regex brackets(R"(\s*[\[\(][^\]\)]*[\]\)])");
    static const std::regex bpm(R"(\s*[-_]?\s*\d{2,3}([\.,]\d+)?\s*[bB][pP][mM])");
    static const std::regex tom(R"(\s*[-_]?\s*([Tt]om|[Kk]ey|[Tt]ono)\s*[:=]?\s*[A-Ga-g][#b]?m?\b)");
    static const std::regex dashKey(R"(\s*[-_]\s*[A-G][#b]?m?\s*$)");
    static const std::regex trailing(R"([\s\-_]+$)");
    std::string t = std::regex_replace(name, brackets, "");
    t = std::regex_replace(t, bpm, "");
    t = std::regex_replace(t, tom, "");
    t = std::regex_replace(t, trailing, "");
    t = std::regex_replace(t, dashKey, "");
    t = std::regex_replace(t, trailing, "");
    return t.empty() ? name : t;
}

// Pastas que só guardam os áudios e não dizem o nome da música (pacote da
// MultiTracks.com: "Música-Álbum-Tom-BPM\MultiTracks\*.wav").
std::string trimSpaces(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t k = 0;
    while (k < s.size() && std::isspace(static_cast<unsigned char>(s[k]))) ++k;
    return s.substr(k);
}

// "#" só abre comentário no começo ou depois de espaço: "key C#  # fonte" fica "key C#".
void stripComment(std::string& line) {
    for (size_t i = 0; i < line.size(); ++i)
        if (line[i] == '#' && (i == 0 || std::isspace(static_cast<unsigned char>(line[i - 1])))) {
            line.resize(i);
            return;
        }
}

bool isGenericFolderName(const std::string& name) {
    std::string n;
    for (char c : name) n += char(std::tolower(static_cast<unsigned char>(c)));
    for (const char* g : {"multitracks", "multitrack", "multi tracks", "stems", "tracks", "audio", "audios", "wav", "wavs", "faixas"})
        if (n == g) return true;
    return false;
}

bool ignoredSubfolder(const std::string& name) {
    return name == "__MACOSX" || name.rfind('.', 0) == 0 || name == "Ableton Project Info" || name == "Samples";
}

bool hasAudioDirectly(const fs::path& dir) {
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_regular_file(ec) && (isAudioFile(e.path()) || e.path().extension() == ".palco") &&
            utf8(e.path().filename()).rfind("._", 0) != 0)
            return true;
    return false;
}

// Acha a pasta com os áudios: desce por pasta dentro de pasta (zip extraído),
// pela subpasta "MultiTracks" do pacote da MultiTracks.com (que vem junto com
// "Ableton Project Info") e, se houver uma cópia repetida dentro, fica com a
// subpasta que já tem os áudios.
fs::path findContentDir(fs::path dir) {
    std::error_code ec;
    for (int depth = 0; depth < 4; ++depth) {
        if (hasAudioDirectly(dir)) break;
        std::vector<fs::path> subdirs;
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (e.is_directory(ec) && !ignoredSubfolder(utf8(e.path().filename()))) subdirs.push_back(e.path());
        std::sort(subdirs.begin(), subdirs.end());
        if (subdirs.size() == 1) {
            dir = subdirs.front();
            continue;
        }
        std::vector<fs::path> withAudio;
        for (const auto& d : subdirs)
            if (hasAudioDirectly(d)) withAudio.push_back(d);
        if (withAudio.empty()) break;
        fs::path pick = withAudio.front();
        for (const auto& d : withAudio)
            if (isGenericFolderName(utf8(d.filename()))) { pick = d; break; }
        if (withAudio.size() > 1 && !isGenericFolderName(utf8(pick.filename()))) break;  // várias músicas: não escolhe
        dir = pick;
    }
    return dir;
}

// Pasta cujo nome vale como nome da música: sobe enquanto o nome for genérico
// ("MultiTracks", "Stems"...), sem passar da pasta escolhida pelo usuário.
fs::path nameDirFor(fs::path content, const fs::path& root) {
    std::error_code ec;
    const fs::path stop = fs::weakly_canonical(root, ec);
    while (isGenericFolderName(utf8(content.filename())) && content.has_parent_path()) {
        if (fs::weakly_canonical(content, ec) == stop) break;
        content = content.parent_path();
    }
    return content;
}

// Projeto do Ableton (.als) na pasta dos áudios ou acima dela, até a pasta escolhida.
fs::path findAbletonSet(fs::path dir, const fs::path& root) {
    std::error_code ec;
    const fs::path stop = fs::weakly_canonical(root, ec);
    for (int up = 0; up < 4; ++up) {
        std::vector<fs::path> found;
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (e.is_regular_file(ec) && e.path().extension() == ".als" && utf8(e.path().filename()).rfind("._", 0) != 0)
                found.push_back(e.path());
        if (!found.empty()) {
            std::sort(found.begin(), found.end());
            return found.front();
        }
        if (fs::weakly_canonical(dir, ec) == stop || !dir.has_parent_path() || dir.parent_path() == dir) break;
        dir = dir.parent_path();
    }
    return {};
}

}  // namespace

std::unique_ptr<Song> loadSongFile(const std::string& path, double sampleRate, std::string& error) {
    const fs::path file = pathFromUtf8(path);
    std::ifstream in(file);
    if (!in) {
        error = "arquivo não encontrado: " + path;
        return nullptr;
    }
    auto song = std::make_unique<Song>();
    song->sampleRate = sampleRate;
    const fs::path dir = file.parent_path();
    double offsetSeconds = 0.0;
    int tempoPct = 0;
    struct MixLine { std::string name; float db; bool mute, solo; };
    std::vector<MixLine> mixLines;
    std::string line;
    int lineNo = 0;
    // itens dos arranjos como estão no arquivo (índice e compasso inicial): resolvidos no fim
    struct RawItem { size_t arr; int index, bar; std::string label; };
    std::vector<RawItem> rawItems;
    while (std::getline(in, line)) {
        ++lineNo;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // "#@revisar_andamento 146.3" / "#@revisar_secoes 3 5": conferir ao abrir (versões
        // antigas leem como comentário).
        if (line.rfind("#@revisar_andamento ", 0) == 0) {
            std::istringstream rs(line.substr(20));
            double v = 0;
            if (rs >> v && v >= 20 && v <= 400) song->tempoReviewBpm = v;
            continue;
        }
        if (line.rfind("#@revisar_secoes", 0) == 0) {
            std::istringstream rs(line.substr(16));
            int n = 0;
            while (rs >> n)
                if (n >= 1) song->reviewSections.push_back(n - 1);
            continue;
        }
        stripComment(line);
        std::istringstream ss(line);
        std::string key;
        if (!(ss >> key)) continue;
        const std::string where = "linha " + std::to_string(lineNo) + ": ";
        if (key == "title") {
            std::getline(ss >> std::ws, song->title);
            song->title = composeAccents(song->title);  // nome estragado por zip ou NFD -> UTF-8 NFC
        } else if (key == "bpm") {
            ss >> song->bpm;
        } else if (key == "beats") {
            ss >> song->beatsPerBar;
        } else if (key == "offset") {
            ss >> offsetSeconds;
        } else if (key == "click") {
            std::string v;
            ss >> v;
            song->generateClick = v != "off";
        } else if (key == "key") {
            std::string k;
            ss >> k;
            song->key = parseKey(k);
            if (song->key < 0) {
                error = where + "tom inválido '" + k + "'";
                return nullptr;
            }
        } else if (key == "transpose") {
            int t = 0;
            ss >> t;
            song->transpose = std::clamp(t, -12, 12);
        } else if (key == "tempo_bar") {  // andamento muda neste compasso: "tempo_bar <compasso> <bpm>"
            int b = 0;
            double v = 0;
            if (ss >> b >> v && b >= 1 && v >= 20 && v <= 400) song->barTempos.push_back({b, v});
        } else if (key == "tempo_pct") {  // andamento ajustado (-20..20 %)
            ss >> tempoPct;
        } else if (key == "mix") {  // mix desta música: "mix <dB> <mudo> <solo> <nome do stem>"
            float db = 0;
            int mu = 0, so = 0;
            std::string nm;
            if (ss >> db >> mu >> so && std::getline(ss >> std::ws, nm)) mixLines.push_back({nm, db, mu != 0, so != 0});
        } else if (key == "pad_key") {  // tom do pad escolhido à mão (ex.: "pad_key D")
            std::string k;
            ss >> k;
            song->padKey = parseKey(k);
        } else if (key == "arrangement") {  // arranjo do usuário: arrangement "Nome"
            Arrangement a;
            readToken(ss, a.name);
            song->arrangements.push_back(std::move(a));
        } else if (key == "item") {  // item 3 19 "Nome": índice da seção, compasso inicial, nome opcional
            RawItem it{0, -1, 0, {}};
            if (song->arrangements.empty() || !(ss >> it.index)) {
                error = where + "use 'item índice compasso [nome]' depois de 'arrangement'";
                return nullptr;
            }
            ss >> it.bar;
            readToken(ss, it.label);
            it.arr = song->arrangements.size() - 1;
            rawItems.push_back(std::move(it));
        } else if (key == "active_arrangement") {
            readToken(ss, song->activeArrangement);
        } else if (key == "section") {
            Section s;
            if (!readToken(ss, s.name) || !(ss >> s.startBar >> s.lengthBars)) {
                error = where + "use 'section Nome compassoInicial numCompassos'";
                return nullptr;
            }
            song->sections.push_back(s);
        } else if (key == "stem") {
            std::string name, bus = "band";
            readToken(ss, name);
            ss >> bus;
            Stem stem;
            stem.name = name;
            stem.bus = parseBus(bus);
            if (!decodeFile(dir / pathFromUtf8(name), sampleRate, stem, error)) return nullptr;
            song->stems.push_back(std::move(stem));
        } else {
            error = where + "comando desconhecido '" + key + "'";
            return nullptr;
        }
    }
    if (song->bpm <= 0 || song->beatsPerBar <= 0) {
        error = "bpm e beats precisam ser positivos";
        return nullptr;
    }
    song->gridOffset = std::llround(offsetSeconds * sampleRate);
    std::sort(song->barTempos.begin(), song->barTempos.end());
    song->rebuildBarTempoMap();
    // Arranjos: cada item acha a seção pelo compasso inicial (sobrevive a uma reimportação
    // que mude a numeração); sem o compasso, pelo índice. Seção que sumiu: conta como faltando.
    for (const auto& it : rawItems) {
        Arrangement& a = song->arrangements[it.arr];
        int sec = -1;
        for (int i = 0; i < int(song->sections.size()) && sec < 0; ++i)
            if (it.bar > 0 && song->sections[size_t(i)].startBar == it.bar) sec = i;
        if (sec < 0 && it.bar <= 0 && it.index >= 0 && it.index < int(song->sections.size())) sec = it.index;
        if (sec < 0) {
            ++a.missing;
            continue;
        }
        a.items.push_back({sec, it.label});
    }
    if (!song->activeArrangement.empty() && !song->findArrangement(song->activeArrangement)) song->activeArrangement.clear();
    song->applyArrangement();
    song->finalize();
    for (const auto& m : mixLines)  // mix salvo: casa pelo nome do stem
        for (auto& st : song->stems)
            if (st.name == m.name) {
                st.mixDb = std::clamp(m.db, -60.0f, 6.0f);
                st.mixMute = m.mute;
                st.mixSolo = m.solo;
            }
    if (tempoPct) song->setTempoPct(tempoPct);  // andamento ajustado (o arquivo guarda o original)
    return song;
}

std::string arrangementLines(const Song& song) {
    std::ostringstream out;
    if (song.arrangements.empty() && song.activeArrangement.empty()) return {};
    out << "# Arranjos: a ordem em que as seções tocam (o Original é a ordem acima).\n"
           "#   item índiceDaSeção compassoInicial [nome no arranjo]\n";
    for (const auto& a : song.arrangements) {
        out << "arrangement " << quoteIfNeeded(a.name) << "\n";
        for (const auto& it : a.items) {
            if (it.section < 0 || it.section >= int(song.sections.size())) continue;
            out << "item " << it.section << " " << song.sections[size_t(it.section)].startBar;
            if (!it.label.empty()) out << " " << quoteIfNeeded(it.label);
            out << "\n";
        }
    }
    if (!song.activeArrangement.empty()) out << "active_arrangement " << quoteIfNeeded(song.activeArrangement) << "\n";
    return out.str();
}

namespace {
std::mutex g_speechMutex;
std::string g_speechModel;
std::shared_ptr<SpeechRecognizer> g_speech;
bool g_speechTried = false;
std::string g_speechError;

std::shared_ptr<SpeechRecognizer> speechRecognizer() {
    std::lock_guard<std::mutex> lock(g_speechMutex);
    if (!g_speechTried && !g_speechModel.empty()) {
        g_speechTried = true;
        std::string err;
        g_speech = SpeechRecognizer::open(g_speechModel, err);
        g_speechError = g_speech ? "" : err;
    }
    return g_speech;
}
}  // namespace

void setSpeechModel(const std::string& modelPath) {
    std::lock_guard<std::mutex> lock(g_speechMutex);
    if (modelPath == g_speechModel) return;
    g_speechModel = modelPath;
    g_speech.reset();
    g_speechTried = false;
}

// Seções automáticas: 1) marcadores gravados nos WAV (com nome, quando têm);
// 2) falas da guia ("Refrão", "Ponte"...), que avisam a seção seguinte;
// 3) nenhuma: a música inteira vira uma seção só.
// Posição em compassos (0 = começo do compasso 1) de um frame do motor, com mapa de andamento.
static double barPosition(const Song& song, int64_t f) {
    if (song.tempoMap.empty()) return double(f - song.gridOffset) / song.framesPerBar();
    const int bar = song.barAt(f);
    const int64_t a = song.barToFrame(bar), b = song.barToFrame(bar + 1);
    return double(bar - 1) + (b > a ? double(f - a) / double(b - a) : 0.0);
}

// Volume (dB) de cada stem da banda (sem click, guia e pad) em cada compasso, lendo 1 a cada 16 quadros.
static std::vector<std::vector<float>> bandEnergyPerBar(const Song& song, int totalBars) {
    std::vector<std::vector<float>> out;
    for (const auto& st : song.stems) {
        if (!st.audio || !st.pieces.empty() || st.bus == BusClick || st.bus == BusGuide || st.bus == BusPad) continue;
        const StemAudio& a = *st.audio;
        const int ch = std::min(a.channels, 2);
        std::vector<float> e(size_t(totalBars), -100.0f);
        for (int b = 1; b <= totalBars; ++b) {
            if ((b & 15) == 0 && importCancelled()) return {};
            const int64_t f0 = int64_t(double(song.barToFrame(b)) * st.rate), f1 = int64_t(double(song.barToFrame(b + 1)) * st.rate);
            double sum = 0;
            int64_t n = 0;
            for (int64_t f = std::max<int64_t>(0, f0); f < std::min(f1, a.frames); f += 16)
                for (int c = 0; c < ch; ++c) {
                    const double v = a.sample(f, c);
                    sum += v * v;
                    ++n;
                }
            if (n > 0) e[size_t(b - 1)] = float(10.0 * std::log10(sum / double(n) + 1e-10));
        }
        out.push_back(std::move(e));
    }
    return out;
}

static void detectSections(Song& song, int totalBars, ImportReport& report,
                           const std::vector<std::pair<int, std::string>>& preset = {}) {
    std::vector<std::pair<int, std::string>> starts = preset;  // compasso, nome
    std::map<int, double> cueStart;  // compasso da seção (pela guia) -> onde o aviso começa (em compassos)
    std::set<int> unsureBars;        // seções (compasso inicial) para conferir
    // Marcadores úteis: os que têm nome de seção ou um rótulo próprio. Programas
    // como o Logic gravam um marcador "Tempo: 76.0" no início de todo arquivo:
    // esses não contam.
    auto junkLabel = [](const std::string& label) {
        std::string l;
        for (char c : label) l += char(std::tolower(static_cast<unsigned char>(c)));
        while (!l.empty() && l.front() == ' ') l.erase(l.begin());
        if (l.empty()) return true;
        for (const char* p : {"tempo", "marker", "marcador", "mark ", "cue ", "bpm", "signature", "compasso"})
            if (l.rfind(p, 0) == 0) return true;
        return l.find_first_not_of("0123456789:.,- ") == std::string::npos;  // só números/tempo
    };
    const Stem* markerStem = nullptr;
    for (int pass = 0; pass < 3 && !markerStem; ++pass)
        for (const auto& st : song.stems) {
            const bool wanted = pass == 0 ? st.bus == BusGuide : pass == 1 ? st.bus == BusClick : true;
            if (!wanted || !st.audio) continue;
            int useful = 0;
            for (const auto& m : st.audio->markers)
                if (!sectionNameFromText(m.label).empty() || !junkLabel(m.label)) ++useful;
            if (useful >= 2) { markerStem = &st; break; }
        }
    if (!preset.empty()) {
        report.sectionSource = "marcadores do projeto do Ableton (.als)";
    } else if (markerStem) {
        for (const auto& m : markerStem->audio->markers) {
            std::string name = sectionNameFromText(m.label);
            if (name.empty() && junkLabel(m.label)) continue;
            if (name.empty()) name = m.label;
            const double f = double(m.frame) / markerStem->rate;
            const int bar = int(std::lround((f - double(song.gridOffset)) / song.framesPerBar())) + 1;
            if (bar < 1 || bar > totalBars) continue;
            if (!starts.empty() && starts.back().first == bar) { starts.back().second = name; continue; }
            starts.push_back({bar, name});
        }
        report.sectionSource = "marcadores do arquivo " + markerStem->name;
    } else {
        // A guia falada: o stem de guia que não é o click, de preferência com "guia"/"cue" no nome.
        const Stem* guide = nullptr;
        for (const auto& st : song.stems)
            if (st.bus == BusGuide && st.audio && (!guide || classifyStem(st.name).role == "Guia")) guide = &st;
        if (guide) {
            const std::vector<GuideCue> fileCues = findGuideCues(*guide->audio);  // frames do arquivo
            std::vector<GuideCue> cues = fileCues;                                // frames do motor
            for (auto& c : cues) {
                c.start = int64_t(double(c.start) / guide->rate);
                c.end = int64_t(double(c.end) / guide->rate);
            }
            const auto groups = groupGuideCues(cues, [&](int64_t f) { return barPosition(song, f); }, song.framesPerBar(), totalBars);
            // Com o modelo de voz: só os avisos que dizem um nome de seção viram seção.
            std::vector<std::string> said;
            if (!groups.empty()) {
                if (auto speech = speechRecognizer()) {
                    said = speech->transcribe(*guide->audio, fileCues);
                    for (size_t k = 0; k < said.size() && k < cues.size(); ++k) {
                        const int64_t t = std::max<int64_t>(0, cues[k].start) / int64_t(song.sampleRate);
                        char buf[32];
                        std::snprintf(buf, sizeof buf, "%d:%02d  ", int(t / 60), int(t % 60));
                        report.guideWords.push_back(buf + said[k]);
                    }
                }
                else {
                    std::lock_guard<std::mutex> lock(g_speechMutex);
                    if (!g_speechError.empty()) report.warnings.push_back(g_speechError);
                }
            }
            int named = 0;
            for (const auto& g : groups) {
                std::string name;
                for (size_t k = g.firstCue; k < g.endCue && k < said.size() && name.empty(); ++k) name = sectionNameFromText(said[k]);
                if (!name.empty()) ++named;
                starts.push_back({g.bar, name});
                cueStart[g.bar] = g.startPos;
            }
            if (named > 0) {
                // A guia às vezes fala o aviso em duas partes ("Pré..." e, 2 compassos
                // depois, "Pré-refrão"): um aviso sem nome até 2 compassos antes de um
                // aviso com nome marca o começo de verdade da seção.
                for (size_t k = 0; k + 1 < starts.size(); ++k)
                    if (starts[k].second.empty() && !starts[k + 1].second.empty() &&
                        starts[k + 1].first - starts[k].first <= 2 && (k == 0 || starts[k - 1].second != starts[k + 1].second)) {
                        starts[k].second = starts[k + 1].second;
                        starts.erase(starts.begin() + long(k) + 1);
                    }
                starts.erase(std::remove_if(starts.begin(), starts.end(), [](const auto& s) { return s.second.empty(); }),
                             starts.end());
                report.sectionSource = "falas da guia, reconhecidas por voz (" + guide->name + ")";
            } else if (!starts.empty()) {
                report.sectionSource = "falas da guia (" + guide->name + ")";
            }
            // A fala é só uma pista: a guia costuma avisar antes (ex.: 2 compassos). A seção vai
            // para onde a banda muda, com a mesma distância para todas (a mais votada); as que
            // apontaram outra distância ficam para conferir.
            std::vector<size_t> idx;
            std::vector<int> cueBars;
            for (size_t k = 0; k < starts.size(); ++k)
                if (auto it = cueStart.find(starts[k].first); it != cueStart.end()) {
                    idx.push_back(k);
                    cueBars.push_back(int(std::floor(it->second + 0.45)) + 1);
                }
            if (cueBars.size() >= 2) {
                const auto energy = bandEnergyPerBar(song, totalBars);
                const GuideLead gl = guideLeadFromEnergy(energy, cueBars);
                if (gl.lead >= 0) {
                    int prev = 1;
                    for (size_t k = 0; k < idx.size(); ++k) {
                        // A seção nunca começa antes de a guia terminar o aviso (a contagem "1, 2, 3, 4" inclusive):
                        // o primeiro tempo 1 depois da fala é o piso, mesmo que a banda mude um compasso antes
                        // (virada de bateria, compasso de preparação).
                        int bar = std::max(gl.bars[k], starts[idx[k]].first);
                        const bool fits = bar > prev && bar <= totalBars && (idx[k] + 1 >= starts.size() || k + 1 >= idx.size() || bar < gl.bars[k + 1]);
                        if (!fits) bar = starts[idx[k]].first;  // não cabe: fica no aviso
                        if (bar <= prev) continue;
                        starts[idx[k]].first = bar;
                        if (gl.unsure[k] || !fits) unsureBars.insert(bar);
                        prev = bar;
                    }
                    // seções que ficaram fora de ordem saem
                    std::vector<std::pair<int, std::string>> ok;
                    for (const auto& s : starts)
                        if (ok.empty() || s.first > ok.back().first) ok.push_back(s);
                    starts = ok;
                    if (gl.lead > 0)
                        report.warnings.push_back("a guia fala " + std::to_string(gl.lead) + " compasso(s) antes de cada seção: as seções começam onde a banda muda");
                } else if (!energy.empty()) {
                    for (const auto& s : starts)
                        if (cueStart.count(s.first)) unsureBars.insert(s.first);
                }
            }
        }
    }
    if (starts.empty() || starts.front().first != 1) starts.insert(starts.begin(), {1, ""});
    if (starts.size() == 1) {
        song.sections = {{"Música", 1, totalBars}};
        report.sectionSource = "nenhuma";
        report.warnings.push_back("seções não encontradas: a música inteira é uma seção só");
        return;
    }
    // "Intro" depois que a música já começou é quase sempre um interlúdio
    // (a guia fala "Interlude" e o reconhecimento pega só o começo).
    for (size_t i = 1; i < starts.size(); ++i)
        if (starts[i].second == "Intro" && starts[i].first > 9) starts[i].second = "Interlúdio";
    // Versos reconhecidos por voz: respeita o número falado quando faz sentido
    // ("Verso", "Verso 2" e de novo "Verso", "Verso 2" na segunda volta). Um número
    // que pula à frente ("Verso 2" logo no primeiro) vira o próximo da sequência; um
    // "Verso" sem número logo antes de um "Verso N" vira N-1. Marcadores ficam como estão.
    if (report.sectionSource.find("reconhecidas por voz") != std::string::npos) {
        auto verseNumber = [](const std::string& n) -> int {  // -1: não é verso; 0: sem número
            if (n == "Verso") return 0;
            if (n.rfind("Verso ", 0) != 0) return -1;
            return std::atoi(n.c_str() + 6);
        };
        int last = 0;
        for (size_t i = 0; i < starts.size(); ++i) {
            int n = verseNumber(starts[i].second);
            if (n < 0) continue;
            if (n == 0) {
                for (size_t j = i + 1; j < starts.size(); ++j) {
                    const int next = verseNumber(starts[j].second);
                    if (next < 0) continue;
                    if (next > 1 && next - 1 <= last + 1) n = next - 1;
                    break;
                }
            }
            if (n <= 0 || n > last + 1) n = last + 1;
            last = n;
            starts[i].second = "Verso " + std::to_string(n);
        }
    }
    song.sections.clear();
    int unnamed = 0;
    for (size_t i = 0; i < starts.size(); ++i) {
        const int end = i + 1 < starts.size() ? starts[i + 1].first : totalBars + 1;
        if (end <= starts[i].first) continue;
        std::string name = starts[i].second;
        if (name.empty() && i == 0 && starts.size() > 1) {
            // Antes do primeiro aviso: a contagem que prepara a Intro (ou um começo
            // curto de até 2 compassos); mais longo que isso, até 8 compassos, é a Intro.
            const int firstLen = starts[1].first - starts[0].first;
            if (starts[1].second.rfind("Intro", 0) == 0 || firstLen <= 2) name = "Contagem";
            else if (starts[1].first <= 9) name = "Intro";
        }
        if (name.empty()) name = "Parte " + std::to_string(++unnamed);
        song.sections.push_back({name, starts[i].first, end - starts[i].first});
    }
    song.reviewSections.clear();
    for (int i = 0; i < int(song.sections.size()); ++i)
        if (unsureBars.count(song.sections[size_t(i)].startBar)) song.reviewSections.push_back(i);
    if (!song.reviewSections.empty())
        report.warnings.push_back(std::to_string(song.reviewSections.size()) + " seção(ões) para conferir: o Palco mostra ao abrir a música");
    // Voltas seguidas com o mesmo nome ("Ponte", "Ponte"...) ficam separadas e sem
    // número: o número só aparece quando a própria guia fala ("Bridge 1", "Bridge 2").
    if (report.sectionSource.rfind("falas da guia (", 0) == 0)
        report.warnings.push_back("seções criadas pelas falas da guia, com nomes provisórios: confira e renomeie");
}

static std::unique_ptr<Song> importFolderImpl(const std::string& folder, double sampleRate, std::string& error,
                                               ImportReport* reportOut) {
    ImportReport report;
    fs::path dir = pathFromUtf8(resolvePath(folder));
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        error = "pasta não encontrada: " + folder;
        return nullptr;
    }
    const fs::path rootDir = dir;
    dir = findContentDir(dir);
    report.folder = utf8(dir);

    // Um .palco na pasta: usa ele. Mais de um (ex.: o mesmo nome com acento
    // gravado de dois jeitos): usa o mais recente e avisa.
    std::vector<fs::path> palcos;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_regular_file() && e.path().extension() == ".palco" && utf8(e.path().filename()).rfind("._", 0) != 0)
            palcos.push_back(e.path());
    if (!palcos.empty()) {
        std::error_code tec;
        const fs::path chosen = *std::max_element(palcos.begin(), palcos.end(), [&](const fs::path& a, const fs::path& b) {
            return fs::last_write_time(a, tec) < fs::last_write_time(b, tec);
        });
        if (palcos.size() > 1)
            report.warnings.push_back("mais de um .palco na pasta: usei o mais recente, " + utf8(chosen.filename()));
        {
            report.fromPalcoFile = true;
            auto song = loadSongFile(utf8(chosen), sampleRate, error);
            // .palco sem seções marcadas (só "Música" inteira): tenta achar as seções agora.
            if (song && song->sections.size() == 1 && song->sections[0].name == "Música") {
                detectSections(*song, song->sections[0].lengthBars, report);
                song->finalize();
                if (song->sections.size() > 1) report.warnings.push_back("seções novas encontradas: grave o .palco para guardar");
            }
            if (song && reportOut) *reportOut = report;
            return song;
        }
    }
    std::vector<fs::path> audio;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        // Lixo de zip feito no Mac (__MACOSX, "._arquivo.wav").
        if (utf8(e.path().filename()).rfind("._", 0) == 0) continue;
        if (isAudioFile(e.path())) audio.push_back(e.path());
    }
    if (audio.empty()) {
        error = "nenhum arquivo de áudio (WAV, MP3 ou FLAC) em " + report.folder;
        return nullptr;
    }
    std::sort(audio.begin(), audio.end());

    auto song = std::make_unique<Song>();
    song->sampleRate = sampleRate;
    const std::string folderName = utf8(nameDirFor(dir, rootDir).filename());
    song->title = composeAccents(cleanTitle(folderName));
    if (folderName.find(" - ") == std::string::npos) {  // "Música-Álbum-Tom-BPM" (MultiTracks.com): só a música
        std::string t, a;
        splitTitleArtist(folderName, t, a);
        if (!a.empty() && !t.empty()) song->title = composeAccents(t);
    }

    const Stem* clickStem = nullptr;
    for (const auto& file : audio) {
        if (importCancelled()) {
            error = "importação cancelada";
            return nullptr;
        }
        const std::string name = utf8(file.filename());
        const StemRole role = classifyStem(name);
        Stem stem;
        stem.name = name;
        stem.bus = role.bus;
        if (!decodeFile(file, sampleRate, stem, error)) return nullptr;
        song->stems.push_back(std::move(stem));
        report.stems.push_back({name, role.role, role.bus});
    }
    for (const auto& st : song->stems)
        if (st.bus == BusClick) { clickStem = &st; break; }

    // Tom: nome da pasta, depois nome dos arquivos.
    song->key = keyFromText(folderName);
    if (song->key >= 0) report.keySource = "nome da pasta";
    for (size_t i = 0; song->key < 0 && i < audio.size(); ++i) {
        song->key = keyFromText(utf8(audio[i].stem()));
        if (song->key >= 0) report.keySource = "nome do arquivo " + report.stems[i].file;
    }
    if (song->key < 0) report.warnings.push_back("tom não encontrado no nome; o pad vai usar C");

    // BPM: nome da pasta, nome dos arquivos, depois o próprio click.
    song->bpm = bpmFromText(folderName);
    if (song->bpm > 0) report.bpmSource = "nome da pasta";
    for (size_t i = 0; song->bpm <= 0 && i < audio.size(); ++i) {
        song->bpm = bpmFromText(utf8(audio[i].stem()));
        if (song->bpm > 0) report.bpmSource = "nome do arquivo " + report.stems[i].file;
    }
    if (clickStem) {
        song->generateClick = false;
        // Analisa o click inteiro (lido direto do arquivo), na taxa do arquivo.
        ClickAnalysis a = analyzeClick(*clickStem->audio);
        a.firstBeat = int64_t(std::llround(double(a.firstBeat) / clickStem->rate));
        for (auto& f : a.barStarts)
            if (f >= 0) f = int64_t(std::llround(double(f) / clickStem->rate));
        if (a.bpm > 0) {
            if (song->bpm <= 0) {
                song->bpm = a.bpm;
                report.bpmSource = "análise do click";
            } else if (std::fabs(a.bpm - song->bpm) > 1.0 && std::fabs(a.bpm - 2 * song->bpm) > 1.0 &&
                       std::fabs(2 * a.bpm - song->bpm) > 1.0) {
                report.warnings.push_back("o click parece estar em " + std::to_string(int(std::lround(a.bpm))) +
                                          " BPM, diferente do nome");
            }
            song->beatsPerBar = a.beatsPerBar;
            // Silêncio antes do primeiro tempo 1, até um compasso.
            song->gridOffset = int64_t(std::fmod(double(a.firstBeat), song->framesPerBar()));
            // Click que muda de andamento (contagem mais rápida, ritardando, música ao vivo):
            // mapa de andamento medido nos próprios clicks. Ao abrir, o Palco pergunta se segue
            // o click ou usa tempo fixo.
            const auto segs = tempoFromBarStarts(a.barStarts, song->beatsPerBar, song->sampleRate);
            bool varies = false;
            for (const auto& sg : segs) varies |= std::fabs(sg.second - a.bpm) > std::max(0.5, a.bpm * 0.004);
            if (varies && segs.size() > 1) {
                const int shift = int(std::llround(double(a.firstBeat - song->gridOffset) / song->framesPerBar()));
                // andamento fixo sugerido: o do trecho mais longo
                double steady = a.bpm;
                int longest = 0;
                for (size_t i = 0; i < segs.size(); ++i) {
                    const int len = (i + 1 < segs.size() ? segs[i + 1].first : int(a.barStarts.size())) - segs[i].first;
                    if (len > longest) {
                        longest = len;
                        steady = std::round(segs[i].second * 100.0) / 100.0;
                    }
                }
                song->barTempos.clear();
                for (const auto& sg : segs) song->barTempos.push_back({sg.first + shift, sg.second});
                song->rebuildBarTempoMap();
                song->tempoReviewBpm = steady;
                char buf[160];
                std::snprintf(buf, sizeof buf, "o click muda de andamento (%.1f a %.1f BPM): a grade segue o click; ao abrir dá para trocar para tempo fixo",
                              std::min_element(segs.begin(), segs.end(), [](auto& x, auto& y) { return x.second < y.second; })->second,
                              std::max_element(segs.begin(), segs.end(), [](auto& x, auto& y) { return x.second < y.second; })->second);
                report.warnings.push_back(buf);
            }
        } else {
            report.warnings.push_back("não consegui analisar o click");
        }
    }
    if (song->bpm <= 0) {
        song->bpm = 120;
        report.bpmSource = "padrão (não encontrado)";
        report.warnings.push_back("BPM não encontrado; usei 120. Ajuste no .palco ou coloque '72bpm' no nome da pasta");
    }

    // Projeto do Ableton junto dos áudios (pacotes da MultiTracks.com): andamento,
    // compasso e marcadores exatos. Vale mais que o nome da pasta e que o click
    // (o click pode bater em colcheias e parecer o dobro do andamento).
    std::vector<std::pair<int, std::string>> alsStarts;
    if (const fs::path alsPath = findAbletonSet(dir, rootDir); !alsPath.empty()) {
        AbletonSet als;
        std::string alsError;
        if (readAbletonSet(utf8(alsPath), als, alsError)) {
            const double oldBpm = song->bpm;
            song->barTempos.clear();  // o projeto do Ableton vale mais que o mapa medido no click
            song->tempoMap.clear();
            song->tempoReviewBpm = 0;
            song->bpm = als.initialBpm();
            song->beatsPerBar = als.beatsPerBar;
            report.bpmSource = "projeto do Ableton (" + utf8(alsPath.filename()) + ")";
            if (oldBpm > 0 && std::fabs(oldBpm - song->bpm) > 0.6)
                report.warnings.push_back("o projeto do Ableton diz " + std::to_string(song->bpm).substr(0, 5) +
                                          " BPM (o click/nome sugeria " + std::to_string(int(std::lround(oldBpm))) + "): usei o do projeto");
            // Compasso 1 = primeiro compasso inteiro depois do início dos áudios.
            const double bpb = als.beatsPerBar * 4.0 / als.beatUnit;
            const double barZeroBeat = als.clipStartBeat > 0 ? std::ceil(als.clipStartBeat / bpb - 1e-9) * bpb : 0.0;
            song->gridOffset = int64_t(std::llround(std::max(0.0, als.beatToSeconds(barZeroBeat)) * song->sampleRate));
            // Andamento que muda: o BPM de cada compasso, para a grade acompanhar o click do VS.
            if (als.tempoChanges()) {
                int64_t total = 0;
                for (const auto& st : song->stems) total = std::max(total, st.numFrames());
                const double totalSec = double(total) / song->sampleRate;
                double last = song->bpm;
                for (int b = 0; b < 100000; ++b) {
                    const double s0 = als.beatToSeconds(barZeroBeat + b * bpb), s1 = als.beatToSeconds(barZeroBeat + (b + 1) * bpb);
                    if (s0 > totalSec || s1 <= s0) break;
                    const double v = std::round(als.beatsPerBar * 60.0 / (s1 - s0) * 10000.0) / 10000.0;
                    if (std::fabs(v - last) > 0.005) {
                        song->barTempos.push_back({b + 1, v});
                        last = v;
                    }
                }
                song->rebuildBarTempoMap();
            }
            for (const auto& loc : als.locators) {
                const int bar = int(std::lround((loc.beat - barZeroBeat) / bpb)) + 1;
                if (bar < 1) continue;
                std::string clean = loc.name;
                for (char& c : clean)
                    if (c == '-' || c == '_') c = ' ';
                std::string low;
                for (char c : clean) low += char(std::tolower(static_cast<unsigned char>(c)));
                std::string name;
                if (low.find("count") != std::string::npos || low.find("contagem") != std::string::npos) name = "Contagem";
                else name = sectionNameFromText(clean);
                if (name.empty()) name = trimSpaces(loc.name);
                if (name.empty()) continue;
                if (!alsStarts.empty() && alsStarts.back().first == bar) { alsStarts.back().second = name; continue; }
                alsStarts.push_back({bar, name});
            }
            if (!song->barTempos.empty())
                report.warnings.push_back("o andamento muda em " + std::to_string(song->barTempos.size()) +
                                          " compasso(s) (ex.: ritardando): a grade acompanha o click do VS");
        } else {
            report.warnings.push_back("projeto do Ableton não lido: " + alsError);
        }
    }

    int64_t len = 0;
    for (const auto& st : song->stems) len = std::max(len, st.numFrames());
    int bars = std::max(1, int(std::ceil(double(len - song->gridOffset) / song->framesPerBar())));
    if (!song->tempoMap.empty()) bars = std::max(1, song->barAt(len - 1));
    while (!alsStarts.empty() && alsStarts.back().first > bars) alsStarts.pop_back();
    detectSections(*song, bars, report, alsStarts);
    if (importCancelled()) {  // seções pela metade: não devolve nada (e ninguém grava .palco parcial)
        error = "importação cancelada";
        return nullptr;
    }

    song->finalize();
    if (reportOut) *reportOut = report;
    return song;
}

bool writeSongFile(const Song& song, const ImportReport& report, const std::string& path, std::string& error) {
    std::ofstream out(pathFromUtf8(path));
    if (!out) {
        error = "não consegui criar " + path;
        return false;
    }
    static const char* keys[] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
    out << "# Gerado pelo Palco a partir da pasta de VS. Pode editar à vontade.\n";
    out << "title " << song.title << "\n";
    const double bpmBase = song.tempo != 1.0 ? song.baseBpm : song.bpm;  // o arquivo guarda o original; o ajuste vai em tempo_pct
    const int64_t offBase = song.tempo != 1.0 ? song.baseOffset : song.gridOffset;
    out << "bpm " << bpmBase << "        # fonte: " << report.bpmSource << "\n";
    out << "beats " << song.beatsPerBar << "\n";
    if (song.key >= 0) out << "key " << keys[song.key] << "         # fonte: " << report.keySource << "\n";
    if (song.transpose) out << "transpose " << song.transpose << "     # semitons (tocar em outro tom)\n";
    if (song.padKey >= 0) out << "pad_key " << keys[song.padKey] << "       # tom do pad escolhido à mão\n";
    if (offBase) out << "offset " << double(offBase) / song.sampleRate << "  # silêncio antes do tempo 1 (s)\n";
    if (song.tempoPct) out << "tempo_pct " << song.tempoPct << "     # andamento ajustado (%)\n";
    if (!song.barTempos.empty()) {
        out << "# Andamento que muda (o click do VS acompanha): compasso e BPM a partir dele\n";
        for (const auto& bt : song.barTempos) out << "tempo_bar " << bt.first << " " << bt.second << "\n";
    }
    if (song.tempoReviewBpm > 0)
        out << "#@revisar_andamento " << song.tempoReviewBpm << "\n";
    if (!song.generateClick) out << "click off       # o VS já tem click\n";
    if (!song.reviewSections.empty()) {
        out << "#@revisar_secoes";
        for (int i : song.reviewSections) out << " " << i + 1;
        out << "\n";
    }
    out << "\n# Seções: nome, compasso inicial, número de compassos. Exemplo:\n"
           "#   section Intro 1 4\n#   section Verso 5 8\n";
    for (const auto& s : song.sections) out << "section " << quoteIfNeeded(s.name) << " " << s.startBar << " " << s.lengthBars << "\n";
    out << "\n";
    if (const std::string arr = arrangementLines(song); !arr.empty()) out << arr << "\n";
    for (const auto& st : report.stems)
        out << "stem " << quoteIfNeeded(st.file) << " " << busName(st.bus) << "    # " << st.role << "\n";
    return bool(out);
}

std::unique_ptr<Song> importFolder(const std::string& folder, double sampleRate, std::string& error,
                                   ImportReport* reportOut) {
    try {
        return importFolderImpl(folder, sampleRate, error, reportOut);
    } catch (const std::exception& e) {
        error = "caminho inválido (" + std::string(e.what()) + "): " + folder;
        return nullptr;
    }
}
// Caminho digitado com "ç" pode não bater com a pasta gravada com o acento
// separado (zips do Mac/Telegram). Procura cada parte do caminho comparando sem acento.
std::string resolvePath(const std::string& path) {
    std::error_code ec;
    const fs::path p = pathFromUtf8(path);
    if (fs::exists(p, ec)) return path;
    fs::path cur = p.root_path();
    for (const auto& part : p.relative_path()) {
        fs::path next = cur / part;
        if (!fs::exists(next, ec)) {
            const std::string want = foldForCompare(utf8(part));
            bool found = false;
            for (const auto& e : fs::directory_iterator(cur.empty() ? fs::path(".") : cur, ec))
                if (foldForCompare(utf8(e.path().filename())) == want) {
                    next = e.path();
                    found = true;
                    break;
                }
            if (!found) return path;
        }
        cur = next;
    }
    return utf8(cur);
}

std::unique_ptr<Song> openSong(const std::string& rawPath, double sampleRate, std::string& error, ImportReport* report) {
    // Caminho que não é UTF-8 válido (ex.: argumento em ANSI) faz o filesystem
    // lançar exceção: vira mensagem de erro em vez de fechar o programa.
    try {
        std::error_code ec;
        const std::string path = resolvePath(rawPath);
        auto song = fs::is_directory(pathFromUtf8(path), ec) ? importFolder(path, sampleRate, error, report)
                                                             : loadSongFile(path, sampleRate, error);
        if (song) assignStemGroups(*song);  // grupo de cada stem (Bateria, Baixo…) para o roteamento
        return song;
    } catch (const std::exception& e) {
        error = "caminho inválido (" + std::string(e.what()) + "): " + rawPath;
        return nullptr;
    }
}

// ---------------- Biblioteca ----------------

namespace {

// Duração de um WAV pelo cabeçalho (RIFF/RF64): só lê os blocos "fmt " e "data".
double wavSeconds(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return 0;
    auto u32 = [&](uint32_t& v) {
        unsigned char b[4];
        if (!in.read(reinterpret_cast<char*>(b), 4)) return false;
        v = uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
        return true;
    };
    char id[4];
    uint32_t sz = 0;
    if (!in.read(id, 4) || !u32(sz)) return 0;
    const bool rf64 = std::memcmp(id, "RF64", 4) == 0;
    if (std::memcmp(id, "RIFF", 4) != 0 && !rf64) return 0;
    if (!in.read(id, 4) || std::memcmp(id, "WAVE", 4) != 0) return 0;
    uint32_t rate = 0, blockAlign = 0;
    uint64_t dataSize = 0, ds64 = 0;
    for (int guard = 0; guard < 64 && in.read(id, 4) && u32(sz); ++guard) {
        const std::streamoff next = std::streamoff(in.tellg()) + std::streamoff(sz) + (sz & 1);
        if (std::memcmp(id, "fmt ", 4) == 0) {
            unsigned char f[16];
            if (sz < 16 || !in.read(reinterpret_cast<char*>(f), 16)) return 0;
            rate = uint32_t(f[4]) | uint32_t(f[5]) << 8 | uint32_t(f[6]) << 16 | uint32_t(f[7]) << 24;
            blockAlign = uint32_t(f[12]) | uint32_t(f[13]) << 8;
        } else if (std::memcmp(id, "ds64", 4) == 0) {
            unsigned char f[16];
            if (sz >= 16 && in.read(reinterpret_cast<char*>(f), 16))
                for (int i = 7; i >= 0; --i) ds64 = (ds64 << 8) | f[8 + i];
        } else if (std::memcmp(id, "data", 4) == 0) {
            dataSize = (rf64 && sz == 0xFFFFFFFFu) ? ds64 : sz;
            break;
        }
        in.seekg(next);
    }
    if (!rate || !blockAlign || !dataSize) return 0;
    return double(dataSize / blockAlign) / rate;
}

fs::path vsContentDir(fs::path dir) { return findContentDir(dir); }


}  // namespace

void splitTitleArtist(const std::string& text, std::string& title, std::string& artist) {
    static const std::regex onlyKey(R"(^([Tt]om\s*)?[A-G][#b]?m?$)");
    const std::string clean = cleanTitle(text);
    title = clean;
    artist.clear();
    std::vector<std::string> parts;
    for (size_t at = 0;;) {
        const size_t d = clean.find(" - ", at);
        parts.push_back(trimSpaces(clean.substr(at, d == std::string::npos ? std::string::npos : d - at)));
        if (d == std::string::npos) break;
        at = d + 3;
    }
    // Nome no padrão da MultiTracks.com, com hífen sem espaço: "Música-Álbum-Tom-BPM".
    static const std::regex mtStyle(R"(^[^-]+(-[^-]+)*-[A-G][#b]?m?(-\d{2,3}([\.,]\d+)?\s*[bB][pP][mM])?\s*$)");
    if (parts.size() < 2 && text.find(" - ") == std::string::npos && std::regex_match(text, mtStyle)) {
        parts.clear();
        for (size_t at = 0;;) {
            const size_t d = clean.find('-', at);
            parts.push_back(trimSpaces(clean.substr(at, d == std::string::npos ? std::string::npos : d - at)));
            if (d == std::string::npos) break;
            at = d + 1;
        }
    }
    if (parts.size() < 2) return;
    title = parts[0];
    for (size_t i = 1; i < parts.size(); ++i) {
        const std::string p = trimSpaces(cleanTitle(parts[i]));
        if (p.empty() || std::regex_match(p, onlyKey) || bpmFromText(parts[i]) > 0) continue;
        artist = artist.empty() ? p : artist + " - " + p;
    }
    if (title.empty()) title = clean;
}

namespace {
// Cache da varredura: a assinatura (nomes, tamanhos e datas dos arquivos da pasta) não muda,
// então não reabre os WAV nem relê o .palco (lento em OneDrive/SSD externo).
struct ScanCacheEntry {
    std::string sig;
    VsInfo info;
    bool ok = false;
};
std::mutex g_scanCacheMutex;
std::map<std::string, ScanCacheEntry> g_scanCache;
}  // namespace

bool scanVs(const std::string& folder, VsInfo& out) {
    out = VsInfo{};
    std::error_code ec;
    const fs::path dir = vsContentDir(pathFromUtf8(folder));
    const fs::path nameDir = nameDirFor(dir, pathFromUtf8(folder));
    std::vector<fs::path> audio, palcos;
    std::string sig;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file(ec)) continue;
        const std::string name = utf8(e.path().filename());
        if (name.rfind("._", 0) == 0) continue;
        {
            std::error_code sec;
            const unsigned long long sz = (unsigned long long)e.file_size(sec);
            const long long tm = (long long)e.last_write_time(sec).time_since_epoch().count();
            sig += name + '|' + std::to_string(sec ? 0 : sz) + '|' + std::to_string(sec ? 0 : tm) + '\n';
        }
        if (isAudioFile(e.path())) audio.push_back(e.path());
        else if (e.path().extension() == ".palco") palcos.push_back(e.path());
    }
    if (audio.empty() && palcos.empty()) return false;
    const std::string cacheKey = utf8(dir);
    {
        std::lock_guard<std::mutex> lk(g_scanCacheMutex);
        auto it = g_scanCache.find(cacheKey);
        if (it != g_scanCache.end() && it->second.sig == sig) {
            out = it->second.info;
            return it->second.ok;
        }
    }
    struct CacheStore {
        const std::string& key;
        const std::string& sig;
        VsInfo& out;
        ~CacheStore() {
            std::lock_guard<std::mutex> lk(g_scanCacheMutex);
            g_scanCache[key] = ScanCacheEntry{sig, out, true};
        }
    } cacheStore{cacheKey, sig, out};
    out.folder = utf8(dir);
    const std::string folderName = composeAccents(utf8(nameDir.filename()));
    std::string nameText = folderName;
    // tom e BPM pelo nome da pasta (ou dos arquivos), como na importação
    out.key = keyFromText(folderName);
    out.bpm = bpmFromText(folderName);
    for (size_t i = 0; i < audio.size() && (out.key < 0 || out.bpm <= 0); ++i) {
        const std::string st = utf8(audio[i].stem());
        if (out.key < 0) out.key = keyFromText(st);
        if (out.bpm <= 0) out.bpm = bpmFromText(st);
    }
    out.stems = int(audio.size());
    for (const auto& a : audio)
        if (utf8(a.extension()) == ".wav" || utf8(a.extension()) == ".WAV") out.seconds = std::max(out.seconds, wavSeconds(a));
    if (!palcos.empty()) {
        std::error_code tec;
        const fs::path chosen = *std::max_element(palcos.begin(), palcos.end(), [&](const fs::path& a, const fs::path& b) {
            return fs::last_write_time(a, tec) < fs::last_write_time(b, tec);
        });
        out.palcoFile = utf8(chosen);
        std::ifstream in(chosen);
        std::string line;
        int stemLines = 0, missing = 0;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            stripComment(line);
            std::istringstream ss(line);
            std::string k;
            if (!(ss >> k)) continue;
            if (k == "title") {
                std::string t;
                std::getline(ss >> std::ws, t);
                if (!trimSpaces(t).empty()) nameText = composeAccents(trimSpaces(t));
            } else if (k == "bpm") {
                double b = 0;
                if (ss >> b && b > 0) out.bpm = b;
            } else if (k == "beats") {
                int b = 0;
                if (ss >> b && b > 0) out.beatsPerBar = b;
            } else if (k == "key") {
                std::string t;
                ss >> t;
                if (parseKey(t) >= 0) out.key = parseKey(t);
            } else if (k == "stem") {
                std::string f;
                if (!readToken(ss, f)) continue;
                ++stemLines;
                if (!fs::exists(chosen.parent_path() / pathFromUtf8(f), ec)) ++missing;
            }
        }
        if (stemLines == 0) out.problem = "o .palco não tem stems";
        else if (missing > 0) out.problem = std::to_string(missing) + " arquivo(s) de áudio do .palco não estão na pasta";
        else {
            out.ready = true;
            out.stems = stemLines;
        }
    }
    splitTitleArtist(nameText, out.title, out.artist);
    if (out.artist.empty() && nameText != folderName) {  // título do .palco sem artista: tenta o nome da pasta
        std::string t2, a2;
        splitTitleArtist(folderName, t2, a2);
        out.artist = a2;
    }
    return true;
}

std::vector<VsInfo> scanLibrary(const std::string& root) {
    std::vector<VsInfo> list;
    std::error_code ec;
    const fs::path dir = pathFromUtf8(resolvePath(root));
    std::vector<fs::path> subs;
    const fs::path content = findContentDir(dir);
    if (hasAudioDirectly(dir) || (content != dir && isGenericFolderName(utf8(content.filename())) &&
                                  !isGenericFolderName(utf8(dir.filename())))) {
        subs.push_back(dir);  // a pasta escolhida já é uma música (não uma biblioteca)
    } else {
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (e.is_directory(ec) && !ignoredSubfolder(utf8(e.path().filename()))) subs.push_back(e.path());
    }
    // varre as pastas em paralelo (a leitura é dominada pela espera do disco)
    std::vector<VsInfo> found(subs.size());
    std::vector<char> okv(subs.size(), 0);
    std::atomic<size_t> next{0};
    auto worker = [&] {
        for (size_t i; (i = next++) < subs.size();) {
            try {
                okv[i] = scanVs(utf8(subs[i]), found[i]) ? 1 : 0;
            } catch (const std::exception&) {
            }
        }
    };
    const unsigned nth = std::max(1u, std::min(8u, subs.size() > 1 ? 8u : 1u));
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < nth; ++t) pool.emplace_back(worker);
    worker();
    for (auto& t : pool) t.join();
    for (size_t i = 0; i < subs.size(); ++i)
        if (okv[i]) list.push_back(std::move(found[i]));
    std::sort(list.begin(), list.end(), [](const VsInfo& a, const VsInfo& b) { return foldForCompare(a.title) < foldForCompare(b.title); });
    return list;
}

std::string defaultPalcoPath(const Song& song, const ImportReport& report) {
    std::string name = song.title.empty() ? std::string("musica") : song.title;
    for (char& ch : name)
        if (std::strchr("\\/:*?\"<>|", ch) || static_cast<unsigned char>(ch) < 32) ch = '_';
    return utf8(pathFromUtf8(report.folder) / pathFromUtf8(name + ".palco"));
}

bool prepareVs(const std::string& folder, double sampleRate, std::string& palcoPath, std::string& error) {
    try {
        ImportReport report;
        auto song = importFolder(folder, sampleRate, error, &report);
        if (!song) return false;
        const fs::path dir = pathFromUtf8(report.folder);
        std::error_code ec;
        if (report.fromPalcoFile) {
            for (const auto& e : fs::directory_iterator(dir, ec))
                if (e.is_regular_file(ec) && e.path().extension() == ".palco") palcoPath = utf8(e.path());
            return true;
        }
        if (importCancelled()) {
            error = "importação cancelada";
            return false;
        }
        palcoPath = defaultPalcoPath(*song, report);
        if (!writeSongFile(*song, report, palcoPath, error)) return false;
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

std::string toSetlistPath(const std::string& source, const std::string& libraryRoot) {
    if (libraryRoot.empty() || source.empty() || source == "demo" || source.rfind("lib:", 0) == 0) return source;
    try {
        const fs::path src = pathFromUtf8(source).lexically_normal(), root = pathFromUtf8(libraryRoot).lexically_normal();
        std::vector<fs::path> a, b;
        for (const auto& p : src)
            if (!p.empty() && utf8(p) != "\\" && utf8(p) != "/") a.push_back(p);
        for (const auto& p : root)
            if (!p.empty() && utf8(p) != "\\" && utf8(p) != "/") b.push_back(p);
        if (b.empty() || a.size() <= b.size()) return source;
        for (size_t i = 0; i < b.size(); ++i)
            if (foldForCompare(utf8(a[i])) != foldForCompare(utf8(b[i]))) return source;
        fs::path rel;
        for (size_t i = b.size(); i < a.size(); ++i) rel /= a[i];
        std::string r = utf8(rel);
        std::replace(r.begin(), r.end(), '\\', '/');
        return "lib:" + r;
    } catch (const std::exception&) {
        return source;
    }
}

std::string fromSetlistPath(const std::string& stored, const std::string& libraryRoot) {
    if (stored == "demo") return stored;
    try {
        std::error_code ec;
        if (stored.rfind("lib:", 0) == 0) {
            if (libraryRoot.empty()) return stored;
            const fs::path p = pathFromUtf8(libraryRoot) / pathFromUtf8(stored.substr(4));
            return resolvePath(utf8(p.lexically_normal()));
        }
        const std::string direct = resolvePath(stored);
        if (fs::exists(pathFromUtf8(direct), ec) || libraryRoot.empty()) return direct;
        // caminho antigo (outro PC, outra letra do SSD): procura a pasta do VS na biblioteca atual
        fs::path last = pathFromUtf8(stored);
        while (!last.empty() && last.filename().empty()) last = last.parent_path();
        if (last.extension() == ".palco") last = last.parent_path();  // .palco: procura a pasta dele
        if (!last.has_filename()) return direct;
        const std::string inLib = resolvePath(utf8(pathFromUtf8(libraryRoot) / last.filename()));
        if (fs::exists(pathFromUtf8(inLib), ec)) return inLib;
        return direct;
    } catch (const std::exception&) {
        return stored;
    }
}

std::unique_ptr<Song> makeDemoSong(double sr, double bpm, int key, const std::string& title) {
    constexpr double kPi = 3.14159265358979323846;
    auto song = std::make_unique<Song>();
    song->title = title;
    song->sampleRate = sr;
    song->bpm = bpm;
    song->beatsPerBar = 4;
    song->key = ((key % 12) + 12) % 12;
    song->sections = {{"Intro", 1, 4}, {"Verso", 5, 8}, {"Refrao", 13, 8}, {"Final", 21, 4}};
    const int64_t len = song->sectionEnd(3);
    // Acordes por seção: I, vi, IV, V no tom da música.
    const double tonic = 130.81 * std::pow(2.0, song->key / 12.0);
    const double roots[] = {tonic, tonic * std::pow(2.0, -3 / 12.0), tonic * std::pow(2.0, 5 / 12.0),
                            tonic * std::pow(2.0, 7 / 12.0)};

    auto makeStem = [&](const char* name, int ch, int busId) {
        Stem s;
        s.name = name;
        s.numChannels = ch;
        s.samples.assign(size_t(len) * size_t(ch), 0.0f);
        s.bus = busId;
        return s;
    };
    Stem band = makeStem("teclado", 2, BusBand);
    Stem bass = makeStem("baixo", 1, BusBand);
    Stem guide = makeStem("guia", 1, BusGuide);
    for (int64_t f = 0; f < len; ++f) {
        const int s = std::max(0, song->sectionAt(f));
        const double t = double(f) / sr, r = roots[s];
        const double chord = std::sin(2 * kPi * r * 2 * t) + 0.6 * std::sin(2 * kPi * r * 2.52 * t) +
                             0.5 * std::sin(2 * kPi * r * 3 * t);
        band.samples[size_t(f) * 2] = float(0.12 * chord);
        band.samples[size_t(f) * 2 + 1] = float(0.12 * chord * 0.9);
        bass.samples[size_t(f)] = float(0.25 * std::sin(2 * kPi * r * 0.5 * t));
    }
    // Guia: um bipe por seção, um compasso antes dela começar (tom diferente por seção).
    for (int s = 1; s < int(song->sections.size()); ++s) {
        const int64_t at = song->sectionStart(s) - int64_t(song->framesPerBar());
        for (int b = 0; b <= s; ++b) {
            const int64_t start = at + int64_t(b * 0.15 * sr);
            for (int64_t i = 0; i < int64_t(0.1 * sr) && start + i < len; ++i)
                guide.samples[size_t(start + i)] = float(0.4 * std::sin(2 * kPi * 660 * double(i) / sr));
        }
    }
    song->stems = {std::move(band), std::move(bass), std::move(guide)};
    assignStemGroups(*song);
    song->finalize();
    return song;
}

bool loadSetlistFile(const std::string& path, double sampleRate, LoadedSetlist& out, std::string& error) {
    const fs::path file = pathFromUtf8(path);
    std::ifstream in(file);
    if (!in) {
        error = "arquivo não encontrado: " + path;
        return false;
    }
    out = LoadedSetlist{};
    const fs::path dir = file.parent_path();
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        stripComment(line);
        std::istringstream ss(line);
        std::string cmd;
        if (!(ss >> cmd)) continue;
        const std::string where = "linha " + std::to_string(lineNo) + ": ";
        if (cmd == "title") {
            std::getline(ss >> std::ws, out.title);
            continue;
        }
        if (cmd != "song") {
            error = where + "comando desconhecido '" + cmd + "'";
            return false;
        }
        std::string target;
        readToken(ss, target);
        std::unique_ptr<Song> song;
        if (target == "demo") {
            double bpm = 90;
            std::string k = "C";
            ss >> bpm >> k;
            if (!ss) ss.clear();
            song = makeDemoSong(sampleRate, bpm, std::max(0, parseKey(k)), "Demo " + std::to_string(out.songs.size() + 1));
        } else {
            fs::path p = pathFromUtf8(target);
            if (p.is_relative()) p = dir / p;
            std::string err;
            song = openSong(utf8(p), sampleRate, err);
            if (!song) {
                error = where + err;
                return false;
            }
        }
        Transition t;
        std::string mode;
        if (ss >> mode) {
            if (mode == "stop") t.mode = TransitionMode::Stop;
            else if (mode == "auto") { t.mode = TransitionMode::AutoAdvance; ss >> t.gapSeconds; }
            else if (mode == "crossfade") { t.mode = TransitionMode::Crossfade; ss >> t.crossfadeSeconds; }
            else {
                error = where + "transição deve ser stop, auto ou crossfade";
                return false;
            }
        }
        out.songs.push_back(std::move(song));
        out.transitions.push_back(t);
    }
    if (out.songs.empty()) {
        error = "a setlist não tem músicas";
        return false;
    }
    return true;
}

LoadedSetlist makeDemoSetlist(double sr) {
    LoadedSetlist s;
    s.title = "Setlist demo";
    s.songs.push_back(makeDemoSong(sr, 90, 4, "Demo em E"));
    s.songs.push_back(makeDemoSong(sr, 120, 9, "Demo em A"));
    s.songs.push_back(makeDemoSong(sr, 72, 2, "Demo em D"));
    Transition crossfade{TransitionMode::Crossfade, 0.0, 4.0};
    Transition autoAdvance{TransitionMode::AutoAdvance, 2.0, 0.0};
    s.transitions = {crossfade, autoAdvance, Transition{}};
    return s;
}

std::unique_ptr<Song> openMedleyFile(const std::string& path, const std::string& libRoot, std::string& err) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    if (!in) {
        err = "não consegui abrir o medley";
        return nullptr;
    }
    std::stringstream buf;
    buf << in.rdbuf();
    Medley m;
    if (!medleyFromText(buf.str(), m, err)) return nullptr;
    std::map<std::string, std::unique_ptr<Song>> cache;
    std::vector<const Song*> src;
    for (const auto& seg : m.segments) {
        if (seg.rest) {  // compassos vazios: sem VS
            src.push_back(nullptr);
            continue;
        }
        const std::string real = fromSetlistPath(seg.source, libRoot);
        auto it = cache.find(real);
        if (it == cache.end()) {
            std::string e2;
            auto s = openSong(real, 48000, e2, nullptr);
            if (!s) {
                err = "trecho de " + real + ": " + e2;
                return nullptr;
            }
            it = cache.emplace(real, std::move(s)).first;
        }
        src.push_back(it->second.get());
    }
    return buildMedleySong(m, src, err);  // os pedaços guardam o áudio (shared_ptr): os VS podem ser fechados
}
}  // namespace palco
