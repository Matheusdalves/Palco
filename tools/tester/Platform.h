#pragma once
// Camada fina de plataforma do Palco: tudo o que muda entre Windows e Mac fica aqui
// (janelas de escolher pasta/arquivo, pastas de dados e de recursos, fontes, abrir no
// Explorer/Finder). A interface (TesterApp) e o motor não chamam API do sistema direto.
// Caminhos sempre em UTF-8.
#include <functional>
#include <string>
#include <vector>

namespace platform {

// Pasta do executável (no Mac: .../Palco.app/Contents/MacOS).
std::string exeDir();

// Recursos que acompanham o programa (fontes, logo, modelos\ do whisper).
// Windows: a pasta do .exe. Mac: Palco.app/Contents/Resources (ou a pasta do executável fora do bundle).
std::string resourceDir();

// Onde ficam o config, os perfis, as setlists e as falhas.
//  - PALCO_DADOS=<pasta> no ambiente: usa essa (testes).
//  - Windows instalado (arquivo palco-instalado.txt ao lado do .exe, criado pelo instalador):
//    %USERPROFILE%\Documents\Palco. Sem esse arquivo (cópias em Versões\, build): a pasta do .exe.
//  - Mac: ~/Library/Application Support/Palco.
// A pasta é criada se não existir.
std::string dataDir();

// Documentos do usuário (%USERPROFILE%\Documents ou ~/Documents).
std::string documentsDir();

// Janelas do sistema. Podem ser chamadas de outra thread (o TesterApp abre numa thread própria).
// Devolvem "" se o usuário cancelar.
void setOwnerWindow(void* nativeHandle);  // Windows: HWND da janela do Palco (a janela abre na frente dela)
std::string pickFolder(const std::string& title);
// exts: extensões sem ponto (ex. {"png","jpg"}); filterName: "Imagens (PNG, JPG)".
std::string pickFile(const std::string& title, const std::string& filterName, const std::vector<std::string>& exts);
std::string saveFile(const std::string& title, const std::string& filterName, const std::string& ext, const std::string& defName);

// Abre a pasta/arquivo no Explorer/Finder.
void openPath(const std::string& path);
// Abre as configurações de som do sistema.
void openSoundSettings();

// Junta acentos soltos (NFD) com a letra (NFC). Sem suporte: devolve igual.
std::string toNfc(const std::string& s);

// Fonte do sistema pelo nome do arquivo do Windows (ex. "segoeui.ttf"): caminho completo se existir, senão "".
// PALCO_FONTES_EMBUTIDAS=1 ignora as fontes do sistema (simula o Mac no Windows).
std::string systemFont(const char* windowsFile);
// Fonte que vem junto com o Palco (resources/fonts/<arquivo>), "" se faltar.
std::string bundledFont(const char* file);

// Relatório de falhas (só Windows: minidump + txt em <pasta>). No Mac não faz nada.
void installCrashHandler(const std::string& crashDir);

// iPad/iPhone e Android: o app (main_ios.mm / main_android.cpp) informa as pastas do aparelho e
// abre as janelas do sistema (escolher pasta/arquivo). Os ganchos são chamados fora da thread da
// tela e podem esperar a resposta do usuário. No Windows e no Mac isto não é usado.
struct MobileHooks {
    std::string resourceDir;   // recursos do app (fontes, logo)
    std::string dataDir;       // config, perfis, setlists
    std::string documentsDir;  // a biblioteca fica em <documentsDir>/Palco/VS
    std::function<std::string(const std::string& title)> pickFolder;
    std::function<std::string(const std::string& title, const std::vector<std::string>& exts)> pickFile;
};
void setMobileHooks(MobileHooks hooks);

}  // namespace platform
