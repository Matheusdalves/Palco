#pragma once
// Fontes da interface, carregadas em main_win32.cpp. Qualquer uma pode ser nula
// (arquivo ausente): a interface usa a fonte padrão ou desenha o ícone.
struct ImFont;

struct UiFonts {
    ImFont* big = nullptr;      // números grandes e finos (tempo, BPM)
    ImFont* label = nullptr;    // rótulos pequenos em semibold
    ImFont* tiny = nullptr;     // 9 px (escala dos faders)
    ImFont* tinyBold = nullptr; // semibold 10 px (selos das seções)
    ImFont* mid = nullptr;      // semibold 15 (próxima seção)
    ImFont* section = nullptr;  // semibold 22 (seção atual no topo)
    ImFont* iconSmall = nullptr;  // ícones de 14 px (pílulas)
    ImFont* iconMid = nullptr;    // ícones de 24 px (blocos do topo)
    ImFont* title = nullptr;    // títulos em semibold
    ImFont* heavy = nullptr;    // marca d'água dos cartões
    ImFont* icon = nullptr;     // Segoe Fluent Icons / MDL2
    ImFont* iconBig = nullptr;
    // v38, modo Palco (leitura a 2 m): carregadas nos tamanhos de uso para não borrar
    ImFont* stageName = nullptr;  // seção atual, 86 px extra-bold (Segoe UI Black)
    ImFont* stageNext = nullptr;  // próxima seção, 44 px bold
    ImFont* numHuge = nullptr;    // tempo decorrido, 104 px, dígitos tabulares (Bahnschrift)
    ImFont* num48 = nullptr;      // números médios (48 px)
    ImFont* num28 = nullptr;      // números das caixinhas (28 px)
};

UiFonts& uiFonts();
