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
}  // namespace

std::string profileToText(const InterfaceProfile& p) {
    std::ostringstream o;
    o << "# Perfil de interface do Palco\n";
    o << "nome " << p.name << "\n";
    for (const auto& m : p.match) o << "detectar " << m << "\n";
    for (const auto& m : p.matchName) o << "detectar_nome " << m << "\n";
    o << "canais " << p.channels << "\n";
    o << "exclusivo " << (p.exclusive ? 1 : 0) << "\n";
    o << "taxa " << p.sampleRate << "\n";
    if (!p.image.empty()) o << "imagem " << p.image << "\n";
    o << "# porta <canal esquerdo> <canal direito (0 = mono)> <rótulo>   (canais a partir de 1)\n";
    for (const auto& pt : p.ports) o << "porta " << (pt.left + 1) << " " << (pt.stereo() ? pt.right + 1 : 0) << " " << pt.label << "\n";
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
        if (key == "nome") p.name = rest;
        else if (key == "detectar") { if (!rest.empty()) p.match.push_back(rest); }
        else if (key == "detectar_nome") { if (!rest.empty()) p.matchName.push_back(rest); }
        else if (key == "canais") rs >> p.channels;
        else if (key == "exclusivo") { int v = 1; rs >> v; p.exclusive = v != 0; }
        else if (key == "taxa") rs >> p.sampleRate;
        else if (key == "imagem") p.image = rest;
        else if (key == "porta") {
            int l = 0, r = 0;
            if (!(rs >> l >> r) || l < 1) {
                err = "linha " + std::to_string(n) + ": porta inválida";
                return false;
            }
            ProfilePort pt;
            pt.left = l - 1;
            pt.right = r >= 1 ? r - 1 : -1;
            std::getline(rs >> std::ws, pt.label);
            pt.label = trim(pt.label);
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
    p.channels = std::clamp(p.channels, 1, 32);
    for (const auto& pt : p.ports)
        if (pt.left >= p.channels || pt.right >= p.channels) {
            err = "a porta \"" + pt.label + "\" usa um canal acima de " + std::to_string(p.channels);
            return false;
        }
    return true;
}

bool profileMatches(const InterfaceProfile& p, const std::string& deviceId, const std::string& deviceName) {
    const std::string id = lower(deviceId), nm = lower(deviceName);
    bool any = false;
    for (const auto& m : p.match) {
        any = true;
        if (!id.empty() && id.find(lower(m)) != std::string::npos) return true;
    }
    for (const auto& m : p.matchName) {
        any = true;
        if (nm.find(lower(m)) != std::string::npos) return true;
    }
    (void)any;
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
    return out + ".txt";
}

std::vector<PortChoice> portChoices(const InterfaceProfile& p) {
    std::vector<PortChoice> c;
    for (const auto& pt : p.ports) {
        if (pt.stereo()) {
            c.push_back({pt.label + " (estéreo)", 0, pt.left, pt.right});
            c.push_back({pt.label + " Esq", 1, pt.left, pt.left});
            c.push_back({pt.label + " Dir", 1, pt.right, pt.right});
        } else if (pt.left >= 0) {
            c.push_back({pt.label, 1, pt.left, pt.left});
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
            if (pt.left == channel) return pt.label + " Esq";
            if (pt.right == channel) return pt.label + " Dir";
        } else if (pt.left == channel) {
            return pt.label;
        }
    }
    return "";
}

std::vector<InterfaceProfile> loadProfiles(const std::string& dir, std::vector<std::string>* files) {
    std::vector<InterfaceProfile> out;
    if (files) files->clear();
    std::error_code ec;
    const fs::path d = fs::u8path(dir);
    if (!fs::is_directory(d, ec)) return out;
    std::vector<fs::path> paths;
    for (const auto& e : fs::directory_iterator(d, ec))
        if (e.is_regular_file(ec) && e.path().extension() == ".txt") paths.push_back(e.path());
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

}  // namespace palco
