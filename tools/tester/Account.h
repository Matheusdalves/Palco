#pragma once
// Conta e licença do Palco no computador (modelo "tipo Waves"): entra com o e-mail e o código
// de 6 dígitos, a nuvem ativa ESTE computador (até o limite de aparelhos do plano) e devolve
// uma licença assinada que vale 30 dias sem internet. O app renova sozinho quando tem rede.
// "Desativar este computador" libera a vaga para outro.
//
// Guardado em conta.txt (Windows: %APPDATA%\Palco; Mac: ~/Library/Application Support/Palco;
// PALCO_DADOS=<pasta> nos testes): e-mail, sessão, licença e o maior horário já visto.
//
// As chamadas de rede rodam numa thread; poll() (a cada quadro) aplica os resultados.
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include "palco/License.h"

class Account {
public:
    void init();
    void poll();  // a cada quadro: aplica respostas e renova a licença quando precisa

    bool configured() const { return !server_.empty() && keyOk_; }  // esta versão sabe falar com a nuvem
    bool enforced() const { return enforced_; }                      // esta versão só abre com licença
    bool unlocked() const { return !enforced_ || (info_.ok && info_.pro); }
    bool loggedIn() const { return !session_.empty(); }
    const palco::license::Info& info() const { return info_; }
    const std::string& email() const { return email_; }
    const std::string& server() const { return server_; }
    std::string devicesUrl() const;  // página "Meus dispositivos"

    bool busy() const;
    const std::string& message() const { return message_; }  // última mensagem (erro ou aviso)
    bool messageIsError() const { return messageError_; }
    bool codeSent() const { return codeSent_; }
    void resetCode() { codeSent_ = false; message_.clear(); }

    void requestCode(const std::string& email);
    void verifyCode(const std::string& code);
    void refresh();     // pede uma licença nova agora
    void deactivate();  // libera este computador na conta e sai
    void logout();      // sai sem liberar a vaga (a licença local é apagada)

private:
    struct Job;  // resposta de uma chamada (compartilhada com a thread)
    void start(const char* kind, const std::string& method, const std::string& path, const std::string& body, bool auth);
    void applyLicense(const std::string& token);
    void revalidate();
    void load();
    void save() const;

    std::string file_, server_, deviceId_, deviceName_, platformName_;
    uint8_t key_[32] = {};
    bool keyOk_ = false, enforced_ = false;
    std::string email_, session_, license_;
    int64_t lastSeen_ = 0;
    palco::license::Info info_;
    std::string message_;
    bool messageError_ = false, codeSent_ = false;
    double lastTry_ = -1e9;  // última renovação automática (relógio do app, s)
    std::shared_ptr<Job> job_;
};
