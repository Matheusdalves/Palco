#include "RemoteServer.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
static const sock_t kBad = INVALID_SOCKET;
static void closeSock(sock_t s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <ifaddrs.h>
#include <net/if.h>
using sock_t = int;
static const sock_t kBad = -1;
static void closeSock(sock_t s) { close(s); }
#endif

#include "RemotePage.h"

namespace {

#ifdef _WIN32
// Winsock precisa ser iniciado uma vez por processo.
bool netInit() {
    static const bool ok = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    return ok;
}
#else
bool netInit() { return true; }
#endif

void setTimeouts(sock_t s, int ms) {
#ifdef _WIN32
    DWORD t = DWORD(ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof t);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&t), sizeof t);
#else
    timeval t{ms / 1000, (ms % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof t);
#endif
}

void sendAll(sock_t s, const std::string& data) {
    size_t done = 0;
    while (done < data.size()) {
#ifdef MSG_NOSIGNAL
        const int flags = MSG_NOSIGNAL;
#else
        const int flags = 0;
#endif
        const int n = int(send(s, data.data() + done, int(std::min<size_t>(data.size() - done, 1 << 16)), flags));
        if (n <= 0) return;
        done += size_t(n);
    }
}

void reply(sock_t s, int status, const char* type, const std::string& body) {
    const char* text = status == 200 ? "OK" : status == 403 ? "Forbidden" : status == 429 ? "Too Many Requests" : "Not Found";
    std::string h = "HTTP/1.1 " + std::to_string(status) + " " + text + "\r\nContent-Type: " + type +
                    "\r\nContent-Length: " + std::to_string(body.size()) +
                    "\r\nCache-Control: no-store\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\n\r\n";
    sendAll(s, h + body);
}

// Valor de um parâmetro da query ("" se não houver). Só dígitos, letras e alguns sinais.
std::string queryParam(const std::string& query, const char* name) {
    const std::string key = std::string(name) + "=";
    size_t p = 0;
    while (p < query.size()) {
        size_t e = query.find('&', p);
        if (e == std::string::npos) e = query.size();
        if (query.compare(p, key.size(), key) == 0) {
            std::string v = query.substr(p + key.size(), e - p - key.size());
            v.erase(std::remove_if(v.begin(), v.end(), [](char c) { return !(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '+' || c == '_'); }),
                    v.end());
            return v.substr(0, 32);
        }
        p = e + 1;
    }
    return {};
}

}  // namespace

bool RemoteServer::start(int port, const std::string& code, std::string& err) {
    stop();
    if (!netInit()) {
        err = "Não consegui iniciar a rede.";
        return false;
    }
    sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBad) {
        err = "Não consegui abrir a rede.";
        return false;
    }
#ifdef _WIN32
    BOOL excl = TRUE;  // ninguém mais pode pegar a mesma porta por cima
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof excl);
#else
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(static_cast<unsigned short>(port));
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(s, 16) != 0) {
        closeSock(s);
        err = "A porta " + std::to_string(port) + " já está em uso por outro programa.";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        code_ = code;
        seen_.clear();
        fails_.clear();
        actions_.clear();
    }
    listen_ = intptr_t(s);
    port_ = port;
    running_ = true;
    thread_ = std::thread([this] { loop(); });
    return true;
}

void RemoteServer::stop() {
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) thread_.join();  // o laço acorda a cada 200 ms para ver running_
    for (int i = 0; i < 300 && active_.load() > 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));  // conexões em andamento (no máximo ~2,5 s)
    closeSock(sock_t(listen_));
    listen_ = -1;
}

void RemoteServer::setCode(const std::string& code) {
    std::lock_guard<std::mutex> lock(mutex_);
    code_ = code;
    fails_.clear();
}

void RemoteServer::setState(std::string json) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_ = std::move(json);
}

std::vector<RemoteServer::Action> RemoteServer::takeActions() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Action> out;
    out.swap(actions_);
    return out;
}

int RemoteServer::clients() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = Clock::now();
    int n = 0;
    for (const auto& kv : seen_)
        if (now - kv.second < std::chrono::seconds(5)) ++n;
    return n;
}

void RemoteServer::loop() {
    const sock_t ls = sock_t(listen_);
    while (running_) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(ls, &rd);
        timeval tv{0, 200000};
        const int r = select(int(ls) + 1, &rd, nullptr, nullptr, &tv);
        if (r <= 0) continue;
        sockaddr_in peer{};
#ifdef _WIN32
        int len = sizeof peer;
#else
        socklen_t len = sizeof peer;
#endif
        const sock_t c = accept(ls, reinterpret_cast<sockaddr*>(&peer), &len);
        if (c == kBad) continue;
        char ip[64] = {};
        inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
        if (active_.load() >= 16) {  // aparelhos demais ao mesmo tempo: recusa este
            closeSock(c);
            continue;
        }
        setTimeouts(c, 1000);
        // Cada conexão na sua thread: um navegador que abre a conexão e não pede nada
        // (pré-conexão) não atrasa os toques dos outros.
        ++active_;
        std::string peerIp = ip;
        std::thread([this, c, peerIp] {
            handle(intptr_t(c), peerIp);
            closeSock(c);
            --active_;
        }).detach();
    }
}

void RemoteServer::handle(intptr_t sockIn, const std::string& peer) {
    const sock_t s = sock_t(sockIn);
    // Lê só o cabeçalho (os pedidos da página não têm corpo).
    std::string req;
    char buf[2048];
    const auto deadline = Clock::now() + std::chrono::milliseconds(1200);
    while (req.find("\r\n\r\n") == std::string::npos && req.size() < 8192 && Clock::now() < deadline) {
        const int n = int(recv(s, buf, sizeof buf, 0));
        if (n <= 0) break;
        req.append(buf, size_t(n));
    }
    const size_t sp1 = req.find(' ');
    const size_t sp2 = sp1 == std::string::npos ? std::string::npos : req.find(' ', sp1 + 1);
    if (sp2 == std::string::npos) return;
    const std::string method = req.substr(0, sp1);
    std::string target = req.substr(sp1 + 1, sp2 - sp1 - 1);
    std::string query;
    if (const size_t q = target.find('?'); q != std::string::npos) {
        query = target.substr(q + 1);
        target.resize(q);
    }

    if (method == "GET" && (target == "/" || target == "/index.html")) {
        reply(s, 200, "text/html; charset=utf-8", remotePageHtml());
        return;
    }
    if (method == "GET" && target == "/favicon.ico") {
        reply(s, 404, "text/plain", "");
        return;
    }
    const bool isState = method == "GET" && target == "/estado";
    const bool isAction = (method == "POST" || method == "GET") && target == "/acao";
    if (!isState && !isAction) {
        reply(s, 404, "text/plain; charset=utf-8", "Não encontrado");
        return;
    }

    const std::string code = queryParam(query, "c");
    std::string body;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now = Clock::now();
        Fails& f = fails_[peer];
        if (f.until > now) {
            reply(s, 429, "application/json", "{\"erro\":\"bloqueado\"}");
            return;
        }
        if (code.empty() || code != code_) {
            if (++f.n >= 8) {  // muitas tentativas erradas: espera 1 minuto
                f.n = 0;
                f.until = now + std::chrono::minutes(1);
            }
            reply(s, 403, "application/json", "{\"erro\":\"codigo\"}");
            return;
        }
        f.n = 0;
        seen_[peer] = now;
        if (isAction) {
            Action a;
            a.name = queryParam(query, "a");
            const std::string i = queryParam(query, "i");
            a.arg = i.empty() ? -1 : std::atoi(i.c_str());
            if (!a.name.empty() && actions_.size() < 64) actions_.push_back(std::move(a));
        }
        body = state_;
    }
    reply(s, 200, "application/json; charset=utf-8", body);
}

std::vector<std::string> RemoteServer::localAddresses() {
    std::vector<std::string> out;
    if (!netInit()) return out;
    auto add = [&](const std::string& ip) {
        if (ip.empty() || ip.rfind("127.", 0) == 0 || ip.rfind("169.254.", 0) == 0) return;
        if (std::find(out.begin(), out.end(), ip) == out.end()) out.push_back(ip);
    };
    // 1) O endereço usado para sair para a rede (connect em UDP não manda nada).
    {
        sock_t s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s != kBad) {
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_port = htons(53);
            inet_pton(AF_INET, "10.255.255.255", &a.sin_addr);
            if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
                sockaddr_in me{};
#ifdef _WIN32
                int len = sizeof me;
#else
                socklen_t len = sizeof me;
#endif
                if (getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0) {
                    char ip[64] = {};
                    inet_ntop(AF_INET, &me.sin_addr, ip, sizeof ip);
                    add(ip);
                }
            }
            closeSock(s);
        }
    }
    // 2) Os outros endereços da máquina (Wi-Fi e cabo ao mesmo tempo, roteador sem internet...).
#ifdef _WIN32
    char host[256] = {};
    if (gethostname(host, sizeof host) == 0) {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        if (getaddrinfo(host, nullptr, &hints, &res) == 0) {
            for (addrinfo* p = res; p; p = p->ai_next) {
                char ip[64] = {};
                inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(p->ai_addr)->sin_addr, ip, sizeof ip);
                add(ip);
            }
            freeaddrinfo(res);
        }
    }
#else
    ifaddrs* ifs = nullptr;
    if (getifaddrs(&ifs) == 0) {
        for (ifaddrs* p = ifs; p; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET || (p->ifa_flags & IFF_LOOPBACK) || !(p->ifa_flags & IFF_UP)) continue;
            char ip[64] = {};
            inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(p->ifa_addr)->sin_addr, ip, sizeof ip);
            add(ip);
        }
        freeifaddrs(ifs);
    }
#endif
    return out;
}
