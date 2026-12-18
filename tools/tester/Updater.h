#pragma once
// Aviso e instalação de versão nova do Palco.
// Consulta a última Release pública do GitHub (Matheusdalves/Palco), baixa o instalador da plataforma
// (Windows: Palco-Setup-X.exe, Mac: Palco-X.dmg) e o abre. Só o programa é trocado: VS, setlists,
// perfis e config ficam na pasta de dados e não são tocados.
#include <functional>
#include <string>

namespace updater {

struct Info {
    bool ok = false;        // a consulta funcionou
    std::string error;      // se !ok
    std::string version;    // "38.3.0" (sem o "v")
    std::string assetUrl;   // instalador da plataforma ("" se a Release não tiver)
    std::string assetName;
    long long assetSize = 0;
    std::string pageUrl;    // página da Release (plano B: abrir no navegador)
    std::string notes;      // texto da Release (pode ser vazio)
    bool newer = false;     // version > currentVersion()
};

// Versão deste programa (PALCO_VERSION do CMake).
std::string currentVersion();
// <0, 0, >0 (compara "38.2.0" com "38.10.1" número a número).
int compare(const std::string& a, const std::string& b);
// Consulta a última Release. Bloqueia (rede): chame fora da thread da interface.
Info check();
// Baixa o instalador para a pasta temporária. progress(0..1) devolve false para cancelar.
bool download(const Info& info, std::string& file, const std::function<bool(double)>& progress, std::string& error);
// Windows: roda o instalador em modo silencioso (ele fecha o Palco, troca o programa e abre de novo).
// Mac: abre o .dmg (arrastar para Aplicativos). Não fecha o Palco sozinho.
bool launchInstaller(const std::string& file, std::string& error);

// Para os testes: lê tag/asset/notas do JSON da API do GitHub.
Info parseRelease(const std::string& json);

}  // namespace updater
