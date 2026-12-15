// Janela do programa de teste no Windows: Dear ImGui + Win32 + DirectX 11.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <wincodec.h>
#pragma comment(lib, "windowscodecs.lib")
#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "Platform.h"
#include "TesterApp.h"
#include "Theme.h"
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

// Foto da tela para divulgação (PALCO_FOTO=<arquivo.png>): desenha a interface num tamanho fixo
// (PALCO_FOTO_TAM=LxA, padrão 2732x1394) e na escala PALCO_ESCALA (padrão 2), espera PALCO_FOTO_ESPERA
// segundos (padrão 5), grava o PNG e fecha. Não depende do tamanho da tela do computador.
struct Foto {
    std::wstring path;
    UINT w = 2732, h = 1394;
    float scale = 2.0f, wait = 5.0f;
    bool on = false;
};
Foto readFoto() {
    Foto f;
    const wchar_t* p = _wgetenv(L"PALCO_FOTO");
    if (!p || !*p) return f;
    f.on = true;
    f.path = p;
    if (const char* t = std::getenv("PALCO_FOTO_TAM")) {
        unsigned w = 0, h = 0;
        if (std::sscanf(t, "%ux%u", &w, &h) == 2 && w >= 320 && h >= 240 && w <= 8192 && h <= 8192) f.w = w, f.h = h;
    }
    if (const char* e = std::getenv("PALCO_ESCALA")) { const float v = float(std::atof(e)); if (v >= 0.5f && v <= 4.0f) f.scale = v; }
    if (const char* e = std::getenv("PALCO_FOTO_ESPERA")) { const float v = float(std::atof(e)); if (v >= 0.5f && v <= 120.0f) f.wait = v; }
    return f;
}

// Copia o back buffer (RGBA 8 bits) e grava como PNG opaco pelo WIC.
bool saveBackBufferPng(const std::wstring& path) {
    ID3D11Texture2D* back = nullptr;
    if (FAILED(g_swapChain->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
    D3D11_TEXTURE2D_DESC d{};
    back->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ID3D11Texture2D* st = nullptr;
    bool ok = false;
    if (SUCCEEDED(g_device->CreateTexture2D(&d, nullptr, &st))) {
        g_context->CopyResource(st, back);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(g_context->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
            std::vector<BYTE> px(size_t(d.Width) * d.Height * 4);
            for (UINT y = 0; y < d.Height; ++y) {
                const BYTE* src = static_cast<const BYTE*>(m.pData) + size_t(y) * m.RowPitch;
                BYTE* dst = px.data() + size_t(y) * d.Width * 4;
                for (UINT x = 0; x < d.Width; ++x) {  // RGBA -> BGRA, alfa 255
                    dst[x * 4 + 0] = src[x * 4 + 2];
                    dst[x * 4 + 1] = src[x * 4 + 1];
                    dst[x * 4 + 2] = src[x * 4 + 0];
                    dst[x * 4 + 3] = 255;
                }
            }
            g_context->Unmap(st, 0);
            IWICImagingFactory* f = nullptr;
            IWICStream* stream = nullptr;
            IWICBitmapEncoder* enc = nullptr;
            IWICBitmapFrameEncode* fr = nullptr;
            WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
            if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
                SUCCEEDED(f->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
                SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
                SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) &&
                SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(d.Width, d.Height)) && SUCCEEDED(fr->SetPixelFormat(&fmt)) &&
                SUCCEEDED(fr->WritePixels(d.Height, d.Width * 4, UINT(px.size()), px.data())) && SUCCEEDED(fr->Commit()) &&
                SUCCEEDED(enc->Commit()))
                ok = true;
            if (fr) fr->Release();
            if (enc) enc->Release();
            if (stream) stream->Release();
            if (f) f->Release();
        }
        st->Release();
    }
    back->Release();
    return ok;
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

// Logo da barra lateral: PNG embutido no programa (recurso RCDATA 2), carregado pelo WIC.
void* loadLogoTexture(int& w, int& h) {
    if (!g_device) return nullptr;
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(2), MAKEINTRESOURCEW(10));  // RT_RCDATA
    HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
    const void* data = g ? LockResource(g) : nullptr;
    const DWORD size = r ? SizeofResource(nullptr, r) : 0;
    if (!data || !size) return nullptr;
    IWICImagingFactory* f = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return nullptr;
    void* out = nullptr;
    IWICStream* st = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    UINT tw = 0, th = 0;
    if (SUCCEEDED(f->CreateStream(&st)) && SUCCEEDED(st->InitializeFromMemory((BYTE*)data, size)) &&
        SUCCEEDED(f->CreateDecoderFromStream(st, nullptr, WICDecodeMetadataCacheOnDemand, &dec)) && SUCCEEDED(dec->GetFrame(0, &frame)) &&
        SUCCEEDED(frame->GetSize(&tw, &th)) && tw && th && SUCCEEDED(f->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
        std::vector<BYTE> px(size_t(tw) * th * 4);
        if (SUCCEEDED(conv->CopyPixels(nullptr, tw * 4, UINT(px.size()), px.data()))) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = tw;
            d.Height = th;
            // com mipmaps: o PNG de 256 px reduzido a ~40 px fica liso (filtro linear entre níveis)
            d.MipLevels = 0;
            d.ArraySize = 1;
            d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.SampleDesc.Count = 1;
            d.Usage = D3D11_USAGE_DEFAULT;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
            ID3D11Texture2D* tex = nullptr;
            if (SUCCEEDED(g_device->CreateTexture2D(&d, nullptr, &tex))) {
                g_context->UpdateSubresource(tex, 0, nullptr, px.data(), tw * 4, 0);
                ID3D11ShaderResourceView* srv = nullptr;
                if (SUCCEEDED(g_device->CreateShaderResourceView(tex, nullptr, &srv))) {
                    g_context->GenerateMips(srv);
                    out = srv;
                    w = int(tw);
                    h = int(th);
                }
                tex->Release();
            }
        }
    }
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    if (st) st->Release();
    f->Release();
    return out;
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

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // Config, perfis, setlists e falhas: ao lado do .exe (cópias em Versões\) ou em Documentos\Palco (instalado).
    const std::string dataDir = platform::dataDir();
    {  // relatórios de falha: <pasta Palco>\falhas (a pasta acima de "Versões"; senão, a pasta de dados)
        std::filesystem::path root = std::filesystem::u8path(dataDir);
        if (root.parent_path().filename() == std::filesystem::u8path("Versões")) root = root.parent_path().parent_path();
        const auto u = (root / "falhas").u8string();
        platform::installCrashHandler(std::string(u.begin(), u.end()));
    }
    ImGui_ImplWin32_EnableDpiAwareness();
    // Ícone do Palco (palco.ico no recurso 1): janela, Alt+Tab e barra de tarefas.
    const int bigPx = GetSystemMetrics(SM_CXICON), smallPx = GetSystemMetrics(SM_CXSMICON);
    HICON icoBig = HICON(LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, bigPx, bigPx, LR_DEFAULTCOLOR));
    HICON icoSmall = HICON(LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, smallPx, smallPx, LR_DEFAULTCOLOR));
    WNDCLASSEXW wc{sizeof(wc), CS_CLASSDC, wndProc, 0, 0, hInst, icoBig, LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr, L"PalcoTester", icoSmall};
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"Palco", WS_OVERLAPPEDWINDOW, 80, 60, 1280, 800,
                              nullptr, nullptr, hInst, nullptr);
    if (!createDevice(hwnd)) {
        cleanupDevice();
        MessageBoxW(nullptr, L"Não consegui iniciar o DirectX 11.", L"Palco", MB_ICONERROR);
        return 1;
    }
    {  // ícones grandes e pequenos na medida do DPI do monitor
        const UINT dpi = GetDpiForWindow(hwnd);
        const int bp = GetSystemMetricsForDpi(SM_CXICON, dpi), sp = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
        if (HICON b = HICON(LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, bp, bp, LR_DEFAULTCOLOR))) SendMessageW(hwnd, WM_SETICON, ICON_BIG, LPARAM(b));
        if (HICON sm = HICON(LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, sp, sp, LR_DEFAULTCOLOR))) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, LPARAM(sm));
    }
    ShowWindow(hwnd, SW_SHOWMAXIMIZED);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;  // Tab/setas percorrem os controles (contorno verde-água)
    const Foto foto = readFoto();
    const float scale = foto.on ? foto.scale : ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
    applyTheme(scale);  // cores, medidas e fontes (Theme.cpp)
    ImGui::GetStyle().ScaleAllSizes(scale);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    platform::setOwnerWindow(hwnd);
    {
        const auto cfg = (std::filesystem::u8path(dataDir) / "palco_tester_config.txt").u8string();
        TesterApp app([] { return platform::pickFolder("Escolha a pasta do VS (um arquivo de áudio por instrumento)"); },
                      std::string(cfg.begin(), cfg.end()));
        app.setImageHooks([] { return platform::pickFile("Escolha uma foto da interface", "Imagens (PNG, JPG)", {"png", "jpg", "jpeg"}); }, loadTexture);
        {
            int lw = 0, lh = 0;
            app.setLogo(loadLogoTexture(lw, lh));
        }
        app.setSetlistFileHook([](bool save, const std::string& def) {
            return save ? platform::saveFile("Exportar setlist", "Setlist do Palco", "setlist", def)
                        : platform::pickFile("Importar setlist", "Setlist do Palco", {"setlist"});
        });
        g_app = &app;
        platform::installCrashHandler("");  // de novo: bibliotecas iniciadas no caminho podem ter trocado o filtro
        bool done = false;
        while (!done) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                if (msg.message == WM_QUIT) done = true;
            }
            if (done) break;
            if (foto.on) g_resizeW = g_resizeH = 0;  // o tamanho da foto não segue a janela
            static bool fotoSized = false;
            if (foto.on && !fotoSized) {
                cleanupRenderTarget();
                g_swapChain->ResizeBuffers(0, foto.w, foto.h, DXGI_FORMAT_UNKNOWN, 0);
                createRenderTarget();
                fotoSized = true;
            }
            if (g_resizeW != 0 && g_resizeH != 0) {
                cleanupRenderTarget();
                g_swapChain->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
                g_resizeW = g_resizeH = 0;
                createRenderTarget();
            }
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            if (foto.on) {
                io.DisplaySize = ImVec2(float(foto.w), float(foto.h));
                io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);  // sem mouse: nada fica destacado na foto
            }
            ImGui::NewFrame();
            app.draw();
            ImGui::Render();
            float clear[4];
            themeClearColor(clear);
            g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
            g_context->ClearRenderTargetView(g_rtv, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            if (foto.on && ImGui::GetTime() >= foto.wait) {
                saveBackBufferPng(foto.path);
                break;
            }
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
