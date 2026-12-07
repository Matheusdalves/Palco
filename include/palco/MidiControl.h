#pragma once
// Controle do motor por MIDI: pedaleiras, teclados e controladores.
// Não depende de driver: recebe bytes MIDI crus (de RtMidi, CoreMIDI, Android
// MIDI, Web MIDI...) e chama os métodos de controle do Engine.
#include <functional>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "palco/Engine.h"

namespace palco {

enum class MidiAction {
    PlayPause, Play, Pause, NextSong, PreviousSong, GoToSong,
    JumpSection, JumpSectionNow, JumpSectionAtEnd, ToggleLoop, StopAtSectionEnd, TogglePad
};

struct MidiBinding {
    enum class Kind { Note, ControlChange, ProgramChange } kind = Kind::Note;
    int channel = -1;          // 1..16, ou -1 para qualquer canal
    int number = -1;           // nota ou CC; -1 = qualquer (útil para program change)
    MidiAction action = MidiAction::PlayPause;
    int argument = 0;          // música ou seção (começando em 1)
    bool argumentFromValue = false;  // usa o número recebido (program 0 -> música 1)
};

class MidiController {
public:
    explicit MidiController(Engine& engine);

    // Mapa padrão:
    //   Program Change N       -> vai para a música N+1
    //   Nota 36 (C1)           -> tocar/pausar
    //   Nota 37 / 38           -> próxima / anterior música
    //   Nota 39                -> liga/desliga loop da seção
    //   Nota 40                -> parar no fim da seção
    //   Nota 41                -> liga/desliga pad
    //   Notas 48..59 (C2..B2)  -> seções 1..12 no próximo compasso
    //   CC 64 (sustain) >= 64  -> tocar/pausar (pedal simples)
    void useDefaultMap();

    // Lê um mapa em texto. Uma regra por linha, '#' inicia comentário:
    //   note 36 playpause
    //   note 48 section 1          (section, sectionnow, sectionend)
    //   cc 80 next                 (next, prev, loop, stopend, pad, play, pause)
    //   program * song             (programa recebido = música)
    //   note 60 song 3 ch 10       (canal opcional, 1..16)
    // Substitui o mapa atual. Em caso de erro, mantém o atual e explica em error.
    bool loadMap(const std::string& text, std::string& error);

    // Processa uma mensagem MIDI. Retorna true se acionou alguma ação.
    bool handleMessage(const uint8_t* data, size_t size);

    // Opcional: chamado (na thread do MIDI) antes de cada ação; devolver true = a interface
    // cuida dela e o padrão não roda. Definir antes de começar a receber MIDI.
    std::function<bool(MidiAction)> intercept;

    const std::vector<MidiBinding>& bindings() const { return bindings_; }

private:
    void run(const MidiBinding& b, int value);

    Engine& engine_;
    std::vector<MidiBinding> bindings_;
};

}  // namespace palco
