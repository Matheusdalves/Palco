#include "palco/SongLoader.h"

#include <cmath>
#include <fstream>
#include <sstream>

#include "miniaudio.h"

namespace palco {

namespace {

int parseBus(const std::string& s) {
    if (s == "click") return BusClick;
    if (s == "guide" || s == "guia") return BusGuide;
    if (s == "pad") return BusPad;
    return BusBand;
}

std::string directoryOf(const std::string& path) {
    const auto p = path.find_last_of("/\\");
    return p == std::string::npos ? std::string() : path.substr(0, p + 1);
}

bool decodeFile(const std::string& path, double sampleRate, Stem& stem, std::string& error) {
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, ma_uint32(sampleRate));
    ma_decoder dec;
    if (ma_decoder_init_file(path.c_str(), &cfg, &dec) != MA_SUCCESS) {
        error = "não consegui abrir " + path;
        return false;
    }
    const ma_uint32 srcChannels = dec.outputChannels;
    if (srcChannels > 2) {  // reabre pedindo estéreo
        ma_decoder_uninit(&dec);
        cfg = ma_decoder_config_init(ma_format_f32, 2, ma_uint32(sampleRate));
        if (ma_decoder_init_file(path.c_str(), &cfg, &dec) != MA_SUCCESS) {
            error = "não consegui abrir " + path;
            return false;
        }
    }
    stem.numChannels = int(dec.outputChannels);
    stem.samples.clear();
    std::vector<float> chunk(4096 * size_t(stem.numChannels));
    for (;;) {
        ma_uint64 read = 0;
        ma_decoder_read_pcm_frames(&dec, chunk.data(), 4096, &read);
        if (read == 0) break;
        stem.samples.insert(stem.samples.end(), chunk.begin(), chunk.begin() + std::ptrdiff_t(read * stem.numChannels));
    }
    ma_decoder_uninit(&dec);
    return true;
}

}  // namespace

std::unique_ptr<Song> loadSongFile(const std::string& path, double sampleRate, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "arquivo não encontrado: " + path;
        return nullptr;
    }
    auto song = std::make_unique<Song>();
    song->sampleRate = sampleRate;
    const std::string dir = directoryOf(path);
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        if (auto h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream ss(line);
        std::string key;
        if (!(ss >> key)) continue;
        if (key == "title") {
            std::getline(ss >> std::ws, song->title);
        } else if (key == "bpm") {
            ss >> song->bpm;
        } else if (key == "beats") {
            ss >> song->beatsPerBar;
        } else if (key == "key") {
            std::string k;
            ss >> k;
            song->key = parseKey(k);
            if (song->key < 0) {
                error = "linha " + std::to_string(lineNo) + ": tom inválido '" + k + "'";
                return nullptr;
            }
        } else if (key == "section") {
            Section s;
            if (!(ss >> s.name >> s.startBar >> s.lengthBars)) {
                error = "linha " + std::to_string(lineNo) + ": use 'section Nome compassoInicial numCompassos'";
                return nullptr;
            }
            song->sections.push_back(s);
        } else if (key == "stem") {
            std::string file, bus = "band";
            ss >> file >> bus;
            Stem stem;
            stem.name = file;
            stem.bus = parseBus(bus);
            if (!decodeFile(dir + file, sampleRate, stem, error)) return nullptr;
            song->stems.push_back(std::move(stem));
        } else {
            error = "linha " + std::to_string(lineNo) + ": comando desconhecido '" + key + "'";
            return nullptr;
        }
    }
    if (song->bpm <= 0 || song->beatsPerBar <= 0) {
        error = "bpm e beats precisam ser positivos";
        return nullptr;
    }
    song->finalize();
    return song;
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
    std::ifstream in(path);
    if (!in) {
        error = "arquivo não encontrado: " + path;
        return false;
    }
    out = LoadedSetlist{};
    const std::string dir = directoryOf(path);
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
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
        std::string file;
        ss >> file;
        std::unique_ptr<Song> song;
        if (file == "demo") {
            double bpm = 90;
            std::string k = "C";
            ss >> bpm >> k;
            ss.clear();
            song = makeDemoSong(sampleRate, bpm, std::max(0, parseKey(k)), "Demo " + std::to_string(out.songs.size() + 1));
        } else {
            std::string err;
            song = loadSongFile(dir + file, sampleRate, err);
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
