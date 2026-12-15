#include "palco/Medley.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <sstream>

namespace palco {

std::string medleyToText(const Medley& m) {
    std::ostringstream o;
    o << "# Medley do Palco: os VS originais não são alterados\n";
    o << "nome " << m.name << "\n";
    o << "# trecho <tom> <andamento %> <junção 0 corte|1 crossfade> <compassos do crossfade> <compassos de pausa> <seção>\\t<VS>\\t<rótulo>\n";
    for (const auto& s : m.segments)
        if (s.rest)
            o << "compassos " << s.restBars << " " << s.restRef << " " << (s.restClick ? 1 : 0) << " " << (s.restCount ? 1 : 0) << " " << (s.restPad ? 1 : 0)
              << "\t" << s.label << "\n";
        else
            o << "trecho " << s.transpose << " " << s.tempoPct << " " << s.join << " " << s.xfadeBars << " " << s.gapBars << " " << (s.section + 1) << "\t"
          << s.source << "\t" << s.label << "\n";
    return o.str();
}

bool medleyFromText(const std::string& text, Medley& m, std::string& err) {
    m = Medley{};
    std::istringstream in(text);
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        ++n;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (n == 1 && line.size() >= 3 && (unsigned char)line[0] == 0xEF) line = line.substr(3);
        if (line.rfind("nome ", 0) == 0) m.name = line.substr(5);
        else if (line.rfind("compassos ", 0) == 0) {  // compassos vazios
            const size_t t1 = line.find('\t');
            std::istringstream ss(line.substr(10, t1 == std::string::npos ? std::string::npos : t1 - 10));
            MedleySegment s;
            s.rest = true;
            int ck = 1, ct = 0, pd = 1;
            if (!(ss >> s.restBars >> s.restRef >> ck >> ct >> pd)) {
                err = "linha " + std::to_string(n) + ": compassos inválidos";
                return false;
            }
            s.restBars = std::clamp(s.restBars, 1, 16);
            s.restRef = std::clamp(s.restRef, 0, 1);
            s.restClick = ck != 0;
            s.restCount = ct != 0;
            s.restPad = pd != 0;
            if (t1 != std::string::npos) s.label = line.substr(t1 + 1);
            m.segments.push_back(s);
        }
        else if (line.rfind("trecho ", 0) == 0) {
            const size_t t1 = line.find('\t');
            if (t1 == std::string::npos) {
                err = "linha " + std::to_string(n) + ": trecho sem VS";
                return false;
            }
            std::istringstream ss(line.substr(7, t1 - 7));
            MedleySegment s;
            int sec = 1;
            if (!(ss >> s.transpose >> s.tempoPct >> s.join >> s.xfadeBars >> s.gapBars >> sec)) {
                err = "linha " + std::to_string(n) + ": trecho inválido";
                return false;
            }
            const size_t t2 = line.find('\t', t1 + 1);
            s.source = line.substr(t1 + 1, t2 == std::string::npos ? std::string::npos : t2 - t1 - 1);
            if (t2 != std::string::npos) s.label = line.substr(t2 + 1);
            s.section = std::max(0, sec - 1);
            s.transpose = std::clamp(s.transpose, -12, 12);
            s.tempoPct = std::clamp(s.tempoPct, -20, 20);
            s.join = std::clamp(s.join, 0, 1);
            s.xfadeBars = std::clamp(s.xfadeBars, 1, 4);
            s.gapBars = std::clamp(s.gapBars, -1, 8);
            m.segments.push_back(s);
        }
    }
    if (m.name.empty()) m.name = "Medley";
    return true;
}

std::unique_ptr<Song> buildMedleySong(const Medley& m, const std::vector<const Song*>& src, std::string& err) {
    if (m.segments.empty() || src.size() != m.segments.size()) {
        err = "medley vazio";
        return nullptr;
    }
    const Song* any = nullptr;
    for (size_t i = 0; i < src.size(); ++i) {
        if (m.segments[i].rest) continue;  // compassos vazios: sem VS
        if (!src[i] || m.segments[i].section < 0 || m.segments[i].section >= int(src[i]->sections.size())) {
            err = "trecho " + std::to_string(i + 1) + ": seção não encontrada no VS";
            return nullptr;
        }
        if (!any) any = src[i];
    }
    if (!any) {
        err = "o medley só tem compassos vazios";
        return nullptr;
    }
    auto out = std::make_unique<Song>();
    const double sr = any->sampleRate;
    out->title = m.name;
    out->sampleRate = sr;
    out->isMedley = true;
    out->generateClick = true;
    const int64_t edge = std::llround(sr * 0.005);  // 5 ms nas emendas: sem estalo

    // Faixas do medley: papel + grupo + ordem dentro do grupo (bateria 1 com bateria 1…).
    std::map<std::string, int> lanes;
    auto laneFor = [&](const Song& s, size_t stemIdx) {
        const Stem& st = s.stems[stemIdx];
        int ord = 0;
        for (size_t j = 0; j < stemIdx; ++j)
            if (s.stems[j].bus == st.bus && stemOutBus(s.stems[j]) == stemOutBus(st)) ++ord;
        const std::string key = std::to_string(st.bus) + ":" + std::to_string(stemOutBus(st)) + ":" + std::to_string(ord);
        auto it = lanes.find(key);
        if (it != lanes.end()) return it->second;
        Stem lane;
        lane.name = st.name;
        lane.numChannels = 2;
        lane.bus = st.bus;
        lane.group = st.group;
        out->stems.push_back(std::move(lane));
        lanes[key] = int(out->stems.size()) - 1;
        return int(out->stems.size()) - 1;
    };

    int64_t F = 0, B = 0;
    int R = 1;
    struct SegPos { int64_t start = 0, end = 0; double fpb = 0; int bpb = 4; double k = 1; };
    std::vector<SegPos> pos(m.segments.size());
    bool anyPitch = false, anyCue = false;
    for (size_t i = 0; i < m.segments.size(); ++i) {
        const MedleySegment& seg = m.segments[i];
        if (seg.rest) {  // compassos vazios: andamento/compasso/tom do trecho seguinte (ou anterior); a banda fica em silêncio
            int ref = -1;
            for (int d = 0; d < 2 && ref < 0; ++d) {
                const bool next = (seg.restRef == 0) == (d == 0);
                for (int j = int(i) + (next ? 1 : -1); j >= 0 && j < int(m.segments.size()); j += next ? 1 : -1)
                    if (!m.segments[size_t(j)].rest) {
                        ref = j;
                        break;
                    }
            }
            const Song& rs = *src[size_t(ref)];
            const MedleySegment& rg = m.segments[size_t(ref)];
            const double k = 1.0 + double(rg.tempoPct) / 100.0;
            const double bpm = rs.bpm * k, fpb = sr * 60.0 / bpm;
            const int bpb = rs.beatsPerBar;
            TempoSeg rt{F, B, R, bpm, bpb, seg.restClick};
            rt.count = seg.restCount;  // contagem falada nos compassos vazios
            out->tempoMap.push_back(rt);
            const double semis = double(rs.transpose + rg.transpose) + rs.pitchFix - 12.0 * std::log2(k);
            const double cue = rs.pitchFix - 12.0 * std::log2(k);
            const int key = rs.key >= 0 ? (((rs.key + rs.transpose + rg.transpose) % 12) + 12) % 12 : -1;
            PitchSeg ps{F, semis, cue, key};
            ps.padOff = !seg.restPad;
            out->pitchMap.push_back(ps);
            anyPitch = anyPitch || std::fabs(semis) > 1e-9;
            anyCue = anyCue || std::fabs(cue) > 1e-9;
            const int64_t D = std::llround(double(seg.restBars) * bpb * fpb);
            out->sections.push_back({seg.label.empty() ? "Pausa " + std::to_string(seg.restBars) : seg.label, R, seg.restBars});
            pos[i] = {F, F + D, fpb, bpb, k};
            F += D;
            B += int64_t(seg.restBars) * bpb;
            R += seg.restBars;
            continue;
        }
        const Song& s = *src[i];
        const double k = 1.0 + double(seg.tempoPct) / 100.0;
        const double bpm = s.bpm * k, fpb = sr * 60.0 / bpm;
        const int bpb = s.beatsPerBar;
        const bool otherSong = i == 0 || src[i] != src[i - 1] || m.segments[i - 1].rest;
        const bool contiguous = !otherSong && seg.section == m.segments[i - 1].section + 1 && seg.tempoPct == m.segments[i - 1].tempoPct &&
                                seg.transpose == m.segments[i - 1].transpose;
        // contagem/pausa entre músicas: compassos com o click do trecho seguinte
        if (i > 0 && otherSong && seg.gapBars > 0) {
            out->tempoMap.push_back({F, B, R, bpm, bpb, true});
            out->sections.push_back({"Contagem", R, seg.gapBars});
            F += std::llround(double(seg.gapBars) * bpb * fpb);
            B += int64_t(seg.gapBars) * bpb;
            R += seg.gapBars;
        } else if (i > 0 && otherSong && seg.gapBars == -1) {
            // meio compasso (anacruse): os tempos finais do compasso, sem acento; a seção entra no tempo 1
            const int half = std::max(1, bpb / 2);
            TempoSeg ts{F, B, R, bpm, half, true};
            ts.noAccent = true;
            out->tempoMap.push_back(ts);
            out->sections.push_back({"Pausa \xC2\xBD", R, 1});
            F += std::llround(double(half) * fpb);
            B += half;
            R += 1;
        }
        out->tempoMap.push_back({F, B, R, bpm, bpb, s.generateClick});
        const double semis = double(s.transpose + seg.transpose) + s.pitchFix - 12.0 * std::log2(k);
        const double cue = s.pitchFix - 12.0 * std::log2(k);
        const int key = s.key >= 0 ? (((s.key + s.transpose + seg.transpose) % 12) + 12) % 12 : -1;
        out->pitchMap.push_back({F, semis, cue, key});
        anyPitch = anyPitch || std::fabs(semis) > 1e-9;
        anyCue = anyCue || std::fabs(cue) > 1e-9;
        const Section& sec = s.sections[size_t(seg.section)];
        const int L = sec.lengthBars;
        const int64_t D = std::llround(double(L) * bpb * fpb);
        const int64_t S0 = s.sectionStart(seg.section);  // frames do VS (no andamento dele)
        const bool xfade = i > 0 && otherSong && seg.join == 1 && seg.gapBars == 0 && !m.segments[i - 1].rest;
        const int64_t X = xfade ? std::min<int64_t>(std::llround(double(seg.xfadeBars) * pos[i - 1].bpb * pos[i - 1].fpb), pos[i - 1].end - pos[i - 1].start) : 0;
        if (xfade)  // a música anterior sai devagar nos últimos compassos dela
            for (auto& lane : out->stems)
                if (isMusicBus(stemOutBus(lane)))
                    for (auto& q : lane.pieces)
                        if (q.dst + q.len == F) q.fadeOut = std::max<int64_t>(edge, X);
        for (size_t j = 0; j < s.stems.size(); ++j) {
            const Stem& st = s.stems[j];
            if (!st.audio) continue;
            const int lane = laneFor(s, j);
            auto& pcs = out->stems[size_t(lane)].pieces;
            const bool music = isMusicBus(stemOutBus(st));
            if (contiguous && !pcs.empty() && pcs.back().dst + pcs.back().len == F && pcs.back().audio == st.audio) {
                pcs.back().len += D;  // seção seguinte da mesma música: o áudio continua
                continue;
            }
            StemPiece pc;
            pc.audio = st.audio;
            pc.rate = st.rate * k;
            pc.dst = F;
            pc.len = D;
            pc.src = double(S0) * st.rate;
            pc.fadeIn = edge;
            pc.fadeOut = edge;
            if (xfade && music) {  // começa antes, lendo o que vem antes da seção, e entra devagar
                const int64_t back = std::min<int64_t>(X, int64_t(pc.src / pc.rate));
                pc.dst -= back;
                pc.len += back;
                pc.src -= double(back) * pc.rate;
                pc.fadeIn = std::max<int64_t>(edge, back);
            }
            pcs.push_back(pc);
        }

        out->sections.push_back({seg.label.empty() ? sec.name : seg.label, R, L});
        pos[i] = {F, F + D, fpb, bpb, k};
        F += D;
        B += int64_t(L) * bpb;
        R += L;
    }
    // Guia: nos 2 compassos antes de cada trecho de outra música (ou fora de ordem), o aviso do
    // próprio VS daquele trecho (o que vem antes da seção), para a guia anunciar o trecho seguinte.
    for (size_t i = 1; i < m.segments.size(); ++i) {
        const MedleySegment& seg = m.segments[i];
        if (seg.rest) continue;
        const bool otherSong = src[i] != src[i - 1] || m.segments[i - 1].rest;
        const bool contiguous = !otherSong && seg.section == m.segments[i - 1].section + 1;
        if (contiguous) continue;
        const Song& s = *src[i];
        const int64_t P = std::min<int64_t>(std::llround(2.0 * pos[i].bpb * pos[i].fpb), pos[i].start);
        const int64_t S0 = s.sectionStart(seg.section);
        for (size_t j = 0; j < s.stems.size(); ++j) {
            const Stem& st = s.stems[j];
            if (st.bus != BusGuide || !st.audio) continue;
            auto& pcs = out->stems[size_t(laneFor(s, j))].pieces;
            const int64_t at = pos[i].start - P;
            for (auto& q : pcs)  // o que tocaria ali fica mais curto
                if (q.dst < pos[i].start && q.dst + q.len > at) {
                    q.len = std::max<int64_t>(0, at - q.dst);
                    q.fadeOut = std::min<int64_t>(q.len, edge);
                }
            StemPiece pc;
            pc.audio = st.audio;
            pc.rate = st.rate * pos[i].k;
            pc.dst = at;
            pc.len = P;
            pc.src = double(S0) * st.rate - double(P) * pc.rate;
            pc.fadeIn = pc.fadeOut = edge;
            if (pc.src < 0) {  // o VS não tem tanto antes da seção: encurta o aviso
                const int64_t cut = int64_t(std::ceil(-pc.src / pc.rate));
                pc.dst += cut;
                pc.len -= cut;
                pc.src += double(cut) * pc.rate;
            }
            if (pc.len > 0) pcs.push_back(pc);
        }
        // a guia de outras faixas de guia do trecho anterior (que não existem no VS novo) também é cortada
    }
    for (auto& lane : out->stems) {
        lane.pieces.erase(std::remove_if(lane.pieces.begin(), lane.pieces.end(), [](const StemPiece& p) { return p.len <= 0; }), lane.pieces.end());
        std::sort(lane.pieces.begin(), lane.pieces.end(), [](const StemPiece& a, const StemPiece& b) { return a.dst < b.dst; });
    }
    for (const auto& ps : out->pitchMap) anyPitch = anyPitch || ps.padOff;  // (só para o motor olhar o mapa)
    out->bpm = out->tempoMap.front().bpm;
    out->beatsPerBar = out->tempoMap.front().bpb;
    out->key = out->pitchMap.front().key;
    out->pitchMapActive = anyPitch;
    out->cueMapActive = anyCue;
    out->finalize();
    return out;
}

}  // namespace palco
