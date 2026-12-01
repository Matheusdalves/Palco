#include "palco/InterfaceProfile.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace palco {

namespace {
std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}
std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) ++a;
    while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}
bool alnum(char c) { return std::isalnum((unsigned char)c) != 0; }
// Trecho curto ("TF", "Qu-", "SQ-"): exige maiúsculas iguais e palavra inteira, para não casar com qualquer nome.
bool shortTokenIn(const std::string& name, const std::string& tok) {
    for (size_t pos = name.find(tok); pos != std::string::npos; pos = name.find(tok, pos + 1)) {
        const bool before = pos == 0 || !alnum(name[pos - 1]);
        const size_t end = pos + tok.size();
        const bool after = !alnum(tok.back()) || end >= name.size() || !alnum(name[end]);
        if (before && after) return true;
    }
    return false;
}
}  // namespace

bool InterfaceProfile::isUnused(int ch) const { return std::find(unused.begin(), unused.end(), ch) != unused.end(); }

std::string profileToText(const InterfaceProfile& p) {
    std::ostringstream o;
    o << "# Perfil de interface do Palco\n";
    o << "nome " << p.name << "\n";
    if (!p.kind.empty() && p.kind != "interface") o << "tipo " << p.kind << "\n";
    for (const auto& m : p.match) o << "detectar " << m << "\n";
    for (const auto& m : p.matchName) o << "detectar_nome " << m << "\n";
    o << "canais " << p.channels << "\n";
    o << "exclusivo " << (p.exclusive ? 1 : 0) << "\n";
    o << "taxa " << p.sampleRate << "\n";
    if (!p.image.empty()) o << "imagem " << p.image << "\n";
    o << "# porta <canal esquerdo> <canal direito (0 = mono)> <rótulo> [| rótulo Esq | rótulo Dir]   (canais a partir de 1)\n";
    for (const auto& pt : p.ports) {
        o << "porta " << (pt.left + 1) << " " << (pt.stereo() ? pt.right + 1 : 0) << " " << pt.label;
        if (!pt.labelL.empty() || !pt.labelR.empty()) o << " | " << pt.labelL << " | " << pt.labelR;
        o << "\n";
    }
    if (!p.unused.empty()) {
        o << "sem_uso";
        for (int c : p.unused) o << " " << (c + 1);
        o << "\n";
    }
    if (!p.routes.empty()) {
        o << "# rotas desta interface: rota <parte> <modo> <canal A> <canal B>  (modo 0 estéreo, 1 mono, 2 desligado, 3 igual à Banda)\n";
        for (const auto& r : p.routes) o << "rota " << r.bus << " " << r.mode << " " << r.a << " " << r.b << "\n";
    }
    return o.str();
}

bool profileFromText(const std::string& text, InterfaceProfile& p, std::string& err) {
    p = InterfaceProfile{};
    std::istringstream in(text);
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        ++n;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (n == 1 && line.size() >= 3 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF)
            line = line.substr(3);
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        std::istringstream ss(t);
        std::string key;
        ss >> key;
        std::string rest;
        std::getline(ss >> std::ws, rest);
        rest = trim(rest);
        std::istringstream rs(rest);
        if (key == "nome" || key == "modelo") p.name = rest;
        else if (key == "tipo") p.kind = rest;
        else if (key == "detectar") { if (!rest.empty()) p.match.push_back(rest); }
        else if (key == "detectar_nome") { if (!rest.empty()) p.matchName.push_back(rest); }
        else if (key == "canais" || key == "saidas") rs >> p.channels;
        else if (key == "exclusivo") { int v = 1; rs >> v; p.exclusive = v != 0; }
        else if (key == "taxa") rs >> p.sampleRate;
        else if (key == "imagem") p.image = rest;
        else if (key == "sem_uso") {
            int c = 0;
            while (rs >> c)
                if (c >= 1) p.unused.push_back(c - 1);
        } else if (key == "porta") {
            int l = 0, r = 0;
            if (!(rs >> l >> r) || l < 1) {
                err = "linha " + std::to_string(n) + ": porta inválida";
                return false;
            }
            ProfilePort pt;
            pt.left = l - 1;
            pt.right = r >= 1 ? r - 1 : -1;
            std::string lab;
            std::getline(rs >> std::ws, lab);
            const size_t b1 = lab.find('|');
            if (b1 != std::string::npos) {
                const size_t b2 = lab.find('|', b1 + 1);
                pt.labelL = trim(lab.substr(b1 + 1, b2 == std::string::npos ? std::string::npos : b2 - b1 - 1));
                if (b2 != std::string::npos) pt.labelR = trim(lab.substr(b2 + 1));
                lab = lab.substr(0, b1);
            }
            pt.label = trim(lab);
            if (pt.label.empty()) pt.label = "Porta " + std::to_string(p.ports.size() + 1);
            p.ports.push_back(pt);
        } else if (key == "rota") {
            ProfileRoute r;
            if (!(rs >> r.bus >> r.mode >> r.a >> r.b) || r.mode < 0 || r.mode > 3) {
                err = "linha " + std::to_string(n) + ": rota inválida";
                return false;
            }
            p.routes.push_back(r);
        }
    }
    if (p.name.empty()) {
        err = "perfil sem nome";
        return false;
    }
    p.channels = std::clamp(p.channels, 1, 64);
    for (const auto& pt : p.ports)
        if (pt.left >= p.channels || pt.right >= p.channels) {
            err = "a porta \"" + pt.label + "\" usa um canal acima de " + std::to_string(p.channels);
            return false;
        }
    return true;
}

bool profileMatches(const InterfaceProfile& p, const std::string& deviceId, const std::string& deviceName) {
    const std::string id = lower(deviceId), nm = lower(deviceName);
    for (const auto& m : p.match)
        if (!id.empty() && !m.empty() && id.find(lower(m)) != std::string::npos) return true;
    for (const auto& m : p.matchName) {
        if (m.empty()) continue;
        if (m.size() <= 3 ? shortTokenIn(deviceName, m) : nm.find(lower(m)) != std::string::npos) return true;
    }
    return false;
}

std::string profileFileName(const std::string& name) {
    std::string out;
    for (unsigned char c : name) {
        if (c < 32 || std::strchr("<>:\"/\\|?*", c)) out += '_';
        else out += char(c);
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    if (out.empty()) out = "perfil";
    if (lower(out) == "catalogo") out += " (perfil)";
    return out + ".txt";
}

namespace {
std::string sideLabel(const ProfilePort& pt, bool right) {
    if (!pt.stereo()) return pt.labelL.empty() ? pt.label : pt.labelL;
    const std::string& s = right ? pt.labelR : pt.labelL;
    return s.empty() ? pt.label + (right ? " Dir" : " Esq") : s;
}
}  // namespace

std::vector<PortChoice> portChoices(const InterfaceProfile& p) {
    std::vector<PortChoice> c;
    for (const auto& pt : p.ports) {
        const bool useL = pt.left >= 0 && !p.isUnused(pt.left);
        if (pt.stereo()) {
            const bool useR = !p.isUnused(pt.right);
            if (useL && useR) c.push_back({pt.label + " (estéreo)", 0, pt.left, pt.right});
            if (useL) c.push_back({sideLabel(pt, false), 1, pt.left, pt.left});
            if (useR) c.push_back({sideLabel(pt, true), 1, pt.right, pt.right});
        } else if (useL) {
            c.push_back({sideLabel(pt, false), 1, pt.left, pt.left});
        }
    }
    return c;
}

int findPortChoice(const std::vector<PortChoice>& c, int mode, int a, int b) {
    for (size_t i = 0; i < c.size(); ++i) {
        if (c[i].mode != mode || c[i].a != a) continue;
        if (mode == 0 && c[i].b != b) continue;
        return int(i);
    }
    return -1;
}

std::string channelLabel(const InterfaceProfile& p, int channel) {
    for (const auto& pt : p.ports) {
        if (pt.stereo()) {
            if (pt.left == channel) return sideLabel(pt, false);
            if (pt.right == channel) return sideLabel(pt, true);
        } else if (pt.left == channel) {
            return sideLabel(pt, false);
        }
    }
    return "";
}

std::vector<PhysOut> physicalOutputs(const InterfaceProfile& p) {
    std::vector<PhysOut> o;
    for (size_t i = 0; i < p.ports.size(); ++i) {
        const auto& pt = p.ports[i];
        if (pt.left >= 0) o.push_back({pt.left, sideLabel(pt, false), int(i)});
        if (pt.stereo()) o.push_back({pt.right, sideLabel(pt, true), int(i)});
    }
    return o;
}

std::vector<uint32_t> assignFromRoutes(const std::vector<PhysOut>& outs, const std::vector<BusRoute>& routes) {
    std::vector<uint32_t> a(outs.size(), 0);
    auto mark = [&](int ch, int bus) {
        for (size_t i = 0; i < outs.size(); ++i)
            if (outs[i].channel == ch) a[i] |= 1u << bus;
    };
    for (int b = 0; b < int(routes.size()) && b < 32; ++b) {
        const BusRoute& r = routes[size_t(b)];
        if (r.mode == 0) {
            mark(r.a, b);
            mark(r.b, b);
        } else if (r.mode == 1) {
            mark(r.a, b);
        }
    }
    return a;
}

bool routesFromAssign(const std::vector<PhysOut>& outs, const std::vector<uint32_t>& assign, int numBuses, int firstGroup,
                      std::vector<BusRoute>& routes, std::string& err, const char* const* busNames) {
    std::vector<BusRoute> r(static_cast<size_t>(numBuses));
    for (int b = 0; b < numBuses; ++b) {
        std::vector<int> chans;
        for (size_t i = 0; i < outs.size() && i < assign.size(); ++i)
            if (assign[i] & (1u << b)) chans.push_back(outs[i].channel);
        if (chans.empty()) r[size_t(b)] = BusRoute{b >= firstGroup ? 3 : 2, 0, 1};
        else if (chans.size() == 1) r[size_t(b)] = BusRoute{1, chans[0], chans[0]};
        else if (chans.size() == 2) r[size_t(b)] = BusRoute{0, chans[0], chans[1]};
        else {
            err = std::string(busNames ? busNames[b] : "Uma parte") + " está em " + std::to_string(chans.size()) +
                  " saídas: use 1 (mono) ou 2 (estéreo).";
            return false;
        }
    }
    routes = std::move(r);
    return true;
}

std::vector<InterfaceProfile> loadProfiles(const std::string& dir, std::vector<std::string>* files) {
    std::vector<InterfaceProfile> out;
    if (files) files->clear();
    std::error_code ec;
    const fs::path d = fs::u8path(dir);
    if (!fs::is_directory(d, ec)) return out;
    std::vector<fs::path> paths;
    for (const auto& e : fs::directory_iterator(d, ec))
        if (e.is_regular_file(ec) && e.path().extension() == ".txt" && lower(e.path().filename().u8string()) != "catalogo.txt")
            paths.push_back(e.path());
    std::sort(paths.begin(), paths.end());
    for (const auto& path : paths) {
        std::ifstream f(path, std::ios::binary);
        std::stringstream buf;
        buf << f.rdbuf();
        InterfaceProfile p;
        std::string err;
        if (!profileFromText(buf.str(), p, err)) continue;
        out.push_back(std::move(p));
        if (files) {
            const auto u = path.u8string();
            files->push_back(std::string(u.begin(), u.end()));
        }
    }
    return out;
}

bool saveProfile(const std::string& file, const InterfaceProfile& p, std::string& err) {
    std::error_code ec;
    const fs::path path = fs::u8path(file);
    fs::create_directories(path.parent_path(), ec);
    const fs::path tmp = fs::path(path).concat(".tmp");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            err = "não consegui gravar o perfil";
            return false;
        }
        f << profileToText(p);
        if (!f) {
            err = "não consegui gravar o perfil";
            return false;
        }
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        err = "não consegui gravar o perfil";
        return false;
    }
    return true;
}

std::string shortDeviceName(const std::string& name) {
    std::string s = name;
    const size_t a = s.find('('), b = s.rfind(')');
    if (a != std::string::npos && b != std::string::npos && b > a) s = s.substr(a + 1, b - a - 1);  // "Alto-falantes (X)" -> "X"
    for (const char* junk : {"(R)", "(TM)", "®", "™"})
        for (size_t p = s.find(junk); p != std::string::npos; p = s.find(junk)) s.erase(p, std::strlen(junk));
    s = trim(s);
    // "2- USB Sound Device" -> "USB Sound Device"
    if (s.size() > 3 && std::isdigit((unsigned char)s[0]) && s[1] == '-') s = trim(s.substr(2));
    const size_t sp = s.find(' ');
    std::string first = sp == std::string::npos ? s : s.substr(0, sp);
    if (first.size() <= 3 && sp != std::string::npos) first = s.substr(0, s.find(' ', sp + 1));  // "USB Sound" em vez de "USB"
    return first.empty() ? name : first;
}

InterfaceProfile combineProfiles(const InterfaceProfile* a, int chA, const std::string& nameA, const InterfaceProfile* b, int chB,
                                 const std::string& nameB) {
    InterfaceProfile out;
    out.name = nameA + " + " + nameB;
    out.kind = a ? a->kind : "interface";
    out.channels = chA + chB;
    auto add = [&](const InterfaceProfile* p, int ch, int offset, const std::string& nm) {
        std::vector<ProfilePort> ports;
        if (p && !p->ports.empty()) ports = p->ports;
        else
            for (int c = 0; c < ch; c += 2) {
                ProfilePort pt;
                pt.left = c;
                if (c + 1 < ch) {
                    pt.right = c + 1;
                    pt.label = "Saídas " + std::to_string(c + 1) + "/" + std::to_string(c + 2);
                    pt.labelL = "Saída " + std::to_string(c + 1);
                    pt.labelR = "Saída " + std::to_string(c + 2);
                } else {
                    pt.label = "Saída " + std::to_string(c + 1);
                }
                ports.push_back(pt);
            }
        for (auto pt : ports) {
            if (pt.left >= ch || pt.right >= ch) continue;
            const bool st = pt.stereo();
            const std::string l = st ? (pt.labelL.empty() ? pt.label + " Esq" : pt.labelL) : (pt.labelL.empty() ? pt.label : pt.labelL);
            const std::string r = st ? (pt.labelR.empty() ? pt.label + " Dir" : pt.labelR) : "";
            pt.label = nm + " · " + pt.label;
            pt.labelL = nm + " · " + l;
            pt.labelR = st ? nm + " · " + r : "";
            pt.left += offset;
            if (st) pt.right += offset;
            out.ports.push_back(pt);
        }
        if (p)
            for (int u : p->unused)
                if (u < ch) out.unused.push_back(u + offset);
    };
    add(a, chA, 0, nameA);
    add(b, chB, chA, nameB);
    return out;
}

std::vector<CatalogEntry> parseCatalog(const std::string& text) {
    std::vector<CatalogEntry> out;
    std::vector<std::string> blocks(1);
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (trim(line) == "===") blocks.emplace_back();
        else blocks.back() += line + "\n";
    }
    for (const auto& b : blocks) {
        CatalogEntry e;
        std::string err;
        if (!profileFromText(b, e.profile, err)) continue;
        std::string label = "Saída";
        std::istringstream bs(b);
        while (std::getline(bs, line)) {
            const std::string t = trim(line);
            std::istringstream ss(t);
            std::string key, rest;
            ss >> key;
            std::getline(ss >> std::ws, rest);
            rest = trim(rest);
            if (key == "rotulo" && !rest.empty()) label = rest;
            else if (key == "verificado") e.verified = rest == "1" || rest == "sim";
            else if (key == "nota") e.note = rest;
        }
        if (e.profile.ports.empty()) {  // mapa padrão: identidade 1..N, em pares
            const int n = e.profile.channels;
            for (int c = 0; c < n; c += 2) {
                ProfilePort pt;
                pt.left = c;
                if (c + 1 < n) {
                    pt.right = c + 1;
                    pt.label = label + " " + std::to_string(c + 1) + "/" + std::to_string(c + 2);
                    pt.labelL = label + " " + std::to_string(c + 1);
                    pt.labelR = label + " " + std::to_string(c + 2);
                } else {
                    pt.label = label + " " + std::to_string(c + 1);
                }
                e.profile.ports.push_back(pt);
            }
        }
        e.brand = e.profile.name.substr(0, e.profile.name.find(' '));
        out.push_back(std::move(e));
    }
    return out;
}

const char* defaultCatalogText() {
    return R"(# Catálogo de interfaces e mesas do Palco. Um bloco por modelo, separado por "===".
# Chaves: modelo, tipo (interface, rack, mesa, mesa_analogica), saidas, rotulo (Saída ou Canal USB),
# detectar_nome (trecho do nome no Windows; pode repetir), detectar (trecho do ID do aparelho),
# porta (mapa medido; sem "porta" o mapa é 1..N em pares), verificado (1 = mapa medido), nota.
modelo Focusrite Scarlett 2i2
tipo interface
saidas 2
detectar_nome Scarlett 2i2
nota mapa padrão; confirmar com teste
===
modelo Focusrite Scarlett 4i4
tipo interface
saidas 4
detectar_nome Scarlett 4i4
nota mapa padrão; confirmar com teste
===
modelo Focusrite Scarlett 8i6
tipo interface
saidas 4
detectar_nome Scarlett 8i6
nota mapa padrão; confirmar com teste
===
modelo Focusrite Scarlett 18i8
tipo interface
saidas 4
detectar_nome Scarlett 18i8
nota mapa padrão; confirmar com teste
===
modelo Focusrite Scarlett 18i20
tipo rack
saidas 10
detectar_nome Scarlett 18i20
nota mapa padrão; confirmar com teste
===
modelo Behringer UMC204HD
tipo interface
saidas 4
detectar_nome UMC204HD
nota mapa padrão; confirmar com teste
===
modelo Behringer UMC404HD
tipo interface
saidas 4
detectar_nome UMC404HD
nota mapa padrão; confirmar com teste
===
modelo Behringer UMC1820
tipo rack
saidas 10
detectar_nome UMC1820
nota mapa padrão; confirmar com teste
===
modelo MOTU M4
tipo interface
saidas 4
detectar_nome MOTU M4
nota mapa padrão; confirmar com teste
===
modelo MOTU UltraLite-mk5
tipo rack
saidas 10
detectar_nome UltraLite
nota mapa padrão; confirmar com teste
===
modelo PreSonus Studio 1824c
tipo rack
saidas 10
detectar_nome 1824c
nota mapa padrão; confirmar com teste
===
modelo Arturia MiniFuse 4
tipo interface
saidas 4
detectar_nome MiniFuse
nota mapa padrão; confirmar com teste
===
modelo Genérica USB 7.1 (C-Media)
tipo interface
saidas 8
detectar VID_0D8C&PID_0102
porta 2 1 Porta 1
porta 8 7 Porta 2
porta 4 3 Porta 3
porta 6 5 Porta 4
verificado 1
nota mapa medido
===
modelo Behringer X32 / Midas M32 (X-USB)
tipo mesa
saidas 32
rotulo Canal USB
detectar_nome X-USB
nota mapa padrão; confirmar com teste
===
modelo Behringer XR18 / X Air
tipo mesa
saidas 18
rotulo Canal USB
detectar_nome XR18
detectar_nome X-AIR
nota mapa padrão; confirmar com teste
===
modelo Behringer Wing
tipo mesa
saidas 48
rotulo Canal USB
detectar_nome WING
nota mapa padrão; confirmar com teste
===
modelo Yamaha TF
tipo mesa
saidas 34
rotulo Canal USB
detectar_nome TF
nota mapa padrão; confirmar com teste
===
modelo Soundcraft Ui24R
tipo mesa
saidas 32
rotulo Canal USB
detectar_nome Ui24
nota mapa padrão; confirmar com teste
===
modelo Allen & Heath Qu
tipo mesa
saidas 32
rotulo Canal USB
detectar_nome Qu-
nota mapa padrão; confirmar com teste
===
modelo Allen & Heath SQ
tipo mesa
saidas 32
rotulo Canal USB
detectar_nome SQ-
nota mapa padrão; confirmar com teste
===
modelo PreSonus StudioLive Series III
tipo mesa
saidas 32
rotulo Canal USB
detectar_nome StudioLive
nota mapa padrão; confirmar com teste
===
modelo Soundcraft Signature 12 MTK
tipo mesa_analogica
saidas 12
rotulo Canal USB
detectar_nome 12 MTK
nota mapa padrão; confirmar com teste
===
modelo Soundcraft Signature 22 MTK
tipo mesa_analogica
saidas 22
rotulo Canal USB
detectar_nome 22 MTK
nota mapa padrão; confirmar com teste
===
modelo Zoom LiveTrak L-12
tipo mesa_analogica
saidas 4
rotulo Canal USB
detectar_nome L-12
nota mapa padrão; confirmar com teste
)";
}

}  // namespace palco
