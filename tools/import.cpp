// Reconhece uma pasta de VS e cria o arquivo .palco dela.
//
//   palco_import <pasta do VS> [--dry]       (--dry só mostra, não grava)
//   palco_import --all <pasta com várias pastas de VS>
//   --voz <modelo>: modelo de voz para entender as falas da guia. Sem a opção,
//   usa modelos/ggml-base-q5_1.bin ao lado do programa, se existir.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "Utf8Args.h"
#include "palco/Import.h"
#include "palco/SongLoader.h"

namespace fs = std::filesystem;

static const char* kKeys[] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};

static bool importOne(const std::string& folder, bool dry) {
    std::string err;
    palco::ImportReport rep;
    auto song = palco::importFolder(folder, 48000, err, &rep);
    if (!song) {
        std::printf("ERRO  %s\n      %s\n", folder.c_str(), err.c_str());
        return false;
    }
    if (rep.fromPalcoFile) {
        std::printf("ok    %s (já tinha .palco, mantido)\n", song->title.c_str());
        return true;
    }
    std::printf("\n%s\n", song->title.c_str());
    std::printf("  Tom: %s (%s)   BPM: %g (%s)   Compasso: %d/4   Duração: %d:%02d\n",
                song->key >= 0 ? kKeys[song->key] : "?", song->key >= 0 ? rep.keySource.c_str() : "não achei",
                song->bpm, rep.bpmSource.c_str(), song->beatsPerBar, int(song->lengthFrames / 48000 / 60),
                int(song->lengthFrames / 48000 % 60));
    for (const auto& s : rep.stems) std::printf("  %-10s %s\n", s.role.c_str(), s.file.c_str());
    if (!rep.guideWords.empty()) {
        std::printf("  Falas da guia:\n");
        for (const auto& w : rep.guideWords) std::printf("    %s\n", w.c_str());
    }
    std::printf("  Seções (%s):\n", rep.sectionSource.c_str());
    for (int i = 0; i < int(song->sections.size()); ++i) {
        const auto& sec = song->sections[size_t(i)];
        const int64_t f = song->sectionStart(i);
        const int64_t t = f < 0 ? 0 : f / int64_t(song->sampleRate);
        std::printf("    %-14s compasso %3d, %3d compassos, começa em %d:%02d\n", sec.name.c_str(), sec.startBar,
                    sec.lengthBars, int(t / 60), int(t % 60));
    }
    for (const auto& w : rep.warnings) std::printf("  aviso: %s\n", w.c_str());
    if (dry) return true;
    fs::path out = fs::u8path(rep.folder) / fs::u8path(song->title + ".palco");
    // Já existe um .palco com o mesmo nome escrito de outro jeito (acento NFD do Mac):
    // grava por cima dele em vez de criar um segundo.
    {
        std::error_code ec;
        const std::string want = palco::foldForCompare(song->title + ".palco");
        for (const auto& e : fs::directory_iterator(out.parent_path(), ec)) {
            const auto n = e.path().filename().u8string();
            if (palco::foldForCompare(std::string(n.begin(), n.end())) == want) {
                out = e.path();
                break;
            }
        }
    }    const auto u = out.u8string();
    if (!palco::writeSongFile(*song, rep, std::string(u.begin(), u.end()), err)) {
        std::printf("  ERRO: %s\n", err.c_str());
        return false;
    }
    std::printf("  gravado: %s\n", std::string(u.begin(), u.end()).c_str());
    return true;
}

int main(int argc, char** argv) {
    const auto args = utf8Args(argc, argv);
    if (args.size() < 2) {
        std::printf("uso: palco_import <pasta do VS> [--dry]\n     palco_import --all <pasta com várias pastas de VS> [--dry]\n");
        return 1;
    }
    bool dry = false, all = false;
    std::string folder, model;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--dry") dry = true;
        else if (args[i] == "--all") all = true;
        else if (args[i] == "--voz" && i + 1 < args.size()) model = args[++i];
        else folder = args[i];
    }
    if (model.empty()) {
        std::error_code ec;
        const fs::path exe = fs::absolute(fs::u8path(args[0]), ec);
        const fs::path guess = exe.parent_path() / "modelos" / "ggml-base-q5_1.bin";
        if (fs::exists(guess, ec)) {
            const auto u = guess.u8string();
            model = std::string(u.begin(), u.end());
        }
    }
    if (!model.empty()) {
        std::printf("modelo de voz: %s\n", model.c_str());
        palco::setSpeechModel(model);
    }
    if (!all) return importOne(folder, dry) ? 0 : 1;

    int ok = 0, fail = 0;
    std::error_code ec;
    std::vector<fs::path> dirs;
    for (const auto& e : fs::directory_iterator(fs::u8path(folder), ec))
        if (e.is_directory()) dirs.push_back(e.path());
    std::sort(dirs.begin(), dirs.end());
    for (const auto& d : dirs) {
        const auto u = d.u8string();
        (importOne(std::string(u.begin(), u.end()), dry) ? ok : fail)++;
    }
    std::printf("\n%d pasta(s) reconhecida(s), %d com erro.\n", ok, fail);
    return fail ? 1 : 0;
}
