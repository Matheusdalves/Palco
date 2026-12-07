#include "palco/MidiControl.h"

#include <sstream>

namespace palco {

MidiController::MidiController(Engine& engine) : engine_(engine) { useDefaultMap(); }

void MidiController::useDefaultMap() {
    using K = MidiBinding::Kind;
    bindings_.clear();
    bindings_.push_back({K::ProgramChange, -1, -1, MidiAction::GoToSong, 0, true});
    bindings_.push_back({K::Note, -1, 36, MidiAction::PlayPause, 0, false});
    bindings_.push_back({K::Note, -1, 37, MidiAction::NextSong, 0, false});
    bindings_.push_back({K::Note, -1, 38, MidiAction::PreviousSong, 0, false});
    bindings_.push_back({K::Note, -1, 39, MidiAction::ToggleLoop, 0, false});
    bindings_.push_back({K::Note, -1, 40, MidiAction::StopAtSectionEnd, 0, false});
    bindings_.push_back({K::Note, -1, 41, MidiAction::TogglePad, 0, false});
    for (int i = 0; i < 12; ++i) bindings_.push_back({K::Note, -1, 48 + i, MidiAction::JumpSection, i + 1, false});
    bindings_.push_back({K::ControlChange, -1, 64, MidiAction::PlayPause, 0, false});
}

bool MidiController::loadMap(const std::string& text, std::string& error) {
    using K = MidiBinding::Kind;
    std::vector<MidiBinding> out;
    std::istringstream in(text);
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        if (auto h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream ss(line);
        std::string kind, num, action;
        if (!(ss >> kind)) continue;
        auto fail = [&](const std::string& why) {
            error = "linha " + std::to_string(lineNo) + ": " + why;
            return false;
        };
        if (!(ss >> num >> action)) return fail("use '<note|cc|program> <número|*> <ação> [argumento] [ch N]'");
        MidiBinding b;
        if (kind == "note") b.kind = K::Note;
        else if (kind == "cc") b.kind = K::ControlChange;
        else if (kind == "program" || kind == "pc") b.kind = K::ProgramChange;
        else return fail("tipo desconhecido '" + kind + "'");
        if (num == "*") b.number = -1;
        else {
            try { b.number = std::stoi(num); } catch (...) { return fail("número inválido '" + num + "'"); }
            if (b.number < 0 || b.number > 127) return fail("número fora de 0..127");
        }
        bool needsArg = false;
        if (action == "playpause") b.action = MidiAction::PlayPause;
        else if (action == "play") b.action = MidiAction::Play;
        else if (action == "pause") b.action = MidiAction::Pause;
        else if (action == "next") b.action = MidiAction::NextSong;
        else if (action == "prev") b.action = MidiAction::PreviousSong;
        else if (action == "loop") b.action = MidiAction::ToggleLoop;
        else if (action == "stopend") b.action = MidiAction::StopAtSectionEnd;
        else if (action == "pad") b.action = MidiAction::TogglePad;
        else if (action == "song") { b.action = MidiAction::GoToSong; needsArg = true; }
        else if (action == "section") { b.action = MidiAction::JumpSection; needsArg = true; }
        else if (action == "sectionnow") { b.action = MidiAction::JumpSectionNow; needsArg = true; }
        else if (action == "sectionend") { b.action = MidiAction::JumpSectionAtEnd; needsArg = true; }
        else return fail("ação desconhecida '" + action + "'");

        std::string tok;
        while (ss >> tok) {
            if (tok == "ch") {
                if (!(ss >> b.channel) || b.channel < 1 || b.channel > 16) return fail("canal deve ser 1..16");
            } else if (needsArg && b.argument == 0 && !b.argumentFromValue) {
                try { b.argument = std::stoi(tok); } catch (...) { return fail("argumento inválido '" + tok + "'"); }
                if (b.argument < 1) return fail("músicas e seções começam em 1");
            } else {
                return fail("texto sobrando '" + tok + "'");
            }
        }
        if (needsArg && b.argument == 0) {
            if (b.kind == K::ProgramChange || b.number == -1) b.argumentFromValue = true;
            else return fail("falta o número da música/seção");
        }
        out.push_back(b);
    }
    bindings_ = std::move(out);
    return true;
}

bool MidiController::handleMessage(const uint8_t* data, size_t size) {
    using K = MidiBinding::Kind;
    if (size < 2) return false;
    const int status = data[0] & 0xF0;
    const int channel = (data[0] & 0x0F) + 1;
    K kind;
    int number = data[1] & 0x7F;
    int value = 0;
    if (status == 0x90 && size >= 3) {
        value = data[2] & 0x7F;
        if (value == 0) return false;  // note on com velocidade 0 = note off
        kind = K::Note;
    } else if (status == 0xB0 && size >= 3) {
        value = data[2] & 0x7F;
        if (value < 64) return false;  // só reage ao apertar o pedal
        kind = K::ControlChange;
    } else if (status == 0xC0) {
        kind = K::ProgramChange;
        value = number;
    } else {
        return false;
    }
    bool fired = false;
    for (const auto& b : bindings_) {
        if (b.kind != kind) continue;
        if (b.channel != -1 && b.channel != channel) continue;
        if (b.number != -1 && b.number != number) continue;
        run(b, kind == K::ProgramChange ? value : number);
        fired = true;
    }
    return fired;
}

void MidiController::run(const MidiBinding& b, int value) {
    if (intercept && intercept(b.action)) return;
    // argumentFromValue: program/nota 0 vira música/seção 1.
    const int arg = (b.argumentFromValue ? value + 1 : b.argument) - 1;
    switch (b.action) {
        case MidiAction::PlayPause: engine_.isPlaying() ? engine_.pause() : engine_.play(); break;
        case MidiAction::Play: engine_.play(); break;
        case MidiAction::Pause: engine_.pause(); break;
        case MidiAction::NextSong: engine_.nextSong(); break;
        case MidiAction::PreviousSong: engine_.previousSong(); break;
        case MidiAction::GoToSong: engine_.goToSong(arg); break;
        case MidiAction::JumpSection: engine_.jumpToSection(arg, Quantize::NextBar); break;
        case MidiAction::JumpSectionNow: engine_.jumpToSection(arg, Quantize::Immediate); break;
        case MidiAction::JumpSectionAtEnd: engine_.jumpToSection(arg, Quantize::SectionEnd); break;
        case MidiAction::ToggleLoop: engine_.setLoopSection(!engine_.isLoopEnabled()); break;
        case MidiAction::StopAtSectionEnd: engine_.setStopAtSectionEnd(true); break;
        case MidiAction::TogglePad: engine_.setPadEnabled(!engine_.isPadEnabled()); break;
    }
}

}  // namespace palco
