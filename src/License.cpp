#include "palco/License.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

extern "C" {
#include "monocypher.h"
#include "monocypher-ed25519.h"
}

namespace palco::license {

namespace {
const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

int b64val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-' || c == '+') return 62;
    if (c == '_' || c == '/') return 63;
    return -1;
}

std::string hexOf(const uint8_t* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

int64_t toInt(const std::string& s) {
    if (s.empty()) return 0;
    int64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return 0;
        v = v * 10 + (c - '0');
    }
    return v;
}

void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) out += char(cp);
    else if (cp < 0x800) {
        out += char(0xC0 | (cp >> 6));
        out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xE0 | (cp >> 12));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    }
}

// Posição logo depois de "chave": (pula espaços), ou npos.
size_t valueAt(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\"";
    size_t p = 0;
    while ((p = json.find(pat, p)) != std::string::npos) {
        size_t q = p + pat.size();
        while (q < json.size() && std::isspace((unsigned char)json[q])) ++q;
        if (q < json.size() && json[q] == ':') {
            ++q;
            while (q < json.size() && std::isspace((unsigned char)json[q])) ++q;
            return q;
        }
        p = q;
    }
    return std::string::npos;
}
}  // namespace

std::string b64urlEncode(const std::string& bytes) {
    std::string out;
    unsigned val = 0;
    int bits = 0;
    for (unsigned char c : bytes) {
        val = (val << 8) | c;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out += kB64[(val >> bits) & 63];
        }
    }
    if (bits > 0) out += kB64[(val << (6 - bits)) & 63];
    return out;
}

bool b64urlDecode(const std::string& text, std::string& out) {
    out.clear();
    unsigned val = 0;
    int bits = 0;
    for (char c : text) {
        if (c == '=') break;
        const int v = b64val(c);
        if (v < 0) return false;
        val = (val << 6) | unsigned(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += char((val >> bits) & 0xFF);
        }
    }
    return true;
}

bool parseKeyHex(const std::string& hex, uint8_t out[32]) {
    if (hex.size() != 64) return false;
    for (int i = 0; i < 32; ++i) {
        int v = 0;
        for (int k = 0; k < 2; ++k) {
            const char c = char(std::tolower((unsigned char)hex[size_t(i * 2 + k)]));
            int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
            if (d < 0) return false;
            v = v * 16 + d;
        }
        out[i] = uint8_t(v);
    }
    return true;
}

std::string machineHash(const std::string& rawMachineId) {
    const std::string in = "palco-aparelho:" + rawMachineId;
    uint8_t h[16];
    crypto_blake2b(h, sizeof h, reinterpret_cast<const uint8_t*>(in.data()), in.size());
    return hexOf(h, sizeof h);
}

Info verify(const std::string& token, const uint8_t publicKey[32], const std::string& deviceId, int64_t now, int64_t lastSeen) {
    Info r;
    const size_t dot = token.find('.');
    std::string payload, sig;
    if (token.empty()) {
        r.why = "Sem licença neste computador.";
        return r;
    }
    if (dot == std::string::npos || !b64urlDecode(token.substr(0, dot), payload) || !b64urlDecode(token.substr(dot + 1), sig) ||
        sig.size() != 64) {
        r.why = "Licença danificada.";
        return r;
    }
    if (crypto_ed25519_check(reinterpret_cast<const uint8_t*>(sig.data()), publicKey, reinterpret_cast<const uint8_t*>(payload.data()),
                             payload.size()) != 0) {
        r.why = "Licença inválida (assinatura não confere).";
        return r;
    }
    std::map<std::string, std::string> f;
    size_t p = 0;
    while (p < payload.size()) {
        size_t e = payload.find('\n', p);
        if (e == std::string::npos) e = payload.size();
        const std::string line = payload.substr(p, e - p);
        const size_t eq = line.find('=');
        if (eq != std::string::npos) f[line.substr(0, eq)] = line.substr(eq + 1);
        p = e + 1;
    }
    r.email = f["email"];
    r.plan = f["plano"];
    r.device = f["aparelho"];
    r.issued = toInt(f["emitida"]);
    r.expires = toInt(f["vence"]);
    const bool pro = f["pro"] == "1";
    if (f["v"] != "1") {
        r.why = "Licença de uma versão mais nova do Palco. Atualize o Palco.";
        return r;
    }
    if (r.device != deviceId) {
        r.why = "Esta licença é de outro computador.";
        return r;
    }
    if (lastSeen > 0 && now < lastSeen - 2 * 86400) {
        r.why = "O relógio do computador está atrasado. Acerte a data e a hora.";
        return r;
    }
    if (now >= r.expires) {
        r.why = "A licença venceu. Conecte o computador à internet para renovar.";
        return r;
    }
    r.ok = true;
    r.pro = pro;
    if (!pro) r.why = "A conta não tem o Palco Pro ativo.";
    return r;
}

std::string jsonString(const std::string& json, const std::string& key) {
    size_t q = valueAt(json, key);
    if (q == std::string::npos || q >= json.size() || json[q] != '"') return "";
    std::string out;
    for (++q; q < json.size() && json[q] != '"'; ++q) {
        char c = json[q];
        if (c != '\\') {
            out += c;
            continue;
        }
        if (++q >= json.size()) break;
        c = json[q];
        switch (c) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': break;
            case 'b': case 'f': break;
            case 'u':
                if (q + 4 < json.size()) {
                    unsigned cp = unsigned(std::strtoul(json.substr(q + 1, 4).c_str(), nullptr, 16));
                    q += 4;
                    appendUtf8(out, cp);
                }
                break;
            default: out += c;  // \" \\ \/
        }
    }
    return out;
}

bool jsonBool(const std::string& json, const std::string& key) {
    const size_t q = valueAt(json, key);
    return q != std::string::npos && json.compare(q, 4, "true") == 0;
}

std::string jsonEscape(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            o += '\\';
            o += char(c);
        } else if (c < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            o += b;
        } else
            o += char(c);
    }
    return o;
}

std::string signForTests(const std::string& payload, const uint8_t secretKey[64]) {
    uint8_t sig[64];
    crypto_ed25519_sign(sig, secretKey, reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
    return b64urlEncode(payload) + "." + b64urlEncode(std::string(reinterpret_cast<const char*>(sig), 64));
}

}  // namespace palco::license
