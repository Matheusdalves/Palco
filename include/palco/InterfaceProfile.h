#pragma once
// Perfis de interface: dão nome às portas físicas de uma placa (Porta 1 Esq, Porta 3 Dir…)
// e dizem qual canal da placa vai para cada uma. O motor continua trabalhando com canais da
// placa; o perfil só traduz na tela e guarda as rotas daquela interface.
//
// Arquivo de texto (UTF-8), um por perfil, na pasta "perfis" ao lado do config:
//   nome C-Media 7.1 USB
//   detectar VID_0D8C&PID_0102      (trecho do ID do aparelho; pode repetir)
//   detectar_nome USB Sound Device  (trecho do nome; opcional)
//   canais 8
//   exclusivo 1
//   taxa 48000
//   imagem C-Media 7.1 USB.jpg      (opcional: foto na pasta perfis)
//   porta 2 1 Porta 1               (canal esquerdo, canal direito, rótulo; canais a partir de 1; direito 0 = mono)
//   rota banda 0 1 0                (rota salva: modo canalA canalB, canais a partir de 0; modo 0 estéreo, 1 mono, 2 desligado, 3 igual à Banda)
#include <string>
#include <vector>

namespace palco {

struct ProfilePort {
    std::string label;
    int left = -1;   // canal da placa (0 = primeiro)
    int right = -1;  // -1 = porta mono (só o canal esquerdo)
    bool stereo() const { return left >= 0 && right >= 0 && right != left; }
};

struct ProfileRoute {
    std::string bus;  // chave do barramento (banda, click, guia, pad, bateria…)
    int mode = 0, a = 0, b = 1;
};

struct InterfaceProfile {
    std::string name;
    std::vector<std::string> match;      // trechos do ID do aparelho (sem diferenciar maiúsculas)
    std::vector<std::string> matchName;  // trechos do nome
    int channels = 2;
    bool exclusive = true;
    int sampleRate = 48000;
    std::vector<ProfilePort> ports;
    std::vector<ProfileRoute> routes;  // vazio = ainda não escolhidas (o Palco pergunta)
    std::string image;                 // foto escolhida pelo usuário (arquivo na pasta perfis); vazio = desenho
};

std::string profileToText(const InterfaceProfile& p);
bool profileFromText(const std::string& text, InterfaceProfile& p, std::string& err);
bool profileMatches(const InterfaceProfile& p, const std::string& deviceId, const std::string& deviceName);
std::string profileFileName(const std::string& name);  // nome seguro para arquivo, com ".txt"

// Escolhas de rota na ordem física: "Porta 1 (estéreo)", "Porta 1 Esq", "Porta 1 Dir", …
struct PortChoice {
    std::string label;
    int mode = 1;  // 0 estéreo, 1 mono
    int a = 0, b = 0;
};
std::vector<PortChoice> portChoices(const InterfaceProfile& p);
int findPortChoice(const std::vector<PortChoice>& c, int mode, int a, int b);  // -1 = nenhuma
// Nome de um canal da placa pelo perfil ("Porta 3 Dir"); "" se nenhuma porta usa o canal.
std::string channelLabel(const InterfaceProfile& p, int channel);

// Leitura e gravação na pasta de perfis (caminhos em UTF-8).
std::vector<InterfaceProfile> loadProfiles(const std::string& dir, std::vector<std::string>* files = nullptr);
bool saveProfile(const std::string& file, const InterfaceProfile& p, std::string& err);

}  // namespace palco
