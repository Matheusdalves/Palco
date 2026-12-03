#pragma once
// Tema do Palco (estilo Apple, modo escuro): TODAS as cores, medidas e fontes da interface
// ficam aqui e em Theme.cpp. A interface (TesterApp.cpp) só usa estes nomes.
#include "imgui.h"

namespace palco_theme {

// Superfícies (v36: monocromático e plano)
inline const ImVec4 kBg(0.067f, 0.067f, 0.075f, 1);        // #111113 fundo da janela
inline const ImVec4 kRail(0.082f, 0.082f, 0.090f, 1);      // #151517 barra lateral
inline const ImVec4 kPanel(0.102f, 0.102f, 0.110f, 1);     // #1A1A1C painéis/cartões
inline const ImVec4 kPanelV29(0.102f, 0.102f, 0.110f, 1);  // #1A1A1C painéis (nome antigo)
inline const ImVec4 kSurf(0.137f, 0.137f, 0.149f, 1);      // #232326 elevação
inline const ImVec4 kSurf2(0.090f, 0.090f, 0.098f, 1);     // #171719 trilhos de rolagem
inline const ImVec4 kLine(0.173f, 0.173f, 0.188f, 1);      // #2C2C30 bordas de 1 px e separadores
inline const ImVec4 kField(0.122f, 0.122f, 0.133f, 1);     // #1F1F22 campos, menus, cartões de grupo
inline const ImVec4 kFieldLine(0.173f, 0.173f, 0.188f, 1); // #2C2C30 contorno discreto de campos
inline const ImVec4 kIdle(0.173f, 0.173f, 0.188f, 1);      // #2C2C30 compassos que faltam, trilhos
inline const ImVec4 kDash(0.227f, 0.227f, 0.243f, 1);      // #3A3A3E contorno tracejado
inline const ImVec4 kSegOn(0.173f, 0.173f, 0.188f, 1);     // #2C2C30 segmento ativo
inline const ImVec4 kBtn(0.137f, 0.137f, 0.149f, 1);       // #232326 botões
inline const ImVec4 kBtnHover(0.173f, 0.173f, 0.188f, 1);  // #2C2C30 botão com o mouse em cima

// Texto (contraste ≥ 4.5:1 sobre #1C1C1E, #2C2C2E e #3A3A3C)
inline const ImVec4 kText(0.949f, 0.949f, 0.957f, 1);   // #F2F2F4
inline const ImVec4 kMuted(0.631f, 0.631f, 0.651f, 1);  // #A1A1A6 secundário (6:1 sobre #232326)
inline const ImVec4 kDarkText(0.043f, 0.043f, 0.047f, 1);  // #0B0B0C texto sobre cor cheia clara
inline const ImVec4 kInk(0.949f, 0.949f, 0.957f, 1);  // texto do botão primário
inline const ImVec4 kWhiteText(1, 1, 1, 1);

// Destaque (v36): neutro. Cor só em coisas específicas (Play, seções, grupos, avisos).
inline const ImVec4 kAccentSys(0.227f, 0.227f, 0.243f, 1);  // #3A3A3E fundos de seleção
inline const ImVec4 kAccent(0.898f, 0.898f, 0.918f, 1);     // #E5E5EA texto/contornos em destaque
inline const ImVec4 kAccentHover(0.949f, 0.949f, 0.957f, 1);
inline const ImVec4 kAccentActive(0.173f, 0.173f, 0.188f, 1);
inline const ImVec4 kAccentFill(0.137f, 0.137f, 0.149f, 1);  // botão primário: mesmo cinza, com contorno claro
inline const ImVec4 kOrangeSoft(1.0f, 0.659f, 0.373f, 1);   // #FFA85F anterior/próxima
inline const ImVec4 kYellow(1.0f, 0.839f, 0.039f, 1);       // #FFD60A fade, solo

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
