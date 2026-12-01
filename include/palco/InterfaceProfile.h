#pragma once
// Perfis de interface: dão nome às portas físicas de uma placa (Porta 1 Esq, Saída 3, Canal USB 5…)
// e dizem qual canal da placa vai para cada uma. O motor continua trabalhando com canais da
// placa; o perfil só traduz na tela e guarda as rotas daquela interface.
//
// Arquivo de texto (UTF-8), um por perfil, na pasta "perfis" ao lado do config:
//   nome C-Media 7.1 USB
//   tipo interface                  (interface, rack, mesa ou mesa_analogica: muda o desenho)
//   detectar VID_0D8C&PID_0102      (trecho do ID do aparelho; pode repetir)
//   detectar_nome USB Sound Device  (trecho do nome; opcional; trechos de até 3 letras valem só como palavra inteira)
//   canais 8
//   exclusivo 1
//   taxa 48000
//   imagem C-Media 7.1 USB.jpg      (opcional: foto na pasta perfis)
//   porta 2 1 Porta 1               (canal esquerdo, canal direito, rótulo; canais a partir de 1; direito 0 = mono)
//   porta 1 2 Saída 1/2 | Saída 1 | Saída 2   (opcional: rótulos de cada lado depois de "|")
//   sem_uso 7 8                     (canais que o usuário não usa: ficam sem sinal)
//   rota banda 0 1 0                (rota salva: modo canalA canalB, canais a partir de 0; modo 0 estéreo, 1 mono, 2 desligado, 3 igual à Banda)
//
// Catálogo (perfis\catalogo.txt): modelos reais, um bloco por modelo separado por "===", com as mesmas
// chaves e mais: modelo, saidas, rotulo (Saída / Canal USB), verificado, nota.
#include <cstdint>
#include <string>
#include <vector>

namespace palco {

struct ProfilePort {
    std::string label;
    int left = -1;   // canal da placa (0 = primeiro)
    int right = -1;  // -1 = porta mono (só o canal esquerdo)
    std::string labelL, labelR;  // rótulos de cada lado (vazio = "<rótulo> Esq/Dir")
    bool stereo() const { return left >= 0 && right >= 0 && right != left; }
};

struct ProfileRoute {
    std::string bus;  // chave do barramento (banda, click, guia, pad, bateria…)
    int mode = 0, a = 0, b = 1;
};

struct InterfaceProfile {
    std::string name;
    std::string kind = "interface";      // interface, rack, mesa, mesa_analogica
    std::vector<std::string> match;      // trechos do ID do aparelho (sem diferenciar maiúsculas)
    std::vector<std::string> matchName;  // trechos do nome
    int channels = 2;
    bool exclusive = true;
    int sampleRate = 48000;
    std::vector<ProfilePort> ports;
    std::vector<int> unused;           // canais sem uso (0 = primeiro)
    std::vector<ProfileRoute> routes;  // vazio = ainda não escolhidas (o Palco pergunta)
    std::string image;                 // foto escolhida pelo usuário (arquivo na pasta perfis); vazio = desenho
    bool isUnused(int ch) const;
};

std::string profileToText(const InterfaceProfile& p);
bool profileFromText(const std::string& text, InterfaceProfile& p, std::string& err);
bool profileMatches(const InterfaceProfile& p, const std::string& deviceId, const std::string& deviceName);
std::string profileFileName(const std::string& name);  // nome seguro para arquivo, com ".txt"

// Escolhas de rota na ordem física: "Porta 1 (estéreo)", "Porta 1 Esq", "Porta 1 Dir", … (sem os canais sem uso)
struct PortChoice {
    std::string label;
    int mode = 1;  // 0 estéreo, 1 mono
    int a = 0, b = 0;
};
std::vector<PortChoice> portChoices(const InterfaceProfile& p);
int findPortChoice(const std::vector<PortChoice>& c, int mode, int a, int b);  // -1 = nenhuma
// Nome de um canal da placa pelo perfil ("Porta 3 Dir"); "" se nenhuma porta usa o canal.
std::string channelLabel(const InterfaceProfile& p, int channel);

// Saídas físicas na ordem da interface (uma por lado de cada porta), para a caixa "Saídas da …".
struct PhysOut {
    int channel = 0;
    std::string label;
    int port = 0;  // índice da porta (saídas da mesma porta = par estéreo natural)
};
std::vector<PhysOut> physicalOutputs(const InterfaceProfile& p);

// Rota de um barramento, no mesmo formato das rotas do Palco (modo 0 estéreo, 1 mono, 2 desligado, 3 igual à Banda).
struct BusRoute {
    int mode = 2, a = 0, b = 1;
};
// Rotas -> o que vai em cada saída física (bit b = barramento b). Barramentos "igual à Banda" não aparecem.
std::vector<uint32_t> assignFromRoutes(const std::vector<PhysOut>& outs, const std::vector<BusRoute>& routes);
// O que vai em cada saída -> rotas. Uma saída = mono; duas = estéreo (a primeira na ordem física é a esquerda).
// Grupos (índice >= firstGroup) sem saída ficam "igual à Banda". Falha se uma parte estiver em mais de 2 saídas.
bool routesFromAssign(const std::vector<PhysOut>& outs, const std::vector<uint32_t>& assign, int numBuses, int firstGroup,
                      std::vector<BusRoute>& routes, std::string& err, const char* const* busNames = nullptr);

// Leitura e gravação na pasta de perfis (caminhos em UTF-8). "catalogo.txt" não é um perfil.
std::vector<InterfaceProfile> loadProfiles(const std::string& dir, std::vector<std::string>* files = nullptr);
bool saveProfile(const std::string& file, const InterfaceProfile& p, std::string& err);

// Duas interfaces ao mesmo tempo: portas da principal (canais 0..chA-1) e da secundária (chA..), com o
// nome curto de cada uma ("C-Media · Porta 1", "Realtek · Saída 1"). Sem perfil (ou sem portas): pares "Saída N".
InterfaceProfile combineProfiles(const InterfaceProfile* a, int chA, const std::string& nameA, const InterfaceProfile* b, int chB,
                                 const std::string& nameB);
// Nome curto para os rótulos: "Alto-falantes (Realtek(R) Audio)" -> "Realtek"; "C-Media 7.1 USB" -> "C-Media".
std::string shortDeviceName(const std::string& name);

// Catálogo de interfaces e mesas reais.
struct CatalogEntry {
    InterfaceProfile profile;  // já com as portas (identidade 1..N em pares, ou as medidas)
    std::string brand;         // primeira palavra do modelo
    bool verified = false;
    std::string note;
    bool mixer() const { return profile.kind == "mesa" || profile.kind == "mesa_analogica"; }
};
std::vector<CatalogEntry> parseCatalog(const std::string& text);
const char* defaultCatalogText();

}  // namespace palco
