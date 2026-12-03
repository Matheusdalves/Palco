#pragma once
// Tema do Palco (estilo Apple, modo escuro): TODAS as cores, medidas e fontes da interface
// ficam aqui e em Theme.cpp. A interface (TesterApp.cpp) só usa estes nomes.
#include "imgui.h"

namespace palco_theme {

// Superfícies (macOS escuro)
inline const ImVec4 kBg(0.110f, 0.110f, 0.118f, 1);        // #1C1C1E fundo da janela
inline const ImVec4 kRail(0.137f, 0.137f, 0.145f, 1);      // #232325 barra lateral
inline const ImVec4 kPanel(0.173f, 0.173f, 0.180f, 1);     // #2C2C2E painéis/cartões
inline const ImVec4 kPanelV29(0.173f, 0.173f, 0.180f, 1);  // #2C2C2E painéis (nome antigo)
inline const ImVec4 kSurf(0.227f, 0.227f, 0.235f, 1);      // #3A3A3C elevação
inline const ImVec4 kSurf2(0.145f, 0.145f, 0.153f, 1);     // #252527 trilhos de rolagem
inline const ImVec4 kLine(1, 1, 1, 0.08f);                 // separadores rgba(255,255,255,0.08)
inline const ImVec4 kField(0.173f, 0.173f, 0.180f, 1);     // #2C2C2E campos, menus, cartões de grupo
inline const ImVec4 kFieldLine(0.239f, 0.239f, 0.251f, 1); // #3D3D40 contorno discreto de campos
inline const ImVec4 kIdle(0.227f, 0.227f, 0.235f, 1);      // #3A3A3C compassos que faltam, trilhos
inline const ImVec4 kDash(0.282f, 0.282f, 0.290f, 1);      // #48484A contorno tracejado
inline const ImVec4 kSegOn(0.282f, 0.282f, 0.290f, 1);     // #48484A segmento ativo
inline const ImVec4 kBtn(0.227f, 0.227f, 0.235f, 1);       // #3A3A3C botões "ghost"
inline const ImVec4 kBtnHover(0.282f, 0.282f, 0.290f, 1);  // #48484A botão com o mouse em cima

// Texto (contraste ≥ 4.5:1 sobre #1C1C1E, #2C2C2E e #3A3A3C)
inline const ImVec4 kText(0.961f, 0.961f, 0.969f, 1);   // #F5F5F7
inline const ImVec4 kMuted(0.682f, 0.682f, 0.698f, 1);  // #AEAEB2 secundário (≥ contraste de antes)
inline const ImVec4 kDarkText(0.043f, 0.043f, 0.047f, 1);  // #0B0B0C texto sobre cor cheia clara
inline const ImVec4 kInk(1, 1, 1, 1);                   // texto sobre o azul cheio (kAccentFill)
inline const ImVec4 kWhiteText(1, 1, 1, 1);

// Destaque azul do sistema
inline const ImVec4 kAccentSys(0.039f, 0.518f, 1.0f, 1);    // #0A84FF (fundos grandes: Play, seleção)
inline const ImVec4 kAccent(0.353f, 0.663f, 1.0f, 1);       // #5AA9FF texto/contornos em destaque (legível sobre cartões)
inline const ImVec4 kAccentHover(0.251f, 0.612f, 1.0f, 1);  // #409CFF
inline const ImVec4 kAccentActive(0.0f, 0.376f, 0.875f, 1); // #0060DF
inline const ImVec4 kAccentFill(0.0f, 0.408f, 0.851f, 1);   // #0068D9 botão primário (texto branco 5.3:1)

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
