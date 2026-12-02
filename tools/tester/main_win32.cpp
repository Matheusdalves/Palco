// Janela do programa de teste no Windows: Dear ImGui + Win32 + DirectX 11.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <shobjidl.h>
#include <dbghelp.h>
#include <shlobj.h>
#include <wincodec.h>
#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "windowscodecs.lib")
#include <algorithm>
#include <string>
#include <vector>

#include "TesterApp.h"
#include "UiFonts.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
IDXGISwapChain* g_swapChain = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
UINT g_resizeW = 0, g_resizeH = 0;

std::string toUtf8(const wchar_t* w) {
    const int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(len > 0 ? len - 1 : 0), '\0');
    if (len > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), len, nullptr, nullptr);
    return s;
}

std::string pickFolder(HWND owner) {
    std::string result;
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return result;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(L"Escolha a pasta do VS (um arquivo de áudio por instrumento)");
    SetForegroundWindow(owner);  // garante que a janela de escolha aparece na frente
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result = toUtf8(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return result;
}

// Foto de uma interface (Devices > Trocar imagem…): PNG ou JPG.
std::string pickImage(HWND owner) {
    std::string result;
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return result;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    const COMDLG_FILTERSPEC types[] = {{L"Imagens (PNG, JPG)", L"*.png;*.jpg;*.jpeg"}};
    dlg->SetFileTypes(1, types);
    dlg->SetTitle(L"Escolha uma foto da interface");
    SetForegroundWindow(owner);
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result = toUtf8(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return result;
}

// Setlist: importar (abrir) ou exportar (salvar) um arquivo .setlist.
std::string pickSetlistFile(HWND owner, bool save, const std::string& defName) {
    std::string result;
    IFileDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return result;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | (save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST));
    const COMDLG_FILTERSPEC types[] = {{L"Setlist do Palco", L"*.setlist"}};
    dlg->SetFileTypes(1, types);
    dlg->SetDefaultExtension(L"setlist");
    dlg->SetTitle(save ? L"Exportar setlist" : L"Importar setlist");
    if (save) {
        const int n = MultiByteToWideChar(CP_UTF8, 0, defName.c_str(), -1, nullptr, 0);
        std::wstring w(size_t(n > 0 ? n : 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, defName.c_str(), -1, w.data(), n);
        dlg->SetFileName(w.c_str());
    }
    SetForegroundWindow(owner);
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result = toUtf8(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return result;
}

// Carrega uma imagem (WIC) como textura do ImGui, reduzida para no máximo 512 px. nullptr se falhar.
void* loadTexture(const std::string& pathUtf8, int& w, int& h) {
    if (!g_device) return nullptr;
    const int n = MultiByteToWideChar(CP_UTF8, 0, pathUtf8.c_str(), -1, nullptr, 0);
    std::wstring path(size_t(n > 0 ? n : 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, pathUtf8.c_str(), -1, path.data(), n);
    IWICImagingFactory* f = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return nullptr;
    void* out = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* sc = nullptr;
    IWICFormatConverter* conv = nullptr;
    UINT sw = 0, sh = 0;
    if (SUCCEEDED(f->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&sw, &sh)) && sw && sh) {
        const double k = std::min(1.0, 512.0 / double(std::max(sw, sh)));
        const UINT tw = std::max<UINT>(1, UINT(sw * k)), th = std::max<UINT>(1, UINT(sh * k));
        if (SUCCEEDED(f->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(frame, tw, th, WICBitmapInterpolationModeFant)) &&
            SUCCEEDED(f->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(sc, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
            std::vector<BYTE> px(size_t(tw) * th * 4);
            if (SUCCEEDED(conv->CopyPixels(nullptr, tw * 4, UINT(px.size()), px.data()))) {
                D3D11_TEXTURE2D_DESC d{};
                d.Width = tw;
                d.Height = th;
                d.MipLevels = 1;
                d.ArraySize = 1;
                d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                d.SampleDesc.Count = 1;
                d.Usage = D3D11_USAGE_DEFAULT;
                d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                D3D11_SUBRESOURCE_DATA sub{px.data(), tw * 4, 0};
                ID3D11Texture2D* tex = nullptr;
                if (SUCCEEDED(g_device->CreateTexture2D(&d, &sub, &tex))) {
                    ID3D11ShaderResourceView* srv = nullptr;
                    if (SUCCEEDED(g_device->CreateShaderResourceView(tex, nullptr, &srv))) {
                        out = srv;
                        w = int(tw);
                        h = int(th);
                    }
                    tex->Release();
                }
            }
        }
    }
    if (conv) conv->Release();
    if (sc) sc->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    f->Release();
    return out;
}

// Falha inesperada: grava um minidump e um resumo em Documentos\Palco\falhas (nada no registro
// nem no sistema). Na próxima abertura o Palco avisa ("O Palco fechou inesperadamente…").
wchar_t g_crashDir[MAX_PATH] = {};

LONG WINAPI onCrash(EXCEPTION_POINTERS* ep) {
    if (!g_crashDir[0]) return EXCEPTION_CONTINUE_SEARCH;
    SHCreateDirectoryExW(nullptr, g_crashDir, nullptr);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t base[MAX_PATH];
    swprintf_s(base, L"%s\\falha-%04d%02d%02d-%02d%02d%02d", g_crashDir, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    wchar_t dmp[MAX_PATH], txt[MAX_PATH], flag[MAX_PATH];
    swprintf_s(dmp, L"%s.dmp", base);
    swprintf_s(txt, L"%s.txt", base);
    swprintf_s(flag, L"%s\\ultima-falha.txt", g_crashDir);
    HANDLE f = CreateFileW(dmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mi{GetCurrentThreadId(), ep, FALSE};
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f, MiniDumpWithThreadInfo, &mi, nullptr, nullptr);
        CloseHandle(f);
    }
    const ULONG_PTR addr = ep && ep->ExceptionRecord ? ULONG_PTR(ep->ExceptionRecord->ExceptionAddress) : 0;
    const ULONG_PTR rva = addr - ULONG_PTR(GetModuleHandleW(nullptr));
    char line[256];
    const int n = sprintf_s(line, "Palco fechou inesperadamente.\r\ncodigo 0x%08lX, endereco +0x%llX (palco_tester.exe), thread %lu\r\n",
                            ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0, (unsigned long long)rva, GetCurrentThreadId());
    for (const wchar_t* p : {txt, flag}) {
        HANDLE t = CreateFileW(p, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (t != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            WriteFile(t, line, DWORD(n > 0 ? n : 0), &w, nullptr);
            CloseHandle(t);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void createRenderTarget() {
    ID3D11Texture2D* back = nullptr;
    g_swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
}

void cleanupRenderTarget() {
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}

bool createDevice(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
                                               &sd, &g_swapChain, &g_device, &got, &g_context);
    if (hr == DXGI_ERROR_UNSUPPORTED)  // sem placa de vídeo compatível: usa renderização por software
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd,
                                           &g_swapChain, &g_device, &got, &g_context);
    if (hr != S_OK) return false;
    createRenderTarget();
    return true;
}

void cleanupDevice() {
    cleanupRenderTarget();
    if (g_swapChain) { g_swapChain->Release(); g_swapChain = nullptr; }
    if (g_context) { g_context->Release(); g_context = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
}

TesterApp* g_app = nullptr;

LRESULT WINAPI wndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;
    switch (msg) {
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) return 0;
            g_resizeW = LOWORD(lParam);
            g_resizeH = HIWORD(lParam);
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SC_KEYMENU) return 0;  // Alt não abre menu
            break;
        case WM_CLOSE:  // X, Alt+F4: com arranjo não salvo, o Palco pergunta antes (Salvar / Não salvar / Cancelar)
            if (g_app && !g_app->requestClose()) return 0;
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// Paleta do Palco: fundo quase preto azulado, painéis um tom acima, um único
// acento verde-água para "tocando/ligado".
void setupStyle() {
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0;
    s.ChildRounding = 8;
    s.FrameRounding = 8;
    s.PopupRounding = 8;
    s.GrabRounding = 6;
    s.ScrollbarRounding = 8;
    s.ScrollbarSize = 10;
    s.TabRounding = 8;
    s.ChildBorderSize = 0;  // painéis separados só pelo tom, sem linha
    s.FrameBorderSize = 1;
    s.PopupBorderSize = 0;
    s.WindowBorderSize = 0;
    s.FramePadding = ImVec2(12, 8);
    s.ItemSpacing = ImVec2(8, 8);
    s.ItemInnerSpacing = ImVec2(8, 6);
    s.WindowPadding = ImVec2(14, 12);
    s.CellPadding = ImVec2(10, 6);
    s.SelectableTextAlign = ImVec2(0, 0.5f);
    const ImVec4 bg(0.055f, 0.067f, 0.086f, 1), panel(0.078f, 0.098f, 0.125f, 1), line(0.137f, 0.165f, 0.200f, 1);
    const ImVec4 surf(0.118f, 0.141f, 0.176f, 1), accent(0.169f, 0.831f, 0.643f, 1);
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = ImVec4(0.902f, 0.929f, 0.953f, 1);
    c[ImGuiCol_TextDisabled] = ImVec4(0.545f, 0.580f, 0.620f, 1);
    c[ImGuiCol_WindowBg] = bg;
    c[ImGuiCol_ChildBg] = panel;
    c[ImGuiCol_PopupBg] = ImVec4(0.106f, 0.129f, 0.161f, 1);  // #1B2129 (dicas e menus)
    c[ImGuiCol_Border] = line;
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = bg;
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.10f, 0.12f, 0.15f, 1);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.12f, 0.145f, 0.18f, 1);
    c[ImGuiCol_Button] = surf;
    c[ImGuiCol_ButtonHovered] = ImVec4(0.15f, 0.18f, 0.22f, 1);
    c[ImGuiCol_ButtonActive] = ImVec4(0.18f, 0.21f, 0.26f, 1);
    c[ImGuiCol_Header] = ImVec4(accent.x, accent.y, accent.z, 0.16f);
    c[ImGuiCol_HeaderHovered] = ImVec4(1, 1, 1, 0.05f);
    c[ImGuiCol_HeaderActive] = ImVec4(accent.x, accent.y, accent.z, 0.24f);
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.45f, 0.95f, 0.8f, 1);
    c[ImGuiCol_Separator] = line;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.17f, 0.20f, 0.24f, 1);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.22f, 0.26f, 0.31f, 1);
    c[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.26f, 0.30f, 0.36f, 1);
    c[ImGuiCol_TableHeaderBg] = ImVec4(0.105f, 0.125f, 0.157f, 1);
    c[ImGuiCol_TableBorderLight] = line;
    c[ImGuiCol_TableBorderStrong] = line;
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.02f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(accent.x, accent.y, accent.z, 0.30f);
    c[ImGuiCol_NavHighlight] = accent;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    {  // relatórios de falha: <pasta Palco>\falhas (a pasta acima de "Versões"; senão, ao lado do programa)
        wchar_t exePath[MAX_PATH];
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        std::wstring d(exePath);
        d = d.substr(0, d.find_last_of(L"\\/"));
        const size_t up = d.find_last_of(L"\\/");
        if (up != std::wstring::npos && _wcsicmp(d.substr(up + 1).c_str(), L"Vers\u00F5es") == 0) d = d.substr(0, up);
        else if (up != std::wstring::npos) {
            const std::wstring parent = d.substr(0, up);
            const size_t up2 = parent.find_last_of(L"\\/");
            if (up2 != std::wstring::npos && _wcsicmp(parent.substr(up2 + 1).c_str(), L"Vers\u00F5es") == 0) d = parent.substr(0, up2);
        }
        swprintf_s(g_crashDir, L"%s\\falhas", d.c_str());
        SetUnhandledExceptionFilter(onCrash);
    }
    ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSEXW wc{sizeof(wc), CS_CLASSDC, wndProc, 0, 0, hInst, nullptr, LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr, L"PalcoTester", nullptr};
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"Palco", WS_OVERLAPPEDWINDOW, 80, 60, 1280, 800,
                              nullptr, nullptr, hInst, nullptr);
    if (!createDevice(hwnd)) {
        cleanupDevice();
        MessageBoxW(nullptr, L"Não consegui iniciar o DirectX 11.", L"Palco", MB_ICONERROR);
        return 1;
    }
    ShowWindow(hwnd, SW_SHOWMAXIMIZED);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;  // Tab/setas percorrem os controles (contorno verde-água)
    const float scale = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
    // Latim + pontuação (…, –, ·) e setas (→), que a faixa padrão do ImGui não inclui.
    static const ImWchar latin[] = {0x0020, 0x00FF, 0x2010, 0x2027, 0x2190, 0x2193, 0x2212, 0x2212, 0x221E, 0x221E, 0};
    // Fonte do Windows com acentos (a fonte padrão do ImGui não tem).
    if (!io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 18.0f * scale, nullptr, latin))
        io.Fonts->AddFontDefault();
    // Fontes do Windows: números grandes e finos, rótulos em semibold e os ícones do sistema.
    UiFonts& f = uiFonts();
    static const ImWchar iconRanges[] = {0xE700, 0xF8FF, 0};
    f.big = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeuisl.ttf", 34.0f * scale, nullptr, latin);
    f.label = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", 13.0f * scale, nullptr, latin);
    f.mid = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", 15.0f * scale, nullptr, latin);
    f.title = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", 18.0f * scale, nullptr, latin);
    f.section = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", 22.0f * scale, nullptr, latin);
    f.heavy = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeuib.ttf", 44.0f * scale, nullptr, latin);
    f.tiny = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 9.0f * scale, nullptr, latin);
    f.tinyBold = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", 10.0f * scale, nullptr, latin);
    f.iconSmall = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\SegoeIcons.ttf", 14.0f * scale, nullptr, iconRanges);
    if (!f.iconSmall) f.iconSmall = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segmdl2.ttf", 14.0f * scale, nullptr, iconRanges);
    f.iconMid = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\SegoeIcons.ttf", 24.0f * scale, nullptr, iconRanges);
    if (!f.iconMid) f.iconMid = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segmdl2.ttf", 24.0f * scale, nullptr, iconRanges);
    f.icon = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\SegoeIcons.ttf", 18.0f * scale, nullptr, iconRanges);
    if (!f.icon) f.icon = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segmdl2.ttf", 18.0f * scale, nullptr, iconRanges);
    f.iconBig = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\SegoeIcons.ttf", 26.0f * scale, nullptr, iconRanges);
    if (!f.iconBig) f.iconBig = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segmdl2.ttf", 26.0f * scale, nullptr, iconRanges);
    setupStyle();
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    // Configurações ficam ao lado do executável.
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
    {
        TesterApp app([hwnd] { return pickFolder(hwnd); }, toUtf8((dir + L"palco_tester_config.txt").c_str()));
        app.setImageHooks([hwnd] { return pickImage(hwnd); }, loadTexture);
        app.setSetlistFileHook([hwnd](bool save, const std::string& def) { return pickSetlistFile(hwnd, save, def); });
        g_app = &app;
        SetUnhandledExceptionFilter(onCrash);  // de novo: bibliotecas iniciadas no caminho podem ter trocado o filtro
        bool done = false;
        while (!done) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                if (msg.message == WM_QUIT) done = true;
            }
            if (done) break;
            if (g_resizeW != 0 && g_resizeH != 0) {
                cleanupRenderTarget();
                g_swapChain->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
                g_resizeW = g_resizeH = 0;
                createRenderTarget();
            }
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();
            app.draw();
            ImGui::Render();
            const float clear[4] = {0.055f, 0.067f, 0.086f, 1};
            g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
            g_context->ClearRenderTargetView(g_rtv, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            g_swapChain->Present(1, 0);
            if (app.closeApproved()) DestroyWindow(hwnd);  // respondeu à pergunta de fechar
        }
        g_app = nullptr;
    }
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanupDevice();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    CoUninitialize();
    return 0;
}
