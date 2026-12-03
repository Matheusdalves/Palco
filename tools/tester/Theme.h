#pragma once
// Tema do Palco (estilo Apple, modo escuro): TODAS as cores, medidas e fontes da interface
// ficam aqui e em Theme.cpp. A interface (TesterApp.cpp) só usa estes nomes.
#include "imgui.h"

namespace palco_theme {

// Superfícies (v37: áreas de ponta a ponta, tons próximos, linhas de 1 px)
inline const ImVec4 kBg(0.098f, 0.098f, 0.106f, 1);        // #19191B conteúdo
inline const ImVec4 kRail(0.086f, 0.086f, 0.094f, 1);      // #161618 barra lateral
inline const ImVec4 kBar(0.118f, 0.118f, 0.129f, 1);       // #1E1E21 barra de controle (topo)
inline const ImVec4 kPanel(0.098f, 0.098f, 0.106f, 1);     // #19191B painéis (= conteúdo)
inline const ImVec4 kPanelV29(0.098f, 0.098f, 0.106f, 1);
inline const ImVec4 kSurf(0.137f, 0.137f, 0.149f, 1);      // #232326 elevação
inline const ImVec4 kSurf2(0.086f, 0.086f, 0.094f, 1);     // trilhos de rolagem
inline const ImVec4 kLine(0.165f, 0.165f, 0.176f, 1);      // #2A2A2D linhas de 1 px
inline const ImVec4 kField(0.118f, 0.118f, 0.129f, 1);     // #1E1E21 campos, menus
inline const ImVec4 kFieldLine(0.165f, 0.165f, 0.176f, 1); // #2A2A2D contorno de campos
inline const ImVec4 kIdle(0.165f, 0.165f, 0.176f, 1);      // #2A2A2D compassos que faltam
inline const ImVec4 kDash(0.227f, 0.227f, 0.243f, 1);      // #3A3A3E contorno tracejado
inline const ImVec4 kSegOn(0.165f, 0.165f, 0.180f, 1);     // #2A2A2E item ativo
inline const ImVec4 kBtn(0.145f, 0.145f, 0.157f, 1);       // #252528 botões
inline const ImVec4 kBtnHover(0.180f, 0.180f, 0.196f, 1);  // #2E2E32 botão com o mouse em cima
inline const ImVec4 kLcd(0.055f, 0.059f, 0.063f, 1);       // #0E0F10 display embutido
inline const ImVec4 kLcdText(0.910f, 0.933f, 0.949f, 1);   // #E8EEF2 dígitos do display
inline const ImVec4 kRegion(0.125f, 0.125f, 0.141f, 1);    // #202024 região da onda

// Texto (contraste ≥ 4.5:1 sobre #1C1C1E, #2C2C2E e #3A3A3C)
inline const ImVec4 kText(0.949f, 0.949f, 0.957f, 1);   // #F2F2F4
inline const ImVec4 kMuted(0.631f, 0.631f, 0.651f, 1);  // #A1A1A6 secundário (6:1 sobre #232326)
inline const ImVec4 kDarkText(0.043f, 0.043f, 0.047f, 1);  // #0B0B0C texto sobre cor cheia clara
inline const ImVec4 kInk(0.949f, 0.949f, 0.957f, 1);  // texto do botão primário
inline const ImVec4 kWhiteText(1, 1, 1, 1);

// Destaque (v37): um só, frio e moderno (combina com a logo). Verde só para "tocando".
inline const ImVec4 kAccentSys(0.227f, 0.227f, 0.243f, 1);  // #3A3A3E fundos de seleção neutros
inline const ImVec4 kAccent(0.369f, 0.608f, 1.0f, 1);       // #5E9BFF seleção/foco
inline const ImVec4 kAccentHover(0.478f, 0.678f, 1.0f, 1);
inline const ImVec4 kAccentActive(0.165f, 0.165f, 0.180f, 1);
inline const ImVec4 kAccentFill(0.145f, 0.145f, 0.157f, 1);  // botão primário: cinza com contorno
inline const ImVec4 kCyan(0.298f, 0.820f, 1.0f, 1);         // #4CD1FF início do degradê especial
inline const ImVec4 kViolet(0.643f, 0.486f, 1.0f, 1);       // #A47CFF fim do degradê especial
inline const ImVec4 kOrangeSoft(1.0f, 0.659f, 0.373f, 1);
inline const ImVec4 kYellow(1.0f, 0.839f, 0.039f, 1);       // #FFD60A só o S (solo) aceso

// Estados
inline const ImVec4 kGreen(0.188f, 0.820f, 0.345f, 1);  // #30D158 tocando / ok
inline const ImVec4 kAmber(1.0f, 0.624f, 0.039f, 1);    // #FF9F0A aviso
inline const ImVec4 kRed(1.0f, 0.412f, 0.380f, 1);      // #FF6961 parar/mute (vermelho #FF453A legível em texto)
inline const ImVec4 kRedSys(1.0f, 0.271f, 0.227f, 1);   // #FF453A
inline const ImVec4 kBlue(0.30f, 0.58f, 0.92f, 1);      // cor de categoria (teclas, padrão)

// Cores de seção/grupo um pouco menos saturadas (mistura com o cinza de mesma luminância).
ImVec4 soften(const ImVec4& c, float t = 0.15f);

// Sombra leve sob cartões/modais (retângulos arredondados com alpha baixo).
void shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, float S, float strength = 1);

}  // namespace palco_theme

// Estilo do ImGui + fontes. Chamar uma vez, depois de criar o contexto.
void applyTheme(float dpiScale);
// Cor de limpeza da janela (= kBg).
void themeClearColor(float out[4]);
