#pragma once
// Todos os caminhos e textos aqui são UTF-8 (inclusive no Windows).
#include <memory>
#include <string>
#include <vector>

#include "palco/Song.h"

namespace palco {

// Lê um arquivo de música em texto simples (.palco). Exemplo:
//
//   title Minha Música
//   bpm 72
//   beats 4
//   key E                    # tom (usado pelo pad contínuo)
//   offset 0.5               # segundos de silêncio antes do tempo 1 (opcional)
//   click off                # o VS já tem click; o motor só faz a contagem
//   section Intro 1 4        # nome, compasso inicial, número de compassos
//   section Verso 5 8
//   stem "01 Bateria.wav" band   # arquivo (relativo a este .palco) e barramento
//   stem "02 Guia.wav" guide     # barramentos: band, click, guide, pad
//
// Os stems (WAV, FLAC ou MP3) são decodificados e convertidos para sampleRate.
std::unique_ptr<Song> loadSongFile(const std::string& path, double sampleRate, std::string& error);

// ---- Importação de VS (pasta com um arquivo de áudio por instrumento) ----

struct ImportReport {
    std::string folder;
    struct StemInfo { std::string file, role; int bus; };
    std::vector<StemInfo> stems;
    std::string keySource, bpmSource;  // de onde veio o tom e o BPM
    std::string sectionSource;         // marcadores do WAV, falas da guia ou nenhuma
    std::vector<std::string> guideWords;  // "1:18  Chorus" — o que a guia falou (com reconhecimento de voz)
    std::vector<std::string> warnings;
    bool fromPalcoFile = false;        // a pasta já tinha um .palco
};

// Modelo de voz (whisper, ex.: ggml-base-q5_1.bin) para entender as falas da
// guia ao importar. Vazio desliga. Carregado só na primeira vez que for usado.
void setSpeechModel(const std::string& modelPathUtf8);

// Abre uma pasta de VS. Se ela tiver um .palco, usa esse arquivo. Senão,
// reconhece os stems pelo nome, o tom e o BPM pelo nome da pasta ou dos
// arquivos, e o BPM e o início da música pelo stem de click.
std::unique_ptr<Song> importFolder(const std::string& folder, double sampleRate, std::string& error,
                                   ImportReport* report = nullptr);

// Escreve o .palco de uma música importada (para editar seções depois).
bool writeSongFile(const Song& song, const ImportReport& report, const std::string& path, std::string& error);
// Linhas dos arranjos ("arrangement", "item", "active_arrangement") no formato do .palco;
// vazio se a música não tem arranjos.
std::string arrangementLines(const Song& song);

// Acha o caminho mesmo se os acentos estiverem gravados de outro jeito (NFC/NFD).
std::string resolvePath(const std::string& pathUtf8);

// Cancelar importações em andamento (ex.: ao fechar o programa): importFolder devolve erro
// "importação cancelada" logo, sem gravar nada. Vale para todas as threads até desligar.
void setImportCancel(bool cancel);
bool importCancelled();

// Abre o que o usuário apontar: pasta de VS ou arquivo .palco.
std::unique_ptr<Song> openSong(const std::string& path, double sampleRate, std::string& error,
                               ImportReport* report = nullptr);

// ---- Biblioteca de VS (uma pasta com um VS por subpasta) ----

struct VsInfo {
    std::string folder;     // pasta do VS (onde estão os stems)
    std::string palcoFile;  // .palco usado ("" = ainda não importado)
    std::string title;      // nome da música
    std::string artist;     // o que vem depois de " - " no nome (sem tom e BPM), se houver
    int key = -1;           // 0..11, -1 = não encontrado
    double bpm = 0;
    int beatsPerBar = 4;
    double seconds = 0;     // duração pelo cabeçalho dos WAV (0 = não deu para saber)
    int stems = 0;
    bool ready = false;     // tem .palco válido (com stems que existem)
    std::string problem;    // por que não está pronto, quando tem .palco
};

// Lê um VS sem decodificar áudio e sem gravar nada: nomes, .palco e cabeçalhos dos WAV.
// false se a pasta não tiver áudio nem .palco.
bool scanVs(const std::string& folder, VsInfo& out);
// Todos os VS de uma pasta-biblioteca (subpastas), em ordem de nome. Só leitura.
std::vector<VsInfo> scanLibrary(const std::string& root);
// "What a God - Move of God [A] 79bpm" -> nome "What a God", artista "Move of God".
void splitTitleArtist(const std::string& text, std::string& title, std::string& artist);
// Onde gravar o .palco de uma música importada: <pasta do VS>/<título>.palco (sem caracteres proibidos).
std::string defaultPalcoPath(const Song& song, const ImportReport& report);
// Prepara um VS novo: importa (stems, BPM, seções pela guia…) e grava o .palco na pasta.
// Se já houver .palco, só devolve o caminho dele.
bool prepareVs(const std::string& folder, double sampleRate, std::string& palcoPath, std::string& error);

// Setlist portátil: música dentro da biblioteca é guardada como "lib:<caminho relativo>"
// (ex.: "lib:Estações - C - 76 BPM"); fora dela, o caminho fica como está.
std::string toSetlistPath(const std::string& source, const std::string& libraryRoot);
// Caminho real: "lib:X" -> <biblioteca>/X. Um caminho absoluto que não existe mais (outro PC,
// outra letra do SSD) é procurado pelo nome da pasta na biblioteca atual.
std::string fromSetlistPath(const std::string& stored, const std::string& libraryRoot);

// Música de demonstração sintetizada, para testar roteamento sem ter stems.
// key: 0=C ... 11=B.
std::unique_ptr<Song> makeDemoSong(double sampleRate, double bpm = 90, int key = 0, const std::string& title = "Demo");

struct LoadedSetlist {
    std::string title;
    std::vector<std::unique_ptr<Song>> songs;
    std::vector<Transition> transitions;  // transitions[i]: da música i para a i+1
};

// Lê uma setlist em texto (.setlist). Caminhos com espaço vão entre aspas.
//
//   title Culto de domingo
//   song "VS/Luz da Manhã [E] 72bpm" crossfade 4   # pasta de VS
//   song "Rio de Graça/musica.palco" auto 2         # arquivo .palco
//   song "VS/Ao Teu Altar" stop
//   song demo 120 A                                 # música demo (bpm, tom)
bool loadSetlistFile(const std::string& path, double sampleRate, LoadedSetlist& out, std::string& error);

// Setlist de demonstração com três músicas e os três tipos de transição.
LoadedSetlist makeDemoSetlist(double sampleRate);

// Medley (.medley): abre cada VS (caminhos "lib:" resolvidos com libRoot) e monta a música virtual.
std::unique_ptr<Song> openMedleyFile(const std::string& path, const std::string& libRoot, std::string& err);

}  // namespace palco
