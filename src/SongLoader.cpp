#include "palco/SongLoader.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

#include "miniaudio.h"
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
    auto open = [&](ma_decoder* dec, ma_uint32 channels) {
        ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, channels, ma_uint32(sampleRate));
#ifdef _WIN32
        return ma_decoder_init_file_w(path.wstring().c_str(), &cfg, dec) == MA_SUCCESS;
#else
        return ma_decoder_init_file(path.string().c_str(), &cfg, dec) == MA_SUCCESS;
#endif
    };
    ma_decoder dec;
    if (!open(&dec, 0)) {
        error = "não consegui abrir " + utf8(path);
        return false;
    }
    if (dec.outputChannels > 2) {  // reabre pedindo estéreo
        ma_decoder_uninit(&dec);
        if (!open(&dec, 2)) {
            error = "não consegui abrir " + utf8(path);
            return false;
        }
    }
    stem.numChannels = int(dec.outputChannels);
    stem.samples.clear();
    ma_uint64 total = 0;
    if (ma_decoder_get_length_in_pcm_frames(&dec, &total) == MA_SUCCESS && total > 0)
        stem.samples.reserve(size_t(total) * size_t(stem.numChannels));
    std::vector<float> chunk(4096 * size_t(stem.numChannels));
    for (;;) {
        ma_uint64 read = 0;
        ma_decoder_read_pcm_frames(&dec, chunk.data(), 4096, &read);
        if (read == 0) break;
        stem.samples.insert(stem.samples.end(), chunk.begin(), chunk.begin() + std::ptrdiff_t(read * ma_uint64(stem.numChannels)));
    }
    ma_decoder_uninit(&dec);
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
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (auto h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream ss(line);
        std::string key;
        if (!(ss >> key)) continue;
        const std::string where = "linha " + std::to_string(lineNo) + ": ";
        if (key == "title") {
            std::getline(ss >> std::ws, song->title);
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
    song->finalize();
    return song;
}

std::unique_ptr<Song> importFolder(const std::string& folder, double sampleRate, std::string& error,
                                   ImportReport* reportOut) {
    ImportReport report;
    fs::path dir = pathFromUtf8(folder);
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        error = "pasta não encontrada: " + folder;
        return nullptr;
    }
    // Zip extraído costuma ter uma pasta dentro da outra: desce enquanto só houver uma subpasta.
    for (int depth = 0; depth < 3; ++depth) {
        std::vector<fs::path> subdirs;
        bool hasAudio = false;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (e.is_directory()) subdirs.push_back(e.path());
            else if (isAudioFile(e.path()) || e.path().extension() == ".palco") hasAudio = true;
        }
        if (hasAudio || subdirs.size() != 1) break;
        dir = subdirs.front();
    }
    report.folder = utf8(dir);

    std::vector<fs::path> audio;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        if (e.path().extension() == ".palco") {
            report.fromPalcoFile = true;
            auto song = loadSongFile(utf8(e.path()), sampleRate, error);
            if (song && reportOut) *reportOut = report;
            return song;
        }
        if (isAudioFile(e.path())) audio.push_back(e.path());
    }
    if (audio.empty()) {
        error = "nenhum arquivo de áudio (WAV, MP3 ou FLAC) em " + report.folder;
        return nullptr;
    }
    std::sort(audio.begin(), audio.end());

    auto song = std::make_unique<Song>();
    song->sampleRate = sampleRate;
    const std::string folderName = utf8(dir.filename());
    song->title = cleanTitle(folderName);

    const Stem* clickStem = nullptr;
    for (const auto& file : audio) {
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
        const ClickAnalysis a = analyzeClick(clickStem->samples.data(), clickStem->numFrames(), clickStem->numChannels, sampleRate);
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
        } else {
            report.warnings.push_back("não consegui analisar o click");
        }
    }
    if (song->bpm <= 0) {
        song->bpm = 120;
        report.bpmSource = "padrão (não encontrado)";
        report.warnings.push_back("BPM não encontrado; usei 120. Ajuste no .palco ou coloque '72bpm' no nome da pasta");
    }

    // Sem marcadores: uma seção só com a música inteira. As seções se marcam depois.
    int64_t len = 0;
    for (const auto& st : song->stems) len = std::max(len, st.numFrames());
    const int bars = std::max(1, int(std::ceil(double(len - song->gridOffset) / song->framesPerBar())));
    song->sections = {{"Música", 1, bars}};
    report.warnings.push_back("seções ainda não marcadas: a música inteira é uma seção só");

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
    out << "bpm " << song.bpm << "        # fonte: " << report.bpmSource << "\n";
    out << "beats " << song.beatsPerBar << "\n";
    if (song.key >= 0) out << "key " << keys[song.key] << "         # fonte: " << report.keySource << "\n";
    if (song.gridOffset) out << "offset " << double(song.gridOffset) / song.sampleRate << "  # silêncio antes do tempo 1 (s)\n";
    if (!song.generateClick) out << "click off       # o VS já tem click\n";
    out << "\n# Seções: nome, compasso inicial, número de compassos. Exemplo:\n"
           "#   section Intro 1 4\n#   section Verso 5 8\n";
    for (const auto& s : song.sections) out << "section " << quoteIfNeeded(s.name) << " " << s.startBar << " " << s.lengthBars << "\n";
    out << "\n";
    for (const auto& st : report.stems)
        out << "stem " << quoteIfNeeded(st.file) << " " << busName(st.bus) << "    # " << st.role << "\n";
    return bool(out);
}

std::unique_ptr<Song> openSong(const std::string& path, double sampleRate, std::string& error, ImportReport* report) {
    std::error_code ec;
    if (fs::is_directory(pathFromUtf8(path), ec)) return importFolder(path, sampleRate, error, report);
    return loadSongFile(path, sampleRate, error);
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

    Stem band{"teclado", 2, std::vector<float>(size_t(len) * 2), BusBand};
    Stem bass{"baixo", 1, std::vector<float>(size_t(len)), BusBand};
    Stem guide{"guia", 1, std::vector<float>(size_t(len)), BusGuide};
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
        if (auto h = line.find('#'); h != std::string::npos) line.resize(h);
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

}  // namespace palco
