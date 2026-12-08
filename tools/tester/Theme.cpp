// Tema do Palco: temas trocáveis (Aparência), estilo do ImGui, fontes e desenhos de sombra.
// Cores globais em Theme.h; aqui ficam os tokens de cada tema.
#include "Theme.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>

#include "Platform.h"
#include "UiFonts.h"

namespace palco_theme {

namespace {

constexpr ImVec4 hex(unsigned v, float a = 1) {
    return ImVec4(float((v >> 16) & 0xFF) / 255.0f, float((v >> 8) & 0xFF) / 255.0f, float(v & 0xFF) / 255.0f, a);
}
ImVec4 mixv(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

// Ordem das seções: contagem, intro, verso, pré, refrão, ponte, final.
const Tokens kThemes[] = {
    {"Premium grafite", "premium",
     hex(0x0B0B0D), hex(0x09090B),
     hex(0x1A1A1E), hex(0x131316), hex(0xFFFFFF, 0.08f), hex(0xFFFFFF, 0.07f),
     hex(0x222227), hex(0x2C2C32),
     hex(0xF5F5F7), hex(0xA1A1AA), hex(0x0A84FF),
     {hex(0x5A616C), hex(0x4F9AA5), hex(0x4A7FD8), hex(0x8A6FD8), hex(0xD9574F), hex(0xD99640), hex(0x6B7280)},
     false, 0.40f,
     PlayLogo, hex(0x8FD3FF), hex(0xFF5FA2), hex(0xFFFFFF), hex(0x7A5CFF, 0.45f),
     hex(0x8FD3FF), hex(0xFF5FA2), false,
     12, 8, false, false, false},
    {"Estúdio dourado", "dourado",
     hex(0x0B0B0D), hex(0x09090B),
     hex(0x1B1B1F), hex(0x141417), hex(0xFFFFFF, 0.08f), hex(0xFFFFFF, 0.07f),
     hex(0x232328), hex(0x2C2C32),
     hex(0xF4EFE6), hex(0x9B968C), hex(0xE2B874),
     {hex(0x606268), hex(0x5F8F95), hex(0x6F8FC7), hex(0x9A86C9), hex(0xC97A6D), hex(0xC89A5E), hex(0x77797F)},
     false, 0.40f,
     PlayLinear, hex(0xF3D39A), hex(0xC99549), hex(0x16130E), hex(0xE2B874, 0.30f),
     hex(0xF3D39A), hex(0xC99549), false,
     10, 6, false, true, false},
    {"Calmo", "calmo",
     hex(0x1F1E1C), hex(0x1B1A18),
     hex(0x262523), hex(0x262523), hex(0x000000, 0.0f), hex(0x000000, 0.0f),
     hex(0x2E2D2A), hex(0x383633),
     hex(0xEBE6DC), hex(0x9A958B), hex(0xE9A178),
     {hex(0x8E8A83), hex(0x8FB3AE), hex(0xA3B5D6), hex(0xB8A9CF), hex(0xE0A99A), hex(0xE3C08F), hex(0xA19D95)},
     true, 0.40f,
     PlayFlat, hex(0xEBE6DC), hex(0xEBE6DC), hex(0x1F1E1C), hex(0x000000, 0.0f),
     hex(0xEBE6DC), hex(0xE9A178), true,
     8, 4, false, false, false},
    {"Aurora", "aurora",
     hex(0x0C0B14), hex(0x0A0911),
     hex(0xFFFFFF, 0.07f), hex(0xFFFFFF, 0.05f), hex(0xFFFFFF, 0.11f), hex(0xFFFFFF, 0.08f),
     hex(0x1D1B29), hex(0x272436),
     hex(0xFBF9FF), hex(0xB3AECB), hex(0xA78BFA),
     {hex(0x64748B), hex(0x38BDF8), hex(0x6D8BFF), hex(0xA78BFA), hex(0xF472B6), hex(0xFBBF24), hex(0x94A3B8)},
     false, 0.40f,
     PlayLogo, hex(0x8FD3FF), hex(0xFF5FA2), hex(0xFFFFFF), hex(0x7A5CFF, 0.55f),
     hex(0x8FD3FF), hex(0xFF5FA2), false,
     16, 10, true, false, true},
    {"Palco preto", "preto",
     hex(0x000000), hex(0x000000),
     hex(0x111214), hex(0x111214), hex(0xFFFFFF, 0.06f), hex(0x000000, 0.0f),
     hex(0x1C1D20), hex(0x26272B),
     hex(0xFFFFFF), hex(0xA8A8AE), hex(0x0A84FF),
     {hex(0x636366), hex(0x30B0C7), hex(0x2F7CF6), hex(0x8E5CF7), hex(0xFF453A), hex(0xFF9F0A), hex(0x636366)},
     false, 0.35f,
     PlayFlat, hex(0x30D158), hex(0x30D158), hex(0x000000), hex(0x30D158, 0.25f),
     hex(0x30D158), hex(0x30D158), false,
     10, 6, false, false, false},
};
constexpr int kCount = int(sizeof kThemes / sizeof kThemes[0]);
int g_theme = 0;

}  // namespace

int themeCount() { return kCount; }
const Tokens& themeAt(int i) { return kThemes[std::clamp(i, 0, kCount - 1)]; }
const Tokens& theme() { return kThemes[g_theme]; }
int themeIndex() { return g_theme; }
int themeFind(const char* key) {
    for (int i = 0; i < kCount; ++i)
        if (key && std::strcmp(key, kThemes[i].key) == 0) return i;
    return -1;
}

int sectionKind(const char* name) {
    std::string n = name ? name : "";
    for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (n.rfind("contagem", 0) == 0 || n.rfind("pausa", 0) == 0 || n.rfind("count", 0) == 0) return SecCount;
    if (n.rfind("intro", 0) == 0) return SecIntro;
    if (n.rfind("verso", 0) == 0 || n.rfind("verse", 0) == 0) return SecVerse;
    if (n.rfind("pr", 0) == 0) return SecPre;
    if (n.rfind("refr", 0) == 0 || n.rfind("chorus", 0) == 0 || n.rfind("coro", 0) == 0) return SecChorus;
    if (n.rfind("ponte", 0) == 0 || n.rfind("bridge", 0) == 0) return SecBridge;
    if (n.rfind("final", 0) == 0 || n.rfind("outro", 0) == 0 || n.rfind("tag", 0) == 0) return SecEnd;
    return SecVerse;
}

float g_themeScale = 1.0f;

void setTheme(int i) {
    g_theme = std::clamp(i, 0, kCount - 1);
    const Tokens& t = kThemes[g_theme];
    // cartão opaco equivalente (Aurora tem cartões translúcidos; as telas comuns usam a cor opaca)
    auto over = [&](const ImVec4& c) { return mixv(t.bg, ImVec4(c.x, c.y, c.z, 1), c.w); };
    const ImVec4 card = over(t.cardBot), cardHi = over(t.cardTop);
    const ImVec4 white(1, 1, 1, 1), black(0, 0, 0, 1);
    kBg = t.bg;
    kRail = t.rail;
    kBar = cardHi;
    kPanel = t.bg;
    kPanelV29 = t.bg;
    kSurf = t.surf;
    kSurf2 = mixv(t.bg, card, 0.5f);
    kLine = mixv(t.bg, white, t.playStyle == PlayFlat && t.secDarkText ? 0.10f : 0.09f);
    kField = card;
    kFieldLine = kLine;
    kIdle = mixv(t.surf, white, 0.03f);
    kDash = mixv(t.surf2, white, 0.06f);
    kSegOn = t.surf2;
    kBtn = t.surf;
    kBtnHover = t.surf2;
    kLcd = mixv(t.bg, black, 0.3f);
    kLcdText = t.text;
    kRegion = card;
    kText = t.text;
    kInk = t.text;
    kMuted = t.muted;
    kDarkText = mixv(t.bg, black, 0.5f);
    kAccent = t.accent;
    kAccentHover = mixv(t.accent, white, 0.2f);
    kAccentSys = t.surf2;
    kAccentActive = t.surf2;
    kAccentFill = t.surf;
    kCyan = t.play0;
    kViolet = t.play1;

    ImGuiStyle& s = ImGui::GetStyle();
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
    c[ImGuiCol_FrameBgActive] = mixv(kBtnHover, white, 0.08f);
    c[ImGuiCol_Button] = kBtn;
    c[ImGuiCol_ButtonHovered] = kBtnHover;
    c[ImGuiCol_ButtonActive] = mixv(kBtnHover, white, 0.08f);
    c[ImGuiCol_Header] = kSegOn;
    c[ImGuiCol_HeaderHovered] = ImVec4(1, 1, 1, 0.06f);
    c[ImGuiCol_HeaderActive] = kBtnHover;
    c[ImGuiCol_CheckMark] = kAccent;
    c[ImGuiCol_SliderGrab] = kMuted;
    c[ImGuiCol_SliderGrabActive] = kText;
    c[ImGuiCol_Separator] = kLine;
    c[ImGuiCol_SeparatorHovered] = kMuted;
    c[ImGuiCol_SeparatorActive] = kText;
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
    c[ImGuiCol_TextSelectedBg] = ImVec4(1, 1, 1, 0.20f);
    c[ImGuiCol_NavHighlight] = kAccent;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    // raios: do tema (as medidas ficam na escala do monitor, guardada em applyTheme)
    const float k = g_themeScale;
    s.WindowRounding = t.rCard * k;
    s.PopupRounding = t.rCard * k;
    s.FrameRounding = t.rSmall * k;
    s.GrabRounding = t.rSmall * k;
    s.TabRounding = t.rSmall * k;
}

ImVec4 soften(const ImVec4& c, float t) {
    const float l = 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
    return ImVec4(c.x + (l - c.x) * t, c.y + (l - c.y) * t, c.z + (l - c.z) * t, c.w);
}

void shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, float S, float strength) {
    // v36: visual plano, sem sombras (mantida a assinatura para não mexer nas chamadas).
    (void)dl, (void)a, (void)b, (void)r, (void)S, (void)strength;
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

float g_fontDensity = 1.0f;  // Mac Retina: rasteriza as fontes em 2x sem mudar as medidas

// Caminho de cada fonte: a do Windows (se houver) e, senão, a que vem junto com o Palco (Inter, licença OFL).
std::string fontFile(const char* windowsFile, const char* bundled) {
    if (windowsFile) {
        const std::string p = platform::systemFont(windowsFile);
        if (!p.empty()) return p;
    }
    return bundled ? platform::bundledFont(bundled) : std::string();
}

struct FontChoice {
    const char* win[3];   // arquivos do Windows, em ordem de preferência
    const char* bundled;  // arquivo em resources/fonts
};

ImFont* addFont(const FontChoice& c, float px, const ImWchar* ranges) {
    ImGuiIO& io = ImGui::GetIO();
    ImFontConfig cfg;
    cfg.RasterizerDensity = g_fontDensity;
    for (const char* w : c.win) {
        if (!w) break;
        const std::string p = fontFile(w, nullptr);
        if (!p.empty())
            if (ImFont* r = io.Fonts->AddFontFromFileTTF(p.c_str(), px, &cfg, ranges)) return r;
    }
    const std::string b = fontFile(nullptr, c.bundled);
    if (!b.empty()) return io.Fonts->AddFontFromFileTTF(b.c_str(), px, &cfg, ranges);
    return nullptr;
}

// Completa uma fonte com os glifos que faltarem (setas, ∞, −) a partir do Segoe UI e do Segoe UI Symbol.
void mergeFallback(float px, const ImWchar* ranges) {
    ImGuiIO& io = ImGui::GetIO();
    ImFontConfig cfg;
    cfg.MergeMode = true;
    cfg.RasterizerDensity = g_fontDensity;
    for (const char* w : {"segoeui.ttf", "seguisym.ttf"}) {
        const std::string p = platform::systemFont(w);
        if (!p.empty()) io.Fonts->AddFontFromFileTTF(p.c_str(), px, &cfg, ranges);
    }
}

// Ícones: os pontos de código do Segoe Fluent Icons (Windows) e o equivalente no Material Icons
// (Apache 2.0, vem junto com o Palco) para quando a fonte do Windows não existe (Mac).
struct IconMap { ImWchar segoe, material; };
const IconMap kIconMap[] = {
    {0xE768, 0xE037}, {0xE769, 0xE034}, {0xE71A, 0xE047}, {0xE892, 0xE045}, {0xE893, 0xE044},  // play, pause, stop, anterior, próxima
    {0xE8EE, 0xE040}, {0xE710, 0xE145}, {0xE838, 0xE2C7}, {0xE8FD, 0xE03D}, {0xE7F5, 0xE32D},  // repetir, +, pasta, lista, caixas
    {0xE897, 0xE887}, {0xE8D6, 0xE405}, {0xE765, 0xE521}, {0xE706, 0xE1B8}, {0xE738, 0xE15B},  // ajuda, música, MIDI, pad, −
    {0xE8F1, 0xE030}, {0xE772, 0xE32E}, {0xE70F, 0xE3C9},                                      // biblioteca, devices, editar
};

bool g_materialIcons = false;  // os ícones vieram do Material Icons (remapear depois de montar o atlas)

ImFont* addIconFont(float px) {
    static const FontChoice icons{{"SegoeIcons.ttf", "segmdl2.ttf", nullptr}, nullptr};
    static const ImWchar segoeRanges[] = {0xE700, 0xF8FF, 0};
    if (ImFont* f = addFont(icons, px, segoeRanges)) return f;
    const std::string p = platform::bundledFont("MaterialIcons-Regular.ttf");
    if (p.empty()) return nullptr;
    static ImWchar matRanges[sizeof kIconMap / sizeof kIconMap[0] * 2 + 1] = {};
    if (!matRanges[0]) {
        size_t k = 0;
        for (const IconMap& m : kIconMap) matRanges[k++] = m.material, matRanges[k++] = m.material;
        matRanges[k] = 0;
    }
    ImFontConfig cfg;
    cfg.RasterizerDensity = g_fontDensity;
    g_materialIcons = true;
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(p.c_str(), px, &cfg, matRanges);
}

// Algarismos com a mesma largura (o tempo não "dança"): a Inter tem dígitos proporcionais.
void tabularDigits(ImFont* f) {
    if (!f) return;
    float maxAdv = 0;
    for (ImWchar c = '0'; c <= '9'; ++c)
        if (const ImFontGlyph* g = f->FindGlyphNoFallback(c)) maxAdv = std::max(maxAdv, g->AdvanceX);
    bool changed = false;
    for (ImFontGlyph& g : f->Glyphs)
        if (g.Codepoint >= '0' && g.Codepoint <= '9' && g.AdvanceX < maxAdv) {
            const float dx = (maxAdv - g.AdvanceX) / 2;
            g.X0 += dx;
            g.X1 += dx;
            g.AdvanceX = maxAdv;
            changed = true;
        }
    if (changed) f->BuildLookupTable();
}

}  // namespace

void applyTheme(float scale, float fontDensity) {
    ImGuiIO& io = ImGui::GetIO();
    g_fontDensity = fontDensity;
    // Latim + pontuação (…, –, ·), setas (→), − e ∞.
    static const ImWchar latin[] = {0x0020, 0x00FF, 0x2010, 0x2027, 0x2190, 0x2193, 0x2212, 0x2212, 0x221E, 0x221E, 0};
    static const ImWchar digits[] = {0x0020, 0x007F, 0x00B7, 0x00B7, 0x2212, 0x2212, 0x221E, 0x221E, 0};  // números grandes: só ASCII
    static const FontChoice regular{{"SegUIVar.ttf", "segoeui.ttf", nullptr}, "Inter-Regular.ttf"};
    static const FontChoice semibold{{"seguisb.ttf", "segoeui.ttf", nullptr}, "Inter-SemiBold.ttf"};
    static const FontChoice bold{{"segoeuib.ttf", nullptr, nullptr}, "Inter-Bold.ttf"};
    static const FontChoice black{{"seguibl.ttf", "segoeuib.ttf", nullptr}, "Inter-Black.ttf"};
    static const FontChoice numbers{{"segoeui.ttf", nullptr, nullptr}, "Inter-Regular.ttf"};  // algarismos tabulares, traço firme
    // display com algarismos tabulares (Bahnschrift: DIN, ótimo de longe); senão Segoe UI / Inter
    static const FontChoice display{{"bahnschrift.ttf", "segoeui.ttf", nullptr}, "Inter-SemiBold.ttf"};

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
    f.iconSmall = addIconFont(14.0f * scale);
    f.iconMid = addIconFont(24.0f * scale);
    f.icon = addIconFont(18.0f * scale);
    f.iconBig = addIconFont(26.0f * scale);
    // modo Palco: tamanhos grandes carregados de verdade (nada de esticar fonte pequena)
    f.stageName = addFont(black, 86.0f * scale, latin);
    f.stageNext = addFont(bold, 44.0f * scale, latin);
    f.numHuge = addFont(display, 104.0f * scale, digits);
    f.num48 = addFont(display, 48.0f * scale, digits);
    f.num28 = addFont(display, 28.0f * scale, latin);

    // Monta o atlas agora para acertar os algarismos e os ícones do Material Icons.
    io.Fonts->Build();
    for (ImFont* nf : {f.big, f.numHuge, f.num48, f.num28}) tabularDigits(nf);
    if (g_materialIcons)
        for (ImFont* icf : {f.iconSmall, f.iconMid, f.icon, f.iconBig})
            if (icf)
                for (const IconMap& m : kIconMap) icf->AddRemapChar(m.segoe, m.material);

    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 10;
    s.ChildRounding = 0;  // v37: áreas retas, separadas por linhas finas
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
    // raios ficam na escala certa mesmo trocando de tema depois (ScaleAllSizes é chamado em seguida)
    palco_theme::g_themeScale = scale;
    palco_theme::setTheme(palco_theme::themeIndex());
    // setTheme já multiplicou os raios pela escala; o ScaleAllSizes do main multiplica de novo: desfaz aqui
    s.WindowRounding /= scale;
    s.PopupRounding /= scale;
    s.FrameRounding /= scale;
    s.GrabRounding /= scale;
    s.TabRounding /= scale;
}
