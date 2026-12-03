#include "palco/AbletonSet.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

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

// ---------- inflate (RFC 1951), no estilo do "puff" do zlib ----------
struct BitReader {
    const unsigned char* p;
    size_t n, pos = 0;
    uint32_t buf = 0;
    int cnt = 0;
    bool err = false;
    int bits(int need) {
        uint32_t v = buf;
        while (cnt < need) {
            if (pos >= n) {
                err = true;
                return 0;
            }
            v |= uint32_t(p[pos++]) << cnt;
            cnt += 8;
        }
        buf = need < 32 ? (v >> need) : 0;
        cnt -= need;
        return int(v & ((1u << need) - 1));
    }
};

struct Huffman {
    short count[16];
    short symbol[288];
};

int buildHuffman(Huffman& h, const short* length, int n) {
    std::memset(h.count, 0, sizeof h.count);
    for (int s = 0; s < n; ++s) h.count[length[s]]++;
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len < 16; ++len) {
        left <<= 1;
        left -= h.count[len];
        if (left < 0) return left;
    }
    short offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; ++len) offs[len + 1] = short(offs[len] + h.count[len]);
    for (int s = 0; s < n; ++s)
        if (length[s] != 0) h.symbol[offs[length[s]]++] = short(s);
    return left;
}

int decodeSymbol(BitReader& s, const Huffman& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; ++len) {
        code |= s.bits(1);
        if (s.err) return -1;
        const int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

const short kLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const short kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const short kDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                             4097, 6145, 8193, 12289, 16385, 24577};
const short kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

bool inflateCodes(BitReader& s, std::string& out, const Huffman& lencode, const Huffman& distcode) {
    for (;;) {
        int symbol = decodeSymbol(s, lencode);
        if (symbol < 0) return false;
        if (symbol < 256) {
            out.push_back(char(symbol));
        } else if (symbol == 256) {
            return true;
        } else {
            symbol -= 257;
            if (symbol >= 29) return false;
            const int len = kLenBase[symbol] + s.bits(kLenExtra[symbol]);
            const int ds = decodeSymbol(s, distcode);
            if (ds < 0 || ds >= 30) return false;
            const size_t dist = size_t(kDistBase[ds] + s.bits(kDistExtra[ds]));
            if (s.err || dist > out.size()) return false;
            const size_t from = out.size() - dist;
            for (int i = 0; i < len; ++i) out.push_back(out[from + size_t(i)]);
        }
    }
}

bool inflateRaw(const unsigned char* data, size_t n, std::string& out) {
    BitReader s{data, n};
    int last;
    do {
        last = s.bits(1);
        const int type = s.bits(2);
        if (s.err) return false;
        if (type == 0) {  // sem compressão
            s.buf = 0;
            s.cnt = 0;
            if (s.pos + 4 > s.n) return false;
            const unsigned len = unsigned(s.p[s.pos]) | (unsigned(s.p[s.pos + 1]) << 8);
            s.pos += 4;
            if (s.pos + len > s.n) return false;
            out.append(reinterpret_cast<const char*>(s.p + s.pos), len);
            s.pos += len;
        } else if (type == 1) {  // códigos fixos
            static Huffman lencode, distcode;
            static bool built = false;
            if (!built) {
                short lengths[288];
                int sym = 0;
                for (; sym < 144; ++sym) lengths[sym] = 8;
                for (; sym < 256; ++sym) lengths[sym] = 9;
                for (; sym < 280; ++sym) lengths[sym] = 7;
                for (; sym < 288; ++sym) lengths[sym] = 8;
                buildHuffman(lencode, lengths, 288);
                for (sym = 0; sym < 30; ++sym) lengths[sym] = 5;
                buildHuffman(distcode, lengths, 30);
                built = true;
            }
            if (!inflateCodes(s, out, lencode, distcode)) return false;
        } else if (type == 2) {  // códigos dinâmicos
            static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int nlen = s.bits(5) + 257, ndist = s.bits(5) + 1, ncode = s.bits(4) + 4;
            if (s.err || nlen > 286 || ndist > 30) return false;
            short lengths[320] = {};
            for (int i = 0; i < ncode; ++i) lengths[order[i]] = short(s.bits(3));
            Huffman lencode, distcode;
            if (buildHuffman(lencode, lengths, 19) != 0) return false;
            int index = 0;
            while (index < nlen + ndist) {
                int symbol = decodeSymbol(s, lencode);
                if (symbol < 0) return false;
                if (symbol < 16) {
                    lengths[index++] = short(symbol);
                } else {
                    short len = 0;
                    int rep;
                    if (symbol == 16) {
                        if (index == 0) return false;
                        len = lengths[index - 1];
                        rep = 3 + s.bits(2);
                    } else if (symbol == 17) {
                        rep = 3 + s.bits(3);
                    } else {
                        rep = 11 + s.bits(7);
                    }
                    if (index + rep > nlen + ndist) return false;
                    while (rep--) lengths[index++] = len;
                }
            }
            if (lengths[256] == 0) return false;
            const int le = buildHuffman(lencode, lengths, nlen);
            if (le < 0 || (le > 0 && nlen - lencode.count[0] != 1)) return false;
            const int de = buildHuffman(distcode, lengths + nlen, ndist);
            if (de < 0 || (de > 0 && ndist - distcode.count[0] != 1)) return false;
            if (!inflateCodes(s, out, lencode, distcode)) return false;
        } else {
            return false;
        }
    } while (!last);
    return true;
}

// ---------- XML simples ----------
std::string attr(const std::string& x, size_t from, size_t to, const char* tag) {
    // <Tag Value="..." /> entre from e to
    const std::string open = std::string("<") + tag + " Value=\"";
    const size_t a = x.find(open, from);
    if (a == std::string::npos || a >= to) return "";
    const size_t b = a + open.size();
    const size_t e = x.find('"', b);
    if (e == std::string::npos || e > to) return "";
    return x.substr(b, e - b);
}

std::string unescapeXml(std::string s) {
    static const struct { const char* from; const char* to; } ents[] = {
        {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}};
    for (const auto& e : ents)
        for (size_t p = 0; (p = s.find(e.from, p)) != std::string::npos; p += std::strlen(e.to))
            s.replace(p, std::strlen(e.from), e.to);
    return s;
}

// Bloco <Tag> ... </Tag> a partir de "from": devolve [início, fim).
bool block(const std::string& x, const char* tag, size_t from, size_t& b, size_t& e) {
    const std::string open = std::string("<") + tag + ">";
    const std::string close = std::string("</") + tag + ">";
    b = x.find(open, from);
    if (b == std::string::npos) return false;
    e = x.find(close, b);
    if (e == std::string::npos) return false;
    e += close.size();
    return true;
}

// Eventos <FloatEvent Time="t" Value="v" /> (ou EnumEvent) dentro de [b, e).
std::vector<std::pair<double, double>> events(const std::string& x, size_t b, size_t e, const char* kind) {
    std::vector<std::pair<double, double>> out;
    const std::string open = std::string("<") + kind + " ";
    for (size_t p = x.find(open, b); p != std::string::npos && p < e; p = x.find(open, p + 1)) {
        const size_t end = x.find("/>", p);
        if (end == std::string::npos || end > e) break;
        const std::string tag = x.substr(p, end - p);
        auto num = [&](const char* name) {
            const std::string key = std::string(name) + "=\"";
            const size_t k = tag.find(key);
            return k == std::string::npos ? NAN : std::atof(tag.c_str() + k + key.size());
        };
        const double t = num(" Time"), v = num(" Value");
        if (!std::isnan(t) && !std::isnan(v)) out.push_back({t, v});
    }
    return out;
}

}  // namespace

bool AbletonSet::tempoChanges() const {
    for (const auto& t : tempo)
        if (std::fabs(t.bpm - tempo.front().bpm) > 0.01) return true;
    return false;
}

double AbletonSet::beatToSeconds(double beat) const {
    // Tempo da automação do Ableton: linear entre dois pontos, constante depois do último.
    auto secondsFromZero = [&](double target) {
        if (tempo.empty()) return 0.0;
        double sec = 0.0, at = 0.0;
        double bpmAt = tempo.front().bpm;
        size_t i = 0;
        while (i < tempo.size() && tempo[i].beat <= 0.0) bpmAt = tempo[i++].bpm;
        if (target < 0) return target * 60.0 / bpmAt;
        for (; i < tempo.size() && tempo[i].beat < target; ++i) {
            const double b1 = tempo[i].beat, v1 = tempo[i].bpm;
            if (b1 > at) {
                sec += (std::fabs(v1 - bpmAt) < 1e-9) ? (b1 - at) * 60.0 / bpmAt
                                                       : 60.0 * (b1 - at) / (v1 - bpmAt) * std::log(v1 / bpmAt);
            }
            at = b1;
            bpmAt = v1;
        }
        // trecho final, até o alvo (interpola até o próximo ponto, se houver)
        double vEnd = bpmAt;
        if (i < tempo.size() && tempo[i].beat > at)
            vEnd = bpmAt + (tempo[i].bpm - bpmAt) * (target - at) / (tempo[i].beat - at);
        sec += (std::fabs(vEnd - bpmAt) < 1e-9) ? (target - at) * 60.0 / bpmAt
                                                : 60.0 * (target - at) / (vEnd - bpmAt) * std::log(vEnd / bpmAt);
        return sec;
    };
    return secondsFromZero(beat) - secondsFromZero(clipStartBeat);
}

bool gunzip(const std::vector<unsigned char>& in, std::string& out) {
    out.clear();
    if (in.size() < 18 || in[0] != 0x1f || in[1] != 0x8b || in[2] != 8) return false;
    const int flags = in[3];
    size_t p = 10;
    if (flags & 4) {
        if (p + 2 > in.size()) return false;
        p += 2 + (size_t(in[p]) | (size_t(in[p + 1]) << 8));
    }
    if (flags & 8)
        while (p < in.size() && in[p++] != 0) {}
    if (flags & 16)
        while (p < in.size() && in[p++] != 0) {}
    if (flags & 2) p += 2;
    if (p >= in.size()) return false;
    return inflateRaw(in.data() + p, in.size() - p, out);
}

bool readAbletonSet(const std::string& path, AbletonSet& out, std::string& error) {
    out = AbletonSet{};
    std::ifstream f(pathFromUtf8(path), std::ios::binary);
    if (!f) {
        error = "não consegui abrir " + path;
        return false;
    }
    const std::vector<unsigned char> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string x;
    if (raw.size() > 5 && std::memcmp(raw.data(), "<?xml", 5) == 0) x.assign(raw.begin(), raw.end());
    else if (!gunzip(raw, x)) {
        error = "o .als não é um projeto do Ableton válido";
        return false;
    }

    size_t b = 0, e = 0;
    // Andamento: automação do <Tempo> do master (ou o valor fixo "Manual").
    if (block(x, "Tempo", 0, b, e)) {
        for (const auto& ev : events(x, b, e, "FloatEvent")) out.tempo.push_back({std::max(0.0, ev.first), ev.second});
        if (out.tempo.empty()) {
            const double m = std::atof(attr(x, b, e, "Manual").c_str());
            if (m > 0) out.tempo.push_back({0.0, m});
        }
    }
    std::stable_sort(out.tempo.begin(), out.tempo.end(), [](const auto& a, const auto& c) { return a.beat < c.beat; });
    out.tempo.erase(std::remove_if(out.tempo.begin(), out.tempo.end(), [](const auto& t) { return !(t.bpm >= 20 && t.bpm <= 400); }),
                    out.tempo.end());
    if (out.tempo.empty()) {
        error = "o .als não tem andamento";
        return false;
    }
    // Fórmula de compasso: valor = (numerador - 1) + 99 * log2(denominador).
    if (block(x, "TimeSignature", 0, b, e)) {
        const auto ts = events(x, b, e, "EnumEvent");
        if (!ts.empty()) {
            const int v = int(ts.front().second);
            const int num = v % 99 + 1, den = 1 << (v / 99);
            if (num >= 1 && num <= 16 && den >= 1 && den <= 16) {
                out.beatsPerBar = num;
                out.beatUnit = den;
            }
        }
    }
    // Marcadores
    if (block(x, "Locators", 0, b, e)) {
        for (size_t p = x.find("<Locator", b); p != std::string::npos && p < e; p = x.find("<Locator", p + 1)) {
            if (x.compare(p, 10, "<Locators>") == 0) continue;
            const size_t end = x.find("</Locator>", p);
            if (end == std::string::npos || end > e) break;
            const std::string t = attr(x, p, end, "Time");
            if (t.empty()) continue;
            out.locators.push_back({std::atof(t.c_str()), unescapeXml(attr(x, p, end, "Name"))});
        }
    }
    std::stable_sort(out.locators.begin(), out.locators.end(), [](const auto& a, const auto& c) { return a.beat < c.beat; });
    // Onde os áudios começam: o menor início de clipe de áudio.
    bool any = false;
    for (size_t p = x.find("<AudioClip "); p != std::string::npos; p = x.find("<AudioClip ", p + 1)) {
        const size_t end = x.find("</AudioClip>", p);
        if (end == std::string::npos) break;
        const std::string cs = attr(x, p, end, "CurrentStart");
        if (cs.empty()) continue;
        const double v = std::atof(cs.c_str());
        out.clipStartBeat = any ? std::min(out.clipStartBeat, v) : v;
        any = true;
    }
    return true;
}

}  // namespace palco
