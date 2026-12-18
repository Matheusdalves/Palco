#include "Updater.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>
#else
#include <unistd.h>
#endif

#ifndef PALCO_VERSION_STR
#define PALCO_VERSION_STR "0.0.0"
#endif

namespace fs = std::filesystem;

namespace updater {
namespace {

const char* kApi = "https://api.github.com/repos/Matheusdalves/Palco/releases/latest";
const char* kPage = "https://github.com/Matheusdalves/Palco/releases/latest";

// Valor de "chave": "texto" a partir de pos (entende \" \\ \n \r \t \/ \uXXXX básico). npos se não achar.
bool jsonString(const std::string& j, const std::string& key, size_t from, std::string& out, size_t* endPos = nullptr) {
    const std::string k = "\"" + key + "\"";
    size_t p = j.find(k, from);
    if (p == std::string::npos) return false;
    p = j.find(':', p + k.size());
    if (p == std::string::npos) return false;
    p = j.find_first_not_of(" \t\r\n", p + 1);
    if (p == std::string::npos || j[p] != '"') return false;
    out.clear();
    for (size_t i = p + 1; i < j.size(); ++i) {
        const char c = j[i];
        if (c == '"') {
            if (endPos) *endPos = i + 1;
            return true;
        }
        if (c == '\\' && i + 1 < j.size()) {
            const char n = j[++i];
            if (n == 'n') out += '\n';
            else if (n == 'r') {}
            else if (n == 't') out += ' ';
            else if (n == 'u' && i + 4 < j.size()) {
                const unsigned cp = unsigned(std::strtoul(j.substr(i + 1, 4).c_str(), nullptr, 16));
                i += 4;
                if (cp < 0x80) out += char(cp);
                else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
                else { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
            } else out += n;
        } else out += c;
    }
    return false;
}

long long jsonNumber(const std::string& j, const std::string& key, size_t from, size_t to) {
    const std::string k = "\"" + key + "\"";
    size_t p = j.find(k, from);
    if (p == std::string::npos || p >= to) return 0;
    p = j.find(':', p);
    return p == std::string::npos ? 0 : std::atoll(j.c_str() + p + 1);
}

bool endsWith(const std::string& s, const std::string& suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

std::string tempDir() {
    std::error_code ec;
    fs::path p = fs::temp_directory_path(ec) / "palco-atualizacao";
    fs::create_directories(p, ec);
    return p.string();
}

#ifdef _WIN32
std::wstring widen(const std::string& s) {
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

// GET https com WinHTTP. Cada pedaço recebido vai para sink(dados, n, total); sink devolve false para cancelar.
bool httpGet(const std::string& url, const std::function<bool(const char*, size_t, long long)>& sink, std::string& error) {
    const std::wstring wurl = widen(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256], path[2048];
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) { error = "endereço inválido"; return false; }
    HINTERNET ses = WinHttpOpen(L"Palco-atualizador", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) { error = "sem acesso à internet"; return false; }
    WinHttpSetTimeouts(ses, 8000, 8000, 15000, 30000);
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                        : nullptr;
    bool ok = false;
    if (req && WinHttpSendRequest(req, L"Accept: application/vnd.github+json\r\n", DWORD(-1), nullptr, 0, 0, 0) &&
        WinHttpReceiveResponse(req, nullptr)) {
        DWORD status = 0, sz = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &sz, nullptr);
        if (status != 200) {
            error = "o servidor respondeu " + std::to_string(status);
        } else {
            wchar_t lenBuf[32] = {};
            DWORD ls = sizeof(lenBuf);
            long long total = 0;
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, lenBuf, &ls, nullptr)) total = _wtoi64(lenBuf);
            ok = true;
            std::string buf(64 * 1024, '\0');
            for (;;) {
                DWORD got = 0;
                if (!WinHttpReadData(req, buf.data(), DWORD(buf.size()), &got)) { ok = false; error = "conexão interrompida"; break; }
                if (got == 0) break;
                if (!sink(buf.data(), got, total)) { ok = false; error = "cancelado"; break; }
            }
        }
    } else if (error.empty()) {
        error = "não consegui conectar";
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return ok;
}
#else
// Mac/Linux: o curl já vem no sistema.
bool httpGet(const std::string& url, const std::function<bool(const char*, size_t, long long)>& sink, std::string& error) {
    const std::string cmd = "/usr/bin/curl -fsSL --max-time 600 --connect-timeout 8 -A Palco-atualizador -H 'Accept: application/vnd.github+json' '" + url + "' 2>/dev/null";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) { error = "sem acesso à internet"; return false; }
    std::string buf(64 * 1024, '\0');
    bool ok = true;
    size_t n;
    while ((n = fread(buf.data(), 1, buf.size(), p)) > 0) {
        if (!sink(buf.data(), n, 0)) { ok = false; error = "cancelado"; break; }
    }
    const int rc = pclose(p);
    if (ok && rc != 0) { ok = false; error = "não consegui conectar"; }
    return ok;
}
#endif

}  // namespace

std::string currentVersion() { return PALCO_VERSION_STR; }

int compare(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& s) {
        std::vector<long> v;
        size_t i = (!s.empty() && (s[0] == 'v' || s[0] == 'V')) ? 1 : 0;
        while (i < s.size()) {
            v.push_back(std::atol(s.c_str() + i));
            const size_t d = s.find('.', i);
            if (d == std::string::npos) break;
            i = d + 1;
        }
        return v;
    };
    std::vector<long> x = parts(a), y = parts(b);
    const size_t n = std::max(x.size(), y.size());
    x.resize(n, 0);
    y.resize(n, 0);
    for (size_t i = 0; i < n; ++i)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

Info parseRelease(const std::string& json) {
    Info r;
    std::string tag;
    if (!jsonString(json, "tag_name", 0, tag) || tag.empty()) {
        r.error = "resposta sem versão";
        return r;
    }
    r.version = (tag[0] == 'v' || tag[0] == 'V') ? tag.substr(1) : tag;
    r.pageUrl = kPage;
    std::string html;
    if (jsonString(json, "html_url", 0, html)) r.pageUrl = html;
    jsonString(json, "body", 0, r.notes);
#ifdef _WIN32
    const char* ext = ".exe";
    const char* prefix = "Palco-Setup-";
#else
    const char* ext = ".dmg";
    const char* prefix = "Palco-";
#endif
    size_t pos = json.find("\"assets\"");
    while (pos != std::string::npos) {
        std::string name;
        size_t afterName = 0;
        if (!jsonString(json, "name", pos, name, &afterName)) break;
        if (name.rfind(prefix, 0) == 0 && endsWith(name, ext)) {
            // o "size" e a "browser_download_url" do mesmo asset ficam até o próximo "name"
            size_t nextName = json.find("\"name\"", afterName);
            if (nextName == std::string::npos) nextName = json.size();
            std::string url;
            if (jsonString(json, "browser_download_url", afterName, url) ) {
                r.assetName = name;
                r.assetUrl = url;
                r.assetSize = jsonNumber(json, "size", afterName, nextName);
            }
            break;
        }
        pos = afterName;
    }
    r.ok = true;
    r.newer = compare(currentVersion(), r.version) < 0;
    return r;
}

Info check() {
    std::string body, err;
    const bool ok = httpGet(kApi, [&](const char* d, size_t n, long long) { body.append(d, n); return body.size() < (4u << 20); }, err);
    if (!ok) {
        Info r;
        r.error = err;
        return r;
    }
    return parseRelease(body);
}

bool download(const Info& info, std::string& file, const std::function<bool(double)>& progress, std::string& error) {
    if (info.assetUrl.empty()) { error = "esta versão não tem instalador para este computador"; return false; }
    std::error_code ec;
    const fs::path dest = fs::path(tempDir()) / info.assetName;
    const fs::path part = fs::path(dest.string() + ".parte");
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    if (!out) { error = "não consegui gravar na pasta temporária"; return false; }
    long long got = 0;
    bool ok = httpGet(info.assetUrl, [&](const char* d, size_t n, long long total) {
        out.write(d, std::streamsize(n));
        got += (long long)n;
        const long long all = total > 0 ? total : info.assetSize;
        return progress ? progress(all > 0 ? std::min(1.0, double(got) / double(all)) : 0.0) : true;
    }, error);
    out.close();
    if (ok && info.assetSize > 0 && got != info.assetSize) { ok = false; error = "download incompleto"; }
    if (ok && !out) { ok = false; error = "disco cheio?"; }
    if (!ok) { fs::remove(part, ec); return false; }
    fs::remove(dest, ec);
    fs::rename(part, dest, ec);
    if (ec) { error = "não consegui terminar o arquivo"; return false; }
    file = dest.string();
    return true;
}

bool launchInstaller(const std::string& file, std::string& error) {
#ifdef _WIN32
    // /SILENT: sem telas, só a barra de progresso. O instalador fecha o Palco (CloseApplications), troca o
    // programa e abre de novo (palco.iss). Usa o mesmo modo (todos os usuários ou só este) da instalação anterior.
    const std::wstring f = widen(file);
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", f.c_str(), L"/SILENT /CLOSEAPPLICATIONS /RESTARTAPPLICATIONS", nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(r) <= 32) { error = "o Windows não abriu o instalador"; return false; }
    return true;
#else
    const std::string cmd = "/usr/bin/open '" + file + "'";
    if (std::system(cmd.c_str()) != 0) { error = "não consegui abrir o instalador"; return false; }
    return true;
#endif
}

}  // namespace updater
