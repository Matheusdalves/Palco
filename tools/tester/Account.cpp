#include "Account.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifndef PALCO_NUVEM_URL
#define PALCO_NUVEM_URL ""
#endif
#ifndef PALCO_LICENCA_CHAVE
#define PALCO_LICENCA_CHAVE ""
#endif
#ifndef PALCO_EXIGIR_LICENCA
#define PALCO_EXIGIR_LICENCA 0
#endif

namespace fs = std::filesystem;
namespace lic = palco::license;

namespace {

constexpr int64_t kRenewAfter = 12 * 3600;   // renova a licença quando ela tem mais de 12 h
constexpr double kRetryEvery = 10 * 60;      // sem rede: tenta de novo a cada 10 min

int64_t unixNow() { return int64_t(std::time(nullptr)); }
double appClock() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct HttpResult {
    int status = 0;  // 0 = sem conexão
    std::string body, error;
};

#ifdef _WIN32
std::wstring wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}
std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

HttpResult http(const std::string& method, const std::string& url, const std::string& body, const std::string& bearer) {
    HttpResult r;
    const std::wstring wurl = wide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof uc;
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2047;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        r.error = "Endereço da nuvem inválido.";
        return r;
    }
    HINTERNET ses = WinHttpOpen(L"Palco", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) ses = WinHttpOpen(L"Palco", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) {
        r.error = "Sem conexão com a internet.";
        return r;
    }
    WinHttpSetTimeouts(ses, 10000, 10000, 15000, 15000);
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    const bool secure = uc.nScheme == INTERNET_SCHEME_HTTPS;
    HINTERNET req = con ? WinHttpOpenRequest(con, wide(method).c_str(), path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             secure ? WINHTTP_FLAG_SECURE : 0)
                        : nullptr;
    if (req) {
        std::wstring hdr = L"Content-Type: application/json\r\n";
        if (!bearer.empty()) hdr += L"Authorization: Bearer " + wide(bearer) + L"\r\n";
        if (WinHttpSendRequest(req, hdr.c_str(), DWORD(-1L), body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(), DWORD(body.size()),
                               DWORD(body.size()), 0) &&
            WinHttpReceiveResponse(req, nullptr)) {
            DWORD code = 0, sz = sizeof code;
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz,
                                WINHTTP_NO_HEADER_INDEX);
            r.status = int(code);
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
                std::string chunk(avail, '\0');
                DWORD got = 0;
                if (!WinHttpReadData(req, chunk.data(), avail, &got) || got == 0) break;
                r.body.append(chunk.data(), got);
                if (r.body.size() > (1u << 20)) break;
            }
        }
        WinHttpCloseHandle(req);
    }
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    if (r.status == 0) r.error = "Sem conexão com a nuvem do Palco. Confira a internet.";
    return r;
}

std::string rawMachineId() {
    HKEY k;
    std::string id;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0, KEY_READ | KEY_WOW64_64KEY, &k) == ERROR_SUCCESS) {
        wchar_t buf[128] = {};
        DWORD sz = sizeof buf, type = 0;
        if (RegQueryValueExW(k, L"MachineGuid", nullptr, &type, reinterpret_cast<BYTE*>(buf), &sz) == ERROR_SUCCESS && type == REG_SZ)
            id = narrow(buf);
        RegCloseKey(k);
    }
    return id;
}

std::string computerName() {
    wchar_t buf[256] = {};
    DWORD n = 255;
    if (GetComputerNameExW(ComputerNamePhysicalDnsHostname, buf, &n)) return narrow(buf);
    return "Windows";
}

std::string accountDir() {
    if (const wchar_t* d = _wgetenv(L"PALCO_DADOS"); d && *d) return narrow(d);
    if (const wchar_t* a = _wgetenv(L"APPDATA"); a && *a) return narrow(a) + "\\Palco";
    return ".";
}
#else
std::string shq(const std::string& s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

std::string runCapture(const std::string& cmd) {
    std::string out;
    if (FILE* p = popen(cmd.c_str(), "r")) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, n);
        pclose(p);
    }
    return out;
}

// curl vem com o macOS. O token e o corpo vão num arquivo de config temporário (0600), não na linha de comando.
HttpResult http(const std::string& method, const std::string& url, const std::string& body, const std::string& bearer) {
    HttpResult r;
    char cfgPath[] = "/tmp/palco-http-XXXXXX";
    const int fd = mkstemp(cfgPath);
    if (fd < 0) {
        r.error = "Não consegui falar com a nuvem.";
        return r;
    }
    auto q = [](const std::string& s) {
        std::string o = "\"";
        for (char c : s) {
            if (c == '"' || c == '\\') o += '\\';
            if (c == '\n') {
                o += "\\n";
                continue;
            }
            o += c;
        }
        return o + "\"";
    };
    std::string cfg = "url = " + q(url) + "\nrequest = " + q(method) + "\nheader = \"Content-Type: application/json\"\n";
    if (!bearer.empty()) cfg += "header = " + q("Authorization: Bearer " + bearer) + "\n";
    if (!body.empty()) cfg += "data-binary = " + q(body) + "\n";
    cfg += "silent\nmax-time = 20\nconnect-timeout = 10\nwrite-out = \"\\n%{http_code}\"\n";
    (void)!write(fd, cfg.data(), cfg.size());
    close(fd);
    const std::string out = runCapture("curl -K " + shq(cfgPath) + " 2>/dev/null");
    std::remove(cfgPath);
    const size_t nl = out.rfind('\n');
    if (nl != std::string::npos) {
        r.status = std::atoi(out.c_str() + nl + 1);
        r.body = out.substr(0, nl);
    }
    if (r.status == 0) r.error = "Sem conexão com a nuvem do Palco. Confira a internet.";
    return r;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

std::string rawMachineId() {
#ifdef __APPLE__
    const std::string out = runCapture("/usr/sbin/ioreg -rd1 -c IOPlatformExpertDevice 2>/dev/null");
    const size_t k = out.find("\"IOPlatformUUID\"");
    if (k != std::string::npos) {
        const size_t a = out.find('"', out.find('=', k) + 1);
        const size_t b = a == std::string::npos ? a : out.find('"', a + 1);
        if (b != std::string::npos) return out.substr(a + 1, b - a - 1);
    }
    return "";
#else
    std::ifstream f("/etc/machine-id");
    std::string id;
    std::getline(f, id);
    return trim(id);
#endif
}

std::string computerName() {
#ifdef __APPLE__
    const std::string n = trim(runCapture("/usr/sbin/scutil --get ComputerName 2>/dev/null"));
    if (!n.empty()) return n;
#endif
    char buf[256] = {};
    gethostname(buf, sizeof buf - 1);
    return buf[0] ? buf : "Computador";
}

std::string accountDir() {
    if (const char* d = std::getenv("PALCO_DADOS"); d && *d) return d;
    const char* h = std::getenv("HOME");
    const std::string home = h ? h : ".";
#ifdef __APPLE__
    return home + "/Library/Application Support/Palco";
#else
    return home + "/.config/palco";
#endif
}
#endif

std::string errorMessage(const HttpResult& r) {
    if (r.status == 0) return r.error;
    const std::string m = lic::jsonString(r.body, "message");
    if (!m.empty()) return m;
    return "A nuvem do Palco respondeu com erro (" + std::to_string(r.status) + ").";
}

}  // namespace

struct Account::Job {
    std::mutex m;
    bool done = false;
    std::string kind;
    HttpResult res;
};

void Account::init() {
    server_ = PALCO_NUVEM_URL;
    if (const char* v = std::getenv("PALCO_NUVEM"); v && *v) server_ = v;  // testes: outro servidor
    while (!server_.empty() && server_.back() == '/') server_.pop_back();
    keyOk_ = lic::parseKeyHex(PALCO_LICENCA_CHAVE, key_);
    if (const char* v = std::getenv("PALCO_LICENCA_CHAVE_TESTE"); v && *v && !PALCO_EXIGIR_LICENCA) keyOk_ = lic::parseKeyHex(v, key_);
    enforced_ = PALCO_EXIGIR_LICENCA != 0;
#ifdef _WIN32
    platformName_ = "windows";
#elif defined(__APPLE__)
    platformName_ = "mac";
#else
    platformName_ = "linux";
#endif
    const std::string dir = accountDir();
    std::error_code ec;
    fs::create_directories(fs::u8path(dir), ec);
    file_ = (fs::u8path(dir) / "conta.txt").u8string();
    load();
    std::string raw = rawMachineId();
    if (raw.empty()) {  // sem id da máquina: um id aleatório guardado na própria conta.txt
        if (deviceId_.empty()) {
            std::random_device rd;
            char b[40];
            std::snprintf(b, sizeof b, "%08x%08x%08x%08x", rd(), rd(), rd(), rd());
            deviceId_ = b;
            save();
        }
    } else {
        deviceId_ = lic::machineHash(raw);
    }
    deviceName_ = computerName();
    revalidate();
}

void Account::load() {
    std::ifstream f(fs::u8path(file_));
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t sp = line.find(' ');
        if (sp == std::string::npos) continue;
        const std::string k = line.substr(0, sp), v = line.substr(sp + 1);
        if (k == "email") email_ = v;
        else if (k == "sessao") session_ = v;
        else if (k == "licenca") license_ = v;
        else if (k == "visto") lastSeen_ = std::atoll(v.c_str());
        else if (k == "aparelho_local") deviceId_ = v;
    }
}

void Account::save() const {
    const std::string tmp = file_ + ".tmp";
    {
        std::ofstream f(fs::u8path(tmp), std::ios::trunc);
        f << "# Conta do Palco neste computador. Não envie este arquivo para ninguém.\n";
        if (!email_.empty()) f << "email " << email_ << "\n";
        if (!session_.empty()) f << "sessao " << session_ << "\n";
        if (!license_.empty()) f << "licenca " << license_ << "\n";
        if (lastSeen_) f << "visto " << lastSeen_ << "\n";
        if (rawMachineId().empty() && !deviceId_.empty()) f << "aparelho_local " << deviceId_ << "\n";
    }
#ifndef _WIN32
    chmod(tmp.c_str(), 0600);
#endif
    std::error_code ec;
    fs::rename(fs::u8path(tmp), fs::u8path(file_), ec);
}

void Account::revalidate() {
    const int64_t now = unixNow();
    if (!keyOk_) {
        info_ = {};
        info_.why = "Esta versão do Palco não está ligada à nuvem.";
        return;
    }
    info_ = lic::verify(license_, key_, deviceId_, now, lastSeen_);
    if (now > lastSeen_) {
        const bool changed = now - lastSeen_ > 3600;  // não grava o arquivo a cada quadro
        lastSeen_ = now;
        if (changed) save();
    }
}

std::string Account::devicesUrl() const { return server_ + "/dispositivos"; }

bool Account::busy() const {
    if (!job_) return false;
    std::lock_guard<std::mutex> l(job_->m);
    return !job_->done;
}

void Account::start(const char* kind, const std::string& method, const std::string& path, const std::string& body, bool auth) {
    if (busy() || server_.empty()) return;
    auto job = std::make_shared<Job>();
    job->kind = kind;
    job_ = job;
    const std::string url = server_ + path, bearer = auth ? session_ : std::string();
    std::thread([job, method, url, body, bearer] {
        HttpResult r = http(method, url, body, bearer);
        std::lock_guard<std::mutex> l(job->m);
        job->res = std::move(r);
        job->done = true;
    }).detach();
}

void Account::requestCode(const std::string& email) {
    std::string e = email;
    while (!e.empty() && e.back() == ' ') e.pop_back();
    while (!e.empty() && e.front() == ' ') e.erase(0, 1);
    if (e.find('@') == std::string::npos) {
        message_ = "Digite o seu e-mail.";
        messageError_ = true;
        return;
    }
    email_ = e;
    message_ = "Enviando o código…";
    messageError_ = false;
    start("codigo", "POST", "/v1/auth/code", "{\"email\":\"" + lic::jsonEscape(e) + "\"}", false);
}

void Account::verifyCode(const std::string& code) {
    std::string c;
    for (char ch : code)
        if (ch >= '0' && ch <= '9') c += ch;
    if (c.size() != 6) {
        message_ = "O código tem 6 números.";
        messageError_ = true;
        return;
    }
    message_ = "Entrando…";
    messageError_ = false;
    start("entrar", "POST", "/v1/auth/verify",
          "{\"email\":\"" + lic::jsonEscape(email_) + "\",\"code\":\"" + c + "\",\"device_id\":\"" + deviceId_ + "\",\"device_name\":\"" +
              lic::jsonEscape(deviceName_) + "\",\"platform\":\"" + platformName_ + "\"}",
          false);
}

void Account::refresh() {
    if (!loggedIn()) return;
    lastTry_ = appClock();
    start("licenca", "POST", "/v1/license", "{}", true);
}

void Account::deactivate() {
    if (!loggedIn()) return;
    message_ = "Desativando este computador…";
    messageError_ = false;
    start("desativar", "DELETE", "/v1/devices/" + deviceId_, "", true);
}

void Account::logout() {
    session_.clear();
    license_.clear();
    codeSent_ = false;
    save();
    revalidate();
}

void Account::applyLicense(const std::string& token) {
    license_ = token;
    save();
    revalidate();
}

void Account::poll() {
    if (job_) {
        std::shared_ptr<Job> j = job_;
        bool done;
        {
            std::lock_guard<std::mutex> l(j->m);
            done = j->done;
        }
        if (done) {
            job_.reset();
            const HttpResult& r = j->res;
            const bool ok = r.status == 200;
            if (j->kind == "codigo") {
                if (ok) {
                    codeSent_ = true;
                    message_ = "Mandamos um código de 6 números para " + email_ + ". Ele vale por 10 minutos.";
                    const std::string dev = lic::jsonString(r.body, "dev_code");  // servidor de testes devolve o código
                    if (!dev.empty()) message_ += " (teste: " + dev + ")";
                    messageError_ = false;
                } else {
                    message_ = errorMessage(r);
                    messageError_ = true;
                }
            } else if (j->kind == "entrar") {
                if (ok && !lic::jsonString(r.body, "token").empty()) {
                    session_ = lic::jsonString(r.body, "token");
                    codeSent_ = false;
                    save();
                    message_ = "Conta conectada. Ativando este computador…";
                    messageError_ = false;
                    refresh();
                } else {
                    message_ = errorMessage(r);
                    messageError_ = true;
                }
            } else if (j->kind == "licenca") {
                const std::string tok = lic::jsonString(r.body, "license");
                if (ok && !tok.empty()) {
                    applyLicense(tok);
                    if (info_.ok && info_.pro) {
                        message_.clear();
                        messageError_ = false;
                    } else {
                        message_ = info_.why;
                        messageError_ = true;
                    }
                } else if (r.status == 401) {  // computador removido no site (ou sessão apagada): sai
                    session_.clear();
                    license_.clear();
                    save();
                    revalidate();
                    message_ = "Este computador foi desativado na sua conta. Entre de novo para usar.";
                    messageError_ = true;
                } else {
                    message_ = errorMessage(r);  // sem rede ou limite de aparelhos: a licença atual continua valendo
                    messageError_ = r.status != 0 || !info_.ok;
                }
            } else if (j->kind == "desativar") {
                if (ok || r.status == 401) {
                    logout();
                    message_ = "Este computador foi desativado. A vaga ficou livre para outro.";
                    messageError_ = false;
                } else {
                    message_ = errorMessage(r);
                    messageError_ = true;
                }
            }
        }
    }
    // renovação automática: licença com mais de 12 h (ou vencendo), uma tentativa a cada 10 min
    if (!job_ && loggedIn() && configured()) {
        const int64_t now = unixNow();
        const bool stale = license_.empty() || !info_.ok || now - info_.issued > kRenewAfter;
        if (stale && appClock() - lastTry_ > kRetryEvery) refresh();
    }
}
