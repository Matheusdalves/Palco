#pragma once
// Controle pelo celular: um servidor HTTP pequeno, só na rede local, que serve a página do
// controle remoto e recebe os toques dela. Não conhece o Palco: a interface publica o estado
// (JSON pronto) com setState() e, a cada quadro, pega as ações com takeActions().
//
//   GET  /                 página do controle (HTML com CSS e JS embutidos)
//   GET  /estado?c=CODIGO  estado atual (JSON)
//   POST /acao?c=CODIGO&a=AÇÃO[&i=N]   uma ação; responde com o estado
//
// O código (4 dígitos) vem na página do QR; sem ele o servidor responde 403. Várias tentativas
// erradas seguidas do mesmo aparelho bloqueiam esse aparelho por 1 minuto.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class RemoteServer {
public:
    struct Action {
        std::string name;  // tocar, proxima, anterior, secao, musica, fade, repetir, pad, clicklivre, cancelar
        int arg = -1;      // índice da seção/música (0..), -1 se não houver
    };

    RemoteServer() = default;
    ~RemoteServer() { stop(); }
    RemoteServer(const RemoteServer&) = delete;
    RemoteServer& operator=(const RemoteServer&) = delete;

    // Abre a porta em todas as interfaces de rede. false + err se a porta estiver ocupada.
    bool start(int port, const std::string& code, std::string& err);
    void stop();
    bool running() const { return running_.load(); }
    int port() const { return port_; }

    void setCode(const std::string& code);
    void setState(std::string json);   // thread da interface
    std::vector<Action> takeActions();  // thread da interface
    int clients() const;                // aparelhos que falaram com o Palco nos últimos 5 s

    // Endereços IPv4 desta máquina na rede local (o primeiro é o da rota padrão).
    static std::vector<std::string> localAddresses();

private:
    void loop();
    void handle(intptr_t sock, const std::string& peer);

    std::atomic<bool> running_{false};
    std::atomic<int> active_{0};  // conexões sendo atendidas
    std::thread thread_;
    intptr_t listen_ = -1;
    int port_ = 0;

    mutable std::mutex mutex_;
    std::string code_;
    std::string state_ = "{}";
    std::vector<Action> actions_;
    using Clock = std::chrono::steady_clock;
    std::map<std::string, Clock::time_point> seen_;  // aparelho -> último pedido com o código certo
    struct Fails { int n = 0; Clock::time_point until{}; };
    std::map<std::string, Fails> fails_;
};
