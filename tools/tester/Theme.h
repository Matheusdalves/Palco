#pragma once
// Tema do Palco: TODAS as cores, medidas e fontes da interface ficam aqui e em Theme.cpp.
// v38: temas trocáveis na hora (Aparência). Cada tema é um conjunto de "tokens" (struct Tokens);
// setTheme() copia os tokens para as cores globais abaixo e para o estilo do ImGui, então a
// interface (TesterApp.cpp) continua usando só estes nomes.
#include "imgui.h"

namespace palco_theme {

// Superfícies (preenchidas por setTheme; valores iniciais = Premium grafite)
inline ImVec4 kBg(0.043f, 0.043f, 0.051f, 1);        // fundo
inline ImVec4 kRail(0.035f, 0.035f, 0.043f, 1);      // barra lateral
inline ImVec4 kBar(0.090f, 0.090f, 0.102f, 1);       // barra de controle (topo)
inline ImVec4 kPanel(0.043f, 0.043f, 0.051f, 1);     // painéis (= conteúdo)
inline ImVec4 kPanelV29(0.043f, 0.043f, 0.051f, 1);
inline ImVec4 kSurf(0.133f, 0.133f, 0.153f, 1);      // elevação
inline ImVec4 kSurf2(0.075f, 0.075f, 0.086f, 1);     // trilhos de rolagem
inline ImVec4 kLine(0.157f, 0.157f, 0.173f, 1);      // linhas de 1 px
inline ImVec4 kField(0.102f, 0.102f, 0.118f, 1);     // campos, menus
inline ImVec4 kFieldLine(0.157f, 0.157f, 0.173f, 1); // contorno de campos
inline ImVec4 kIdle(0.157f, 0.157f, 0.173f, 1);      // compassos que faltam
inline ImVec4 kDash(0.227f, 0.227f, 0.243f, 1);      // contorno tracejado
inline ImVec4 kSegOn(0.157f, 0.157f, 0.176f, 1);     // item ativo
inline ImVec4 kBtn(0.133f, 0.133f, 0.153f, 1);       // botões (#222227)
inline ImVec4 kBtnHover(0.173f, 0.173f, 0.196f, 1);  // botão com o mouse em cima (#2C2C32)
inline ImVec4 kLcd(0.031f, 0.031f, 0.039f, 1);       // display embutido
inline ImVec4 kLcdText(0.961f, 0.961f, 0.969f, 1);   // dígitos do display
inline ImVec4 kRegion(0.075f, 0.075f, 0.086f, 1);    // região da onda

// Texto (contraste ≥ 4.5:1 sobre as superfícies de cada tema)
inline ImVec4 kText(0.961f, 0.961f, 0.969f, 1);   // #F5F5F7
inline ImVec4 kMuted(0.631f, 0.631f, 0.667f, 1);  // #A1A1AA
inline ImVec4 kDarkText(0.043f, 0.043f, 0.047f, 1);
inline ImVec4 kInk(0.961f, 0.961f, 0.969f, 1);
inline ImVec4 kWhiteText(1, 1, 1, 1);

// Destaque: um só por tema. Verde só para "tocando".
inline ImVec4 kAccentSys(0.227f, 0.227f, 0.243f, 1);
inline ImVec4 kAccent(0.039f, 0.518f, 1.0f, 1);      // #0A84FF
inline ImVec4 kAccentHover(0.243f, 0.627f, 1.0f, 1);
inline ImVec4 kAccentActive(0.165f, 0.165f, 0.180f, 1);
inline ImVec4 kAccentFill(0.145f, 0.145f, 0.157f, 1);
inline ImVec4 kCyan(0.561f, 0.827f, 1.0f, 1);        // #8FD3FF início do degradê da logo
inline ImVec4 kViolet(1.0f, 0.373f, 0.635f, 1);      // #FF5FA2 fim do degradê da logo
inline const ImVec4 kOrangeSoft(1.0f, 0.659f, 0.373f, 1);
inline const ImVec4 kYellow(1.0f, 0.839f, 0.039f, 1);  // só o S (solo) aceso

// Estados (iguais em todos os temas)
inline const ImVec4 kGreen(0.188f, 0.820f, 0.345f, 1);  // #30D158 tocando / ok
inline const ImVec4 kAmber(1.0f, 0.624f, 0.039f, 1);    // #FF9F0A aviso
inline const ImVec4 kRed(1.0f, 0.412f, 0.380f, 1);      // #FF6961 parar/mute
inline const ImVec4 kRedSys(1.0f, 0.271f, 0.227f, 1);   // #FF453A
inline const ImVec4 kBlue(0.30f, 0.58f, 0.92f, 1);      // cor de categoria

// Tokens de um tema (Aparência).
enum SectionKind { SecCount = 0, SecIntro, SecVerse, SecPre, SecChorus, SecBridge, SecEnd, SecKinds };
enum PlayStyle { PlayLogo = 0, PlayLinear, PlayFlat };
struct Tokens {
    const char* name;  // nome mostrado
    const char* key;   // nome curto (config e capturas)
    ImVec4 bg, rail;
    ImVec4 cardTop, cardBot;  // gradiente vertical dos cartões (Aurora: translúcido)
    ImVec4 cardBorder;        // contorno dos cartões (alpha 0 = sem)
    ImVec4 cardLight;         // linha de luz de 1 px no topo (alpha 0 = sem)
    ImVec4 surf, surf2;       // superfícies internas
    ImVec4 text, muted, accent;
    ImVec4 sec[SecKinds];
    bool secDarkText;         // texto escuro sobre a cor da seção (tons pastel)
    float secDim;             // seções que não tocam: quanto da cor fica (0.4 = 40% da cor sobre o fundo)
    int playStyle;
    ImVec4 play0, play1, playIcon, playGlow;
    ImVec4 wave0, wave1;      // trecho tocado da onda (gradiente)
    bool waveThin;            // onda em traço fino (Calmo)
    float rCard, rSmall;      // raios
    bool bgGlow;              // brilhos radiais no fundo (Aurora)
    bool faderMetal;          // capa metálica nos faders (Dourado)
    bool faderLogo;           // preenchimento dos faders com o gradiente da logo (Aurora)
};

int themeCount();
const Tokens& themeAt(int i);
const Tokens& theme();  // o tema em uso
int themeIndex();
int themeFind(const char* key);  // -1 se não existir
// Troca o tema na hora: cores globais acima + cores e raios do ImGui.
void setTheme(int i);

// Tipo da seção pelo nome (Intro, Verso, Pré-refrão, Refrão, Ponte, Final, Contagem...).
int sectionKind(const char* name);

// Cores de seção/grupo um pouco menos saturadas (mistura com o cinza de mesma luminância).
ImVec4 soften(const ImVec4& c, float t = 0.15f);

// Sombra leve sob cartões/modais (retângulos arredondados com alpha baixo).
void shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, float S, float strength = 1);

}  // namespace palco_theme

// Estilo do ImGui + fontes. Chamar uma vez, depois de criar o contexto.
// fontDensity: 2 no Mac Retina (fontes nítidas sem mudar as medidas).
void applyTheme(float dpiScale, float fontDensity = 1.0f);
// Cor de limpeza da janela (= kBg).
void themeClearColor(float out[4]);
