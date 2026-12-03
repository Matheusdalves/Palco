// Tema do Palco: estilo Apple em modo escuro (uso em palco, ambiente escuro).
// Cores em Theme.h; aqui ficam o estilo do ImGui, as fontes e os desenhos de sombra.
#include "Theme.h"

#include <algorithm>

#include "UiFonts.h"

namespace palco_theme {

ImVec4 soften(const ImVec4& c, float t) {
    const float l = 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
    return ImVec4(c.x + (l - c.x) * t, c.y + (l - c.y) * t, c.z + (l - c.z) * t, c.w);
}

void shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, float S, float strength) {
    // Desenhada por fora (contornos crescentes), então não escurece o conteúdo do cartão.
    for (int i = 1; i <= 6; ++i) {
        const float g = float(i) * 1.5f * S;
        const float dy = 2.0f * S;
        dl->AddRect(ImVec2(a.x - g, a.y - g + dy), ImVec2(b.x + g, b.y + g + dy),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(0, 0, 0, 0.10f * strength * float(7 - i) / 6.0f)), r + g, 0, 1.6f * S);
    }
}

}  // namespace palco_theme

using namespace palco_theme;

void themeClearColor(float out[4]) {
    out[0] = kBg.x;
    out[1] = kBg.y;
    out[2] = kBg.z;
    out[3] = 1;
}

namespace {

ImFont* addFont(const char* const* files, float px, const ImWchar* ranges) {
    ImGuiIO& io = ImGui::GetIO();
    for (const char* const* f = files; *f; ++f)
        if (ImFont* r = io.Fonts->AddFontFromFileTTF(*f, px, nullptr, ranges)) return r;
    return nullptr;
}

// Completa uma fonte com os glifos que faltarem (setas, ∞, −) a partir do Segoe UI e do Segoe UI Symbol.
void mergeFallback(float px, const ImWchar* ranges) {
    ImGuiIO& io = ImGui::GetIO();
    ImFontConfig cfg;
    cfg.MergeMode = true;
    io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", px, &cfg, ranges);
    io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisym.ttf", px, &cfg, ranges);
}

}  // namespace

void applyTheme(float scale) {
    ImGuiIO& io = ImGui::GetIO();
    // Latim + pontuação (…, –, ·), setas (→), − e ∞.
    static const ImWchar latin[] = {0x0020, 0x00FF, 0x2010, 0x2027, 0x2190, 0x2193, 0x2212, 0x2212, 0x221E, 0x221E, 0};
    static const char* const regular[] = {"C:\\Windows\\Fonts\\SegUIVar.ttf", "C:\\Windows\\Fonts\\segoeui.ttf", nullptr};
    static const char* const semibold[] = {"C:\\Windows\\Fonts\\seguisb.ttf", "C:\\Windows\\Fonts\\segoeui.ttf", nullptr};
    static const char* const bold[] = {"C:\\Windows\\Fonts\\segoeuib.ttf", nullptr};
    static const char* const numbers[] = {"C:\\Windows\\Fonts\\segoeui.ttf", nullptr};  // algarismos tabulares, traço firme
    static const char* const icons[] = {"C:\\Windows\\Fonts\\SegoeIcons.ttf", "C:\\Windows\\Fonts\\segmdl2.ttf", nullptr};
    static const ImWchar iconRanges[] = {0xE700, 0xF8FF, 0};

    // Fonte base: Segoe UI Variable (senão Segoe UI), 18 px na escala do monitor (mesmo tamanho de antes:
    // as medidas da tela derivam dela, então nada ao vivo fica menor).
    if (!addFont(regular, 18.0f * scale, latin)) io.Fonts->AddFontDefault();
    else mergeFallback(18.0f * scale, latin);
    UiFonts& f = uiFonts();
    f.big = addFont(numbers, 34.0f * scale, latin);
    f.label = addFont(semibold, 13.0f * scale, latin);
    f.mid = addFont(semibold, 15.0f * scale, latin);
    f.title = addFont(semibold, 19.0f * scale, latin);
    f.section = addFont(semibold, 23.0f * scale, latin);
    f.heavy = addFont(bold, 44.0f * scale, latin);
    f.tiny = addFont(regular, 9.0f * scale, latin);
    f.tinyBold = addFont(semibold, 10.0f * scale, latin);
    f.iconSmall = addFont(icons, 14.0f * scale, iconRanges);
    f.iconMid = addFont(icons, 24.0f * scale, iconRanges);
    f.icon = addFont(icons, 18.0f * scale, iconRanges);
    f.iconBig = addFont(icons, 26.0f * scale, iconRanges);

    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 12;
    s.ChildRounding = 12;
    s.FrameRounding = 8;
    s.PopupRounding = 10;
    s.GrabRounding = 8;  // pílula
    s.TabRounding = 8;
    s.ScrollbarRounding = 12;
    s.WindowBorderSize = 0;
    s.FrameBorderSize = 0;
    s.ChildBorderSize = 1;  // linha fina na cor de separador
    s.PopupBorderSize = 1;
    s.WindowPadding = ImVec2(16, 16);
    s.FramePadding = ImVec2(12, 8);
    s.ItemSpacing = ImVec2(10, 10);
    s.ItemInnerSpacing = ImVec2(8, 6);
    s.CellPadding = ImVec2(8, 6);
    s.ScrollbarSize = 10;
    s.GrabMinSize = 14;
    s.SelectableTextAlign = ImVec2(0, 0.5f);

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = kText;
    c[ImGuiCol_TextDisabled] = kMuted;
    c[ImGuiCol_WindowBg] = kBg;
    c[ImGuiCol_ChildBg] = kPanel;
    c[ImGuiCol_PopupBg] = kField;
    c[ImGuiCol_Border] = kLine;
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = kSurf;
    c[ImGuiCol_FrameBgHovered] = kBtnHover;
    c[ImGuiCol_FrameBgActive] = ImVec4(0.322f, 0.322f, 0.333f, 1);
    c[ImGuiCol_Button] = kBtn;
    c[ImGuiCol_ButtonHovered] = kBtnHover;
    c[ImGuiCol_ButtonActive] = ImVec4(0.322f, 0.322f, 0.333f, 1);
    c[ImGuiCol_Header] = ImVec4(kAccentSys.x, kAccentSys.y, kAccentSys.z, 0.22f);
    c[ImGuiCol_HeaderHovered] = ImVec4(1, 1, 1, 0.06f);
    c[ImGuiCol_HeaderActive] = ImVec4(kAccentSys.x, kAccentSys.y, kAccentSys.z, 0.32f);
    c[ImGuiCol_CheckMark] = kAccent;
    c[ImGuiCol_SliderGrab] = kAccentSys;
    c[ImGuiCol_SliderGrabActive] = kAccentHover;
    c[ImGuiCol_Separator] = kLine;
    c[ImGuiCol_SeparatorHovered] = kAccentHover;
    c[ImGuiCol_SeparatorActive] = kAccentSys;
    c[ImGuiCol_Tab] = kBtn;
    c[ImGuiCol_TabHovered] = kBtnHover;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.18f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.28f);
    c[ImGuiCol_ScrollbarGrabActive] = ImVec4(1, 1, 1, 0.38f);
    c[ImGuiCol_TableHeaderBg] = kPanel;
    c[ImGuiCol_TableBorderLight] = kLine;
    c[ImGuiCol_TableBorderStrong] = kLine;
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.025f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(kAccentSys.x, kAccentSys.y, kAccentSys.z, 0.35f);
    c[ImGuiCol_NavHighlight] = kAccent;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
}
